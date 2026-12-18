#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "panel_types.h"
#include "panel_control.h"
enum { ESP_OK=0, UART_NUM_0=0, portMAX_DELAY=0, s_lock=1 };
#define pdMS_TO_TICKS(ms) (ms)
static panel_snapshot_t s_live,s_shared;
static atomic_bool s_quiet,usb_installed;
static atomic_uint s_context_generation;
static bool s_reserved,s_have_read,s_have_request,usb_busy,locked,no_owner,no_rx;
static unsigned now,s_last_end,s_setting_version,s_setting_query,discards,reads;
static bool panel_bus_software_healthy(void){return true;}
static bool panel_bus_usb_upgrading(void){return usb_busy;}
static void usb_discard_input(void){discards++;}
static void publish_locked(const panel_snapshot_t *s){assert(locked);s_shared=*s;}
static uint32_t uptime(void *ctx){(void)ctx;return now;}
static void xSemaphoreTake(int a,int b){(void)a;(void)b;assert(!locked);locked=true;}
static void xSemaphoreGive(int a){(void)a;assert(locked);locked=false;}
static int uart_flush_input(int p){assert(!p && s_reserved);return 0;}
static int uart_write_bytes(int p,const uint8_t *tx,size_t n){
    assert(!p && tx && s_reserved && n==259);return (int)n;
}
static int uart_wait_tx_done(int p,unsigned wait){assert(!p && wait);return 0;}
static int uart_read_bytes(int p,uint8_t *rx,size_t n,unsigned wait){
    assert(!p && wait && wait<=800);reads++;now+=5;
    if(no_rx)return 0;
    if(n>3)n=3;
    memset(rx,0xab,n);return (int)n;
}
static bool missing_secondary;
static panel_io_result_t read_regs(void *ctx,uint16_t reg,uint16_t count,uint16_t *w,uint8_t *exception)
{
    (void)ctx;(void)exception;
    assert(count==2 && (reg==0x1a || reg==0x40a9));
    if(reg==0x40a9 && missing_secondary)return PANEL_IO_ERROR;
    w[0]=0x101;w[1]=reg==0x1a?9:16;
    return PANEL_IO_OK;
}
#define pdTRUE 1
static int take_info_lock(int l,int t){xSemaphoreTake(l,t);return pdTRUE;}
#define xSemaphoreTake take_info_lock
#include "panel_cvte_info.inc"
#undef xSemaphoreTake
static void vTaskDelay(unsigned ms);
#include "panel_cvte_bus.inc"
static void vTaskDelay(unsigned ms){
    now+=ms;
    assert(!locked);
    if(no_owner)return;
    if(atomic_load(&cvte_phase)==CVTE_REQUEST)assert(cvte_owner_step());
    else if(atomic_load(&cvte_phase)==CVTE_RETURN)assert(!cvte_owner_step());
}
int main(void){
    cvte_io_t io={0};
    s_live.config.address=1;s_live.config.baud=9600;s_shared=s_live;
    s_reserved=true;assert(!panel_cvte_acquire(&io));s_reserved=false;
    usb_busy=true;assert(!panel_cvte_acquire(&io));usb_busy=false;
    s_shared.config.baud=38400;assert(!panel_cvte_acquire(&io));s_shared=s_live;
    no_owner=true;assert(!panel_cvte_acquire(&io) && !s_reserved);no_owner=false;
    atomic_store(&usb_installed,true);
    assert(panel_cvte_acquire(&io) && s_reserved && s_shared.command_busy);
    assert(cvte_owner_step() && !panel_cvte_acquire(&io) && discards==2);
    uint8_t tx[259]={0},rx[41]={0};
    assert(io.exchange(tx,sizeof(tx),rx,sizeof(rx)) && reads==14 && rx[40]==0xab);
    no_rx=true;assert(!io.exchange(tx,sizeof(tx),rx,sizeof(rx)));
    panel_cvte_release();
    assert(!s_reserved && !s_shared.command_busy && s_shared.context_generation==1);
    assert(s_setting_version==1 && !cvte_owner_step() && discards==3);
    char version[32];
    assert(!cvte_poll_version(now) && !panel_cvte_info("6KU",version));
    s_live.auto_profile=PANEL_PROFILE_6KU_PARALLEL;
    panel_store(&s_live,0x39,0x11,now);s_shared=s_live;
    assert(cvte_poll_version(now) && !panel_cvte_info("6KU",version));
    missing_secondary=true;
    assert(cvte_poll_version(now) && !panel_cvte_info("6KU",version));
    missing_secondary=false;now+=16001;
    panel_store(&s_live,0x39,0x11,now);s_shared=s_live;
    assert(cvte_poll_version(now) && !panel_cvte_info("6KU",version));
    assert(cvte_poll_version(now) && panel_cvte_info("6KU",version));
    assert(!strcmp(version,"1.1.9-1.1.16-cvte6p"));
    assert(!cvte_poll_version(now));
    s_shared.context_generation++;assert(!panel_cvte_info("6KU",version));
    s_shared=s_live;now+=6000;assert(!panel_cvte_info("6KU",version));
    const char *names[]={"PWR2KH12H1","3KU","12KU"};
    const unsigned ids[]={0x60,0x50,0x43};
    const panel_profile_t models[]={PANEL_PROFILE_2KU,PANEL_PROFILE_3KU,PANEL_PROFILE_12KU};
    const char *expected[]={"1.1.9-cvte2","1.1.9-cvte3","1.1.9-cvte12"};
    missing_secondary=true;
    for(unsigned i=0;i<3;i++){
        s_live.auto_profile=models[i];
        panel_store(&s_live,0x39,ids[i],now);s_shared=s_live;
        assert(!panel_cvte_info(names[i],version));
        assert(cvte_poll_version(now) && panel_cvte_info(names[i],version));
        assert(!panel_cvte_info("6KU",version));
        assert(!strcmp(version,expected[i]) && !cvte_poll_version(now));
    }
    puts("PASS CVTE version pair, missing secondary, fresh model and context");
    puts("PASS CVTE UART grant, busy, timeout, fragmented RX and release");
    return 0;
}
