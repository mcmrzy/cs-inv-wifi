"""Run the panel owner's recovery policy and independent stuck-UI key path."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
runtime = (root / "full/full_panel_runtime.inc").read_text(encoding="utf-8")
shared = root.parent / "esp32_direct/main/direct"
driver = (root / "full/direct_panel.c").read_text(encoding="utf-8")
assert "t.override_freq_hz=s_lcd_clock_hz;" in driver
clock = runtime[runtime.index("    if(same_context){",runtime.index("bool same_context=link.context")):runtime.index("#endif",runtime.index("bool same_context=link.context"))]
recovery = runtime[runtime.index("static bool panel_reset_display("):runtime.index("static bool panel_set_time(")]
keys = runtime[runtime.index("static bool panel_restart_edge("):runtime.index("static bool panel_reset_shortcut(")]
assert "if(key && state.press_edge)direct_panel_stalled_key(key,now_ms);" in (shared / "direct_keys.c").read_text()
source = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "direct_lcd_recovery.h"
#include "direct_key_codec.h"
#define PANEL_USB_RTU 1
#define pdMS_TO_TICKS(x) (x)
#define ESP_LOGW(...) ((void)0)
enum {PANEL_VISIBLE,PANEL_ENABLE,PANEL_SOUND_SUCCESS,PANEL_SOUND_ERROR};
static atomic_uint s_panel_key_events,s_lcd_tx_errors,s_recovery_error_baseline,s_panel_tick;
static atomic_bool s_blank,s_first_frame_done;
static direct_lcd_recovery_t s_recovery;
static struct {bool dirty;char message[48];} s_ui;
static unsigned s_reveal,s_restart_shortcut_step,resets,repaints,reboots,drops,sounds;
static bool s_manual_recovery_pending,s_panel_initialized=true,s_lcd_test_inverted=true;
static bool s_modbus_drawn=true,s_have_previous=true,pending,ota,usb,busy,fail,revived,denied;
static uint32_t s_last_input,clock_ms;
static uint8_t trace[32];static unsigned n;
static uint32_t now_ms(void){return clock_ms;}
static bool direct_keys_pending(void){return pending;}
static bool direct_dsp_boot_active(void){return usb;}
static bool panel_ota_blocks_action(bool admin){return ota || (admin && busy);}
static bool ota_service_admin_begin(void){if(revived)s_panel_tick++;return !denied;}
static void ota_service_admin_end(void){}
static void esp_restart(void){reboots++;}
static void command(uint8_t c){assert(n<sizeof(trace));trace[n++]=c;}
static void data8(uint8_t b){command(b);}
static void vTaskDelay(unsigned delay){assert(delay>=6);clock_ms+=delay;}
static void panel_lvgl_request_repaint(void){repaints++;}
#define CONFIG_DIRECT_LCD_SPI_CLOCK_HZ 20000000U
static uint32_t s_lcd_clock_hz=CONFIG_DIRECT_LCD_SPI_CLOCK_HZ;
static void sample_clock(bool same_context,bool twelve){
 struct {bool lcd_12ku;} link={twelve};
''' + clock + r'''
}
static void panel_initialize_hidden(void){
 resets++;s_panel_initialized=!fail;s_first_frame_done=false;s_reveal=PANEL_ENABLE;
}
static bool direct_keys_get_timed_event(uint8_t *key,uint32_t *stamp){
 (void)key;(void)stamp;if(!pending)return false;pending=false;drops++;return true;
}
static void panel_sound_play(unsigned sound){sounds=sound;}
''' + recovery + keys + r'''
static void service(uint32_t t){clock_ms=t;panel_service_recovery();}
static const uint8_t seq[]={DIRECT_KEY_UP,DIRECT_KEY_UP,DIRECT_KEY_DOWN,DIRECT_KEY_DOWN,
                            DIRECT_KEY_LEFT,DIRECT_KEY_RIGHT};
static void gesture(uint32_t t){
 for(unsigned i=0;i<sizeof(seq);i++)direct_panel_stalled_key(seq[i],t+100*i);
}
int main(void){
 sample_clock(false,true);sample_clock(true,false);
 assert(s_lcd_clock_hz==20000000U && !repaints);
 sample_clock(true,true);sample_clock(true,true);sample_clock(false,false);
 assert(s_lcd_clock_hz==5000000U && repaints==1);
 sample_clock(true,false);assert(s_lcd_clock_hz==20000000U && repaints==2);
 repaints=0;
 s_first_frame_done=true;
 service(7999);s_panel_key_events++;service(8000);service(8999);assert(!n);
 pending=true;service(9000);assert(!n && pending && !drops);
 pending=false;ota=true;service(9010);ota=false;usb=true;service(9020);
 usb=false;s_blank=true;service(9030);s_blank=false;s_reveal=PANEL_ENABLE;service(9040);
 s_reveal=PANEL_VISIBLE;assert(!n);service(9050);
 const uint8_t expected[]={0x11,0x13,0x38,0x36,0x70,0x3a,0x55,0x21,0x29};
 assert(repaints==1 && n==sizeof(expected) && !memcmp(trace,expected,n));
 assert(!resets && s_have_previous && s_modbus_drawn && !drops);
 n=0;s_lcd_test_inverted=false;service(39049);assert(!n);
 service(39050);assert(repaints==2 && trace[7]==0x20 && !resets);
 s_lcd_tx_errors++;fail=true;service(40000);assert(resets==1);
 service(42999);assert(resets==1);service(43000);assert(resets==2);
 service(72999);assert(resets==2);service(73000);assert(resets==3);
 fail=false;pending=true;s_manual_recovery_pending=true;
 ota=true;service(73001);ota=false;usb=true;service(73002);usb=false;
 assert(resets==3 && pending && s_manual_recovery_pending);
 service(73003);assert(resets==4 && drops==1 && sounds==PANEL_SOUND_SUCCESS);
 assert(!s_modbus_drawn && !s_have_previous && s_ui.dirty && s_panel_initialized);
 assert(s_recovery_error_baseline==1);
 s_first_frame_done=true;s_reveal=PANEL_VISIBLE;service(103003);assert(!s_recovery.auto_attempts);
 s_panel_tick=100;gesture(500);assert(!reboots);
 busy=true;gesture(3000);busy=false;ota=true;gesture(4000);ota=false;
 usb=true;gesture(5000);usb=false;s_blank=true;gesture(6000);s_blank=false;
 denied=true;gesture(7000);denied=false;revived=true;gesture(8000);revived=false;
 assert(!reboots);
 for(unsigned i=0;i<6;i++){if(i==3)s_panel_tick++;direct_panel_stalled_key(seq[i],9000+i*100);}
 assert(!reboots);gesture(10000);assert(reboots==1);
 s_panel_tick=UINT32_MAX-4000U;gesture(UINT32_MAX-250U);assert(reboots==2);
 sample_clock(true,true);s_first_frame_done=true;s_reveal=PANEL_VISIBLE;
 unsigned prior=resets;
 service(150000);assert(resets==prior && s_lcd_clock_hz==5000000U);
 s_manual_recovery_pending=true;service(150001);
 assert(resets==prior+1 && sounds==PANEL_SOUND_SUCCESS && s_lcd_clock_hz==5000000U);
 sample_clock(true,false);assert(s_lcd_clock_hz==20000000U);
 puts("PASS LCD resync: 12KU 5 MHz, normal 20 MHz, manual reset, idle, queued input, OTA/USB, stuck UI and wrap");
}
'''
path = root / "tmp/lcd_resync_test.c"
path.parent.mkdir(exist_ok=True)
path.write_text(source, encoding="utf-8")
exe = path.with_suffix(".exe")
subprocess.run([sys.argv[1], "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I"+str(shared), str(path), "-o", str(exe)], check=True)
subprocess.run([str(exe)], check=True)
