/* USB Serial/JTAG is a byte stream. The only code touching UART0 is the
 * Modbus owner. The factory parser and diagnostic log sink are not attached. */
#include "panel_usb_upgrade.h"
#ifdef ESP_PLATFORM
#include "hal/usb_serial_jtag_ll.h"
#endif
enum { USB_FRAGMENT_MS=100, USB_TURN_MS=30,
       USB_UNPLUG_MS=2000, USB_EXIT_QUIET_MS=1000 };
enum { USB_IDLE, USB_ARMING, USB_RAW, USB_ENDING };
static atomic_uint usb_phase;
static atomic_bool usb_installed;
static atomic_uint usb_last_io;
static atomic_uint usb_uart_baud;
/* One UART owner writes these counters. The display never locks the stream. */
static atomic_uint usb_pc_rx,usb_uart_tx,usb_uart_rx,usb_exit_reason;
void panel_bus_usb_stats(panel_usb_upgrade_stats_t *out)
{
    uint32_t last=atomic_load(&usb_last_io);
    out->idle_seconds=(uptime(NULL)-last)/1000U;
    out->pc_rx=atomic_load(&usb_pc_rx);
    out->uart_tx=atomic_load(&usb_uart_tx);
    out->uart_rx=atomic_load(&usb_uart_rx);
    out->baud=atomic_load(&usb_uart_baud);
    out->reason=atomic_load(&usb_exit_reason);
}
static struct {
    uint8_t request[PANEL_MB_MAX],reply[PANEL_MB_MAX];
    unsigned used,offset,pending,burst;
    uint32_t burst_ms;
    unsigned upstream,up_offset;
    bool unplugged;
    uint32_t fragment_ms,first_ms,turn_ms,disconnected_ms,up_ms;
    bool discard,turn;
} bridge;

/* Only observe the start of a request, never look for command bytes inside
 * a firmware block. Do not alter the stream or manufacture an ACK. */
static struct {
    uint8_t tx[11],rx[8];
    unsigned sent,received;
    uint32_t stamp,rate;
} speed;

static void usb_observe_request(const uint8_t *p,unsigned n,uint32_t now)
{
    if(speed.received || now-speed.stamp>100U)memset(&speed,0,sizeof(speed));
    speed.stamp=now;
    speed.rate=0;
    if(n>sizeof(speed.tx)-speed.sent){speed.sent=sizeof(speed.tx);return;}
    memcpy(speed.tx+speed.sent,p,n);
    speed.sent+=n;
    const uint8_t *q=speed.tx;
    if(q[0]!=s_live.config.address || q[2]!=0x40 || q[3]!=0)return;
    unsigned index;
    if(speed.sent==11 && q[1]==16 && q[4]==0 && q[5]==1 && q[6]==2)index=8;
    else if(speed.sent==8 && q[1]==6)index=5;
    else return;
    if(q[index-1]>3 || panel_mb_crc(q,speed.sent))return;
    if(q[index]==0x21)speed.rate=9600;
    if(q[index]==0x22)speed.rate=38400;
    if(q[index]==0x23)speed.rate=115200;
}

static bool usb_observe_reply(const uint8_t *p,unsigned n,uint32_t now)
{
    if(!speed.rate || bridge.pending || now-speed.stamp>1500U ||
       n>sizeof(speed.rx)-speed.received){
        speed.rate=0;speed.received=1;return true;
    }
    memcpy(speed.rx+speed.received,p,n);
    speed.received+=n;
    if(speed.received<8)return true;
    unsigned rate=speed.rate;
    speed.rate=0;
    if(memcmp(speed.rx,speed.tx,6) || panel_mb_crc(speed.rx,8))return true;
    if(rate!=atomic_load(&usb_uart_baud)){
        if(uart_wait_tx_done(UART_NUM_0,pdMS_TO_TICKS(50))!=ESP_OK ||
           uart_set_baudrate(UART_NUM_0,rate)!=ESP_OK)return false;
        atomic_store(&usb_uart_baud,rate);
    }
    return true;
}

bool panel_bus_usb_start(void)
{
    usb_serial_jtag_driver_config_t config={.tx_buffer_size=1024,.rx_buffer_size=4096};
    if(!s_running || usb_serial_jtag_driver_install(&config)!=ESP_OK)return false;
    atomic_store(&usb_installed,true);
    return true;
}

bool panel_bus_usb_healthy(void)
{return atomic_load(&usb_installed) && panel_bus_software_healthy();}
bool panel_bus_usb_upgrading(void)
{return atomic_load(&usb_phase)!=USB_IDLE;}
bool panel_bus_usb_ready(void)
{return atomic_load(&usb_phase)==USB_RAW;}

/* Held from the operator's confirmation through the UART owner's cleanup.
 * Neither local/remote commands nor an ESP/BMS OTA may enter in between. */
bool panel_bus_usb_set_upgrade(bool enable)
{
    if(!enable){
        unsigned phase=USB_RAW;
        return uptime(NULL)-atomic_load(&usb_last_io)>=USB_EXIT_QUIET_MS &&
               atomic_compare_exchange_strong(&usb_phase,&phase,USB_ENDING);
    }
    if(!panel_bus_usb_healthy() || !usb_serial_jtag_is_connected() ||
       !ota_service_admin_begin())return false;
    xSemaphoreTake(s_lock,portMAX_DELAY);
    bool ok=!s_reserved && !atomic_load(&s_quiet) && !s_shared.scanning && !panel_bus_usb_upgrading();
    if(ok){
        s_reserved=s_shared.command_busy=true;
        atomic_store(&usb_phase,USB_ARMING);
    }
    xSemaphoreGive(s_lock);
    if(!ok)ota_service_admin_end();
    return ok;
}

static bool usb_discard_input(void)
{
    uint8_t bytes[128];
    bool received=false;
    for(unsigned i=0;i<32 && usb_serial_jtag_read_bytes(bytes,sizeof(bytes),0)>0;i++)received=true;
    bridge.used=bridge.burst=0;bridge.discard=bridge.turn=false;
    return received;
}

static bool usb_reply(const uint8_t *bytes,unsigned count)
{
    while(count){
        if(!usb_serial_jtag_is_connected())return false;
        int n=usb_serial_jtag_write_bytes(bytes,count,pdMS_TO_TICKS(50));
        if(n<=0)return false;
        bytes+=n;count-=(unsigned)n;
    }
    return true;
}

static void usb_exception(const uint8_t *request,uint8_t code)
{
    uint8_t reply[5]={request[0],(uint8_t)(request[1]|0x80),code};
    uint16_t crc=panel_mb_crc(reply,3);
    reply[3]=(uint8_t)crc;reply[4]=(uint8_t)(crc>>8);
    (void)usb_reply(reply,sizeof(reply));
}

static uint16_t usb_word(const uint8_t *p)
{return (uint16_t)((uint16_t)p[0]<<8|p[1]);}

/* Never scan through invalid payloads looking for an embedded write. Consume
 * only one complete ADU, leaving a coalesced next request in the USB FIFO. */
static int usb_request(void)
{
    uint32_t now=uptime(NULL);
    if(bridge.discard || (bridge.used && now-bridge.fragment_ms>=USB_FRAGMENT_MS)){
        if(now-bridge.fragment_ms<USB_FRAGMENT_MS){
            if(usb_discard_input())bridge.fragment_ms=now;
            bridge.discard=true;return 0;
        }
        bridge.used=0;bridge.discard=false;
    }
    uint8_t *p=bridge.request;
    for(unsigned step=0;step<8;step++){
        unsigned need=7;
        if(bridge.used>=7){
            if(!p[0] || p[0]>247 || (p[1]!=3 && p[1]!=4 && p[1]!=6 && p[1]!=16))goto invalid;
            need=p[1]==16?9U+p[6]:8U;
            if(need>PANEL_MB_MAX)goto invalid;
        }
        int n=usb_serial_jtag_read_bytes(p+bridge.used,need-bridge.used,0);
        if(n<=0)return 0;
        if(!bridge.used)bridge.first_ms=now;
        bridge.fragment_ms=now;
        bridge.used+=(unsigned)n;
        if(need==7 || bridge.used<need)continue;
        bridge.used=0;
        if(panel_mb_crc(p,need))goto invalid;
        unsigned count=usb_word(p+4);
        if(p[1]!=6 && (!count || count>(p[1]==16?123U:125U) ||
           (p[1]==16 && p[6]!=count*2U))){usb_exception(p,3);return 0;}
        if(p[1]!=6 && usb_word(p+2)+count>65536U){usb_exception(p,2);return 0;}
        return (int)need;
    }
    return 0;
invalid:
    usb_discard_input();bridge.discard=true;bridge.fragment_ms=now;
    return 0;
}

static void usb_wait_gap(void)
{
    uint32_t baud=s_live.config.baud;
    uint32_t gap=(38500U+baud-1)/baud+2U,elapsed=uptime(NULL)-s_last_end;
    if(elapsed<gap)sleep_ms(NULL,gap-elapsed);
}

static bool usb_send_uart(const uint8_t *data,unsigned size)
{
    unsigned sent=0;
    uint32_t start=uptime(NULL),limit=200U+size*11000U/s_live.config.baud;
    while(sent<size){
        atomic_store(&s_tick,uptime(NULL));
        int n=uart_tx_chars(UART_NUM_0,(const char *)data+sent,size-sent);
        if(n<0 || uptime(NULL)-start>=limit)return false;
        sent+=(unsigned)n;
        if(sent<size)sleep_ms(NULL,1);
    }
    while(uart_wait_tx_done(UART_NUM_0,pdMS_TO_TICKS(10))!=ESP_OK){
        atomic_store(&s_tick,uptime(NULL));
        if(uptime(NULL)-start>=limit)return false;
    }
    return true;
}

/* Return only the inverter's actual, CRC-checked response, including a
 * Modbus exception. A timeout is silence. A write is never retried here. */
static void usb_exchange(unsigned size)
{
    const uint8_t *p=bridge.request;
    uint8_t *r=bridge.reply;
    bool read=p[1]==3 || p[1]==4;
    usb_wait_gap();
    const panel_profile_t profile=s_live.config.profile_override==PANEL_PROFILE_UNKNOWN?
        s_live.detected_profile:s_live.config.profile_override;
    if(read && p[0]==s_live.config.address && s_have_request &&
       (profile==PANEL_PROFILE_3KU || profile==PANEL_PROFILE_UNKNOWN)){
        uint32_t elapsed=uptime(NULL)-s_last_request_start;
        if(elapsed<PANEL_3KU_READ_PERIOD_MS)sleep_ms(NULL,PANEL_3KU_READ_PERIOD_MS-elapsed+1U);
    }
    /* The inverter's UserSet area shares the existing write interval with
     * local, BLE and cloud commands. Do not apply it to bootloader traffic. */
    bool setting=!read && p[0]==s_live.config.address && p[2]==0x41;
    if(setting && s_control.have_write){
        uint32_t elapsed=uptime(NULL)-s_control.last_write_ms;
        if(elapsed<PANEL_WRITE_GAP_MS)sleep_ms(NULL,PANEL_WRITE_GAP_MS-elapsed);
    }
    uart_flush_input(UART_NUM_0);
    bool ota=false;
    if(!usb_serial_jtag_is_connected() || atomic_load(&s_quiet))return;
    if(!ota_service_try_get_panel_status(NULL,&ota,NULL) || ota){usb_exception(p,6);return;}
    s_last_request_start=uptime(NULL);s_have_request=true;
    if(setting){s_control.last_write_ms=s_last_request_start;s_control.have_write=true;}
    if(!usb_send_uart(p,size))return;
    unsigned expected=read?5U+2U*usb_word(p+4):8U;
    uint32_t start=uptime(NULL),timeout=500U+expected*11000U/s_live.config.baud;
    unsigned have=0;
    while(uptime(NULL)-start<timeout){
        atomic_store(&s_tick,uptime(NULL));
        uint8_t chunk[64];
        int n=uart_read_bytes(UART_NUM_0,chunk,sizeof(chunk),pdMS_TO_TICKS(5));
        if(n<0 || !usb_serial_jtag_is_connected())return;
        for(int i=0;i<n;i++){
            r[have++]=chunk[i];
            /* A valid register value can contain a complete exception ADU.
             * Do not recognize nested exception bytes inside a response. */
            bool matching=have>=3 && r[0]==p[0] && r[1]==p[1] && (!read || r[2]==expected-5);
            if(have>=5 && !matching){
                const uint8_t *ex=r+have-5;
                if(ex[0]==p[0] && ex[1]==(p[1]|0x80U) && !panel_mb_crc(ex,5)){
                    (void)usb_reply(ex,5);return;
                }
            }
            if(have<expected)continue;
            if(matching && (read || !memcmp(r,p,6)) &&
               !panel_mb_crc(r,expected)){
                (void)usb_reply(r,expected);return;
            }
            memmove(r,r+1,--have);
        }
    }
}

static void usb_release(void)
{
    xSemaphoreTake(s_lock,portMAX_DELAY);
    s_reserved=false;
    publish_locked(&s_live);
    xSemaphoreGive(s_lock);
}

/* Forward the OEM byte stream, including non-Modbus boot handshakes.
 * No synthetic ACKs or interpretation of the firmware payload. */
static bool usb_upgrade_step(void)
{
    uint32_t now=uptime(NULL);
    if(atomic_load(&usb_phase)==USB_ARMING){
        usb_wait_gap();
        uart_flush_input(UART_NUM_0);
        usb_discard_input();
        bridge.pending=bridge.offset=0;
        bridge.unplugged=false;bridge.upstream=0;
        memset(&speed,0,sizeof(speed));
        atomic_store(&usb_uart_baud,s_live.config.baud);
        usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_INTR_BUS_RESET);
        atomic_store(&usb_pc_rx,0);
        atomic_store(&usb_uart_tx,0);
        atomic_store(&usb_uart_rx,0);
        atomic_store(&usb_exit_reason,USB_EXIT_MANUAL);
        atomic_store(&usb_last_io,now);
        atomic_store(&usb_phase,USB_RAW);
        return true;
    }
    bool connected=usb_serial_jtag_is_connected();
    /* SOF monitoring can briefly report offline. Freeze both directions
     * until SOF returns. Never replay a partial block after a bus reset. */
    if(!connected && !bridge.unplugged){bridge.unplugged=true;bridge.disconnected_ms=now;}
    bool ending=atomic_load(&usb_phase)==USB_ENDING;
    bool lost=bridge.unplugged && now-bridge.disconnected_ms>=USB_UNPLUG_MS;
    bool reset=(usb_serial_jtag_ll_get_intraw_mask()&USB_SERIAL_JTAG_INTR_BUS_RESET)!=0;
    if(ending || lost || reset ||
       now-atomic_load(&usb_last_io)>=USB_UPGRADE_IDLE_MS){
        if(!ending)atomic_store(&usb_exit_reason,reset?USB_EXIT_RESET:lost?USB_EXIT_UNPLUGGED:USB_EXIT_IDLE);
        atomic_store(&usb_phase,USB_ENDING);
        /* Wait out the on-wire tail before restoring the polling schedule. */
        /* At 1200 baud even a full 128-byte hardware FIFO drains in 1.2s. */
        (void)uart_wait_tx_done(UART_NUM_0,pdMS_TO_TICKS(1300));
        if(atomic_load(&usb_uart_baud)!=s_live.config.baud &&
           uart_set_baudrate(UART_NUM_0,s_live.config.baud)!=ESP_OK){
            atomic_store(&usb_exit_reason,USB_EXIT_BAUD);
            return true; /* Keep exclusive ownership until the original rate is restored. */
        }
        atomic_store(&usb_uart_baud,s_live.config.baud);
        usb_discard_input();uart_flush_input(UART_NUM_0);
        bridge.pending=bridge.offset=0;
        s_last_end=uptime(NULL);
        panel_device_context_reset(&s_live,&s_live.config);
        atomic_store(&s_context_generation,s_live.context_generation);
        s_live.write_state=PANEL_WRITE_IDLE;s_live.exception=0;
        memset(&s_live.uart_diagnostics,0,sizeof(s_live.uart_diagnostics));
        s_read_at=0;s_have_read=s_have_request=false;s_rx=(exchange_trace_t){0};s_failed_rx=(exchange_trace_t){0};
        xSemaphoreTake(s_lock,portMAX_DELAY);
        s_setting_applied=s_setting_version-1U;
        xSemaphoreGive(s_lock);
        atomic_store(&s_diag_request,false);
        usb_release();
        atomic_store(&usb_phase,USB_IDLE);
        ota_service_admin_end();
        return false;
    }
    if(!connected)return true;
    bridge.unplugged=false;
    if(!bridge.pending){
        int n=usb_serial_jtag_read_bytes(bridge.request,sizeof(bridge.request),0);
        if(n<0)goto io_error;
        if(n>0){
            usb_observe_request(bridge.request,(unsigned)n,now);
            bridge.offset=0;bridge.pending=(unsigned)n;
            atomic_fetch_add(&usb_pc_rx,(unsigned)n);
            atomic_store(&usb_last_io,now);
        }
    }
    if(bridge.pending){
        int n=uart_tx_chars(UART_NUM_0,(const char *)bridge.request+bridge.offset,bridge.pending);
        if(n<0)goto io_error;
        if(n>0){
            atomic_fetch_add(&usb_uart_tx,(unsigned)n);
            bridge.pending-=(unsigned)n;bridge.offset+=(unsigned)n;
            atomic_store(&usb_last_io,now);
        }
    }
    if(!bridge.upstream){
        int n=uart_read_bytes(UART_NUM_0,bridge.reply,sizeof(bridge.reply),0);
        if(n<0)goto io_error;
        if(n>0){
            atomic_fetch_add(&usb_uart_rx,(unsigned)n);
            if(!usb_observe_reply(bridge.reply,(unsigned)n,now)){
                atomic_store(&usb_exit_reason,USB_EXIT_BAUD);
                atomic_store(&usb_phase,USB_ENDING);return true;
            }
            bridge.upstream=(unsigned)n;bridge.up_offset=0;bridge.up_ms=now;
            atomic_store(&usb_last_io,now);
        }
    }
    while(bridge.upstream){
        int n=usb_serial_jtag_write_bytes(bridge.reply+bridge.up_offset,bridge.upstream,pdMS_TO_TICKS(5));
        if(n<0)goto io_error;
        if(!n){
            if(now-bridge.up_ms>=1000U){
                atomic_store(&usb_exit_reason,USB_EXIT_TX_STALL);
                atomic_store(&usb_phase,USB_ENDING);
            }
            break;
        }
        bridge.up_ms=now;bridge.up_offset+=(unsigned)n;bridge.upstream-=(unsigned)n;
    }
    return true;
io_error:
    atomic_store(&usb_exit_reason,USB_EXIT_IO);
    atomic_store(&usb_phase,USB_ENDING);
    return true;
}

/* Called between transactions by bus_task, never from the USB ISR. */
static bool usb_normal_step(void)
{
    if(!usb_serial_jtag_is_connected() || atomic_load(&s_quiet)){
        usb_discard_input();return false;
    }
    /* Give the panel scheduler a turn even when a PC never stops reading.
     * Partial requests stay buffered but never reserve the physical bus. */
    if(bridge.burst && (bridge.burst>=4 || uptime(NULL)-bridge.burst_ms>=220U)){
        bridge.burst=0;bridge.turn=false;
        return false;
    }
    int size=usb_request();
    if(!size){
        /* Allow USB packets of one ADU to arrive before a slow poll, without
         * letting a trickle of fragments hold off the panel indefinitely. */
        if(bridge.used && uptime(NULL)-bridge.first_ms<USB_FRAGMENT_MS)return true;
        if(bridge.turn && uptime(NULL)-bridge.turn_ms<USB_TURN_MS)return true;
        bridge.turn=false;bridge.burst=0;
        return false;
    }
    xSemaphoreTake(s_lock,portMAX_DELAY);
    bool allowed=!s_reserved && !s_shared.scanning && !atomic_load(&s_quiet);
    if(allowed)s_reserved=s_shared.command_busy=true;
    xSemaphoreGive(s_lock);
    if(!allowed){usb_exception(bridge.request,6);return false;}
    if(!bridge.burst++)bridge.burst_ms=uptime(NULL);
    usb_exchange((unsigned)size);
    s_last_end=uptime(NULL);
    bridge.turn=true;bridge.turn_ms=s_last_end;
    usb_release();
    return true;
}
