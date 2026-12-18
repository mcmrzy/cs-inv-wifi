#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "panel_modbus.h"
#include "panel_types.h"
#include "factory_wire.h"

enum { ESP_OK=0, UART_NUM_0=0, portMAX_DELAY=0 };
#define pdMS_TO_TICKS(t) (t)
typedef struct {unsigned tx_buffer_size,rx_buffer_size;} usb_serial_jtag_driver_config_t;
typedef struct {int valid;} exchange_trace_t;
static exchange_trace_t s_rx,s_failed_rx;
static panel_snapshot_t s_live,s_shared;
static atomic_uint s_tick,s_context_generation;
static atomic_bool s_quiet,s_diag_request;
static unsigned s_setting_applied,s_setting_version,s_last_end,s_read_at,s_lock,ms=100;
static bool s_running=true,s_have_read,s_reserved,connected=true,admin,ota,locked;
static uint8_t host[8192],tx[8192],rx[8192],result[8192],response[512];
static unsigned head,tail,ntx,nrx,nresult,nresponse,chunk=256,uart_chunk=128,flushes;
static bool fail_usb;
static uint32_t uptime(void *ctx){(void)ctx;return ms;}
static void sleep_ms(void *ctx,unsigned delay){(void)ctx;ms+=delay;}
static void xSemaphoreTake(int l,int t){(void)l;(void)t;assert(!locked);locked=true;}
static void xSemaphoreGive(int l){(void)l;assert(locked);locked=false;}
static void publish_locked(const panel_snapshot_t *s){assert(locked);s_shared=*s;s_shared.command_busy=s_reserved;}
static bool panel_bus_software_healthy(void){return s_running;}
static bool ota_service_admin_begin(void){if(admin || ota)return false;admin=true;return true;}
static void ota_service_admin_end(void){assert(admin);admin=false;}
static bool ota_service_try_get_panel_status(void *s,bool *busy,void *a){(void)s;(void)a;*busy=ota;return true;}
static int usb_serial_jtag_driver_install(usb_serial_jtag_driver_config_t *c){assert(c->rx_buffer_size>=256);return 0;}
static bool usb_serial_jtag_is_connected(void){return connected;}
static int usb_serial_jtag_read_bytes(void *p,unsigned count,unsigned wait){
    assert(!wait);
    if(count>chunk)count=chunk;
    if(count>tail-head)count=tail-head;
    memcpy(p,host+head,count);head+=count;return (int)count;
}
static int usb_serial_jtag_write_bytes(const void *p,unsigned count,unsigned wait){
    assert(wait && connected);if(fail_usb)return 0;
    if(count>7)count=7;
    assert(nresult+count<=sizeof(result));memcpy(result+nresult,p,count);nresult+=count;return (int)count;
}
static void uart_flush_input(int port){assert(!port);nrx=0;flushes++;}
static int uart_tx_chars(int port,const char *p,unsigned n){
    assert(!port && s_reserved && s_shared.command_busy && !locked);
    if(n>uart_chunk)n=uart_chunk;
    assert(ntx+n<=sizeof(tx));memcpy(tx+ntx,p,n);ntx+=n;return (int)n;
}
static int uart_wait_tx_done(int port,unsigned wait){
    assert(!port && wait);memcpy(rx,response,nresponse);nrx=nresponse;return 0;
}
static int uart_read_bytes(int port,void *p,unsigned n,unsigned wait){
    assert(!port);
    if(n>nrx)n=nrx;
    if(n>13)n=13;
    if(!n)ms+=wait;
    memcpy(p,rx,n);memmove(rx,rx+n,nrx-n);nrx-=n;return (int)n;
}
#include "panel_build_options.h"
#include "panel_control.h"
static panel_control_t s_control;
static uint32_t s_last_request_start;
static bool s_have_request;
enum {USB_SERIAL_JTAG_INTR_BUS_RESET=512};
static unsigned usb_flags,baud=9600;
static bool reject_rate;
static unsigned usb_serial_jtag_ll_get_intraw_mask(void){return usb_flags;}
static void usb_serial_jtag_ll_clr_intsts_mask(unsigned mask){usb_flags&=~mask;}
static int uart_set_baudrate(int port,unsigned rate){assert(!port);if(reject_rate)return -1;baud=rate;return ESP_OK;}
#include "panel_usb_bridge.inc"

static void append(const void *p,unsigned n){assert(tail+n<=sizeof(host));memcpy(host+tail,p,n);tail+=n;}
static unsigned finish(uint8_t *p,unsigned n){
    unsigned c=panel_mb_crc(p,n);p[n++]=(uint8_t)c;p[n++]=(uint8_t)(c>>8);return n;
}
static void reset_io(void){
    assert(!s_reserved && !admin && !locked && !panel_bus_usb_upgrading());
    head=tail=ntx=nresult=nrx=nresponse=0;chunk=256;uart_chunk=128;
    ms+=150;usb_normal_step();
}
static void check_rtu(void){
    uint8_t q[256]={0};assert(panel_mb_read(37,0x42,1,q)==8);
    uint8_t a[7]={37,3,2,0,5};finish(a,5);memcpy(response,a,7);nresponse=7;
    append(q,3);usb_normal_step();assert(!ntx);
    ms+=2;append(q+3,5);assert(usb_normal_step());
    assert(ntx==8 && !memcmp(q,tx,8) && nresult==7 && !memcmp(a,result,7));
    assert(!s_reserved && !s_shared.command_busy && s_live.config.address==1);
    reset_io();s_live.config.profile_override=PANEL_PROFILE_3KU;
    panel_mb_read(1,0x42,1,q);a[0]=1;finish(a,5);memcpy(response,a,7);nresponse=7;
    append(q,8);append(q,8);assert(usb_normal_step());unsigned first=ms;
    assert(usb_normal_step() && ms-first>=PANEL_3KU_READ_PERIOD_MS && nresult==14);
    s_live.config.profile_override=PANEL_PROFILE_UNKNOWN;
    reset_io();panel_mb_read_input(247,0xff83,125,q);append(q,8);
    response[0]=247;response[1]=4;response[2]=250;
    for(unsigned i=3;i<253;i++)response[i]=(uint8_t)i;
    response[3]=247;response[4]=0x84;response[5]=2;finish(response+3,3);
    nresponse=finish(response,253);usb_normal_step();
    assert(ntx==8 && nresult==255 && !memcmp(result,response,255));
    reset_io();q[0]=19;q[1]=6;q[2]=0x41;q[3]=0x23;q[4]=0;q[5]=2;finish(q,6);
    memcpy(response,q,8);nresponse=8;
    for(int i=0;i<5;i++)append(q,8);
    for(int i=0;i<4;i++)assert(usb_normal_step());
    assert(!usb_normal_step() && ntx==32 && head==32);
    assert(usb_normal_step() && ntx==40 && nresult==40 && !memcmp(tx,result,40));
    reset_io();q[0]=1;finish(q,6);memcpy(response,q,8);nresponse=8;
    s_control.have_write=true;s_control.last_write_ms=ms;first=ms;
    append(q,8);usb_normal_step();
    assert(ntx==8 && nresult==8 && s_control.last_write_ms-first>=PANEL_WRITE_GAP_MS);
    q[0]=19;finish(q,6);
    reset_io();append(q,8);memcpy(response,q,8);response[3]++;nresponse=finish(response,6);
    unsigned begin=ms;usb_normal_step();assert(ntx==8 && !nresult && ms-begin>=500);
    usb_normal_step();assert(ntx==8); /* timeout never repeats a write */
    reset_io();append(q,8);memcpy(response,q,8);response[0]++;finish(response,6);
    memcpy(response+8,q,8);nresponse=16;usb_normal_step();assert(nresult==8 && !memcmp(q,result,8));
    reset_io();append(q,8);memcpy(response,q,8);response[6]^=2;nresponse=8;
    usb_normal_step();assert(!nresult && ntx==8);
    reset_io();append(q,8);response[0]=19;response[1]=0x86;response[2]=2;nresponse=finish(response,3);
    usb_normal_step();assert(nresult==5 && !memcmp(result,response,5));
    reset_io();q[1]=16;q[4]=0;q[5]=123;q[6]=246;
    for(unsigned i=0;i<246;i++)q[7+i]=(uint8_t)i;
    finish(q,253);memcpy(response,q,6);nresponse=finish(response,6);
    append(q,255);chunk=3;uart_chunk=9;
    for(int i=0;i<20 && !ntx;i++){usb_normal_step();ms++;}
    assert(ntx==255 && !memcmp(tx,q,255) && nresult==8 && !memcmp(result,response,8));
    reset_io();q[254]^=1;append(q,255);usb_normal_step();assert(!ntx && !nresult);
    panel_mb_read(1,0x42,1,q);ms+=101;append(q,8);usb_normal_step();assert(ntx==8);
    reset_io();q[0]=0;finish(q,6);append(q,8);usb_normal_step();assert(!ntx && !nresult);
    reset_io();q[0]=1;q[5]=0;finish(q,6);append(q,8);usb_normal_step();
    assert(!ntx && nresult==5 && result[2]==3 && !panel_mb_crc(result,5));
    reset_io();panel_mb_read(1,0x42,1,q);
    for(unsigned i=0;i<3;i++){
        s_reserved=i==0;s_shared.scanning=i==1;ota=i==2;
        append(q,8);usb_normal_step();assert(!ntx && nresult==5 && result[2]==6);nresult=0;
        s_reserved=s_shared.scanning=ota=false;
    }
    atomic_store(&s_quiet,true);append(q,8);usb_normal_step();atomic_store(&s_quiet,false);
    usb_normal_step();assert(!ntx && !nresult && head==tail);
}
static void arm(void){
    assert(panel_bus_usb_set_upgrade(true) && admin && s_reserved && !panel_bus_usb_ready());
    assert(usb_upgrade_step() && panel_bus_usb_ready() && head==tail);
}
static void check_upgrade(void){
    reset_io();connected=false;assert(!panel_bus_usb_set_upgrade(true));connected=true;
    s_reserved=true;assert(!panel_bus_usb_set_upgrade(true) && !admin);s_reserved=false;
    ota=true;assert(!panel_bus_usb_set_upgrade(true));ota=false;
    uint8_t stream[769];for(unsigned i=0;i<sizeof(stream);i++)stream[i]=(uint8_t)(i*29);
    append(stream,37);arm();assert(!ntx);
    append(stream,sizeof(stream));uart_chunk=17;memcpy(rx,stream,305);nrx=305;
    unsigned before=flushes;
    for(int i=0;i<90;i++){assert(usb_upgrade_step());ms++;}
    assert(flushes==before && ntx==sizeof(stream) && !memcmp(tx,stream,sizeof(stream)));
    assert(nresult==305 && !memcmp(result,stream,305) && !panel_bus_usb_set_upgrade(false));
    panel_usb_upgrade_stats_t stats;
    panel_bus_usb_stats(&stats);
    assert(stats.pc_rx==769 && stats.uart_tx==769 && stats.uart_rx==305);
    ms+=1001;assert(panel_bus_usb_set_upgrade(false));append(stream,10);
    assert(!usb_upgrade_step() && head==tail && !s_reserved && !admin && !s_shared.command_busy);
    assert(atomic_load(&s_context_generation)==2 && !panel_bus_usb_upgrading());
    panel_bus_usb_stats(&stats);assert(stats.reason==USB_EXIT_MANUAL);
    reset_io();arm();ms+=62000;assert(usb_upgrade_step() && admin && s_reserved);
    panel_bus_usb_stats(&stats);
    assert(!stats.pc_rx && !stats.uart_tx && !stats.uart_rx && stats.idle_seconds==62);
    ms+=837999;append(stream,1);assert(usb_upgrade_step());
    ms+=899999;rx[0]=0x42;nrx=1;assert(usb_upgrade_step());
    ms+=899999;assert(usb_upgrade_step() && panel_bus_usb_ready());
    panel_bus_usb_stats(&stats);
    assert(stats.pc_rx==1 && stats.uart_tx==1 && stats.uart_rx==1 && stats.idle_seconds==899);
    ms++;assert(!usb_upgrade_step() && !admin && !s_reserved);
    panel_bus_usb_stats(&stats);assert(stats.reason==USB_EXIT_IDLE);
    puts("PASS USB: active at 62s, either direction resets 15 min, idle exits at 900000 ms");
    reset_io();arm();append(stream,200);uart_chunk=5;usb_upgrade_step();connected=false;
    assert(usb_upgrade_step());ms+=2001;assert(!usb_upgrade_step());connected=true;
    usb_normal_step();assert(ntx==5 && !admin && !s_reserved);
    panel_bus_usb_stats(&stats);
    assert(stats.pc_rx==200 && stats.uart_tx==5 && stats.uart_rx==0 && stats.reason==USB_EXIT_UNPLUGGED);
    reset_io();arm();rx[0]=0x55;nrx=1;fail_usb=true;
    assert(usb_upgrade_step());ms+=90;fail_usb=false;assert(usb_upgrade_step());
    assert(nresult==1 && result[0]==0x55 && admin);
    fail_usb=true;rx[0]=0x56;nrx=1;assert(usb_upgrade_step());
    ms+=1000;assert(usb_upgrade_step());fail_usb=false;assert(!usb_upgrade_step() && !admin);
    panel_bus_usb_stats(&stats);assert(stats.reason==USB_EXIT_TX_STALL && stats.uart_rx==2);
    reset_io();arm();append(stream,200);uart_chunk=5;assert(usb_upgrade_step());
    connected=false;ms+=10;assert(usb_upgrade_step() && ntx==5);
    connected=true;ms+=40;
    for(unsigned i=0;i<40;i++)assert(usb_upgrade_step());
    assert(ntx==200 && !memcmp(stream,tx,200));
    append(stream,200);assert(usb_upgrade_step());usb_flags=USB_SERIAL_JTAG_INTR_BUS_RESET;
    assert(!usb_upgrade_step() && !admin && ntx==205);
    panel_bus_usb_stats(&stats);assert(stats.reason==USB_EXIT_RESET);
    puts("PASS USB dropout, preserved bytes, host backpressure, unplug and bus reset");
}
static void check_rates(void){
    for(unsigned test=0;test<8;test++){
        reset_io();arm();assert(baud==9600);
        uint8_t q[13]={1,16,0x40,0,0,1,2,1,0x22};
        if(test==1){q[1]=6;q[4]=1;q[5]=0x23;}
        unsigned n=finish(q,test==1?6:9);
        if(test==2)q[n-1]^=1;
        if(test==3)q[n++]=0x77;
        append(q,4);assert(usb_upgrade_step());ms+=3;append(q+4,n-4);assert(usb_upgrade_step());
        assert(baud==9600 && ntx==n && !memcmp(tx,q,n));
        uint8_t ack[8];memcpy(ack,q,6);
        if(test==4)ack[3]=1;
        finish(ack,6);if(test==5)ack[7]^=1;
        if(test==6)ms+=1600;
        reject_rate=test==7;
        memcpy(rx,ack,3);nrx=3;assert(usb_upgrade_step() && baud==9600);
        memcpy(rx,ack+3,5);nrx=5;assert(usb_upgrade_step());
        reject_rate=false;
        if(test==7){
            assert(!usb_upgrade_step() && atomic_load(&usb_exit_reason)==USB_EXIT_BAUD);
            continue;
        }
        assert(nresult==8 && !memcmp(ack,result,8));
        assert(baud==(test==0?38400U:test==1?115200U:9600U));
        ms+=1100;assert(panel_bus_usb_set_upgrade(false));assert(!usb_upgrade_step() && baud==9600);
    }
    puts("PASS CVTE rates: fragmented FC10/06, bad CRC, extra bytes, mismatch, timeout, driver error, restore");
}
static factory_frame_view_t request;
static factory_parser_t *parser;
static struct {char pin[8],dsp_bundle[32];} admin_input;
typedef int admin_sn_result_t;
#define ADMIN_SN_NONE 0
#define admin_sn_input_byte(state,byte,valid,sn) 0
#define mbedtls_platform_zeroize(p,n) memset(p,0,n)
static unsigned calls;
static void factory_execute(bool binary,int code,char *sn){
    (void)code;(void)sn;assert(binary && request.command==24);calls++;
}
static void serial_byte(uint8_t byte,bool *discard);
static void check_factory(void){
    bool discard=false;uint8_t wire[64];
    for(unsigned i=16;i<=21;i++){
        factory_frame_view_t f={.command=i==21?24:i,.id=4};
        size_t n=factory_frame_view_encode(&f,wire,sizeof(wire));assert(n);
        for(size_t j=0;j<n;j++)serial_byte(wire[j],&discard);
        assert(!parser && !discard && calls==(unsigned)(i==21));
    }
}
int main(void){
    s_live.config=(panel_config_t){.address=1,.baud=9600};s_live.context_generation=1;
    assert(panel_bus_usb_start() && panel_bus_usb_healthy());
    check_rtu();check_upgrade();check_rates();check_factory();check_owner();
    puts("PASS OEM USB RTU, exclusive raw update, resume, factory isolation");
}
