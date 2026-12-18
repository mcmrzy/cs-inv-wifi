#include "panel_bus.h"
#ifdef PANEL_USB_UNIFIED_RELEASE
#include "panel_ha_udp.h"
#endif
#include "panel_rx_trace.h"
#include "panel_deep_scan.h"
#include "panel_build_options.h"
#include "panel_control.h"
#include "panel_settings_query.h"
#include "panel_catalog.h"
#include "panel_modbus.h"
#ifdef PANEL_BMS_GATEWAY_ENABLED
#include "bms_gateway_codec.h"
#include "panel_usb_mode.h"
#endif
#ifdef PANEL_USB_RTU
#include "driver/usb_serial_jtag.h"
#include "ota_service.h"
#endif
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "sdkconfig.h"
#include <string.h>
#include <stdatomic.h>
#include <stdio.h>

static const char *TAG="panel_bus";
static SemaphoreHandle_t s_lock;
static QueueHandle_t s_commands;
static QueueHandle_t s_uart_events;
enum { UART_EVENT_QUEUE_LENGTH = 16 };
static panel_snapshot_t s_live, s_shared;
static bool s_reserved;
static bool s_running;
static atomic_bool s_quiet;
static atomic_uint s_tick;
static atomic_bool s_diag_request;
static uint32_t s_sequence, s_last_end;
/* Per-wire timing shared by panel and USB transactions. */
static uint32_t s_last_request_start;
static bool s_have_request;
static uint8_t s_target;
static uint32_t s_timeout=350;
static panel_control_t s_control;
static panel_settings_query_t s_setting_query;
static uint16_t s_setting_requested[PANEL_SETTING_READ_SLOTS];
static unsigned s_setting_count,s_setting_version,s_setting_applied;
static uint32_t s_active_sequence;
static panel_command_type_t s_active_type;
static atomic_uint s_context_generation;
typedef struct {panel_command_t command;uint32_t sequence,context;} queued_command_t;
static exchange_trace_t s_rx,s_failed_rx;
/* A single copy for the diagnostic page, outside the frequently copied model. */
static panel_rx_sample_t s_status_sample;
static panel_parallel_t s_parallel;
void panel_bus_status_sample(panel_rx_sample_t *out)
{
    if(!s_lock){*out=(panel_rx_sample_t){0};return;}
    xSemaphoreTake(s_lock,portMAX_DELAY);
    *out=s_status_sample;
    xSemaphoreGive(s_lock);
}
static uint32_t s_read_at;
static bool s_have_read;

static void poll_uart_events(void)
{
    uart_event_t event;
    panel_uart_diagnostics_t *d=&s_live.uart_diagnostics;
    for(unsigned i=0; s_uart_events && i<UART_EVENT_QUEUE_LENGTH &&
        xQueueReceive(s_uart_events,&event,0)==pdTRUE; ++i){
        switch(event.type){
        case UART_FRAME_ERR: d->frame++; break;
        case UART_PARITY_ERR: d->parity++; break;
        case UART_BREAK: d->breaks++; break;
        case UART_FIFO_OVF: d->fifo_overflow++; break;
        case UART_BUFFER_FULL: d->buffer_full++; break;
        default: break;
        }
    }
}

static void log_3ku_load(uint32_t now)
{
    /* Compare the normal measurement and the output diagnostic in their own units. */
    const uint16_t registers[]={0x58,0x59,0x5b,0x5c,0x21c};
    uint16_t raw[sizeof(registers)/sizeof(registers[0])]={0};
    uint32_t age[sizeof(registers)/sizeof(registers[0])];
    unsigned available=0;
    for(unsigned i=0;i<sizeof(registers)/sizeof(registers[0]);i++){
        age[i]=UINT32_MAX;
        if(panel_value(&s_live,registers[i],&raw[i])){
            available|=1U<<i;
            age[i]=now-panel_stamp(&s_live,registers[i]);
        }
    }
    ESP_LOGI(TAG,"INV_LOAD_3KU available=%02X V10_0058=%u A100_0059=%u W_005B=%u VA_005C=%u W_021C=%d age_ms=%lu/%lu/%lu/%lu/%lu",
        available,raw[0],raw[1],raw[2],raw[3],(int)(int16_t)raw[4],
        (unsigned long)age[0],(unsigned long)age[1],(unsigned long)age[2],
        (unsigned long)age[3],(unsigned long)age[4]);
}

static void log_link_health(void)
{
    static uint32_t next;
    static const char *previous;
    uint32_t now=(uint32_t)(esp_timer_get_time()/1000);
    s_live.now_ms=now;
    const char *state=atomic_load(&s_quiet)?"PAUSED":s_live.scanning?"SCANNING":
        panel_online(&s_live)?"ONLINE":
        s_have_read && now-s_read_at<=PANEL_FRESH_MS?"VALID_READ_NO_STATUS":
        s_failed_rx.valid && s_failed_rx.address==s_live.config.address &&
          s_failed_rx.exception && now-s_failed_rx.at_ms<=PANEL_FRESH_MS?"MODBUS_EXCEPTION":
        s_failed_rx.valid && s_failed_rx.address==s_live.config.address &&
          s_failed_rx.bytes && now-s_failed_rx.at_ms<=PANEL_FRESH_MS?"RX_UNMATCHED":"NO_RESPONSE";
    if(state==previous && (int32_t)(now-next)<0)return;
    previous=state;next=now+10000;
    uint16_t status=0xffff;uint32_t age=UINT32_MAX;
    if(panel_value(&s_live,0x42,&status))age=now-panel_stamp(&s_live,0x42);
    ESP_LOGI(TAG,"INV_LINK %s UART0 TX=1 RX=0 invert=%s addr=%u baud=%lu parity=%c status=%04X age_ms=%lu read_ok=%lu read_fail=%lu",
        state,"off",s_live.config.address,(unsigned long)s_live.config.baud,"NEO"[s_live.config.parity],
        status,(unsigned long)age,(unsigned long)s_live.uart_diagnostics.read_ok,(unsigned long)s_live.uart_diagnostics.read_failed);
    const panel_uart_diagnostics_t *d=&s_live.uart_diagnostics;
    ESP_LOGI(TAG,"INV_UART frame=%lu parity=%lu break=%lu fifo=%lu buffer=%lu crc=%lu nak=%lu exception=%lu no_rx=%lu",
        (unsigned long)d->frame,(unsigned long)d->parity,(unsigned long)d->breaks,
        (unsigned long)d->fifo_overflow,(unsigned long)d->buffer_full,(unsigned long)d->crc,
        (unsigned long)d->nak,(unsigned long)d->exception,(unsigned long)d->no_rx);
    if(!s_live.scanning && !atomic_load(&s_quiet) && panel_is_3ku(&s_live)){
        uint16_t forward=0,reverse=0,load=0;
        unsigned available=0;
        if(panel_value(&s_live,0x5e,&forward))available|=1U;
        if(panel_value(&s_live,0x53,&reverse))available|=2U;
        if(panel_value(&s_live,0x5b,&load))available|=4U;
        int32_t grid_w=0;
        bool fresh=false;
        bool decoded=panel_grid_watts(&s_live,&grid_w,&fresh);
        ESP_LOGI(TAG,"INV_AC_3KU available=%X in_005E=%04X out_0053=%04X load_005B=%04X age_ms=%lu/%lu/%lu grid_valid=%d grid_W=%ld",
            available,forward,reverse,load,
            (unsigned long)(available&1U?now-panel_stamp(&s_live,0x5e):UINT32_MAX),
            (unsigned long)(available&2U?now-panel_stamp(&s_live,0x53):UINT32_MAX),
            (unsigned long)(available&4U?now-panel_stamp(&s_live,0x5b):UINT32_MAX),
            decoded,(long)grid_w);
        log_3ku_load(now);
    }
    if(s_failed_rx.valid && !s_live.scanning){
        char head[73];panel_mb_hex_head(s_failed_rx.head,s_failed_rx.head_length,head,sizeof(head));
        ESP_LOGI(TAG,"INV_RX last_fail addr=%u fc=%02X reg=%04X count=%u result=%s rx_bytes=%lu ex=%02X age_ms=%lu head=%s",
            s_failed_rx.address,s_failed_rx.function,s_failed_rx.start,s_failed_rx.count,
            s_failed_rx.result,(unsigned long)s_failed_rx.bytes,s_failed_rx.exception,
            (unsigned long)(now-s_failed_rx.at_ms),head);
    }
}

uint32_t panel_bus_context_generation(void){return atomic_load(&s_context_generation);}

static uint32_t uptime(void *context)
{ (void)context; return (uint32_t)(esp_timer_get_time()/1000); }
static void sleep_ms(void *context,uint32_t ms)
{ (void)context; atomic_store(&s_tick,uptime(NULL));vTaskDelay(pdMS_TO_TICKS(ms)); }

void panel_bus_set_quiet(bool quiet) { atomic_store(&s_quiet,quiet); }
void panel_bus_request_ota_diagnostics(void) { atomic_store(&s_diag_request,true); }
bool panel_bus_software_healthy(void)
{ return s_running && uptime(NULL)-atomic_load(&s_tick)<2000U; }

static void publish_locked(const panel_snapshot_t *snapshot)
{
    s_shared=*snapshot;
    if(s_parallel.address && !parallel_matches(&s_parallel,snapshot))s_parallel=(panel_parallel_t){0};
    s_status_sample.parallel=s_parallel;
    s_shared.command_sequence=s_sequence;
    s_shared.command_busy=s_reserved;
}

static void publish(void *context,const panel_snapshot_t *snapshot)
{
    (void)context;
    xSemaphoreTake(s_lock,portMAX_DELAY);
    publish_locked(snapshot);
    xSemaphoreGive(s_lock);
}

bool panel_bus_snapshot(panel_snapshot_t *out)
{
    if (!out || !s_lock) return false;
    xSemaphoreTake(s_lock,portMAX_DELAY);
    *out=s_shared;
    xSemaphoreGive(s_lock);
    out->now_ms=uptime(NULL);
    return true;
}
#ifdef PANEL_USB_UNIFIED_RELEASE
size_t panel_bus_ha_reply(uint8_t *frame,size_t size)
{
    /* No large snapshot copy on the main stack. Never hold the lock for I/O. */
    if(!s_lock || !xSemaphoreTake(s_lock,0))return panel_ha_reply(NULL,frame,size);
    uint32_t previous=s_shared.now_ms;
    s_shared.now_ms=uptime(NULL);
    size_t n=panel_ha_reply(&s_shared,frame,size);
    s_shared.now_ms=previous;
    xSemaphoreGive(s_lock);
    return n;
}
#endif
bool panel_bus_alarm_sample(panel_alarm_sample_t *out)
{
    if(!out || !s_lock)return false;
    xSemaphoreTake(s_lock,portMAX_DELAY);
    *out=(panel_alarm_sample_t){.now_ms=uptime(NULL)};
    panel_profile_t profile=s_shared.detected_profile;
    if(!panel_profile_supported(profile))profile=s_shared.config.profile_override;
    out->is_3ku=profile==PANEL_PROFILE_3KU;
    out->context=s_shared.context_generation;
    out->grid_stamp=panel_stamp(&s_shared,0x50);
    out->status_stamp=panel_stamp(&s_shared,0x43);
    out->grid_valid=panel_profile_supported(profile) &&
        panel_value(&s_shared,0x50,&out->grid_dv) && panel_value(&s_shared,0x43,&out->grid_status) &&
        out->now_ms-out->grid_stamp<=PANEL_FRESH_MS && out->now_ms-out->status_stamp<=PANEL_FRESH_MS;
    out->grid_status&=3U;
    if(panel_stamp(&s_shared,0x52)==out->grid_stamp)panel_value(&s_shared,0x52,&out->grid_chz);
    if(out->now_ms-panel_stamp(&s_shared,0x2a1)<=30000U)panel_value(&s_shared,0x2a1,&out->nominal_chz);
    /* Settings rotate in low-priority maintenance slots on slow controllers. */
    if(!panel_value(&s_shared,0x140,&out->grid_mode) || out->now_ms-panel_stamp(&s_shared,0x140)>30000U)
        out->grid_mode=0xffff;
    if(out->now_ms-panel_stamp(&s_shared,0x410e)<=30000U)panel_value(&s_shared,0x410e,&out->grid_low);
    if(out->now_ms-panel_stamp(&s_shared,0x410f)<=30000U)panel_value(&s_shared,0x410f,&out->grid_high);
    const unsigned mode_slot=panel_slot(0x42);
    out->status_missing=!panel_slot_valid(&s_shared,mode_slot) ||
        out->now_ms-s_shared.updated_ms[mode_slot]>PANEL_FRESH_MS || s_shared.values[mode_slot]>10;
    out->running=!out->status_missing && s_shared.values[mode_slot]>=3 && s_shared.values[mode_slot]<=6;
    if(panel_profile_supported(profile))for(unsigned i=0;i<4;i++){
        unsigned slot=panel_slot((uint16_t)(0x46+i));
        if(panel_slot_valid(&s_shared,slot) && out->now_ms-s_shared.updated_ms[slot]<=PANEL_FRESH_MS){
            out->words[i]=s_shared.values[slot];out->fresh|=(uint8_t)(1U<<i);
        }
    }
    for(unsigned i=0;i<PANEL_CACHE_SLOTS;i++)
        if(panel_slot_valid(&s_shared,i) && out->now_ms-s_shared.updated_ms[i]<=PANEL_FRESH_MS){out->reachable=true;break;}
    out->paused=atomic_load(&s_quiet) || s_shared.scanning;
#ifdef PANEL_USB_RTU
    out->paused|=panel_bus_usb_upgrading();
#endif
    xSemaphoreGive(s_lock);return true;
}

bool panel_bus_submit(const panel_command_t *command)
{ return panel_bus_submit_sequence(command,NULL); }

static bool submit_sequence(const panel_command_t *command,const uint32_t *context,uint32_t *sequence,
                            bool local_off)
{
#ifdef PANEL_BMS_VOLTAGE_TEST
    /* The local OFF action cannot authorize any other command or bypass
     * the context lock and the UART owner's pre-write checks. */
    if(command && command->type==PANEL_CMD_WRITE &&
       !(local_off && context && command->address==0x4123 && command->value==2) &&
       !(command->address==0x4124 && command->value==1) &&
       !(command->address==0x411e && (command->value==0 || command->value==4)))return false;
#else
    (void)local_off;
#endif
    if (!command || (unsigned)command->type>PANEL_CMD_SCAN_CANCEL || !s_running ||
        !s_lock || !s_commands || atomic_load(&s_quiet)) return false;
    xSemaphoreTake(s_lock,portMAX_DELAY);
    bool available=command->type==PANEL_CMD_SCAN_CANCEL ?
        s_reserved && s_shared.scanning : !s_reserved;
    if(context && *context!=s_shared.context_generation)available=false;
    queued_command_t request={.command=*command,.sequence=s_sequence+1U,.context=s_shared.context_generation};
    bool accepted=available && xQueueSend(s_commands,&request,0)==pdTRUE;
    if (accepted) {
        s_reserved=true;
        s_sequence++;
        s_shared.command_sequence=s_sequence;
        s_shared.command_busy=true;
        if(sequence)*sequence=s_sequence;
    }
    xSemaphoreGive(s_lock);
    return accepted;
}

bool panel_bus_submit_sequence(const panel_command_t *command,uint32_t *sequence)
{ return submit_sequence(command,NULL,sequence,false); }

bool panel_bus_submit_in_context(const panel_command_t *command,uint32_t context,uint32_t *sequence)
{ return submit_sequence(command,&context,sequence,false); }

#ifdef PANEL_BMS_VOLTAGE_TEST
bool panel_bus_bench_local_off(uint32_t context,uint32_t *sequence)
{
    const panel_command_t off={.type=PANEL_CMD_WRITE,.address=0x4123,.value=2,
                               .require_opposite_output=true};
    return submit_sequence(&off,&context,sequence,true);
}
#endif

#ifdef PANEL_FULL_DIRECT
/* Transfer a confirmed change to main_loop. No NVS access on UART0. */
static uint32_t sleep_context;
static uint8_t sleep_change;
bool panel_bus_take_sleep_change(bool *enabled)
{
    if(!enabled || !s_lock || xSemaphoreTake(s_lock,0)!=pdTRUE)return false;
    bool valid=sleep_change && sleep_context==s_shared.context_generation;
    if(valid)*enabled=sleep_change==2;
    sleep_change=0;
    xSemaphoreGive(s_lock);
    return valid;
}
#endif

static void complete(void)
{
    if(s_active_type==PANEL_CMD_WRITE){
        static const char *const states[]={"IDLE","QUEUED","SENDING","ACK",
            "PROCESSED_UNCONFIRMED","CONFIRMED","UNCERTAIN","REJECTED","PROTOCOL_ACCEPTED"};
        unsigned state=(unsigned)s_live.write_state;
        ESP_LOGI(TAG,"WRITE_RESULT seq=%lu reg=%04X value=%u state=%s(%u) exception=%02X marker_seen=%u marker=%04X actual_reg=%04X actual_seen=%u actual=%u",
            (unsigned long)s_active_sequence,s_live.write_address,s_live.write_value,
            state<sizeof(states)/sizeof(states[0])?states[state]:"UNKNOWN",state,s_live.exception,
            s_control.marker_seen,s_control.marker_raw,s_control.actual_reg,s_control.actual_seen,s_control.actual_raw);
    }
    panel_result_t *receipt=panel_result_record(&s_live,s_active_sequence,s_live.write_state,s_live.exception);
    if(s_active_type==PANEL_CMD_WRITE && s_control.readback_valid){
        receipt->readback_valid=true;
        receipt->readback_value=s_control.readback_value;
    }
    xSemaphoreTake(s_lock,portMAX_DELAY);
#ifdef PANEL_FULL_DIRECT
    if(s_active_type==PANEL_CMD_WRITE && s_live.write_address==0x4125 &&
       receipt->state==PANEL_WRITE_CONFIRMED && receipt->readback_valid &&
       receipt->readback_value==s_live.write_value && s_live.write_value<=1){
        sleep_context=s_live.context_generation;
        sleep_change=(uint8_t)(1+s_live.write_value);
    }
#endif
    /* A cancellation may have queued while the last scan read completed. */
    s_reserved=uxQueueMessagesWaiting(s_commands)>0;
    publish_locked(&s_live);
    xSemaphoreGive(s_lock);
}

static bool s_config_uses_reserve;

static esp_err_t config_store_at(panel_config_t *c,bool write,bool reserve)
{
    nvs_handle_t h;
    nvs_open_mode_t mode=write?NVS_READWRITE:NVS_READONLY;
    /* The factory partition is already initialized by the full panel. Use a
     * separate namespace for the small, rarely changed link settings. */
    esp_err_t err=reserve?nvs_open_from_partition("factory","mb_panel",mode,&h):nvs_open("mb_panel",mode,&h);
    if(err!=ESP_OK)return err;
    uint8_t b[9]={2,c->address,c->parity,(uint8_t)c->profile_override,
        (uint8_t)c->baud,(uint8_t)(c->baud>>8),(uint8_t)(c->baud>>16),(uint8_t)(c->baud>>24),c->wiring};
    if(write) {
        err=nvs_set_blob(h,"config",b,sizeof(b));
        if(err==ESP_OK)err=nvs_commit(h);
    } else {
        size_t length=sizeof(b);
        err=nvs_get_blob(h,"config",b,&length);
        if(err==ESP_OK && ((length==8 && b[0]==1) || (length==sizeof(b) && b[0]==2))) {
            panel_config_t loaded={.address=b[1],.parity=b[2],.profile_override=(panel_profile_t)b[3],
                .baud=(uint32_t)b[4]|((uint32_t)b[5]<<8)|((uint32_t)b[6]<<16)|((uint32_t)b[7]<<24),
                .wiring=length==sizeof(b)?b[8]:PANEL_WIRING_DEFAULT};
            if(!panel_profile_supported(loaded.profile_override))loaded.profile_override=PANEL_PROFILE_UNKNOWN;
            if(panel_config_valid(&loaded)){
                loaded.wiring=PANEL_WIRING_HARDWARE;
                *c=loaded;
            }else err=ESP_ERR_INVALID_ARG;
        } else if(err==ESP_OK)err=ESP_ERR_INVALID_SIZE;
    }
    nvs_close(h);
    return err;
}

static bool config_store(panel_config_t *c,bool write)
{
    if(!write){
        /* Once the reserve is used, it holds the latest successful save even
         * after the main partition has free space again. */
        esp_err_t err=config_store_at(c,false,true);
        s_config_uses_reserve=err==ESP_OK;
        if(s_config_uses_reserve)return true;
        if(err!=ESP_ERR_NVS_NOT_FOUND && err!=ESP_ERR_NVS_PART_NOT_FOUND && err!=ESP_ERR_NVS_NOT_INITIALIZED)
            ESP_LOGW(TAG,"Link settings reserve read failed: %s",esp_err_to_name(err));
        return config_store_at(c,false,false)==ESP_OK;
    }

    esp_err_t err=config_store_at(c,true,s_config_uses_reserve);
    if(!s_config_uses_reserve && err==ESP_ERR_NVS_NOT_ENOUGH_SPACE){
        err=config_store_at(c,true,true);
        if(err==ESP_OK){
            s_config_uses_reserve=true;
            ESP_LOGW(TAG,"Main NVS full; link settings saved to reserve");
        }
    }
    if(err!=ESP_OK)ESP_LOGE(TAG,"Link settings NVS write failed: %s",esp_err_to_name(err));
    return err==ESP_OK;
}

static esp_err_t configure_uart(const panel_config_t *config)
{
    uart_config_t u={.baud_rate=(int)config->baud,.data_bits=UART_DATA_8_BITS,
        .parity=config->parity==1 ? UART_PARITY_EVEN : config->parity==2 ? UART_PARITY_ODD : UART_PARITY_DISABLE,
        .stop_bits=UART_STOP_BITS_1,.flow_ctrl=UART_HW_FLOWCTRL_DISABLE,.source_clk=UART_SCLK_DEFAULT};
    esp_err_t err=uart_param_config(UART_NUM_0,&u);
    if(err!=ESP_OK)return err;
    return uart_set_line_inverse(UART_NUM_0,0); /* Both lines are inverted on the board. */
}

static panel_io_result_t exchange(const uint8_t *request,size_t length,uint8_t function,
                                 uint16_t start,uint16_t count,panel_mb_reply_t *reply)
{
    enum { READ_3KU_AFTER_NAK_GAP_MS = 35, READ_3KU_NAK_QUIET_MS = 30 };
    const panel_profile_t profile = s_live.config.profile_override == PANEL_PROFILE_UNKNOWN
        ? s_live.detected_profile : s_live.config.profile_override;
    const bool read_target = function == 3 && !s_live.scanning && s_target == s_live.config.address;
    const bool read_3ku = read_target && profile == PANEL_PROFILE_3KU;
    const bool after_nak = read_3ku && s_rx.nak && s_rx.address == s_target;
    /* Dedicated bus, 8N1 at 9600: 3.5 characters <4ms. Also cover 1200 8E1.
     * Flush only after a quiet interval; never read this UART in another task. */
    uint32_t gap=(38500U+s_live.config.baud-1U)/s_live.config.baud+2U;
    if (after_nak && gap < READ_3KU_AFTER_NAK_GAP_MS) gap = READ_3KU_AFTER_NAK_GAP_MS;
    const uint32_t now = uptime(NULL);
    const uint32_t elapsed = now - s_last_end;
    uint32_t wait = elapsed < gap ? gap - elapsed : 0;
    /* Pace all target reads, including status bursts and retries. Auto mode
     * starts at the slower rate so a 3KU can recover before it is identified. */
    if (s_have_request && read_target && (read_3ku || profile == PANEL_PROFILE_UNKNOWN)) {
        const uint32_t since_start = now - s_last_request_start;
        if (since_start < PANEL_3KU_READ_PERIOD_MS) {
            const uint32_t read_wait = PANEL_3KU_READ_PERIOD_MS - since_start + 1U; /* RTOS tick rounding */
            if (wait < read_wait) wait = read_wait;
        }
    }
    if (wait) sleep_ms(NULL,wait);
#ifdef PANEL_USB_RTU
    if(panel_bus_usb_upgrading())return PANEL_IO_ERROR;
#endif
    uart_flush_input(UART_NUM_0);
    s_rx=(exchange_trace_t){.address=s_target,.function=function,.start=start,.count=count,.valid=true};
    s_last_request_start=uptime(NULL);s_have_request=true;
    if(uart_write_bytes(UART_NUM_0,request,length)!=(int)length ||
       uart_wait_tx_done(UART_NUM_0,pdMS_TO_TICKS(150))!=ESP_OK) {
        s_last_end=uptime(NULL);s_rx.at_ms=s_last_end;s_rx.result="TX_ERROR";
        s_failed_rx=s_rx;return PANEL_IO_ERROR;
    }
    panel_mb_stream_t stream={0};
    uint32_t started=uptime(NULL);
    uint32_t last_rx = started;
    uint8_t bytes[64];
    while(uptime(NULL)-started<s_timeout) {
        atomic_store(&s_tick,uptime(NULL));
        int n=uart_read_bytes(UART_NUM_0,bytes,sizeof(bytes),pdMS_TO_TICKS(10));
        poll_uart_events();
        if (n > 0) last_rx = uptime(NULL);
        for(int i=0;i<n;i++) {
            s_rx.bytes++;
            if(s_rx.head_length<sizeof(s_rx.head))s_rx.head[s_rx.head_length++]=bytes[i];
            if(panel_mb_feed(&stream,bytes[i],s_target,function,start,count,reply)) {
                s_last_end=uptime(NULL);
                s_rx.at_ms=s_last_end;s_rx.exception=reply->exception;
                s_rx.result=reply->exception?"EXCEPTION":"MATCHED";
                if(read_target && !reply->exception){
                    /* Start timing after scheduling / line silence, include TX and RX. */
                    static uint16_t samples[32];
                    static uint32_t total;
                    panel_uart_diagnostics_t *d=&s_live.uart_diagnostics;
                    uint32_t slot=d->read_ok%32U;
                    if(!d->read_ok)total=0;
                    if(d->read_ok>=32U)total-=samples[slot];
                    samples[slot]=(uint16_t)(s_last_end-s_last_request_start);
                    total+=samples[slot];
                    uint32_t count=d->read_ok<32U?d->read_ok+1U:32U;
                    d->response_ms=(total+count/2U)/count;
                }
                if(reply->exception){
                    s_live.uart_diagnostics.exception++;
                    s_failed_rx=s_rx;
                }
                return reply->exception ? PANEL_IO_EXCEPTION : PANEL_IO_OK;
            }
        }
        /* Give the RTU parser first chance at a response following the ASCII NAK. */
        if (read_3ku && n == 0 && s_rx.bytes == 4 &&
            memcmp(s_rx.head, "NAK\r", 4) == 0 &&
            uptime(NULL) - last_rx >= READ_3KU_NAK_QUIET_MS) {
            s_last_end = uptime(NULL);
            s_rx.at_ms = s_last_end;
            s_rx.result = "NAK";
            s_rx.nak = true;
            s_live.uart_diagnostics.nak++;
            s_failed_rx = s_rx;
            return PANEL_IO_NAK;
        }
    }
    s_last_end=uptime(NULL);
    s_rx.at_ms=s_last_end;
    if(stream.bad_crc) {
        s_live.uart_diagnostics.crc++;
        s_rx.result="CRC_ERROR";
    } else if(s_rx.bytes) s_rx.result="UNMATCHED_RX";
    else {
        s_live.uart_diagnostics.no_rx++;
        s_rx.result="NO_RX";
    }
    s_failed_rx=s_rx;
    return function==3 && !s_rx.bytes ? PANEL_IO_TIMEOUT : PANEL_IO_ERROR;
}

/* UART0 owner only. A valid exception or NAK proves the link is alive.
 * Reapply the existing settings on persistent transport failures. Never
 * replay a write, change the address, or manufacture a successful read. */
static void recover_read_link(panel_io_result_t result)
{
    static uint32_t context,last_attempt;
    static unsigned failures;
    static bool attempted;
    if(context!=s_live.context_generation){
        context=s_live.context_generation;
        failures=0;attempted=false;
    }
    if(result!=PANEL_IO_TIMEOUT && result!=PANEL_IO_ERROR){failures=0;return;}
    if(failures<8U)failures++;
    uint32_t now=uptime(NULL);
    if(failures<8U || (attempted && now-last_attempt<30000U) ||
       panel_control_active(&s_control) || atomic_load(&s_quiet))return;
    last_attempt=now;attempted=true;failures=0;
    panel_uart_diagnostics_t *d=&s_live.uart_diagnostics;
    if(configure_uart(&s_live.config)==ESP_OK){
        uart_flush_input(UART_NUM_0);
        if(d->uart_reapplied<UINT16_MAX)d->uart_reapplied++;
    }else if(d->uart_reapply_failed<UINT16_MAX)d->uart_reapply_failed++;
}

static panel_io_result_t read_regs(void *context,uint16_t start,uint16_t count,
                                   uint16_t *values,uint8_t *exception)
{
    (void)context;
    uint8_t request[8];panel_mb_reply_t reply={0};
    size_t n=panel_mb_read(s_target,start,count,request);
    if(!n)return PANEL_IO_ERROR;
    s_rx.valid=false;
    panel_io_result_t r=exchange(request,n,3,start,count,&reply);
    if(!s_live.scanning){
        /* Snapshot only the normal FC03 read containing 0042. No extra traffic.
         * An upgrade may preempt exchange before a new UART trace exists. */
        if(((start==0x41 && count==4) || (start==0x42 && count==1)) &&
           s_rx.valid && s_rx.address==s_live.config.address){
            /* Never treat an arbitrary leading byte as a station. A rejected
             * frame can identify its sender, but cannot update telemetry. */
            if(r==PANEL_IO_OK || r==PANEL_IO_EXCEPTION)s_rx.reply_id=s_target;
            else for(unsigned i=0;i+5U<=s_rx.head_length;i++){
                const uint8_t *b=s_rx.head+i;
                if(!b[0] || b[0]>247 || (b[1]!=3 && b[1]!=0x83))continue;
                if(b[1]==3 && (!b[2] || (b[2]&1)))continue;
                unsigned len=b[1]==3?5U+b[2]:5U;
                if(i+len<=s_rx.head_length && !panel_mb_crc(b,len)){s_rx.reply_id=b[0];break;}
            }
            xSemaphoreTake(s_lock,portMAX_DELAY);
            if(s_status_sample.context!=s_live.context_generation)
                s_status_sample=(panel_rx_sample_t){.context=s_live.context_generation};
            s_status_sample.status_rx=s_rx;
            if(r==PANEL_IO_OK){
                s_status_sample.ok_ms=s_rx.at_ms;
                s_status_sample.have_ok=true;
            }
            if(r!=PANEL_IO_TIMEOUT)s_status_sample.silent=0;
            else if(s_status_sample.silent<UINT32_MAX)s_status_sample.silent++;
            if(!strcmp(s_rx.result,"UNMATCHED_RX"))s_status_sample.unmatched++;
            if(!strcmp(s_rx.result,"TX_ERROR"))s_status_sample.tx_error++;
            xSemaphoreGive(s_lock);
        }
        if(r==PANEL_IO_OK){s_live.uart_diagnostics.read_ok++;s_read_at=uptime(NULL);s_have_read=true;}
        else s_live.uart_diagnostics.read_failed++;
        if(start!=0x45 && start!=0x445 && start!=0x458 && start!=0x486)recover_read_link(r);
    }
    s_live.polls++;
    if(r==PANEL_IO_OK)memcpy(values,reply.values,count*sizeof(*values));
    else { s_live.errors++; if(exception)*exception=reply.exception; }
    return r;
}

static panel_io_result_t write_reg(void *context,uint16_t reg,uint16_t value,uint8_t *exception)
{
    (void)context;
    uint8_t request[11];panel_mb_reply_t reply={0};
    size_t n=panel_mb_write(s_target,reg,value,request);
    if(!n)return PANEL_IO_ERROR;
    panel_io_result_t r=exchange(request,n,0x10,reg,1,&reply);
    if(r!=PANEL_IO_OK){s_live.errors++; if(exception)*exception=reply.exception;}
    ESP_LOGI(TAG,"WRITE addr=%u reg=%04X value=%u result=%d exception=%u",
             s_target,reg,value,r,reply.exception);
    return r;
}

/* One optional FC03 request per idle slot. Unsupported blocks do not
 * participate in link recovery or delay the next core read with retries. */
static bool poll_parallel(uint32_t now)
{
    static const uint16_t regs[]={0x45,0x445,0x458,0x486};
    static const uint8_t sizes[]={1,5,4,2};
    s_live.now_ms=now;
    int i=parallel_due(&s_parallel,&s_live);
    if(i<0)return false;
    uint16_t values[5];
    bool ok=read_regs(NULL,regs[i],sizes[i],values,NULL)==PANEL_IO_OK;
    s_live.now_ms=uptime(NULL);
    parallel_record(&s_parallel,i,ok?values:NULL,s_live.now_ms);
    if(!i){
        if(ok)panel_store(&s_live,0x45,values[0],s_live.now_ms);
        else panel_invalidate(&s_live,0x45);
    }
    publish(NULL,&s_live);
    return true;
}

static panel_io_result_t poll_block(uint16_t start,uint16_t count)
{
    uint16_t values[32];uint8_t exception=0;
    bool limit=count==1 && (start==0x410e || start==0x410f);
    if(count>32 || (!limit && (uint32_t)start+count>PANEL_REG_COUNT))return PANEL_IO_ERROR;
    /* Allow the same response window used by discovery for slow 6KU
     * identity and status reads, without changing write or other timeouts. */
    uint32_t timeout=s_timeout;
    bool six=s_live.config.profile_override==PANEL_PROFILE_6KU_PARALLEL ||
        s_live.detected_profile==PANEL_PROFILE_6KU_PARALLEL ||
        (s_live.config.profile_override==PANEL_PROFILE_UNKNOWN && s_live.detected_profile==PANEL_PROFILE_UNKNOWN);
    if(six && (start==0x38 || start==0x41 || start==0x42))s_timeout=450;
    panel_io_result_t result=read_regs(NULL,start,count,values,&exception);
    if(start==0x38 && count==2 && result!=PANEL_IO_OK &&
       six && !atomic_load(&s_quiet) && !panel_control_active(&s_control)){
        /* Only 6KU parallel accepts split reads as control identity. While
         * unidentified, a complete 12KU pair may drive the LCD alone. */
        if(read_regs(NULL,0x38,1,values,&exception)==PANEL_IO_OK &&
           read_regs(NULL,0x39,1,values+1,&exception)==PANEL_IO_OK){
            if(deep_6ku(values[0],values[1]))result=PANEL_IO_OK;
            else if(!s_live.detected_profile)
                s_live.lcd_12ku_kw=panel_lcd_12ku_kw(&s_live,values[0],values[1]);
        }
    }
    s_timeout=timeout;
    if(limit && result!=PANEL_IO_OK)panel_invalidate(&s_live,start);
    if(result==PANEL_IO_OK) {
        uint32_t received=uptime(NULL);
        if(start==0x38 && count==2){
            if(panel_observe_identity(&s_live,values[0],values[1],received)){
                atomic_store(&s_context_generation,s_live.context_generation);
                ESP_LOGI(TAG,"MODEL_AUTO id38=%04X id39=%04X model=%s",values[0],values[1],
                         panel_profile_name(panel_effective_profile(&s_live)));
            }
        }else for(unsigned i=0;i<count;i++)panel_store(&s_live,(uint16_t)(start+i),values[i],received);
    }
    s_live.now_ms=uptime(NULL);
    publish(NULL,&s_live);
    return result;
}

static void change_config(panel_config_t config)
{
    s_live.write_state=PANEL_WRITE_REJECTED;
    s_live.exception=0xff; /* local configuration failure, not Modbus exception */
    if(!panel_config_valid(&config) ||
       (s_live.profile_locked && config.profile_override!=s_live.config.profile_override))return;
    config.wiring=PANEL_WIRING_HARDWARE;
    if(config.address==s_live.config.address && config.baud==s_live.config.baud &&
       config.parity==s_live.config.parity && config.profile_override==s_live.config.profile_override &&
       config.wiring==s_live.config.wiring){
        s_live.write_state=PANEL_WRITE_IDLE;s_live.exception=0;return;
    }
    if(configure_uart(&config)!=ESP_OK) {
        /* param_config may already have changed the baud before a later
         * driver step fails. Restore the committed context in either case. */
        if(configure_uart(&s_live.config)!=ESP_OK)ESP_LOGE(TAG,"UART rollback failed");
        ESP_LOGE(TAG,"UART reconfiguration failed");return;
    }
    if(!config_store(&config,true)) {
        if(configure_uart(&s_live.config)!=ESP_OK)ESP_LOGE(TAG,"UART rollback failed");
        ESP_LOGE(TAG,"Local configuration save failed"); return;
    }
    panel_device_context_reset(&s_live,&config);
    poll_uart_events();
    uart_flush_input(UART_NUM_0);
    memset(&s_live.uart_diagnostics,0,sizeof(s_live.uart_diagnostics));
    s_read_at=0;s_have_read=s_have_request=false;
    memset(&s_rx,0,sizeof(s_rx));
    memset(&s_failed_rx,0,sizeof(s_failed_rx));
    atomic_store(&s_context_generation,s_live.context_generation);
    s_target=config.address;
    s_live.detected_profile=PANEL_PROFILE_UNKNOWN;
    s_live.write_state=PANEL_WRITE_IDLE;
    s_live.exception=0;
    s_live.scan_found=0;
    s_live.ota_valid=0;
    ESP_LOGI(TAG,"CONFIG address=%u baud=%lu parity=%u model=%s invert=%s",config.address,
             (unsigned long)config.baud,config.parity,panel_profile_name(config.profile_override),
             "off");
}

/* The phone may request one detail without displacing the five LCD items.
 * It stops consuming bus time automatically when the phone stops polling. */
static uint16_t s_ble_setting;
static uint32_t s_ble_setting_until;

void panel_bus_request_settings(const uint16_t *addresses,unsigned count)
{
    if(!s_lock)return;
    if(!addresses)count=0;
    if(count>PANEL_SETTING_LCD_SLOTS)count=PANEL_SETTING_LCD_SLOTS;
    xSemaphoreTake(s_lock,portMAX_DELAY);
    if(count!=s_setting_count || (count && memcmp(addresses,s_setting_requested,count*sizeof(*addresses)))){
        s_setting_count=count;
        if(count)memcpy(s_setting_requested,addresses,count*sizeof(*addresses));
        s_setting_version++;
    }
    xSemaphoreGive(s_lock);
}

void panel_bus_request_ble_setting(uint16_t address)
{
    if(!s_lock || !panel_setting_find(address))return;
    xSemaphoreTake(s_lock,portMAX_DELAY);
    uint32_t now=uptime(NULL);
    const panel_setting_read_t *read=panel_setting_read_find(&s_shared,address);
    if(s_ble_setting!=address || (read && read->state!=PANEL_SETTING_UNREAD &&
       now-read->stamp>PANEL_FRESH_MS)){
        s_ble_setting=address;
        s_setting_version++;
    }
    s_ble_setting_until=now+4000U;
    xSemaphoreGive(s_lock);
}

static bool service_settings_query(const panel_control_io_t *io)
{
    uint16_t addresses[PANEL_SETTING_READ_SLOTS];unsigned count=0;bool changed;
    xSemaphoreTake(s_lock,portMAX_DELAY);
    if(s_ble_setting && (int32_t)(uptime(NULL)-s_ble_setting_until)>=0){
        s_ble_setting=0;
        s_setting_version++;
    }
    changed=s_setting_applied!=s_setting_version;
    if(changed){
        if(s_ble_setting)addresses[count++]=s_ble_setting;
        for(unsigned i=0;i<s_setting_count;i++)
            if(s_setting_requested[i]!=s_ble_setting)addresses[count++]=s_setting_requested[i];
        s_setting_applied=s_setting_version;
    }
    xSemaphoreGive(s_lock);
    if(changed){
        s_live.now_ms=io->now(io->context);
        panel_settings_query_start(&s_setting_query,&s_live,addresses,count);
    }
    uint32_t previous_timeout=s_timeout;s_timeout=500;
    bool read=panel_settings_query_tick(&s_setting_query,&s_live,io);
    s_timeout=previous_timeout;
    if(read){
        static const char *const states[]={"READING","VALUE","NO_VALUE","TIMEOUT","UNSUPPORTED","INVALID"};
        const panel_setting_read_t *r=&s_live.setting_reads[s_setting_query.last_slot];
        ESP_LOGI(TAG,"SETTING_READ fc=03 setting=%04X reg=%04X raw=%04X state=%s",
            r->address,s_setting_query.last_reg,s_setting_query.last_raw,
            r->state<sizeof(states)/sizeof(states[0])?states[r->state]:"INVALID");
    }
    if(changed || read)publish(NULL,&s_live);
    return read;
}

#ifdef PANEL_BMS_GATEWAY_ENABLED
static bool gateway_pack_matches(panel_profile_t model,const direct_bms_measurement_t *sample)
{
    const unsigned scale=model==PANEL_PROFILE_2KU?1U:
        (model==PANEL_PROFILE_3KU || model==PANEL_PROFILE_5KU || model==PANEL_PROFILE_4KL)?2U:4U;
    return sample->charge_max_decivolt>=120U*scale && sample->charge_max_decivolt<=150U*scale &&
        sample->voltage_10mv>=1000U*scale && sample->voltage_10mv<=1500U*scale;
}

/* Nonblocking: a contended snapshot can only remove permission. */
bool panel_bus_gateway_permitted(const direct_bms_measurement_t *sample)
{
    if(!s_lock || xSemaphoreTake(s_lock,0)!=pdTRUE)return false;
    uint16_t mode,state,link;
    const uint32_t now=uptime(NULL);
    const panel_profile_t model=panel_bms_profile(&s_shared);
    /* Reject a pack from a different DC class. 0041=1 is CAN on V1.27.
     * A serial search may need 63 before lock, so do not require lock first. */
    bool ok=panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_READY &&
        !atomic_load(&s_quiet) && !s_shared.scanning &&
        s_shared.context_generation==panel_bus_context_generation() &&
        model!=PANEL_PROFILE_UNKNOWN &&
        now-panel_stamp(&s_shared,0x38)<=PANEL_FRESH_MS && now-panel_stamp(&s_shared,0x39)<=PANEL_FRESH_MS &&
        panel_value(&s_shared,0x41,&link) && now-panel_stamp(&s_shared,0x41)<=PANEL_FRESH_MS &&
        (link==0 || link==2) &&
        gateway_pack_matches(model,sample) &&
        panel_value(&s_shared,0x42,&state) && state>=2 && state<=6 &&
        now-panel_stamp(&s_shared,0x42)<=PANEL_FRESH_MS &&
        panel_value(&s_shared,0x190,&mode) && mode==4 &&
        now-panel_stamp(&s_shared,0x190)<=35000U;
    xSemaphoreGive(s_lock);
    return ok;
}

enum { GATEWAY_BMS_UNKNOWN, GATEWAY_BMS_ABSENT, GATEWAY_BMS_PRESENT };
/* Publish the decision and its time in one atomic word. 0 and 1 are
 * reserved for UNKNOWN and ABSENT. At wrap, round the first two sample
 * times down to the preceding tick, never extending their lifetime. */
static atomic_uint s_gateway_evidence;
static atomic_uint s_gateway_state;

void panel_bus_bms_gateway_sample(bool connected,uint32_t sampled_ms)
{
    atomic_store(&s_gateway_evidence,connected ?
                 (sampled_ms<=GATEWAY_BMS_ABSENT?UINT32_MAX:sampled_ms) : GATEWAY_BMS_ABSENT);
}

void panel_bus_bms_gateway_uncertain(void)
{
    unsigned previous=atomic_load(&s_gateway_evidence);
    if(previous>GATEWAY_BMS_ABSENT)
        atomic_compare_exchange_strong(&s_gateway_evidence,&previous,GATEWAY_BMS_UNKNOWN);
}

static unsigned gateway_presence(void)
{
    unsigned evidence=atomic_load(&s_gateway_evidence);
    if(evidence<=GATEWAY_BMS_ABSENT)return evidence;
    if(uptime(NULL)-evidence<BMS_GATEWAY_FRESH_MS)return GATEWAY_BMS_PRESENT;
    /* No callback is guaranteed if the battery worker is paused. Never
     * infer absence from a stale sample or erase a concurrent new sample. */
    atomic_compare_exchange_strong(&s_gateway_evidence,&evidence,GATEWAY_BMS_UNKNOWN);
    return GATEWAY_BMS_UNKNOWN;
}

panel_bms_gateway_state_t panel_bus_bms_gateway_state(void)
{
    unsigned state=atomic_load(&s_gateway_state);
    unsigned presence=gateway_presence();
    if(presence==GATEWAY_BMS_UNKNOWN)return PANEL_BMS_GATEWAY_IDLE;
    if((state==PANEL_BMS_GATEWAY_READY && presence!=GATEWAY_BMS_PRESENT) ||
       (state==PANEL_BMS_GATEWAY_DISABLED && presence!=GATEWAY_BMS_ABSENT))
        return PANEL_BMS_GATEWAY_SYNCING;
    return state;
}

/* UART0 owner only. Cancel only our automatic write, never another
 * producer's command, if the target changes during the inter-write delay. */
static bool s_gateway_pending;
static uint32_t s_gateway_sequence;
/* A telemetry-only pack must not switch the inverter into managed mode.
 * Recheck the actual pack before a delayed automatic write as well. */
static bool gateway_enable_supported(void)
{
#ifdef PANEL_USB_UNIFIED_RELEASE
    if(panel_usb_mode_preference()==PANEL_USB_COLLECTOR){
        const panel_profile_t model=panel_bms_profile(&s_live);
        direct_bms_measurement_t b;
        uint32_t age;
        const char *why;
        uint16_t link;
        return model!=PANEL_PROFILE_UNKNOWN &&
            panel_fresh(&s_live,0x41) && panel_value(&s_live,0x41,&link) && (link==0 || link==2) &&
            panel_bms_gateway_snapshot(&b,&age,&why) && age<BMS_GATEWAY_FRESH_MS &&
            (b.valid_groups&(BMS_PACK|BMS_ALARMS|BMS_LIMITS))==(BMS_PACK|BMS_ALARMS|BMS_LIMITS) &&
            gateway_pack_matches(model,&b);
    }
#endif
    return true;
}
static bool gateway_write_obsolete(uint32_t sequence,uint16_t target)
{
    if(!s_gateway_pending || sequence!=s_gateway_sequence)return false;
    return !panel_usb_gateway_active() || (target && !gateway_enable_supported()) ||
        gateway_presence()!=(target?GATEWAY_BMS_PRESENT:GATEWAY_BMS_ABSENT);
}

static bool service_bms_gateway(const panel_control_io_t *io)
{
    static uint32_t context,next_check;
    static unsigned last_presence;
    const unsigned presence=gateway_presence();
    s_live.now_ms=io->now(io->context);
    const panel_profile_t model=panel_effective_profile(&s_live);
    /* The legacy 3KU auto-detect path also syncs OFF after a full probe.
     * On V1.27 the explicit gateway owns PYL only while a pack is present.
     * Never disable BMS monitoring in response to a cable failure. */
    bool manage=model==PANEL_PROFILE_3KU;
#ifdef PANEL_USB_UNIFIED_RELEASE
    const bool fixed=panel_usb_mode_preference()==PANEL_USB_COLLECTOR;
    if(fixed)
        manage=presence==GATEWAY_BMS_PRESENT && panel_bms_profile(&s_live)!=PANEL_PROFILE_UNKNOWN;
#endif
    if(!panel_usb_gateway_active() || presence==GATEWAY_BMS_UNKNOWN || !manage){
        last_presence=GATEWAY_BMS_UNKNOWN;
        s_gateway_pending=false;
        atomic_store(&s_gateway_state,PANEL_BMS_GATEWAY_IDLE);
        return false;
    }

    /* Only a completed negative probe means absent. During discovery
     * leave the inverter setting alone and never reuse a previous grant. */
    const uint16_t target=presence==GATEWAY_BMS_PRESENT?4:0;
    const panel_bms_gateway_state_t ready=target?PANEL_BMS_GATEWAY_READY:PANEL_BMS_GATEWAY_DISABLED;
    if(context!=s_live.context_generation || last_presence!=presence){
        context=s_live.context_generation;
        last_presence=presence;
        s_gateway_pending=false;
        next_check=s_live.now_ms;
        atomic_store(&s_gateway_state,PANEL_BMS_GATEWAY_SYNCING);
    }
    if(s_gateway_pending){
        const panel_result_t *receipt=panel_result_find(&s_live,s_gateway_sequence);
        bool confirmed=receipt && receipt->state==PANEL_WRITE_CONFIRMED &&
                       receipt->readback_valid && receipt->readback_value==target;
        atomic_store(&s_gateway_state,confirmed?ready:PANEL_BMS_GATEWAY_UNCONFIRMED);
        next_check=s_live.now_ms+(confirmed?30000U:10000U);
        s_gateway_pending=false;
    }
    if((int32_t)(s_live.now_ms-next_check)<0 || !panel_online(&s_live))return false;

    uint16_t raw;
    uint8_t exception=0;
    const uint16_t readback=panel_setting_current_address(&s_live,panel_setting_find(0x411e));
    panel_io_result_t result=io->read(io->context,readback,1,&raw,&exception);
    s_live.now_ms=io->now(io->context);
    if(gateway_presence()!=presence){
        /* The pack changed while UART0 waited for 0190. Discard this decision. */
        last_presence=GATEWAY_BMS_UNKNOWN;
        atomic_store(&s_gateway_state,PANEL_BMS_GATEWAY_SYNCING);
        return true;
    }
    next_check=s_live.now_ms+5000U;
    if(result!=PANEL_IO_OK || raw>6){
        atomic_store(&s_gateway_state,PANEL_BMS_GATEWAY_UNCONFIRMED);
        return true;
    }
    panel_store(&s_live,readback,raw,s_live.now_ms);
    publish(NULL,&s_live);
    if(raw==target){
        atomic_store(&s_gateway_state,ready);
        next_check=s_live.now_ms+30000U;
    }else if(
#ifdef PANEL_USB_UNIFIED_RELEASE
             (fixed && raw!=0) ||
#endif
             (target && !gateway_enable_supported()) || !panel_setting_allowed(&s_live,0x411e,target)){
        atomic_store(&s_gateway_state,PANEL_BMS_GATEWAY_UNCONFIRMED);
    }else{
        const panel_command_t command={.type=PANEL_CMD_WRITE,.address=0x411e,.value=target};
        s_gateway_pending=panel_bus_submit_in_context(&command,context,&s_gateway_sequence);
        atomic_store(&s_gateway_state,s_gateway_pending?PANEL_BMS_GATEWAY_SYNCING:PANEL_BMS_GATEWAY_UNCONFIRMED);
    }
    return true;
}
/* One read per spare slot. Repeated UI requests coalesce. A failed read
 * must not leave a previous successful zero or grant on screen. */
static atomic_bool s_battery_page;
void panel_bus_request_bms_diagnostics(void)
{
    atomic_store(&s_battery_page,true);
}

static bool poll_battery_page(void)
{
    static unsigned remaining;
    static const uint16_t regs[]={0x19e,0x350,0x19b,0x19c};
    if(!remaining && atomic_exchange(&s_battery_page,false))remaining=4;
    if(!remaining)return false;
    if(!panel_profile_same_family(panel_effective_profile(&s_live),PANEL_PROFILE_6KU) ||
       !panel_online(&s_live) || s_live.scanning){
        remaining=0;
        return false;
    }
    const uint16_t reg=regs[--remaining];
    panel_invalidate(&s_live,reg);
    poll_block(reg,1);
    return true;
}
#endif

typedef struct {
    uint16_t start,count;
    uint32_t retry_at;
    uint16_t retry_ms;
} background_block_t;

static bool poll_background(background_block_t *blocks,unsigned count,unsigned *cursor,uint32_t now)
{
    for(unsigned i=0;i<count;i++){
        background_block_t *block=&blocks[*cursor];
        *cursor=(*cursor+1U)%count;
        if(block->start==0x410e || block->start==0x410f){
            uint16_t mode;
            if(!panel_value(&s_live,0x140,&mode) || mode>2 || (mode==1 && block->start==0x410f))continue;
            if(panel_slot_valid(&s_live,panel_slot(block->start)) && now-panel_stamp(&s_live,block->start)<10000U)continue;
        }
        if(block->retry_ms && (int32_t)(now-block->retry_at)<0)continue;
        /* Optional single-register limit reads must leave the 3KU split
         * status/AC retry cycle within its 1.5 s live-data budget. */
        uint32_t saved_timeout=s_timeout;
        if((block->start==0x410e || block->start==0x410f) && s_timeout>220U)s_timeout=220U;
        panel_io_result_t result=poll_block(block->start,block->count);
        s_timeout=saved_timeout;
        if(result==PANEL_IO_OK){
            if(block->retry_ms)ESP_LOGI(TAG,"POLL_BACKGROUND reg=%04X restored",block->start);
            block->retry_ms=0;
        }else{
            enum { RETRY_START_MS=2000, RETRY_MAX_MS=8000 };
            if(!block->retry_ms)ESP_LOGI(TAG,"POLL_BACKGROUND reg=%04X retry_ms=%u",block->start,(unsigned)RETRY_START_MS);
            block->retry_ms=block->retry_ms?(uint16_t)(block->retry_ms*2U):RETRY_START_MS;
            if(block->retry_ms>RETRY_MAX_MS)block->retry_ms=RETRY_MAX_MS;
            block->retry_at=uptime(NULL)+block->retry_ms;
        }
        return true;
    }
    return false;
}

static void reset_background(background_block_t *blocks,unsigned count)
{
    for(unsigned i=0;i<count;i++)blocks[i].retry_ms=0;
}

static panel_io_result_t poll_realtime(uint16_t start, uint16_t count)
{
    /* A 3KU ASCII NAK can be transient. Bound retries to one read. */
    panel_io_result_t result = poll_block(start, count);
    return result == PANEL_IO_NAK ? poll_block(start, count) : result;
}

typedef enum {
    SLOW_STATUS, SLOW_AC, SLOW_BATTERY, SLOW_ALARM, SLOW_PV,
    SLOW_BATTERY_CONFIG, SLOW_TEMPERATURE, SLOW_IDENTITY, SLOW_BACKGROUND
} slow_poll_slot_t;

typedef struct {
    slow_poll_slot_t slot;
    unsigned maintenance,displaced;
    uint32_t retry_status_batch_at, retry_ac_batch_at;
    bool split_status, retry_status, retry_alarm, split_ac, retry_ac, used_background;
} slow_poll_t;

static bool poll_slow_cycle(slow_poll_t *poll, uint32_t *next_identify)
{
    enum { BATCH_RETRY_MS = 30000, EXTRA_CONFIG = 1, EXTRA_TEMP = 2, EXTRA_GRID = 4 };
    if (poll->retry_status) {
        poll->retry_status=false;
        poll_block(0x42,1);
        return true;
    }
    if (poll->retry_ac) {
        poll->retry_ac=false;
        poll->used_background=true;
        poll_block(0x53,12);
        return true;
    }
    /* At the release cadence a split response can be followed by the
     * displaced core groups within the same two-second telemetry budget.
     * Keep every transaction on a separate turn, including these reads. */
    if(poll->displaced){
        if(poll->displaced & EXTRA_CONFIG)poll_block(0x150,16);
        else if(poll->displaced & EXTRA_TEMP)poll_block(0x330,5);
        else poll_block(0x50,3);
        poll->displaced &= poll->displaced-1U;
        return true;
    }

    /* At two requests per second, a nine-slot cycle keeps primary readings
     * within the freshness window even when blocks need to be split. */
    const slow_poll_slot_t slot=poll->slot;
    poll->slot=slot==SLOW_BACKGROUND ? SLOW_STATUS : slot+1;
    switch (slot) {
    case SLOW_STATUS:
        if (poll->split_status) poll_block(0x42,1);
        else if (poll_block(0x41,4)!=PANEL_IO_OK) {
            poll->split_status=poll->retry_status=true;
            poll->retry_status_batch_at=uptime(NULL)+BATCH_RETRY_MS;
        }
        return true;
    case SLOW_AC:
        if (poll->split_ac) poll_block(0x53,12);
        else if (poll_block(0x50,16)!=PANEL_IO_OK) {
            poll->split_ac=poll->retry_ac=true;
            poll->retry_ac_batch_at=uptime(NULL)+BATCH_RETRY_MS;
        }
        return true;
    case SLOW_BATTERY: poll_block(0x80,16); return true;
    case SLOW_ALARM: poll->retry_alarm=poll_block(0x46,4)==PANEL_IO_NAK; return true;
    case SLOW_PV: poll_block(0x96,10); return true;
    case SLOW_BATTERY_CONFIG:
        if (poll->retry_alarm) poll_block(0x46,4);
        else if (poll->split_status) poll_block(0x43,2);
        else poll_block(0x150,16);
        return true;
    case SLOW_TEMPERATURE:
        if(PANEL_3KU_READ_PERIOD_MS<=100U){
            if(poll->split_status)poll->displaced|=EXTRA_CONFIG;
            if(poll->split_status || poll->split_ac)poll->displaced|=EXTRA_TEMP;
            if(poll->split_status && poll->split_ac)poll->displaced|=EXTRA_GRID;
        }
        if (poll->split_status) poll_block(0x41,1);
        else if (poll->split_ac) poll_block(0x50,3);
        else poll_block(0x330,5);
        return true;
    case SLOW_IDENTITY:
        poll_block(0x38,2);
        *next_identify=uptime(NULL)+2000U;
        return true;
    case SLOW_BACKGROUND:
        if (poll->retry_alarm) {
            poll->retry_alarm=false;
            if (poll->split_status) poll_block(0x43,2);
            else poll_block(0x150,16);
            return true;
        }
        if (poll->used_background) {
            poll->used_background=false;
            return true;
        }
        /* Probe a rejected batch in a spare slot, leaving single reads active. */
        if (poll->split_status && (int32_t)(uptime(NULL)-poll->retry_status_batch_at)>=0) {
            poll->split_status=poll_block(0x41,4)!=PANEL_IO_OK;
            poll->retry_status_batch_at=uptime(NULL)+BATCH_RETRY_MS;
            return true;
        }
        if (poll->split_ac && (int32_t)(uptime(NULL)-poll->retry_ac_batch_at)>=0) {
            poll->split_ac=poll_block(0x50,16)!=PANEL_IO_OK;
            poll->retry_ac_batch_at=uptime(NULL)+BATCH_RETRY_MS;
            return true;
        }
        if(PANEL_3KU_READ_PERIOD_MS<=100U)return false;
        /* The slower diagnostic profile has room for only nine slots. */
        const unsigned maintenance=poll->maintenance++%4U;
        if (maintenance==0 && poll->split_status) { poll_block(0x150,16); return true; }
        if (maintenance==1 && (poll->split_status || poll->split_ac)) { poll_block(0x330,5); return true; }
        if (maintenance==2 && poll->split_status && poll->split_ac) { poll_block(0x50,3); return true; }
        return false;
    }
    return false;
}

#ifdef PANEL_USB_RTU
#include "panel_usb_bridge.inc"
#endif

#ifdef PANEL_CVTE_OTA
#include "panel_cvte_bus.inc"
#include "panel_cvte_info.inc"
#endif

static void bus_task(void *arg)
{
    (void)arg;
    /* Fast profiles: earliest deadline first. Deadlines are advanced on
     * attempts, not only on replies, so a silent block cannot monopolize TX.
     * Even temperature/config are needed by the 2 s telemetry snapshot. */
    static const struct {uint16_t start,count,period_ms;} measurements[]={
        {0x50,16,400},{0x80,16,650},{0x96,11,650},{0x150,16,950},{0x330,7,950}
    };
    enum { MEASUREMENTS=sizeof(measurements)/sizeof(measurements[0]) };
    uint32_t due[MEASUREMENTS];
    background_block_t settings[]={
        {.start=0x140,.count=5},{.start=0x2a1,.count=1},{.start=0x2a0,.count=1},
        {.start=0x350,.count=2},{.start=0x176,.count=12},{.start=0x19e,.count=3},
    };
    background_block_t diagnostics[]={
        {.start=0x410e,.count=1},{.start=0x410f,.count=1},
        {.start=0x91,.count=2},{.start=0x60,.count=16},
        {.start=0x70,.count=16},{.start=0x210,.count=2},{.start=0x218,.count=16},
    };
    const unsigned settings_count=sizeof(settings)/sizeof(settings[0]);
    const unsigned diagnostics_count=sizeof(diagnostics)/sizeof(diagnostics[0]);
    unsigned setting=0,diagnostic=0,scan=0,ota_diagnostic=0,query_gap=0,background_gap=0;
    unsigned diagnostic_due=0;
    panel_deep_scan_t deep={0};
    uint32_t split_until=0,split_context=0;
    bool split_live=false;
    unsigned split_extra=0;
    bool identify=true;
    slow_poll_t slow={0};
    uint32_t next_status=uptime(NULL),next_poll=next_status;
    uint32_t next_identify=next_status;
    for(unsigned i=0;i<MEASUREMENTS;i++)due[i]=next_status;
    panel_control_io_t io={NULL,uptime,sleep_ms,read_regs,write_reg,publish};
    for(;;) {
        atomic_store(&s_tick,uptime(NULL));
        poll_uart_events();
#ifdef PANEL_CVTE_OTA
        uint32_t before_cvte=s_live.context_generation;
        if(cvte_owner_step())continue;
        if(before_cvte!=s_live.context_generation){
            reset_background(settings,settings_count);
            reset_background(diagnostics,diagnostics_count);
            setting=diagnostic=query_gap=background_gap=diagnostic_due=ota_diagnostic=0;
            identify=true;slow=(slow_poll_t){0};
            next_status=next_poll=next_identify=uptime(NULL);
            for(unsigned i=0;i<MEASUREMENTS;i++)due[i]=next_status;
        }
#endif
#ifdef PANEL_USB_RTU
        if(atomic_load(&usb_installed)){
            if(panel_bus_usb_upgrading()){
                if(!usb_upgrade_step()){
                    reset_background(settings,settings_count);
                    reset_background(diagnostics,diagnostics_count);
                    setting=diagnostic=query_gap=background_gap=diagnostic_due=ota_diagnostic=0;
                    identify=true;slow=(slow_poll_t){0};
                    next_status=next_poll=next_identify=uptime(NULL);
                    for(unsigned i=0;i<MEASUREMENTS;i++)due[i]=next_status;
                }
                vTaskDelay(pdMS_TO_TICKS(1));
                continue;
            }
            if(usb_normal_step()){
                vTaskDelay(pdMS_TO_TICKS(1));
                continue;
            }
        }
#endif
        log_link_health();
        if(atomic_load(&s_quiet)) {
            /* Never replay a user's old write after a long upgrade/quiet
             * interval. The controller may have changed while disconnected. */
            if(panel_control_cancel(&s_control,&s_live,&io))complete();
            if(scan){s_live.scan_matches=0;s_live.scan_mode=0;s_live.scan_round=0;scan=0;s_live.scanning=false;s_target=s_live.config.address;s_timeout=350;
                s_live.write_state=PANEL_WRITE_REJECTED;s_live.exception=0;complete();}
            queued_command_t cancelled;
            if(xQueueReceive(s_commands,&cancelled,0)==pdTRUE){
                s_active_sequence=cancelled.sequence;s_active_type=cancelled.command.type;
                s_live.write_address=cancelled.command.address;s_live.write_value=cancelled.command.value;
                s_live.write_state=PANEL_WRITE_REJECTED;s_live.exception=0;complete();
            }
            ota_diagnostic=0;atomic_store(&s_diag_request,false);
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        queued_command_t request;
        if(!panel_control_active(&s_control) && xQueueReceive(s_commands,&request,0)==pdTRUE) {
            panel_command_t command=request.command;
            if(scan && command.type==PANEL_CMD_SCAN_CANCEL)
                panel_result_record(&s_live,s_active_sequence,PANEL_WRITE_IDLE,0);
            s_active_sequence=request.sequence;s_active_type=command.type;
            if(command.type==PANEL_CMD_SCAN_CANCEL) {
                s_live.scan_matches=0;s_live.scan_mode=0;s_live.scan_round=0;s_live.scan_found=0;
                s_live.scanning=false;scan=0;s_target=s_live.config.address;s_timeout=350;
                s_live.write_state=PANEL_WRITE_IDLE;s_live.exception=0;
                complete();next_status=next_poll=uptime(NULL);
            } else if(command.type==PANEL_CMD_SCAN) {
                deep=(panel_deep_scan_t){0};
                s_live.scan_round=command.deep_scan?1:0;s_live.scan_matches=0;s_live.scan_mode=0;
                scan=1;s_live.scanning=true;s_live.scan_address=1;s_live.scan_found=0;
                s_live.write_state=PANEL_WRITE_IDLE;
                publish(NULL,&s_live);
            } else {
                if(s_live.scanning) { s_live.scanning=false;scan=0;s_timeout=350; }
                s_target=s_live.config.address;
                if(command.type==PANEL_CMD_CONFIG){
                    if(request.context!=s_live.context_generation){
                        s_live.write_state=PANEL_WRITE_REJECTED;complete();continue;
                    }
                    uint32_t previous_context=s_live.context_generation;
                    change_config(command.config);
                    if(s_live.context_generation!=previous_context){
                        reset_background(settings,settings_count);
                        reset_background(diagnostics,diagnostics_count);
                        setting=diagnostic=query_gap=background_gap=0;
                        for(unsigned i=0;i<MEASUREMENTS;i++)due[i]=uptime(NULL);
                        diagnostic_due=0;
                        slow=(slow_poll_t){0};
                    }
                    identify=true;ota_diagnostic=0;atomic_store(&s_diag_request,false);complete();
                }
                else if(command.type==PANEL_CMD_WRITE){
                    if(request.context!=s_live.context_generation){
                        s_live.write_state=PANEL_WRITE_REJECTED;s_live.exception=0;complete();
                    }else if(!panel_control_begin(&s_control,&s_live,command.address,command.value,&io))complete();
                }
                next_status=next_poll=uptime(NULL);
            }
        }
        /* One confirmation transaction per turn leaves the regular measurement
         * and alarm polling below active during the inverter's processing wait. */
        const panel_profile_t profile = s_live.config.profile_override == PANEL_PROFILE_UNKNOWN
            ? s_live.detected_profile : s_live.config.profile_override;
        const bool slow_reads = profile==PANEL_PROFILE_3KU || profile==PANEL_PROFILE_UNKNOWN;
#ifdef PANEL_BMS_GATEWAY_ENABLED
        if(s_control.stage==PANEL_CONTROL_WRITE && s_control.reg==0x411e &&
           gateway_write_obsolete(s_active_sequence,s_control.value) &&
           panel_control_cancel(&s_control,&s_live,&io))complete();
#endif
        if(panel_control_active(&s_control) && (slow_reads || (int32_t)(uptime(NULL)-next_status)<0) &&
           panel_control_tick(&s_control,&s_live,&io))complete();
        if(scan) {
            bool extended=s_live.scan_round!=0;
            s_live.scan_address=(uint8_t)scan;s_target=(uint8_t)scan;s_timeout=extended?450U:150U;
            uint16_t reg=0x42,count=1,values[4]={0};uint8_t exception=0;
            if(extended)deep_request(&deep,&reg,&count);
            bool ok=read_regs(NULL,reg,count,values,&exception)==PANEL_IO_OK;
            if(extended){
                if(deep_accept(&deep,&s_live,scan,ok,values))scan++;
            }else if(ok && values[0]<=10){
                s_live.scan_found=(uint8_t)scan;
                ESP_LOGI(TAG,"SCAN found address=%u status=%u",scan,values[0]);
                scan=248;
            }else scan++;
            s_live.now_ms=uptime(NULL);
            if(scan>(extended?9U:247U)){
                scan=0;s_live.scanning=false;s_live.scan_round=0;
                s_target=s_live.config.address;s_timeout=350;
                split_live=false;identify=true;
                complete();next_status=next_poll=uptime(NULL);
            }else{
                s_live.scan_address=(uint8_t)scan;
                publish(NULL,&s_live);
            }
        } else {
            uint32_t now=uptime(NULL);
            if(identify && !panel_control_active(&s_control)){
                identify=false;
                poll_block(0x38,2);
                next_identify=uptime(NULL)+1000U;
            } else if(slow_reads && (int32_t)(now-next_poll)>=0 && poll_slow_cycle(&slow,&next_identify)) {
                next_poll=uptime(NULL)+40;
            } else if(!slow_reads && (int32_t)(now-next_status)>=0) {
                /* Alarm acquisition is independent of all live measurements,
                 * version words and the optional parallel-state register0045. */
                bool six=profile==PANEL_PROFILE_6KU_PARALLEL ||
                    (profile==PANEL_PROFILE_6KU && s_live.detected_profile==PANEL_PROFILE_6KU_PARALLEL);
                if(!six || split_context!=s_live.context_generation || (int32_t)(now-split_until)>=0)
                    split_live=false;
                panel_io_result_t batch=split_live?PANEL_IO_ERROR:poll_block(0x41, 4);
                if(six && batch!=PANEL_IO_OK){
                    /* After a failure, check 0042 separately and alternate
                     * one extra word per cycle. Keep alarm acquisition bounded. */
                    if(!split_live){split_context=s_live.context_generation;split_until=now+15000U;}
                    split_live=true;
                    if(poll_block(0x42,1)==PANEL_IO_OK){
                        static const uint8_t extra[]={0x43,0x44,0x41};
                        poll_block(extra[split_extra],1);
                        split_extra=(split_extra+1U)%3U;
                    }else split_live=false;
                }else if(batch==PANEL_IO_NAK && poll_realtime(0x42, 1)==PANEL_IO_OK){
                    poll_realtime(0x43, 2);
                    poll_block(0x41, 1);
                }
                poll_realtime(0x46, 4);
                next_status = uptime(NULL) + 400U;
            } else if((int32_t)(now-next_poll)>=0) {
                bool polled_background=false;
                unsigned block=0;
                for(unsigned i=1;i<MEASUREMENTS;i++)
                    if((int32_t)(due[i]-due[block])<0)block=i;
                /* A lengthy settings timeout can make multiple blocks due at
                 * once. Drain these before the next optional transaction.
                 * Reserve room for wire latency on slower links. */
                uint32_t reserve=s_live.uart_diagnostics.response_ms;
                if(reserve<60U)reserve=60U;
                if(reserve>200U)reserve=200U;
                bool urgent=(int32_t)(now+reserve-due[block])>=0;
                /* Even under sustained load, permit one maintenance read per
                 * six measured groups. Identity has its own expiry and is also
                 * a prerequisite for subsequent controls. */
                bool identity_due=(int32_t)(now-next_identify)>=0;
                if((slow_reads || (background_gap && (!urgent || identity_due || background_gap>=6U))) &&
                   !panel_control_active(&s_control)){
                    if((int32_t)(now-next_identify)>=0){
                        poll_block(0x38,2);
                        next_identify=uptime(NULL)+2000U;
                        polled_background=true;
#ifdef PANEL_BMS_GATEWAY_ENABLED
                    }else if(service_bms_gateway(&io)){
                        polled_background=true;
                    }else if(poll_battery_page()){
                        polled_background=true;
#endif
#ifdef PANEL_CVTE_OTA
                    }else if(cvte_poll_version(now)){
                        polled_background=true;
#endif
                    }else if((slow_reads || query_gap>=2) && service_settings_query(&io)){
                        query_gap=0;polled_background=true;
                    }else if(diagnostic_due>=2U || (slow_reads && (ota_diagnostic || atomic_load(&s_diag_request)))){
                        diagnostic_due=0;
                        /* An explicit OTA diagnostic request still advances one
                         * register group at a time through the same slot. */
                        if(ota_diagnostic || atomic_exchange(&s_diag_request,false)){
                            static const uint16_t regs[]={0x4090,0x4092,0x4095};
                            uint16_t values[14];uint8_t exception=0;
                            if(read_regs(NULL,regs[ota_diagnostic],ota_diagnostic==2?14:1,values,&exception)==PANEL_IO_OK){
                                if(ota_diagnostic==0)s_live.ota_error=values[0];
                                else if(ota_diagnostic==1)s_live.ota_run=values[0];
                                else memcpy(s_live.ota_info,values,sizeof(values));
                                s_live.ota_valid|=(uint8_t)(1U<<ota_diagnostic);
                                s_live.ota_updated_ms[ota_diagnostic]=uptime(NULL);
                            }
                            ota_diagnostic=(ota_diagnostic+1U)%3U;publish(NULL,&s_live);
                            polled_background=true;
                        }else{
                            polled_background=poll_background(diagnostics,diagnostics_count,&diagnostic,now);
                        }
                    }
                    if(!polled_background && !slow_reads && !urgent && (int32_t)(next_status-now)>(int32_t)reserve &&
                       !ota_diagnostic && !atomic_load(&s_diag_request) && diagnostic_due<2U)
                        polled_background=poll_parallel(now);
                    if(!polled_background){
                        polled_background=poll_background(settings,settings_count,&setting,now);
                        /* A page of silent registers must still leave slots
                         * for cached settings, even after a catch-up burst. */
                        if(polled_background){
                            if(query_gap<2)query_gap++;
                            diagnostic_due++;
                        }
                    }
                }
                if(!slow_reads && !polled_background){
                    poll_realtime(measurements[block].start,measurements[block].count);
                    /* A slow link is already saturated by one pass. Rotate all
                     * telemetry groups equally to keep the full sample coherent. */
                    due[block]=uptime(NULL)+(reserve>=85U?650U:measurements[block].period_ms);
                }
                if(polled_background)background_gap=0;
                else if(background_gap<6U)background_gap++;
                next_poll=uptime(NULL)+(slow_reads?40U:10U);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

esp_err_t panel_bus_start(void)
{
    if(s_running)return ESP_OK;
    s_live.context_generation=1;atomic_store(&s_context_generation,1);
    s_live.config=(panel_config_t){.address=CONFIG_PANEL_SLAVE_ADDRESS,.baud=CONFIG_PANEL_BAUD,.wiring=PANEL_WIRING_HARDWARE};
    (void)config_store(&s_live.config,false);
    panel_profile_t factory_profile=(panel_profile_t)CONFIG_PANEL_FACTORY_PROFILE;
    s_live.profile_locked=panel_profile_supported(factory_profile);
    if(s_live.profile_locked)s_live.config.profile_override=factory_profile;
    s_target=s_live.config.address;
    esp_err_t err=configure_uart(&s_live.config);
    if(err!=ESP_OK)return err;
    err=uart_set_pin(UART_NUM_0,1,0,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE);
    if(err!=ESP_OK)return err;
    err=uart_driver_install(UART_NUM_0,2048,0,UART_EVENT_QUEUE_LENGTH,&s_uart_events,0);
    if(err!=ESP_OK)return err;
    s_lock=xSemaphoreCreateMutex();s_commands=xQueueCreate(1,sizeof(queued_command_t));
    if(!s_lock || !s_commands){
        if(s_commands){vQueueDelete(s_commands);s_commands=NULL;}
        if(s_lock){vSemaphoreDelete(s_lock);s_lock=NULL;}
        uart_driver_delete(UART_NUM_0);s_uart_events=NULL;return ESP_ERR_NO_MEM;
    }
    publish(NULL,&s_live);
    if(xTaskCreate(bus_task,"modbus_owner",6144,NULL,5,NULL)!=pdPASS){
        vQueueDelete(s_commands);s_commands=NULL;vSemaphoreDelete(s_lock);s_lock=NULL;
        uart_driver_delete(UART_NUM_0);s_uart_events=NULL;return ESP_ERR_NO_MEM;
    }
    s_running=true;
    ESP_LOGI(TAG,"UART0 TX=1 RX=0 invert=%s %lu 8%c1 addr=%u 3ku_read_ms=%u; no startup writes",
             "off",(unsigned long)s_live.config.baud,
             "NEO"[s_live.config.parity],s_target,(unsigned)PANEL_3KU_READ_PERIOD_MS);
    return ESP_OK;
}
