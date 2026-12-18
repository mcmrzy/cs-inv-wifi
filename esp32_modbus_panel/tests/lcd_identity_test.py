"""Replay the real identity poll with a controller that rejects a two-word read."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
bus = (root/'main/panel_bus.c').read_text(encoding='utf-8')
poll = bus[bus.index('static panel_io_result_t poll_block('):bus.index('static void change_config(')]
test = r'''
#include "panel_control.h"
#include "panel_deep_scan.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#define ESP_LOGI(...) ((void)0)
static panel_snapshot_t s_live;
static unsigned s_timeout=350,reads;
static atomic_bool s_quiet;
static atomic_uint s_context_generation;
static panel_control_t s_control;
static uint16_t customer,model;
static bool missing,combined;
static uint32_t uptime(void *unused){(void)unused;return 100*reads;}
static void publish(void *unused,const panel_snapshot_t *s){(void)unused;(void)s;}
static panel_io_result_t read_regs(void *unused,uint16_t start,uint16_t count,uint16_t *v,uint8_t *ex){
    (void)unused;(void)ex;reads++;
    if(count==2 && !combined)return PANEL_IO_TIMEOUT;
    if(start==0x39 && missing)return PANEL_IO_TIMEOUT;
    v[0]=start==0x38?customer:model;
    if(count==2)v[1]=model;
    return PANEL_IO_OK;
}
''' + poll + r'''
int main(void){
    model=0x43;missing=true;poll_block(0x38,2);
    assert(!s_live.lcd_12ku_kw && reads==3 && s_timeout==350);
    missing=false;poll_block(0x38,2);poll_block(0x38,2);
    assert(s_live.lcd_12ku_kw==12 && !s_live.auto_profile && !s_live.detected_profile);
    assert(!panel_fresh(&s_live,0x39) && !panel_bms_profile(&s_live));
    customer=0x10;poll_block(0x38,2);assert(!s_live.lcd_12ku_kw);
    customer=1;model=0x44;poll_block(0x38,2);assert(s_live.lcd_12ku_kw==10);
    model=0x11;poll_block(0x38,2);assert(!s_live.lcd_12ku_kw && s_live.detected_profile==PANEL_PROFILE_6KU_PARALLEL);
    combined=true;model=0x40;poll_block(0x38,2);assert(s_live.lcd_12ku_kw==12 && !s_live.auto_profile);
    poll_block(0x38,2);assert(s_live.auto_profile==PANEL_PROFILE_12KU);
    combined=false;unsigned before=reads;poll_block(0x38,2);
    assert(s_live.lcd_12ku_kw==12 && reads==before+1);
    puts("PASS 12KU LCD identity: split reads display only, incomplete/conflicting pairs rejected, full controls unchanged");
}
'''
path = root/'tmp/lcd_identity_test.c'
path.parent.mkdir(exist_ok=True)
path.write_text(test,encoding='utf-8')
exe = path.with_suffix('.exe')
subprocess.run([sys.argv[1],'-std=c11','-Wall','-Wextra','-Werror','-Imain',str(path),
                'main/panel_catalog.c','main/panel_model.c','main/panel_control.c','-o',str(exe)],cwd=root,check=True)
subprocess.run([str(exe)],check=True)
