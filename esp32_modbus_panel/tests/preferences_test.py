"""Run the actual preferences store against atomic NVS/lock fault fixtures."""
from pathlib import Path
import subprocess
import sys
root=Path(__file__).resolve().parents[1]
body=(root/'full/panel_preferences.c').read_text(encoding='utf-8')
body=body.replace('#include "nvs.h"','').replace('#include "freertos/FreeRTOS.h"','').replace('#include "freertos/semphr.h"','')
test=r'''
#include "panel_preferences.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef int nvs_handle_t;typedef int nvs_open_mode_t;typedef int esp_err_t;typedef int StaticSemaphore_t;
typedef int *SemaphoreHandle_t;typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define taskENTER_CRITICAL(x) ((void)(x))
#define taskEXIT_CRITICAL(x) ((void)(x))
#define pdMS_TO_TICKS(x) (x)
#define pdTRUE 1
enum {ESP_OK=0,NVS_READONLY,NVS_READWRITE,ESP_ERR_NVS_NOT_FOUND,ESP_ERR_NVS_TYPE_MISMATCH,
      ESP_ERR_NVS_NOT_ENOUGH_SPACE,ESP_ERR_NVS_NOT_INITIALIZED,ESP_ERR_NVS_PART_NOT_FOUND,ESP_ERR_INVALID_STATE};
static int held,commit_fail,set_fail,commits,read_fail;
static bool have_blob,legacy,primary_full,primary_open_full,reserve_commit_fail,have_reserve;
static unsigned char flash_blob[16],pending_blob[16],reserve_blob[16];
static SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *s){return s;}
static int xSemaphoreTake(SemaphoreHandle_t s,int timeout){(void)s;if(held){assert(timeout==0);return 0;}held=1;return 1;}
static void xSemaphoreGive(SemaphoreHandle_t s){(void)s;assert(held);held=0;}
static int nvs_open(const char *name,int mode,nvs_handle_t *out){
 assert(!strcmp(name,"direct_ui"));
 if(mode==NVS_READWRITE && primary_open_full)return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
 *out=1;return 0;
}
int nvs_open_from_partition(const char *partition,const char *name,int mode,nvs_handle_t *out){
 assert(!strcmp(partition,"factory")&&!strcmp(name,"panel_prefs"));
 if(mode==NVS_READONLY && !have_reserve)return ESP_ERR_NVS_NOT_FOUND;
 *out=2;return 0;
}
static int nvs_get_blob(nvs_handle_t h,const char *key,void *out,size_t *size){
 assert(!strcmp(key,"prefs") && *size==16);
 if(h==1 && read_fail)return 99;
 if(!(h==1?have_blob:have_reserve))return ESP_ERR_NVS_NOT_FOUND;
 memcpy(out,h==1?flash_blob:reserve_blob,16);return 0;
}
static int nvs_set_blob(nvs_handle_t h,const char *key,const void *value,size_t size){
 assert(!strcmp(key,"prefs")&&size==16);
 if(h==1 && primary_full)return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
 if(set_fail)return 1;
 memcpy(pending_blob,value,16);return 0;
}
static int nvs_commit(nvs_handle_t h){
 commits++;
 if(h==2){
  if(reserve_commit_fail)return 1;
  memcpy(reserve_blob,pending_blob,16);have_reserve=true;return 0;
 }
 if(commit_fail)return 1;
 memcpy(flash_blob,pending_blob,16);have_blob=true;return 0;
}
static void nvs_close(nvs_handle_t h){(void)h;}
static int nvs_get_u16(nvs_handle_t h,const char *k,uint16_t *v){(void)h;if(!legacy)return ESP_ERR_NVS_NOT_FOUND;*v=strcmp(k,"blank")?1:0;return 0;}
static int nvs_get_i16(nvs_handle_t h,const char *k,int16_t *v){(void)h;(void)k;*v=480;return legacy?0:ESP_ERR_NVS_NOT_FOUND;}
static int nvs_get_u8(nvs_handle_t h,const char *k,uint8_t *v){(void)h;(void)k;*v=2;return legacy?0:ESP_ERR_NVS_NOT_FOUND;}
static int nvs_get_u32(nvs_handle_t h,const char *k,uint32_t *v){(void)h;(void)k;*v=0xb1050000U|((uint32_t)panel_display_pack((panel_display_settings_t){60,3})<<2)|2;return legacy?0:ESP_ERR_NVS_NOT_FOUND;}
SOURCE
int main(void){
 panel_preferences_t a,b;assert(panel_preferences_get(&a));
#if defined(PANEL_USB_UNIFIED_RELEASE) && !defined(PANEL_FLOW_TRIAL)
 assert(a.blank && a.home_focus==PANEL_FOCUS_FLOW && panel_display_timeout_ms(a.display)==300000);
 assert(!panel_display_should_sleep(299999,0,a.display,true,false));
 assert(panel_display_should_sleep(300000,0,a.display,true,false));
 assert(!panel_display_should_sleep(300000,0,a.display,true,true));
 /* A saved Power/60 s record must not be mistaken for empty flash. */
 a.home_focus=PANEL_FOCUS_POWER;a.display.timeout_index=2;
 assert(panel_preferences_update(&a,PANEL_PREF_LAYOUT|PANEL_PREF_DISPLAY));
 loaded=false;assert(panel_preferences_get(&a) && a.home_focus==PANEL_FOCUS_POWER && panel_display_timeout_ms(a.display)==60000);
 assert(panel_preferences_reset());loaded=false;
 assert(panel_preferences_get(&a) && a.home_focus==PANEL_FOCUS_FLOW && panel_display_timeout_ms(a.display)==300000);
#else
 assert(a.blank && panel_display_timeout_ms(a.display)==60000);
#endif
 held=1;b.style=99;assert(!panel_preferences_try_get(&b)&&b.style==99&&held);
 held=0;assert(panel_preferences_try_get(&b)&&b.style==a.style&&!held);
 assert(a.style==2&&a.display.brightness==100&&a.blank==1&&a.timezone==480);
 assert(a.feedback.led_brightness==128&&a.feedback.beep_mode==PANEL_BEEP_HIGH);
 a.display=(panel_display_settings_t){50,4};a.style=1;
 assert(panel_preferences_update(&a,PANEL_PREF_DISPLAY));
 assert(panel_preferences_get(&b)&&b.style==1&&b.display.brightness==50);
 /* Phone's stale snapshot updates local flags without reverting appearance. */
 a=defaults;a.blank=0;a.buzzer=0;assert(panel_preferences_update(&a,PANEL_PREF_LOCAL));
 assert(panel_preferences_get(&b)&&b.style==1&&b.display.brightness==50&&b.blank==0&&!b.buzzer);
 /* Time update merges current local flags and appearance. */
 a=defaults;a.timezone=-300;assert(panel_preferences_update(&a,PANEL_PREF_TIME));
 assert(panel_preferences_get(&b)&&b.timezone==-300&&b.blank==0&&b.style==1);
 /* A stale single-parameter remote write cannot revert a new display timeout. */
 a=defaults;a.display.timeout_index=0;assert(panel_preferences_update(&a,PANEL_PREF_DISPLAY));
 a=defaults;a.alarm=0;assert(panel_preferences_update(&a,PANEL_PREF_ALARM));
 assert(panel_preferences_get(&b)&&!b.alarm&&!b.blank&&b.display.timeout_index==0&&!b.buzzer);
 a=defaults;a.style=1;a.display.brightness=50;assert(panel_preferences_update(&a,PANEL_PREF_DISPLAY));
 a=defaults;a.blank=0;assert(panel_preferences_update(&a,PANEL_PREF_BLANK));
 assert(panel_preferences_get(&b)&&!b.alarm&&!b.blank&&!b.buzzer&&b.style==1&&b.timezone==-300);
 /* Saving a different field must preserve the default of the chosen build. */
#if defined(PANEL_FLOW_TRIAL) || defined(PANEL_USB_UNIFIED_RELEASE)
 assert(!b.night && b.home_focus==PANEL_FOCUS_FLOW);
#else
 assert(!b.night && b.home_focus==PANEL_FOCUS_POWER);
#endif
 b.night=1;b.home_focus=2;
 assert(panel_preferences_update(&b,PANEL_PREF_LAYOUT));
 loaded=false;assert(panel_preferences_get(&b) && b.night && b.home_focus==2);
 b.home_focus=PANEL_FOCUS_FLOW;assert(panel_preferences_update(&b,PANEL_PREF_LAYOUT));
 assert((flash_blob[13]&0xe0)==0x80); /* Previous firmware still decodes Power. */
 loaded=false;assert(panel_preferences_get(&b) && b.night && b.home_focus==PANEL_FOCUS_FLOW);
 b.home_focus=2;assert(panel_preferences_update(&b,PANEL_PREF_LAYOUT));
 b.home_focus=PANEL_FOCUS_COUNT;assert(!panel_preferences_update(&b,PANEL_PREF_LAYOUT));
 /* A phone slider updates only the value it edited. */
 assert(!b.ha_enabled);
 b.ha_enabled=true;assert(panel_preferences_update(&b,PANEL_PREF_HA));
 loaded=false;assert(panel_preferences_get(&b) && b.ha_enabled && b.night && b.home_focus==2);
 panel_preferences_t brightness={.display.brightness=65};
 assert(panel_preferences_update(&brightness,PANEL_PREF_BRIGHTNESS));
 assert(panel_preferences_get(&b)&&b.style==1&&b.display.brightness==65&&!b.blank&&b.timezone==-300);
 panel_preferences_t language={.style=2};
 assert(panel_preferences_update(&language,PANEL_PREF_LANGUAGE));
 loaded=false;assert(panel_preferences_get(&b) && b.ha_enabled);
 assert(panel_preferences_get(&b)&&b.style==3&&b.display.brightness==65&&!b.blank && b.night && b.home_focus==2);
 a=defaults;a.style=1;a.display.brightness=50;assert(panel_preferences_update(&a,PANEL_PREF_DISPLAY));
 unsigned char before[16];memcpy(before,flash_blob,16);
 commit_fail=1;assert(!panel_preferences_reset());
 assert(!memcmp(before,flash_blob,16));assert(panel_preferences_get(&a)&&a.timezone==-300&&a.style==1);
 commit_fail=0;set_fail=1;assert(!panel_preferences_reset());set_fail=0;
 a.feedback=(panel_feedback_settings_t){0,PANEL_BEEP_LONG};a.buzzer=0;
 assert(panel_preferences_update(&a,PANEL_PREF_LED_BRIGHTNESS|PANEL_PREF_BEEP_MODE));
 loaded=false;assert(panel_preferences_get(&a)&&a.feedback.led_brightness==0&&!a.buzzer&&a.feedback.beep_mode==PANEL_BEEP_LONG);
 b=defaults;b.timezone=0;assert(panel_preferences_update(&b,PANEL_PREF_TIME));
 assert(panel_preferences_get(&a)&&a.feedback.led_brightness==0&&!a.buzzer&&a.feedback.beep_mode==PANEL_BEEP_LONG);
 assert(panel_preferences_reset());assert(panel_preferences_get(&a)&&a.style==2&&a.blank==1&&a.buzzer==1);
 int count=commits;assert(panel_preferences_reset()&&commits==count);
 assert(panel_preferences_get(&a) && !a.ha_enabled);
 loaded=false;read_fail=1;assert(!panel_preferences_get(&a)&&!panel_preferences_reset()&&commits==count);
 read_fail=0;flash_blob[2]=2;assert(!panel_preferences_reset()&&commits==count);flash_blob[2]=1;
 /* Reboot uses committed blob even when old scalar keys conflict. */
 legacy=true;loaded=false;assert(panel_preferences_get(&a)&&a.blank==1&&a.display.brightness==100);
 /* Existing v1 records have no feedback extension. Retain their backlight. */
 flash_blob[10]=80;flash_blob[12]=flash_blob[13]=flash_blob[14]=flash_blob[15]=0;loaded=false;
 assert(panel_preferences_get(&a)&&a.display.brightness==80&&a.feedback.led_brightness==128&&a.feedback.beep_mode==PANEL_BEEP_HIGH);
 /* Duration-era preferences retain their electrical volume and explicit OFF. */
 flash_blob[5]=0;flash_blob[12]=17;
 for(unsigned old_mode=1;old_mode<=3;old_mode++){
  flash_blob[13]=(unsigned char)old_mode;loaded=false;
  assert(panel_preferences_get(&a)&&!a.buzzer&&a.feedback.led_brightness==17&&a.feedback.beep_mode==PANEL_BEEP_HIGH);
 }
 a.feedback.beep_mode=PANEL_BEEP_LOW;
 assert(panel_preferences_update(&a,PANEL_PREF_BEEP_MODE));
 assert(flash_blob[13]==2&&flash_blob[14]==PANEL_BEEP_LOW&&flash_blob[15]==0xb2);
 loaded=false;assert(panel_preferences_get(&a)&&!a.buzzer&&a.feedback.beep_mode==PANEL_BEEP_LOW);
 assert(!a.night && !a.home_focus);
 a.night=1;a.home_focus=2;assert(panel_preferences_update(&a,PANEL_PREF_LAYOUT));
 loaded=false;assert(panel_preferences_get(&b) && b.night && b.home_focus==2);
 a.home_focus=PANEL_FOCUS_COUNT;assert(!panel_preferences_update(&a,PANEL_PREF_LAYOUT));
 /* Legacy OFF survives migration despite a nonzero saved screen timeout. */
 have_blob=false;loaded=false;assert(panel_preferences_get(&a)&&a.blank==0&&a.display.brightness==60);
 a.timezone=9999;assert(!panel_preferences_update(&a,PANEL_PREF_TIME));
 assert(panel_preferences_get(&b)&&b.timezone==480);
 have_blob=true;memset(flash_blob,255,16);loaded=false;
 assert(panel_preferences_get(&a)&&a.blank==0&&a.display.brightness==60);
 /* A full shared NVS partition can still be read. Save to a separate
  * namespace only on a space error and retain the entire current record. */
 assert(panel_preferences_update(&brightness,PANEL_PREF_BRIGHTNESS));
 memcpy(before,flash_blob,16);
 primary_full=true;reserve_commit_fail=true;
 panel_preferences_t appearance={.style=1,.display={65,3}};
 assert(!panel_preferences_update(&appearance,PANEL_PREF_DISPLAY));
 assert(!have_reserve&&!memcmp(before,flash_blob,16));
 assert(panel_preferences_get(&b)&&b.style==2&&b.display.brightness==65);
 reserve_commit_fail=false;
 assert(panel_preferences_update(&appearance,PANEL_PREF_DISPLAY));
 assert(have_reserve&&!memcmp(before,flash_blob,16));
 primary_full=false;loaded=false;
 assert(panel_preferences_get(&b)&&b.style==1&&b.display.brightness==65&&b.timezone==480);
 assert(panel_preferences_update(&language,PANEL_PREF_LANGUAGE));
 assert(!memcmp(before,flash_blob,16));
 loaded=false;
 assert(panel_preferences_get(&b)&&b.style==3&&b.display.brightness==65);
 assert(panel_preferences_reset());loaded=false;
 assert(panel_preferences_get(&b)&&b.style==2&&b.display.brightness==100);
 /* A namespace cannot even be created if default NVS is completely full. */
 have_reserve=false;have_blob=false;legacy=false;loaded=false;primary_open_full=true;
 assert(panel_preferences_update(&appearance,PANEL_PREF_DISPLAY));
 loaded=false;
 assert(panel_preferences_get(&b)&&b.style==1&&b.display.brightness==65);
 panel_preferences_t sleep={.blank=0};
 assert(panel_preferences_update(&sleep,PANEL_PREF_BLANK));
 assert(panel_preferences_get(&b) && !b.blank && b.display.timeout_index==3);
 sleep.blank=1;assert(panel_preferences_update(&sleep,PANEL_PREF_BLANK));
 assert(panel_preferences_get(&b) && b.blank && b.display.timeout_index==3 && b.display.brightness==65);
 assert(panel_preferences_update(&sleep,PANEL_PREF_TIMEOUT));
 assert(panel_preferences_get(&b) && !b.blank && !b.display.timeout_index);
 assert(panel_preferences_update(&sleep,PANEL_PREF_BLANK));
 loaded=false;assert(panel_preferences_get(&b) && b.blank && b.display.timeout_index==PANEL_DISPLAY_DEFAULT_TIMEOUT_INDEX);
 assert(!held);puts("PASS preferences: atomic commit/rollback, concurrent field merge, reset, reboot, legacy OFF migration and corrupt record");
}
'''.replace('SOURCE',body)
path=root/'tmp/preferences_test.c';path.write_text(test,encoding='utf-8')
exe=path.with_suffix('.exe')
for flags in ([], ['-DPANEL_USB_UNIFIED_RELEASE=1'], ['-DPANEL_USB_UNIFIED_RELEASE=1','-DPANEL_FLOW_TRIAL=1']):
    subprocess.run([sys.argv[1],*flags,'-save-temps=obj','-std=c11','-Wall','-Wextra','-Werror','-I'+str(root/'full'),'-I'+str(root/'main'),str(path),str(root/'main/panel_display_settings.c'),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
