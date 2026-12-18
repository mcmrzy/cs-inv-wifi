"""Exercise actual LVGL English labels with their real font, bounds and parent clips."""
from pathlib import Path
import subprocess
import sys

root=Path(__file__).resolve().parents[1]
native=root/'tests/native_runtime_test.py'
prefix=native.read_text(encoding='utf-8').split("path=root/'tmp/native_runtime_test.c'",1)[0]
scope={'__file__':str(native)}
exec(compile(prefix,str(native),'exec'),scope)
test=scope['test'].replace('int main(int argc,char **argv){','int native_regression_main(int argc,char **argv){')
runtime=scope["source"]
snapshot=runtime[runtime.index("static void panel_snapshot_inverter_bms_protocol("):runtime.index("\n#endif\n\nstatic void panel_snapshot(void)")]
test+='#ifdef PANEL_BMS_GATEWAY_ENABLED\n#include "panel_locale.h"\n'+snapshot+'\n#endif\n'
test+=r'''
#ifdef PANEL_BMS_GATEWAY_ENABLED
bool panel_usb_mode_save(panel_usb_mode_t mode){(void)mode;return false;}
bool panel_usb_gateway_wiring_save(unsigned wiring){(void)wiring;return false;}
#endif
#ifdef PANEL_BMS_VOLTAGE_TEST
#include "bms_voltage_bench_ui.h"
#include "bms_bench_rx.h"
static uint32_t bench_now;
static unsigned usb_requests;
void panel_bench_usb_request(bool print){usb_requests+=print?2:1;}
static bench_voltage_t lease;
unsigned panel_bench_renew(bool requested,uint16_t dv,uint32_t context){
 return bench_voltage_update(&lease,requested,dv,context,bench_now);
}
#endif
static unsigned failures,views;
static const char *test_pin="123456";
#include "panel_firmware_catalog.h"
static panel_firmware_catalog_snapshot_t catalog;
bool panel_firmware_catalog_snapshot(panel_firmware_catalog_snapshot_t *out){*out=catalog;return true;}
bool panel_firmware_catalog_refresh(void){return true;}
bool panel_firmware_catalog_select(unsigned i){(void)i;return true;}
OtaResult panel_firmware_catalog_start(void){return OTA_RESULT_OK;}
const char *ota_result_code(OtaResult result){(void)result;return "OK";}
#include "panel_firmware_ui.inc"
static void check_labels(lv_obj_t *obj){
 if(lv_obj_has_flag(obj,LV_OBJ_FLAG_HIDDEN))return;
 if(lv_obj_check_type(obj,&lv_label_class)){
  const char *s=lv_label_get_text(obj);lv_point_t needed;
  lv_label_t *actual=(lv_label_t *)obj;
  if(lv_label_get_long_mode(obj)==LV_LABEL_LONG_DOT && actual->dot_end!=UINT32_MAX){
   fprintf(stderr,"ELLIPSIS view=%u %s\n",views,s);failures++;
  }
  const lv_font_t *font=lv_obj_get_style_text_font(obj,0);
  bool wrapped=lv_label_get_long_mode(obj)==LV_LABEL_LONG_WRAP;
  int width=lv_obj_get_width(obj);
  lv_txt_get_size(&needed,s,font,lv_obj_get_style_text_letter_space(obj,0),
     lv_obj_get_style_text_line_space(obj,0),wrapped?width:LV_COORD_MAX,LV_TEXT_FLAG_NONE);
  if(*s && needed.x>width){
   fprintf(stderr,"CLIP view=%u %s need=%d width=%d\n",views,s,needed.x,width);failures++;
  }
  if(wrapped && *s){
   lv_area_t label_area,parent_area;
   lv_obj_get_coords(obj,&label_area);lv_obj_get_coords(lv_obj_get_parent(obj),&parent_area);
   if(needed.y>lv_obj_get_height(obj) || label_area.y1<parent_area.y1 || label_area.y2>parent_area.y2){
    fprintf(stderr,"WRAP CLIP view=%u %s\n",views,s);failures++;
   }
  }
 }
 for(unsigned i=0;i<lv_obj_get_child_cnt(obj);i++)check_labels(lv_obj_get_child(obj,(int)i));
}
static void local_frame(void){
 direct_ui_view_t v;
 if(firmware_ui_tick())firmware_ui_view(&v,s_ui_data.language_zh);
 else direct_ui_build(&s_ui,&s_ui_data,&v);
 const char *hints[6];direct_ui_key_hints(&s_ui,&s_ui_data,hints);
 for(unsigned i=0;i<6;i++){
  lv_point_t needed;lv_txt_get_size(&needed,hints[i],&panel_lvgl_body_font,-2,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
  unsigned width=(i+1)*320/6-i*320/6;
  if(s_ui.page!=UI_UPGRADE && s_ui.page!=UI_WIFI && s_ui.page!=UI_WEATHER && needed.x>(int)width){fprintf(stderr,"HINT CLIP %s %d\n",hints[i],needed.x);failures++;}
 }
 panel_lvgl_show_local(&s_ui,&s_ui_data,&v,NULL,test_pin,true,false);
 panel_lvgl_refresh(++live.now_ms,true);views++;check_labels(lv_scr_act());
}
static void modbus_frame(panel_ui_t *u){
 panel_view_t v;panel_ui_view(u,&live,&v);
 if(u->page==PANEL_PAGE_DIAG && u->detail>=2)panel_diagnostics_view(&v,u->detail,&live,&s_ui_data);
 v.activity_frame=u->pending?1:0;panel_lvgl_show_modbus(&v);
 panel_lvgl_refresh(++live.now_ms,true);views++;check_labels(lv_scr_act());
 if(v.setting_editor){
  const char *current_name=(v.stale_rows&2)?"Last data":v.rows[1];
  lv_area_t current=label_bounds(current_name,45),draft=label_bounds(v.rows[2],45);
  if(current.y1!=draft.y1){fprintf(stderr,"ALIGN current/draft names view=%u\n",views);failures++;}
  const char *labels[]={current_name,v.rows[2],v.values[1],v.values[2]};
  for(unsigned i=0;i<4;i++){
   if(!labels[i][0])continue;
   lv_obj_t *obj=find_label(lv_scr_act(),labels[i],i<2?58:95);
   if(!obj || lv_obj_get_style_text_font(obj,0)!=&panel_lvgl_body_font){
    fprintf(stderr,"EDITOR FONT view=%u %s\n",views,labels[i]);failures++;
   }
  }
 }
 if(v.power_action && !v.result){
  lv_obj_t *obj=find_label(lv_scr_act(),v.rows[0],56);
  if(!obj || lv_obj_get_style_text_font(obj,0)!=&panel_lvgl_body_font){
   fprintf(stderr,"POWER FONT view=%u %s\n",views,v.rows[0]);failures++;
  }
 }
}
static unsigned accent_pixels(unsigned x,unsigned y,unsigned w,unsigned h){
 unsigned n=0;for(unsigned row=y;row<y+h;row++)for(unsigned col=x;col<x+w;col++)
  n+=framebuffer[row*320+col]==lv_color_hex(0x53edc4).full;
 return n;
}
static void flow_home_test(void){
 direct_ui_data_t d={.home_focus=PANEL_FOCUS_FLOW,.clock_valid=true,.year=2026,.month=12,.day=14,
  .hour=8,.minute=0,.bluetooth_connected=true,.wifi_connected=true,.wifi_rssi_valid=true,.wifi_rssi_dbm=-50};
 direct_ui_state_t u;direct_ui_init(&u);
 panel_snapshot_t snap={.now_ms=live.now_ms,.config.profile_override=PANEL_PROFILE_6KU};
 const uint16_t inputs[][2]={{0x50,2305},{0x51,477},{0x53,1100},{0x58,2305},{0x59,2169},{0x5b,5000},
  {0x5d,769},{0x80,525},{0x81,(uint16_t)-200},{0x84,780},{0x85,1050},{0x96,3000},{0x97,1700},{0xa0,5100}};
 for(unsigned i=0;i<sizeof(inputs)/sizeof(inputs[0]);i++)assert(panel_store(&snap,inputs[i][0],inputs[i][1],snap.now_ms));
 panel_home_readings_t r;full_mb_home(&snap,NULL,&r);
 assert(r.deciamps[0]==48 && r.deciamps[1]==170 && r.deciamps[2]==-200 && r.deciamps[3]==217);
 assert(r.current_fresh==15 && r.rated_watts==6500 && r.pv_max_watts==9000);
 /* Replay the reported idle screen after the first complete 12KU identity. */
 panel_snapshot_t twelve={.now_ms=live.now_ms};
 for(unsigned i=0;i<sizeof(inputs)/sizeof(inputs[0]);i++)
  assert(panel_store(&twelve,inputs[i][0],0,twelve.now_ms));
 panel_store(&twelve,0x58,2300,twelve.now_ms);panel_store(&twelve,0x80,499,twelve.now_ms);
 panel_store(&twelve,0x81,10,twelve.now_ms);panel_store(&twelve,0x84,60,twelve.now_ms);
 panel_observe_identity(&twelve,1,0x43,twelve.now_ms);
 panel_home_readings_t home12;full_mb_home(&twelve,NULL,&home12);
 direct_ui_data_t shot=d;shot.language_zh=true;shot.day=18;shot.hour=10;shot.minute=37;
 panel_lvgl_show_home(&u,&shot,&home12);panel_lvgl_refresh(live.now_ms+=96,false);
 check_labels(lv_scr_act());assert_clean_frame(live.now_ms);
 label_bounds("12kW",90);label_bounds("15kW",130);label_bounds("12kW",155);label_bounds("6%",170);
 save_frame("flow_12ku_zh");
 for(unsigned lang=0;lang<2;lang++){
  d.language_zh=lang!=0;
  panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(live.now_ms+=96,false);
  views++;check_labels(lv_scr_act());assert_clean_frame(live.now_ms);
  assert(!find_label(lv_scr_act(),"实时",0) && !find_label(lv_scr_act(),"Live",0));
  const lv_font_t *font=lv_obj_get_style_text_font(find_label(lv_scr_act(),"1.1kW",50),0);
  lv_font_glyph_dsc_t digit,unit;
  assert(lv_font_get_glyph_dsc(font,&digit,'1',0) && lv_font_get_glyph_dsc(font,&unit,'W',0));
  assert(digit.box_h>unit.box_h);
  label_bounds("1.1kW",50);label_bounds("5.0kW",50);label_bounds("5.1kW",170);
  label_bounds("78%",170);label_bounds("4.8A",20);label_bounds("-20.0A",145);
  label_bounds(lang?"2026/12/14  08:00  周一":"2026/12/14  08:00  Mon",210);
  assert(!find_label(lv_scr_act(),lang?"2026/12/14  08:00  Mon":"2026/12/14  08:00  周一",210));
  label_bounds("6.5kW",90);label_bounds("9kW",130);label_bounds("6.5kW",155);
  assert(!find_label(lv_scr_act(),"PV1",0) && !find_label(lv_scr_act(),"76.9%",0));
  assert(framebuffer[29*320+102]==lv_color_hex(0x384850).full);
  assert(framebuffer[29*320+282]==lv_color_hex(0xb4a5ff).full);
  assert(framebuffer[159*320+282]==lv_color_hex(0x384850).full); /* 78% SOC, 16% power. */
  save_frame(lang?"flow_zh":"flow_en");
  d.theme_light=true;
  panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(live.now_ms,false);
  views++;check_labels(lv_scr_act());assert_clean_frame(live.now_ms);
  assert(framebuffer[319]==lv_color_hex(0xffffff).full);
  assert(framebuffer[40*320+1]==lv_color_hex(0x005f4c).full);
  assert(framebuffer[40*320+6]==lv_color_hex(0xd2f3e8).full);
  for(unsigned y=79;y<=209;y+=130){
   for(unsigned x=102;x<=282;x+=180)
    assert(framebuffer[y*320+x]==lv_color_hex(0x0c695b).full);
  }
  assert(framebuffer[29*320+282]==lv_color_hex(0x61479f).full);
  assert(framebuffer[159*320+102]==lv_color_hex(0x935300).full);
  save_frame(lang?"flow_zh_light":"flow_en_light");
  d.theme_light=false;
  panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(live.now_ms,false);assert_clean_frame(live.now_ms);
  assert(framebuffer[319]==lv_color_hex(0x050507).full);
 }
 unsigned before=flushed_pixels;
 panel_lvgl_refresh(live.now_ms+=160,false);
 assert(flushed_pixels>before && flushed_pixels-before<1800);
 assert_clean_frame(live.now_ms);
 /* Moving power dots must never paint over the inverter rating. */
 uint16_t centre[14][46];
 for(int y=0;y<14;y++)memcpy(centre[y],framebuffer+(159+y)*320+169,sizeof(centre[y]));
 for(int step=0;step<84;step++){
  panel_lvgl_refresh(live.now_ms+=32,false);
  for(int y=0;y<14;y++)assert(!memcmp(centre[y],framebuffer+(159+y)*320+169,sizeof(centre[y])));
 }
 assert_clean_frame(live.now_ms);
 static const char *const days[][7]={
  {"Mon","Tue","Wed","Thu","Fri","Sat","Sun"},{"周一","周二","周三","周四","周五","周六","周日"}};
 const char *hints[6];direct_ui_key_hints(&u,&d,hints);
 assert(!strcmp(hints[KEY_BACK],"--") && !strcmp(hints[KEY_LEFT],"--") && !strcmp(hints[KEY_RIGHT],"Open"));
 for(unsigned i=0;i<7;i++)for(unsigned lang=0;lang<2;lang++){
  char clock[48];d.language_zh=lang;d.day=14+i;
  snprintf(clock,sizeof(clock),"2026/12/%02u  08:00  %s",14+i,days[lang][i]);
  panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(++live.now_ms,false);
  label_bounds(clock,210);assert_clean_frame(live.now_ms);
 }
 d.day=14;
 const uint16_t detail[]={0,2,1,6};
 for(unsigned i=0;i<4;i++){
  assert(!direct_ui_key(&u,DIRECT_KEY_BACK,live.now_ms,&d).action && u.page==UI_HOME && u.selected==i);
  assert(!direct_ui_key(&u,DIRECT_KEY_LEFT,live.now_ms,&d).action && u.page==UI_HOME && u.selected==i);
  direct_ui_event_t right=direct_ui_key(&u,DIRECT_KEY_RIGHT,live.now_ms,&d);
  assert(right.action==FULL_UI_OPEN_MODBUS && right.value==detail[i] && u.page==UI_HOME);
  panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(++live.now_ms,false);assert_clean_frame(live.now_ms);
  if(i==PANEL_FLOW_BATTERY)save_frame("flow_battery");
  d.theme_light=true;
  panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(++live.now_ms,false);assert_clean_frame(live.now_ms);
  if(i==PANEL_FLOW_BATTERY)save_frame("flow_battery_light");
  d.theme_light=false;
  direct_ui_event_t e=direct_ui_key(&u,DIRECT_KEY_ENTER,live.now_ms,&d);
  assert(e.action==FULL_UI_OPEN_MODBUS && e.index==PANEL_PAGE_DETAILS && e.value==detail[i]);
  direct_ui_key(&u,DIRECT_KEY_DOWN,live.now_ms,&d);
 }
 assert(u.selected==PANEL_FLOW_STATUS);
 direct_ui_key(&u,DIRECT_KEY_RIGHT,live.now_ms,&d);assert(u.page==UI_FLOW_STATUS);
 for(unsigned lang=0;lang<2;lang++){
  direct_ui_view_t status;d.language_zh=lang;d.status_valid=true;d.status.mode=3;d.dsp_online=true;
  direct_ui_build(&u,&d,&status);
  assert(strstr(status.rows[FLOW_RUNNING],lang?"市电":"Grid"));
  panel_lvgl_show_local(&u,&d,&status,NULL,NULL,false,false);panel_lvgl_refresh(++live.now_ms,false);
  views++;check_labels(lv_scr_act());assert_clean_frame(live.now_ms);save_frame(lang?"flow_status_zh":"flow_status_en");
  d.theme_light=true;
  panel_lvgl_show_local(&u,&d,&status,NULL,NULL,false,false);panel_lvgl_refresh(++live.now_ms,false);
  views++;check_labels(lv_scr_act());assert_clean_frame(live.now_ms);save_frame(lang?"flow_status_zh_light":"flow_status_en_light");
  d.theme_light=false;
 }
 assert(direct_ui_key(&u,DIRECT_KEY_ENTER,live.now_ms,&d).index==PANEL_PAGE_ALARMS);
 direct_ui_key(&u,DIRECT_KEY_LEFT,live.now_ms,&d);assert(u.page==UI_HOME && u.selected==PANEL_FLOW_STATUS);
 direct_ui_key(&u,DIRECT_KEY_DOWN,live.now_ms,&d);
 assert(u.selected==5);panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(++live.now_ms,false);assert_clean_frame(live.now_ms);
 direct_ui_key(&u,DIRECT_KEY_ENTER,live.now_ms,&d);assert(u.page==UI_MENU);
 direct_ui_key(&u,DIRECT_KEY_BACK,live.now_ms,&d);assert(u.page==UI_HOME);
 direct_ui_key(&u,DIRECT_KEY_DOWN,live.now_ms,&d);assert(u.selected==0);
 direct_ui_key(&u,DIRECT_KEY_UP,live.now_ms,&d);assert(u.selected==5);
 assert(!direct_ui_key(&u,DIRECT_KEY_LEFT,live.now_ms,&d).action && u.selected==5 && u.page==UI_HOME);
 panel_home_readings_t wide=r;
 wide.meter[PANEL_HOME_GRID].watts=-12500;
 wide.meter[PANEL_HOME_SOLAR].watts=131070;
 wide.meter[PANEL_HOME_LOAD].watts=12000;
 wide.battery_soc=100;
 panel_lvgl_show_home(&u,&d,&wide);panel_lvgl_refresh(++live.now_ms,false);
 views++;check_labels(lv_scr_act());assert_clean_frame(live.now_ms);
 label_bounds("-12.5kW",50);label_bounds("131.1kW",170);label_bounds("12.0kW",50);label_bounds("100%",170);
 save_frame("flow_wide");
 assert(framebuffer[53*320+128]==lv_color_hex(0x56caff).full); /* Signed overload clamps at full. */
 panel_home_readings_t sweep=r;
 sweep.meter[PANEL_HOME_GRID].watts=-3250;
 sweep.meter[PANEL_HOME_SOLAR].watts=4500;
 sweep.meter[PANEL_HOME_BATTERY].watts=0;
 panel_lvgl_show_home(&u,&d,&sweep);panel_lvgl_refresh(++live.now_ms,false);assert_clean_frame(live.now_ms);
 assert(framebuffer[29*320+101]==lv_color_hex(0x56caff).full && framebuffer[29*320+102]==lv_color_hex(0x384850).full);
 assert(framebuffer[159*320+101]==lv_color_hex(0xffcb50).full && framebuffer[159*320+102]==lv_color_hex(0x384850).full);
 assert(framebuffer[182*320+255]==lv_color_hex(0x384850).full);
 sweep.pv_max_watts=sweep.rated_watts=0;
 panel_lvgl_show_home(&u,&d,&sweep);panel_lvgl_refresh(++live.now_ms,false);assert_clean_frame(live.now_ms);
 assert(framebuffer[29*320+101]==lv_color_hex(0x384850).full);
 assert(!find_label(lv_scr_act(),"6.5kW",0));label_bounds("--",155);
 wide.current_available&=~(1U<<PANEL_HOME_LOAD);wide.current_fresh=wide.current_available;
 panel_lvgl_show_home(&u,&d,&wide);panel_lvgl_refresh(++live.now_ms,false);
 label_bounds("数据不全",0);assert_clean_frame(live.now_ms);
 panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(++live.now_ms,false);
 assert(!find_label(lv_scr_act(),"数据不全",0));assert_clean_frame(live.now_ms);
 snap.now_ms+=30000;
 full_mb_home(&snap,NULL,&r);assert(!r.current_fresh);
 panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(++live.now_ms,false);
 views++;check_labels(lv_scr_act());assert_clean_frame(live.now_ms);
 label_bounds("1.1kW*",50);label_bounds("-20.0A*",145);save_frame("flow_held");
 d.theme_light=true;
 panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(++live.now_ms,false);assert_clean_frame(live.now_ms);
 save_frame("flow_held_light");
 lv_obj_t *held=find_label(lv_scr_act(),"1.1kW*",50);
 assert(held && lv_obj_get_style_text_color(held,0).full==lv_color_hex(0xffffff).full);
 d.theme_light=false;
 before=flushed_pixels;panel_lvgl_refresh(live.now_ms+=100,false);assert(flushed_pixels==before);
 d.status_valid=true;d.status.fault=1;d.clock_valid=false;
 full_mb_home(NULL,NULL,&r);
 panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(++live.now_ms,false);
 label_bounds("--A",30);label_bounds("--%",150);assert_clean_frame(live.now_ms);save_frame("flow_alarm");
 d.status.fault=0;d.bms_received=d.bms_online=true;
 d.bms.voltage_10mv=5220;d.bms.soc_percent=73;d.bms.current_10ma=-1250;
 panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(++live.now_ms,false);
 label_bounds("73%",150);label_bounds("-12.5A",150);assert_clean_frame(live.now_ms);
 u.page=UI_APPEARANCE;u.selected=7;u.time_fields[6]=0;
#if PANEL_FLOW_ONLY
 assert(PANEL_APPEARANCE_ROWS==8);
 assert(direct_ui_key(&u,DIRECT_KEY_RIGHT,live.now_ms,&d).action==UI_ACT_NONE);
 direct_ui_view_t view;direct_ui_build(&u,&d,&view);
 assert(!strcmp(view.rows[7],"Save appearance") && !view.rows[8][0]);
 assert(direct_ui_key(&u,DIRECT_KEY_ENTER,live.now_ms,&d).action==UI_ACT_APPEARANCE_SAVE);
 for(unsigned old=0;old<=PANEL_FOCUS_FLOW;old++){
  d.home_focus=old;direct_ui_init(&u);panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(++live.now_ms,false);
  assert_clean_frame(live.now_ms);label_bounds("73%",150);assert(!find_label(lv_scr_act(),"能源概览",0));
 }
 save_frame("unified_flow_only");
#else
 direct_ui_key(&u,DIRECT_KEY_RIGHT,live.now_ms,&d);assert(u.time_fields[6]==PANEL_FOCUS_FLOW);
 direct_ui_view_t view;direct_ui_build(&u,&d,&view);assert(strstr(view.rows[7],"能量流向"));
 panel_lvgl_show_local(&u,&d,&view,NULL,NULL,false,false);panel_lvgl_refresh(++live.now_ms,false);
 label_bounds("能量流向",100);save_frame("flow_setting");
 assert(direct_ui_key(&u,DIRECT_KEY_ENTER,live.now_ms,&d).action==UI_ACT_APPEARANCE_SAVE);
 direct_ui_key(&u,DIRECT_KEY_LEFT,live.now_ms,&d);assert(u.time_fields[6]==PANEL_FOCUS_POWER);
 d.home_focus=PANEL_FOCUS_POWER;direct_ui_init(&u);panel_lvgl_show_home(&u,&d,&r);panel_lvgl_refresh(++live.now_ms,false);
 assert_clean_frame(live.now_ms);label_bounds("能源概览",0);
#endif
}

int main(void){
 live.now_ms=10000;assert(panel_lvgl_init(s_strip_pixels,write_pixels,live.now_ms));
 flow_home_test();
 s_ui_data=(direct_ui_data_t){.language_zh=false,.clock_valid=true,.clock="11-05 23:59",
  .hour=23,.minute=59,.sn="MB00001122334455",.version="0.4.11-modbus-full",
  .model="PWR4KL24H1",.hardware="CS-MB-PANEL",.factory_ready=true,.factory_locked=true};
#ifdef PANEL_BMS_GATEWAY_ENABLED
 panel_ui_t gw;panel_ui_init(&gw);gw.page=PANEL_PAGE_DIAG;gw.detail=3;
 s_ui_data.bms_protocol=PANEL_BMS_CSERGY;s_ui_data.bms_received=true;
 s_ui_data.bms=(direct_bms_measurement_t){.voltage_10mv=5200,.soc_percent=78,.soh_percent=98,
    .valid_groups=BMS_PACK|BMS_ALARMS|BMS_LIMITS|BMS_CELLS,.cell_mv={3240,3255}};
 s_ui_data.bms_age_ms=320;
 for(unsigned lang=0;lang<2;lang++){
  gw.language_en=lang;
  for(unsigned i=0;i<PANEL_GW_STATUS_COUNT;i++){
   s_ui_data.gateway_management_status=i;
   s_ui_data.bms_online=i!=PANEL_GW_PACK;
   s_ui_data.bms.warning=i==PANEL_GW_FAULT;
   s_ui_data.bms.valid_groups=BMS_PACK|BMS_CELLS|(i==PANEL_GW_ALARMS?0:BMS_ALARMS)|
       (i==PANEL_GW_LIMITS?0:BMS_LIMITS);
   strcpy(s_ui_data.gateway_management,i==PANEL_GW_BOTH?"01910258C0":
         i==PANEL_GW_CHARGE?"0191000080":i==PANEL_GW_DISCHARGE?"0000025840":
         i==PANEL_GW_TX_FAILED || i==PANEL_GW_NONE || i==PANEL_GW_PACK?"":"0000000000");
   modbus_frame(&gw);
   if(i==PANEL_GW_BOTH){
    assert(find_label(lv_scr_act(),lang?"63 TX  Charge / discharge":"63 应答  允许充放电",20));
    assert(find_label(lv_scr_act(),"63  C 0191  D 0258  C0",60));
    save_frame(lang?"gateway_permission_en":"gateway_permission_zh");
   }
   if(i==PANEL_GW_TX_FAILED){
    assert(find_label(lv_scr_act(),lang?"63 TX  Failed":"63 应答  发送失败",20));
    assert(!find_label(lv_scr_act(),"63  C 0191  D 0258  C0",60));
   }
  }
 }
 panel_snapshot_t saved_live=live;
 direct_ui_data_t saved_data=s_ui_data;
 s_ui_data.usb_mode=PANEL_USB_COLLECTOR;
 s_ui_data.bms_protocol=PANEL_BMS_JBD_A14;
 s_ui_data.bms.soc_percent=29;s_ui_data.bms_online=true;
 s_ui_data.gateway_management_status=PANEL_GW_BOTH;
 strcpy(s_ui_data.gateway_management,"01910258C0");
 strcpy(s_ui_data.gateway_analog.soc_hex,"1D");
 live.config.profile_override=PANEL_PROFILE_6KU;
 panel_store(&live,0x42,2,live.now_ms);panel_store(&live,0x41,2,live.now_ms);
 live.detected_profile=PANEL_PROFILE_6KU;live.config.address=1;
 panel_store(&live,0x80,527,live.now_ms);panel_store(&live,0x81,0,live.now_ms);
 panel_store(&live,0x85,0,live.now_ms);
 panel_store(&live,0x38,1,live.now_ms);panel_store(&live,0x39,0x10,live.now_ms);
 panel_store(&live,0x48,0,live.now_ms);panel_store(&live,0x190,4,live.now_ms);
 panel_store(&live,0x8a,29,live.now_ms);
 for(unsigned lang=0;lang<2;lang++){
  gw.language_en=lang;
  panel_store(&live,0x8a,29,live.now_ms);
  panel_store(&live,0x84,29,live.now_ms);
  panel_ui_t battery_view=gw;battery_view.page=PANEL_PAGE_DETAILS;battery_view.detail=1;
  modbus_frame(&battery_view);
  assert(find_label(lv_scr_act(),"29.0 %",40));
  save_frame(lang?"soc62_en":"soc62_zh");
  modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"61 1D   8A 29   84 29",40));
  save_frame(lang?"soc60_en":"soc60_zh");
  s_ui_data.bms.jbd=(direct_jbd_trace_t){.block=2,.limits=JBD_READ_OK,.status=JBD_READ_OK,
       .demand={564,401,440,600},.state=3,.run=2};
  modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"10 E2   4 OK   1 OK",40));
  assert(find_label(lv_scr_act(),"1028 2  MOS 03  AL OK",40));
  assert(find_label(lv_scr_act(),"C 564/401   D 440/600",40));
  save_frame(lang?"jbd61_en":"jbd61_zh");
  s_ui_data.bms.jbd.block=0;
  panel_store(&live,0x350,4,live.now_ms);panel_store(&live,0x19e,20,live.now_ms);
  panel_store(&live,0x49,8,live.now_ms);modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"10 --   4 OK   1 OK",40));
  assert(find_label(lv_scr_act(),"SOC 29%   46 20%   49 0008",40));
  save_frame(lang?"jbd65_en":"jbd65_zh");
  panel_store(&live,0x350,0,live.now_ms);panel_store(&live,0x49,4,live.now_ms);
  modbus_frame(&gw);assert(find_label(lv_scr_act(),"SOC 29%   46 OFF   49 0004",40));
  panel_invalidate(&live,0x350);panel_invalidate(&live,0x49);modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"SOC 29%   46 --   49 --",40));
  s_ui_data.bms.jbd=(direct_jbd_trace_t){.block=JBD_READ_OK,.status=JBD_READ_OK,
       .demand={576,500,432,1000},.state=3,.run=0};
  s_ui_data.gateway_management_status=PANEL_GW_LIMITS;
  strcpy(s_ui_data.gateway_management,"0000000000");modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"1028 0/0  MOS 03  AL OK",40));
  assert(find_label(lv_scr_act(),lang?"63 TX  Limits unavailable":"63 应答  限值无效",20));
  s_ui_data.gateway_management_status=PANEL_GW_BOTH;
  strcpy(s_ui_data.gateway_management,"01F403E8C0");modbus_frame(&gw);
  assert(find_label(lv_scr_act(),lang?"63 TX  Charge / discharge":"63 应答  允许充放电",20));
  assert(find_label(lv_scr_act(),"63  C 01F4  D 03E8  C0",40));
#if PANEL_FLOW_ONLY
  s_ui_data.bms.jbd.range=58;
  s_ui_data.bms.jbd.version_result=JBD_READ_OK;
  memcpy(s_ui_data.bms.jbd.version,(uint16_t[]){3,10,2,0,0x24},10);
  panel_store(&live,0x19c,1000,live.now_ms);modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"FC04 58 OK  19C 100.0A",35));
  assert(find_label(lv_scr_act(),"H3 AA.2 P24",40));
  save_frame(lang?"jbd73_run_en":"jbd73_run_zh");
  s_ui_data.bms.jbd.range=0;
#endif
  s_ui_data.bms.jbd.version_result=JBD_READ_OK;
  memcpy(s_ui_data.bms.jbd.version,(uint16_t[]){0x103,1,4,8,0x14},10);
  panel_store(&live,0x19c,0,live.now_ms);modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"H103 A1.4 P14",40));
  assert(find_label(lv_scr_act(),"10 OK  1 OK  19C 0.0A",40));
  save_frame(lang?"jbd66_en":"jbd66_zh");
  s_ui_data.bms.jbd.member_addr=0x11;s_ui_data.bms.jbd.member_result=JBD_READ_OK;
  s_ui_data.bms.jbd.member_run=2;modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"ADR 11 1028 2  19C 0.0A",35));
  save_frame(lang?"jbd68_diag_en":"jbd68_diag_zh");
  s_ui_data.bms.jbd.member_result=JBD_READ_TIMEOUT;modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"ADR 11 TO  19C 0.0A",35));
  s_ui_data.bms.jbd.range=58;s_ui_data.bms.jbd.version_result=JBD_READ_TIMEOUT;
  modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"FC04 58 OK  19C 0.0A",35));
  save_frame(lang?"jbd69_en":"jbd69_zh");
  s_ui_data.bms.jbd.version_result=JBD_READ_OK;
  strcpy(s_ui_data.bms.jbd.model,"0123456789");modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"V4 0123456789",40));
  save_frame(lang?"jbd70_en":"jbd70_zh");
  s_ui_data.bms.jbd.model[0]=0;
  s_ui_data.bms.jbd.range=27;modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"FC04 27 OK  19C 0.0A",35));
  s_ui_data.bms.jbd.range=17;
  s_ui_data.bms.jbd.member_result=0;
  panel_invalidate(&live,0x19c);
  s_ui_data.bms.jbd.run_check=2;modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"1028 0/2  MOS 03  AL OK",40));
  s_ui_data.bms.jbd=(direct_jbd_trace_t){.block=JBD_READ_TIMEOUT,.limits=JBD_READ_TIMEOUT};
  s_ui_data.gateway_management_status=PANEL_GW_LIMITS;
  strcpy(s_ui_data.gateway_management,"0000000000");modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"C --/--   D --/--",40));
  assert(find_label(lv_scr_act(),"1028 --  MOS 00  AL OK",40));
  s_ui_data.bms.jbd=(direct_jbd_trace_t){.block=JBD_READ_OK,.demand={65535,65535,65535,65535},
       .state=255,.run=65535};modbus_frame(&gw);
  s_ui_data.bms.jbd=(direct_jbd_trace_t){0};
  s_ui_data.gateway_management_status=PANEL_GW_BOTH;strcpy(s_ui_data.gateway_management,"01910258C0");
  panel_store(&live,0x84,290,live.now_ms);modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"61 1D   8A 29   84 290",40));
  s_ui_data.bms_protocol=PANEL_BMS_PYLON;
  s_ui_data.bms.pylon_raw_charge=5000;s_ui_data.bms.pylon_raw_discharge=10000;
  s_ui_data.bms.pylon_raw_flags=0xc0;
  strcpy(s_ui_data.gateway_management,"01F403E8C0");
  panel_store(&live,0x19b,500,live.now_ms);panel_store(&live,0x19c,1000,live.now_ms);
  panel_store(&live,0x350,4,live.now_ms);panel_store(&live,0x49,0,live.now_ms);
  modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"RX  C 1388  D 2710  C0",40));
  assert(find_label(lv_scr_act(),"6KU  C 50.0A  D 100.0A",40));
  assert(find_label(lv_scr_act(),"63  C 01F4  D 03E8  C0",40));
  save_frame(lang?"pylon66_en":"pylon66_zh");
  strcpy(s_ui_data.bms.pylon_42.head,"2501460010960001100C");modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"42 2501460010960001100C",35));
  save_frame(lang?"pylon68_diag_en":"pylon68_diag_zh");
  s_ui_data.bms.pylon_42.head[0]=0;
  panel_store(&live,0x19b,65535,live.now_ms);panel_store(&live,0x19c,1000,live.now_ms-5001);
  modbus_frame(&gw);assert(find_label(lv_scr_act(),"6KU  C --  D --",40));
  panel_store(&live,0x19c,1000,live.now_ms);panel_store(&live,0x48,0x40,live.now_ms);
  s_ui_data.bms.valid_groups&=~BMS_LIMITS;modbus_frame(&gw);
  assert(find_label(lv_scr_act(),"6KU  C --  D --",40));
  assert(find_label(lv_scr_act(),"RX  C --  D --  --",40));
  panel_store(&live,0x48,0,live.now_ms);s_ui_data.bms.valid_groups|=BMS_LIMITS;
  s_ui_data.bms_protocol=PANEL_BMS_JBD_A14;
 }
 panel_store(&live,0x41,0,live.now_ms);modbus_frame(&gw);
 assert(find_label(lv_scr_act(),"61 1D   8A --   84 290",40));
 s_ui_data.gateway_analog.soc_hex[0]=0;panel_invalidate(&live,0x84);modbus_frame(&gw);
 assert(find_label(lv_scr_act(),"61 --   8A --   84 --",40));
 live=saved_live;s_ui_data=saved_data;
 direct_ui_init(&s_ui);s_ui.page=UI_BMS;
 s_ui_data.bms_protocol=PANEL_BMS_PYLON;s_ui_data.bms_online=true;
 for(unsigned lang=0;lang<2;lang++){
  s_ui_data.language_zh=!lang;
  s_ui_data.bms=(direct_bms_measurement_t){.address=2,.voltage_10mv=5098,.soc_percent=70,.soh_percent=98,
      .pylon_system_mv=50981,.gateway_cell_min_mv=3390,.gateway_cell_max_mv=3403,.valid_groups=BMS_PACK};
  s_ui.detail_page=0;local_frame();
  assert(find_label(lv_scr_act(),"50.981 V",35) && find_label(lv_scr_act(),"13 mV",120));
  save_frame(lang?"pylon_system_en":"pylon_system_zh");
  for(unsigned state=PYLON_WAIT;state<PYLON_OK;++state){
   s_ui_data.bms.pylon_42=(direct_pylon_trace_t){.selector=2,.status=state,.detail=0x3d,.tag=1,.count=16};
   local_frame();
   if(!lang && state==PYLON_SILENT)save_frame("pylon_no_reply_zh");
   if(!lang && state==PYLON_FORMAT)save_frame("pylon_format_zh");
  }
  s_ui_data.bms.pylon_42.status=PYLON_OK;
  const uint16_t cells[]={3397,3396,3397,3396,3397,3396,3390,3397,3402,3402,3403,3402,3402,3402,3402};
  memcpy(s_ui_data.bms.cell_mv,cells,sizeof(cells));
  s_ui_data.bms.module_mv=50981;s_ui_data.bms.valid_groups|=BMS_CELLS;
  for(unsigned page=1;page<=2;page++){
   s_ui.detail_page=page;local_frame();
   assert(find_label(lv_scr_act(),page==1?"3397 mV":"3403 mV",40));
   if(!lang)save_frame(page==1?"pylon_cells1_zh":"pylon_cells2_zh");
  }
  s_ui_data.bms=(direct_bms_measurement_t){.address=0x12,.voltage_10mv=5269,.soc_percent=29,.soh_percent=100,
      .pylon_system_mv=52690,.gateway_cell_min_mv=3290,.gateway_cell_max_mv=3296,.valid_groups=BMS_PACK,
      .pylon_42={.selector=1,.status=PYLON_RX,.detail=168,.head="2503460010960001100C"}};
  s_ui.detail_page=0;local_frame();
  assert(find_label(lv_scr_act(),"12 42/01 RX A8 25034600",20));
  s_ui_data.bms.pylon_42.partial=true;local_frame();
  assert(find_label(lv_scr_act(),"12 42/01 CUT A8 25034600",20));
#ifdef PANEL_USB_UNIFIED_RELEASE
  s_ui_data.pylon_dump="2503460010960001100CDA0CE00CDE0CDE0CDD0CDD0CDD0CDD0CDD0CDD0CDD0CDD0CDD0CDD0CDD0CDD"
                       "060BAA0BAA0BAA0BAA0BAA0BAA0000CDD2FFFF04FFFF000200CA58012110000000000000000000A1B2";
  direct_ui_key(&s_ui,DIRECT_KEY_DOWN,live.now_ms,&s_ui_data);local_frame();
  assert(s_ui.detail_page==1 && find_label(lv_scr_act(),"2503460010960001100C",30));
  direct_ui_view_t raw;direct_ui_build(&s_ui,&s_ui_data,&raw);
  char joined[181]="";
  for(unsigned n=0;n<9;n++)strcat(joined,raw.rows[n]);
  assert(!strcmp(joined,s_ui_data.pylon_dump));
  save_frame(lang?"pylon68_dump_en":"pylon68_dump_zh");
  direct_ui_key(&s_ui,DIRECT_KEY_UP,live.now_ms,&s_ui_data);
  s_ui_data.pylon_dump=NULL;
#endif
  s_ui_data.bms.pylon_42=(direct_pylon_trace_t){.selector=1,.status=PYLON_OK};
  s_ui_data.bms.valid_groups|=BMS_CELLS;s_ui_data.bms.module_mv=52690;
  memcpy(s_ui_data.bms.cell_mv,(uint16_t[]){3290,3296,3294,3294,3293,3293,3293,3293,3293,3293,3293,3293,3293,3293,3293,3293},32);
  local_frame();
  save_frame(lang?"pylon68_pack_en":"pylon68_pack_zh");
  direct_ui_key(&s_ui,DIRECT_KEY_DOWN,live.now_ms,&s_ui_data);local_frame();
  assert(s_ui.detail_page==1 && find_label(lv_scr_act(),"3290 mV",40));
  direct_ui_key(&s_ui,DIRECT_KEY_RIGHT,live.now_ms,&s_ui_data);local_frame();
  assert(s_ui.detail_page==2 && find_label(lv_scr_act(),"3293 mV",180));
  save_frame(lang?"pylon68_cells_en":"pylon68_cells_zh");
  direct_ui_key(&s_ui,DIRECT_KEY_LEFT,live.now_ms,&s_ui_data);
  direct_ui_key(&s_ui,DIRECT_KEY_UP,live.now_ms,&s_ui_data);
  assert(!s_ui.detail_page);
 }
 s_ui_data.bms=(direct_bms_measurement_t){0};
 direct_ui_init(&s_ui);s_ui.page=UI_USB_MODE;s_ui.selected=PANEL_USB_UPGRADE;
 s_ui_data.usb_mode_ready=true;
 for(unsigned lang=0;lang<2;lang++){
  s_ui_data.language_zh=!lang;
  s_ui_data.usb_mode=PANEL_USB_COLLECTOR;local_frame();
  s_ui_data.usb_mode=PANEL_USB_NATIVE;local_frame();
  save_frame(lang?"usb_rtu_en":"usb_rtu_zh");
  s_ui.confirm=true;local_frame();s_ui.confirm=false;
  s_ui_data.usb_upgrading=true;local_frame();
  s_ui_data.usb_stats=(panel_usb_upgrade_stats_t){.pc_rx=254464,.uart_tx=254464,.uart_rx=10240,.idle_seconds=899,.baud=115200,.reset_reason=11};
  s_ui_data.usb_upgrade_ready=true;local_frame();
  save_frame(lang?"usb_upgrade_en":"usb_upgrade_zh");
  s_ui.confirm=true;local_frame();s_ui.confirm=false;
  s_ui_data.usb_upgrading=s_ui_data.usb_upgrade_ready=false;
 }
 direct_ui_init(&s_ui);s_ui.page=UI_BMS_PROTOCOL;
 s_ui_data.bms_protocol=PANEL_BMS_BBJ;
 s_ui_data.bms_detection=PANEL_BMS_DETECT_MATCHED;
 s_ui_data.usb_mode=PANEL_USB_COLLECTOR;s_ui_data.usb_mode_ready=true;
 s_modbus_active=false;s_bms_settings_from_modbus=false;
 live.config.profile_override=PANEL_PROFILE_2KU;live.context_generation=42;
 panel_store(&live,0x42,3,live.now_ms);
 panel_store(&live,0x48,0x40,live.now_ms-30000);
 panel_snapshot_inverter_bms_protocol(41);
 assert(!s_ui_data.gateway_2ku);
 panel_snapshot_inverter_bms_protocol(42);
 assert(s_ui_data.gateway_2ku && !s_ui_data.gateway_loss_known);
 panel_store(&live,0x48,0x20,live.now_ms);
 panel_snapshot_inverter_bms_protocol(42);
 assert(s_ui_data.gateway_loss_known && !s_ui_data.gateway_loss);
 panel_store(&live,0x48,0x40,live.now_ms);
 panel_snapshot_inverter_bms_protocol(42);
 assert(s_ui_data.gateway_loss && !setting_queries);
 s_ui_data.gateway_pylon_queries=11;s_ui_data.gateway_pylon_replies=11;
 strcpy(s_ui_data.gateway_last_reply,"00");
 strcpy(s_ui_data.gateway_command_reply[0],"00");
 strcpy(s_ui_data.gateway_command_reply[1],"91");
 strcpy(s_ui_data.gateway_command_reply[2],"00");
 for(unsigned lang=0;lang<2;lang++){
  s_ui_data.language_zh=!lang;local_frame();
  assert(find_label(lv_scr_act(),"61:00 62:91 63:00",20));
  assert(find_label(lv_scr_act(),lang?"2KU BMS loss":"2KU BMS丢失",20));
  assert(find_label(lv_scr_act(),lang?"Yes":"是",20));
  save_frame(lang?"gateway_2ku_en":"gateway_2ku_zh");
  strcpy(s_ui_data.gateway_command_reply[1],"00");
  memcpy(s_ui_data.gateway_pad_result,"+++",3);s_ui_data.gateway_pad_baud=9600;
  local_frame();
  assert(find_label(lv_scr_act(),"61:00 62:00 63:00",20));
  assert(find_label(lv_scr_act(),"TX19 9600",20));
  assert(find_label(lv_scr_act(),"61+ 62+ 63+",20));
  save_frame(lang?"gateway_pad_en":"gateway_pad_zh");
  memset(s_ui_data.gateway_pad_result,0,3);s_ui_data.gateway_pad_baud=0;
  strcpy(s_ui_data.gateway_command_reply[1],"91");
 }
 /* From inverter settings the fourth action occupies a row. The pad
  * reading must replace counters even before a waveform is captured. */
 s_ui.parent_page=UI_CONFIG;s_ui_data.language_zh=true;
 strcpy(s_ui_data.inverter_bms_protocol,"派能 PYL");
 s_ui_data.gateway_pylon_queries=s_ui_data.gateway_pylon_replies=15;
 s_ui_data.gateway_command_reply[1][0]=s_ui_data.gateway_command_reply[2][0]=0;
 s_ui_data.gateway_pad_result[0]='?';
 local_frame();
 assert(find_label(lv_scr_act(),"61:00 62:-- 63:--",20));
 assert(find_label(lv_scr_act(),"派能 PYL",20));
 assert(find_label(lv_scr_act(),"TX19 --",20));
 assert(find_label(lv_scr_act(),"61? 62- 63-",20));
 assert(!find_label(lv_scr_act(),"收15 回15 码00",20));
 save_frame("gateway_2ku_settings_zh");
 s_ui.page=UI_APPEARANCE;s_ui.selected=7;s_ui.appearance_language=true;
 s_ui.time_fields[0]=PANEL_DISPLAY_DEFAULT_BRIGHTNESS;
 s_ui.time_fields[1]=PANEL_DISPLAY_DEFAULT_TIMEOUT_INDEX;s_ui.time_fields[2]=128;
 s_ui.time_fields[3]=PANEL_BEEP_HIGH;s_ui.time_fields[6]=PANEL_FOCUS_FLOW;
 local_frame();assert(find_label(lv_scr_act(),"300 秒",20));
#if PANEL_FLOW_ONLY
 save_frame("unified_defaults_zh");
 assert(find_label(lv_scr_act(),"保存显示设置",0) && !find_label(lv_scr_act(),"能量流向",0));
#else
 assert(find_label(lv_scr_act(),"能量流向",20));
#endif
 s_ui.page=UI_GATEWAY_WIRING;s_ui.parent_page=UI_SUBMENU;s_ui.draft=0;s_ui.selected=0;
 s_ui_data.gateway_2ku=false;
 panel_snapshot_inverter_bms_protocol(42);
 assert(s_ui_data.gateway_2ku && !setting_queries);
 s_ui_data.gateway_rx_captures=443;s_ui_data.gateway_pylon_queries=s_ui_data.gateway_pylon_replies=55;
 s_ui_data.gateway_pad_baud=9600;memcpy(s_ui_data.gateway_pad_result,"+--",3);
 s_ui_data.gateway_trace=(panel_gateway_rx_trace_t){.address=0x42,.command=0x61,
   .result=PANEL_GATEWAY_RX_OTHER_ADDRESS,.symbols=48,.shortest_low_us=140,.length=18,
   .history={0x52,0x62,0x72,0x82,0x12,0x22,0x32,0x42},.bytes="~204246610000FDA7\r"};
#ifdef PANEL_BMS_VOLTAGE_TEST
 direct_ui_init(&s_ui);
 bench_ui_boot(&s_ui);
 s_ui_data.language_zh=true;
 s_ui_data.usb_mode_ready=false;
 s_ui_data.usb_mode=PANEL_USB_COLLECTOR;
 s_ui_data.gateway_2ku=false;s_ui_data.gateway_3ku=true;
 s_ui_data.gateway_loss_known=s_ui_data.gateway_loss=true;
 panel_snapshot_t source={.config.profile_override=PANEL_PROFILE_3KU,.now_ms=1234};
 bench_ui_tick(&s_ui,&s_ui_data,&source,true,42);
 assert(s_ui.bench_wait && !s_ui.confirm && s_ui_data.bench_check.reason==BENCH_GATEWAY);
 s_ui_data.usb_mode_ready=true;
 s_ui_data.bms=(direct_bms_measurement_t){.voltage_10mv=5280,.valid_groups=BMS_PACK};
 s_ui_data.bms_age_ms=20;
 bench_ui_tick(&s_ui,&s_ui_data,&source,true,42);
 assert(s_ui.bench_wait && !s_ui.confirm && s_ui_data.bench_check.reason==BENCH_DC);
 local_frame();assert(find_label(lv_scr_act(),"自动等待",20) && find_label(lv_scr_act(),"电池端电压",20));
 save_frame("vsim_wait");
 for(unsigned lang=0;lang<2;lang++){
  s_ui_data.language_zh=!lang;
  for(unsigned n=BENCH_GATEWAY;n<=BENCH_DC;n++){
   s_ui_data.bench_check=(bench_check_t){.reason=n,.reg=n==BENCH_DC?0x80:0,.raw=528,.present=true};
   local_frame();
   s_ui_data.bench_check.stale=true;local_frame();
   s_ui_data.bench_check.present=false;s_ui_data.bench_check.stale=false;local_frame();
  }
 }
 s_ui_data.language_zh=true;
 s_ui_data.gateway_analog=(panel_gateway_61_t){.ok=8};
 panel_store(&source,0x80,264,source.now_ms);
 bench_now=135000;
 bench_ui_tick(&s_ui,&s_ui_data,&source,true,42);
 assert(!s_ui.bench_wait && s_ui.confirm && s_ui_data.bench_seconds==120);
 s_ui_data.bench_replies=3;
 for(unsigned lang=0;lang<2;lang++){
  s_ui_data.language_zh=!lang;local_frame();
  assert(find_label(lv_scr_act(),"SIM 26.4V",20) && find_label(lv_scr_act(),"120s",20));
  if(!lang)save_frame("vsim_active");
 }
 static bench_rx_ring_t history;
 panel_gateway_rx_trace_t poll={.length=20,.result=PANEL_GATEWAY_RX_UNMATCHED,.symbols=56,
   };memcpy(poll.bytes,"~20154661E00213FD2C\r",20);
 for(unsigned i=0;i<127;i++){
  poll.result=i%4?PANEL_GATEWAY_RX_UNMATCHED:PANEL_GATEWAY_RX_PYLON;
  poll.bytes[14]=i%4?'3':'2';poll.bytes[18]=i%4?'C':'D';
  bench_rx_add(&history,&poll,100*i);
 }
 bench_rx_page(&history,0,&s_ui_data.bench_rx);
 direct_ui_key(&s_ui,DIRECT_KEY_RIGHT,140,&s_ui_data);
 assert(s_ui.bench_review && s_ui.bench_last==127 && s_ui.confirm);
 s_ui_data.language_zh=true;
 local_frame();assert(find_label(lv_scr_act(),"- 20154661E00213FD2C",20));save_frame("vsim_rx");
 direct_ui_key(&s_ui,DIRECT_KEY_UP,150,&s_ui_data);assert(s_ui.bench_last==119);
 bench_rx_page(&history,s_ui.bench_last,&s_ui_data.bench_rx);
 direct_ui_key(&s_ui,DIRECT_KEY_DOWN,160,&s_ui_data);assert(s_ui.bench_last==127);
 direct_ui_key(&s_ui,DIRECT_KEY_LEFT,170,&s_ui_data);assert(s_ui.bench_usb_prompt);
 local_frame();save_frame("vsim_unplug");
 direct_ui_key(&s_ui,DIRECT_KEY_BACK,180,&s_ui_data);assert(!s_ui.bench_usb_prompt);
 direct_ui_key(&s_ui,DIRECT_KEY_BACK,190,&s_ui_data);assert(!s_ui.bench_review && s_ui.confirm);
 for(unsigned i=0;i<481;i++){
  bench_now+=250;
  bench_ui_tick(&s_ui,&s_ui_data,&source,true,42);
  assert(s_ui.confirm==(i<479));
 }
 assert(!s_ui.bench_wait && !s_ui_data.bench_seconds);
 s_ui_data.language_zh=true;
 local_frame();assert(find_label(lv_scr_act(),"REAL > SIM 26.4V",20));save_frame("vsim_real");
 direct_ui_key(&s_ui,DIRECT_KEY_ENTER,240,&s_ui_data);assert(s_ui.confirm);
 bench_ui_tick(&s_ui,&s_ui_data,&source,true,42);assert(s_ui_data.bench_seconds==120);
 direct_ui_key(&s_ui,DIRECT_KEY_ENTER,260,&s_ui_data);assert(!s_ui.confirm);
 bench_ui_tick(&s_ui,&s_ui_data,&source,true,42);assert(!s_ui_data.bench_seconds);
 panel_invalidate(&source,0x80);
 bench_ui_tick(&s_ui,&s_ui_data,&source,true,42);
 direct_ui_key(&s_ui,DIRECT_KEY_ENTER,270,&s_ui_data);
 assert(s_ui.bench_wait);
 direct_ui_key(&s_ui,DIRECT_KEY_ENTER,275,&s_ui_data);
 assert(!s_ui.bench_wait && !s_ui.confirm);
 local_frame();assert(find_label(lv_scr_act(),"REAL",20));save_frame("vsim_block");
 direct_ui_key(&s_ui,DIRECT_KEY_ENTER,277,&s_ui_data);
 assert(s_ui.bench_wait);
 direct_ui_key(&s_ui,DIRECT_KEY_BACK,280,&s_ui_data);assert(!s_ui.bench_wait && s_ui.page==UI_SUBMENU);
 direct_ui_key(&s_ui,DIRECT_KEY_ENTER,300,&s_ui_data);assert(s_ui.page==UI_GATEWAY_WIRING);
 panel_store(&source,0x80,264,source.now_ms);
 bench_ui_tick(&s_ui,&s_ui_data,&source,true,42);assert(!s_ui_data.bench_seconds);
 direct_ui_key(&s_ui,DIRECT_KEY_ENTER,320,&s_ui_data);
 bench_ui_tick(&s_ui,&s_ui_data,&source,true,42);assert(s_ui_data.bench_seconds==120);
 bench_ui_tick(&s_ui,&s_ui_data,&source,false,42);
 bench_ui_tick(&s_ui,&s_ui_data,&source,true,42);assert(!s_ui_data.bench_seconds);
 direct_ui_key(&s_ui,DIRECT_KEY_RIGHT,340,&s_ui_data);
 direct_ui_key(&s_ui,DIRECT_KEY_LEFT,350,&s_ui_data);
 direct_ui_event_t usb_event=direct_ui_key(&s_ui,DIRECT_KEY_ENTER,360,&s_ui_data);
 assert(usb_event.action==FULL_UI_BENCH_USB && !usb_event.value && !s_ui.confirm);
 panel_action(usb_event);assert(usb_requests==1);
 for(unsigned state=BENCH_USB_SWITCH;state<=BENCH_USB_ERROR;state++){
  s_ui_data.bench_rx.usb=state;
  for(unsigned lang=0;lang<2;lang++){
   s_ui_data.language_zh=!lang;
   local_frame();
   if(!lang && state==BENCH_USB_READY)save_frame("vsim_usb");
  }
 }
 s_ui_data.bench_rx.usb=BENCH_USB_READY;
 usb_event=direct_ui_key(&s_ui,DIRECT_KEY_ENTER,370,&s_ui_data);
 assert(usb_event.action==FULL_UI_BENCH_USB && usb_event.value);
 panel_action(usb_event);assert(usb_requests==3);
 assert(!failures);puts("PASS voltage bench view, key toggle and exit");return 0;
#endif
 for(unsigned lang=0;lang<2;lang++){
  s_ui_data.language_zh=!lang;local_frame();
  assert(find_label(lv_scr_act(),lang?"42/61 Other":"42/61 其他地址",20));
  assert(find_label(lv_scr_act(),"RETRY 0",20));
  assert(find_label(lv_scr_act(),"ADR 52 62 72 82 12 22 32 42",20));
  assert(find_label(lv_scr_act(),"61+ 62- 63-",20));
  save_frame(lang?"gateway_scan_en":"gateway_scan_zh");
  s_ui_data.gateway_analog=(panel_gateway_61_t){.ok=14,.unavailable=1,.last_91="AGE",.stale_ms=2350};
  local_frame();assert(find_label(lv_scr_act(),"61 OK14 91x1 2350ms",20));
  save_frame(lang?"gateway_61_en":"gateway_61_zh");
  s_ui_data.gateway_analog=(panel_gateway_61_t){.ok=99999,.unavailable=99999,.last_91="DETECT"};
  local_frame();assert(find_label(lv_scr_act(),"61 OK99999 91x99999 DETECT",20));
  s_ui_data.gateway_analog=(panel_gateway_61_t){0};
 }
 /* Replay the photographed transitions without forcing a redraw. */
 s_ui_data.language_zh=true;s_ui_data.gateway_analog=(panel_gateway_61_t){.ok=8,.unavailable=4,.last_91="EMPTY"};
 const uint8_t scan_start[]={0x22,0x32,0x42,0x52,0x62,0x72,0x02,0x12};
 memcpy(s_ui_data.gateway_trace.history,scan_start,sizeof(scan_start));
 local_frame();live.now_ms+=300;panel_lvgl_refresh(live.now_ms,false);
 unsigned peak=0,peak_bands=0;
 for(unsigned i=0;i<48;i++){
  panel_gateway_rx_trace_t *t=&s_ui_data.gateway_trace;
  t->address=(uint8_t)((((i+2)%8)<<4)|2);
  t->result=t->address==0x12?PANEL_GATEWAY_RX_PYLON:PANEL_GATEWAY_RX_OTHER_ADDRESS;
  t->bytes[3]=(uint8_t)('0'+(t->address>>4));
  unsigned sum=0;
  for(unsigned n=1;n<13;n++)sum+=t->bytes[n];
  assert(snprintf((char *)t->bytes+13,7,"%04X\r",(-sum)&65535U)==5);
  memmove(t->history,t->history+1,7);t->history[7]=t->address;
  s_ui_data.gateway_rx_captures=100+i;
  if(t->address==0x12){s_ui_data.gateway_pylon_queries++;s_ui_data.gateway_pylon_replies++;s_ui_data.gateway_analog.ok++;}
  direct_ui_view_t scan;direct_ui_build(&s_ui,&s_ui_data,&scan);
  unsigned before=flushed_pixels,submits_before=bands;
  panel_lvgl_show_local(&s_ui,&s_ui_data,&scan,NULL,test_pin,true,false);
  live.now_ms+=100;panel_lvgl_refresh(live.now_ms,false);
  if(flushed_pixels-before>peak)peak=flushed_pixels-before;
  if(bands-submits_before>peak_bands)peak_bands=bands-submits_before;
  assert_clean_frame(live.now_ms);
  if(!i)save_frame("gateway_scan_live");
 }
 printf("PASS 48 collector transitions: peak %u pixels, %u strips, incremental equals full\n",peak,peak_bands);
 live.config.profile_override=PANEL_PROFILE_3KU;
 panel_store(&live,0x42,3,live.now_ms);panel_store(&live,0x41,0,live.now_ms);
 panel_store(&live,0x48,0x40,live.now_ms);
 s_ui_data.gateway_trace=(panel_gateway_rx_trace_t){.address=0x15,.command=0x61,.symbols=60,
   .length=20,.result=PANEL_GATEWAY_RX_PYLON,.history={[6]=0x12,[7]=0x15}};
 s_ui_data.gateway_analog.last_91="INIT";
 memcpy(s_ui_data.gateway_trace.bytes,"~20154661E00212FD2D\r",20);
 panel_snapshot_inverter_bms_protocol(42);local_frame();
 assert(!s_ui_data.gateway_2ku && s_ui_data.gateway_3ku);
 assert(find_label(lv_scr_act(),"15/61 本机",20) && find_label(lv_scr_act(),"61 OK14 91x4 INIT",20));
 assert(find_label(lv_scr_act(),"61+ 62- 63-",20));
 save_frame("gateway_3ku_scan");
 s_ui.page=UI_BMS_PROTOCOL;s_ui.parent_page=UI_HOME;s_ui.selected=0;
 s_ui_data.inverter_bms_protocol[0]=0;s_ui_data.bms_online=true;s_ui_data.bms_age_ms=100;
 s_ui_data.bms_gateway_state=PANEL_BMS_GATEWAY_READY;
 panel_snapshot_inverter_bms_protocol(42);local_frame();
 save_frame("gateway_3ku_loss");
 for(unsigned lang=0;lang<2;lang++){
  s_ui_data.language_zh=!lang;
  for(unsigned state=0;state<=PANEL_BMS_GATEWAY_UNCONFIRMED;state++){
   s_ui_data.bms_gateway_state=state;local_frame();
   assert(find_label(lv_scr_act(),lang?"BMS LOSS":"逆变器BMS丢失",20));
  }
 }
 s_ui_data.bms_gateway_state=PANEL_BMS_GATEWAY_READY;
 s_ui_data.language_zh=true;local_frame();
 assert(find_label(lv_scr_act(),"逆变器BMS丢失",20) && find_label(lv_scr_act(),"已设置 / BMS离线",20));
 panel_store(&live,0x41,2,live.now_ms);panel_store(&live,0x48,0,live.now_ms);
 panel_snapshot_inverter_bms_protocol(42);local_frame();
 assert(find_label(lv_scr_act(),"已设置 / BMS在线",20) && !s_ui_data.gateway_loss);
 const panel_profile_t all_models[]={PANEL_PROFILE_2KU,PANEL_PROFILE_6KU,PANEL_PROFILE_6KU_PARALLEL,PANEL_PROFILE_12KU,PANEL_PROFILE_5KU,PANEL_PROFILE_4KL};
 for(unsigned n=0;n<sizeof(all_models)/sizeof(*all_models);n++){
  live.config.profile_override=n<4?all_models[n]:PANEL_PROFILE_UNKNOWN;
  live.detected_profile=live.auto_profile=all_models[n];
  panel_store(&live,0x38,1,live.now_ms);panel_store(&live,0x39,n==4?0x20:0x70,live.now_ms);
  for(unsigned lang=0;lang<2;lang++){
   s_ui_data.language_zh=!lang;
   panel_store(&live,0x41,0,live.now_ms);panel_store(&live,0x48,0x40,live.now_ms);
   panel_snapshot_inverter_bms_protocol(42);local_frame();
   assert(s_ui_data.gateway_loss_known && s_ui_data.gateway_loss);
   assert(find_label(lv_scr_act(),n?(lang?"Configured / Offline":"已设置 / BMS离线"):
                                        (lang?"Yes / Offline":"是 / BMS离线"),20));
   if(n==1)save_frame(lang?"gateway_6ku_loss_en":"gateway_6ku_loss_zh");
   panel_store(&live,0x41,2,live.now_ms);panel_store(&live,0x48,0,live.now_ms);
   panel_snapshot_inverter_bms_protocol(42);local_frame();
   assert(!s_ui_data.gateway_loss && find_label(lv_scr_act(),n?(lang?"Configured / Online":"已设置 / BMS在线"):
                                                                (lang?"No / Online":"否 / BMS在线"),20));
  }
 }
 panel_snapshot_inverter_bms_protocol(43);
 assert(!s_ui_data.gateway_loss_known && !s_ui_data.gateway_3ku && !s_ui_data.gateway_inverter_bms);
#ifdef PANEL_USB_UNIFIED_RELEASE
 for(unsigned lang=0;lang<2;lang++){
  s_ui_data.language_zh=!lang;s_ui.page=UI_SUBMENU;s_ui.menu_selected=4;s_ui.selected=9;local_frame();
  s_ui.page=UI_HA;s_ui.draft=1;s_ui_data.ha_enabled=true;s_ui_data.ha_ipv4=0xc0a80164;
  s_ui.message[0]=0;local_frame();save_frame(lang?"ha_udp_en":"ha_udp_zh");
  s_ui.draft=0;local_frame();
  s_ui_data.ha_ipv4=0;s_ui_data.ha_enabled=false;local_frame();
 }
#endif
 assert(!failures);
 printf("PASS gateway layout: %u bilingual management and all seven inverter status views\n",views);
 return 0;
#endif
 direct_ui_init(&s_ui);local_frame();
 panel_snapshot_t partial={.now_ms=live.now_ms};
 panel_store(&partial,0x53,1385,live.now_ms);
 panel_store(&partial,0xa0,4200,live.now_ms-30000);
 panel_home_readings_t home;full_mb_home(&partial,NULL,&home);
 panel_lvgl_show_home(&s_ui,&s_ui_data,&home);panel_lvgl_refresh(live.now_ms,true);
 views++;check_labels(lv_scr_act());
 panel_home_readings_t different={0};
 const int32_t watts[]={-65400,3210,510,230};
 const char *power_values[]={"-65.4kW","3210W","510W","230W"};
 for(unsigned i=0;i<PANEL_HOME_COUNT;i++){
  different.meter[i]=(panel_home_meter_t){watts[i],2300,
       PANEL_HOME_POWER|PANEL_HOME_VOLTAGE,PANEL_HOME_POWER|PANEL_HOME_VOLTAGE};
 }
 panel_lvgl_show_home(&s_ui,&s_ui_data,&different);panel_lvgl_refresh(++live.now_ms,true);
 views++;check_labels(lv_scr_act());
 const lv_font_t *power_font=NULL;
 for(unsigned i=0;i<PANEL_HOME_COUNT;i++){
  lv_obj_t *obj=find_label(lv_scr_act(),power_values[i],35);
  assert(obj);
  const lv_font_t *font=lv_obj_get_style_text_font(obj,0);
  if(i)assert(font==power_font);else power_font=font;
 }
 different.meter[PANEL_HOME_GRID].watts=-1200;
 panel_lvgl_show_home(&s_ui,&s_ui_data,&different);panel_lvgl_refresh(++live.now_ms,true);
 views++;check_labels(lv_scr_act());
 lv_obj_t *solar=find_label(lv_scr_act(),"3210W",35);
 assert(solar && lv_obj_get_style_text_font(solar,0)==power_font);
 different.meter[PANEL_HOME_SOLAR].watts=131070;
 different.meter[PANEL_HOME_SOLAR].fresh=0;
 panel_lvgl_show_home(&s_ui,&s_ui_data,&different);panel_lvgl_refresh(++live.now_ms,true);
 views++;check_labels(lv_scr_act());
 solar=find_label(lv_scr_act(),"131.1kW*",35);
 assert(solar && lv_obj_get_style_text_font(solar,0)==power_font);
 save_frame("english_stable_home");
 direct_ui_event_t event=direct_ui_key(&s_ui,DIRECT_KEY_BACK,live.now_ms,&s_ui_data);
 assert(s_ui.page==UI_WEATHER && event.action==UI_ACT_NONE && s_ui.detail_page==0);
 direct_ui_key(&s_ui,DIRECT_KEY_BACK,live.now_ms,&s_ui_data);assert(s_ui.page==UI_HOME);
 assert(accent_pixels(298,4,15,20)==0);
 s_ui_data.dsp_online=true;s_ui_data.wifi_connected=true;s_ui_data.wifi_rssi_valid=true;s_ui_data.wifi_rssi_dbm=-50;local_frame();
 assert(accent_pixels(270,4,23,20)>15);
 for(unsigned y=5;y<23;y++)for(unsigned x=0;x<11;x++)
  assert(framebuffer[y*320+270+x]==framebuffer[y*320+291-x]);
 s_ui_data.bluetooth_connected=true;local_frame();assert(accent_pixels(298,4,15,20)>35);save_frame("english_home_wireless");
 s_ui_data.bluetooth_connected=false;
 direct_ui_view_t changed;direct_ui_build(&s_ui,&s_ui_data,&changed);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&changed,NULL,NULL,true,false);panel_lvgl_refresh(++live.now_ms,false);
 assert(accent_pixels(298,4,15,20)==0);assert_clean_frame(live.now_ms);
 s_ui_data.dsp_online=false;s_ui_data.dsp_display_held=true;local_frame();
 for(unsigned menu=0;menu<5;menu++){s_ui.page=UI_MENU;s_ui.selected=menu;local_frame();}
 for(unsigned menu=4;menu<6;menu++)for(unsigned i=0;i<direct_ui_submenu_count(menu);i++){
  s_ui.page=UI_SUBMENU;s_ui.menu_selected=menu;s_ui.selected=i;local_frame();
 }
 static const direct_ui_page_t pages[]={UI_APPEARANCE,UI_HELP,UI_PHONE_SETUP,UI_TIME,UI_UPGRADE};
 for(unsigned i=0;i<sizeof(pages)/sizeof(*pages);i++){
  s_ui.page=pages[i];s_ui.detail_page=0;s_ui.selected=0;local_frame();
 }
 direct_ui_view_t footer_view={.selected=-1};
 s_ui.page=UI_WIFI;
 const char *caption="Connection failed. Try again.";
 snprintf(s_ui.message,sizeof(s_ui.message),"%s",caption);
 footer_view.key_labels[KEY_BACK]=KEY_RETURN;
 footer_view.key_labels[KEY_RIGHT]=KEY_SCAN;
 footer_view.key_labels[KEY_ENTER]=KEY_LINK;
 panel_lvgl_show_local(&s_ui,&s_ui_data,&footer_view,NULL,NULL,false,false);
 panel_lvgl_refresh(++live.now_ms,true);
 lv_obj_t *footer_obj=find_label(lv_scr_act(),caption,198);
 assert(footer_obj&&lv_label_get_long_mode(footer_obj)==LV_LABEL_LONG_CLIP);
 assert(lv_obj_get_style_text_align(footer_obj,0)==LV_TEXT_ALIGN_CENTER);
 assert(accent_pixels(268,220,51,20)>20);
 memset(footer_view.key_labels,0,sizeof(footer_view.key_labels));
 panel_lvgl_show_local(&s_ui,&s_ui_data,&footer_view,NULL,NULL,false,false);
 panel_lvgl_refresh(++live.now_ms,false);
 assert(accent_pixels(268,220,51,20)==0);
 s_ui.message[0]=0;
 check_labels(lv_scr_act());
 s_ui.page=UI_PHONE_SETUP;test_pin="";local_frame();s_ui_data.sn="";local_frame();
 test_pin="123456";s_ui_data.sn="MB00001122334455";
 s_ui.page=UI_UPGRADE;
 for(unsigned state=OTA_STATE_IDLE;state<=OTA_STATE_ROLLED_BACK;state++){
  s_ui_data.ota.state=state;
  s_ui_data.ota_busy=(state>=OTA_STATE_ACCEPTED && state<=OTA_STATE_CANCELLING) || state==OTA_STATE_REBOOTING;
  snprintf(s_ui_data.ota.version,sizeof(s_ui_data.ota.version),"0.4.11-modbus-full");
  snprintf(s_ui_data.ota.error_code,sizeof(s_ui_data.ota.error_code),"CHECKSUM_MISMATCH");local_frame();
 }
 s_ui_data.ota=(OtaSnapshot){.state=OTA_STATE_RECEIVING,.source=OTA_SOURCE_LOCAL,.target=OTA_TARGET_ESP,
  .progress=63,.received=900000,.total=1464000,.version="0.5.9-modbus-full"};
 s_ui_data.ota_busy=true;local_frame();
 lv_obj_t *percent=find_label(lv_scr_act(),"63%",45);
 assert(percent && lv_obj_get_style_text_font(percent,0)!=&panel_lvgl_body_font);
 assert(sprite_colors(26,113,268,10)>=2);
 assert(find_label(lv_scr_act(),"Keep device powered on",190));
 save_frame("lvgl_upgrade_progress_en");
 s_ui.confirm=true;local_frame();
 assert(find_label(lv_scr_act(),"Stop this firmware transfer?",45));
 assert(find_label(lv_scr_act(),"Keep device powered on",190));
 save_frame("lvgl_upgrade_confirm_en");
 s_ui.confirm=false;s_ui_data.ota.progress=255;s_ui_data.ota.state=OTA_STATE_INSTALLING;
 s_ui_data.language_zh=true;s_ui_data.theme_light=true;local_frame();
 assert(find_label(lv_scr_act(),"100%",45));
 save_frame("lvgl_upgrade_installing_zh");
 s_ui_data.ota.progress=0;s_ui_data.ota.received=0;
 direct_ui_view_t update_view;direct_ui_build(&s_ui,&s_ui_data,&update_view);
 panel_lvgl_show_local(&s_ui,&s_ui_data,&update_view,NULL,NULL,false,false);
 panel_lvgl_refresh(++live.now_ms,false);assert_clean_frame(live.now_ms);
 assert(find_label(lv_scr_act(),"0%",45) && sprite_colors(26,113,268,10)==1);
 s_ui_data.ota.target=OTA_TARGET_DSP;s_ui_data.ota.total=246072;
 strcpy(s_ui_data.ota.stage,"transferring");s_ui_data.ota.progress=20;
 local_frame();assert(find_label(lv_scr_act(),"0 / 246072 B",120));
 s_ui_data.ota.received=248;local_frame();
 assert(find_label(lv_scr_act(),"248 / 246072 B",120));
 s_ui_data.ota.progress=60;s_ui_data.ota.received=123256;local_frame();
 assert(find_label(lv_scr_act(),"123256 / 246072 B",120));
 save_frame("lvgl_cvte_transfer_zh");
 s_ui_data.ota.target=OTA_TARGET_ESP;s_ui_data.ota.stage[0]=0;
 s_ui_data.ota_busy=false;
 s_ui_data.version="0.5.8-modbus-full";s_ui_data.ota.state=OTA_STATE_SUCCEEDED;
 catalog=(panel_firmware_catalog_snapshot_t){.state=PANEL_CATALOG_READY,.total=3,.index=1,.file_size=1600000,
  .version="0.5.9-modbus-full",.changelog="修复断联恢复提示，改进英文显示，完善天气和升级列表。"};
 local_frame();
 assert(find_label(lv_scr_act(),"0.5.9-modbus-full",85));
 assert(find_label(lv_scr_act(),"升级成功",190));
 assert(!find_label(lv_scr_act(),"0%",0));
 save_frame("lvgl_upgrade_catalog_zh");
 s_ui_data.language_zh=false;s_ui_data.theme_light=false;
 strcpy(catalog.changelog,"Improve recovery after loss of cloud connection and update firmware status messaging.");
 local_frame();save_frame("lvgl_upgrade_catalog_en");
 catalog.state=PANEL_CATALOG_OFFLINE;s_ui_data.ota.state=OTA_STATE_FAILED;
 strcpy(s_ui_data.ota.error_code,"CHECKSUM_MISMATCH");local_frame();
 assert(find_label(lv_scr_act(),"Connect to cloud first",45));
 save_frame("lvgl_upgrade_offline_en");
 firmware_ui_key(DIRECT_KEY_BACK);assert(s_ui.page==UI_SUBMENU);
 s_ui_data.bms_received=true;s_ui_data.bms_online=true;s_ui_data.bms.percent_divisor=10;
 s_ui_data.bms.soc_percent=785;s_ui_data.bms.soh_percent=998;s_ui_data.bms.voltage_10mv=5245;
 s_ui_data.bms.current_10ma=-105;for(unsigned i=0;i<16;i++)s_ui_data.bms.cell_mv[i]=3200+i;
 s_ui.page=UI_BMS;for(unsigned i=0;i<3;i++){s_ui.detail_page=i;local_frame();}
 s_ui.detail_page=0;s_ui_data.bms_online=false;local_frame();
 s_ui_data.inverter_battery=(direct_inverter_battery_t){.online=true,.valid=63,.values={524,(uint16_t)-123,78,251,0,0}};local_frame();
 panel_ui_t u;panel_ui_init(&u);u.language_en=true;
 live.config=(panel_config_t){.address=1,.baud=9600,.parity=0,.profile_override=PANEL_PROFILE_6KU};
 for(unsigned i=0;i<panel_setting_count();i++){
  u.page=PANEL_PAGE_SETTINGS;u.selected=i;
  for(unsigned group=0;group<PANEL_SETTING_GROUPS;group++)
   if(panel_setting_group_index(group,panel_setting_group_position(group,i))==i){u.setting_group=group;break;}
  modbus_frame(&u);
  u.editing=true;u.draft=12345;modbus_frame(&u);
  if(panel_setting(i)->address==0x4102){
   for(unsigned value=0;value<=3;value++){u.draft=value;modbus_frame(&u);}
  }
  u.editing=false;
  u.have_result=true;u.result_address=panel_setting(i)->address;u.result_value=12345;
  u.result_profile=PANEL_PROFILE_6KU;u.last_result=PANEL_WRITE_UNCERTAIN;modbus_frame(&u);u.have_result=false;
 }
 for(unsigned reg=0;reg<PANEL_REG_COUNT;reg++)panel_store(&live,reg,1,live.now_ms);
 panel_store(&live,0x42,3,live.now_ms);
 for(unsigned page=0;page<=PANEL_PAGE_DETAIL_GROUPS;page++){
  panel_ui_init(&u);u.language_en=true;u.page=page;
  unsigned steps=page==PANEL_PAGE_DETAILS?PANEL_DETAIL_PAGES:page==PANEL_PAGE_ALARMS?6:page==PANEL_PAGE_DIAG?PANEL_DIAG_PAGES:1;
  for(unsigned i=0;i<steps;i++){u.detail=i;u.selected=i;modbus_frame(&u);}
 }
 panel_ui_init(&u);u.language_en=true;u.page=PANEL_PAGE_DETAIL_GROUPS;u.selected=PANEL_DETAIL_PAGES-1;
 modbus_frame(&u);save_frame("lvgl_detail_groups_en");
 panel_ui_init(&u);u.language_en=true;u.page=PANEL_PAGE_POWER;
 for(unsigned action=0;action<3;action++){
  u.selected=action;u.draft=(action+1)%3;u.review=true;u.pending=false;modbus_frame(&u);
  if(action==2)save_frame("lvgl_power_review_en");
  u.review=false;u.pending=true;u.pending_type=PANEL_CMD_WRITE;
  u.result_address=0x4123;u.result_value=u.draft;modbus_frame(&u);
  u.pending=false;u.have_result=true;
  u.last_result=PANEL_WRITE_CONFIRMED;modbus_frame(&u);
  u.last_result=PANEL_WRITE_UNCERTAIN;modbus_frame(&u);
  u.have_result=false;
 }
 panel_ui_init(&u);u.language_en=true;u.page=PANEL_PAGE_DETAILS;
 live.now_ms+=PANEL_FRESH_MS+1;
 modbus_frame(&u);
 /* Capture the live priority editor with a long English option and a short one. */
 panel_store(&live,0x42,3,live.now_ms);
 panel_store(&live,0x142,2,live.now_ms);
 panel_ui_init(&u);u.language_en=true;u.page=PANEL_PAGE_SETTINGS;u.editing=true;u.draft=3;
 for(unsigned i=0;i<panel_setting_count();i++)
  if(panel_setting(i)->address==0x4102)u.selected=i;
 modbus_frame(&u);save_frame("english_uniform_priority_editor");
 panel_store(&live,0x140,1,live.now_ms);
 panel_store(&live,0x143,2,live.now_ms);
 panel_store(&live,0x150,3,live.now_ms);
 panel_store(&live,0x141,0,live.now_ms);
 panel_store(&live,0x351,2,live.now_ms);
 panel_ui_init(&u);u.language_en=true;u.page=PANEL_PAGE_DETAILS;u.detail=7;
 modbus_frame(&u);save_frame("english_uniform_modes");
 lv_obj_t *mode_caption=find_label(lv_scr_act(),"Input range",45);
 lv_obj_t *mode_value=find_label(lv_scr_act(),"Computer (UPS)",50);
 assert(mode_caption && mode_value);
 assert(lv_obj_get_style_text_font(mode_caption,0)==&panel_lvgl_body_font);
 assert(lv_obj_get_style_text_font(mode_value,0)==&panel_lvgl_body_font);
 panel_view_t comparison={.selected=-1,.language_en=true,.setting_editor=true,
  .title="Output priority",.rows={[1]="Current value",[2]="Proposed value"},
  .values={[1]="MKS",[2]="Solar, battery, then utility"}};
 panel_lvgl_show_modbus(&comparison);panel_lvgl_refresh(++live.now_ms,true);
 lv_obj_t *option=find_label(lv_scr_act(),comparison.values[2],95);
 assert(option && lv_label_get_long_mode(option)==LV_LABEL_LONG_WRAP);
 assert(lv_obj_get_style_text_letter_space(option,0)==0);
 assert(lv_obj_get_height(option)>lv_font_get_line_height(&panel_lvgl_body_font));
 views++;check_labels(lv_scr_act());

 const uint32_t measured_at=live.now_ms;
 panel_store(&live,0x42,3,measured_at);panel_store(&live,0x53,920,measured_at);
 panel_ui_init(&u);u.language_en=true;u.page=PANEL_PAGE_DETAILS;
 modbus_frame(&u);
 lv_obj_t *hero=find_label(lv_scr_act(),"920 W",50);
 assert(hero);
 const lv_font_t *hero_font=lv_obj_get_style_text_font(hero,0);
 assert(hero_font!=&panel_lvgl_body_font);
 assert(lv_label_get_long_mode(hero)==LV_LABEL_LONG_CLIP);
 live.now_ms+=PANEL_FRESH_MS+1;
 modbus_frame(&u);
 hero=find_label(lv_scr_act(),"920 W",50);
 assert(hero && lv_obj_get_style_text_font(hero,0)==hero_font);
 live.now_ms=measured_at+30000;
 modbus_frame(&u);
 hero=find_label(lv_scr_act(),"920 W*",50);
 assert(hero && lv_obj_get_style_text_font(hero,0)==hero_font);
 save_frame("english_stable_dashboard");
 assert(!failures);
 printf("PASS English layout: %u actual LVGL local and parameter views fit their text bounds\n",views);
}
'''
path=root/'tmp/english_layout_test.c';path.write_text(test,encoding='utf-8')
shared=root.parent/'esp32_direct/main/direct'
lvgl=root/'components/lvgl__lvgl';conf=root/'full/lv_conf.h'
obj_dir=root/'tmp'/('lvgl_host' if sys.platform=='win32' else f'lvgl_host_{sys.platform}')
objects=sorted(p for p in obj_dir.glob('*.o') if not p.name.endswith('qrcodegen.c.o'))
assert objects,'Run native_runtime_test.py first to prepare LVGL host objects'
exe=path.with_suffix('.exe')
for flags in ([], ['-DPANEL_FULL_DIRECT=1','-DPANEL_BMS_GATEWAY_ENABLED=1','-DPANEL_USB_UNIFIED_RELEASE=1'],
              ['-DPANEL_FULL_DIRECT=1','-DPANEL_BMS_GATEWAY_ENABLED=1','-DPANEL_BMS_VOLTAGE_TEST=1']):
    subprocess.run([sys.argv[1],*flags,'-std=c11','-Wall','-Wextra','-Werror','-Wno-misleading-indentation',
     '-I'+str(lvgl),'-DPANEL_LVGL_HOST_TEST=1','-DLV_CONF_PATH='+conf.as_posix(),
     '-I'+str(shared.parent/'onboarding'),'-I'+str(root.parent/'esp32_direct/components/qrcodegen'),
     '-I'+str(root/'main'),'-I'+str(root/'full'),'-I'+str(shared),'-I'+str(shared.parent/'ota'),
     '-I'+str(shared.parent/'telemetry'),str(path),str(root/'main/panel_ui.c'),str(root/'main/panel_locale.c'),
     str(root/'main/panel_model.c'),str(root/'main/panel_catalog.c'),str(root/'full/full_modbus_map.c'),str(shared/'direct_gfx.c'),
     str(root/'main/panel_fonts.c'),str(root/'main/panel_display_settings.c'),str(root/'full/direct_ui.c'),
     str(root/'full/panel_lvgl.c'),str(root/'full/panel_home_art.c'),str(root/'full/direct_ui_locale.c'),
     str(shared/'direct_home.c'),str(shared.parent/'onboarding/onboarding_qr.c'),
     str(root.parent/'esp32_direct/components/qrcodegen/qrcodegen.c'),*map(str,objects),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],cwd=root,check=True)
