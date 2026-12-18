/* Full direct compatibility layer: inverter UART0 belongs only to panel_bus.
 * UART1 retains the original BMS polling, identity and raw BMS IAP transport.
 * There is no private DSP startup/configuration replay in this product. */
#include "arm_poll.h"
#include "direct_protocol.h"
#include "bms_bbj_frame.h"
#ifdef PANEL_BMS_GATEWAY_ENABLED
#include "bms_gateway_codec.h"
#include "panel_usb_mode.h"
#endif
#include "direct_link.h"
#include "full_modbus_map.h"
#include "full_write_result.h"
#include "panel_bms_protocol.h"
#include "panel_bms_summary.h"
#include "panel_preferences.h"
#include "panel_bus.h"
#include "panel_bms_guard.h"
#include "panel_bms_manager.h"
#include "ota_service.h"
#include "panel_energy.h"
#include "panel_health.h"
#include "panel_modbus.h"
#include "cs_protocol.h"
#include "config.h"
#include "mqtt_handler.h"
#include <limits.h>
#include <string.h>
#include <stdio.h>
#include <stdatomic.h>
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#if PANEL_BMS_DIAGNOSTIC
#include "freertos/queue.h"
static QueueHandle_t s_bms_uart_events;
#endif
#include "nvs.h"

#define BMS_PORT UART_NUM_1
#define BMS_BAUD 9600
#define BMS_POLL_INTERVAL_MS 500U
#define LINK_STALE_MS 120000U

RunParamDef g_run_param;
OnlyReadDataDef g_only_read;
ReadWiteDataDef g_read_write;
uint16_t g_ctrl_param[CTRL_PARAM_COUNT];
arm_link_stat_t g_arm_stat;
static const char *TAG="modbus_direct";
static SemaphoreHandle_t s_lock;
static atomic_bool s_quiet,s_bms_started,s_bridge_started,s_iap_busy;
static atomic_uint s_bms_tick,s_bridge_tick;
/* Low bit selects the protocol. The full value identifies one selection. */
static atomic_uint s_bms_mode;
static atomic_uint s_bms_failed_mode=UINT_MAX;
static atomic_uint s_bms_detection;
static TaskHandle_t s_bms_owner;
static TaskHandle_t s_bridge_owner;
typedef struct {
    uint16_t problem,raw;
    uint32_t age,context;
    int state;
    bool valid;
} data_diagnostic_t;
/* Plain data only on the 3KB bridge stack; main_loop owns formatting. */
static data_diagnostic_t s_data_diagnostic;
/* One shared cached bus snapshot; all access is serialized by s_lock. */
static panel_snapshot_t s_mb;
static uint32_t s_context_generation;
uint32_t full_link_context_generation(void){return panel_bus_context_generation();}
static direct_bms_measurement_t s_bms;
static uint32_t s_bms_last_ms;
static direct_bms_summary_t s_bms_summary;
static direct_bms_identity_t s_bms_identity;
static bool s_bms_identity_pending;
static uint8_t s_bms_identity_next;
static uint32_t s_bms_identity_last_ms,s_bms_identity_generation;
#ifdef PANEL_BMS_GATEWAY_ENABLED
static bool s_bms_mode_saved;
static atomic_bool s_gateway_sample_valid;
static portMUX_TYPE s_bms_snapshot_lock = portMUX_INITIALIZER_UNLOCKED;
#endif

panel_bms_protocol_t panel_bms_protocol_get(void)
{
    return (panel_bms_protocol_t)(atomic_load(&s_bms_mode)&3U);
}

bool panel_bms_probe_failed(void)
{
    return atomic_load(&s_bms_failed_mode)==atomic_load(&s_bms_mode);
}

panel_bms_detection_t panel_bms_detection(void)
{
    return atomic_load(&s_bms_detection);
}

bool panel_bms_detect_start(void)
{
#if PANEL_BMS_DIAGNOSTIC
    return false;
#else
    if(!atomic_load(&s_bms_started) || !arm_poll_take_param())return false;
    bool ready=!atomic_load(&s_iap_busy) && !atomic_load(&s_quiet) &&
        panel_bms_detection()!=PANEL_BMS_DETECT_RUNNING;
    if(ready){
#ifdef PANEL_BMS_GATEWAY_ENABLED
        atomic_store(&s_gateway_sample_valid,false);
        panel_bus_bms_gateway_uncertain();
#endif
        atomic_store(&s_bms_detection,PANEL_BMS_DETECT_RUNNING);
    }
    arm_poll_give_param();
    return ready;
#endif
}

static void bms_protocol_load(void)
{
#if !PANEL_BMS_DIAGNOSTIC
    nvs_handle_t h;
    uint8_t saved;
    if(nvs_open("direct_ui",NVS_READONLY,&h)!=ESP_OK)return;
    if(nvs_get_u8(h,"bms_protocol",&saved)==ESP_OK && saved<PANEL_BMS_PROTOCOL_COUNT){
        atomic_store(&s_bms_mode,saved);
#ifdef PANEL_BMS_GATEWAY_ENABLED
        s_bms_mode_saved=true;
#endif
    }
    nvs_close(h);
#endif
}

#if !PANEL_BMS_DIAGNOSTIC
static bool bms_protocol_save_locked(panel_bms_protocol_t protocol)
{
    const bool same=panel_bms_protocol_get()==protocol;
#ifdef PANEL_BMS_GATEWAY_ENABLED
    if(same && s_bms_mode_saved)return true;
#else
    if(same)return true;
#endif
    nvs_handle_t h;
    if(nvs_open("direct_ui",NVS_READWRITE,&h)!=ESP_OK)return false;
    bool saved=nvs_set_u8(h,"bms_protocol",(uint8_t)protocol)==ESP_OK && nvs_commit(h)==ESP_OK;
    nvs_close(h);
    if(!saved)return false;
#ifdef PANEL_BMS_GATEWAY_ENABLED
    s_bms_mode_saved=true;
    if(same)return true;
#endif
#ifdef PANEL_BMS_GATEWAY_ENABLED
    portENTER_CRITICAL(&s_bms_snapshot_lock);
#endif
    s_bms_last_ms=0;
#ifdef PANEL_BMS_GATEWAY_ENABLED
    portEXIT_CRITICAL(&s_bms_snapshot_lock);
    panel_bus_bms_gateway_uncertain();
#endif
    s_bms_summary.acquired=false;
    memset(&s_bms_identity,0,sizeof(s_bms_identity));
    s_bms_identity_pending=false;
    s_bms_identity_next=0;
    s_bms_identity_last_ms=0;
    s_bms_identity_generation++;
    unsigned mode=atomic_load(&s_bms_mode);
    atomic_store(&s_bms_mode,((mode&~3U)+4U)|(unsigned)protocol);
    return true;
}
#endif

bool panel_bms_protocol_set(panel_bms_protocol_t protocol)
{
    if((unsigned)protocol>=PANEL_BMS_PROTOCOL_COUNT)return false;
#if PANEL_BMS_DIAGNOSTIC
    return protocol==PANEL_BMS_BBJ;
#else
    if(!arm_poll_take_param())return false;
    bool saved=!atomic_load(&s_iap_busy) && !atomic_load(&s_quiet) &&
        panel_bms_detection()!=PANEL_BMS_DETECT_RUNNING && bms_protocol_save_locked(protocol);
    if(saved)atomic_store(&s_bms_detection,PANEL_BMS_DETECT_IDLE);
    arm_poll_give_param();
    return saved;
#endif
}
static direct_dsp_status_t s_status;
static bool s_status_valid;
static uint32_t s_status_last_ms,s_measurement_last_ms,s_last_utc_ms;
static uint16_t s_config[DIRECT_DSP_CONFIG_COUNT];
static bool s_config_valid[DIRECT_DSP_CONFIG_COUNT];
static uint16_t s_local[3]={1,0,1};
static uint32_t s_revision=1,s_observation_sequence;
static uint16_t s_system_flags;
static bool s_system_flags_valid;
static arm_write_result_cb_t s_write_cb[2];
static arm_ctrl_snapshot_cb_t s_ctrl_cb;
static atomic_int s_ui_write_result=-3;
static struct {
    bool pending,completed,cloud;
    uint16_t index,value;
    uint32_t sequence;
    int result;
} s_write;

typedef struct {
    direct_iap_image_t image;
    direct_iap_io_t source;
    SemaphoreHandle_t done;
    direct_iap_result_t result;
    atomic_uint progress_bytes;
    atomic_bool progress_pending;
} iap_job_t;
static iap_job_t *s_iap_pending;

static uint32_t now_ms(void){return (uint32_t)(esp_timer_get_time()/1000);}
static int local_slot(uint16_t index){return index==14?0:index==15?1:index==41?2:-1;}
static void local_load(void)
{
    panel_preferences_t preferences;
    if(!panel_preferences_get(&preferences))return;
    s_local[0]=preferences.alarm;s_local[1]=preferences.blank;s_local[2]=preferences.buzzer;
}
static bool local_save(const uint16_t values[3])
{
    panel_preferences_t preferences={.alarm=values[0],.blank=values[1],.buzzer=values[2]};
    return panel_preferences_update(&preferences,PANEL_PREF_LOCAL);
}
static bool cached_context_current(void)
{return s_context_generation==panel_bus_context_generation();}
bool panel_energy_sample(panel_energy_sample_t *out)
{
    if(!arm_poll_take_param())return false;
    s_mb.now_ms=now_ms();
    bool ok=!atomic_load(&s_quiet) && cached_context_current() && panel_energy_extract(&s_mb,out);
    arm_poll_give_param();
    return ok;
}
static bool read_config_locked(uint16_t index,bool wire,uint16_t *value)
{return cached_context_current() && full_mb_read_config(&s_mb,index,wire,value);}
static void update_config_locked(void)
{
    bool changed=false;
    s_mb.now_ms=now_ms();
    for(unsigned i=0;i<DIRECT_DSP_CONFIG_COUNT;i++){
        uint16_t native=0,wire=0;
        int local=local_slot((uint16_t)i);
        bool known=local>=0 || read_config_locked((uint16_t)i,false,&native);
        if(local>=0)native=s_local[local];
        if(known!=s_config_valid[i] || (known && native!=s_config[i]))changed=true;
        s_config_valid[i]=known;s_config[i]=known?native:0;
        if(i<CTRL_PARAM_COUNT){
            bool wire_known=local>=0 || read_config_locked((uint16_t)i,true,&wire);
            if(local>=0)wire=i==15?(uint16_t)(1U-native):native;
            g_ctrl_param[i]=wire_known?wire:0;
        }
    }
    uint16_t flags=0;
    bool have_flags=cached_context_current() && panel_fresh(&s_mb,0x351) &&
        panel_value(&s_mb,0x351,&flags) && flags!=0xffff;
    flags&=0x08b0; /* Saving, auto frequency, battery open alarm and mute. */
    if(have_flags!=s_system_flags_valid || (have_flags && flags!=s_system_flags))changed=true;
    s_system_flags=flags;
    s_system_flags_valid=have_flags;
    if(changed){if(s_revision!=UINT32_MAX)s_revision++;s_observation_sequence++;}
    g_read_write.CtrlParamAlterTime=s_revision;
}
void full_ui_reload_local_preferences(void)
{
    if(!s_lock)return;
    xSemaphoreTake(s_lock,portMAX_DELAY);local_load();update_config_locked();xSemaphoreGive(s_lock);
}

static void log_bridge_diagnostics(const data_diagnostic_t *d)
{
    static uint32_t next_diagnostic;
    static int previous_data_state=-1;
    if(!d->valid)return;
    if(d->state!=previous_data_state || (int32_t)(now_ms()-next_diagnostic)>=0){
        static const char *const names[]={"READY","MISSING","STALE","INVALID","PAUSED"};
        unsigned free_stack=s_bridge_owner?(unsigned)uxTaskGetStackHighWaterMark(s_bridge_owner):0;
        ESP_LOGI(TAG,"INV_DATA %s problem_reg=%04X raw=%04X age_ms=%lu context=%lu bridge_stack_free=%u",
            names[d->state],d->problem,d->raw,(unsigned long)d->age,(unsigned long)d->context,free_stack);
        previous_data_state=d->state;next_diagnostic=now_ms()+10000;
    }
}

static panel_bms_guard_t battery_guard;
static panel_bms_manager_t battery_manager;
static panel_health_t health;
void panel_stack_watermarks(uint32_t *bridge,uint32_t *bms)
{
    *bridge=s_bridge_owner?uxTaskGetStackHighWaterMark(s_bridge_owner):0;
    *bms=s_bms_owner?uxTaskGetStackHighWaterMark(s_bms_owner):0;
}
bool panel_health_read(panel_health_t *out)
{
    if(!out || !s_lock || xSemaphoreTake(s_lock,0)!=pdTRUE)return false;
    bool ok=cached_context_current() && health.context==s_context_generation;
    if(ok)*out=health;
    xSemaphoreGive(s_lock);
    return ok;
}

static void bridge_task(void *arg)
{
    (void)arg;
    for(;;){
        atomic_store(&s_bridge_tick,now_ms());
        bool upgrading=false;
        bool paused=!ota_service_try_get_panel_status(NULL,&upgrading,NULL) || upgrading;
        if(xSemaphoreTake(s_lock,pdMS_TO_TICKS(100))==pdTRUE){
            if(panel_bus_snapshot(&s_mb)){
                if(s_context_generation!=s_mb.context_generation){
                    s_context_generation=s_mb.context_generation;
                    memset(&g_run_param,0,sizeof(g_run_param));
                    memset(&s_status,0,sizeof(s_status));
                    s_measurement_last_ms=0;s_status_last_ms=0;s_status_valid=false;
                    g_arm_stat.last_rx_ms=0;g_arm_stat.connected=false;
                }
                RunParamDef run;uint32_t received=0;
                if(full_mb_measurement(&s_mb,&run,&received)){
                    g_run_param=run;s_measurement_last_ms=received;
                }
                /* Reachability is a recent valid inverter status reply, not
                 * completion of every register needed by legacy telemetry. */
                if(panel_online(&s_mb)){
                    g_arm_stat.last_rx_ms=panel_stamp(&s_mb,0x42);g_arm_stat.connected=true;
                }
                s_status_valid=full_mb_status(&s_mb,&s_status,&s_status_last_ms);
                data_diagnostic_t d={.raw=0xffff,.age=UINT32_MAX,.context=s_context_generation,.valid=true};
                d.state=atomic_load(&s_quiet)?4:(int)full_mb_measurement_check(&s_mb,&d.problem);
                if(d.state==0){d.raw=0;d.age=0;}
                else if(panel_value(&s_mb,d.problem,&d.raw))d.age=s_mb.now_ms-panel_stamp(&s_mb,d.problem);
                s_data_diagnostic=d;
                g_arm_stat.poll_count=s_mb.polls;g_arm_stat.err_count=s_mb.errors;
                update_config_locked();
                bool quiet=atomic_load(&s_quiet) || atomic_load(&s_iap_busy) || direct_dsp_boot_active();
                panel_bms_guard_tick(&battery_guard,&s_mb,s_bms_last_ms,quiet || upgrading);
                paused=paused || quiet;
                bool read_only=false,gateway=false;
#ifdef PANEL_BMS_GATEWAY_ENABLED
                read_only=panel_usb_mode_get()==PANEL_USB_READ_ONLY;
                gateway=panel_usb_gateway_active();
#ifdef PANEL_BMS_VOLTAGE_TEST
                read_only=true; /* Never sync charge settings from the unrelated 48 V pack. */
#endif
#endif
                panel_bms_manage(&battery_manager,&s_mb,&s_bms,s_bms_last_ms,atomic_load(&s_bms_mode),
                    paused || battery_guard.pending,panel_bms_detection()==PANEL_BMS_DETECT_RUNNING,
                    read_only || panel_bms_protocol_get()==PANEL_BMS_JBD_A14,gateway);
                panel_health_observe(&health,&s_mb);
                health.stop=battery_guard.result;health.flow=battery_guard.flow;
                if(s_write.pending){
                    const panel_result_t *receipt=panel_result_find(&s_mb,s_write.sequence);
                    bool ours=receipt!=NULL;
                    bool superseded=(int32_t)(s_mb.command_sequence-s_write.sequence)>0;
                    if(ours || (superseded && !s_mb.command_busy)){
                        s_write.pending=false;s_write.completed=true;
                        /* A later command can replace the shared outcome. Never
                         * acknowledge that later receipt as this request's ACK. */
                        s_write.result=full_write_result(receipt?receipt->state:PANEL_WRITE_UNCERTAIN,ours);
                        if(!s_write.cloud)atomic_store(&s_ui_write_result,
                            ours && receipt->state==PANEL_WRITE_PROCESSED?2:s_write.result);
                        if(s_write.result && s_write.result!=FULL_WRITE_PROTOCOL_ACCEPTED)g_arm_stat.ctrl_err++;
                    }
                }
            }
            xSemaphoreGive(s_lock);
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

/* BMS IAP callbacks are called only by the BMS UART owner. The submitting OTA
 * task owns the job storage until done is signalled; progress is relayed there. */
static void iap_heartbeat(void){atomic_store(&s_bms_tick,now_ms());}
static bool iap_read(void *context,size_t offset,uint8_t *bytes,size_t count)
{
    iap_job_t *job=context;iap_heartbeat();
    return job->source.read_image(job->source.context,offset,bytes,count);
}
static bool iap_send(void *context,const uint8_t *bytes,size_t count)
{
    (void)context;
    if(!count)return true;
    uint32_t started=now_ms();
    unsigned timeout=(unsigned)(((uint64_t)count*10000U+BMS_BAUD-1U)/BMS_BAUD)+500U;
    bool written=uart_write_bytes(BMS_PORT,bytes,count)==(int)count;
    while(written){
        iap_heartbeat();unsigned elapsed=now_ms()-started;
        if(elapsed>=timeout)break;
        unsigned slice=timeout-elapsed;if(slice>25)slice=25;
        esp_err_t err=uart_wait_tx_done(BMS_PORT,pdMS_TO_TICKS(slice));
        if(err==ESP_OK)return true;
        if(err!=ESP_ERR_TIMEOUT)break;
    }
    return false;
}
static size_t iap_receive(void *context,uint8_t *bytes,size_t count,unsigned timeout)
{
    (void)context;uint32_t started=now_ms();
    do{
        iap_heartbeat();unsigned elapsed=now_ms()-started;
        unsigned slice=elapsed>=timeout?0:timeout-elapsed;if(slice>25)slice=25;
        int n=uart_read_bytes(BMS_PORT,bytes,count,pdMS_TO_TICKS(slice));
        if(n>0)return (size_t)n;
    }while(now_ms()-started<timeout);
    return 0;
}
static void iap_delay(void *context,unsigned ms)
{
    (void)context;
    while(ms){unsigned slice=ms>25?25:ms;iap_heartbeat();vTaskDelay(pdMS_TO_TICKS(slice));ms-=slice;}
    iap_heartbeat();
}
static void iap_flush(void *context){(void)context;iap_heartbeat();uart_flush_input(BMS_PORT);}
static uint32_t iap_now(void *context){(void)context;return now_ms();}
static bool iap_cancelled(void *context)
{iap_job_t *job=context;return job->source.cancelled && job->source.cancelled(job->source.context);}
static void iap_progress(void *context,size_t done,size_t total)
{
    (void)total;iap_job_t *job=context;iap_heartbeat();
    atomic_store(&job->progress_bytes,(unsigned)done);atomic_store(&job->progress_pending,true);
}
enum { BMS_TX_NORMAL_BYTES=2048, BMS_TX_IAP_BYTES=8192 };
static bool bms_uart_setup(int tx_buffer_bytes);

static bool iap_owner_step(void)
{
    if(!uart_is_driver_installed(BMS_PORT) && !bms_uart_setup(BMS_TX_NORMAL_BYTES)){
        vTaskDelay(pdMS_TO_TICKS(1000));
        return true;
    }
    iap_job_t *job=NULL;
    if(xSemaphoreTake(s_lock,pdMS_TO_TICKS(20))==pdTRUE){job=s_iap_pending;s_iap_pending=NULL;xSemaphoreGive(s_lock);}
    if(!job)return false;
    direct_iap_io_t io={.read_image=iap_read,.send=iap_send,.receive=iap_receive,.delay=iap_delay,
        .cancelled=iap_cancelled,.flush=iap_flush,.progress=iap_progress,.context=job,.now_ms=iap_now};
    bool drained=uart_wait_tx_done(BMS_PORT,pdMS_TO_TICKS(1000))==ESP_OK;
    job->result=DIRECT_IAP_TX_FAILED;
    if(drained && uart_driver_delete(BMS_PORT)==ESP_OK){
        if(bms_uart_setup(BMS_TX_IAP_BYTES)){
            iap_flush(job);
            job->result=direct_iap_run_legacy(&job->image,&io);
            iap_flush(job);
            uart_driver_delete(BMS_PORT);
        }else{
            job->result=DIRECT_IAP_NO_MEMORY;
        }
        if(!uart_is_driver_installed(BMS_PORT) && !bms_uart_setup(BMS_TX_NORMAL_BYTES))
            ESP_LOGW(TAG,"BMS UART1 restore failed, retrying");
    }
    xSemaphoreTake(s_lock,portMAX_DELAY);
#ifdef PANEL_BMS_GATEWAY_ENABLED
    portENTER_CRITICAL(&s_bms_snapshot_lock);
#endif
    s_bms_last_ms=0; /* A fresh application response is needed after restart. */
#ifdef PANEL_BMS_GATEWAY_ENABLED
    portEXIT_CRITICAL(&s_bms_snapshot_lock);
    panel_bus_bms_gateway_uncertain();
#endif
    atomic_store(&s_bms_failed_mode,UINT_MAX);
    xSemaphoreGive(s_lock);
    iap_heartbeat();
    xSemaphoreGive(job->done);
    return true;
}

direct_iap_result_t direct_link_run_iap(const direct_iap_image_t *image,const direct_iap_io_t *source)
{
    if(!image || !source || !source->read_image || image->target!=DIRECT_IAP_BMS ||
       !s_lock || xTaskGetCurrentTaskHandle()==s_bms_owner)return DIRECT_IAP_INCOMPATIBLE;
    if(!atomic_load(&s_bms_started))return DIRECT_IAP_NOT_READY;
    bool expected=false;
    if(!atomic_compare_exchange_strong(&s_iap_busy,&expected,true))return DIRECT_IAP_BUSY;
    iap_job_t job={.image=*image,.source=*source};
    atomic_init(&job.progress_bytes,0);atomic_init(&job.progress_pending,false);
    job.done=xSemaphoreCreateBinary();
    if(!job.done){atomic_store(&s_iap_busy,false);return DIRECT_IAP_NO_MEMORY;}
    xSemaphoreTake(s_lock,portMAX_DELAY);
    if(panel_bms_protocol_get()!=PANEL_BMS_BBJ){
        xSemaphoreGive(s_lock);vSemaphoreDelete(job.done);atomic_store(&s_iap_busy,false);
        return DIRECT_IAP_INCOMPATIBLE;
    }
    if(s_write.pending || panel_bms_detection()==PANEL_BMS_DETECT_RUNNING){
        xSemaphoreGive(s_lock);vSemaphoreDelete(job.done);atomic_store(&s_iap_busy,false);return DIRECT_IAP_BUSY;
    }
    bool was_quiet=atomic_exchange(&s_quiet,true);
    panel_bus_set_quiet(true);
    s_iap_pending=&job;
    xSemaphoreGive(s_lock);
    for(;;){
        bool done=xSemaphoreTake(job.done,pdMS_TO_TICKS(25))==pdTRUE;
        if(atomic_exchange(&job.progress_pending,false) && source->progress)
            source->progress(source->context,atomic_load(&job.progress_bytes),image->size);
        if(done)break;
    }
    direct_iap_result_t result=job.result;
    vSemaphoreDelete(job.done);
    atomic_store(&s_quiet,was_quiet);panel_bus_set_quiet(was_quiet);atomic_store(&s_iap_busy,false);
    return result;
}
direct_iap_result_t direct_link_dsp_control(direct_dsp_control_t operation)
{(void)operation;return DIRECT_IAP_INCOMPATIBLE;}
bool direct_dsp_boot_active(void){
#ifdef PANEL_USB_RTU
    return panel_bus_usb_upgrading();
#else
    return false;
#endif
}
int direct_dsp_params_install(const uint8_t *bundle,size_t length,const char *sn)
{(void)bundle;(void)length;(void)sn;return -2;}
bool direct_dsp_params_export(direct_dsp_params_t *params,bool *durable)
{(void)params;if(durable)*durable=false;return false;}

static bool bms_uart_setup(int tx_buffer_bytes)
{
    int tx=CONFIG_DIRECT_BMS_TX_PIN,rx=CONFIG_DIRECT_BMS_RX_PIN,de=CONFIG_DIRECT_BMS_RS485_DE_PIN;
    if(tx<0 || rx<0)return false;
    const uart_config_t config={.baud_rate=BMS_BAUD,.data_bits=UART_DATA_8_BITS,.parity=UART_PARITY_DISABLE,
        .stop_bits=UART_STOP_BITS_1,.flow_ctrl=UART_HW_FLOWCTRL_DISABLE,.source_clk=UART_SCLK_DEFAULT};
    /* Keep a whole-frame TX ring during IAP for BMS Boot's 5 ms delimiter. */
    esp_err_t err=uart_driver_install(BMS_PORT,1024,tx_buffer_bytes,
#if PANEL_BMS_DIAGNOSTIC
        16,&s_bms_uart_events,
#else
        0,NULL,
#endif
        0);
    if(err==ESP_OK)err=uart_param_config(BMS_PORT,&config);
    if(err==ESP_OK)err=uart_set_pin(BMS_PORT,tx,rx,de>=0?de:UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE);
    if(err==ESP_OK && de>=0)err=uart_set_mode(BMS_PORT,UART_MODE_RS485_HALF_DUPLEX);
    if(err!=ESP_OK){
        ESP_LOGE(TAG,"BMS UART1 setup failed: %s",esp_err_to_name(err));
        uart_driver_delete(BMS_PORT);return false;
    }
    return true;
}

static void bms_identity_step(void)
{
    uint8_t type;uint32_t generation;
    if(xSemaphoreTake(s_lock,pdMS_TO_TICKS(20))!=pdTRUE)return;
    if(!s_bms_identity_pending){xSemaphoreGive(s_lock);return;}
    type=s_bms_identity_next;generation=s_bms_identity_generation;
    uint8_t query[8],rx[128];size_t have=0;
    direct_bms_identity_make_query(type,query);
    uart_flush_input(BMS_PORT);uart_write_bytes(BMS_PORT,query,sizeof(query));
    xSemaphoreGive(s_lock);
    const uint32_t start=now_ms();uint32_t last=start;
    while(have<sizeof(rx)&&now_ms()-start<200U&&(!have||now_ms()-last<30U)){
        int n=uart_read_bytes(BMS_PORT,rx+have,sizeof(rx)-have,pdMS_TO_TICKS(25));
        if(n>0){have+=(size_t)n;last=now_ms();}
    }
    if(xSemaphoreTake(s_lock,pdMS_TO_TICKS(100))!=pdTRUE)return;
    if(s_bms_identity_pending&&generation==s_bms_identity_generation&&type==s_bms_identity_next){
        /* Skip echoed request/log noise; only a matching CRC-valid 32-byte
         * reply changes the identity snapshot. */
        for(size_t i=0;i+32<=have;i++)if(direct_bms_identity_parse_reply(rx+i,32,type,&s_bms_identity)){
            s_bms_identity_last_ms=now_ms();break;
        }
        s_bms_identity_next++;
        if(s_bms_identity_next==8){
            s_bms_identity_pending=false;
            #if !PANEL_BMS_DIAGNOSTIC
            ESP_LOGI(TAG,"BMS optional identity scan completed, valid_mask=0x%02X; not upgrade authorization",s_bms_identity.valid_mask);
            #endif
        }
    }
    xSemaphoreGive(s_lock);
}

#if PANEL_BMS_DIAGNOSTIC
#include "bms_diagnostics_runtime.inc"
#endif

#if !PANEL_BMS_DIAGNOSTIC
#define CSERGY_BMS_ADDRESS 0x10U

static uint8_t bms_rtu_at(unsigned mode,uint8_t address,uint8_t function,uint16_t start,uint16_t count,
                              panel_mb_reply_t *reply,uint32_t since_pack_ms,uint32_t deadline_ms)
{
    uint8_t request[8], bytes[32];
    panel_mb_stream_t stream={0};
    /* Allow at least one full tick of bus silence before the next RTU frame. */
    vTaskDelay(pdMS_TO_TICKS(5)+1);
    if(mode!=atomic_load(&s_bms_mode) || atomic_load(&s_quiet))return JBD_READ_IO;
    uint32_t timeout=500U;
    if(deadline_ms){
        const uint32_t elapsed=now_ms()-since_pack_ms;
        /* Do not start a request that cannot fit even the wire time at 9600. */
        const uint32_t wire_ms=((13U+2U*count)*10000U+9599U)/9600U;
        if(elapsed>=deadline_ms || deadline_ms-elapsed<wire_ms)return JBD_READ_LATE;
        if(deadline_ms-elapsed<timeout)timeout=deadline_ms-elapsed;
    }
    if(function==3)panel_mb_read(address,start,count,request);
    else panel_mb_read_input(address,start,count,request);
    uart_flush_input(BMS_PORT);
    if(uart_write_bytes(BMS_PORT,request,sizeof(request))!=(int)sizeof(request))return JBD_READ_IO;
    const uint32_t sent=now_ms();
    atomic_store(&s_bms_tick,sent);
    while(mode==atomic_load(&s_bms_mode) && !atomic_load(&s_quiet)){
        const uint32_t elapsed=now_ms()-sent;
        if(elapsed>=timeout)break;
        const uint32_t remaining=timeout-elapsed;
        int n=uart_read_bytes(BMS_PORT,bytes,sizeof(bytes),pdMS_TO_TICKS(remaining<20U?remaining:20U));
        if(n<0)return JBD_READ_IO;
        for(int i=0;i<n;i++)
            if(panel_mb_feed(&stream,bytes[i],address,function,start,count,reply)){
                if(deadline_ms && now_ms()-since_pack_ms>deadline_ms)return JBD_READ_LATE;
                return reply->exception?reply->exception:JBD_READ_OK;
            }
    }
    if(stream.bad_crc)return JBD_READ_CRC;
    if(stream.used && (stream.used!=sizeof(request) || memcmp(stream.data,request,sizeof(request))))return JBD_READ_FRAME;
    return JBD_READ_TIMEOUT;
}

static uint8_t bms_rtu_result(unsigned mode,uint8_t function,uint16_t start,uint16_t count,
                              panel_mb_reply_t *reply,uint32_t since_pack_ms,uint32_t deadline_ms)
{
    return bms_rtu_at(mode,CSERGY_BMS_ADDRESS,function,start,count,reply,since_pack_ms,deadline_ms);
}

static bool bms_rtu_read(unsigned mode,uint8_t function,uint16_t start,uint16_t count,
                         panel_mb_reply_t *reply,uint32_t since_pack_ms,uint32_t deadline_ms)
{
    return bms_rtu_result(mode,function,start,count,reply,since_pack_ms,deadline_ms)==JBD_READ_OK;
}

static bool bms_csergy_poll(unsigned mode,direct_bms_measurement_t *sample)
{
    panel_mb_reply_t reply;
    /* Use different reply sizes for each range. FC04 does not echo start. */
    if(!bms_rtu_read(mode,4,0x1000,12,&reply,0,0) || reply.values[0]>1000 || reply.values[1]>1000 ||
       !reply.values[2] || reply.values[2]==0x7fffU || reply.values[2]==0x8000U ||
       reply.values[2]==0xffffU || reply.values[3]==0x7fffU || reply.values[3]==0x8000U)return false;
    *sample=(direct_bms_measurement_t){.address=CSERGY_BMS_ADDRESS,.percent_divisor=10,
        .soc_percent=reply.values[0],.soh_percent=reply.values[1],
        /* CSERGY 0x1003 is charge-positive; the panel is discharge-positive. */
        .voltage_10mv=(uint32_t)reply.values[2]*10U,.current_10ma=-(int32_t)(int16_t)reply.values[3]*10};
    sample->valid_groups=BMS_PACK;
    sample->pack_ms=now_ms();
    /* CSERGY V1.0beta1 FC04 1004..1009 are in the same CRC-checked
     * response. No extra query or unmeasured temperature average. */
    sample->gateway_pack_info=true;
    sample->gateway_cycles=reply.values[9];
    const int16_t high=(int16_t)reply.values[4],low=(int16_t)reply.values[5];
    if(high>=low && low>=-400 && high<=1250){
        sample->gateway_temp_dk[0][1]=(uint16_t)(2731+high);
        sample->gateway_temp_dk[0][2]=(uint16_t)(2731+low);
        if(high==low)sample->gateway_temp_dk[0][0]=(uint16_t)(2731+high);
    }
    if(reply.values[7] && reply.values[6]<=8191 && reply.values[6]>=reply.values[7] &&
       reply.values[6]-reply.values[7]==reply.values[8]){
        sample->gateway_cell_max_mv=reply.values[6];
        sample->gateway_cell_min_mv=reply.values[7];
    }
    /* Publish the whole sample together. Two successive optional tails
     * plus one 500 ms base read must fit the 2 s gateway lifetime. Keep
     * the full alarm timeout, then reserve a slot for limits after cells. */
    if(bms_rtu_read(mode,4,0x1020,4,&reply,sample->pack_ms,510U)){
        sample->valid_groups|=BMS_ALARMS;
        sample->alarms_ms=now_ms();
        sample->protection=reply.values[0] || (reply.values[1]&0xfffeU) || reply.values[2];
        sample->warning=reply.values[3];
    }
    if(bms_rtu_read(mode,4,0x1100,32,&reply,sample->pack_ms,640U)){
        for(unsigned i=0;i<32;i++)if(reply.values[i] && reply.values[i]<=8191U){
            sample->cell_mv[i]=reply.values[i];
            sample->valid_groups|=BMS_CELLS;
        }
        if(sample->valid_groups&BMS_CELLS)sample->cells_ms=now_ms();
    }
    /* 1200 controls both directions. Zero in one direction must not grant it.
     * CSERGY uses tenths of an amp. Use the lower wire value where the
     * Pylon precision table and example disagree, never a guessed x10. */
    if(bms_rtu_read(mode,3,0x1200,5,&reply,sample->pack_ms,720U) && reply.values[0]==1 &&
       reply.values[4]>0 &&
       reply.values[3]>reply.values[4] && reply.values[3]<0x7fffU){
        sample->valid_groups|=BMS_LIMITS;
        sample->limits_ms=now_ms();
        if(reply.values[1] && reply.values[1]<0x7fffU){
            sample->charge_max_deciamp=sample->gateway_charge=reply.values[1];
            sample->gateway_permits|=0x80;
        }
        if(reply.values[2] && reply.values[2]<0x7fffU){
            sample->gateway_discharge=reply.values[2];
            sample->gateway_permits|=0x40;
        }
        sample->charge_max_decivolt=reply.values[3];
        sample->discharge_min_decivolt=reply.values[4];
    }
    return true;
}

static atomic_bool s_jbd_version_request;
static uint16_t pylon_checksum(const uint8_t *bytes,size_t len);

/* JBD General Protocol V4, read-only hardware name. The optional name
 * cannot establish an A14 running state or grant either direction. */
static void jbd_read_model(unsigned mode,uint32_t acquired,char *name)
{
    static const uint8_t request[]={0xdd,0xa5,5,0,0xff,0xfb,0x77};
    uint8_t buf[64];
    unsigned used=0;
    vTaskDelay(pdMS_TO_TICKS(5)+1);
    if(mode!=atomic_load(&s_bms_mode) || atomic_load(&s_quiet) || now_ms()-acquired>=650U)return;
    uart_flush_input(BMS_PORT);
    if(uart_write_bytes(BMS_PORT,request,sizeof(request))!=(int)sizeof(request))return;
    const uint32_t sent=now_ms();
    while(mode==atomic_load(&s_bms_mode) && !atomic_load(&s_quiet) &&
          now_ms()-sent<160U && now_ms()-acquired<700U && used+8<=sizeof(buf)){
        int n=uart_read_bytes(BMS_PORT,buf+used,8,pdMS_TO_TICKS(20));
        if(n<0)return;
        used+=n;
        for(unsigned i=0;i+8<=used;i++){
            const uint8_t *p=buf+i;
            unsigned len=p[3];
            if(p[0]!=0xdd || p[1]!=5 || p[2] || !len || len>31 || i+len+7>used ||
               p[len+6]!=0x77 || pylon_checksum(p+2,len+2)!=(p[len+4]<<8|p[len+5]))continue;
            for(unsigned k=0;k<len;k++)if(p[k+4]<32 || p[k+4]>126)return;
            memcpy(name,p+4,len);name[len]=0;
            return;
        }
    }
}

void panel_bms_request_jbd_version(void)
{
    atomic_store(&s_jbd_version_request,true);
}

static bool bms_jbd_a14_poll(unsigned mode,direct_bms_measurement_t *sample)
{
    panel_mb_reply_t reply;
    /* Keep 1028 inside the reply, not at the end of a partial range.
     * 1000..1039 includes pack, alarms, demand, RUN and all 16 cells.
     * A shorter slave may accept 101F..1039 after the pack read.
     * Cache the supported range only. Never retry a valid RUN=0 as a
     * different range, or downgrade a previously working read on error. */
    static unsigned range_mode;
    static uint32_t range_ms;
    static uint8_t range;
    const bool probe=!range || mode!=range_mode || now_ms()-range_ms>=5000U;
    uint8_t count=probe?58:range;
    /* Some UP boards wake on bus activity and miss the first request.
     * On selection/reconnect give them a short FC04 before the long read.
     * Discard the reply, including a reported running state. Never write
     * MOS, power control or the inverter's charging configuration. */
    if(probe && (mode&3U)==PANEL_BMS_JBD_A14)
        (void)bms_rtu_result(mode,4,0x1028,1,&reply,now_ms(),120U);
    if(count==58){
        uint8_t r=bms_rtu_result(mode,4,0x1000,58,&reply,now_ms(),probe?300U:500U);
        if(r!=JBD_READ_OK){
            if(!probe || (r!=JBD_READ_TIMEOUT && r!=2 && r!=3))return false;
            count=27;
        }
    }
    if(count!=58 && !bms_rtu_read(mode,4,0x1000,21,&reply,0,0))return false;
    const uint32_t acquired=now_ms();
    const uint16_t voltage=reply.values[0], soc=reply.values[2]&0x7fffU, soh=reply.values[3];
    const uint16_t state=reply.values[14];
    const bool charging=(state&4U)!=0, discharging=(state&8U)!=0;
    if(voltage<1000U || voltage==UINT16_MAX || soc>100 || soh>100 ||
       reply.values[1]==UINT16_MAX || reply.values[1]==0x7fff || reply.values[1]==0x8000 ||
       (charging && discharging))return false;
    /* A14 requires a plausible 1029..1039 cell block, even in one frame. */
    const uint16_t warning=reply.values[19]|reply.values[20];
    const uint16_t protection=reply.values[17]|reply.values[18];
#ifdef PANEL_BMS_GATEWAY_ENABLED
    /* Short reads may still need several transactions. Do not keep
     * serving a previous grant once an alarm or open MOS is known. */
    const uint8_t previous=s_bms.gateway_permits;
    const bool lost_charge=(previous&0x80) && (state&0x82U)!=2;
    const bool lost_discharge=(previous&0x40) && !(state&1U);
    if(warning || protection || lost_charge || lost_discharge)
        atomic_store(&s_gateway_sample_valid,false);
#endif
    int32_t current=(int16_t)reply.values[1];
    if(current<0)current=-current;
    if(reply.values[2]&0x8000U)current*=10; /* A14 1002 bit 15: 0.1 A */
    const uint16_t high_temp=reply.values[9],low_temp=reply.values[11];
    if(count==27){
        uint8_t r=bms_rtu_result(mode,4,0x101f,27,&reply,acquired,probe?180U:500U);
        if(r!=JBD_READ_OK){
            if(!probe || (r!=JBD_READ_TIMEOUT && r!=2 && r!=3))return false;
            count=17;
        }
    }
    if(count==17 && !bms_rtu_read(mode,4,0x1029,17,&reply,0,0))return false;
    const uint16_t *cells=reply.values+(count-17);
    if(!cells[0] || cells[0]>16)return false;
    for(unsigned i=1;i<=cells[0];i++)
        if(cells[i]<500 || cells[i]>5500)return false;
    range=count;range_ms=now_ms();range_mode=mode;
    *sample=(direct_bms_measurement_t){.address=CSERGY_BMS_ADDRESS,.percent_divisor=1,
        .soc_percent=soc,.soh_percent=soh,.voltage_10mv=voltage,
        .current_10ma=charging?-current:discharging?current:0,
        .warning=warning,.protection=protection,.valid_groups=BMS_PACK|BMS_CELLS|BMS_ALARMS,
        .pack_ms=acquired,.alarms_ms=acquired,.cells_ms=now_ms()};
    memcpy(sample->cell_mv,cells+1,cells[0]*sizeof(uint16_t));
    sample->gateway_cycles=UINT16_MAX;
    sample->gateway_pack_info=true;
    if(low_temp>=100 && high_temp<=1750 && low_temp<=high_temp){
        sample->gateway_temp_dk[0][1]=2231U+high_temp;
        sample->gateway_temp_dk[0][2]=2231U+low_temp;
    }
    direct_jbd_trace_t *j=&sample->jbd;
    j->state=state;
    j->range=count;
    uint8_t member=0;
    /* A silent 10-word request can consume most of this sample's budget.
     * Remember only which request to try first, never the previous values.
     * Single UART owner. Forget the preference on a new mode or a gap. */
    static unsigned split_mode;
    static uint32_t split_at;
    static bool prefer_split;
    const bool split=prefer_split && split_mode==mode && acquired-split_at<5000U;
    prefer_split=false;
    if(count!=17)j->block=JBD_READ_OK;
    else if(!split)j->block=bms_rtu_result(mode,4,0x101f,10,&reply,acquired,720U);
    if(j->block==JBD_READ_OK){
        const uint16_t *demand=count==58?reply.values+0x1f:reply.values;
        memcpy(j->demand,demand,sizeof(j->demand));
        sample->gateway_cycles=demand[8];
        /* A14 p.3: 10 is the aggregate. A single online bit in 1026
         * identifies the module to compare on the diagnostic page. */
        unsigned mask=demand[7];
        if(demand[6]<=1 && mask && !(mask&(mask-1U))){
            member=0x11;
            while(mask>1){mask>>=1;member++;}
        }
        j->run=demand[9];
    }else{
        j->limits=bms_rtu_result(mode,4,0x101f,4,&reply,acquired,720U);
        if(j->limits==JBD_READ_OK){
            memcpy(j->demand,reply.values,sizeof(j->demand));
            j->status=bms_rtu_result(mode,4,0x1028,1,&reply,acquired,720U);
        }
        const bool complete=j->status==JBD_READ_OK;
        if(split ? complete : j->block==JBD_READ_TIMEOUT && !complete){
            prefer_split=true;
            split_mode=mode;
            split_at=acquired;
        }
        if(!complete)return true;
        j->run=reply.values[0];
    }
    /* A14 100E is the aggregate MOS state (opposite bit order to DD V4).
     * A stable sleep report alone does not cancel live demand. Reject
     * inconsistent status, self-test, upgrade and transition samples. */
    const uint16_t *v=j->demand;
    const bool sleep=j->run==JBD_A14_SLEEP;
    const bool targets=v[0]<=655 && v[0]>v[2] && v[2];
    const bool charge=(state&0x82U)==2 && v[1] && v[1]<0x7fffU;
    const bool discharge=(state&1U) && v[3] && v[3]<0x7fffU;
#ifdef PANEL_BMS_GATEWAY_ENABLED
    /* Withdraw reduced limits before waiting for status or diagnostics.
     * Identical idle samples keep serving the previous fresh reply. */
    const bool reduced_charge=(previous&0x80) &&
        (!charge || v[1]<s_bms.gateway_charge || voltage>=v[0]*10U);
    const bool reduced_discharge=(previous&0x40) &&
        (!discharge || v[3]<s_bms.gateway_discharge || voltage<=v[2]*10U);
    if(previous && (!targets || v[0]<s_bms.charge_max_decivolt ||
                    v[2]>s_bms.discharge_min_decivolt || reduced_charge || reduced_discharge))
        atomic_store(&s_gateway_sample_valid,false);
#endif
    if(sleep && j->block==JBD_READ_OK){
        j->status=bms_rtu_result(mode,4,0x1028,1,&reply,acquired,720U);
        if(j->status==JBD_READ_OK)j->run_check=reply.values[0];
    }
    /* Split reads already obtained 1028 separately. A missing read is
     * never a zero, and a wake transition requires a fresh complete poll. */
    const bool stable_sleep=sleep && j->status==JBD_READ_OK && !j->run_check;
    if((j->run==JBD_A14_RUNNING || stable_sleep) && targets){
        sample->valid_groups|=BMS_LIMITS;
        sample->limits_ms=now_ms();
        sample->charge_max_decivolt=v[0];
        sample->discharge_min_decivolt=v[2];
        if(!warning && !protection && charge){
            sample->gateway_charge=sample->charge_max_deciamp=v[1];
            sample->gateway_permits|=0x80;
        }
        if(!warning && !protection && discharge){
            sample->gateway_discharge=v[3];
            sample->gateway_permits|=0x40;
        }
    }
#ifdef PANEL_BMS_GATEWAY_ENABLED
    if(previous & ~sample->gateway_permits)
        atomic_store(&s_gateway_sample_valid,false);
#endif
    /* Only the diagnostic page requests these reads. The member and
     * version never override the aggregate's live management state. */
    static uint16_t version[5],member_run;
    static unsigned version_mode;
    static uint32_t version_ms;
    static uint8_t version_result,member_addr,member_result;
    static char model[32];
    if(atomic_exchange(&s_jbd_version_request,false)){
        member_addr=0;member_result=0;model[0]=0;
        if(member && !j->run && j->status==JBD_READ_OK && !j->run_check){
            member_addr=member;
            member_result=bms_rtu_at(mode,member,4,0x1028,1,&reply,acquired,400U);
            if(member_result==JBD_READ_OK)member_run=reply.values[0];
        }
        /* Some firmware only serves the version block from BOOT (1050).
         * Alternate on failure, at most one version request per UI tick. */
        static bool from_boot;
        unsigned offset=from_boot && version_mode==mode;
        const bool identify=!j->run && j->status==JBD_READ_OK && !j->run_check;
        version_result=bms_rtu_result(mode,4,0x1051-offset,5+offset,&reply,acquired,identify?540U:720U);
        version_ms=acquired;
        version_mode=mode;
        if(version_result==JBD_READ_OK)memcpy(version,reply.values+offset,sizeof(version));
        else from_boot=!offset;
        /* A valid numeric version does not identify the board. Request the
         * optional read-only V4 name only on this user-opened page. */
        if(identify && (version_result==JBD_READ_OK || version_result==JBD_READ_TIMEOUT))
            jbd_read_model(mode,acquired,model);
    }
    if(version_mode==mode && acquired-version_ms<5000U){
        j->version_result=version_result;
        if(version_result==JBD_READ_OK)memcpy(j->version,version,sizeof(version));
        if(!j->run)memcpy(j->model,model,sizeof(model));
        if(member_addr && member==member_addr && !j->run && j->status==JBD_READ_OK && !j->run_check){
            j->member_addr=member_addr;
            j->member_result=member_result;
            if(member_result==JBD_READ_OK)j->member_run=member_run;
        }
    }
    return true;
}
/* Pylon low-voltage system frames use ASCII hex and a two's complement sum. */
static void pylon_put_hex(uint16_t value,char *out,unsigned digits)
{
    static const char hex[]="0123456789ABCDEF";
    while(digits){out[--digits]=hex[value&15U];value>>=4;}
}

static int pylon_hex(const uint8_t *bytes,unsigned digits)
{
    unsigned value=0;
    while(digits--){
        const unsigned ch=*bytes++;
        if(ch>='0' && ch<='9')value=value*16U+ch-'0';
        else if(ch>='A' && ch<='F')value=value*16U+ch-'A'+10U;
        else if(ch>='a' && ch<='f')value=value*16U+ch-'a'+10U;
        else return -1;
    }
    return (int)value;
}

static uint16_t pylon_checksum(const uint8_t *bytes,size_t len)
{
    uint16_t sum=0;
    for(size_t i=0;i<len;i++)sum+=bytes[i];
    return (uint16_t)(0U-sum);
}

static bool pylon_reply(const uint8_t *frame,size_t len,uint8_t addr,
                         uint8_t *info,size_t info_len,direct_pylon_trace_t *trace)
{
    if(len!=18U+info_len*2U || frame[0]!='~' || frame[len-1]!='\r' ||
       pylon_hex(frame+5,2)!=0x46)return false;
    const int ver=pylon_hex(frame+1,2),peer=pylon_hex(frame+3,2);
    if(ver!=0x20 || peer!=addr){
        /* Only a solicited 42 may use a module-level header. System
         * management must always match the original station and version.
         * Also require 61 corroboration before publishing any cells. */
        if(!trace || ver<0x20 || ver>0x29 ||
           (peer!=addr && peer!=trace->selector && peer!=(addr&15)))return false;
        trace->module_header=true;
    }
    int rtn=pylon_hex(frame+7,2);
    if(rtn<0)return false;
    if(trace)trace->status=PYLON_CHECK;
    const unsigned chars=(unsigned)info_len*2U;
    const unsigned nibble_sum=(chars&15U)+((chars>>4)&15U)+((chars>>8)&15U);
    const unsigned length=chars|(((0U-nibble_sum)&15U)<<12);
    if(pylon_hex(frame+9,4)!=(int)length ||
       pylon_hex(frame+len-5,4)!=pylon_checksum(frame+1,len-6))return false;
    for(size_t i=0;i<info_len;i++){
        const int field=pylon_hex(frame+13+i*2U,2);
        if(field<0)return false;
        info[i]=(uint8_t)field;
    }
    if(trace){
        trace->status=PYLON_RTN;
        trace->detail=(uint8_t)rtn;
    }
    return rtn==0;
}

/* V3.5 3.3: up to 32 cells, 16 temperature points and the 74 Ah tail. */
#define PYLON_INFO_MAX 117U
#ifdef PANEL_USB_UNIFIED_RELEASE
/* The UART owner stages one 42 reply. Publish it with the same sample
 * under s_lock. Never enlarge the gateway task's stack or telemetry. */
static char s_42_pending[PANEL_PYLON_DUMP_SIZE],s_42_published[PANEL_PYLON_DUMP_SIZE];
static void pylon_publish_dump(panel_bms_protocol_t protocol,const direct_pylon_trace_t *trace)
{
    if(protocol==PANEL_BMS_PYLON && trace->head[0] && trace->status!=PYLON_OK)
        memcpy(s_42_published,s_42_pending,sizeof(s_42_published));
    else s_42_published[0]=0;
}
#endif

static void pylon_capture(direct_pylon_trace_t *trace,const uint8_t *frame,size_t used,bool partial)
{
    *trace=(direct_pylon_trace_t){.selector=trace->selector,.status=PYLON_RX,.detail=(uint8_t)used,.partial=partial};
    size_t i=1;
    for(;i<used && i<PANEL_PYLON_DUMP_SIZE && frame[i]!=13 && frame[i]!=10;i++){
        char digit=pylon_hex(frame+i,1)<0?'?':(char)frame[i];
        if(i<sizeof(trace->head))trace->head[i-1]=digit;
#ifdef PANEL_USB_UNIFIED_RELEASE
        s_42_pending[i-1]=digit;
#endif
    }
#ifdef PANEL_USB_UNIFIED_RELEASE
    s_42_pending[i-1]=0;
#endif
}

static size_t pylon_read(unsigned mode,uint8_t addr,uint8_t command,
                         uint8_t *info,size_t expected,direct_pylon_trace_t *trace,uint32_t timeout)
{
    char request[20]="~2000460000000000\r";
    size_t tx=18;
    pylon_put_hex(addr,request+3,2);
    pylon_put_hex(command,request+7,2);
    if(trace){
        tx=20;
        memcpy(request+9,"E002",4);
        pylon_put_hex(trace->selector,request+13,2);
        request[19]='\r';
    }
    pylon_put_hex(pylon_checksum((const uint8_t *)request+1,tx-6),request+tx-5,4);
    vTaskDelay(pdMS_TO_TICKS(5)+1);
    if(mode!=atomic_load(&s_bms_mode) || atomic_load(&s_quiet))return false;
    uart_flush_input(BMS_PORT);
    if(uart_write_bytes(BMS_PORT,(const uint8_t *)request,tx)!=(int)tx)return 0;
    if(trace)trace->status=PYLON_SILENT;
    const uint32_t sent=now_ms();
    atomic_store(&s_bms_tick,sent);
    uint8_t frame[18+2*PYLON_INFO_MAX],bytes[32];
    size_t used=0;
    while(now_ms()-sent<timeout && mode==atomic_load(&s_bms_mode) && !atomic_load(&s_quiet)){
        int n=uart_read_bytes(BMS_PORT,bytes,sizeof(bytes),pdMS_TO_TICKS(20));
        if(n<0)return false;
        for(int i=0;i<n;i++){
            if(bytes[i]=='~')used=0;
            else if(!used)continue;
            if(used==sizeof(frame)){used=0;continue;}
            frame[used++]=bytes[i];
            if(bytes[i]=='\r' || (trace && bytes[i]=='\n')){
                /* A module may terminate with LF. The end marker lies
                 * outside the checksum. System replies remain CR only. */
                frame[used-1]='\r';
                if(trace){
                    if(used==tx && !memcmp(frame,request,tx)){used=0;continue;}
                    pylon_capture(trace,frame,used,false);
                }
                if(used>=18 && !(used&1U)){
                    const size_t n_info=(used-18U)/2U;
                    if((!expected || n_info==expected) &&
                       pylon_reply(frame,used,addr,info,n_info,trace))return n_info;
                }
                used=0;
            }
        }
    }
    if(trace && used && trace->status==PYLON_SILENT)pylon_capture(trace,frame,used,true);
    return 0;
}

static uint16_t pylon_word(const uint8_t *p)
{return (uint16_t)((p[0]<<8)|p[1]);}

static bool pylon_cells(const uint8_t *p,size_t len,direct_bms_measurement_t *sample)
{
    if(len<17 || (p[1]!=sample->address && p[1]!=sample->pylon_42.selector) ||
       !p[2] || p[2]>32)return false;
    const unsigned cells=p[2], t=3+2*cells;
    if(t>=len || p[t]>16)return false;
    const unsigned current=t+1+2*p[t];
    if(len<current+11)return false;
    const unsigned fields=p[current+6];
    /* Some implementations append proprietary items. Never accept a short
     * standard tail. Require corroborating module voltage for extensions. */
    if((fields==2 && len<current+11) || (fields==4 && len<current+17))return false;
    unsigned sum=0,high=0,low=UINT16_MAX;
    for(unsigned i=0;i<cells;i++){
        const unsigned mv=pylon_word(p+3+2*i);
        if(mv<500 || mv>5500)return false;
        sum+=mv;
        if(mv>high)high=mv;
        if(mv<low)low=mv;
    }
    const uint16_t mv=pylon_word(p+current+2);
    if(sample->pylon_42.module_header){
        const unsigned pack=sample->pylon_system_mv;
        const unsigned min=sample->gateway_cell_min_mv,max=sample->gateway_cell_max_mv;
        if(!pack || !min || !max || mv==UINT16_MAX || !mv ||
           sum>mv+500U || mv>sum+500U || sum>pack+500U || pack>sum+500U ||
           low>min+50U || min>low+50U || high>max+50U || max>high+50U)return false;
    }
    if(!((fields==2 && len==current+11) || (fields==4 && len==current+17)) &&
       (!mv || mv==UINT16_MAX || sum>mv+500U || mv>sum+500U))return false;
    for(unsigned i=0;i<cells;i++)sample->cell_mv[i]=pylon_word(p+3+2*i);
    if(mv!=UINT16_MAX)sample->module_mv=mv;
    sample->valid_groups|=BMS_CELLS;
    sample->cells_ms=now_ms();
    return true;
}

static bool pylon_system(unsigned mode,direct_bms_measurement_t *sample,
                         uint8_t *group)
{
    uint8_t info[49],addr;
    for(unsigned i=0;;i++){
        addr=(uint8_t)((*group<<4)|2U);
        if(pylon_read(mode,addr,0x61,info,49,NULL,350))break;
        *group=(*group+1U)%8U;
        if(i==7)return false;
    }
    const uint16_t voltage=pylon_word(info);
    /* The 0x61 wire example maps 0x61A8 to 25 A. */
    const int16_t current_ma=(int16_t)(((uint16_t)info[2]<<8)|info[3]);
    if(voltage<10000 || voltage==UINT16_MAX || info[4]>100 || info[9]>100)return false;
    *sample=(direct_bms_measurement_t){.address=addr,.percent_divisor=1,
        .pylon_system_mv=voltage,.voltage_10mv=(voltage+5U)/10U,.current_10ma=-(int32_t)current_ma/10,
        .soc_percent=info[4],.soh_percent=info[9]};
    sample->valid_groups=BMS_PACK;
    sample->pack_ms=now_ms();
    /* 61 reports group extrema, never a list of individual measurements. */
    sample->gateway_cycles=pylon_word(info+5);
    sample->gateway_pack_info=true;
    sample->pylon_max_cycles=pylon_word(info+7);
    sample->pylon_min_soh=info[10];
    for(unsigned k=0;k<3;k++){
        const uint8_t *t=info+19+10*k;
        sample->gateway_temp_dk[k][0]=pylon_word(t);
        sample->gateway_temp_dk[k][1]=pylon_word(t+2);
        sample->gateway_temp_dk[k][2]=pylon_word(t+6);
    }
    const uint16_t high=pylon_word(info+11),low=pylon_word(info+15);
    if(low>=500 && high>=low && high<=5500){
        sample->gateway_cell_min_mv=low;
        sample->gateway_cell_max_mv=high;
    }
    const unsigned timeout=350;
    const bool alarms_valid=pylon_read(mode,addr,0x62,info,4,NULL,timeout);
    if(alarms_valid){
        sample->valid_groups|=BMS_ALARMS;
        sample->alarms_ms=now_ms();
        sample->gateway_alarm_words=true; /* 62 is already in the Pylon bit layout. */
        sample->warning=((uint16_t)info[0]<<8)|info[1];
        sample->protection=((uint16_t)info[2]<<8)|info[3];
    }
    if(alarms_valid && pylon_read(mode,addr,0x63,info,9,NULL,timeout)){
        const unsigned charge_mv=((unsigned)info[0]<<8)|info[1];
        const unsigned discharge_mv=((unsigned)info[2]<<8)|info[3];
        /* The source example uses 0.01 A. Limit the receiver as if it uses
         * 0.1 A, rounding down. Force and full-charge bits are never grants. */
        const uint16_t cc=((uint16_t)info[4]<<8)|info[5];
        const uint16_t dc=((uint16_t)info[6]<<8)|info[7];
        const unsigned charge=charge_mv/100U, discharge=(discharge_mv+99U)/100U;
        if(charge_mv<65535 && discharge_mv>0 && charge>discharge && !(info[8]&0x0f)){
            sample->pylon_raw_charge=cc;
            sample->pylon_raw_discharge=dc;
            sample->pylon_raw_flags=info[8];
            sample->valid_groups|=BMS_LIMITS;
            sample->limits_ms=now_ms();
            sample->charge_max_decivolt=charge;
            sample->discharge_min_decivolt=discharge;
            if((info[8]&0x80) && cc>=10 && cc<0x7fffU){
                sample->gateway_permits|=0x80;
                sample->gateway_charge=cc/10U;
                sample->charge_max_deciamp=cc/10U;
            }
            if((info[8]&0x40) && dc>=10 && dc<0x7fffU){
                sample->gateway_permits|=0x40;
                sample->gateway_discharge=dc/10U;
            }
        }
    }
    return true;
}

static bool bms_pylon_poll(unsigned mode,direct_bms_measurement_t *sample)
{
    static uint8_t last_group;
    if(!pylon_system(mode,sample,&last_group))return false;
    const uint8_t addr=sample->address;
    /* Give alarms and limits priority. A system-only BMS need not time
     * out on a module request every cycle. Never reuse a previous array. */
    static uint8_t peer,selector;
    static uint32_t tried_ms,peer_mode;
    static direct_pylon_trace_t last;
    if(peer!=addr || peer_mode!=mode){
        peer=selector=addr;peer_mode=mode;last=(direct_pylon_trace_t){0};
    }
    /* A 63 timeout alone can exceed 400 ms with the preceding 62.
     * Give 42 the remaining time instead of starving it on every round. */
    const uint32_t elapsed=now_ms()-sample->pack_ms;
    if(elapsed>=800U){
        sample->pylon_42.selector=selector;
    }else if(last.status && last.status!=PYLON_OK && now_ms()-tried_ms<5000U){
        sample->pylon_42=last;
    }else{
        uint8_t info[PYLON_INFO_MAX];
        last=(direct_pylon_trace_t){.selector=selector};
        const uint32_t timeout=elapsed<350U?550U:900U-elapsed;
        size_t len=pylon_read(mode,addr,0x42,info,0,&last,timeout);
        tried_ms=now_ms();
        sample->pylon_42=last;
        if(len){
            last.status=pylon_cells(info,len,sample)?PYLON_OK:PYLON_FORMAT;
            last.detail=(uint8_t)len;
            if(len>=3){last.tag=info[1];last.count=info[2];}
        }
        /* Legacy Pack 1 selector, same station only. No broadcast or scan. */
        if(last.status!=PYLON_OK){
            selector=selector==addr?1:addr;
        }
        sample->pylon_42=last;
    }
    return true;
}

#endif

static uint32_t bms_query_interval(uint32_t failed)
{return failed>=10U?5000U:BMS_POLL_INTERVAL_MS;}

static void bms_identity_cancel_if_absent(uint32_t failed)
{
    if(failed<10U || xSemaphoreTake(s_lock,pdMS_TO_TICKS(20))!=pdTRUE)return;
    if(s_bms_identity_pending){s_bms_identity_pending=false;s_bms_identity_generation++;}
    xSemaphoreGive(s_lock);
}

static void bms_task(void *arg)
{
    (void)arg;
    uint8_t request[8], frame[256];
    uint32_t failed=0,next_query=0;
    #if !PANEL_BMS_DIAGNOSTIC
    uint32_t last_warning=0;
    unsigned last_mode=atomic_load(&s_bms_mode);
    unsigned detect_trial=0;
    #endif
    #ifdef PANEL_BMS_GATEWAY_ENABLED
    uint32_t next_auto_detect=0;
    #endif
    for (;;) {
        atomic_store(&s_bms_tick,now_ms());
        #if PANEL_BMS_DIAGNOSTIC
        atomic_store(&s_bms_diag_stack_free,uxTaskGetStackHighWaterMark(NULL));
        #endif
        if(iap_owner_step()){
            next_query=now_ms();
            continue;
        }
        if (atomic_load(&s_quiet)) {
            vTaskDelay(pdMS_TO_TICKS(100));
            next_query=now_ms();
            continue;
        }
        #if !PANEL_BMS_DIAGNOSTIC
        unsigned mode=atomic_load(&s_bms_mode);
        bool detecting=panel_bms_detection()==PANEL_BMS_DETECT_RUNNING;
        const unsigned saved_protocol=mode&3U;
        panel_bms_protocol_t protocol=(panel_bms_protocol_t)((saved_protocol+
            (detecting?detect_trial/2U:0U))%PANEL_BMS_PROTOCOL_COUNT);
        if(mode!=last_mode){last_mode=mode;failed=0;next_query=now_ms();}
        if(detecting)next_query=now_ms();
        #endif
        /* An absent optional battery must not monopolize UART1 queries or
         * warnings. Wake frequently so IAP and software-health remain live. */
        if((int32_t)(now_ms()-next_query)<0){vTaskDelay(pdMS_TO_TICKS(50));continue;}
        uint32_t query_started=now_ms();
        direct_bms_measurement_t sample={0};
        uint8_t summary[DIRECT_BMS_SUMMARY_SIZE];
        bool have_summary=false,valid;
        size_t have=0;
#if !PANEL_BMS_DIAGNOSTIC
        if(protocol==PANEL_BMS_PYLON){
            valid=bms_pylon_poll(mode,&sample);
        }else if(protocol==PANEL_BMS_JBD_A14){
            valid=bms_jbd_a14_poll(mode,&sample);
        }else if(protocol==PANEL_BMS_CSERGY){
            valid=bms_csergy_poll(mode,&sample);
        }else
#endif
        {
        size_t request_len;
#if CONFIG_DIRECT_BMS_7C
        request_len = direct_bms_make_7c_query(request);
#else
        request_len = direct_bms_make_query(1, 0, 0x25, request);
#endif
        #if PANEL_BMS_DIAGNOSTIC
        unsigned sequence=atomic_fetch_add(&s_bms_diag_queries,1)+1;
        size_t buffered=0;uart_get_buffered_data_len(BMS_PORT,&buffered);
        int idle=gpio_get_level(CONFIG_DIRECT_BMS_RX_PIN);
        if(buffered){
            int old=uart_read_bytes(BMS_PORT,frame,sizeof(frame),0);
            if(old>0)bms_diag_remember_old(frame,(size_t)old);
        }
        bms_diag_events();
        #endif
        uart_flush_input(BMS_PORT);
        #if PANEL_BMS_DIAGNOSTIC
        int written=uart_write_bytes(BMS_PORT,request,request_len);
        esp_err_t tx_done=uart_wait_tx_done(BMS_PORT,pdMS_TO_TICKS(50));
        unsigned chunks=0;uint32_t first_read=UINT32_MAX;bool read_error=false;
        #else
        uart_write_bytes(BMS_PORT, request, request_len);
        #endif
        const uint32_t start = now_ms();
        uint32_t last_rx = start;
        #if CONFIG_DIRECT_BMS_7C
        /* An immediate local echo must not close the diagnostic capture
         * before a delayed BMS reply. Keep waiting for a complete response. */
        const uint32_t silence_limit=300U;
        #else
        const uint32_t silence_limit=30U;
        #endif
        while (have < sizeof(frame) && now_ms() - start < 300U &&
               (!have || now_ms() - last_rx < silence_limit)) {
            int n = uart_read_bytes(BMS_PORT, frame + have, sizeof(frame) - have,
                                    pdMS_TO_TICKS(25));
            if (n > 0) {
                #if PANEL_BMS_DIAGNOSTIC
                if(!have)first_read=now_ms()-query_started;
                chunks++;
                #endif
                have += (size_t)n;
                last_rx = now_ms();
#if CONFIG_DIRECT_BMS_7C && !PANEL_BMS_DIAGNOSTIC
                size_t found_offset,found_length;
                if(bms_bbj_find_response(frame,have,&found_offset,&found_length))break;
#endif
#if !CONFIG_DIRECT_BMS_7C
                if (have >= 79U) break;
#endif
            }
            #if PANEL_BMS_DIAGNOSTIC
            else if(n<0){read_error=true;break;}
            #endif
        }
#if CONFIG_DIRECT_BMS_7C
        size_t response_offset=0,response_length=0;
        bool response_found=bms_bbj_find_response(frame,have,&response_offset,&response_length);
        valid = response_found && direct_bms_parse_7c(frame+response_offset,response_length,&sample);
        have_summary = valid && direct_bms_encode_summary_7c(frame+response_offset,response_length,summary);
#ifdef PANEL_BMS_GATEWAY_ENABLED
        if(have_summary)bms_bbj_gateway_sample(frame+response_offset,response_length,&sample,now_ms());
#endif
#else
        valid = direct_bms_parse_modbus(frame, have, 1, &sample);
#endif
        #if PANEL_BMS_DIAGNOSTIC
        bms_diag_report(sequence,request,request_len,written,tx_done,(unsigned)buffered,idle,
            frame,have,chunks,first_read,read_error,now_ms()-query_started,valid,have_summary,&sample);
        #endif
        }
        #if !PANEL_BMS_DIAGNOSTIC
        valid=valid && direct_bms_pack_valid(&sample);
        if(mode!=atomic_load(&s_bms_mode))continue;
        if(detecting && atomic_load(&s_quiet))continue;
        if(detecting && !valid){
            if(++detect_trial==2U*PANEL_BMS_PROTOCOL_COUNT){
                detect_trial=0;
                next_query=now_ms();
                atomic_store(&s_bms_detection,PANEL_BMS_DETECT_MISSING);
#ifdef PANEL_BMS_GATEWAY_ENABLED
                panel_bus_bms_gateway_sample(false,0);
#endif
            }
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        #endif
#ifdef PANEL_BMS_GATEWAY_ENABLED
        /* Invalidate a previous grant before waiting for the general lock.
         * The next reader may observe a stop but never an obsolete grant. */
        atomic_store(&s_gateway_sample_valid,false);
#endif
        if (valid) {
            #if !PANEL_BMS_DIAGNOSTIC
            if(failed)ESP_LOGI(TAG,"BMS recovered after %lu misses",(unsigned long)failed);
            #endif
            failed=0;
            if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(100)) == pdTRUE) {
                #if !PANEL_BMS_DIAGNOSTIC
                if(mode!=atomic_load(&s_bms_mode)){xSemaphoreGive(s_lock);continue;}
                if(detecting && !bms_protocol_save_locked(protocol)){
                    detect_trial=0;
                    atomic_store(&s_bms_detection,PANEL_BMS_DETECT_SAVE_FAILED);
                    xSemaphoreGive(s_lock);
                    continue;
                }
                #endif
                /* No validated alarm mapping means unknown, never all-clear. */
                if(!sample.valid_groups){
                    sample.valid_groups=BMS_PACK|BMS_CELLS;
#if !CONFIG_DIRECT_BMS_7C
                    sample.valid_groups|=BMS_ALARMS;
#endif
                    sample.pack_ms=sample.cells_ms=sample.alarms_ms=now_ms();
                }
                const uint32_t sampled_ms = sample.pack_ms;
#ifdef PANEL_USB_UNIFIED_RELEASE
                pylon_publish_dump(protocol,&sample.pylon_42);
#endif
#ifdef PANEL_BMS_GATEWAY_ENABLED
                portENTER_CRITICAL(&s_bms_snapshot_lock);
#endif
                s_bms = sample;
                s_bms_last_ms = sampled_ms;
                atomic_store(&s_bms_failed_mode,UINT_MAX);
#ifdef PANEL_BMS_GATEWAY_ENABLED
                atomic_store(&s_gateway_sample_valid,true);
                portEXIT_CRITICAL(&s_bms_snapshot_lock);
                panel_bus_bms_gateway_sample(true,sampled_ms);
                next_auto_detect=now_ms();
#endif
                const uint64_t captured=(uint64_t)esp_timer_get_time()/1000U;
                s_bms_summary.received_ms=captured-((uint32_t)captured-sampled_ms);
                if (have_summary) {
                    memcpy(s_bms_summary.bytes, summary, sizeof(summary));
                    s_bms_summary.acquired = true;
                }
                #if !PANEL_BMS_DIAGNOSTIC
                if(detecting){
                    detect_trial=0;
                    atomic_store(&s_bms_detection,PANEL_BMS_DETECT_MATCHED);
                }else if(panel_bms_detection()==PANEL_BMS_DETECT_MISSING){
                    /* A new sample from the selected protocol supersedes a
                     * missed scan. Both transitions are serialized by s_lock. */
                    atomic_store(&s_bms_detection,PANEL_BMS_DETECT_IDLE);
                }
                #endif
                xSemaphoreGive(s_lock);
            }
        } else {
            if(failed!=UINT32_MAX)failed++;
            bms_identity_cancel_if_absent(failed);
            #if !PANEL_BMS_DIAGNOSTIC
            if(failed==3)atomic_store(&s_bms_failed_mode,mode);
#ifdef PANEL_BMS_GATEWAY_ENABLED
            panel_bus_bms_gateway_uncertain();
            /* A selected JBD input stays on FC04 even in automatic USB
             * mode. Only explicit discovery may leave this protocol. */
            const bool keep_input=saved_protocol==PANEL_BMS_JBD_A14 ||
                (saved_protocol==PANEL_BMS_PYLON && panel_usb_mode_preference()==PANEL_USB_COLLECTOR);
            if(failed>=3 && !keep_input && panel_usb_gateway_active() &&
               (int32_t)(now_ms()-next_auto_detect)>=0 && panel_bms_detect_start())
                next_auto_detect=now_ms()+30000U;
#endif
            if(failed==1||now_ms()-last_warning>=300000U){
                /* The unified board has no debug console. Keep the warning
                 * and miss counter, leave raw BBJ dumps to bench builds. */
#ifndef PANEL_USB_UNIFIED_RELEASE
                if(protocol!=PANEL_BMS_BBJ)
#endif
                    ESP_LOGW(TAG,"%s BMS misses=%lu",
                             panel_bms_protocol_name(protocol),(unsigned long)failed);
#ifndef PANEL_USB_UNIFIED_RELEASE
                else{
                    char head[73];panel_mb_hex_head(frame,have,head,sizeof(head));
                    ESP_LOGW(TAG,"BMS no valid reply: UART1 TX=%d RX=%d bytes=%u failures=%lu head=%s",
                        CONFIG_DIRECT_BMS_TX_PIN,CONFIG_DIRECT_BMS_RX_PIN,(unsigned)have,(unsigned long)failed,head);
                }
#endif
                last_warning=now_ms();
            }
            #endif
        }
        if(valid && !atomic_load(&s_quiet) && panel_bms_protocol_get()==PANEL_BMS_BBJ)bms_identity_step();
        next_query=query_started+bms_query_interval(failed);
#if !PANEL_BMS_DIAGNOSTIC
        /* Publish the stop first. Reacquire the entire pack promptly on a
         * wake transition, rate limited even for a persistent 0/2 mismatch. */
        if(valid && protocol==PANEL_BMS_JBD_A14 && sample.jbd.run_check==JBD_A14_RUNNING)
            next_query=query_started+250U;
#endif
        if((int32_t)(now_ms()-next_query)>=0){
            /* A slow successful round already used its 500 ms slot.
             * bms_rtu_read enforces the RTU gap before the next request. */
#if !PANEL_BMS_DIAGNOSTIC
            if(valid && protocol!=PANEL_BMS_BBJ)next_query=now_ms();
            else
#endif
                next_query=now_ms()+BMS_POLL_INTERVAL_MS;
        }
    }
}

bool onlyread_sn_to_str(const OnlyReadDataDef *o,char *out,size_t length)
{
    if(!o || !out || length<17)return false;
    memcpy(out,&o->Inverter_SN1,16);out[16]=0;return out[0]!=0;
}
bool arm_poll_sn_changed(void){return false;}
void arm_poll_init(void)
{
    s_lock=xSemaphoreCreateMutex();
    if(!s_lock){ESP_LOGE(TAG,"No snapshot mutex");return;}
    memset(&g_run_param,0,sizeof(g_run_param));
    memset(&g_only_read,0,sizeof(g_only_read));
    memset(&g_arm_stat,0,sizeof(g_arm_stat));
    local_load();
    bms_protocol_load();
    memcpy(&g_only_read.Inverter_SN1,g_device_sn,strnlen(g_device_sn,16));
    if(panel_bus_start()==ESP_OK){
        atomic_store(&s_bridge_started,xTaskCreate(bridge_task,"modbus_bridge",3072,NULL,4,&s_bridge_owner)==pdPASS);
        if(!atomic_load(&s_bridge_started))ESP_LOGE(TAG,"No Modbus bridge");
    }else ESP_LOGE(TAG,"No Modbus owner");
    #if PANEL_BMS_DIAGNOSTIC
    ESP_LOGW(TAG,"BMS_DIAG_BOOT firmware=%s UART1 TX=%d RX=%d 9600 8N1 invert=none DE=%d BBJ=7C/80/01 poll_ms=500 absent_ms=5000 capture_ms=300 gap_ms=300 state_report_ms=10000",
        FIRMWARE_VERSION,CONFIG_DIRECT_BMS_TX_PIN,CONFIG_DIRECT_BMS_RX_PIN,CONFIG_DIRECT_BMS_RS485_DE_PIN);
    #endif
    if(bms_uart_setup(BMS_TX_NORMAL_BYTES)){
        #if PANEL_BMS_DIAGNOSTIC
        const unsigned bms_stack=6144;
        #else
        const unsigned bms_stack=4096;
        #endif
        atomic_store(&s_bms_started,xTaskCreate(bms_task,"direct_bms",bms_stack,NULL,5,&s_bms_owner)==pdPASS);
        if(atomic_load(&s_bms_started))ESP_LOGI(TAG,"BMS UART1 TX=%d RX=%d 9600, protocol=%s",
                 CONFIG_DIRECT_BMS_TX_PIN,CONFIG_DIRECT_BMS_RX_PIN,panel_bms_protocol_name(panel_bms_protocol_get()));
        else ESP_LOGE(TAG,"No BMS UART owner");
    }else if(CONFIG_DIRECT_BMS_TX_PIN<0 || CONFIG_DIRECT_BMS_RX_PIN<0)
        ESP_LOGI(TAG,"Independent BMS UART disabled by board configuration");
    else ESP_LOGE(TAG,"No BMS UART owner");
}
void arm_poll_tick(void)
{
    #if PANEL_BMS_DIAGNOSTIC
    bms_diag_tick();
    #endif
    arm_write_result_cb_t callbacks[2]={0};
    bool completed=false;uint16_t index=0;int result=0;
    data_diagnostic_t diagnostic;
    if(!arm_poll_take_param())return;
    diagnostic=s_data_diagnostic;
    if(g_arm_stat.last_rx_ms && now_ms()-g_arm_stat.last_rx_ms>LINK_STALE_MS)g_arm_stat.connected=false;
    if(s_write.completed){
        completed=s_write.cloud;index=s_write.index;result=s_write.result;
        s_write.completed=false;
        callbacks[0]=s_write_cb[0];callbacks[1]=s_write_cb[1];
    }
    arm_poll_give_param();
    /* Formatting runs on main_loop's 6KB stack, outside the parameter lock. */
    log_bridge_diagnostics(&diagnostic);
    /* Consumers may acquire the parameter lock. Invoke only after unlocking. */
    if(completed)for(unsigned i=0;i<2;i++)if(callbacks[i])callbacks[i](CS_CMD_WRITE_CTRLPARAM,index,2,result);
}
void arm_poll_set_quiet(bool quiet)
{atomic_store(&s_quiet,quiet);panel_bus_set_quiet(quiet);}
void arm_poll_request_info(void){}
void arm_poll_request_config(void)
{
    uint16_t values[CTRL_PARAM_COUNT];uint32_t revision=0;arm_ctrl_snapshot_cb_t cb=NULL;bool complete=true;
    if(!arm_poll_take_param())return;
    for(unsigned i=0;i<CTRL_PARAM_COUNT;i++){values[i]=g_ctrl_param[i];if(!s_config_valid[i])complete=false;}
    revision=s_revision;cb=s_ctrl_cb;arm_poll_give_param();
    /* This legacy callback has no validity mask, so never publish absent fields
     * as zero. The ordinary telemetry path publishes a Modbus snapshot. */
    if(complete && revision && cb)cb(values,CTRL_PARAM_COUNT,revision);
}
static int enqueue_locked(uint16_t index,uint16_t value,bool cloud,bool wire)
{
    if(atomic_load(&s_quiet) || atomic_load(&s_iap_busy))return ARM_WRITE_UPGRADE_BUSY;
    if(s_write.pending || s_write.completed)return ARM_WRITE_BUSY;
    int local=local_slot(index);
    if(local>=0){
        uint16_t native=value;
        if(wire && index==15){if(value>1)return ARM_WRITE_INVALID;native=(uint16_t)(1U-value);}
        if(native>1)return ARM_WRITE_INVALID;
        panel_preferences_t change={0};
        static const unsigned fields[]={PANEL_PREF_ALARM,PANEL_PREF_BLANK,PANEL_PREF_BUZZER};
        if(local==0)change.alarm=native;else if(local==1)change.blank=native;else change.buzzer=native;
        if(!panel_preferences_update(&change,fields[local]))return ARM_WRITE_SAVE_FAILED;
        local_load();update_config_locked();
        s_write.index=index;s_write.value=value;s_write.cloud=cloud;s_write.result=0;s_write.completed=cloud;
        if(!cloud)atomic_store(&s_ui_write_result,0);
        return ARM_WRITE_ACCEPTED;
    }
    if(!atomic_load(&s_bridge_started) || !cached_context_current())return ARM_WRITE_NOT_READY;
    s_mb.now_ms=now_ms();panel_command_t command={0};
    if(!full_mb_make_write(&s_mb,index,value,wire,&command))return ARM_WRITE_UNSUPPORTED;
    uint32_t sequence=0;
    if(!panel_bus_submit_in_context(&command,s_mb.context_generation,&sequence))return ARM_WRITE_BUSY;
    s_write.index=index;s_write.value=value;s_write.cloud=cloud;s_write.sequence=sequence;
    s_write.pending=true;s_write.completed=false;
    if(!cloud)atomic_store(&s_ui_write_result,1);
    return ARM_WRITE_ACCEPTED;
}
int arm_poll_send_write(uint8_t cmd,uint16_t index,uint16_t length,const uint8_t *data)
{
    if(cmd!=CS_CMD_WRITE_CTRLPARAM)return ARM_WRITE_UNSUPPORTED;
    if(length!=2 || !data)return ARM_WRITE_INVALID;
    if(!arm_poll_take_param())return ARM_WRITE_NOT_READY;
    int result=enqueue_locked(index,(uint16_t)(data[0]|((uint16_t)data[1]<<8)),true,true);
    arm_poll_give_param();return result;
}
bool arm_poll_write_pending(void)
{
    if(!arm_poll_take_param())return true;
    bool pending=s_write.pending || s_write.completed;arm_poll_give_param();return pending;
}
void arm_poll_mark_utc_done(void){s_last_utc_ms=now_ms();}
uint32_t arm_poll_last_utc_ms(void){return s_last_utc_ms;}
bool arm_poll_take_param(void)
{return s_lock && xSemaphoreTake(s_lock,pdMS_TO_TICKS(100))==pdTRUE;}
void arm_poll_give_param(void){if(s_lock)xSemaphoreGive(s_lock);}
const char *full_modbus_registry_model(void)
{
    if(!s_lock || xSemaphoreTake(s_lock,0)!=pdTRUE)return NULL;
    const char *model=full_mb_registry_model(&s_mb);
    xSemaphoreGive(s_lock);
    return model;
}
void arm_poll_set_write_cb(arm_write_result_cb_t cb)
{
    if(!cb || !arm_poll_take_param())return;
    if(!s_write_cb[0])s_write_cb[0]=cb;else s_write_cb[1]=cb;
    arm_poll_give_param();
}
void arm_poll_set_ctrl_snapshot_cb(arm_ctrl_snapshot_cb_t cb)
{if(arm_poll_take_param()){s_ctrl_cb=cb;arm_poll_give_param();}}
bool direct_config_get(uint16_t index,uint16_t *value)
{
    if(!value || index>=DIRECT_DSP_CONFIG_COUNT || !arm_poll_take_param())return false;
    int local=local_slot(index);s_mb.now_ms=now_ms();
    bool known=local>=0 || read_config_locked(index,false,value);
    if(local>=0)*value=s_local[local];
    arm_poll_give_param();return known;
}
bool direct_config_get_wire(uint16_t index,uint16_t *value)
{
    if(!value || index>=DIRECT_DSP_CONFIG_COUNT || !arm_poll_take_param())return false;
    int local=local_slot(index);s_mb.now_ms=now_ms();
    bool known=local>=0 || read_config_locked(index,true,value);
    if(local>=0)*value=index==15?(uint16_t)(1U-s_local[local]):s_local[local];
    arm_poll_give_param();return known;
}
bool full_modbus_cloud_config_snapshot(uint16_t *values,bool *valid,uint32_t *revision)
{
    if(!values || !valid || !revision || !arm_poll_take_param())return false;
    s_mb.now_ms=now_ms();
    bool observed=false;
    for(unsigned i=0;i<FULL_MB_CLOUD_CONFIG_COUNT;i++){
        int local=local_slot((uint16_t)i);
        uint16_t index=i<CTRL_PARAM_COUNT?(uint16_t)i:(uint16_t)(FULL_MB_POWER_SAVING+i-CTRL_PARAM_COUNT);
        uint16_t value=0;
        bool remote=local<0 && read_config_locked(index,true,&value);
        observed|=remote;
        valid[i]=local>=0 || remote;
        if(local>=0)value=i==15?(uint16_t)(1U-s_local[local]):s_local[local];
        values[i]=valid[i]?value:0;
    }
    *revision=s_revision;
    arm_poll_give_param();
    return observed;
}
bool direct_config_observed_snapshot_wire(direct_config_observation_t *out)
{
    if(!out || !arm_poll_take_param())return false;
    memset(out,0,sizeof(*out));s_mb.now_ms=now_ms();bool any=false;uint32_t oldest=s_mb.now_ms;
    for(unsigned i=0;i<DIRECT_DSP_CONFIG_COUNT;i++){
        /* Only actual inverter observations count, never local preferences. */
        out->valid[i]=local_slot((uint16_t)i)<0 && read_config_locked((uint16_t)i,true,&out->values[i]);
        if(out->valid[i])any=true;
    }
    const uint16_t regs[]={0x140,0x142,0x143,0x150,0x2a1,0x351};
    for(unsigned i=0;i<sizeof(regs)/sizeof(regs[0]);i++)if(panel_fresh(&s_mb,regs[i]) &&
        (s_mb.now_ms-s_mb.updated_ms[panel_slot(regs[i])])>(s_mb.now_ms-oldest))oldest=s_mb.updated_ms[panel_slot(regs[i])];
    out->received_ms=oldest;out->age_ms=s_mb.now_ms-oldest;out->sequence=s_observation_sequence;
    arm_poll_give_param();return any;
}
void direct_config_snapshot(uint16_t values[DIRECT_DSP_CONFIG_COUNT],bool valid[DIRECT_DSP_CONFIG_COUNT])
{
    if(!values || !valid)return;
    memset(values,0,sizeof(uint16_t)*DIRECT_DSP_CONFIG_COUNT);memset(valid,0,sizeof(bool)*DIRECT_DSP_CONFIG_COUNT);
    if(!arm_poll_take_param())return;
    s_mb.now_ms=now_ms();
    for(unsigned i=0;i<DIRECT_DSP_CONFIG_COUNT;i++){
        int local=local_slot((uint16_t)i);
        valid[i]=local>=0 || read_config_locked((uint16_t)i,false,&values[i]);
        if(local>=0)values[i]=s_local[local];
    }
    arm_poll_give_param();
}
bool direct_config_writable(uint16_t index)
{
    if(index>=DIRECT_DSP_CONFIG_COUNT || !arm_poll_take_param())return false;
    s_mb.now_ms=now_ms();
    bool writable=!s_write.pending && !s_write.completed && !atomic_load(&s_quiet) && !atomic_load(&s_iap_busy) &&
        (local_slot(index)>=0 || (cached_context_current() && full_mb_config_writable(&s_mb,index)));
    arm_poll_give_param();return writable;
}
int direct_config_write(uint16_t index,uint16_t value)
{
    if(!arm_poll_take_param())return ARM_WRITE_NOT_READY;
    int result=enqueue_locked(index,value,false,false);arm_poll_give_param();return result;
}
int direct_config_last_write_result(void){return atomic_load(&s_ui_write_result);}
int direct_config_reset_local(void)
{
    if(!arm_poll_take_param())return ARM_WRITE_NOT_READY;
    if(s_write.pending || s_write.completed || atomic_load(&s_iap_busy)){
        arm_poll_give_param();return ARM_WRITE_BUSY;
    }
    uint16_t defaults[3]={1,0,1};bool saved=local_save(defaults);
    if(saved){memcpy(s_local,defaults,sizeof(s_local));update_config_locked();atomic_store(&s_ui_write_result,0);}
    arm_poll_give_param();return saved?ARM_WRITE_ACCEPTED:ARM_WRITE_SAVE_FAILED;
}
bool direct_battery_config_get(direct_battery_config_t *config){(void)config;return false;}
bool direct_battery_config_profiles(direct_battery_config_t profiles[DIRECT_BATTERY_PROFILE_COUNT])
{if(profiles)memset(profiles,0,sizeof(*profiles)*DIRECT_BATTERY_PROFILE_COUNT);return false;}
int direct_battery_config_write(const direct_battery_config_t *config,bool cloud)
{(void)config;(void)cloud;return ARM_WRITE_PROTOCOL_UNSUPPORTED;}
bool direct_dsp_get_status(direct_dsp_status_t *status)
{uint32_t received;return direct_dsp_get_status_sample(status,&received);}
uint32_t full_panel_bms_generation(void)
{
    return atomic_load(&s_bms_mode);
}
bool full_panel_try_link_sample(full_panel_link_sample_t *out)
{
    if(!out || !s_lock || xSemaphoreTake(s_lock,0)!=pdTRUE)return false;
    out->context=s_context_generation;
    out->polls=g_arm_stat.poll_count;
    out->lcd_12ku=s_mb.lcd_12ku_kw!=0;
    out->errors=g_arm_stat.err_count;
    out->status=s_status;
    out->status_ms=s_status_last_ms;
    out->status_valid=s_status_valid;
    out->measurement=g_run_param;
    out->measured_ms=s_measurement_last_ms;
    out->bms=s_bms;
#ifdef PANEL_USB_UNIFIED_RELEASE
    if(s_42_published[0])memcpy(out->pylon_dump,s_42_published,sizeof(out->pylon_dump));
    else out->pylon_dump[0]=0;
#endif
    out->bms_ms=s_bms_last_ms;
    out->bms_generation=full_panel_bms_generation();
    xSemaphoreGive(s_lock);
    return true;
}
bool direct_dsp_get_status_sample(direct_dsp_status_t *status,uint32_t *received)
{
    if(!status || !received || !arm_poll_take_param())return false;
    bool valid=s_context_generation==panel_bus_context_generation() &&
        s_status_valid && now_ms()-s_status_last_ms<=5000U;
    if(valid){*status=s_status;*received=s_status_last_ms;}
    arm_poll_give_param();return valid;
}
bool direct_dsp_get_measurement(RunParamDef *measurement,uint32_t *received)
{
    if(!measurement || !received || !arm_poll_take_param())return false;
    bool valid=s_context_generation==panel_bus_context_generation() &&
        s_measurement_last_ms && now_ms()-s_measurement_last_ms<=FULL_MB_MEASUREMENT_FRESH_MS;
    if(valid){*measurement=g_run_param;*received=s_measurement_last_ms;}
    arm_poll_give_param();return valid;
}
bool direct_modbus_get_partial_telemetry(RunParamDef *measurement,bool words[RUN_PARAM_WORDS])
{
    if(!arm_poll_take_param())return false;
    s_mb.now_ms=now_ms();
    bool valid=!atomic_load(&s_quiet) && s_context_generation==panel_bus_context_generation() &&
        full_mb_partial_telemetry(&s_mb,measurement,words);
    arm_poll_give_param();return valid;
}
bool direct_dsp_get_diagnostics(direct_dsp_diagnostics_t *out)
{
    if(!out || !arm_poll_take_param())return false;
    memset(out,0,sizeof(*out));out->rx_errors=s_mb.errors;
    out->cmd04=s_mb.polls;out->last_measurement_ms=s_measurement_last_ms;out->last_status_ms=s_status_last_ms;
    out->task_running=atomic_load(&s_bridge_started) && panel_bus_software_healthy();
    out->quiet=atomic_load(&s_quiet);out->poll_hold_reason=out->quiet?1U:0U;
    arm_poll_give_param();return true;
}
bool direct_bms_get_snapshot(direct_bms_measurement_t *measurement,uint32_t *age)
{
    if(!measurement || !age || !arm_poll_take_param())return false;
    bool valid=s_bms_last_ms!=0;
    if(valid){*measurement=s_bms;*age=now_ms()-s_bms_last_ms;}
    else {memset(measurement,0,sizeof(*measurement));*age=UINT32_MAX;}
    arm_poll_give_param();return valid;
}
#ifdef PANEL_BMS_GATEWAY_ENABLED
bool panel_bms_gateway_snapshot(direct_bms_measurement_t *sample, uint32_t *age_ms, const char **reason)
{
    /* The general snapshot mutex can be held by display or storage work. */
    portENTER_CRITICAL(&s_bms_snapshot_lock);
    const uint32_t sampled_ms = s_bms_last_ms;
    /* Capture the reason with the same decision that gates this reply.
     * A later UI refresh may already see a recovered battery. */
    *reason = atomic_load(&s_iap_busy) ? "IAP" : atomic_load(&s_quiet) ? "PAUSE" :
              panel_bms_detection()==PANEL_BMS_DETECT_RUNNING ? "DETECT" :
              !sampled_ms ? "EMPTY" : NULL;
    const bool valid = !*reason;
    if (valid) {
        *sample = s_bms;
        if(!atomic_load(&s_gateway_sample_valid)){
            sample->gateway_permits=0;
            sample->valid_groups&=~BMS_ALARMS;
            sample->gateway_pack_info=false;
        }
    }
    portEXIT_CRITICAL(&s_bms_snapshot_lock);
    if (valid) *age_ms = now_ms() - sampled_ms;
    return valid;
}
#endif
bool direct_bms_get_summary(direct_bms_summary_t *summary)
{
    if(!summary || !arm_poll_take_param())return false;
    const panel_bms_protocol_t protocol=panel_bms_protocol_get();
    if(protocol!=PANEL_BMS_BBJ && s_bms_last_ms){
        panel_bms_encode(summary,protocol,&s_bms,s_bms_summary.received_ms);
    }else *summary=s_bms_summary;
    arm_poll_give_param();return summary->acquired;
}
bool direct_link_software_healthy(void)
{
    uint32_t now=now_ms();
    bool bms_disabled=CONFIG_DIRECT_BMS_TX_PIN<0 || CONFIG_DIRECT_BMS_RX_PIN<0;
    bool bms_healthy=bms_disabled || (atomic_load(&s_bms_started) && now-atomic_load(&s_bms_tick)<=2000U);
    return panel_bus_software_healthy() && atomic_load(&s_bridge_started) && bms_healthy &&
        now-atomic_load(&s_bridge_tick)<=2000U;
}
bool direct_bms_identity_request(void)
{
    if(!atomic_load(&s_bms_started) || atomic_load(&s_quiet) || !arm_poll_take_param())return false;
    bool accepted=panel_bms_protocol_get()==PANEL_BMS_BBJ && !s_bms_identity_pending &&
        s_bms_last_ms && now_ms()-s_bms_last_ms<=5000U;
    if(accepted){memset(&s_bms_identity,0,sizeof(s_bms_identity));s_bms_identity_next=0;
        s_bms_identity_last_ms=0;s_bms_identity_generation++;s_bms_identity_pending=true;}
    arm_poll_give_param();return accepted;
}
bool direct_bms_identity_snapshot(direct_bms_identity_t *identity,bool *pending,uint8_t *queried,uint32_t *age)
{
    if(!identity || !pending || !queried || !age || !arm_poll_take_param())return false;
    *identity=s_bms_identity;*pending=s_bms_identity_pending;*queried=s_bms_identity_next;
    *age=s_bms_identity_last_ms?now_ms()-s_bms_identity_last_ms:UINT32_MAX;
    arm_poll_give_param();return true;
}

