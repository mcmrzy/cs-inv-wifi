#include "panel_control.h"
#include "panel_deep_scan.h"
#include "panel_build_options.h"
#include "panel_catalog.h"
#include <setjmp.h>
#define PANEL_USB_RTU 1
#define pdTRUE 1
#define ESP_LOGI(...) ((void)0)
typedef struct {panel_command_t command;uint32_t sequence,context;} queued_command_t;
static unsigned s_active_sequence,s_commands,s_timeout;
static panel_command_type_t s_active_type;
static uint8_t s_target;
static unsigned polls,at_arm,stage,owner_start;
static jmp_buf done;
static void log_link_health(void){}
static void poll_uart_events(void){}
static void publish(void *context,const panel_snapshot_t *s){(void)context;(void)s;}
static bool service_settings_query(const panel_control_io_t *io){(void)io;return false;}
static void complete(void){assert(0);}
static void change_config(panel_config_t config){(void)config;assert(0);}
static int xQueueReceive(unsigned q,queued_command_t *out,unsigned wait){
    (void)q;(void)out;(void)wait;assert(!panel_bus_usb_upgrading());return 0;
}
static panel_io_result_t read_regs(void *ctx,uint16_t start,uint16_t count,uint16_t *v,uint8_t *e){
    (void)ctx;(void)start;(void)count;(void)v;(void)e;assert(0);return PANEL_IO_ERROR;
}
static panel_io_result_t write_reg(void *ctx,uint16_t reg,uint16_t value,uint8_t *e){
    (void)ctx;(void)reg;(void)value;(void)e;assert(0);return PANEL_IO_ERROR;
}
static panel_io_result_t poll_block(uint16_t start,uint16_t count){
    (void)count;assert(!s_reserved && !panel_bus_usb_upgrading());
    if(stage==3){assert(start==0x38 && !admin && !s_shared.command_busy);longjmp(done,1);}
    polls++;ms+=20;return PANEL_IO_OK;
}
static void vTaskDelay(unsigned delay){
    ms+=delay;assert(ms-owner_start<USB_UPGRADE_IDLE_MS+10000U);
    if(!stage && ntx>=160){
        assert(polls>=3 && nresult==140 && head<tail);
        at_arm=polls;assert(panel_bus_usb_set_upgrade(true));stage=1;
    }else if(stage==1){
        assert(panel_bus_usb_ready() && head==tail && polls==at_arm);
        append("BOOT",4);stage=2;
    }else if(stage==2){
        assert(polls==at_arm && !memcmp(tx+ntx-4,"BOOT",4));
        ms+=USB_UPGRADE_IDLE_MS;stage=3;
    }
}
static void bus_task(void *);
static void check_owner(void){
    reset_io();owner_start=ms;s_live.config.profile_override=PANEL_PROFILE_6KU;
    uint8_t q[8];panel_mb_read(7,0x42,1,q);
    for(int i=0;i<40;i++)append(q,8);
    const uint8_t a[]={7,3,2,0,5};memcpy(response,a,sizeof(a));nresponse=finish(response,sizeof(a));
    if(!setjmp(done))bus_task(NULL);
    assert(stage==3 && polls==at_arm && !panel_bus_usb_upgrading());
    puts("PASS UART owner loop: polling under continuous USB load, raw exclusivity, re-identification");
}
