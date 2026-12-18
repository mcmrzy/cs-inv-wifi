"""Exercise the real embedded Modbus LCD loop with physical-key/SPI stubs."""
from pathlib import Path
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
root=Path(__file__).resolve().parents[1]
source=(root/'full/full_panel_runtime.inc').read_text(encoding='utf-8')
tick=source[source.index('static void full_modbus_panel_tick('):source.index('static bool panel_ble_pairing_popup(')]
render=source[source.index('static bool panel_set_view_inversion('):source.index('static bool panel_reset_display(')]
ota_fn=source[source.index('static bool panel_ota_active('):source.index('static void panel_snapshot_identity(')]
wake=source[source.index('static void panel_update_backlight('):source.index('static void panel_idle_tick(')]
reveal_state=source[source.index('static enum { PANEL_VISIBLE'):source.index('static uint32_t s_last_input;')]
actions=source[source.index('static void panel_save_appearance('):source.index('static void full_modbus_panel_tick(')]
config=(root/'full/sdkconfig.defaults').read_text(encoding='utf-8').splitlines()
for clock in ('CONFIG_DIRECT_LCD_SPI_CLOCK_HZ', 'CONFIG_PANEL_LCD_SPI_HZ'):
    assert [s for s in config if s.startswith(clock+'=')] == [clock+'=20000000'], clock
assert 's_modbus_active && panel_ota_active()' in source
assert 'panel_reset_for_key_page' not in source
assert 'full_panel_try_link_sample(&link)' in source
assert 's_ui_data.bms_age_ms<5000U' in source
test=r'''
#include "panel_ui.h"
#include "full_modbus_map.h"
#include "panel_catalog.h"
#include "panel_lvgl.h"
#include "direct_gfx_assets.h"
#include "lvgl.h"
#include "direct_key_codec.h"
#include "ota_service.h"
#include "direct_ui.h"
#include "full_ui_bridge.h"
#ifdef PANEL_BMS_GATEWAY_ENABLED
bool panel_bus_usb_set_upgrade(bool enable){(void)enable;return false;}
static void panel_bus_request_bms_diagnostics(void){}
void panel_bms_request_jbd_version(void){}
#endif
#include "panel_health.h"
#include "panel_energy.h"
#define FIRMWARE_VERSION "0.6.17-modbus-unified"
#define MALLOC_CAP_8BIT 1
static int esp_reset_reason(void){return 1;}
static int64_t esp_timer_get_time(void){return 3600000000LL;}
static unsigned esp_get_minimum_free_heap_size(void){return 24576;}
static unsigned esp_get_free_heap_size(void){return 32768;}
static unsigned heap_caps_get_largest_free_block(unsigned cap){(void)cap;return 16384;}
bool panel_health_read(panel_health_t *out){(void)out;return false;}
void panel_runtime_info(panel_runtime_info_t *r){
 *r=(panel_runtime_info_t){.boot=22,.count=2,.reasons={3,1},.main_stack=1400,.bridge_stack=900,
 .bms_stack=720,.heap=30890,.block=20980,.durable=true};
}
bool panel_fault_history(unsigned i,panel_fault_record_t *out){
 *out=(panel_fault_record_t){.boot=20,.address=1,.context=7,.point={[1]={.present=true,.ms=67000,.faults=4}}};
 return i==0;
}
bool panel_energy_get(unsigned ago,panel_energy_day_t *out){
 if(ago>1)return false;
 *out=(panel_energy_day_t){.pv_wh=5100,.load_wh=2600,.seconds=7200};return true;
}
#include "panel_wifi.h"
#include "panel_key_labels.h"
#include "panel_preferences.h"
#include "panel_sound.h"
#include "panel_alarm.h"
#include "full_alarm_service.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void panel_lvgl_host_assert(const char *file,int line){
 lv_mem_monitor_t m;lv_mem_monitor(&m);
 fprintf(stderr,"LVGL assertion at %s:%d free=%u largest=%u peak=%u\n",file,line,
 (unsigned)m.free_size,(unsigned)m.free_biggest_size,(unsigned)m.max_used);abort();
}
#define LCD_W 320
#define LCD_H 240
#define CONFIG_DIRECT_LCD_CS_PIN -1
#define CONFIG_DIRECT_LCD_BL_PIN 5
static const char *TAG="test";
static void log_line(const char *tag,const char *fmt,...){(void)tag;(void)fmt;}
#define ESP_LOGW log_line
#define ESP_LOGI log_line
#define ESP_LOGD(...) ((void)0)
static atomic_uint s_panel_key_events,s_lcd_tx_errors;
static atomic_uint s_panel_page,s_panel_frames;
static atomic_bool s_first_frame_done;
enum {PANEL_RENDER};
static void panel_stage(int stage){assert(stage==PANEL_RENDER);}
static panel_ui_t s_modbus_ui;
static panel_snapshot_t s_modbus_snapshot,live;
#include "panel_rx_trace.h"
static panel_rx_sample_t rx_sample;
void panel_bus_status_sample(panel_rx_sample_t *out){*out=rx_sample;}
static panel_view_t s_modbus_view,s_modbus_previous;
static panel_page_t s_modbus_root=PANEL_PAGE_POWER;
static uint32_t s_power_review_visible_ms;
static bool s_modbus_active=true,s_modbus_drawn,s_blank,s_have_previous;
''' + reveal_state + r'''
static bool s_panel_initialized=true;
static uint32_t s_last_input;
static unsigned s_restart_shortcut_step;
static bool s_lcd_test_inverted=true;
static direct_ui_state_t s_ui;
static direct_ui_state_t s_bms_settings_return;
static bool s_bms_settings_from_modbus;
static uint16_t local_alarms;
uint16_t full_alarm_local_active(void){return local_alarms;}
static panel_alarm_history_view_t alarm_history;
void full_alarm_history_snapshot(panel_alarm_history_view_t *out){*out=alarm_history;}
static direct_ui_data_t s_ui_data;
static panel_home_readings_t s_home_readings;
static direct_ui_view_t s_view;
static onboarding_qr_t s_onboarding_qr;
static char s_pair_pin[7];
static bool s_has_wifi,s_bound;
static unsigned weather_refreshes;
void panel_weather_refresh(void){weather_refreshes++;}
#include "panel_weather_ui.inc"
static uint8_t s_saved_style,s_preview_style;
static uint16_t s_local_blank=1;
static panel_display_settings_t s_saved_display={100,2},s_preview_display={100,2};
static panel_feedback_settings_t saved_feedback={24,PANEL_BEEP_NORMAL};
static bool fail_save,s_manual_recovery_pending;
static unsigned sounds[PANEL_SOUND_COUNT],preview_calls,preview_percent;
void panel_sound_preview(uint8_t p){preview_calls++;preview_percent=p;}
void panel_sound_play(panel_sound_effect_t effect){
 assert(effect>PANEL_SOUND_NONE && effect<PANEL_SOUND_COUNT);
 sounds[effect]++;
}
static uint8_t backlight=100;
static bool backlight_off;
static unsigned wake_frame_start,display_enables;
static void full_backlight_set(uint8_t b,bool off){backlight=b;backlight_off=off;}
bool panel_preferences_update(const panel_preferences_t *p,unsigned fields){
 assert(p && (fields&PANEL_PREF_DISPLAY));
 if(fail_save)return false;
 if(fields&PANEL_PREF_LED_BRIGHTNESS)saved_feedback.led_brightness=p->feedback.led_brightness;
 if(fields&PANEL_PREF_BEEP_MODE)saved_feedback.beep_mode=p->buzzer?p->feedback.beep_mode:PANEL_BEEP_OFF;
 return true;
}
bool panel_preferences_reset(void){return false;}
bool panel_bms_detect_start(void){s_ui_data.bms_detection=PANEL_BMS_DETECT_RUNNING;return true;}
panel_bms_protocol_t panel_bms_protocol_get(void){return s_ui_data.bms_protocol;}
bool panel_bms_protocol_set(panel_bms_protocol_t protocol){
 if(fail_save)return false;
 s_ui_data.bms_protocol=protocol;
 return true;
}
void full_ui_reload_local_preferences(void){}
static void panel_load_local(void){panel_feedback_set_preferences(saved_feedback);}
static bool panel_set_time(bool change_clock){(void)change_clock;return true;}
static void arm_poll_request_config(void){}
static void arm_poll_request_info(void){}
static unsigned restarts;
static void esp_restart(void){restarts++;}
static OtaState ota_state;
static bool ota_busy_stub,ota_upgrading_stub,ota_status_unavailable;
bool ota_service_try_get_panel_status(OtaSnapshot *out,bool *upgrading,bool *admin_busy){
 if(ota_status_unavailable)return false;
 if(out){memset(out,0,sizeof(*out));out->state=ota_state;}
 if(upgrading)*upgrading=ota_upgrading_stub;
 if(admin_busy)*admin_busy=ota_busy_stub;
 return true;
}
OtaResult ota_service_cancel(const char *id){(void)id;return OTA_RESULT_OK;}
static uint16_t s_strip_pixels[320*PANEL_LCD_DRAW_ROWS];
static uint16_t framebuffer[320*240];
static uint16_t incremental_frame[320*240];
static unsigned bands,flushed_pixels,submits,queries;
static bool panel_hardware_initialize(void){
 assert(backlight_off);wake_frame_start=flushed_pixels;return true;
}
static void direct_panel_enable_display(void){
 assert(backlight_off && flushed_pixels-wake_frame_start>=320*240);display_enables++;
}
static bool fail_band,bus_unavailable;
static uint8_t next_key,following_key;
static bool direct_keys_pending(void){return next_key!=0;}
static bool next_repeated,following_repeated;
static uint32_t next_key_stamp,following_key_stamp;
static uint32_t now_ms(void){return live.now_ms;}
static unsigned inversion_commands;
static uint8_t last_inversion_command;
static void command(uint8_t cmd){assert(cmd==0x20 || cmd==0x21);last_inversion_command=cmd;inversion_commands++;}
static bool panel_bus_snapshot(panel_snapshot_t *out){if(bus_unavailable)return false;*out=live;return true;}
static void panel_bus_request_ota_diagnostics(void){queries++;}
static unsigned setting_queries;
static void panel_bus_request_settings(const uint16_t *addresses,unsigned count){
 assert(count<=5);for(unsigned i=0;i<count;i++)assert(panel_setting_find(addresses[i]));setting_queries+=count;
}
static bool direct_keys_get_event_with_press(uint8_t *key,uint32_t *stamp,bool *press){
 if(!next_key)return false;
 *key=next_key;*stamp=next_key_stamp?next_key_stamp:live.now_ms;
 if(press)*press=!next_repeated;
 next_key=following_key;next_key_stamp=following_key_stamp;following_key=0;following_key_stamp=0;
 next_repeated=following_repeated;following_repeated=false;
 return true;
}
static uint16_t expected_address=0x4123;
static uint32_t link_config_sequence;
static panel_config_t requested_link_config;
static unsigned deep_requests;
static bool panel_bus_submit_in_context(const panel_command_t *c,uint32_t context,uint32_t *seq){
 assert(context==live.context_generation);
 if(c->type==PANEL_CMD_SCAN){
  assert(c->deep_scan);deep_requests++;*seq=++live.command_sequence;return true;
 }
 if(c->type==PANEL_CMD_CONFIG){
  requested_link_config=c->config;
  *seq=link_config_sequence=++live.command_sequence;
  return true;
 }
 assert(c->type==PANEL_CMD_WRITE && c->address==expected_address);
 *seq=40+(++submits);live.command_sequence=*seq;return true;
}
#ifdef PANEL_BMS_VOLTAGE_TEST
static unsigned bench_local_off_calls;
static bool panel_bus_bench_local_off(uint32_t context,uint32_t *seq){
 assert(context==live.context_generation);
 *seq=live.command_sequence=40+(++bench_local_off_calls);
 return true;
}
#endif
static void write_pixels(int x,int y,int w,int h,uint16_t *pixels){
 assert(!(x&1) && !(w&1)); /* RGB565 DMA spans are 32-bit aligned. */
 assert(x>=0&&y>=0&&w>0&&h>0&&x+w<=320&&y+h<=240&&w*h<=320*PANEL_LCD_DRAW_ROWS);
 bands++;flushed_pixels+=w*h;
 for(int row=0;row<h;row++)memcpy(framebuffer+(y+row)*320+x,pixels+row*w,w*sizeof(*pixels));
 if(fail_band){atomic_fetch_add(&s_lcd_tx_errors,1);fail_band=false;}
}
''' +ota_fn+wake+render+actions+tick+r'''
static void press(uint8_t key){next_key=key;full_modbus_panel_tick();}
static void verify_key_time(void){
 const uint32_t old=live.now_ms;
 memset(&key_time,0,sizeof(key_time));
 s_ui_data.wifi_connected=s_ui_data.network_online=false;
 assert(!s_blank && s_reveal==PANEL_VISIBLE);
 live.now_ms=12000;
 assert(panel_track_key(DIRECT_KEY_UP,11900,true));
 assert(!full_ui_cache_flush_due(12000,0));
 assert(!full_ui_cache_flush_due(13399,0) && full_ui_cache_flush_due(13400,0));
 next_key=DIRECT_KEY_UP;
 assert(!full_ui_cache_flush_due(14999,0) && full_ui_cache_flush_due(15000,0));
 next_key=0;
 live.now_ms+=30;panel_track_frame(12010);
 assert(key_time.peak[0]==130 && key_time.wait==100 && key_time.draw==20 && key_time.heap==32768);
 s_ui_data.wifi_connected=true;
 assert(panel_track_key(DIRECT_KEY_UP,12010,true));panel_track_frame(12025);
 assert(key_time.peak[1]==20 && key_time.wait==100);
 s_ui_data.network_online=true;
 assert(!panel_track_key(DIRECT_KEY_DOWN,11000,true) && key_time.expired==1);
 assert(panel_track_key(DIRECT_KEY_DOWN,12030,false) && !key_time.pending);
 live.now_ms=10;
 assert(panel_track_key(DIRECT_KEY_DOWN,UINT32_MAX-199U,true));panel_track_frame(0);
 assert(key_time.peak[2]==210 && key_time.wait==210 && key_time.draw==10);
 assert(!full_ui_cache_flush_due(600,UINT32_MAX-11000U));
 assert(full_ui_cache_flush_due(1600,UINT32_MAX-11000U));
 s_ui_data.wifi_connected=s_ui_data.network_online=false;
 live.now_ms=old;
 puts("PASS LCD key timing: offline, Wi-Fi, MQTT, expired presses, wrap, bounded cache replay deferral");
}
static void user_key(uint8_t key){
 if(s_modbus_active)press(key);
 else {
  if(panel_wake_key() || panel_reset_shortcut(key,live.now_ms,true))return;
  panel_action(direct_ui_key(&s_ui,key,live.now_ms,&s_ui_data));
  if(s_modbus_active)full_modbus_panel_tick();
 }
}
static void save_frame(const char *name){
 char path[80];snprintf(path,sizeof(path),"tmp/%s.ppm",name);
 FILE *f=fopen(path,"wb");assert(f);fputs("P6\n320 240\n255\n",f);
 for(unsigned i=0;i<320*240;i++){
  uint16_t p=framebuffer[i];
  unsigned char c[]={((p>>11)&31)*255/31,((p>>5)&63)*255/63,(p&31)*255/31};
  assert(fwrite(c,1,3,f)==3);
 }
 assert(!fclose(f));
}
static void assert_clean_frame(uint32_t now){
 memcpy(incremental_frame,framebuffer,sizeof(framebuffer));
 panel_lvgl_refresh(now,true);
 assert(!memcmp(incremental_frame,framebuffer,sizeof(framebuffer)));
}
static void light_preview(const panel_view_t *source,uint32_t now,const char *name){
 panel_view_t sample=*source;sample.theme_light=true;
 panel_lvgl_show_modbus(&sample);panel_lvgl_refresh(now,false);assert_clean_frame(now);
 assert(framebuffer[319]==lv_color_hex(0xffffff).full);save_frame(name);
 panel_lvgl_show_modbus(source);panel_lvgl_refresh(now,false);assert_clean_frame(now);
}
static lv_obj_t *find_label(lv_obj_t *obj,const char *text,int minimum_y){
 if(lv_obj_has_flag(obj,LV_OBJ_FLAG_HIDDEN))return NULL;
 if(lv_obj_check_type(obj,&lv_label_class) && !strcmp(lv_label_get_text(obj),text)){
  lv_area_t a;lv_obj_get_coords(obj,&a);if(a.y1>=minimum_y)return obj;
 }
 for(unsigned i=0;i<lv_obj_get_child_cnt(obj);i++){
  lv_obj_t *found=find_label(lv_obj_get_child(obj,(int)i),text,minimum_y);if(found)return found;
 }
 return NULL;
}
static lv_area_t label_bounds(const char *text,int minimum_y){
 lv_obj_t *obj=find_label(lv_scr_act(),text,minimum_y);
 if(!obj)fprintf(stderr,"Missing LVGL label %s at y >= %d\n",text,minimum_y);
 assert(obj);
 lv_area_t a;lv_obj_get_coords(obj,&a);return a;
}
static unsigned sprite_colors(unsigned x,unsigned y,unsigned width,unsigned height){
 uint16_t colors[64];unsigned count=0;
 for(unsigned row=y;row<y+height;row++)for(unsigned col=x;col<x+width;col++){
  uint16_t pixel=framebuffer[row*320+col];unsigned i=0;
  while(i<count && colors[i]!=pixel)i++;
  if(i==count){colors[count++]=pixel;if(count==64)return count;}
 }
 return count;
}
static void partial_home(uint32_t now){
 panel_snapshot_t partial={.now_ms=now};
 panel_store(&partial,0x50,2315,now);
 panel_store(&partial,0x53,1385,now);
 panel_store(&partial,0xa0,4200,now-2100);
 panel_store(&partial,0x96,3680,now-2100);
 panel_store(&partial,0x5b,0,now);
 panel_home_readings_t readings;full_mb_home(&partial,NULL,&readings);
 RunParamDef sample;uint32_t stamp;
 assert(!full_mb_measurement(&partial,&sample,&stamp));
 direct_ui_state_t ui;direct_ui_init(&ui);
 direct_ui_data_t data={.language_zh=true,.clock_valid=true,.hour=14,.minute=30};
 direct_ui_view_t legacy;direct_ui_build(&ui,&data,&legacy);
 panel_lvgl_show_local(&ui,&data,&legacy,NULL,NULL,false,false);panel_lvgl_refresh(now,true);
 label_bounds("等待数据 14:30",0);save_frame("lvgl_home_partial_legacy");
 panel_lvgl_show_home(&ui,&data,&readings);panel_lvgl_refresh(now,true);
 label_bounds("4200W",35);label_bounds("368.0V",90);
 assert(!find_label(lv_scr_act(),"* 上次数据",190));
 panel_store(&partial,0xa0,4200,now-30000);
 panel_store(&partial,0x96,3680,now-30000);
 full_mb_home(&partial,NULL,&readings);
 panel_lvgl_show_home(&ui,&data,&readings);panel_lvgl_refresh(now,true);
 label_bounds("部分实时 14:30",0);label_bounds("* 上次数据",190);
 label_bounds("1385W",35);label_bounds("231.5V",90);
 label_bounds("4200W*",35);label_bounds("368.0V*",90);
 label_bounds("--W",126);label_bounds("0W",126);label_bounds("--V",170);
 save_frame("lvgl_home_partial");
 unsigned before=flushed_pixels;
 panel_lvgl_refresh(now+96,false);
 assert(flushed_pixels>before && flushed_pixels-before<400);
 assert_clean_frame(now+96);
 data.theme_light=true;data.language_zh=false;
 panel_lvgl_show_home(&ui,&data,&readings);panel_lvgl_refresh(now+96,false);
 assert(label_bounds("Partial live 14:30",0).x2<270);
 save_frame("lvgl_home_partial_en_light");
 data.bms_received=data.bms_online=true;
 data.bms.voltage_10mv=5220;data.bms.soc_percent=73;
 panel_lvgl_show_home(&ui,&data,&readings);panel_lvgl_refresh(now+96,false);
 label_bounds("73%",126);label_bounds("52.2V",178);
 /* Bypass input keeps its direction even when the master reports negative grid power. */
 panel_store(&partial,0x44,1U<<1,now+96);
 panel_store(&partial,0x53,(uint16_t)-1000,now+96);partial.now_ms=now+96;
 full_mb_home(&partial,NULL,&readings);
 panel_lvgl_show_home(&ui,&data,&readings);panel_lvgl_refresh(now+96,false);
 label_bounds("1000W",35);label_bounds("Grid in",35);label_bounds("4200W*",35);
 assert_clean_frame(now+96);
 panel_store(&partial,0x44,1U<<7,now+96);
 full_mb_home(&partial,NULL,&readings);
 panel_lvgl_show_home(&ui,&data,&readings);panel_lvgl_refresh(now+96,false);
 label_bounds("-1000W",35);label_bounds("Grid out",35);
 assert_clean_frame(now+96);
 partial.config.profile_override=PANEL_PROFILE_3KU;
 panel_store(&partial,0x53,(uint16_t)-135,now+96);
 panel_store(&partial,0x5e,135,now+96);
 panel_store(&partial,0x5b,276,now+96);
 full_mb_home(&partial,NULL,&readings);
 panel_lvgl_show_home(&ui,&data,&readings);panel_lvgl_refresh(now+96,false);
 label_bounds("135W",35);label_bounds("Grid in",35);label_bounds("276W",126);
 assert_clean_frame(now+96);
 puts("PASS independent home data: live grid and zero load, stale PV, missing readings, direct BMS and 3KU power");

 panel_store(&partial,0x80,518,now+96);
 panel_store(&partial,0x84,640,now+96);
 full_mb_home(&partial,NULL,&readings);
 data.bms_online=false;
 panel_lvgl_show_home(&ui,&data,&readings);panel_lvgl_refresh(now+96,false);
 label_bounds("51.8V  64%",178);
 assert(!find_label(lv_scr_act(),"73%",126));

 panel_store(&partial,0x85,125,now+96);
 full_mb_home(&partial,NULL,&readings);
 data.bms_online=true;
 data.bms.percent_divisor=10;data.bms.soc_percent=785;
 panel_lvgl_show_home(&ui,&data,&readings);panel_lvgl_refresh(now+96,false);
 label_bounds("125W",126);label_bounds("51.8V  78%",178);
 data.bms.soc_percent=0;
 panel_lvgl_show_home(&ui,&data,&readings);panel_lvgl_refresh(now+96,false);
 label_bounds("51.8V  0%",178);
 data.bms.soc_percent=1001;
 panel_lvgl_show_home(&ui,&data,&readings);panel_lvgl_refresh(now+96,false);
 label_bounds("51.8V  64%",178);
 assert_clean_frame(now+96);
 puts("PASS home SOC: live BMS takes priority, stale or invalid BMS falls back to register 0x0084");
}
static void user_journey(void){
 panel_load_local();
 direct_ui_init(&s_ui);
 s_preview_style=s_saved_style=2;
 s_ui_data.language_zh=true;s_ui_data.valid[15]=true;s_ui_data.config[15]=1;
 bus_unavailable=false;live.now_ms=10000;panel_invalidate(&live,0x42);
 user_key(DIRECT_KEY_DOWN);full_modbus_panel_tick();
 assert(s_modbus_active&&s_modbus_ui.page==PANEL_PAGE_DETAILS&&s_modbus_ui.detail==0);
 assert(strstr(s_modbus_view.subtitle,"等待"));
 panel_store(&live,0x42,3,live.now_ms);full_modbus_panel_tick();
 assert(strstr(s_modbus_view.subtitle,"在线"));
 const uint8_t detail_keys[]={KEY_RETURN,KEY_PREV,KEY_PREV,KEY_NEXT,KEY_NEXT,KEY_INDEX};
 const uint8_t detail_group_keys[]={KEY_RETURN,KEY_ARROW_LEFT,KEY_UPWARD,KEY_DOWNWARD,KEY_ARROW_RIGHT,KEY_OPEN};
 assert(!memcmp(s_modbus_view.key_labels,detail_keys,sizeof(detail_keys)));
 user_key(DIRECT_KEY_DOWN);assert(s_modbus_ui.detail==1);
 {
  const panel_snapshot_t saved=live;
  const direct_ui_data_t old=s_ui_data;
  /* Field photo: no verified 0190 or 008A needed to use the actual pack. */
  panel_invalidate(&live,0x190);panel_invalidate(&live,0x8a);
  panel_store(&live,0x42,2,live.now_ms);panel_store(&live,0x80,520,live.now_ms);
  panel_store(&live,0x81,0,live.now_ms);panel_store(&live,0x84,29,live.now_ms);
  panel_store(&live,0x85,0,live.now_ms);panel_store(&live,0x154,187,live.now_ms);
  panel_store(&live,0x177,576,live.now_ms);panel_store(&live,0x178,576,live.now_ms);
  s_ui_data.bms_online=false;full_modbus_panel_tick();
  assert(!strcmp(s_modbus_view.values[2],"2.9 %"));save_frame("soc64_before");
  s_ui_data.bms_received=s_ui_data.bms_online=true;s_ui_data.bms_age_ms=320;
  s_ui_data.bms=(direct_bms_measurement_t){.valid_groups=BMS_PACK,.percent_divisor=1,
      .soc_percent=29,.soh_percent=100,.voltage_10mv=5200};
  full_modbus_panel_tick();
  assert(!strcmp(s_modbus_view.values[2],"29.0 %") && !(s_modbus_view.stale_rows&4));
  assert(find_label(lv_scr_act(),"29.0 %",40));save_frame("soc64_after");
  assert(!strcmp(s_modbus_view.values[0],"52.0 V") && !strcmp(s_modbus_view.values[4],"18.7 V"));
  uint16_t raw;assert(panel_value(&live,0x84,&raw) && raw==29);
  panel_invalidate(&live,0x84);s_ui_data.bms.soc_percent=0;full_modbus_panel_tick();
  assert(!strcmp(s_modbus_view.values[2],"0.0 %"));
  s_ui_data.bms.percent_divisor=10;s_ui_data.bms.soc_percent=296;full_modbus_panel_tick();
  assert(!strcmp(s_modbus_view.values[2],"29.6 %"));
  panel_store(&live,0x84,680,live.now_ms);s_ui_data.bms_age_ms=5000;full_modbus_panel_tick();
  assert(!strcmp(s_modbus_view.values[2],"68.0 %"));
  s_ui_data.bms_age_ms=10;s_ui_data.bms.soc_percent=1001;full_modbus_panel_tick();
  assert(!strcmp(s_modbus_view.values[2],"68.0 %"));
  s_ui_data.bms.soc_percent=290;s_ui_data.bms_online=false;full_modbus_panel_tick();
  assert(!strcmp(s_modbus_view.values[2],"68.0 %"));
  live=saved;s_ui_data=old;full_modbus_panel_tick();
  puts("PASS battery details: 2.9 -> 29.0, zero, tenths, missing register, expired, invalid, offline");
 }
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.detail==2);
 user_key(DIRECT_KEY_LEFT);assert(s_modbus_ui.detail==1);
 user_key(DIRECT_KEY_UP);assert(s_modbus_ui.detail==0);
 user_key(DIRECT_KEY_ENTER);assert(s_modbus_ui.page==PANEL_PAGE_DETAIL_GROUPS);
 assert(!memcmp(s_modbus_view.key_labels,detail_group_keys,sizeof(detail_group_keys)));
 user_key(DIRECT_KEY_RIGHT);user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_ENTER);
 assert(s_modbus_active && s_modbus_ui.page==PANEL_PAGE_DETAILS && s_modbus_ui.detail==3);
 assert(strstr(s_modbus_view.title,"4/8") && !strcmp(s_modbus_view.values[0],"--"));
 s_ui_data.bms_online=true;s_ui_data.bms.voltage_10mv=2617;
 s_ui_data.bms.current_10ma=-123;s_ui_data.bms.soc_percent=67;
 full_modbus_panel_tick();
 assert(!strcmp(s_modbus_view.values[0],"26.17 V") && !strcmp(s_modbus_view.values[1],"-1.23 A"));
 save_frame("lvgl_detail_battery_status");
 s_ui_data.bms_online=false;s_ui_data.bms_received=true;
 full_modbus_panel_tick();
 assert((s_modbus_view.stale_rows&7)==7);
 assert(find_label(lv_scr_act(),"比比赞  * 上次数据",29));
 assert(find_label(lv_scr_act(),"26.17 V*",50));
 save_frame("lvgl_detail_battery_held");
 s_ui_data.bms_received=false;
 live.config.profile_override=PANEL_PROFILE_3KU;
 panel_store(&live,0x330,37,live.now_ms);
 panel_store(&live,0x331,(uint16_t)-4,live.now_ms);
 panel_store(&live,0x140,0,live.now_ms);
 panel_store(&live,0x142,1,live.now_ms);
 panel_store(&live,0x143,0,live.now_ms);
 user_key(DIRECT_KEY_DOWN);
 assert(s_modbus_active && s_modbus_ui.detail==4);
 assert(!strcmp(s_modbus_view.rows[0],"光伏温度") && !strcmp(s_modbus_view.values[0],"37℃"));
 assert(!strcmp(s_modbus_view.values[1],"-4℃") && !s_modbus_view.rows[6][0]);
 save_frame("lvgl_detail_temperature");
 user_key(DIRECT_KEY_RIGHT);user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_RIGHT);
 assert(s_modbus_active && s_modbus_ui.detail==7);
 assert(!strcmp(s_modbus_view.values[0],"家用设备模式(APP)") && !strcmp(s_modbus_view.values[2],"光伏与市电"));
 save_frame("lvgl_detail_modes");
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_active && s_modbus_ui.detail==7);
 panel_store(&live,0x97,1050,live.now_ms);
 panel_store(&live,0x98,210,live.now_ms);
 for(unsigned i=7;i>2;i--)user_key(DIRECT_KEY_UP);
 assert(s_modbus_ui.detail==2 && !strcmp(s_modbus_view.values[1],"10.50 A"));
 assert(!strcmp(s_modbus_view.values[2],"210 W") && !s_modbus_view.rows[3][0]);
 user_key(DIRECT_KEY_RIGHT);
 user_key(DIRECT_KEY_BACK);assert(s_modbus_ui.page==PANEL_PAGE_DETAIL_GROUPS&&s_modbus_ui.selected==3);
 user_key(DIRECT_KEY_BACK);assert(s_modbus_ui.page==PANEL_PAGE_DETAILS&&s_modbus_ui.detail==0);
 user_key(DIRECT_KEY_BACK);assert(!s_modbus_active&&s_ui.page==UI_HOME);
 live.config.profile_override=PANEL_PROFILE_UNKNOWN;
 const uint16_t detail_test_regs[]={0x330,0x331,0x140,0x142,0x143,0x97,0x98};
 for(unsigned i=0;i<sizeof(detail_test_regs)/sizeof(*detail_test_regs);i++)panel_invalidate(&live,detail_test_regs[i]);
 user_key(DIRECT_KEY_LEFT);full_modbus_panel_tick();
 assert(s_modbus_ui.page==PANEL_PAGE_ALARMS&&strstr(s_modbus_view.rows[0],"尚未收到"));
 local_alarms=PANEL_ALARM_LOCAL_MASK(PANEL_ALARM_STORAGE);
 full_modbus_panel_tick();
 assert(s_modbus_view.alert && !s_modbus_view.fault_rows);
 label_bounds("面板 4A04 告警存储写入失败",83);
 puts("PASS local panel alarm is visible on the LVGL alarm page");fflush(stdout);
 local_alarms=0;
 panel_store(&live,0x46,1U<<4,live.now_ms);
 panel_store(&live,0x47,0,live.now_ms);
 panel_store(&live,0x48,1U<<6,live.now_ms);
 panel_store(&live,0x49,1U<<3,0);
 full_modbus_panel_tick();
 assert(s_modbus_view.alarm_list && s_modbus_view.alert && (s_modbus_view.fault_rows&(1U<<2)));
 assert(!strcmp(s_modbus_view.rows[0],"当前 2  /  上次 1"));
 assert((s_modbus_view.stale_rows&(1U<<4)) && strstr(s_modbus_view.rows[4],"上次"));
 save_frame("lvgl_alarms");
 light_preview(&s_modbus_view,live.now_ms,"lvgl_alarms_light");
 alarm_history.count=1;
 alarm_history.entries[0]=(panel_alarm_history_row_t){.code=PANEL_ALARM_STORAGE,
     .occurred=1800000000,.recovered=1800000300,.closed=true};
 user_key(DIRECT_KEY_ENTER);
 assert(s_modbus_ui.page==PANEL_PAGE_ALARM_HISTORY && s_modbus_active);
 label_bounds("历史告警",0);
 label_bounds("1/1",0);
 label_bounds("4A04 告警存储写入失败",83);
 assert(find_label(lv_scr_act(),s_modbus_view.rows[3],109));
 assert(find_label(lv_scr_act(),s_modbus_view.rows[4],135));
 user_key(DIRECT_KEY_BACK);
 assert(s_modbus_ui.page==PANEL_PAGE_ALARMS && s_modbus_active);
 puts("PASS alarm history is readable and returns to current alarms");fflush(stdout);
 for(unsigned reg=0x46;reg<=0x49;reg++)panel_invalidate(&live,reg);
 user_key(DIRECT_KEY_BACK);assert(s_ui.page==UI_HOME);
 user_key(DIRECT_KEY_ENTER);user_key(DIRECT_KEY_ENTER);
 assert(s_modbus_ui.page==PANEL_PAGE_DETAIL_GROUPS&&s_modbus_root==PANEL_PAGE_DETAIL_GROUPS);
 label_bounds("市电与负载",46);label_bounds("当前运行设置",175);
 save_frame("lvgl_detail_groups");
 const uint16_t grid_regs[]={0x50,0x51,0x52,0x53,0x58,0x5b,0x5e};
 const uint16_t grid_example[]={2310,610,5001,1385,2301,1080,1150};
 for(unsigned i=0;i<7;i++)panel_store(&live,grid_regs[i],grid_example[i],live.now_ms);
 user_key(DIRECT_KEY_ENTER);assert(s_modbus_view.detail_dashboard);
 save_frame("lvgl_detail_dashboard");
 unsigned before_dashboard=flushed_pixels;
 panel_lvgl_show_modbus(&s_modbus_view);panel_lvgl_refresh(live.now_ms,false);
 assert(flushed_pixels==before_dashboard);
 panel_store(&live,0x51,615,live.now_ms);full_modbus_panel_tick();
 unsigned dashboard_pixels=flushed_pixels-before_dashboard;
 assert(dashboard_pixels>0 && dashboard_pixels<=160*48);
 label_bounds("6.15 A",104);
 assert_clean_frame(live.now_ms);
 printf("PASS dashboard: one reading flushes %u pixels, repeat flushes none\n",dashboard_pixels);
 live.command_busy=true;full_modbus_panel_tick();
 assert(label_bounds("其他操作进行中，可浏览或返回",29).y2<50);
 label_bounds("1080 W",179);
 assert_clean_frame(live.now_ms);
 save_frame("lvgl_detail_dashboard_busy");
 live.command_busy=false;full_modbus_panel_tick();
 user_key(DIRECT_KEY_BACK);
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.selected==1);
 user_key(DIRECT_KEY_DOWN);assert(s_modbus_ui.selected==3);
 user_key(DIRECT_KEY_LEFT);assert(s_modbus_ui.selected==2);
 user_key(DIRECT_KEY_UP);assert(s_modbus_ui.selected==0);
 user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_DOWN);
 user_key(DIRECT_KEY_ENTER);assert(s_modbus_ui.detail==4);
 user_key(DIRECT_KEY_BACK);user_key(DIRECT_KEY_BACK);assert(s_ui.page==UI_MENU&&s_ui.selected==0);
 user_key(DIRECT_KEY_RIGHT);user_key(DIRECT_KEY_DOWN);
 user_key(DIRECT_KEY_ENTER);
 assert(s_ui.page==UI_SUBMENU&&s_ui.menu_selected==4);
 user_key(DIRECT_KEY_ENTER);assert(s_ui.page==UI_APPEARANCE);
 user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_RIGHT);
 assert(backlight==90&&s_saved_display.brightness==100);
 fail_save=true;user_key(DIRECT_KEY_ENTER);
 assert(backlight==100&&s_ui.time_fields[0]==90&&!strcmp(s_ui.message,"Save failed / retry"));
 direct_ui_view_t appearance_view;direct_ui_build(&s_ui,&s_ui_data,&appearance_view);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&appearance_view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms,false);save_frame("lvgl_appearance_retry");
 /* Weather and BLE handovers reserve network resources with an idle OTA snapshot. */
 fail_save=false;ota_busy_stub=true;
 s_ui.selected=0;user_key(DIRECT_KEY_RIGHT);
 user_key(DIRECT_KEY_ENTER);
 assert(backlight==90&&s_saved_display.brightness==90&&!strcmp(s_ui.message,"Appearance saved"));
 assert((s_saved_style&1U)!=0);
 ota_upgrading_stub=true;
 user_key(DIRECT_KEY_LEFT);user_key(DIRECT_KEY_ENTER);
 assert((s_saved_style&1U)!=0&&!strcmp(s_ui.message,"Settings busy / retry"));
 ota_upgrading_stub=false;
 user_key(DIRECT_KEY_RIGHT); /* Restore the saved theme in the editor. */
 ota_busy_stub=false;s_ui.selected=2;
 user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_LEFT);
 assert(s_ui.time_fields[2]==36&&saved_feedback.led_brightness==24);
 unsigned previews_before=preview_calls;
 user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_LEFT);
 assert(preview_calls==previews_before+1 && preview_percent==100);
 assert(s_ui.time_fields[3]==PANEL_BEEP_LONG&&saved_feedback.beep_mode==PANEL_BEEP_NORMAL);
 user_key(DIRECT_KEY_ENTER);
 assert(saved_feedback.led_brightness==36&&saved_feedback.beep_mode==PANEL_BEEP_LONG);
 user_key(DIRECT_KEY_LEFT);assert(s_ui.time_fields[3]==PANEL_BEEP_OFF && !preview_percent);
 user_key(DIRECT_KEY_LEFT);assert(s_ui.time_fields[3]==PANEL_BEEP_LOW && preview_percent==6);
 user_key(DIRECT_KEY_LEFT);assert(s_ui.time_fields[3]==PANEL_BEEP_MEDIUM && preview_percent==20);
 assert(saved_feedback.beep_mode==PANEL_BEEP_HIGH);
 user_key(DIRECT_KEY_BACK);assert(!preview_percent);assert(s_ui.page==UI_SUBMENU&&s_ui.selected==0);
 assert(saved_feedback.beep_mode==PANEL_BEEP_LONG);
 user_key(DIRECT_KEY_BACK);assert(s_ui.page==UI_MENU&&s_ui.selected==4);
 user_key(DIRECT_KEY_LEFT);user_key(DIRECT_KEY_LEFT);
 user_key(DIRECT_KEY_ENTER);
 assert(s_modbus_active&&s_modbus_ui.page==PANEL_PAGE_SETTING_GROUPS&&s_ui.selected==1);
 save_frame("lvgl_settings_groups");
 const uint8_t group_keys[]={KEY_RETURN,KEY_ARROW_LEFT,KEY_UPWARD,KEY_DOWNWARD,KEY_ARROW_RIGHT,KEY_OPEN};
 assert(!memcmp(s_modbus_view.key_labels,group_keys,sizeof(group_keys)));
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_view.selected==1);
 user_key(DIRECT_KEY_DOWN);assert(s_modbus_view.selected==4);
 user_key(DIRECT_KEY_LEFT);assert(s_modbus_view.selected==3);
 user_key(DIRECT_KEY_UP);assert(s_modbus_view.selected==0);
 user_key(DIRECT_KEY_RIGHT);user_key(DIRECT_KEY_ENTER);user_key(DIRECT_KEY_DOWN);
 assert(s_modbus_ui.page==PANEL_PAGE_SETTINGS && panel_setting(s_modbus_ui.selected)->address==0x4101);
 panel_store(&live,0x2a1,5000,live.now_ms);
 panel_store(&live,0x142,1,live.now_ms);
 panel_store(&live,0x140,1,live.now_ms);
 panel_store(&live,0x143,2,live.now_ms);
 full_modbus_panel_tick();save_frame("lvgl_settings");
 lv_obj_t *setting_label=find_label(lv_scr_act(),"输出频率",0);
 lv_obj_t *setting_value=find_label(lv_scr_act(),"50 Hz",0);
 assert(setting_label);
 assert(setting_value);
 assert(strstr(s_modbus_view.subtitle,"在线") && find_label(lv_scr_act(),s_modbus_view.subtitle,29));
 assert(s_modbus_view.key_labels[KEY_ENTER]==KEY_EDIT);
 user_key(DIRECT_KEY_ENTER);user_key(DIRECT_KEY_LEFT);
 assert(s_modbus_ui.editing&&!s_modbus_ui.review);
 assert(!strcmp(s_modbus_view.values[1],"50 Hz")&&!strcmp(s_modbus_view.values[2],"60 Hz"));
 assert(s_modbus_view.setting_editor&&strstr(s_modbus_view.footer,"确认保存"));
 assert(s_modbus_view.key_labels[KEY_LEFT]==KEY_PLUS && s_modbus_view.key_labels[KEY_DOWN]==KEY_MINUS);
 assert(s_modbus_view.key_labels[KEY_RIGHT]==KEY_MINUS && s_modbus_view.key_labels[KEY_UP]==KEY_PLUS);
 assert(label_bounds("设置交流输出的额定频率",29).y2<58);
 save_frame("lvgl_editor");
 unsigned before=submits;
 live.now_ms+=PANEL_FRESH_MS+1;full_modbus_panel_tick();
 assert(!s_modbus_ui.review&&!s_modbus_ui.editing&&strstr(s_modbus_view.footer,"已取消"));
 user_key(DIRECT_KEY_ENTER);assert(s_modbus_ui.blocked&&!s_modbus_ui.pending);
 panel_store(&live,0x42,3,live.now_ms);panel_store(&live,0x2a1,5000,live.now_ms);
 full_modbus_panel_tick();assert(!s_modbus_ui.blocked&&strstr(s_modbus_view.footer,"已恢复")&&submits==before);
 expected_address=0x4101;unsigned query_before_write=setting_queries;
 user_key(DIRECT_KEY_ENTER);assert(s_modbus_ui.editing);
 uint16_t initial_frequency=s_modbus_ui.draft;
 user_key(DIRECT_KEY_UP);uint16_t adjusted_frequency=s_modbus_ui.draft;
 assert(adjusted_frequency!=initial_frequency);
 user_key(DIRECT_KEY_DOWN);assert(s_modbus_ui.draft==initial_frequency);
 user_key(DIRECT_KEY_LEFT);assert(s_modbus_ui.draft==adjusted_frequency);
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.draft==initial_frequency);
 assert(submits==before&&setting_queries==query_before_write);
 user_key(DIRECT_KEY_UP);user_key(DIRECT_KEY_ENTER);
 assert(submits==before+1&&s_modbus_ui.pending&&setting_queries==query_before_write);
 assert(find_label(lv_scr_act(),"正在保存并检查结果",195));
 assert(!find_label(lv_scr_act(),"调整后确认保存",0));
 save_frame("lvgl_setting_pending");
 live.now_ms+=PANEL_FRESH_MS+1;
 unsigned failed_sounds=sounds[PANEL_SOUND_ERROR];
 panel_result_record(&live,live.command_sequence,PANEL_WRITE_UNCERTAIN,0);full_modbus_panel_tick();
 assert(sounds[PANEL_SOUND_ERROR]==failed_sounds+1);
 assert(s_modbus_ui.have_result&&strstr(s_modbus_view.rows[2],"设置结果未确认")&&!s_modbus_view.stale_rows);
 panel_store(&live,0x42,3,live.now_ms);panel_store(&live,0x2a1,5000,live.now_ms);
 full_modbus_panel_tick();
 assert(sounds[PANEL_SOUND_ERROR]==failed_sounds+1);
 assert(s_modbus_ui.have_result&&strstr(s_modbus_view.rows[2],"设置结果未确认")&&submits==before+1);
 assert(setting_queries==query_before_write);
 user_key(DIRECT_KEY_ENTER);
 user_key(DIRECT_KEY_ENTER);user_key(DIRECT_KEY_LEFT);user_key(DIRECT_KEY_ENTER);
 assert(submits==before+2&&s_modbus_ui.pending);
 panel_result_record(&live,live.command_sequence,PANEL_WRITE_REJECTED,3);full_modbus_panel_tick();
 assert(sounds[PANEL_SOUND_ERROR]==failed_sounds+2);
 assert(s_modbus_ui.have_result&&strstr(s_modbus_view.rows[3],"拒绝"));
 user_key(DIRECT_KEY_ENTER);assert(!s_modbus_ui.have_result&&submits==before+2);
 user_key(DIRECT_KEY_ENTER);user_key(DIRECT_KEY_LEFT);user_key(DIRECT_KEY_ENTER);
 panel_store(&live,0x2a1,6000,live.now_ms);
 unsigned success_sounds=sounds[PANEL_SOUND_SUCCESS];
 panel_result_record(&live,live.command_sequence,PANEL_WRITE_CONFIRMED,0);full_modbus_panel_tick();
 assert(sounds[PANEL_SOUND_SUCCESS]==success_sounds+1);
 assert(submits==before+3&&s_modbus_ui.have_result&&strstr(s_modbus_view.rows[2],"设置已生效"));
 user_key(DIRECT_KEY_ENTER);user_key(DIRECT_KEY_BACK);
 assert(s_modbus_active&&s_modbus_ui.page==PANEL_PAGE_SETTING_GROUPS&&s_modbus_ui.selected==1);
 user_key(DIRECT_KEY_RIGHT);user_key(DIRECT_KEY_ENTER);
 assert(s_modbus_ui.page==PANEL_PAGE_SETTINGS&&strstr(s_modbus_view.title,"充电与电池"));
 assert(!panel_ui_can_exit(&s_modbus_ui,&s_modbus_snapshot,s_modbus_root));
 user_key(DIRECT_KEY_BACK);
 assert(s_modbus_active&&s_modbus_ui.page==PANEL_PAGE_SETTING_GROUPS&&s_modbus_ui.selected==2);
 user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_LEFT);user_key(DIRECT_KEY_LEFT);
 user_key(DIRECT_KEY_ENTER);
 assert(s_modbus_ui.page==PANEL_PAGE_SETTINGS&&strstr(s_modbus_view.title,"系统功能"));
 assert(panel_setting(s_modbus_ui.selected)->address==0x4123);
 user_key(DIRECT_KEY_BACK);user_key(DIRECT_KEY_BACK);
 assert(submits==before+3);
 assert(!s_modbus_active&&s_ui.page==UI_MENU&&s_ui.selected==1);
 user_key(DIRECT_KEY_BACK);assert(s_ui.page==UI_HOME);
 puts("PASS user journey: home, live data, alarms, display save failure/retry, disconnect/recovery, parameter rejection/readback and back to home");
}
static void verify_brand_splash(uint32_t now){
 /* Sample opaque pixels of the supplied horizontal logo at 276x49 on the LCD. */
 enum {BLUE_PIXEL=130*320+32, GREEN_PIXEL=115*320+88,
       GAP_PIXEL=119*320+104, CHINESE_PIXEL=103*320+126, ENGLISH_PIXEL=121*320+273};
 static const unsigned times[]={0,100,200,350,500,650,800,950,1100,1350,1500,1600,1700};
 for(unsigned light=0;light<2;light++){
  uint32_t start=now+light*3000;
  panel_lvgl_refresh(start,false);panel_lvgl_splash(light!=0);
  uint16_t bg=lv_color_hex(light?0xffffff:0x050507).full;
  uint16_t text=lv_color_hex(light?0x000000:0xffffff).full;
  uint16_t sweep_text=0;
  for(unsigned step=0;step<sizeof(times)/sizeof(*times);step++){
   unsigned t=times[step];panel_lvgl_refresh(start+t,step==0);assert_clean_frame(start+t);
   char name[64];snprintf(name,sizeof(name),"lvgl_boot_%s_%04u",light?"light":"dark",t);save_frame(name);
   if(t==0 || t==1700){
    for(unsigned i=0;i<320*240;i++)assert(framebuffer[i]==bg);
   }
   if(t==650){
    assert(framebuffer[CHINESE_PIXEL]==text);
    sweep_text=framebuffer[ENGLISH_PIXEL];
    assert(sweep_text!=text && sweep_text!=bg);
   }
   if(t==1100){
    uint16_t blue=framebuffer[BLUE_PIXEL],green=framebuffer[GREEN_PIXEL];
    assert((blue&31)>26 && ((blue>>5)&63)>25 && (blue>>11)<4);
    assert(((green>>5)&63)>53 && (green&31)>18 && (green>>11)<13);
    assert(framebuffer[GAP_PIXEL]==bg);
    assert(framebuffer[CHINESE_PIXEL]==text && framebuffer[ENGLISH_PIXEL]==text);
    for(unsigned y=0;y<240;y++)for(unsigned x=0;x<320;x++){
     if(x<22 || x>=298 || y<95 || y>=144)assert(framebuffer[y*320+x]==bg);
    }
   }
  }
 }
 puts("PASS LVGL brand splash: new horizontal logo, blue/green icon, bilingual wordmark, light/dark, sweep and fade");
}

static void render_light_icons(uint32_t now){
 const direct_ui_state_t menu={.page=UI_MENU};
 direct_ui_data_t data={.theme_light=true,.language_zh=true};
 direct_ui_view_t local;
 direct_ui_build(&menu,&data,&local);
 panel_lvgl_show_local(&menu,&data,&local,NULL,NULL,false,false);
 panel_lvgl_refresh(now,true);save_frame("lvgl_menu_light");
 unsigned start_pixels=flushed_pixels;
 direct_ui_state_t inverter=menu;inverter.selected=1;
 direct_ui_build(&inverter,&data,&local);
 panel_lvgl_show_local(&inverter,&data,&local,NULL,NULL,false,false);
 panel_lvgl_refresh(now,false);
 printf("Menu focus move: %u pixels\n",flushed_pixels-start_pixels);
 assert(flushed_pixels>start_pixels && flushed_pixels-start_pixels<40000);
 assert_clean_frame(now);save_frame("theme_menu_light");
 start_pixels=flushed_pixels;
 panel_lvgl_show_local(&inverter,&data,&local,NULL,NULL,false,false);
 panel_lvgl_refresh(now+20,false);assert(flushed_pixels==start_pixels);

 panel_ui_t detail;panel_ui_init(&detail);detail.page=PANEL_PAGE_DETAIL_GROUPS;
 panel_view_t view;panel_ui_view(&detail,&live,&view);view.theme_light=true;
 panel_lvgl_show_modbus(&view);
 panel_lvgl_refresh(now+30,true);save_frame("lvgl_detail_groups_light");
 start_pixels=flushed_pixels;
 view.selected=1;panel_lvgl_show_modbus(&view);panel_lvgl_refresh(now+30,false);
 printf("Detail group move: %u pixels\n",flushed_pixels-start_pixels);
 assert(flushed_pixels>start_pixels && flushed_pixels-start_pixels<17000);
 assert_clean_frame(now+30);

 const direct_ui_state_t home={.page=UI_HOME};
 panel_lvgl_show_home(&home,&data,NULL);
 panel_lvgl_refresh(now+60,true);save_frame("lvgl_bluetooth_light_disconnected");
 data.bluetooth_connected=true;
 panel_lvgl_show_home(&home,&data,NULL);
 panel_lvgl_refresh(now+70,false);save_frame("lvgl_bluetooth_light_connected");
 assert_clean_frame(now+70);
 data.bluetooth_connected=false;
 panel_lvgl_show_home(&home,&data,NULL);
 panel_lvgl_refresh(now+80,false);save_frame("lvgl_bluetooth_light_after_disconnect");
 assert_clean_frame(now+80);
}

static void verify_auto_home(void){
 panel_snapshot_t old=live;
 live.config.profile_override=PANEL_PROFILE_3KU;
 live.now_ms+=100;panel_store(&live,0x42,2,live.now_ms);panel_store(&live,0x351,1U<<13,live.now_ms);
 s_ui_data.language_zh=true;s_ui_data.theme_light=true;s_preview_style=3;
 direct_ui_init(&s_ui);s_ui.page=UI_MENU;s_ui.selected=4;s_modbus_active=false;
 user_key(DIRECT_KEY_ENTER);user_key(DIRECT_KEY_UP);user_key(DIRECT_KEY_UP);
 direct_ui_view_t aux;direct_ui_build(&s_ui,&s_ui_data,&aux);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&aux,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms,true);
 assert(find_label(lv_scr_act(),"自动返回首页",0));
 save_frame("lvgl_aux_return");
 user_key(DIRECT_KEY_ENTER);
 assert(find_label(lv_scr_act(),"自动返回首页",0));
 save_frame("lvgl_auto_home");
 assert(s_modbus_active && s_modbus_ui.page==PANEL_PAGE_SETTINGS &&
        panel_setting(s_modbus_ui.selected)->address==0x4131);
 user_key(DIRECT_KEY_BACK);assert(!s_modbus_active && s_ui.page==UI_SUBMENU);
 s_last_input=UINT32_MAX-30000U;live.now_ms=s_last_input+59999U;
 panel_store(&live,0x351,1U<<13,live.now_ms);
 panel_auto_home_tick(false);assert(s_ui.page==UI_SUBMENU);
 live.now_ms++;panel_auto_home_tick(true);assert(s_ui.page==UI_SUBMENU);
 s_ui.editing=true;panel_auto_home_tick(false);assert(s_ui.page==UI_SUBMENU);
 s_ui.editing=false;s_ui.page=UI_APPEARANCE;panel_auto_home_tick(false);assert(s_ui.page==UI_APPEARANCE);
 s_ui.page=UI_MENU;panel_auto_home_tick(false);assert(s_ui.page==UI_HOME);
 s_ui.page=UI_SUBMENU;panel_store(&live,0x351,0,live.now_ms);
 panel_auto_home_tick(false);assert(s_ui.page==UI_SUBMENU);
 panel_store(&live,0x351,0xffff,live.now_ms);panel_auto_home_tick(false);assert(s_ui.page==UI_SUBMENU);
 s_modbus_active=true;s_modbus_snapshot=live;panel_ui_init(&s_modbus_ui);
 s_modbus_ui.page=PANEL_PAGE_POWER;s_modbus_ui.review=true;
 panel_store(&s_modbus_snapshot,0x351,1U<<13,live.now_ms);
 panel_auto_home_tick(false);assert(s_modbus_active);
 s_modbus_ui.review=false;s_modbus_ui.pending=true;panel_auto_home_tick(false);assert(s_modbus_active);
 s_modbus_ui.pending=false;panel_auto_home_tick(false);assert(!s_modbus_active && s_ui.page==UI_HOME);
 s_ui.page=UI_MENU;live.context_generation++;panel_invalidate(&live,0x351);
 panel_auto_home_tick(false);assert(s_ui.page==UI_MENU);
 live=old;s_last_input=live.now_ms;direct_ui_init(&s_ui);
 puts("PASS auto home: real shortcut, disabled, protection, context, 60s, wrap and Modbus review");
}
static void verify_deep_scan(void){
 panel_snapshot_t saved=live;
 s_modbus_active=true;s_modbus_root=PANEL_PAGE_COMM;panel_ui_init(&s_modbus_ui);
 s_modbus_ui.page=PANEL_PAGE_COMM;s_modbus_ui.selected=5;
 live.config.address=1;live.config.baud=9600;live.command_busy=false;live.scanning=false;
 live.scan_found=0;live.scan_matches=0;s_preview_style=2;
 next_key_stamp=0;following_key_stamp=0;live.now_ms+=100;full_modbus_panel_tick();save_frame("deep60_menu");
 user_key(DIRECT_KEY_ENTER);assert(s_modbus_ui.review);save_frame("deep60_review");
 user_key(DIRECT_KEY_ENTER);assert(!deep_requests); /* queued before the review */
 live.now_ms+=100;user_key(DIRECT_KEY_ENTER);assert(deep_requests==1);
 live.scanning=true;live.command_busy=true;live.scan_address=2;live.scan_round=2;
 full_modbus_panel_tick();save_frame("deep60_progress");
 live.scanning=false;live.command_busy=false;live.scan_matches=2;live.scan_found=2;live.scan_mode=2;live.scan_round=0;
 panel_result_record(&live,live.command_sequence,PANEL_WRITE_IDLE,0);
 full_modbus_panel_tick();assert(s_modbus_ui.scan_offer==2 && !s_modbus_ui.review);
 save_frame("deep60_found");
 unsigned prior=link_config_sequence;
 live.now_ms+=100;user_key(DIRECT_KEY_ENTER);assert(s_modbus_ui.review);save_frame("deep60_confirm");
 assert(strstr(s_modbus_view.subtitle,"0001"));
 s_preview_style=1;full_modbus_panel_tick();save_frame("deep60_confirm_en");
 live.now_ms+=100;next_repeated=true;user_key(DIRECT_KEY_ENTER);
 assert(link_config_sequence==prior && live.config.address==1);
 user_key(DIRECT_KEY_BACK);assert(!s_modbus_ui.review && !s_modbus_ui.scan_offer);
 live.scan_found=0;live.scan_matches=511;full_modbus_panel_tick();save_frame("deep60_many");
 assert(strstr(s_modbus_view.rows[6],"1 2 3 4 5 6 7 8 9"));
 live=saved;s_modbus_active=false;panel_ui_init(&s_modbus_ui);
 puts("PASS deep scan LCD: manual launch, no queued save, read-only result, repeat suppression, cancel, multiple IDs");
}
static void verify_uart_polarity_keys(void){
 live.config.wiring=PANEL_WIRING_HARDWARE;
 direct_ui_init(&s_ui);s_ui.page=UI_MENU;s_ui.selected=4;
 s_preview_style=2;
 user_key(DIRECT_KEY_ENTER);assert(s_ui.page==UI_SUBMENU && !s_modbus_active);
 user_key(DIRECT_KEY_UP);
 user_key(DIRECT_KEY_ENTER);assert(s_modbus_active && s_modbus_ui.page==PANEL_PAGE_DIAG);
 assert(label_bounds("GPIO1 TX / GPIO0 RX  INV OFF",28).x2<320);
 user_key(DIRECT_KEY_ENTER);assert(!s_modbus_ui.editing && !s_modbus_ui.review && !s_modbus_ui.pending);
 assert(s_modbus_ui.detail==10);
 user_key(DIRECT_KEY_ENTER);assert(s_modbus_ui.detail==0);
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.detail==1);
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.detail==2 && strstr(s_modbus_view.rows[1],"ms"));
 save_frame("lvgl_diagnostics_health");
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.detail==3 && strstr(s_modbus_view.rows[0],"BMS"));
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.detail==4 && strstr(s_modbus_view.subtitle,"Wh"));
 save_frame("lvgl_diagnostics_week");
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.detail==5);
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.detail==6 && strstr(s_modbus_view.rows[1],"00000004"));
 save_frame("lvgl_diagnostics_history");
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.detail==7 && strstr(s_modbus_view.rows[0],"#22"));
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.detail==8 && strstr(s_modbus_view.rows[1],"900 B"));
 save_frame("lvgl_diagnostics_tasks");
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.detail==9 && strstr(s_modbus_view.rows[3],"Queue"));
 save_frame("lvgl_diagnostics_lcd");
 panel_snapshot_t before_parallel=live;
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.detail==10 && !strcmp(s_modbus_view.values[3],"--"));
 live.config=(panel_config_t){.address=1,.baud=9600};
 live.auto_profile=live.detected_profile=PANEL_PROFILE_6KU_PARALLEL;
 live.scanning=false;
 panel_store(&live,0x38,1,live.now_ms);panel_store(&live,0x39,0x11,live.now_ms);
 panel_store(&live,0x42,3,live.now_ms);panel_store(&live,0x141,1,live.now_ms);
 for(int k=0x46;k<=0x49;k++)panel_store(&live,k,0,live.now_ms);
 panel_store(&live,0x59,(uint16_t)-25,live.now_ms);panel_store(&live,0x5b,2340,live.now_ms);
 rx_sample.status_rx=(exchange_trace_t){.valid=true,.address=1,.reply_id=2,.start=0x41,.count=4,.bytes=13,.head_length=13,
   .at_ms=live.now_ms,.result="UNMATCHED_RX",.head={2,3,8,0,0,0,2,0,0,0,0,0xe3,0x53}};
 rx_sample.context=live.context_generation;rx_sample.unmatched=27;rx_sample.have_ok=true;rx_sample.ok_ms=live.now_ms-3000U;
 rx_sample.parallel=(panel_parallel_t){.address=1,.context=live.context_generation,.identity={1,0x11},
     .valid=15,.mode=1,.system={1,2,8,0,0},.ac={2300,2055,5000,472},.total={155,472}};
 for(unsigned k=0;k<4;k++)rx_sample.parallel.stamp[k]=live.now_ms;
 for(unsigned style=0;style<4;style++){
  s_preview_style=style;full_modbus_panel_tick();
  assert(strstr(s_modbus_view.values[6],"F02") && (s_modbus_view.fault_rows&0x50)==0x50);
  for(unsigned k=0;k<3;k++){
   if(k)user_key(k==1?DIRECT_KEY_DOWN:DIRECT_KEY_RIGHT);
   char name[50];snprintf(name,sizeof(name),"lvgl_parallel_%u_%u",style,k);save_frame(name);
   if(k==1){
    assert(!strcmp(s_modbus_view.values[1],"4720 W") && !strcmp(s_modbus_view.values[3],"-0.25 A"));
    assert(!strcmp(s_modbus_view.values[4],"20.55 A"));
   }
   if(k==2){
    assert(strstr(s_modbus_view.subtitle,"3s") && strstr(s_modbus_view.subtitle,"0s"));
    assert(strstr(s_modbus_view.rows[0]," 2 ") && strstr(s_modbus_view.rows[3],"UNMATCHED_RX"));
    assert(!strcmp(s_modbus_view.rows[4],"02 03 08 00 00 00 02 00 ") && strstr(s_modbus_view.rows[5],"E3 53"));
   }
  }
  user_key(DIRECT_KEY_UP);user_key(DIRECT_KEY_LEFT);assert(s_modbus_ui.detail==10);
 }
 s_preview_style=2;
 live.now_ms+=9000U;full_modbus_panel_tick();
 assert(!strcmp(s_modbus_view.values[4],"--") && !strcmp(s_modbus_view.values[6],"--"));
 user_key(DIRECT_KEY_RIGHT);assert(!strcmp(s_modbus_view.values[1],"--"));
 user_key(DIRECT_KEY_RIGHT);assert(s_modbus_ui.detail==12);
 rx_sample.silent=21;rx_sample.status_rx=(exchange_trace_t){.valid=true,.address=1,.result="NO_RX",.start=0x41,.count=4,.at_ms=live.now_ms};
 full_modbus_panel_tick();assert(strstr(s_modbus_view.rows[4],"21"));save_frame("lvgl_parallel_silent");
 rx_sample.silent=0;
 rx_sample.status_rx=(exchange_trace_t){.valid=true,.address=1,.result="TX_ERROR",.start=0x41,.count=4};
 user_key(DIRECT_KEY_RIGHT);assert(!s_modbus_view.rows[4][0] && strstr(s_modbus_view.rows[3],"TX_ERROR"));
 live=before_parallel;rx_sample=(panel_rx_sample_t){0};
 for(int page=11;page>=0;--page){user_key(DIRECT_KEY_LEFT);assert(s_modbus_ui.detail==page);}
 puts("PASS parallel monitor: six keys, shortcut, four styles, F02, negative current, system total, expiry, wrong address");
 user_key(DIRECT_KEY_LEFT);assert(s_modbus_ui.detail==0);
 assert(label_bounds("GPIO1 TX / GPIO0 RX  INV OFF",28).x2<320);
 user_key(DIRECT_KEY_BACK);assert(!s_modbus_active && s_ui.page==UI_SUBMENU);
 assert(s_ui.selected==direct_ui_submenu_count(4)-1);
 puts("PASS LCD keys: read-only hardware-inverted UART0 diagnostics and page navigation");
}

int main(int argc,char **argv){
 if(argc==2 && !strcmp(argv[1],"--light-icons-only")){
  assert(panel_lvgl_init(s_strip_pixels,write_pixels,0));
  render_light_icons(100);
  return 0;
 }
 if(argc==2 && !strcmp(argv[1],"--splash-only")){
  assert(panel_lvgl_init(s_strip_pixels,write_pixels,0));
  verify_brand_splash(100);
  return 0;
 }
 for(int state=OTA_STATE_IDLE;state<=OTA_STATE_ROLLED_BACK;state++){
  ota_state=(OtaState)state;
  bool active=(state>=OTA_STATE_ACCEPTED && state<=OTA_STATE_CANCELLING)||state==OTA_STATE_REBOOTING;
  assert(panel_ota_active()==active);
 }
 ota_state=OTA_STATE_DOWNLOADING;assert(panel_ota_active());
 ota_status_unavailable=true;ota_state=OTA_STATE_IDLE;
 assert(panel_ota_active() && panel_ota_blocks_action(false));
 ota_status_unavailable=false;
 assert(!panel_ota_active());
 s_manual_recovery_pending=false;
 ota_busy_stub=true;
 next_key=DIRECT_KEY_ENTER;following_key=DIRECT_KEY_LCD_RESET;
 panel_recovery_keys();
 assert(s_manual_recovery_pending && !next_key);
 s_manual_recovery_pending=false;ota_upgrading_stub=true;
 assert(panel_reset_shortcut(DIRECT_KEY_LCD_RESET,0,true));
 assert(!s_manual_recovery_pending && s_modbus_active);
 ota_upgrading_stub=false;ota_busy_stub=false;s_modbus_active=true;
 puts("PASS recovery keys: failed display still accepts LCD reset; OTA status contention returns immediately");
 live.now_ms=1000;s_preview_style=2;live.config=(panel_config_t){.address=1,.baud=9600,.parity=0,.profile_override=PANEL_PROFILE_6KU};
 panel_store(&live,0x42,3,1000);panel_store(&live,0x58,2300,1000);panel_ui_init(&s_modbus_ui);s_modbus_ui.page=PANEL_PAGE_POWER;
 assert(panel_lvgl_init(s_strip_pixels,write_pixels,live.now_ms));
 /* Check the LVGL bitmap adapter, including odd-width row padding. */
 for(uint32_t cp=32;cp<=0xffff;cp++)if(direct_gfx_has_glyph(cp)){
  const direct_gfx_glyph_t *g=direct_gfx_glyph(cp,16);unsigned w=g->width,h=g->height,stride=g->stride;
  uint8_t original[512];assert(stride*h<=sizeof(original));memcpy(original,g->data,stride*h);
  const uint8_t *bitmap=lv_font_get_glyph_bitmap(&panel_lvgl_body_font,cp);
  for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++){
   unsigned expected=(original[y*stride+x/2]>>(x&1?0:4))&15U,p=y*w+x;
   assert(expected==((bitmap[p/2]>>(p&1?0:4))&15U));
  }
 }
 puts("PASS LVGL glyph packing: all body glyphs, common baseline and odd-width rows retain exact pixels");
 full_modbus_panel_tick();assert(flushed_pixels==320*240 && s_modbus_drawn);
 assert(atomic_load(&s_panel_page)==0x100U+PANEL_PAGE_POWER && atomic_load(&s_panel_frames)==1);
 unsigned first_bands=bands;full_modbus_panel_tick();assert(bands==first_bands);
 panel_set_blank(true);assert(backlight_off);
 fail_band=true;press(DIRECT_KEY_ENTER);
 assert(!s_blank && backlight_off && !s_modbus_drawn && !display_enables && !s_modbus_ui.review);
 full_modbus_panel_tick();
 assert(!backlight_off && s_modbus_drawn && display_enables==1 && !s_modbus_ui.review);
 fail_band=true;press(DIRECT_KEY_DOWN);unsigned after_error=flushed_pixels;
 assert(!s_modbus_drawn);
 full_modbus_panel_tick();assert(flushed_pixels>=after_error+320*240 && s_modbus_drawn);
 unsigned stable=bands;full_modbus_panel_tick();assert(bands==stable);
 assert(s_modbus_view.key_labels[KEY_ENTER]==KEY_REVIEW);save_frame("lvgl_power_choices");
 next_key=DIRECT_KEY_ENTER;following_key=DIRECT_KEY_ENTER;following_key_stamp=live.now_ms;
 full_modbus_panel_tick();assert(s_modbus_ui.review && s_modbus_drawn && submits==0);
 label_bounds("关闭逆变器",53);label_bounds("关闭后负载可能断电",138);
 assert(s_modbus_view.key_labels[KEY_ENTER]==KEY_SEND && s_modbus_view.key_labels[KEY_BACK]==KEY_CANCEL);
 assert(!find_label(lv_scr_act(),"开启逆变器",29));
 save_frame("lvgl_power_review");
 unsigned review_strips=bands-stable;
 assert(review_strips>0);
 live.now_ms+=20;full_modbus_panel_tick();assert(s_modbus_ui.review && submits==0);
 press(DIRECT_KEY_BACK);assert(!s_modbus_ui.review && s_modbus_active && submits==0);
 fail_band=true;next_key=DIRECT_KEY_ENTER;following_key=DIRECT_KEY_ENTER;following_key_stamp=live.now_ms;
 full_modbus_panel_tick();assert(s_modbus_ui.review && submits==0 && !s_modbus_drawn);
 live.now_ms+=20;full_modbus_panel_tick();assert(s_modbus_ui.review && submits==0 && s_modbus_drawn);
 live.now_ms+=20;press(DIRECT_KEY_ENTER);assert(submits==1 && s_modbus_ui.pending);
 label_bounds("关闭逆变器",53);label_bounds("正在检测输出电压",195);
 unsigned pending_pixels=flushed_pixels;
 assert(s_modbus_view.activity_frame!=0);
 live.now_ms+=110;full_modbus_panel_tick();
 assert(flushed_pixels>pending_pixels && flushed_pixels-pending_pixels<320*16 && submits==1);
 save_frame("lvgl_waiting");
 press(DIRECT_KEY_ENTER);press(DIRECT_KEY_BACK);assert(submits==1 && s_modbus_active);
 panel_result_record(&live,41,PANEL_WRITE_CONFIRMED,0);full_modbus_panel_tick();assert(!s_modbus_ui.pending);
 assert(s_modbus_view.result && s_modbus_view.activity_frame==0);
 label_bounds("关机成功",106);label_bounds("已通过输出电压确认",171);
 live.now_ms+=120;full_modbus_panel_tick();
 save_frame("lvgl_result");
 press(DIRECT_KEY_BACK);assert(s_modbus_active && !s_modbus_ui.have_result);
 press(DIRECT_KEY_BACK);assert(!s_modbus_active && s_ui.dirty && !s_have_previous);
 s_modbus_active=true;bus_unavailable=true;full_modbus_panel_tick();
 assert(!panel_online(&s_modbus_snapshot));press(DIRECT_KEY_BACK);assert(!s_modbus_active&&submits==1);
 user_journey();
 /* Capture the real voltage editor and truthful mismatched readback result. */
 panel_ui_t voltage_ui;panel_ui_init(&voltage_ui);
 voltage_ui.page=PANEL_PAGE_SETTINGS;voltage_ui.setting_group=2;
 voltage_ui.selected=(uint16_t)(panel_setting_find(0x410a)-panel_setting(0));
 voltage_ui.editing=true;voltage_ui.draft=552;
 live.config.profile_override=PANEL_PROFILE_6KU;
 panel_store(&live,0x42,3,live.now_ms);panel_store(&live,0x150,4,live.now_ms);
 panel_store(&live,0x177,564,live.now_ms);
 panel_view_t voltage_view;panel_ui_view(&voltage_ui,&live,&voltage_view);
 assert(voltage_view.setting_editor&&!strcmp(voltage_view.values[1],"56.4 V"));
 assert(voltage_view.key_labels[KEY_LEFT]==KEY_PLUS && voltage_view.key_labels[KEY_RIGHT]==KEY_MINUS);
 assert(voltage_view.key_labels[KEY_DOWN]==KEY_FAST_DOWN && voltage_view.key_labels[KEY_UP]==KEY_FAST_UP);
 assert(!strcmp(voltage_view.rows[4],"左加右减，上加下减快调"));
 panel_lvgl_show_modbus(&voltage_view);panel_lvgl_refresh(live.now_ms,true);save_frame("lvgl_voltage_editor");
 lv_area_t cn=label_bounds(voltage_view.rows[1],45),dn=label_bounds(voltage_view.rows[2],45);
 lv_area_t cv=label_bounds(voltage_view.values[1],80),dv=label_bounds(voltage_view.values[2],80);
 assert(cn.y1==dn.y1 && cv.y1==dv.y1);
 assert(cn.x1>=8 && cn.x2<156 && dn.x1>=164 && dn.x2<312);
 assert(cn.y2<cv.y1 && dn.y2<dv.y1);
 voltage_view.theme_light=true;panel_lvgl_show_modbus(&voltage_view);
 panel_lvgl_refresh(live.now_ms,false);assert_clean_frame(live.now_ms);save_frame("lvgl_voltage_editor_light");
 voltage_view.theme_light=false;panel_lvgl_show_modbus(&voltage_view);
 panel_lvgl_refresh(live.now_ms,false);assert_clean_frame(live.now_ms);
 assert(framebuffer[58*320+207]==lv_color_hex(0x53edc4).full);
 assert(framebuffer[220*320+280]==lv_color_hex(0x0c3935).full);
 puts("PASS theme: live dark/light swap, editor outline and confirmation key");
 panel_ui_t paging_ui;panel_ui_init(&paging_ui);
 paging_ui.page=PANEL_PAGE_SETTINGS;
 panel_snapshot_t settings_live=live;settings_live.config.profile_override=PANEL_PROFILE_6KU;
 panel_view_t settings_view;
 paging_ui.selected=6;
 assert(panel_ui_view(&paging_ui,&settings_live,&settings_view));
 panel_lvgl_show_modbus(&settings_view);panel_lvgl_refresh(live.now_ms,true);
 char page_counter[24];
 snprintf(page_counter,sizeof(page_counter),"2/%u",(unsigned)(panel_setting_count()+4)/5);
 assert(label_bounds(page_counter,0).x1>=242);
 save_frame("lvgl_setting_page_counter");
 paging_ui.selected=(uint16_t)(panel_setting_find(0x4102)-panel_setting(0));
 paging_ui.editing=true;paging_ui.draft=3;
 assert(panel_store(&settings_live,0x142,2,settings_live.now_ms));
 assert(panel_ui_view(&paging_ui,&settings_live,&settings_view));
 panel_lvgl_show_modbus(&settings_view);panel_lvgl_refresh(live.now_ms,true);
 assert(label_bounds("发电机优先，不向市电回馈",29).y2<58);
 label_bounds("MKS",80);
 save_frame("lvgl_output_priority_mks");
 for(unsigned i=0;i<panel_setting_count();i++){
   paging_ui.selected=i;
   for(unsigned draft=0;draft<=3;draft++){
     paging_ui.draft=draft;
     assert(panel_ui_view(&paging_ui,&settings_live,&settings_view));
     const char *help=settings_view.subtitle;assert(*help);
     while(*help)assert(direct_gfx_has_glyph(direct_gfx_utf8_next(&help)));
   }
 }

 panel_ui_t groups;panel_ui_init(&groups);groups.page=PANEL_PAGE_SETTING_GROUPS;groups.selected=8;
 panel_view_t groups_view;panel_ui_view(&groups,&live,&groups_view);panel_lvgl_show_modbus(&groups_view);
 panel_lvgl_refresh(live.now_ms,true);
 for(unsigned i=0;i<PANEL_SETTING_GROUPS;i++){
  int x=8+(int)(i%3)*104,y=52+(int)(i/3)*55;
  lv_area_t area=label_bounds(panel_setting_group_name(i),y);
  assert(area.x1>=x && area.x2<x+96 && area.y2<y+50);
  assert(sprite_colors((unsigned)x+35,(unsigned)y+2,26,26)>2);
 }
 save_frame("theme_groups_zh");
 light_preview(&groups_view,live.now_ms,"theme_groups_zh_light");
 groups.language_en=true;panel_ui_view(&groups,&live,&groups_view);panel_lvgl_show_modbus(&groups_view);
 panel_lvgl_refresh(live.now_ms,true);save_frame("lvgl_settings_groups_en");
 groups_view.theme_light=true;panel_lvgl_show_modbus(&groups_view);
 panel_lvgl_refresh(live.now_ms,true);save_frame("lvgl_settings_groups_light");


 panel_ui_t power_en;panel_ui_init(&power_en);
 power_en.page=PANEL_PAGE_POWER;power_en.selected=2;power_en.language_en=true;
 panel_ui_view(&power_en,&live,&voltage_view);
 assert(!strcmp(voltage_view.rows[2],"Disable remote power control"));
 panel_lvgl_show_modbus(&voltage_view);panel_lvgl_refresh(live.now_ms,true);save_frame("lvgl_power_en");
 voltage_ui.language_en=true;panel_ui_view(&voltage_ui,&live,&voltage_view);
 panel_lvgl_show_modbus(&voltage_view);panel_lvgl_refresh(live.now_ms,true);save_frame("lvgl_voltage_editor_en");
 voltage_ui.language_en=false;
 panel_ui_t output_ui=voltage_ui;output_ui.setting_group=1;output_ui.selected=0;output_ui.draft=2;
 panel_store(&live,0x2a0,2200,live.now_ms);panel_ui_view(&output_ui,&live,&voltage_view);
 assert(!strcmp(voltage_view.values[1],"220 V")&&!strcmp(voltage_view.values[2],"230 V"));
 panel_lvgl_show_modbus(&voltage_view);panel_lvgl_refresh(live.now_ms,true);save_frame("lvgl_output_editor");
 voltage_ui.have_result=true;voltage_ui.result_address=0x410a;
 voltage_ui.result_value=552;voltage_ui.result_profile=PANEL_PROFILE_6KU;
 voltage_ui.last_result=PANEL_WRITE_PROCESSED;voltage_ui.result_readback_valid=true;voltage_ui.result_readback=540;
 panel_store(&live,0x177,552,live.now_ms);
 panel_ui_view(&voltage_ui,&live,&voltage_view);
 assert(voltage_view.alert&&!strcmp(voltage_view.values[1],"54.0 V"));
 panel_lvgl_show_modbus(&voltage_view);panel_lvgl_refresh(live.now_ms,true);save_frame("lvgl_mismatch");
 panel_ui_t read_ui;panel_ui_init(&read_ui);read_ui.page=PANEL_PAGE_SETTINGS;read_ui.setting_group=2;
 read_ui.selected=(uint16_t)(panel_setting_find(0x4105)-panel_setting(0));
 live.setting_reads[0]=(panel_setting_read_t){0x4105,20,live.now_ms,PANEL_SETTING_VALUE,false};
 live.setting_reads[1]=(panel_setting_read_t){0x4106,10,live.now_ms,PANEL_SETTING_VALUE,false};
 live.setting_reads[2]=(panel_setting_read_t){0x4109,0,live.now_ms,PANEL_SETTING_EMPTY,false};
 panel_ui_view(&read_ui,&live,&voltage_view);
 assert(voltage_view.setting_count==5&&!strcmp(voltage_view.values[0],"20 A"));
 panel_lvgl_show_modbus(&voltage_view);panel_lvgl_refresh(live.now_ms,true);save_frame("lvgl_setting_reads");
 light_preview(&voltage_view,live.now_ms,"lvgl_setting_reads_light");
 lv_area_t pn=label_bounds("市电充电电流",30),pv=label_bounds("20 A",30);
 assert(pn.y1==pv.y1 && pn.x2<pv.x1);

 read_ui.editing=true;read_ui.draft=20;panel_ui_view(&read_ui,&live,&voltage_view);
 assert(!strcmp(voltage_view.rows[1],"设备返回值"));
 panel_lvgl_show_modbus(&voltage_view);panel_lvgl_refresh(live.now_ms,true);save_frame("lvgl_returned_value");
 panel_snapshot_t read_only=live;read_only.config.profile_override=PANEL_PROFILE_3KU;
 read_only.detected_profile=PANEL_PROFILE_3KU;
 panel_store(&read_only,0x42,2,read_only.now_ms);
 panel_ui_t info_ui;panel_ui_init(&info_ui);info_ui.page=PANEL_PAGE_SETTINGS;info_ui.setting_group=7;
 info_ui.selected=(uint16_t)(panel_setting_find(0x4110)-panel_setting(0));
 panel_ui_view(&info_ui,&read_only,&voltage_view);
 assert(voltage_view.footer_notice && voltage_view.key_labels[KEY_ENTER]==KEY_INFO);
 assert(strstr(voltage_view.footer,"仅可读取"));
 panel_lvgl_show_modbus(&voltage_view);panel_lvgl_refresh(live.now_ms,true);save_frame("lvgl_setting_info");
 panel_ui_t charge_ui;panel_ui_init(&charge_ui);charge_ui.page=PANEL_PAGE_SETTINGS;charge_ui.setting_group=2;
 charge_ui.selected=(uint16_t)(panel_setting_find(0x4124)-panel_setting(0));
 panel_ui_view(&charge_ui,&live,&voltage_view);
 panel_lvgl_show_modbus(&voltage_view);panel_lvgl_refresh(live.now_ms,true);
 label_bounds("此机型未定义充电开关",195);save_frame("lvgl_charge_reserved");
 panel_command_t charge_command;
 assert(!panel_ui_key(&charge_ui,DIRECT_KEY_ENTER,&live,&charge_command) && charge_ui.blocked);
 panel_ui_view(&charge_ui,&live,&voltage_view);
 panel_lvgl_show_modbus(&voltage_view);panel_lvgl_refresh(live.now_ms,true);
 label_bounds("仅 3KU 协议定义此开关",150);save_frame("lvgl_charge_reserved_info");
 read_only.detected_profile=PANEL_PROFILE_3KU;
 charge_ui.blocked=false;
 assert(!panel_ui_key(&charge_ui,DIRECT_KEY_ENTER,&read_only,&charge_command) && charge_ui.editing);
 assert(!panel_ui_key(&charge_ui,DIRECT_KEY_LEFT,&read_only,&charge_command));
 panel_ui_view(&charge_ui,&read_only,&voltage_view);
 panel_lvgl_show_modbus(&voltage_view);panel_lvgl_refresh(live.now_ms,true);
 label_bounds("关闭后停止电池充电",29);label_bounds("允许充电",59);save_frame("lvgl_charge_3ku");
 panel_view_t glyph_view={.selected=-1};
 snprintf(glyph_view.title,sizeof(glyph_view.title),"电压，电流，状态");
 snprintf(glyph_view.rows[0],sizeof(glyph_view.rows[0]),"电压，电流，状态");
 snprintf(glyph_view.values[0],sizeof(glyph_view.values[0]),"230.0 V");
 snprintf(glyph_view.rows[1],sizeof(glyph_view.rows[1]),"已断联，上次数据");
 panel_lvgl_show_modbus(&glyph_view);panel_lvgl_refresh(live.now_ms,true);save_frame("lvgl_font_alignment");
 user_key(DIRECT_KEY_DOWN);full_modbus_panel_tick();
 assert(s_modbus_active && s_modbus_ui.page==PANEL_PAGE_DETAILS && s_modbus_ui.detail==0);
 unsigned frames=atomic_load(&s_panel_frames);
 unsigned previous_inversion_commands=inversion_commands;
 s_lcd_test_inverted=false;s_modbus_drawn=false;
 next_key=DIRECT_KEY_RIGHT;following_key=DIRECT_KEY_DOWN;
 full_modbus_panel_tick();
 assert(!next_key && s_modbus_ui.detail==2 && atomic_load(&s_panel_frames)==frames+1);
 const uint8_t page_directions[]={DIRECT_KEY_UP,DIRECT_KEY_LEFT,DIRECT_KEY_DOWN,DIRECT_KEY_RIGHT};
 for(unsigned i=0;i<sizeof(page_directions);i++){
  s_modbus_ui.detail=3;
  next_key=page_directions[i];following_key=page_directions[i];following_repeated=true;
  full_modbus_panel_tick();
  assert(!next_key && s_modbus_ui.detail==(i<2?2:4));
  live.now_ms+=250;
  next_key=page_directions[i];next_repeated=true;
  full_modbus_panel_tick();
  assert(s_modbus_ui.detail==(i<2?2:4));
 }
 assert(inversion_commands==previous_inversion_commands+1 && last_inversion_command==0x21 && s_lcd_test_inverted);
 direct_ui_view_t view;direct_ui_init(&s_ui);
 s_ui_data.language_zh=true;s_ui_data.theme_light=false;s_ui_data.dsp_online=true;
 s_ui_data.run.ACInWatt=1800;s_ui_data.run.GridVolt=230;s_ui_data.run.Ppv=4200;
 s_ui_data.run.Vpv1=368;s_ui_data.run.OutputWatt=3200;s_ui_data.run.ACOutputVolt=230;
 s_ui_data.run.BatVolt=524;s_ui_data.run.BatChgCurr=235;s_ui_data.run.BatterySOC=78;
 s_ui_data.sn="MB00001122334455";
 direct_ui_build(&s_ui,&s_ui_data,&view);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms,true);save_frame("lvgl_home");
 s_ui_data.status_valid=true;s_ui_data.status.fault=1;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms,false);save_frame("lvgl_home_alarm");
 label_bounds("查看告警",190);
 s_ui_data.status_valid=false;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms,false);
 label_bounds("逆变器",190);
 lv_area_t pv_name=label_bounds("光伏",0),pv_power=label_bounds("4200W",0),pv_voltage=label_bounds("368V",0);
 lv_area_t load_name=label_bounds("负载",120),load_power=label_bounds("3200W",120),load_voltage=label_bounds("230V",120);
 assert(lv_font_get_line_height(lv_obj_get_style_text_font(find_label(lv_scr_act(),"4200W",0),0))==28);
 assert(pv_name.y1<pv_power.y1 && pv_power.y1<pv_voltage.y1);
 assert(load_name.y1<load_power.y1 && load_power.y1<load_voltage.y1);
 assert(pv_name.x1==load_name.x1 && pv_power.x1==load_power.x1);
 assert(pv_voltage.x2==load_voltage.x2);
 label_bounds("电网取电",30);label_bounds("电池充电",120);
 unsigned menu_hint_pixels=0;
 for(unsigned y=220;y<240;y++)for(unsigned x=267;x<320;x++)menu_hint_pixels+=framebuffer[y*320+x]!=lv_color_hex(0x050507).full;
 assert(menu_hint_pixels>40);
 assert(framebuffer[233*320+53]==lv_color_hex(0x050507).full);
 assert(framebuffer[222*320+271]==lv_color_hex(0x050507).full);
 puts("PASS LVGL alignment: home titles, power and voltage form four aligned cards");
 RunParamDef measured_home=s_ui_data.run;
 s_ui_data.run.BatChgCurr=s_ui_data.run.BatDischgCurr=0;
 s_ui_data.run.BatChrWatt=0;s_ui_data.run.BatDisChrWatt=3;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms,true);save_frame("lvgl_home_zero_amp");
 label_bounds("3W",120);label_bounds("电池放电",120);
 s_ui_data.run=measured_home;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms,true);

 unsigned warm_pixels=0;
 for(unsigned y=80;y<166;y++)for(unsigned x=102;x<218;x++){
  uint16_t p=framebuffer[y*320+x];
  unsigned r=p>>11,g=((p>>5)&63)/2,b=p&31;
  warm_pixels+=r>b+4 && g>b+1;
 }
 assert(warm_pixels>1000); /* The approved house remains visible, not four text boxes. */
 unsigned animation_start=flushed_pixels;
 panel_lvgl_refresh(live.now_ms+90,false);
 assert(flushed_pixels>animation_start && flushed_pixels-animation_start<320*16);
 printf("PASS home animation: %u pixels per step in fixture\n",flushed_pixels-animation_start);
 label_bounds("实时",0);
 s_ui_data.dsp_online=false;s_ui_data.dsp_display_held=true;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+90,false);save_frame("lvgl_home_held");
 label_bounds("上次数据",0);
 unsigned held_pixels=flushed_pixels;
 live.now_ms+=90;
 panel_lvgl_refresh(live.now_ms+90,false);
 assert(flushed_pixels==held_pixels);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+90,false);
 assert(flushed_pixels==held_pixels);
 s_ui_data.run.Ppv=4300;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+90,false);
 label_bounds("4300W",35);
 unsigned telemetry_pixels=flushed_pixels-held_pixels;
 assert(telemetry_pixels>0 && telemetry_pixels<=112*56);
 assert_clean_frame(live.now_ms+90);
 printf("PASS held home: one power change flushes %u pixels, repeat flushes none\n",telemetry_pixels);
 s_ui_data.run.Ppv=4200;
 s_ui_data.bms_online=true;s_ui_data.bms.soc_percent=73;s_ui_data.bms.voltage_10mv=5230;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+90,false);
 label_bounds("73%",120);label_bounds("电池已连接",190);
 s_ui_data.bms_online=false;
 s_ui_data.dsp_online=true;s_ui_data.dsp_display_held=false;s_ui_data.theme_light=true;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+90,false);save_frame("lvgl_home_light");
 s_ui_data.run.ACInWatt=-1800;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+90,false);
 label_bounds("电网馈电",30);label_bounds("-1800W",30);
 s_ui_data.run.ACInWatt=1800;
 partial_home(live.now_ms+90);
 s_ui_data.theme_light=false;
 s_ui.page=UI_BMS;
 s_ui_data.inverter_battery=(direct_inverter_battery_t){.valid=7,.online=true,.values={521,(uint16_t)-16,64}};
 direct_ui_build(&s_ui,&s_ui_data,&view);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+90,false);assert_clean_frame(live.now_ms+90);
 s_ui_data.inverter_battery=(direct_inverter_battery_t){0};
 s_ui.page=UI_MENU;s_ui.selected=1;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+120,true);save_frame("lvgl_menu");
 assert(sprite_colors(19,88,92,100)>20);
 unsigned status_lights=0;
 for(unsigned y=112;y<125;y++)for(unsigned x=50;x<90;x++){
  uint16_t pixel=framebuffer[y*320+x];
  if(pixel==lv_color_hex(0x29a7ff).full)status_lights|=1;
  if(pixel==lv_color_hex(0xffd447).full)status_lights|=2;
  if(pixel==lv_color_hex(0x4dd883).full)status_lights|=4;
 }
 assert(status_lights==7);
 s_ui.page=UI_BMS;s_ui.detail_page=0;
 for(unsigned state=0;state<4;state++){
  s_ui_data.bms_received=state>0;s_ui_data.bms_online=state==1 || state==3;
  s_ui_data.bms.voltage_10mv=5245;s_ui_data.bms.current_10ma=-105;
  s_ui_data.bms.percent_divisor=10;s_ui_data.bms.soc_percent=785;s_ui_data.bms.soh_percent=998;
  for(unsigned i=0;i<16;i++)s_ui_data.bms.cell_mv[i]=(uint16_t)(3200+i);
  for(unsigned page=0;page<3;page++){
   s_ui.detail_page=page;direct_ui_build(&s_ui,&s_ui_data,&view);
   panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
   panel_lvgl_refresh(live.now_ms+125,false);assert_clean_frame(live.now_ms+125);
   if(state==1 && page==0){
    assert(sprite_colors(19,62,48,98)>20);
    assert(framebuffer[90*320+118]==lv_color_hex(0x53edc4).full);
    assert(framebuffer[90*320+298]==lv_color_hex(0x1b3037).full);
    save_frame("lvgl_bms");
    s_ui_data.theme_light=true;panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
    panel_lvgl_refresh(live.now_ms+125,false);assert_clean_frame(live.now_ms+125);
    assert(framebuffer[90*320+118]==lv_color_hex(0x005f4c).full);save_frame("lvgl_bms_light");
    s_ui_data.theme_light=false;
   }
   if(state==1 && page==2)save_frame("lvgl_bms_cells");
   if(state==2 && page==0)save_frame("lvgl_bms_offline");
  }
 }
 s_ui.detail_page=0;
 s_ui_data.inverter_battery=(direct_inverter_battery_t){.valid=7,.online=true,.values={521,(uint16_t)-16,64}};
 direct_ui_build(&s_ui,&s_ui_data,&view);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+130,true);
 assert(find_label(lv_scr_act(),"78%",0) && !find_label(lv_scr_act(),"64%",0));
 save_frame("lvgl_bms_live");
 unsigned soc_start=flushed_pixels;
 s_ui_data.bms.soc_percent=795;
 direct_ui_build(&s_ui,&s_ui_data,&view);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+131,false);
 assert(flushed_pixels>soc_start && flushed_pixels-soc_start<320*90);
 printf("PASS battery refresh: %u pixels on SOC change, complete page transitions\n",flushed_pixels-soc_start);
 assert_clean_frame(live.now_ms+131);
 s_ui_data.bms.soc_percent=1000;
 direct_ui_build(&s_ui,&s_ui_data,&view);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+132,true);
 lv_obj_t *full_soc=find_label(lv_scr_act(),"100%",0);
 assert(full_soc);
 const lv_font_t *soc_font=lv_obj_get_style_text_font(full_soc,0);
 lv_point_t soc_size;
 lv_txt_get_size(&soc_size,"100%",soc_font,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
 assert(lv_font_get_line_height(soc_font)==36 && soc_size.x<=lv_obj_get_width(full_soc));
 assert(framebuffer[62*320+111]==lv_color_hex(0x050507).full);
 save_frame("lvgl_bms_full");
 unsigned battery_submits=submits;
 s_modbus_active=false; /* Render fixtures above set local pages directly. */
 user_key(DIRECT_KEY_ENTER);
 assert(s_ui.page==UI_BMS_PROTOCOL && !s_modbus_active);
 direct_ui_build(&s_ui,&s_ui_data,&view);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+132,true);
 assert(find_label(lv_scr_act(),"自动识别",0) && find_label(lv_scr_act(),"手动设置",0));
 user_key(DIRECT_KEY_ENTER);assert(s_ui_data.bms_detection==PANEL_BMS_DETECT_RUNNING);
 direct_ui_build(&s_ui,&s_ui_data,&view);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 assert(find_label(lv_scr_act(),"正在识别",0));
 s_ui_data.bms_detection=PANEL_BMS_DETECT_MATCHED;
 direct_ui_build(&s_ui,&s_ui_data,&view);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 assert(find_label(lv_scr_act(),"识别成功",0));
 user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_ENTER);assert(s_ui.editing);
 direct_ui_build(&s_ui,&s_ui_data,&view);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+132,true);
 assert(find_label(lv_scr_act(),"比比赞",0) && find_label(lv_scr_act(),"辰烁",0) &&
        find_label(lv_scr_act(),"嘉佰达",0) && find_label(lv_scr_act(),"派能",0));
 assert(find_label(lv_scr_act(),"当前",0) && find_label(lv_scr_act(),"通信正常",0));
 user_key(DIRECT_KEY_DOWN);
 fail_save=true;user_key(DIRECT_KEY_ENTER);
 assert(s_ui_data.bms_protocol==PANEL_BMS_BBJ && strstr(s_ui.message,"Save failed"));
 assert(s_ui.editing && s_ui.selected==PANEL_BMS_CSERGY);
 direct_ui_build(&s_ui,&s_ui_data,&view);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+133,true);
 assert(find_label(lv_scr_act(),"保存失败请重试",0));
 fail_save=false;user_key(DIRECT_KEY_ENTER);
 assert(s_ui_data.bms_protocol==PANEL_BMS_CSERGY && submits==battery_submits);
 direct_ui_build(&s_ui,&s_ui_data,&view);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+133,true);
 assert(!find_label(lv_scr_act(),"保存失败请重试",0));
 assert(label_bounds("辰烁",0).y1==label_bounds("当前",0).y1);
 user_key(DIRECT_KEY_UP);user_key(DIRECT_KEY_ENTER);
 assert(s_ui_data.bms_protocol==PANEL_BMS_BBJ && submits==battery_submits);
 user_key(DIRECT_KEY_BACK);assert(s_ui.page==UI_BMS_PROTOCOL && !s_ui.editing);
 user_key(DIRECT_KEY_UP);user_key(DIRECT_KEY_ENTER);
 assert(s_modbus_active && s_modbus_ui.setting_group==2 &&
        panel_setting(s_modbus_ui.selected)->address==0x4107 && submits==battery_submits);
 user_key(DIRECT_KEY_BACK);
 assert(!s_modbus_active && s_ui.page==UI_BMS_PROTOCOL && submits==battery_submits);
 user_key(DIRECT_KEY_BACK);assert(s_ui.page==UI_BMS);
 onboarding_qr_t qr={0};assert(onboarding_qr_update(&qr,"MB00001122334455","123456"));
 s_ui.page=UI_PHONE_SETUP;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,&qr,"123456",true,false);
 panel_lvgl_refresh(live.now_ms+140,true);save_frame("lvgl_phone");
 qr.ready=false;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,&qr,"123456",true,false);
 panel_lvgl_refresh(live.now_ms+141,false);
 assert(find_label(lv_scr_act(),"123456",0) && find_label(lv_scr_act(),"请手动输入 PIN",0));
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,&qr,"",true,false);
 panel_lvgl_refresh(live.now_ms+142,false);
 assert(!find_label(lv_scr_act(),"123456",0) && find_label(lv_scr_act(),"未配置配对码",0));
 s_ui.page=UI_WIFI;s_ui.editing=true;memset(&view,0,sizeof(view));
 snprintf(view.title,sizeof(view.title),"Wi-Fi 配网");
 snprintf(view.rows[0],sizeof(view.rows[0]),"Home Network");
 snprintf(view.rows[1],sizeof(view.rows[1]),"Abcd123!|");
 snprintf(view.footer,sizeof(view.footer),"方向选字  确认输入  返回取消");
 view.selected=0;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+143,false);assert_clean_frame(live.now_ms+143);save_frame("lvgl_wifi_keyboard");
 view.selected++;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+144,false);assert_clean_frame(live.now_ms+144);
 view.selected=(2<<PANEL_WIFI_MODE_SHIFT);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+145,false);assert_clean_frame(live.now_ms+145);save_frame("lvgl_wifi_numeric");
 s_weather=(panel_weather_snapshot_t){.valid=true,.location_valid=true,.days=7,.temperature_10=236,.code=2};
 snprintf(s_weather.city,sizeof(s_weather.city),"Changsha");
 for(unsigned i=0;i<7;i++){
  snprintf(s_weather.daily[i].date,sizeof(s_weather.daily[i].date),"2026-11-%02d",6+(int)i);
  s_weather.daily[i].code=i?61:0;s_weather.daily[i].low_10=120+(int)i*10;s_weather.daily[i].high_10=240+(int)i*10;
 }
 panel_lvgl_weather(&s_weather);s_ui.page=UI_HOME;
 direct_ui_build(&s_ui,&s_ui_data,&view);panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+146,false);assert_clean_frame(live.now_ms+146);save_frame("lvgl_home_weather");
 s_ui.page=UI_WEATHER;s_ui.editing=false;s_ui.detail_page=0;weather_ui_view(&view,true);
 assert(strstr(view.rows[0],"长沙") && strstr(view.rows[1],"℃"));
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+147,false);assert_clean_frame(live.now_ms+147);save_frame("lvgl_weather_7days");
 weather_ui_view(&view,false);s_ui_data.language_zh=false;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+148,false);assert_clean_frame(live.now_ms+148);save_frame("lvgl_weather_english");
 weather_ui_key(DIRECT_KEY_ENTER);assert(weather_refreshes==1);
 weather_ui_key(DIRECT_KEY_BACK);assert(s_ui.page==UI_HOME);s_ui_data.language_zh=true;
 s_ui.page=UI_WEATHER;weather_ui_key(DIRECT_KEY_RIGHT);weather_ui_key(DIRECT_KEY_RIGHT);
 assert(!s_ui.editing && s_ui.detail_page==0 && s_ui.page==UI_WEATHER);
 weather_ui_view(&view,true);assert(!view.key_labels[KEY_RIGHT] && !view.key_labels[KEY_LEFT]);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+149,false);assert_clean_frame(live.now_ms+149);
 assert(!find_label(lv_scr_act(),"搜索城市",0));weather_ui_key(DIRECT_KEY_BACK);
 puts("PASS weather display: real home mark, seven daily rows, English, partial redraw and refresh/back keys");
 verify_brand_splash(live.now_ms+3000);
 s_ui.page=UI_HOME;panel_lvgl_show_local(&s_ui,&s_ui_data,&view,NULL,NULL,false,false);
 panel_lvgl_refresh(live.now_ms+10000,false);assert_clean_frame(live.now_ms+10000);
 lv_mem_monitor_t memory;lv_mem_monitor(&memory);
 assert(setting_queries>0);
 assert(memory.total_size==LV_MEM_SIZE);
 assert(memory.free_size>=2048 && lv_mem_test()==LV_RES_OK);
 printf("PASS LVGL pool: peak %u bytes, free %u bytes\n",(unsigned)memory.max_used,(unsigned)memory.free_size);
 assert(restarts==0);
 const uint8_t restart_keys[]={DIRECT_KEY_UP,DIRECT_KEY_UP,DIRECT_KEY_DOWN,
                               DIRECT_KEY_DOWN,DIRECT_KEY_LEFT,DIRECT_KEY_RIGHT};
 s_modbus_active=true;s_modbus_ui.page=PANEL_PAGE_DIAG;
 for(unsigned i=0;i<sizeof(restart_keys);i++){
  live.now_ms+=250;
  press(restart_keys[i]);
  assert(restarts==(i==sizeof(restart_keys)-1));
 }
 assert(s_modbus_active && s_ui.page!=UI_FACTORY);
 puts("PASS Modbus key sequence: final physical press restarts immediately without confirmation");

 next_repeated=true;
 press(DIRECT_KEY_RIGHT);
 assert(restarts==1);
 s_modbus_active=false;s_ui.page=UI_HELP;panel_set_blank(true);
 unsigned last_enable=display_enables;
 user_key(restart_keys[0]);assert(!s_blank && backlight_off);
 panel_render();assert(!backlight_off && display_enables==last_enable+1 && s_have_previous);
 for(unsigned i=1;i<sizeof(restart_keys);i++)user_key(restart_keys[i]);
 assert(restarts==1);

 user_key(DIRECT_KEY_UP);
 assert(!panel_reset_shortcut(DIRECT_KEY_UP,live.now_ms+200,false));
 for(unsigned i=2;i<sizeof(restart_keys);i++)user_key(restart_keys[i]);
 assert(restarts==1);

 user_key(DIRECT_KEY_UP);
 live.now_ms+=3001;
 for(unsigned i=1;i<sizeof(restart_keys);i++)user_key(restart_keys[i]);
 assert(restarts==1);

 for(unsigned i=0;i<sizeof(restart_keys)-1;i++)user_key(restart_keys[i]);
 user_key(DIRECT_KEY_DOWN); /* Wrong key interrupts the sequence. */
 user_key(DIRECT_KEY_RIGHT);
 assert(restarts==1);

 for(unsigned i=0;i<sizeof(restart_keys)-1;i++)user_key(restart_keys[i]);
 ota_busy_stub=true;user_key(DIRECT_KEY_RIGHT);
 ota_busy_stub=false;user_key(DIRECT_KEY_RIGHT);
 assert(restarts==1);
 for(unsigned i=0;i<sizeof(restart_keys);i++)user_key(restart_keys[i]);
 assert(restarts==2 && !s_modbus_active && s_ui.page!=UI_FACTORY);
 puts("PASS local key sequence: wake, repeats, wrong key, timeout and OTA cannot trigger restart");
 puts("PASS LVGL native runtime: real partial rendering and animation, one submit, receipt, review cancel and LCD retry");
 verify_auto_home();
 verify_key_time();
 verify_uart_polarity_keys();
 verify_deep_scan();
 direct_ui_init(&s_ui);s_modbus_active=false;s_ui_data.home_focus=PANEL_FOCUS_FLOW;
 s_preview_style=2;s_ui_data.language_zh=true;s_ui_data.ota_busy=false;
 /* One coherent energy sample exercises all four flow dashboard colors. */
 live.config.profile_override=PANEL_PROFILE_6KU;
 const uint16_t energy_sample[][2]={{0x42,3},{0x50,2305},{0x51,477},{0x52,5001},{0x53,1100},
  {0x58,2305},{0x59,2169},{0x5a,5001},{0x5b,5000},{0x5c,5060},{0x5d,769},{0x80,525},
  {0x81,(uint16_t)-200},{0x84,780},{0x85,1050},{0x96,3000},{0x97,1700},{0x98,5100},
  {0x99,0},{0x9a,0},{0x9b,0},{0xa0,5100},{0x9c,172},{0x9d,3251},{0x154,3900},{0x177,564},{0x178,540}};
 for(unsigned i=0;i<sizeof(energy_sample)/sizeof(*energy_sample);i++)
  assert(panel_store(&live,energy_sample[i][0],energy_sample[i][1],live.now_ms));
 unsigned previous_restarts=restarts;
 panel_lvgl_show_home(&s_ui,&s_ui_data,NULL);panel_lvgl_refresh(live.now_ms,true);
 unsigned flow_start=flushed_pixels;
 user_key(DIRECT_KEY_DOWN);
 panel_lvgl_show_home(&s_ui,&s_ui_data,NULL);panel_lvgl_refresh(live.now_ms,false);
 printf("Flow sidebar move: %u pixels\n",flushed_pixels-flow_start);
 assert(flushed_pixels>flow_start && flushed_pixels-flow_start<12000);
 assert_clean_frame(live.now_ms);
 flow_start=flushed_pixels;
 panel_lvgl_show_home(&s_ui,&s_ui_data,NULL);panel_lvgl_refresh(live.now_ms,false);
 assert(flushed_pixels==flow_start);
 memset(framebuffer,0,sizeof(framebuffer));
 panel_lvgl_request_repaint();panel_lvgl_refresh(live.now_ms,false);
 assert(flushed_pixels-flow_start==320*240);
 assert(!memcmp(incremental_frame,framebuffer,sizeof(framebuffer)));
 user_key(DIRECT_KEY_UP);
 for(unsigned i=0;i<sizeof(restart_keys);i++)user_key(restart_keys[i]);
 assert(restarts==previous_restarts+1 && !s_modbus_active && s_ui.selected==0);
 user_key(DIRECT_KEY_RIGHT);
 assert(s_modbus_active && s_modbus_ui.detail==0);
 const unsigned flow_pages[]={0,2,1,6};
 for(unsigned i=0;i<4;i++){
  assert(s_ui.selected==i && s_modbus_ui.detail==flow_pages[i] && s_modbus_view.key_labels[KEY_LEFT]==KEY_GO_BACK);
  assert(s_modbus_view.key_labels[KEY_ENTER]==(i==2?KEY_BMS:KEY_NONE));
  static const char *const frames[]={"theme_grid","theme_solar","flow_battery_detail","theme_load"};
  static const uint32_t energy_colors[]={0x56caff,0xffcb50,0x53edc4,0xb4a5ff};
  static const int primary[]={3,6,3,5};
  lv_obj_t *reading=find_label(lv_scr_act(),s_modbus_view.values[primary[i]],50);
  assert(reading && lv_obj_get_style_text_color(reading,0).full==lv_color_hex(energy_colors[i]).full);
  assert(lv_obj_get_style_text_font(reading,0)->line_height==36);
  assert(sprite_colors(19,62,26,26)>2);
  assert_clean_frame(live.now_ms);save_frame(frames[i]);
  panel_view_t day=s_modbus_view;day.theme_light=true;
  panel_lvgl_show_modbus(&day);panel_lvgl_refresh(live.now_ms,false);assert_clean_frame(live.now_ms);
  assert(framebuffer[319]==0xffff && framebuffer[54*320+12]==0xffff &&
         framebuffer[110*320+12]==0xffff && framebuffer[222*320+2]==0xffff);
  static const uint32_t day_color[]={0x006799,0x935300,0x00674f,0x61479f};
  reading=find_label(lv_scr_act(),day.values[primary[i]],50);
  assert(reading && lv_obj_get_style_text_color(reading,0).full==lv_color_hex(day_color[i]).full);
  assert(lv_obj_get_style_text_font(reading,0)->line_height==36 && sprite_colors(19,62,26,26)>2);
  char name_day[40];snprintf(name_day,sizeof(name_day),"%s_light",frames[i]);save_frame(name_day);
  panel_lvgl_show_modbus(&s_modbus_view);panel_lvgl_refresh(live.now_ms,false);assert_clean_frame(live.now_ms);
  if(i==0){
   panel_view_t long_reading=s_modbus_view;
   long_reading.language_en=true;
   strcpy(long_reading.rows[3],"Exporting to grid");
   strcpy(long_reading.values[3],"-32768 W");
   long_reading.stale_rows|=1U<<3;
   panel_lvgl_show_modbus(&long_reading);panel_lvgl_refresh(live.now_ms,false);assert_clean_frame(live.now_ms);
   lv_obj_t *old=find_label(lv_scr_act(),"-32768 W*",50);
   assert(old && lv_obj_get_style_text_color(old,0).full==lv_color_hex(0xa8bccb).full);
   lv_area_t name=label_bounds(long_reading.rows[3],50),value=label_bounds("-32768 W*",50);
   assert((name.x2<value.x1 || name.y2<value.y1) && value.y2<100 && value.x2<312);
   save_frame("theme_long_en");
   panel_lvgl_show_modbus(&s_modbus_view);panel_lvgl_refresh(live.now_ms,false);assert_clean_frame(live.now_ms);
  }
  user_key(DIRECT_KEY_DOWN);
 }
 assert(s_ui.selected==0 && s_modbus_ui.detail==0);
 user_key(DIRECT_KEY_UP);user_key(DIRECT_KEY_LEFT);
 assert(!s_modbus_active && s_ui.page==UI_HOME && s_ui.selected==PANEL_FLOW_LOAD);
 user_key(DIRECT_KEY_UP);user_key(DIRECT_KEY_ENTER);user_key(DIRECT_KEY_ENTER);
 assert(!s_modbus_active && s_ui.page==UI_BMS);
 user_key(DIRECT_KEY_BACK);assert(s_modbus_active && s_modbus_ui.page==PANEL_PAGE_DETAILS && s_modbus_ui.detail==1);
 user_key(DIRECT_KEY_BACK);assert(!s_modbus_active && s_ui.page==UI_HOME && s_ui.selected==PANEL_FLOW_BATTERY);
 user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_ENTER);
 assert(s_ui.page==UI_FLOW_STATUS && s_ui.selected==FLOW_ALARMS);
 user_key(DIRECT_KEY_ENTER);assert(s_modbus_active && s_modbus_ui.page==PANEL_PAGE_ALARMS);
 user_key(DIRECT_KEY_BACK);assert(!s_modbus_active && s_ui.page==UI_FLOW_STATUS);
 user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_ENTER);assert(s_modbus_active && s_modbus_ui.detail==7);
 user_key(DIRECT_KEY_DOWN);assert(s_modbus_ui.detail==7);
 user_key(DIRECT_KEY_LEFT);user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_ENTER);
 assert(s_ui.page==UI_BMS);user_key(DIRECT_KEY_BACK);assert(s_ui.page==UI_FLOW_STATUS && s_ui.selected==FLOW_BMS);
 user_key(DIRECT_KEY_DOWN);user_key(DIRECT_KEY_ENTER);assert(s_ui.page==UI_WEATHER);
 weather_ui_key(DIRECT_KEY_BACK);assert(s_ui.page==UI_FLOW_STATUS && s_ui.selected==FLOW_WEATHER);
 user_key(DIRECT_KEY_BACK);assert(s_ui.page==UI_HOME && s_ui.selected==PANEL_FLOW_STATUS);
 for(unsigned i=0;i<sizeof(restart_keys);i++)user_key(restart_keys[i]);
 assert(restarts==previous_restarts+2 && !s_modbus_active);
 puts("PASS flow navigation and restart: four scoped details, status, BMS, alarms, weather, focus restored");
 s_ui_data.home_focus=PANEL_FOCUS_POWER;
 render_light_icons(live.now_ms+500);
 return 0;
}
'''
path=root/'tmp/native_runtime_test.c';path.write_text(test,encoding='utf-8')
shared=root.parent/'esp32_direct/main/direct'
lvgl=root/'components/lvgl__lvgl'
conf=root/'full/lv_conf.h'
obj_dir=root/'tmp'/('lvgl_host' if sys.platform=='win32' else f'lvgl_host_{sys.platform}')
obj_dir.mkdir(exist_ok=True)
lvgl_flags=['-I'+str(lvgl),'-DPANEL_LVGL_HOST_TEST=1','-DLV_CONF_PATH='+conf.as_posix()]
def compile_lvgl(source):
    target=obj_dir/(source.relative_to(lvgl).as_posix().replace('/','_')+'.o')
    if not target.exists() or target.stat().st_mtime < max(source.stat().st_mtime,conf.stat().st_mtime):
        subprocess.run([sys.argv[1],'-save-temps=obj','-std=c11','-Os',*lvgl_flags,'-c',str(source),'-o',str(target)],check=True)
    return target
with ThreadPoolExecutor(max_workers=6) as pool:
    objects=list(pool.map(compile_lvgl,sorted(p for p in (lvgl/'src').rglob('*.c') if p.name!='qrcodegen.c')))
exe=root/'tmp/native_runtime_test.exe'
subprocess.run([sys.argv[1],'-save-temps=obj','-std=c11','-Wall','-Wextra','-Werror','-Wno-misleading-indentation',
 *lvgl_flags,'-I'+str(shared.parent/'onboarding'),'-I'+str(root.parent/'esp32_direct/components/qrcodegen'),
 '-I'+str(root/'main'),'-I'+str(root/'full'),'-I'+str(shared),'-I'+str(shared.parent/'ota'),
 '-I'+str(shared.parent/'telemetry'),str(path),str(root/'main/panel_ui.c'),str(root/'main/panel_locale.c'),
 str(root/'main/panel_model.c'),str(root/'main/panel_catalog.c'),str(root/'full/full_modbus_map.c'),str(shared/'direct_gfx.c'),
 str(root/'main/panel_fonts.c'),str(root/'main/panel_display_settings.c'),str(root/'full/direct_ui.c'),
 str(root/'full/panel_lvgl.c'),str(root/'full/panel_home_art.c'),str(root/'full/direct_ui_locale.c'),str(shared/'direct_home.c'),
 str(shared.parent/'onboarding/onboarding_qr.c'),str(root.parent/'esp32_direct/components/qrcodegen/qrcodegen.c'),
 *map(str,objects),'-o',str(exe)],check=True)
subprocess.run([str(exe),*sys.argv[2:]],cwd=root,check=True)
if sys.argv[2:] == ['--splash-only']:
    sys.exit(0)

# Check the icon pixels after LVGL applies the palette and converts to RGB565.
def read_frame(name):
    encoding, dimensions, depth, pixels = (root/'tmp'/f'{name}.ppm').read_bytes().split(b'\n', 3)
    assert (encoding, dimensions, depth) == (b'P6', b'320 240', b'255')
    return pixels


def pixel(pixels, x, y):
    start = (y * 320 + x) * 3
    return pixels[start:start+3]


def luminance(color):
    channels = (channel / 255 for channel in color)
    linear = (c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055)**2.4 for c in channels)
    return sum(weight * c for weight, c in zip((0.2126, 0.7152, 0.0722), linear))


def contrast(first, second):
    dark, light = sorted((luminance(first), luminance(second)))
    return (light + 0.05) / (dark + 0.05)


def check_light_icons(frame, positions):
    pixels = read_frame(frame)
    backgrounds = {pixel(pixels, x, y) for x, y in positions}
    assert len(backgrounds) == 2, f'{frame} must show both a normal and a selected tile'
    for x, y in positions:
        colors = {pixel(pixels, x + col, y + row) for row in range(34) for col in range(34)} - backgrounds
        assert colors, f'{frame} icon at ({x}, {y}) is empty'
        minimum = min(contrast(color, fill) for color in colors for fill in backgrounds)
        assert minimum >= 3, f'{frame} icon at ({x}, {y}) has only {minimum:.2f}:1 contrast'


check_light_icons('lvgl_menu_light', [(155, 47), (248, 47), (155, 137), (248, 137)])
check_light_icons('lvgl_detail_groups_light', [(14 + i % 2 * 156, 51 + i // 2 * 42) for i in range(8)])
print('PASS main menu and live data icons: at least 3:1 contrast on normal and selected light tiles')

disconnected = read_frame('lvgl_bluetooth_light_disconnected')
connected = read_frame('lvgl_bluetooth_light_connected')
header = pixel(disconnected, 296, 12)
badge = pixel(connected, 296, 12)
assert contrast(badge, header) >= 3, 'Connected Bluetooth must stand out from the light header'
assert contrast(pixel(connected, 303, 10), badge) >= 4.5
assert contrast(pixel(disconnected, 303, 10), header) >= 4.5
assert read_frame('lvgl_bluetooth_light_after_disconnect') == disconnected
print('PASS light Bluetooth icon: clear connected/disconnected states and clean partial redraw')
if sys.argv[2:] == ['--light-icons-only']:
    sys.exit(0)

pixels = read_frame('lvgl_settings_groups_light')
selected_background = pixel(pixels, 8 + 2 * 104 + 35, 52 + 2 * 55 + 2)
silhouettes = []
for index in range(9):
    x, y = 8 + index % 3 * 104 + 35, 52 + index // 3 * 55 + 2
    background = pixel(pixels, x, y)
    colors = {pixel(pixels, x + col, y + row) for row in range(26) for col in range(26)} - {background}
    assert colors, f'Settings icon {index + 1} is empty'
    minimum = min(contrast(color, fill) for color in colors for fill in (background, selected_background))
    assert minimum >= 3, f'Settings icon {index + 1} has only {minimum:.2f}:1 contrast on light tiles'
    silhouettes.append({(col, row) for row in range(26) for col in range(26)
                        if pixel(pixels, x + col, y + row) != background})

parallel, dual_output = silhouettes[7:9]
assert len(parallel & dual_output) * 4 < len(parallel | dual_output) * 3, \
    'Parallel and dual output must have visibly different silhouettes'
print('PASS settings icons: light-tile contrast and distinct parallel/dual-output silhouettes')
