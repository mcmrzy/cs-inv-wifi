/* CS-MB-PANEL owns only its local UI. Inverter pages are panel_ui/catalog. */
#include "full_ui_bridge.h"
#include "full_write_result.h"
#include "direct_ui.h"
#include "panel_display_settings.h"
#include "panel_catalog.h"
#include "direct_key_codec.h"
#include <stdio.h>
#include <string.h>

static panel_display_settings_t appearance_display(const direct_ui_state_t *u){
 panel_display_settings_t value={(uint8_t)u->time_fields[0],(uint8_t)u->time_fields[1]};
 return panel_display_valid(value)?value:panel_display_preferences();
}
static const char *const menus[] = {"Running parameters", "Inverter settings", "Power control", "Faults / warnings", "Auxiliary settings", "Service"};
static const char *const sub4[]={"Appearance","Time set","Device information","Phone connection","Firmware upgrade","Wi-Fi setup","Panel BMS protocol",
#ifdef PANEL_BMS_GATEWAY_ENABLED
 "USB port mode","Collector UART wiring",
#endif
#ifdef PANEL_USB_UNIFIED_RELEASE
 "Home Assistant",
#endif
 "Auto return home","Communication diagnostics",
};
static const char *const sub5[]={"Advanced inverter settings","Communication settings","Communication diagnostics","Screen test","Restart controller","Reset local UI settings","LCD reset"};
static const char *const *const submenus[]={NULL,NULL,NULL,NULL,sub4,sub5};
static const uint8_t subcounts[]={0,0,0,0,sizeof(sub4)/sizeof(*sub4),sizeof(sub5)/sizeof(*sub5)};
enum { BMS_CONNECTION_ITEMS = 3, AUX_DIAGNOSTICS_INDEX = sizeof(sub4)/sizeof(*sub4)-1 };
static unsigned bms_connection_items(const direct_ui_state_t *u)
{
#ifdef PANEL_BMS_GATEWAY_ENABLED
 return BMS_CONNECTION_ITEMS+(u->parent_page==UI_CONFIG);
#else
 (void)u;
 return BMS_CONNECTION_ITEMS;
#endif
}
#ifdef PANEL_BMS_GATEWAY_ENABLED
static const char *const usb_modes[PANEL_USB_CHOICES][2]={
 {"USB Modbus RTU","USB Modbus 直连"}, {"Pylon gateway","派能网关"},
 {"Auto at startup","上电自动选择"}, {"Modbus read only","Modbus 只读"},
 {"USB factory","USB 调试模式"}, {"Inverter upgrade","逆变器升级"},
};
#endif
unsigned direct_ui_submenu_count(unsigned menu){return menu<6?subcounts[menu]:0;}
const char *direct_ui_submenu_name(unsigned menu,unsigned position){return position<direct_ui_submenu_count(menu)?submenus[menu][position]:NULL;}
unsigned direct_ui_menu_count(void){return 5;}
const char *direct_ui_menu_name(unsigned i){return i<6?menus[i]:NULL;}
/* Kept as ABI stubs for the shared display signature. No legacy parameters exist. */
const char *direct_ui_param_name(unsigned i){(void)i;return "Unsupported";}
unsigned direct_ui_group_count(unsigned group){(void)group;return 0;}
int direct_ui_group_param(unsigned group,unsigned position){(void)group;(void)position;return -1;}
bool direct_ui_value_allowed(unsigned index,uint16_t value){(void)index;(void)value;return false;}
void direct_ui_config_value(unsigned index,uint16_t value,char *out,size_t size){
 (void)index;(void)value;if(out && size)snprintf(out,size,"--");
}
static void note(direct_ui_state_t *u,const char *message){snprintf(u->message,sizeof(u->message),"%s",message);u->dirty=true;}
void direct_ui_init(direct_ui_state_t *u){if(u){memset(u,0,sizeof(*u));u->dirty=true;}}
bool direct_ui_has_alarm(const direct_ui_data_t *d){
 return d && ((d->status_valid && (d->status.fault || d->status.warning[0] || d->status.warning[1] || d->status.warning[2])) ||
  (d->dsp_online && (d->run.FaultValue || d->run.Warning || d->run.BmsWarning)) ||
  (d->bms_online && (d->bms.warning || d->bms.protection)));
}
void direct_ui_write_result(direct_ui_state_t *u,int result){
 if(!u || !u->pending || result==1)return;
 u->pending=false;u->editing=false;
 note(u,result==FULL_WRITE_PROTOCOL_ACCEPTED?"Accepted by inverter":
  result==FULL_WRITE_UNCONFIRMED || result==2 || result==UI_WRITE_SUBMIT_FAILED?"Result unconfirmed":
  result==0?"Local settings saved":result==UI_WRITE_SAVE_FAILED?"Save failed / retry":"Save rejected");
}
static unsigned wrap(unsigned n,int delta,unsigned count){return count?(unsigned)((int)n+delta+(int)count)%count:0;}
static void return_settings(direct_ui_state_t *u){
 u->page=u->parent_page==UI_SUBMENU?UI_SUBMENU:UI_MENU;
 u->selected=u->page==UI_SUBMENU?u->submenu_selected:u->menu_selected;
 u->editing=false;u->confirm=false;
}
static uint8_t page_step(unsigned selected,int delta,unsigned count,unsigned rows){
 unsigned page=wrap(selected/rows,delta,(count+rows-1)/rows),next=page*rows+selected%rows;
 return (uint8_t)(next<count?next:count-1);
}
static bool ota_cancellable(const direct_ui_data_t *d){
 return d->ota_busy && (d->ota.state==OTA_STATE_ACCEPTED || d->ota.state==OTA_STATE_DOWNLOADING || d->ota.state==OTA_STATE_RECEIVING);
}
static bool local_page(direct_ui_page_t p){
 return p==UI_HOME || p==UI_FLOW_STATUS || p==UI_MENU || p==UI_SUBMENU || p==UI_APPEARANCE || p==UI_TIME || p==UI_HELP ||
  p==UI_FACTORY || p==UI_UPGRADE || p==UI_PHONE_SETUP || p==UI_BMS || p==UI_WEATHER || p==UI_BMS_PROTOCOL
#ifdef PANEL_BMS_GATEWAY_ENABLED
  || p==UI_USB_MODE || p==UI_GATEWAY_WIRING
#endif
#ifdef PANEL_USB_UNIFIED_RELEASE
  || p==UI_HA
#endif
  ;
}
static unsigned month_days(int year,int month){
 static const unsigned days[]={31,28,31,30,31,30,31,31,30,31,30,31};
 if(month<1 || month>12)return 31;
 return days[month-1]+(month==2 && year%4==0 && (year%100!=0 || year%400==0));
}
void direct_ui_key_hints(const direct_ui_state_t *u,const direct_ui_data_t *d,const char *h[6]){
 const char *previous_item=d->language_zh?"上一项":"Prev";
 const char *next_item=d->language_zh?"下一项":"Next";
 const char *increase=d->language_zh?"增大":"+";
 const char *decrease=d->language_zh?"减小":"-";
 for(unsigned i=0;i<6;i++)h[i]="--";
 if(u->pending)return;
 h[0]="Back";
 switch(u->page){
 case UI_HOME:
  if(!panel_home_is_flow(d->home_focus)){
   h[0]="Weather";h[1]="Alarm";h[2]="Modes";h[3]="Grid";h[4]=d->language_zh?"Battery":"Batt";h[5]="Menu";
   break;
  }
  h[0]="--";h[2]=previous_item;h[3]=next_item;h[4]=h[5]="Open";
  break;
 case UI_FLOW_STATUS:
  h[1]="<";h[2]=previous_item;h[3]=next_item;h[4]=">";h[5]="Open";
  break;
 case UI_WEATHER:h[5]="Refresh";break;
#ifdef PANEL_USB_UNIFIED_RELEASE
 case UI_HA:h[1]=h[4]="Change";h[5]="Save";break;
#endif
#ifdef PANEL_BMS_GATEWAY_ENABLED
 case UI_USB_MODE:
  if(d->usb_upgrading){
   h[0]=u->confirm?"Cancel":"--";
   if(d->usb_upgrade_ready)h[5]=u->confirm?"Confirm":d->language_zh?"退出":"Exit";
   break;
  }
  if(!u->confirm){h[2]=previous_item;h[3]=next_item;}
  if(!d->ota_busy)h[5]=u->confirm?"Confirm":d->language_zh?"选择":"Select";
  break;
 case UI_GATEWAY_WIRING:
#ifdef PANEL_BMS_VOLTAGE_TEST
  if(d->bench_rx.usb!=BENCH_USB_OFF){
   h[0]="--";
   if(d->bench_rx.usb==BENCH_USB_READY || d->bench_rx.usb==BENCH_USB_DONE || d->bench_rx.usb==BENCH_USB_RETRY)h[5]="Send";
   break;
  }
  if(u->bench_usb_prompt){h[5]="USB";break;}
  if(u->bench_review){h[1]="USB";h[2]="<";h[3]=">";h[4]="RX";break;}
  h[4]="RX";
  h[5]=u->bench_wait?(d->language_zh?"取消":"Cancel"):
       d->bench_dv?(u->confirm?(d->language_zh?"停止":"Stop"):(d->language_zh?"启动":"Start")):
       (d->language_zh?"自动":"Auto");
#else
  if(!u->confirm && !d->ota_busy){h[1]=h[4]="Change";h[2]=previous_item;h[3]=next_item;}
  if(!d->ota_busy && u->draft!=d->gateway_wiring)h[5]=u->confirm?"Confirm":"Save";
#endif
  break;
#endif
 case UI_BMS:
  if(full_battery_pages(d)>1){h[1]=h[2]="Prev";h[3]=h[4]="Next";}
  h[5]="Link";break;
 case UI_BMS_PROTOCOL:
  h[2]=previous_item;h[3]=next_item;
  if(d->bms_detection!=PANEL_BMS_DETECT_RUNNING ||
     (!u->editing && bms_connection_items(u)>BMS_CONNECTION_ITEMS && u->selected==BMS_CONNECTION_ITEMS))
   h[5]=u->editing?"Save":"Open";
  break;
 case UI_MENU:h[5]="Open";
  if(u->selected!=1)h[1]="Left";
  if(u->selected!=2 && u->selected!=4)h[4]="Right";
  if(u->selected==3 || u->selected==4)h[2]="Up";
  if(u->selected==0 || u->selected==2)h[3]="Down";
  break;
 case UI_SUBMENU:
  if(direct_ui_submenu_count(u->menu_selected)>DIRECT_UI_SUBMENU_ROWS){h[1]="Prev";h[4]="Next";}
  h[2]=previous_item;h[3]=next_item;h[5]="Open";break;
 case UI_FACTORY:h[1]="NO";h[4]="YES";h[5]=u->confirm?(d->language_zh?"Confirm":"OK"):(d->language_zh?"Choose":"Select");break;
 case UI_TIME:h[1]=increase;h[2]=previous_item;h[3]=next_item;h[4]=decrease;h[5]="Save";break;
 case UI_APPEARANCE:
  h[0]="Cancel";h[2]=previous_item;h[3]=next_item;h[5]="Save";
  if(u->selected<2 || u->selected==6 || u->selected==7)h[1]=h[4]="Change";
  else if(u->selected<PANEL_APPEARANCE_ROWS-1){h[1]=increase;h[4]=decrease;}
  break;
 case UI_HELP:if(u->menu_selected==5){h[1]="Prev";h[4]="Next";}break;
 case UI_UPGRADE:
  if(d->ota_busy)h[0]=u->confirm && ota_cancellable(d)?"Back":"--";
  if(ota_cancellable(d))h[5]=u->confirm?"Confirm":"Cancel";
  break;
 default:break;
 }
 if(d->ota_busy && (u->page==UI_FACTORY || u->page==UI_TIME || u->page==UI_APPEARANCE))for(unsigned i=1;i<6;i++)h[i]="--";
}
direct_ui_event_t direct_ui_key(direct_ui_state_t *u,uint8_t key,uint32_t now,const direct_ui_data_t *d){
 direct_ui_event_t e={0};(void)now;
 if(!u || !d || !key)return e;
 if(key==DIRECT_KEY_ENTER_BACK){
  if(u->page==UI_HELP && u->menu_selected==4 && !d->ota_busy){
   u->menu_selected=5;u->page=UI_SUBMENU;u->selected=0;u->submenu_selected=0;u->dirty=true;
  }
  return e;
 }
 if(key>DIRECT_KEY_RIGHT)return e;
 if(!local_page(u->page)){u->page=UI_HOME;u->selected=0;u->editing=false;u->pending=false;u->dirty=true;return e;}
 if(u->page==UI_MENU)u->selected%=direct_ui_menu_count();
 if(u->page==UI_TIME)u->selected%=7;
 if(u->page==UI_APPEARANCE)u->selected%=PANEL_APPEARANCE_ROWS;
 if(u->pending){note(u,"Saving local settings");return e;}
 u->dirty=true;u->message[0]=0;
 if(d->ota_busy && (u->page==UI_FACTORY || u->page==UI_TIME || u->page==UI_APPEARANCE) && key!=1){note(u,"Upgrade busy");return e;}
 switch(u->page){
#ifdef PANEL_USB_UNIFIED_RELEASE
 case UI_HA:
  if(key==DIRECT_KEY_BACK)return_settings(u);
  else if(key==DIRECT_KEY_LEFT || key==DIRECT_KEY_RIGHT)u->draft=!u->draft;
  else if(key==DIRECT_KEY_ENTER && u->draft!=d->ha_enabled){
   if(d->ota_busy)note(u,"Upgrade busy");
   else{e.action=FULL_UI_SAVE_HA;e.value=u->draft;}
  }
  break;
#endif
 case UI_HOME:
  if(panel_home_is_flow(d->home_focus)){
   if(key==DIRECT_KEY_UP || key==DIRECT_KEY_DOWN){
    u->selected=(uint8_t)wrap(u->selected,key==DIRECT_KEY_UP?-1:1,PANEL_FLOW_ITEMS);
    break;
   }
   /* The flow sidebar owns all six keys. Never fall through to classic shortcuts. */
   if(key==DIRECT_KEY_ENTER || key==DIRECT_KEY_RIGHT){
    if(u->selected<PANEL_FLOW_STATUS){
     e.action=FULL_UI_OPEN_MODBUS;e.index=PANEL_PAGE_DETAILS;e.value=panel_flow_detail(u->selected);
    }else if(u->selected==PANEL_FLOW_STATUS){
     u->page=UI_FLOW_STATUS;u->selected=FLOW_ALARMS;
    }else{
     u->page=UI_MENU;u->selected=u->menu_selected%direct_ui_menu_count();u->menu_origin=UI_HOME;
    }
   }
   break;
  }
  if(key==1){u->page=UI_WEATHER;u->parent_page=UI_HOME;u->detail_page=0;}
  else if(key==2){u->page=UI_MENU;u->selected=u->menu_selected;u->menu_origin=UI_HOME;}
  else if(key==6){u->page=UI_BMS;u->parent_page=UI_HOME;u->detail_page=0;}
  else if(key>=3){
   e.action=FULL_UI_OPEN_MODBUS;e.index=key==4?PANEL_PAGE_ALARMS:PANEL_PAGE_DETAILS;
   e.value=key==6?3:key==3?PANEL_DETAIL_PAGES-1:0;
  }
  break;
 case UI_FLOW_STATUS:
  if(key==DIRECT_KEY_BACK || key==DIRECT_KEY_LEFT){u->page=UI_HOME;u->selected=PANEL_FLOW_STATUS;}
  else if(key==DIRECT_KEY_UP || key==DIRECT_KEY_DOWN)
   u->selected=(uint8_t)wrap(u->selected,key==DIRECT_KEY_UP?-1:1,FLOW_STATUS_ITEMS);
  else if(key==DIRECT_KEY_ENTER || key==DIRECT_KEY_RIGHT){
   if(u->selected==FLOW_BMS || u->selected==FLOW_WEATHER){
    u->page=u->selected==FLOW_BMS?UI_BMS:UI_WEATHER;
    u->parent_page=UI_FLOW_STATUS;u->detail_page=0;u->selected=0;
   }else{
    e.action=FULL_UI_OPEN_MODBUS;e.index=u->selected==FLOW_ALARMS?PANEL_PAGE_ALARMS:PANEL_PAGE_DETAILS;e.value=7;
   }
  }
  break;
 case UI_WEATHER:
  if(key==1){u->page=u->parent_page==UI_FLOW_STATUS?UI_FLOW_STATUS:UI_HOME;
   u->selected=u->page==UI_FLOW_STATUS?FLOW_WEATHER:0;u->detail_page=0;u->parent_page=UI_HOME;}
  break;
#ifdef PANEL_BMS_GATEWAY_ENABLED
 case UI_USB_MODE:
  if(d->usb_upgrading){
   if(key==DIRECT_KEY_BACK)u->confirm=false;
   if(key==DIRECT_KEY_ENTER && d->usb_upgrade_ready){
    if(u->confirm){e.action=FULL_UI_USB_UPGRADE;e.value=0;u->confirm=false;}
    else u->confirm=true;
   }
   break;
  }
  if(key==DIRECT_KEY_BACK){
   if(u->confirm)u->confirm=false;
   else return_settings(u);
  }else if(!u->confirm && (key==DIRECT_KEY_UP || key==DIRECT_KEY_DOWN)){
   u->selected=(uint8_t)wrap(u->selected,key==DIRECT_KEY_UP?-1:1,PANEL_USB_CHOICES);
  }else if(key==DIRECT_KEY_ENTER && !d->ota_busy && (u->selected!=d->usb_mode_preference || !d->usb_mode_ready)){
   if(u->selected==PANEL_USB_UPGRADE){
    if(d->usb_mode!=PANEL_USB_NATIVE || !d->usb_mode_ready)break;
    if(u->confirm){e.action=FULL_UI_USB_UPGRADE;e.value=1;u->confirm=false;}
    else u->confirm=true;
   }else if(u->confirm){e.action=FULL_UI_SAVE_USB_MODE;e.value=u->selected;}
   else u->confirm=true;
  }
  break;
 case UI_GATEWAY_WIRING:
#ifdef PANEL_BMS_VOLTAGE_TEST
  if(d->bench_rx.usb!=BENCH_USB_OFF){
   if(key==DIRECT_KEY_ENTER){e.action=FULL_UI_BENCH_USB;e.value=1;}
   break;
  }
  if(u->bench_usb_prompt){
   if(key==DIRECT_KEY_BACK)u->bench_usb_prompt=false;
   else if(key==DIRECT_KEY_ENTER && !d->ota_busy){
    u->bench_usb_prompt=false;u->confirm=false;u->bench_wait=false;
    e.action=FULL_UI_BENCH_USB;
   }
   break;
  }
  if(u->bench_review){
   const bench_rx_view_t *r=&d->bench_rx;
   if(key==DIRECT_KEY_BACK){u->bench_review=false;u->bench_last=0;}
   else if(key==DIRECT_KEY_LEFT && d->usb_mode_ready && d->usb_mode==PANEL_USB_COLLECTOR)u->bench_usb_prompt=true;
   else if(key==DIRECT_KEY_RIGHT)u->bench_last=r->total;
   else if(key==DIRECT_KEY_UP && r->first>1)u->bench_last=r->first-1;
   else if(key==DIRECT_KEY_DOWN)u->bench_last=r->total-r->last>BENCH_RX_ROWS?r->last+BENCH_RX_ROWS:r->total;
   break;
  }
  if(key==DIRECT_KEY_RIGHT){u->bench_review=true;u->bench_last=d->bench_rx.total;}
  else if(key==DIRECT_KEY_BACK){u->bench_wait=false;u->confirm=false;return_settings(u);}
  else if(key==DIRECT_KEY_ENTER){
   if(u->bench_wait){u->bench_wait=false;u->confirm=false;}
   else if(d->bench_dv && !d->ota_busy)u->confirm=!u->confirm;
   else if(!d->ota_busy && !d->usb_upgrading)u->bench_wait=true;
  }
#else
  if(key==DIRECT_KEY_BACK){
   if(u->confirm)u->confirm=false;
   else return_settings(u);
  }else if(!d->ota_busy){
   if(key==DIRECT_KEY_ENTER && u->draft!=d->gateway_wiring){
    if(u->confirm){e.action=FULL_UI_SAVE_GATEWAY_WIRING;e.value=u->draft;}
    else u->confirm=true;
   }else if(!u->confirm){
    if(key==DIRECT_KEY_UP || key==DIRECT_KEY_DOWN)u->selected^=1U;
    else if(key==DIRECT_KEY_LEFT || key==DIRECT_KEY_RIGHT)
     u->draft^=u->selected==0?PANEL_GATEWAY_SWAP:PANEL_GATEWAY_INVERT;
   }
  }
#endif
  break;
#endif
 case UI_BMS:
  if(key==1){
   u->detail_page=0;
   if(u->parent_page==UI_PARAMETERS){
    u->page=UI_MENU;u->selected=0;u->parent_page=UI_HOME;e.action=FULL_UI_OPEN_MODBUS;e.index=PANEL_PAGE_DETAIL_GROUPS;e.value=3;
   }else if(u->parent_page==UI_BATTERY && panel_home_is_flow(d->home_focus)){
    u->page=UI_HOME;u->parent_page=UI_HOME;u->selected=PANEL_FLOW_BATTERY;
    e.action=FULL_UI_OPEN_MODBUS;e.index=PANEL_PAGE_DETAILS;e.value=panel_flow_detail(PANEL_FLOW_BATTERY);
   }else if(u->parent_page==UI_FLOW_STATUS){
    u->page=UI_FLOW_STATUS;u->selected=FLOW_BMS;u->parent_page=UI_HOME;
   }else{
    u->page=UI_HOME;u->parent_page=UI_HOME;
    if(panel_home_is_flow(d->home_focus))u->selected=PANEL_FLOW_BATTERY;
   }
  }
  else if(key==DIRECT_KEY_ENTER){u->page=UI_BMS_PROTOCOL;u->selected=0;u->editing=false;}
  else{
   unsigned pages=full_battery_pages(d),page=full_battery_page(u,d);
   u->detail_page=(uint8_t)((key==DIRECT_KEY_UP || key==DIRECT_KEY_LEFT)?
       (page?page-1:0):(page+1<pages?page+1:page));
  }
  break;
 case UI_BMS_PROTOCOL:{
  const unsigned items=bms_connection_items(u);
  const bool detecting=d->bms_detection==PANEL_BMS_DETECT_RUNNING;
  if(key==DIRECT_KEY_BACK){
   if(u->editing){u->editing=false;u->selected=0;}
   else if(u->parent_page==UI_SUBMENU)return_settings(u);
   else{u->page=UI_BMS;u->detail_page=0;}
  }
  else if(key==DIRECT_KEY_UP || key==DIRECT_KEY_DOWN)
   u->selected=(uint8_t)wrap(u->selected,key==DIRECT_KEY_UP?-1:1,u->editing?PANEL_BMS_PROTOCOL_COUNT:items);
  else if(key==DIRECT_KEY_ENTER){
   if(!u->editing && items>BMS_CONNECTION_ITEMS && u->selected==BMS_CONNECTION_ITEMS){
    e.action=FULL_UI_OPEN_MODBUS;e.index=PANEL_PAGE_SETTINGS;e.value=PANEL_SETTING_GROUP_BMS;
   }else if(detecting)break;
   else if(!u->editing){
    if(u->selected==0)e.action=FULL_UI_DETECT_BMS;
    else if(u->selected==1){u->editing=true;u->selected=d->bms_protocol;}
    else if(u->selected==2){
     e.action=FULL_UI_OPEN_MODBUS;e.index=PANEL_PAGE_SETTINGS;
     e.value=2;
    }
   }
   else{e.action=FULL_UI_SAVE_BMS_PROTOCOL;e.value=u->selected;}
  }
  break;
 }
 case UI_MENU:
  if(key==1){u->page=UI_HOME;u->main_mode=0;if(panel_home_is_flow(d->home_focus))u->selected=PANEL_FLOW_SETTINGS;}
  else if(key==2){
   u->menu_selected=u->selected;u->submenu_selected=0;
   if(u->selected<4){static const panel_page_t pages[]={PANEL_PAGE_DETAIL_GROUPS,PANEL_PAGE_SETTING_GROUPS,PANEL_PAGE_POWER,PANEL_PAGE_ALARMS};
    e.action=FULL_UI_OPEN_MODBUS;e.index=pages[u->selected];}
   else{u->page=UI_SUBMENU;u->selected=0;}
  }else if(key>=3 && key<=6){
   /* The tall settings tile is left of the four smaller tiles. */
   static const uint8_t neighbours[4][5]={
    {0,1,2,0,2}, /* Up */
    {1,1,0,1,3}, /* Left */
    {3,1,4,3,4}, /* Down */
    {2,0,2,4,4}, /* Right */
   };
   u->selected=neighbours[key-3][u->selected];
   u->menu_selected=u->selected;
  }
  break;
 case UI_SUBMENU:{
  unsigned count=direct_ui_submenu_count(u->menu_selected);
  if(!count){u->page=UI_MENU;u->selected=u->menu_selected;break;}
  u->selected=(uint8_t)(u->selected%count);
  if(key==1){
   if(u->menu_selected==5){
    u->page=UI_HELP;u->menu_selected=4;u->submenu_selected=2;u->detail_page=0;u->parent_page=UI_SUBMENU;
   }else{u->page=UI_MENU;u->selected=u->menu_selected;u->parent_page=UI_HOME;}
  }
  else if(key==2){
   unsigned m=u->menu_selected,n=u->selected;u->submenu_selected=(uint8_t)n;u->parent_page=UI_SUBMENU;
   if(m==5){
    if(n<3){
     static const panel_page_t service[]={PANEL_PAGE_SETTING_GROUPS,PANEL_PAGE_COMM,PANEL_PAGE_DIAG};
     e.action=FULL_UI_OPEN_MODBUS;e.index=service[n];break;
    }
    if(n==3){u->page=UI_HELP;u->detail_page=1;}
    else{u->page=UI_FACTORY;u->group=n==4?1:n==6?2:0;u->confirm=false;}
   }else if(n==AUX_DIAGNOSTICS_INDEX){e.action=FULL_UI_OPEN_MODBUS;e.index=PANEL_PAGE_DIAG;}
   else if(n==AUX_DIAGNOSTICS_INDEX-1){
    e.action=FULL_UI_OPEN_MODBUS;e.index=PANEL_PAGE_SETTINGS;e.value=0x4131;
   }else{
    u->selected=0;
    if(n==0){u->page=UI_APPEARANCE;u->appearance_theme=d->theme_light;u->appearance_language=d->language_zh;
     panel_display_settings_t display=panel_display_preferences();u->time_fields[0]=display.brightness;
     u->time_fields[1]=d->valid[15] && !d->config[15]?0:display.timeout_index;
     panel_feedback_settings_t feedback=panel_feedback_preferences();
     u->time_fields[2]=feedback.led_brightness;u->time_fields[3]=feedback.beep_mode;
     u->time_fields[4]=0;u->time_fields[5]=d->night;u->time_fields[6]=d->home_focus;}
    else if(n==1){
     u->page=UI_TIME;
     u->editing=!d->clock_valid;
     int fields[]={d->year,d->month,d->day,d->hour,d->minute,d->second,d->timezone_minutes};
     memcpy(u->time_fields,fields,sizeof(fields));
    }
    else if(n==2){u->page=UI_HELP;u->detail_page=0;}
    else if(n==3){u->page=UI_PHONE_SETUP;u->detail_page=0;}
    else if(n==4){u->page=UI_UPGRADE;u->detail_page=0;}
    else if(n==5){u->page=UI_WIFI;u->detail_page=0;}
    else if(n==6){u->page=UI_BMS_PROTOCOL;u->editing=false;}
#ifdef PANEL_BMS_GATEWAY_ENABLED
    else if(n==7){u->page=UI_USB_MODE;u->selected=d->usb_mode_preference;u->confirm=false;}
    else if(n==8){u->page=UI_GATEWAY_WIRING;u->draft=d->gateway_wiring;u->confirm=false;}
#ifdef PANEL_USB_UNIFIED_RELEASE
    else if(n==9){u->page=UI_HA;u->draft=d->ha_enabled;}
#endif
#endif
   }
  }else{
   u->selected=key==4 || key==6?page_step(u->selected,key==4?-1:1,count,DIRECT_UI_SUBMENU_ROWS):(uint8_t)wrap(u->selected,key==3?-1:1,count);
   u->submenu_selected=u->selected;
  }
  break;
 }
 case UI_APPEARANCE:{
  panel_display_settings_t display=appearance_display(u);
  if(key==1){return_settings(u);e.action=UI_ACT_APPEARANCE_CANCEL;}
  else if(key==3 || key==5)u->selected=(uint8_t)wrap(u->selected,key==3?-1:1,PANEL_APPEARANCE_ROWS);
  else if((key==4 || key==6) && u->selected<PANEL_APPEARANCE_ROWS-1){
   int adjustment=key==DIRECT_KEY_LEFT?1:-1;
   if(u->selected==0)u->appearance_theme=!u->appearance_theme;
   else if(u->selected==1)u->appearance_language=!u->appearance_language;
   else if(u->selected==2){int b=display.brightness+adjustment*10;uint8_t next=(uint8_t)(b<10?10:b>100?100:b);
    if(next==display.brightness)note(u,"Value limit reached");
    display.brightness=next;}
   else if(u->selected==3)display.timeout_index=(uint8_t)wrap(display.timeout_index,adjustment,PANEL_DISPLAY_TIMEOUT_COUNT);
   else if(u->selected==4){
    int percent=(u->time_fields[2]*100+127)/255;
    int value=percent+adjustment*5;
    if(value<0)value=0;
    if(value>100)value=100;
    u->time_fields[2]=(value*255+50)/100;
    u->time_fields[4]|=PANEL_FEEDBACK_LED_EDIT;
   }else if(u->selected==6)u->time_fields[5]=!u->time_fields[5];
#if !PANEL_FLOW_ONLY
   else if(u->selected==7)u->time_fields[6]=(int)wrap(u->time_fields[6],adjustment,PANEL_FOCUS_COUNT);
#endif
   else{
    u->time_fields[3]=(int)wrap((unsigned)u->time_fields[3],adjustment,PANEL_BEEP_COUNT);
    u->time_fields[4]|=PANEL_FEEDBACK_BEEP_EDIT;
   }
   e.action=UI_ACT_APPEARANCE_PREVIEW;
  }else if(key==2)e.action=UI_ACT_APPEARANCE_SAVE;
  u->time_fields[0]=display.brightness;u->time_fields[1]=display.timeout_index;
  e.index=panel_display_pack(display);e.value=(uint16_t)(u->appearance_theme | (u->appearance_language<<1));break;
 }
 case UI_FACTORY:
  if(key==1)return_settings(u);
  else if(key==4 || key==6)u->confirm=key==6;
  else if(key==2){if(u->confirm)e.action=u->group==2?UI_ACT_LCD_RESET:u->group==1?UI_ACT_RESTART:UI_ACT_LOCAL_RESET;else note(u,"Select YES to continue");}
  break;
 case UI_TIME:{
  static const int low[]={2020,1,1,0,0,0,-720},high[]={2099,12,31,23,59,59,840};
  if(key==1)return_settings(u);
  else if(key==3 || key==5)u->selected=(uint8_t)wrap(u->selected,key==3?-1:1,7);
  else if(key==DIRECT_KEY_LEFT || key==DIRECT_KEY_RIGHT){
   int i=u->selected,value=u->time_fields[i]+(key==DIRECT_KEY_LEFT?1:-1)*(i==6?15:1);
   int maximum=i==2?(int)month_days(u->time_fields[0],u->time_fields[1]):high[i];
   if(value>=low[i] && value<=maximum){
    u->time_fields[i]=value;
    if(i<6)u->editing=true; /* A zone-only edit must not reset the UTC clock. */
    if(i<2 && (unsigned)u->time_fields[2]>month_days(u->time_fields[0],u->time_fields[1]))
     u->time_fields[2]=(int)month_days(u->time_fields[0],u->time_fields[1]);
   }else note(u,"Value limit reached");}
  else if(key==2){
   int64_t seconds;
   if(!u->editing || direct_ui_time_utc(u->time_fields,&seconds)){
    e.action=UI_ACT_SET_TIME;
    e.value=u->editing;
   }else note(u,"Invalid calendar date");
  }
  break;
 }
 case UI_UPGRADE:
  if(key==1){
   if(u->confirm && ota_cancellable(d))u->confirm=false;
   else if(d->ota_busy)note(u,"Keep device powered on");
   else return_settings(u);
  }else if(key==2){
   if(ota_cancellable(d)){
    if(u->confirm){u->confirm=false;e.action=UI_ACT_OTA_CANCEL;}
    else u->confirm=true;
   }else note(u,d->ota_busy?"Upgrade cannot be cancelled":"Send firmware from App or cloud");
  }
  break;
 case UI_HELP:
  if(key==1)return_settings(u);
  else if(u->menu_selected==5 && (key==4 || key==6))u->detail_page=u->detail_page==2?1:2;
  break;
 default:if(key==1)return_settings(u);break;
 }
 return e;
}
bool direct_ui_time_utc(const int f[7], int64_t *seconds) {
 if(!f || !seconds || f[0]<2020 || f[0]>2099 || f[1]<1 || f[1]>12 ||
    f[3]<0 || f[3]>23 || f[4]<0 || f[4]>59 || f[5]<0 || f[5]>59 || f[6]<-720 || f[6]>840)return false;
 static const unsigned days_in_month[]={31,28,31,30,31,30,31,31,30,31,30,31};
 bool leap=f[0]%4==0 && (f[0]%100!=0 || f[0]%400==0);
 unsigned max=days_in_month[f[1]-1]+(f[1]==2 && leap);
 if(f[2]<1 || (unsigned)f[2]>max)return false;
 int64_t days=0;for(int year=1970;year<f[0];year++)days+=365+(year%4==0 && (year%100!=0 || year%400==0));
 for(int month=1;month<f[1];month++)days+=days_in_month[month-1]+(month==2 && leap);
 days+=f[2]-1;*seconds=days*86400+f[3]*3600+f[4]*60+f[5]-f[6]*60;return true;
}
static const char *upgrade_error(const char *code){
 static const struct {const char *code,*label;} errors[]={
  {"DUPLICATE","Upgrade already requested"},{"INVALID_PARAMS","Invalid upgrade request"},
  {"INVALID_TARGET","Firmware target mismatch"},{"TLS_REQUIRED","Secure download required"},
  {"SIGNATURE_REQUIRED","Firmware signature missing"},{"SIGNATURE_INVALID","Firmware signature invalid"},
  {"SECURITY_VERSION_READ_FAILED","Security check unavailable"},{"ROLLBACK_REJECTED","Older firmware blocked"},
  {"OTA_BUSY","Another upgrade is running"},{"FILE_TOO_LARGE","Firmware file too large"},
  {"SIZE_MISMATCH","Firmware size mismatch"},{"HASH_MISMATCH","Firmware checksum mismatch"},
  {"HTTP_ERROR","Firmware download failed"},{"TIMEOUT","Upgrade timed out"},
  {"READ_FAILED","Firmware download interrupted"},{"FLASH_WRITE_FAILED","Firmware write failed"},
  {"TARGET_TRANSFER_FAILED","Target transfer failed"},{"PERSIST_FAILED","Upgrade settings save failed"},
  {"OTA_NOT_CANCELLABLE","Upgrade cannot be cancelled"},{"TASK_CREATE_FAILED","Upgrade could not start"},
  {"INTERNAL_ERROR","Upgrade internal error"},{"TARGET_UNSUPPORTED","Upgrade target unsupported"},
  {"INSUFFICIENT_STORAGE","Insufficient firmware storage"},{"DSP_TRANSFER_FAILED","DSP transfer failed"},
  {"BMS_TRANSFER_FAILED","BMS transfer failed"},{"IMAGE_FORMAT_INVALID","Firmware format invalid"},
  {"TARGET_NOT_READY","Target not ready"},
  {"TARGET_RESPONSE_TIMEOUT","Target did not restart"},
  {"TARGET_VERSION_UNCONFIRMED","Upgrade unconfirmed"},
  {"DIAGNOSTIC_ONLY","Diagnostic finished"},
  {"TASK_REPLAY_BLOCKED","Upgrade already requested"}};
 for(size_t i=0;i<sizeof(errors)/sizeof(*errors);i++)if(!strcmp(code,errors[i].code))return errors[i].label;
 return "Upgrade failed";
}
static const char *upgrade_detail(const OtaSnapshot *ota){
 if(!strcmp(ota->stage,"boot_check"))return "Checking startup health";
 if(ota->state==OTA_STATE_FAILED&&!strcmp(ota->error_code,"DIAGNOSTIC_ONLY"))return "Packet 0 only; Boot held";
 if(ota->state==OTA_STATE_FAILED&&!strcmp(ota->error_code,"TARGET_VERSION_UNCONFIRMED"))return "Firmware readback unavailable";
 if(ota->state==OTA_STATE_FAILED)return "Check error code and retry";
 if(ota->state==OTA_STATE_SUCCEEDED && ota->target!=OTA_TARGET_ESP){
  if(!strcmp(ota->message,"Target transfer complete; new App responded"))return "Target response received";
  if(!strcmp(ota->message,"Target transfer complete; application responded"))return "Target response received";
  if(!strcmp(ota->message,"Target transfer complete; target response not observed"))return "Target response not observed";
  return "Target response not confirmed";
 }
 if(!strcmp(ota->message,"Entering direct target Boot (waiting for HR)"))return "Waiting for target Boot";
 if(!strcmp(ota->message,"Waiting for target to run the new App")||
    !strcmp(ota->message,"Waiting for target application response"))return "Waiting for target response";
 static const char *const details[]={"Send firmware from App or cloud","Preparing firmware upgrade",
  "Downloading firmware","Receiving firmware","Checking firmware image","Writing firmware image",
  "Cancelling firmware upgrade","Firmware upgrade cancelled","Restarting controller",
  "Controller update confirmed","Firmware upgrade failed","Previous firmware restored"};
 unsigned state=(unsigned)ota->state;
 return state<sizeof(details)/sizeof(*details)?details[state]:"Upgrade status unavailable";
}
#ifdef PANEL_BMS_VOLTAGE_TEST
static void bench_capture_view(const direct_ui_state_t *u,const direct_ui_data_t *d,direct_ui_view_t *v)
{
 const bench_rx_view_t *r=&d->bench_rx;
 const bool zh=d->language_zh;
 if(u->bench_usb_prompt || r->usb!=BENCH_USB_OFF){
  snprintf(v->title,sizeof(v->title),"BMS RX / USB");
  if(r->usb==BENCH_USB_OFF){
   snprintf(v->rows[0],sizeof(v->rows[0]),"%s",zh?"请先断开网关通信线":"Unplug gateway first");
   snprintf(v->rows[1],sizeof(v->rows[1]),"%s",zh?"保持面板供电":"Keep panel powered");
   snprintf(v->rows[3],sizeof(v->rows[3]),"%s",zh?"确认后停止网关":"OK stops gateway");
   snprintf(v->rows[4],sizeof(v->rows[4]),"%s",zh?"重启恢复网关":"Restart to restore");
  }else{
   static const char *const status[]={"","WAIT","READY","SENDING","DONE","RETRY","ERROR"};
   snprintf(v->rows[0],sizeof(v->rows[0]),"USB: %s",status[r->usb]);
   snprintf(v->rows[1],sizeof(v->rows[1]),"RX %lu",(unsigned long)r->total);
   if(r->usb==BENCH_USB_READY || r->usb==BENCH_USB_RETRY || r->usb==BENCH_USB_DONE){
    snprintf(v->rows[3],sizeof(v->rows[3]),"%s",zh?"请连接 PC USB":"Connect USB to PC");
    snprintf(v->rows[4],sizeof(v->rows[4]),"%s",zh?"打开串口后按确认":"Open port, press OK");
   }
   snprintf(v->rows[6],sizeof(v->rows[6]),"%s",zh?"重启恢复网关":"Restart to restore");
  }
  return;
 }
 snprintf(v->title,sizeof(v->title),"BMS RX / %lu",(unsigned long)r->total);
 if(d->bench_seconds)snprintf(v->rows[0],sizeof(v->rows[0]),"%lu-%lu: SIM %us",
    (unsigned long)r->first,(unsigned long)r->last,d->bench_seconds);
 else snprintf(v->rows[0],sizeof(v->rows[0]),"%lu-%lu: %s",
    (unsigned long)r->first,(unsigned long)r->last,u->bench_wait?"AUTO":"REAL");
 for(unsigned i=0;r->first && i<BENCH_RX_ROWS && r->first+i<=r->last;i++){
  const bench_rx_record_t *p=&r->rows[i];
  char *out=v->rows[i+1];
  *out++=p->tag;*out++=' ';
  if(!p->length){snprintf(out,sizeof(v->rows[0])-2,"RMT %u",p->symbols);continue;}
  for(unsigned j=0;j<p->length;j++){
   const uint8_t c=p->bytes[j];
   if((!j && c=='~') || (j+1==p->length && c=='\r'))continue;
   *out++=(c>=32 && c<=126 && c!=':')?(char)c:'.';
  }
  *out=0;
 }
}
static void bench_block_rows(direct_ui_view_t *v,const direct_ui_data_t *d,const direct_ui_state_t *u)
{
 static const char *const reason[][2]={
  {"Waiting","等待数据"},{"Gateway offline","采集器未就绪"},{"Check model","检查机型"},
  {"BMS voltage","电池电压"},{"DC input","电池端电压"}
 };
 const bool zh=d->language_zh;
 const bench_check_t *c=&d->bench_check;
 const unsigned i=(unsigned)c->reason<sizeof(reason)/sizeof(reason[0])?(unsigned)c->reason:0;
 const char *state=u->bench_wait?(zh?"自动等待":"Waiting"):"REAL";
 snprintf(v->rows[0],sizeof(v->rows[0]),"%s: %s",state,reason[i][zh]);
 char *line=v->rows[7];
 size_t cap=sizeof(v->rows[7]);
 if(!c->reg && i!=BENCH_PACK){
  const char *hint=i==BENCH_GATEWAY?(zh?"请检查派能网关":"Check Pylon gateway"):
                   i==BENCH_MODEL?"2KU / 3KU":(zh?"请稍后重试":"Retry later");
  snprintf(line,cap,"%s",hint);
 }else if(!c->present || c->stale){
  char id[8]="BMS";
  if(c->reg)snprintf(id,sizeof(id),"%04X",c->reg);
  snprintf(line,cap,"%s: %s",id,c->stale?(zh?"数据已过期":"Stale"):(zh?"未读到":"No data"));
 }else if(i==BENCH_PACK){
  snprintf(line,cap,"%u.%02uV: 40-60V",c->raw/100,c->raw%100);
 }else{
  const char *range=d->gateway_2ku?"10-15V":"20-30V";
  snprintf(line,cap,"%04X %u.%uV: %s",c->reg,c->raw/10,c->raw%10,range);
 }
}
#endif
#ifdef PANEL_BMS_GATEWAY_ENABLED
static void gateway_pad_row(direct_ui_view_t *v,unsigned row,const direct_ui_data_t *d)
{
 const char *p=d->gateway_pad_result;
 char baud[8]="--";
 if(d->gateway_pad_baud)snprintf(baud,sizeof(baud),"%u",(unsigned)d->gateway_pad_baud);
 snprintf(v->rows[row],sizeof(v->rows[0]),"TX%u %s: 61%c 62%c 63%c",
          panel_gateway_pin(d->gateway_wiring,true),baud,
          p[0]?p[0]:'-',p[1]?p[1]:'-',p[2]?p[2]:'-');
}
static void gateway_trace_hex(char *out,const uint8_t *bytes,unsigned count,bool compact)
{
 static const char hex[]="0123456789ABCDEF";
 if(!count)return;
 if(!compact){memcpy(out,"HEX",3);out+=3;}
 for(unsigned i=0;i<count;i++){
  if(i || !compact)*out++=' ';
  *out++=hex[bytes[i]>>4];
  *out++=hex[bytes[i]&15];
 }
 *out=0;
}
#endif
void direct_ui_build(const direct_ui_state_t *u,const direct_ui_data_t *d,direct_ui_view_t *v){
 memset(v,0,sizeof(*v));v->selected=-1;snprintf(v->footer,sizeof(v->footer),"ESC Back");
#ifdef PANEL_USB_UNIFIED_RELEASE
 if(u->page==UI_HA){
  const bool zh=d->language_zh;
  uint32_t ip=d->ha_ipv4;
  strcpy(v->title,"Home Assistant");
  snprintf(v->rows[0],sizeof(v->rows[0]),"%s  < %s >",zh?"开关":"Service",
           u->draft?(zh?"开启":"On"):(zh?"关闭":"Off"));
  snprintf(v->rows[1],sizeof(v->rows[1]),"Modbus UDP  502  /  ID 1");
  if(ip)snprintf(v->rows[2],sizeof(v->rows[2]),"IP  %u.%u.%u.%u",(unsigned)(ip>>24),
                 (unsigned)(ip>>16)&255U,(unsigned)(ip>>8)&255U,(unsigned)ip&255U);
  else strcpy(v->rows[2],d->ha_enabled?(zh?"等待连接":"Waiting for network"):(zh?"已关闭":"Disabled"));
  strcpy(v->rows[3],zh?"只读  /  HA 读取间隔 30 秒":"Read only  /  HA poll 30 s");
  if(u->message[0])snprintf(v->rows[4],sizeof(v->rows[4]),"%s",u->message);
  else if(u->draft!=d->ha_enabled)strcpy(v->rows[4],zh?"确认保存":"Press OK to save");
  v->selected=0;return;
 }
#endif
 if(u->page==UI_FLOW_STATUS){
  const bool zh=d->language_zh;
  snprintf(v->title,sizeof(v->title),"%s",zh?"系统状态":"System status");
  snprintf(v->rows[FLOW_ALARMS],sizeof(v->rows[0]),"%s: %s",zh?"故障告警":"Alarms",
    full_inverter_alarm_active(d)?(zh?"有告警":"Active"):d->status_valid?(zh?"正常":"Clear"):"--");
  /* 0x0042 is only trusted with a fresh inverter status sample. */
  static const char *const modes[][2]={
   {"Power up","上电"},{"Starting","初始化"},{"Standby","待机"},{"Grid","市电"},
   {"Solar","光伏"},{"Battery","电池"},{"Generator","发电机"},{"Fault","故障"},
   {"Off","关机"},{"Test","测试"},{"Upgrade","升级"}};
  const char *mode=d->status_valid && d->status.mode<sizeof(modes)/sizeof(*modes)?modes[d->status.mode][zh]:"--";
  snprintf(v->rows[FLOW_RUNNING],sizeof(v->rows[0]),"%s: %s",zh?"逆变器":"Inverter",mode);
  snprintf(v->rows[FLOW_BMS],sizeof(v->rows[0]),"%s: %s",zh?"电池状态":"Battery status",
    d->bms_online && full_battery_sample_valid(d)?(zh?"已连接":"Online"):(zh?"未连接":"Offline"));
  snprintf(v->rows[FLOW_WEATHER],sizeof(v->rows[0]),"%s",zh?"天气: 近七天":"Weather: 7 days");
  v->selected=u->selected;return;
 }
#ifdef PANEL_BMS_GATEWAY_ENABLED
 if(u->page==UI_GATEWAY_WIRING){
#ifdef PANEL_BMS_VOLTAGE_TEST
  if(u->bench_review || d->bench_rx.usb!=BENCH_USB_OFF){bench_capture_view(u,d,v);return;}
#endif
  const bool zh=d->language_zh;
  const bool inverted=(u->draft & PANEL_GATEWAY_INVERT)!=0;
  snprintf(v->title,sizeof(v->title),"%s",zh?"采集器串口设置":"Collector UART wiring");
  snprintf(v->rows[0],sizeof(v->rows[0]),"TX/RX: TX%u / RX%u",
           panel_gateway_pin(u->draft,true),panel_gateway_pin(u->draft,false));
  snprintf(v->rows[1],sizeof(v->rows[1]),"%s: %s",zh?"信号极性":"Signal polarity",
           inverted?(zh?"反相":"Inverted"):(zh?"正常":"Normal"));
  snprintf(v->rows[2],sizeof(v->rows[2]),"%s",zh?"仅在采集器模式生效":"Applies in collector mode");
  snprintf(v->rows[3],sizeof(v->rows[3]),"RX %lu  PYL %lu  TX %lu",
           (unsigned long)d->gateway_rx_captures,(unsigned long)d->gateway_pylon_queries,
           (unsigned long)d->gateway_pylon_replies);
  const panel_gateway_rx_trace_t *trace=&d->gateway_trace;
  static const char *const trace_status[][2]={
   {"Waiting for input","等待捕获"},{"Capture full","RMT缓存满"},{"UART decode error","UART解码失败"},
   {"No decoded bytes","无解码字节"},{"Frame unmatched","帧未匹配"},{"Pylon matched","派能已识别"},
  };
  if(trace->command){
   const bool other=trace->result==PANEL_GATEWAY_RX_OTHER_ADDRESS;
   snprintf(v->rows[4],sizeof(v->rows[4]),"%02X/%02X %s: RETRY %lu",
            (unsigned)trace->address,(unsigned)trace->command,
            other?(zh?"其他地址":"Other"):(zh?"本机":"Local"),(unsigned long)d->gateway_rx_retries);
  }else if(trace->result<sizeof(trace_status)/sizeof(trace_status[0]))
   snprintf(v->rows[4],sizeof(v->rows[4]),"%s  RETRY %lu",trace_status[trace->result][zh],
            (unsigned long)d->gateway_rx_retries);
  if(trace->symbols){
   snprintf(v->rows[5],sizeof(v->rows[5]),"RMT %u  LOW %u us  LEN %u",
            (unsigned)trace->symbols,(unsigned)trace->shortest_low_us,(unsigned)trace->length);
   const unsigned length=trace->length<=PANEL_GATEWAY_TRACE_BYTES?trace->length:PANEL_GATEWAY_TRACE_BYTES;
   const bool compact=length>18;
   const unsigned per_row=compact?10:9;
   const unsigned first=length<per_row?length:per_row;
   gateway_trace_hex(v->rows[6],trace->bytes,first,compact);
   gateway_trace_hex(v->rows[7],trace->bytes+first,length-first,compact);
   if(trace->result==PANEL_GATEWAY_RX_UART_ERROR && length<=first){
    if(trace->error_run_us)
     snprintf(v->rows[7],sizeof(v->rows[7]),"ERR %c %u us  BIT %u",
              trace->error_high?'H':'L',(unsigned)trace->error_run_us,(unsigned)trace->error_bit);
    else snprintf(v->rows[7],sizeof(v->rows[7]),"ERR END");
   }
  }
  if(d->usb_mode_ready && d->usb_mode==PANEL_USB_COLLECTOR &&
     u->draft==d->gateway_wiring)gateway_pad_row(v,2,d);
  const panel_gateway_61_t *a=&d->gateway_analog;
  if(d->usb_mode_ready && d->usb_mode==PANEL_USB_COLLECTOR &&
     u->draft==d->gateway_wiring && trace->command && (a->ok || a->unavailable)){
   char why[12]="";
   if(a->last_91){
    if(!strcmp(a->last_91,"AGE"))
     snprintf(why,sizeof(why)," %lums",(unsigned long)(a->stale_ms>99999U?99999U:a->stale_ms));
    else snprintf(why,sizeof(why)," %s",a->last_91);
   }
   snprintf(v->rows[5],sizeof(v->rows[5]),"61 OK%lu 91x%lu%s",
            (unsigned long)(a->ok>99999U?99999U:a->ok),
            (unsigned long)(a->unavailable>99999U?99999U:a->unavailable),why);
  }
  const char *status=u->message[0]?u->message:d->ota_busy?"Upgrade busy":
                     u->confirm?(zh?"确认保存并重启?":"Save and restart?"):NULL;
  if(status)snprintf(v->rows[7],sizeof(v->rows[7]),"%s",status);
  if(trace->history[7] && !d->gateway_tx_failures[PANEL_GATEWAY_TX_LOAD_FAILED] &&
     !d->gateway_tx_failures[PANEL_GATEWAY_TX_START_FAILED] && !d->gateway_tx_failures[PANEL_GATEWAY_TX_STOP_FAILED]){
   char *out=v->rows[8];
   memcpy(out,"ADR",3);out+=3;
   for(unsigned i=0;i<sizeof(trace->history);i++){
    if(!trace->history[i])continue;
    *out++=' ';
    gateway_trace_hex(out,trace->history+i,1,true);
    out+=2;
   }
  }else snprintf(v->rows[8],sizeof(v->rows[8]),zh?"TX错 P%lu S%lu T%lu":"TX err P%lu S%lu T%lu",
           (unsigned long)d->gateway_tx_failures[PANEL_GATEWAY_TX_LOAD_FAILED],
           (unsigned long)d->gateway_tx_failures[PANEL_GATEWAY_TX_START_FAILED],
           (unsigned long)d->gateway_tx_failures[PANEL_GATEWAY_TX_STOP_FAILED]);
#ifdef PANEL_BMS_VOLTAGE_TEST
  snprintf(v->title,sizeof(v->title),"BMS 61 TEST / %s",d->bench_seconds?"SIM":u->bench_wait?"AUTO":"REAL");
  if(d->bench_seconds)
   snprintf(v->rows[0],sizeof(v->rows[0]),"SIM %u.%uV: %us",d->bench_dv/10,d->bench_dv%10,d->bench_seconds);
  else if(d->bench_dv)
   snprintf(v->rows[0],sizeof(v->rows[0]),"REAL > SIM %u.%uV: OK",d->bench_dv/10,d->bench_dv%10);
  snprintf(v->rows[1],sizeof(v->rows[1]),"%s: %s",zh?"逆变器BMS丢失":"BMS LOSS",!d->gateway_loss_known?"--":d->gateway_loss?"YES":"NO");
  const char (*codes)[3]=d->gateway_command_reply;
  snprintf(v->rows[6],sizeof(v->rows[6]),"61 %s  62 %s  63 %s",
           codes[0][0]?codes[0]:"--",codes[1][0]?codes[1]:"--",codes[2][0]?codes[2]:"--");
  if(!d->bench_dv)bench_block_rows(v,d,u);
  else snprintf(v->rows[7],sizeof(v->rows[7]),"SIM TX %lu  63 0A / 0A",(unsigned long)d->bench_replies);
#endif
  v->selected=u->selected;
  return;
 }
 if(u->page==UI_USB_MODE){
  const bool zh=d->language_zh;
  snprintf(v->title,sizeof(v->title),"%s",zh?"USB 接口模式":"USB port mode");
  if(d->usb_upgrading){
   snprintf(v->title,sizeof(v->title),"%s  %lu",usb_modes[PANEL_USB_UPGRADE][zh],(unsigned long)d->usb_stats.baud);
   snprintf(v->rows[0],sizeof(v->rows[0]),"%s",d->usb_upgrade_ready?
     (zh?"USB 已连接 / 轮询暂停":"USB ready / Polling paused"):(zh?"正在切换":"Switching..."));
   const panel_usb_upgrade_stats_t *s=&d->usb_stats;
   snprintf(v->rows[1],sizeof(v->rows[1]),zh?"收到 USB  %lu B":"USB RX  %lu B",(unsigned long)s->pc_rx);
   snprintf(v->rows[2],sizeof(v->rows[2]),zh?"发到逆变器  %lu B":"UART TX  %lu B",(unsigned long)s->uart_tx);
   snprintf(v->rows[3],sizeof(v->rows[3]),zh?"逆变器返回  %lu B":"UART RX  %lu B",(unsigned long)s->uart_rx);
   snprintf(v->rows[4],sizeof(v->rows[4]),zh?"无数据 %02lu:%02lu / 15:00 退出":"Idle %02lu:%02lu / 15:00 exit",
            (unsigned long)(s->idle_seconds/60U),(unsigned long)(s->idle_seconds%60U));
   snprintf(v->rows[5],sizeof(v->rows[5]),"%s",u->message[0]?u->message:u->confirm?
     (zh?"确认退出升级?":"Exit upgrade mode?"):(zh?"升级完成后按确认退出":"Press OK when finished"));
   v->selected=5;
   return;
  }
  for(unsigned i=0;i<PANEL_USB_CHOICES;i++)
   snprintf(v->rows[i],sizeof(v->rows[i]),"%s%s",usb_modes[i][zh],i!=d->usb_mode_preference?"":
            d->usb_mode_ready?(zh?" · 当前":" · Active"):(zh?" · 启动失败":" · Failed"));
  snprintf(v->rows[6],sizeof(v->rows[6]),"%s: %s",zh?"本次启动":"This boot",usb_modes[d->usb_mode][zh]);
  bool collector=d->usb_mode==PANEL_USB_READ_ONLY || d->usb_mode==PANEL_USB_COLLECTOR;
  if(collector)
   snprintf(v->rows[7],sizeof(v->rows[7]),"9600 8N1 / %s %u",zh?"采集器地址":"Modbus address",PANEL_USB_COLLECTOR_ADDRESS);
  const char *status=u->message[0]?u->message:d->ota_busy?"Upgrade busy":
                     u->selected==PANEL_USB_UPGRADE?
                       (d->usb_mode!=PANEL_USB_NATIVE || !d->usb_mode_ready?(zh?"请先选择 USB Modbus":"Select USB Modbus first"):
                        u->confirm?(zh?"确认暂停轮询并升级?":"Pause polling for update?"):
                        (zh?"连接 USB 后按确认":"Connect USB and press OK")):
                     u->confirm?(zh?"确认切换并重启?":"Switch and restart?"):
#ifdef PANEL_USB_UNIFIED_RELEASE
                     u->selected==PANEL_USB_COLLECTOR?(zh?"按电池限制充放电":"Follow BMS limits"):
                     u->selected==PANEL_USB_AUTO?(zh?"不允许充放电":"No charge / discharge"):
#endif
                     (zh?"保存后重启生效":"Restarts after saving");
  snprintf(v->rows[collector?8:7],sizeof(v->rows[0]),"%s",status);
  if(!collector)snprintf(v->rows[8],sizeof(v->rows[8]),"Reset %u",d->usb_stats.reset_reason);
  v->selected=u->selected;
  return;
 }
#endif
 if(u->page==UI_BMS_PROTOCOL){
  bool zh=d->language_zh;
  const unsigned items=bms_connection_items(u);
  bool received=full_battery_sample_valid(d),online=received && d->bms_online;
  const char *active=zh?": 当前":": Active";
  bool checking=d->bms_detection==PANEL_BMS_DETECT_RUNNING;
  const char *status=d->ota_busy?(zh?"升级中":"Updating"):
   checking?(zh?"正在识别":"Detecting"):
   online?(zh?"通信正常":"Connected"):
   received?(zh?"已断联":"Disconnected"):
   d->bms_no_reply?(zh?"无有效应答":"No valid reply"):(zh?"正在检测":"Checking");
#ifdef PANEL_BMS_GATEWAY_ENABLED
  if(d->usb_mode_ready && d->usb_mode==PANEL_USB_COLLECTOR &&
     online && !checking && !d->ota_busy && d->bms_age_ms>=BMS_GATEWAY_FRESH_MS)
   status=zh?"数据已过期":"Sample stale";
#endif
  snprintf(v->title,sizeof(v->title),"%s",zh?"电池连接":"Battery connection");
  if(u->editing){
   for(unsigned i=0;i<PANEL_BMS_PROTOCOL_COUNT;i++)
    snprintf(v->rows[i],sizeof(v->rows[i]),"%s%s",full_bms_display_name((panel_bms_protocol_t)i,zh),
             (unsigned)d->bms_protocol==i?active:"");
  }else{
   snprintf(v->rows[0],sizeof(v->rows[0]),"%s",zh?"自动识别":"Auto detect");
   snprintf(v->rows[1],sizeof(v->rows[1]),"%s",zh?"手动设置":"Manual setup");
   snprintf(v->rows[2],sizeof(v->rows[2]),"%s",zh?"充电与保护设置":"Charge and protection");
   if(items>BMS_CONNECTION_ITEMS)
    snprintf(v->rows[BMS_CONNECTION_ITEMS],sizeof(v->rows[0]),"%s",
             zh?"设置逆变器协议":"Set inverter protocol");
  }
  unsigned status_row=u->editing?PANEL_BMS_PROTOCOL_COUNT:items;
  snprintf(v->rows[status_row],sizeof(v->rows[status_row]),"%s: %s",zh?"电池通信":"Battery",status);
  const char *result=u->message;
  if(!result[0] && !u->editing){
   if(d->bms_detection==PANEL_BMS_DETECT_MATCHED)result=zh?"识别成功":"Battery detected";
   else if(d->bms_detection==PANEL_BMS_DETECT_MISSING)result=zh?"未识别，请检查接线":"Check battery and wiring";
   else if(d->bms_detection==PANEL_BMS_DETECT_SAVE_FAILED)result="Save failed / retry";
  }
  snprintf(v->rows[status_row+1],sizeof(v->rows[status_row+1]),"%s",result);
#ifdef PANEL_BMS_GATEWAY_ENABLED
  if(!u->editing){
   const unsigned protocol_row=status_row+2;
   if(d->inverter_bms_protocol[0])
    snprintf(v->rows[protocol_row],sizeof(v->rows[0]),"%s: %s",zh?"逆变器电池协议":"Inverter BMS protocol",
             d->inverter_bms_protocol);
   else
    snprintf(v->rows[protocol_row],sizeof(v->rows[0]),"%s: %s",zh?"电池协议":"Battery protocol",
             full_bms_display_name((panel_bms_protocol_t)d->bms_protocol,zh));
   static const char *const sync_status[][2]={
    {"Awaiting BMS","等待电池应答"},{"Setting up","正在设置"},{"BMS disabled","BMS已关闭"},
    {"Configured","已设置"},{"Unconfirmed","未确认"},
   };
   if(d->usb_mode==PANEL_USB_COLLECTOR && d->bms_gateway_state<sizeof(sync_status)/sizeof(*sync_status)){
    const char *sync=sync_status[d->bms_gateway_state][zh];
    if(!d->usb_mode_ready)sync=zh?"采集器未就绪":"Gateway offline";
    else if(d->bms_gateway_state==PANEL_BMS_GATEWAY_IDLE){
     if(checking)sync=zh?"正在识别电池":"Detecting";
     else if(online)sync=zh?"等待配置确认":"Config pending";
     else if(d->bms_no_reply || d->bms_detection==PANEL_BMS_DETECT_MISSING)
      sync=zh?"电池无有效应答":"No BMS reply";
    }
    const char *link=d->gateway_inverter_bms==PANEL_INVERTER_BMS_ONLINE?(zh?" / BMS在线":" / Online"):
     d->gateway_inverter_bms==PANEL_INVERTER_BMS_OFFLINE?(zh?" / BMS离线":" / Offline"):"";
    if(d->gateway_2ku && d->usb_mode_ready)
     snprintf(v->rows[protocol_row+1],sizeof(v->rows[0]),"%s: %s%s",zh?"2KU BMS丢失":"2KU BMS loss",
              !d->gateway_loss_known?"--":d->gateway_loss?(zh?"是":"Yes"):(zh?"否":"No"),link);
    else
     snprintf(v->rows[protocol_row+1],sizeof(v->rows[0]),"%s: %s%s",zh?"电池联动":"Battery link",sync,link);
    const char (*codes)[3]=d->gateway_command_reply;
    if(!u->message[0] && !checking && !d->ota_busy &&
       (d->bms_detection==PANEL_BMS_DETECT_IDLE || d->bms_detection==PANEL_BMS_DETECT_MATCHED) &&
       (d->gateway_2ku || codes[0][0] || codes[1][0] || codes[2][0]))
     snprintf(v->rows[status_row+1],sizeof(v->rows[0]),"%s: 61:%s 62:%s 63:%s",zh?"应答":"TX",
              codes[0][0]?codes[0]:"--",codes[1][0]?codes[1]:"--",codes[2][0]?codes[2]:"--");
    snprintf(v->rows[protocol_row+2],sizeof(v->rows[0]),"%s: %s%lu %s%lu %s%s",
             zh?"派能":"Pylon",zh?"收":"R",(unsigned long)d->gateway_pylon_queries,
             zh?"回":"T",(unsigned long)d->gateway_pylon_replies,zh?"码":"C",
             d->gateway_last_reply[0]?d->gateway_last_reply:"--");
    if(!d->gateway_2ku && d->usb_mode_ready && protocol_row+3<DIRECT_UI_ROWS){
     snprintf(v->rows[protocol_row+3],sizeof(v->rows[0]),"%s: %s",zh?"逆变器BMS丢失":"BMS LOSS",
              !d->gateway_loss_known?"--":d->gateway_loss?(zh?"是":"Yes"):(zh?"否":"No"));
    }
    if(d->gateway_2ku && d->usb_mode_ready){
     unsigned row=protocol_row+3<DIRECT_UI_ROWS?protocol_row+3:protocol_row+2;
     gateway_pad_row(v,row,d);
    }
   }
  }
#endif
  v->selected=u->selected;
  return;
 }
 if(u->page==UI_BMS){
  bool zh=d->language_zh;
  unsigned page=full_battery_page(u,d),count=full_battery_pages(d);
  snprintf(v->title,sizeof(v->title),zh?"电池状态 %u/%u":"Battery status %u/%u",page+1,count);
  if(!full_battery_sample_valid(d)){
   snprintf(v->rows[0],sizeof(v->rows[0]),"%s",zh?"电池未连接":"Battery disconnected");
   snprintf(v->rows[2],sizeof(v->rows[2]),"%s",zh?"检查电池供电与通信连接":"Check battery power and cable");
   snprintf(v->rows[4],sizeof(v->rows[4]),"%s",zh?"确认键连接电池":"Press ENTER to connect battery");
  }else{
   const char *name=full_bms_display_name(d->bms_protocol,zh);
   snprintf(v->rows[0],sizeof(v->rows[0]),"%s · %s",name,d->bms_online?(zh?"电池已连接":"Battery connected"):
    (zh?"已断联 · 上次数据":"Last data"));
   const direct_pylon_trace_t *q=&d->bms.pylon_42;
   if(d->bms_online && d->bms.pylon_system_mv && q->selector && q->status<PYLON_OK){
    static const char *const reason[]={"WAIT","NO RX","RX","CHK","RTN","FMT"};
    const char *why=zh && q->status==PYLON_SILENT?"无应答":reason[q->status];
    char detail[8]="";
    if(q->status>=PYLON_RX)
     snprintf(detail,sizeof(detail),q->status==PYLON_FORMAT?" %02X%02X%02X":" %02X",
              q->detail,q->tag,q->count);
    snprintf(v->rows[0],sizeof(v->rows[0]),"%s %02X  42/%02X %s%s",
             name,d->bms.address,q->selector,why,detail);
    if(q->status==PYLON_RX && q->head[0])
     snprintf(v->rows[0],sizeof(v->rows[0]),"%02X 42/%02X %s %02X %.8s",
              d->bms.address,q->selector,q->partial?"CUT":"RX",q->detail,q->head);
   }
#ifdef PANEL_USB_UNIFIED_RELEASE
  if(page && full_battery_dump(d)){
   snprintf(v->title,sizeof(v->title),"Pylon %02X 42/%02X %s",d->bms.address,q->selector,q->partial?"CUT":"RX");
   const char *p=d->pylon_dump;
   for(unsigned i=0;i<9 && *p;i++){
    snprintf(v->rows[i],sizeof(v->rows[i]),"%.20s",p);
    p+=strlen(v->rows[i]);
   }
   return;
  }
#endif
  if(full_battery_cells(u,d)){
   if(d->bms.module_mv && d->bms_online)
    snprintf(v->rows[0],sizeof(v->rows[0]),zh?"派能 · 电池 %02X  %u.%03u V":"Pylon · Module %02X  %u.%03u V",
             d->bms.address,d->bms.module_mv/1000U,d->bms.module_mv%1000U);
   unsigned start=(page-1)*8;
   for(unsigned i=0;i<8;i++){
    uint16_t mv=d->bms.cell_mv[start+i];
    if(mv && mv<=8191U)snprintf(v->rows[i+1],sizeof(v->rows[i+1]),zh?"电芯 %02u: %u mV":"Cell %02u: %u mV",start+i+1,mv);
    else snprintf(v->rows[i+1],sizeof(v->rows[i+1]),zh?"电芯 %02u: --":"Cell %02u: --",start+i+1);
   }
  }else{
   if(d->bms.pylon_system_mv)
    snprintf(v->rows[1],sizeof(v->rows[1]),zh?"系统电压: %u.%03u V":"System: %u.%03u V",
             d->bms.pylon_system_mv/1000U,d->bms.pylon_system_mv%1000U);
   else snprintf(v->rows[1],sizeof(v->rows[1]),zh?"电池电压: %u.%02u V":"Pack voltage: %u.%02u V",
    (unsigned)(d->bms.voltage_10mv/100),(unsigned)(d->bms.voltage_10mv%100));
   int64_t current=d->bms.current_10ma,magnitude=current<0?-current:current;
   snprintf(v->rows[2],sizeof(v->rows[2]),zh?"电池电流: %s%lu.%02lu A":"Pack current: %s%lu.%02lu A",current<0?"-":"",(unsigned long)(magnitude/100),(unsigned long)(magnitude%100));
   snprintf(v->rows[3],sizeof(v->rows[3]),"SOC: %u%%",direct_bms_percent(&d->bms,d->bms.soc_percent));
   snprintf(v->rows[4],sizeof(v->rows[4]),"SOH: %u%%",direct_bms_percent(&d->bms,d->bms.soh_percent));
   unsigned min=65535,max=0,count=0;
   for(unsigned i=0;i<8*full_battery_cell_pages(d);i++)if(d->bms.cell_mv[i] && d->bms.cell_mv[i]<=8191U){unsigned mv=d->bms.cell_mv[i];if(mv<min)min=mv;if(mv>max)max=mv;count++;}
   if(d->bms.pylon_system_mv && d->bms.gateway_cell_min_mv){
    min=d->bms.gateway_cell_min_mv;max=d->bms.gateway_cell_max_mv;count=1;
   }
   if(count){
    snprintf(v->rows[5],sizeof(v->rows[5]),zh?"最低单体: %u mV":"Minimum cell: %u mV",min);
    snprintf(v->rows[6],sizeof(v->rows[6]),zh?"最高单体: %u mV":"Maximum cell: %u mV",max);
    snprintf(v->rows[7],sizeof(v->rows[7]),zh?"单体压差: %u mV":"Cell difference: %u mV",max-min);
   }else snprintf(v->rows[5],sizeof(v->rows[5]),"%s",zh?"单体电压: --":"Cell voltages: --");
   const bool have_limits=direct_bms_fresh(&d->bms,BMS_LIMITS,d->bms_age_ms,5000U) && d->bms.discharge_min_decivolt &&
      d->bms.charge_max_decivolt>d->bms.discharge_min_decivolt;
   const char *limits=have_limits?(zh?"电池限值已读取":"BMS limits available"):
      (zh?"未读到电池限值":"BMS limits unavailable");
   if(have_limits && d->bms.gateway_permits!=0xc0)
      limits=d->bms.gateway_permits==0x80?(zh?"只允许充电":"Charge only"):
             d->bms.gateway_permits==0x40?(zh?"只允许放电":"Discharge only"):(zh?"无充放电许可":"No permission");
   if(!direct_bms_fresh(&d->bms,BMS_ALARMS,d->bms_age_ms,5000U))
      limits=zh?"电池告警未知":"BMS alarms unknown";
   else if(d->bms.warning || d->bms.protection)limits=zh?"电池告警或保护":"BMS alarm / protection";
   snprintf(v->rows[8],sizeof(v->rows[8]),"%s",d->bms_online?limits:
      (zh?"电池断线，限值失效":"BMS offline, limits stale"));
  }
  }
 }else if(u->page==UI_UPGRADE){
  snprintf(v->title,sizeof(v->title),"Firmware upgrade");
  static const char *const states[]={"Ready","Accepted","Downloading","Receiving","Verifying","Installing","Cancelling","Cancelled","Restarting","Succeeded","Failed","Rolled back"};
  /* 阶段名与 App 一致(downloading/transferring/verifying/installing...), 本机屏幕
   * 与手机看到同一格; 旧固件用状态名, 直连升级时只能显示笼统的 "Installing"。 */
  static const struct {const char *stage;const char *label;} stage_labels[]={
   {"accepted","Accepted"},{"downloading","Downloading"},{"verifying","Verifying"},
   {"transferring","Transferring"},{"installing","Installing"},
   {"boot_check","Confirming startup"},
   {"rebooting","Restarting"},{"succeeded","Succeeded"},{"failed","Failed"}};
  unsigned state=(unsigned)d->ota.state;
  const char *label=NULL;
  if(d->ota_busy && state!=OTA_STATE_CANCELLING)
   for(size_t i=0;i<sizeof(stage_labels)/sizeof(stage_labels[0]);++i)
    if(!strcmp(d->ota.stage,stage_labels[i].stage)){label=stage_labels[i].label;break;}
  if(!label)label=state<sizeof(states)/sizeof(states[0])?states[state]:"Unknown";
  if(state==OTA_STATE_SUCCEEDED && d->ota.target!=OTA_TARGET_ESP)label="Transfer complete";
  snprintf(v->rows[0],sizeof(v->rows[0]),"%s",label);
  snprintf(v->rows[1],sizeof(v->rows[1]),"%s / %s",d->ota.source==OTA_SOURCE_LOCAL?"Bluetooth":"Network",d->ota.target==OTA_TARGET_ESP?"Communication":d->ota.target==OTA_TARGET_ARM?"ARM":d->ota.target==OTA_TARGET_DSP?"DSP":d->ota.target==OTA_TARGET_BMS?"BMS":"--");
  if(d->ota.total)snprintf(v->rows[2],sizeof(v->rows[2]),"%u%%  %lu / %lu B",d->ota.progress,(unsigned long)d->ota.received,(unsigned long)d->ota.total);
  else snprintf(v->rows[2],sizeof(v->rows[2]),"%u%%",d->ota.progress);
  snprintf(v->rows[3],sizeof(v->rows[3]),"%s",d->ota.version);
  snprintf(v->rows[4],sizeof(v->rows[4]),"%s",state==OTA_STATE_FAILED?upgrade_error(d->ota.error_code):d->ota_busy?"Keep device powered on":"Firmware upgrade");
  if(state==OTA_STATE_FAILED && d->ota.error_code[0] && strcmp(d->ota.error_code,"OK"))
   snprintf(v->rows[5],sizeof(v->rows[5]),"%s",d->ota.error_code);
  snprintf(v->rows[6],sizeof(v->rows[6]),"%s",upgrade_detail(&d->ota));
  bool cancel=ota_cancellable(d);
  if(u->confirm && cancel)snprintf(v->rows[6],sizeof(v->rows[6]),"Stop this firmware transfer?");
  else if(u->message[0])snprintf(v->rows[6],sizeof(v->rows[6]),"%s",u->message);
  snprintf(v->footer,sizeof(v->footer),"%s",cancel?
   (u->confirm?"ENTER Confirm  ESC Back":"ENTER Cancel"):
   d->ota_busy?"Keep device powered on":"ESC Back");
 }else if(u->page==UI_HELP){
  snprintf(v->title,sizeof(v->title),"Device information");
  snprintf(v->rows[0],sizeof(v->rows[0]),"%s",d->model?d->model:"CS-MB-PANEL");snprintf(v->rows[1],sizeof(v->rows[1]),"Hardware: %s",d->hardware?d->hardware:"UNSET");
  snprintf(v->rows[2],sizeof(v->rows[2]),"Firmware: %s",d->version?d->version:"");snprintf(v->rows[3],sizeof(v->rows[3]),"SN: %s",d->sn?d->sn:"--");
  snprintf(v->rows[4],sizeof(v->rows[4]),"Wi-Fi: %s",d->wifi_connected?"Connected":"Disconnected");
  snprintf(v->rows[5],sizeof(v->rows[5]),"Cloud: %s",d->network_online?"Connected":"Disconnected");
  snprintf(v->rows[6],sizeof(v->rows[6]),"%s",d->language_zh?"字体: MiSans":"Font: MiSans");
 }else if(u->page==UI_TIME){
  const char *names[]={"Year","Month","Day","Hour","Minute","Second","Time zone"};snprintf(v->title,sizeof(v->title),"Time set");
  for(unsigned r=0;r<7;r++)snprintf(v->rows[r],sizeof(v->rows[r]),"%s: %d",names[r],u->time_fields[r]);
  int zone=u->time_fields[6],magnitude=zone<0?-zone:zone;
  snprintf(v->rows[6],sizeof(v->rows[6]),"Time zone: UTC%c%02d:%02d",zone<0?'-':'+',magnitude/60,magnitude%60);
  snprintf(v->rows[7],sizeof(v->rows[7]),"%s",u->editing?"Sync time after restart":"Time zone changes display only");
  v->selected=u->selected;
  snprintf(v->footer,sizeof(v->footer),"UP/DN Select  ENTER Save");
 }else if(u->page==UI_APPEARANCE){
  snprintf(v->title,sizeof(v->title),"Appearance");
  snprintf(v->rows[0],sizeof(v->rows[0]),"Theme: %s",u->appearance_theme?"Light":"Dark");
  snprintf(v->rows[1],sizeof(v->rows[1]),"Language: %s",u->appearance_language?"Chinese":"English");
  panel_display_settings_t display=appearance_display(u);
  snprintf(v->rows[2],sizeof(v->rows[2]),d->language_zh?"背光亮度: %u%%":"Backlight: %u%%",display.brightness);
  unsigned seconds=panel_display_timeout_ms(display)/1000U;
  if(seconds)snprintf(v->rows[3],sizeof(v->rows[3]),d->language_zh?"自动息屏: %u 秒":"Screen timeout: %u s",seconds);
  else snprintf(v->rows[3],sizeof(v->rows[3]),"%s",d->language_zh?"自动息屏: 永不":"Screen timeout: Never");
  snprintf(v->rows[4],sizeof(v->rows[4]),d->language_zh?"指示灯亮度: %u%%":"Status LED: %u%%",((unsigned)(uint8_t)u->time_fields[2]*100+127)/255);
  static const char *const loudness[][2]={{"Off","关闭"},{"Low","低"},{"Medium","中"},{"High","高"}};
  unsigned beep=(unsigned)u->time_fields[3]%PANEL_BEEP_COUNT;
  snprintf(v->rows[5],sizeof(v->rows[5]),d->language_zh?"蜂鸣器响度: %s":"Beep volume: %s",loudness[beep][d->language_zh?1:0]);
  const bool zh=d->language_zh;
  snprintf(v->rows[6],sizeof(v->rows[6]),zh?"定时调光: %s":"Night dim: %s",u->time_fields[5]?"22-07 / 20%":(zh?"关闭":"Off"));
#if !PANEL_FLOW_ONLY
  static const char *const labels[PANEL_FOCUS_COUNT][2]={{"Power","功率"},{"PV today","今日发电"},{"Battery","电池"},{"Flow","能量流向"}};
  snprintf(v->rows[7],sizeof(v->rows[7]),zh?"首页: %s":"Home: %s",labels[(unsigned)u->time_fields[6]%PANEL_FOCUS_COUNT][zh]);
#endif
  strcpy(v->rows[PANEL_APPEARANCE_ROWS-1],"Save appearance");v->selected=u->selected;
 }else if(u->page==UI_FACTORY){
  snprintf(v->title,sizeof(v->title),"%s",u->group==2?"LCD reset":u->group==1?"Restart controller":"Reset local UI settings");
  snprintf(v->rows[1],sizeof(v->rows[1]),"%s",u->group==2?"Reset LCD only?":u->group==1?"Restart communication?":"Reset display, sound and time?");
  snprintf(v->rows[3],sizeof(v->rows[3]),"%s",u->confirm?"YES selected":"NO selected");
  snprintf(v->rows[5],sizeof(v->rows[5]),"Inverter settings retained");snprintf(v->footer,sizeof(v->footer),"L/R Yes/No  ENTER Confirm  ESC Back");
 }
 if(u->message[0])snprintf(v->footer,sizeof(v->footer),"%s",u->message);
}

