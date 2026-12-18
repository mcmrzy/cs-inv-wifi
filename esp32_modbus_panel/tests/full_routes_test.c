#include "direct_ui.h"
#include "full_ui_bridge.h"
#include "ota_image_identity.h"
#include "panel_types.h"
#include "full_board_pins.h"
#include "full_write_result.h"
#include "panel_display_settings.h"
#include "direct_key_codec.h"
#ifdef PANEL_BMS_GATEWAY_ENABLED
#include "panel_catalog.h"
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    static direct_ui_data_t d;
    direct_ui_state_t u;direct_ui_init(&u);
    assert(direct_ui_menu_count()==5);
#ifdef PANEL_BMS_GATEWAY_ENABLED
#ifdef PANEL_USB_UNIFIED_RELEASE
    assert(direct_ui_submenu_count(4)==12);
    assert(!strcmp(direct_ui_submenu_name(4,9),"Home Assistant"));
    u.page=UI_SUBMENU;u.menu_selected=4;u.selected=9;
    direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d);
    assert(u.page==UI_HA && !u.draft);
    direct_ui_key(&u,DIRECT_KEY_RIGHT,100,&d);
    assert(u.draft);
    d.ota_busy=true;
    assert(!direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d).action);
    d.ota_busy=false;
    direct_ui_event_t enable=direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d);
    assert(enable.action==FULL_UI_SAVE_HA && enable.value==1);
    d.ha_enabled=true;d.ha_ipv4=0xc0a80164;
    direct_ui_view_t ha;
    direct_ui_build(&u,&d,&ha);
    assert(strstr(ha.rows[2],"192.168.1.100") && strstr(ha.rows[3],"30 s"));
    direct_ui_key(&u,DIRECT_KEY_LEFT,100,&d);
    assert(!u.draft);
    enable=direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d);
    assert(enable.action==FULL_UI_SAVE_HA && enable.value==0);
    direct_ui_key(&u,DIRECT_KEY_BACK,100,&d);
    assert(u.page==UI_SUBMENU && u.selected==9);
#else
    assert(direct_ui_submenu_count(4)==11);
#endif
    assert(!strcmp(direct_ui_submenu_name(4,7),"USB port mode"));
    u.page=UI_SUBMENU;u.menu_selected=4;u.selected=7;
    d.usb_mode=PANEL_USB_COLLECTOR;d.usb_mode_preference=PANEL_USB_AUTO;
    d.usb_mode_ready=true;d.language_zh=true;
    direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d);
    assert(u.page==UI_USB_MODE && u.selected==PANEL_USB_AUTO);
    direct_ui_view_t usb_view;
    direct_ui_build(&u,&d,&usb_view);
    assert(strstr(usb_view.rows[0],"USB Modbus 直连") && strstr(usb_view.rows[1],"派能网关"));
    assert(strstr(usb_view.rows[2],"上电自动选择") && strstr(usb_view.rows[2],"当前"));
    assert(strstr(usb_view.rows[3],"Modbus") && strstr(usb_view.rows[6],"派能网关") && strstr(usb_view.rows[7],"9600 8N1"));
#ifdef PANEL_USB_UNIFIED_RELEASE
    assert(strstr(usb_view.rows[8],"不允许充放电"));
    u.selected=PANEL_USB_COLLECTOR;direct_ui_build(&u,&d,&usb_view);
    assert(strstr(usb_view.rows[8],"按电池限制充放电"));u.selected=PANEL_USB_AUTO;
#endif
    assert(direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d).action==UI_ACT_NONE && !u.confirm);
    direct_ui_key(&u,DIRECT_KEY_DOWN,100,&d);
    assert(direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d).action==UI_ACT_NONE && u.confirm);
    d.ota_busy=true;
    assert(direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d).action==UI_ACT_NONE);
    d.ota_busy=false;
    direct_ui_key(&u,DIRECT_KEY_BACK,100,&d);
    assert(!u.confirm && u.page==UI_USB_MODE);
    direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d);
    direct_ui_event_t usb_change=direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d);
    assert(usb_change.action==FULL_UI_SAVE_USB_MODE && usb_change.value==PANEL_USB_READ_ONLY);
    assert(strstr(usb_view.rows[4],"调试模式") && strstr(usb_view.rows[5],"逆变器升级"));
    u.selected=PANEL_USB_UPGRADE;u.confirm=false;
    assert(!direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d).action && !u.confirm);
    d.usb_mode=PANEL_USB_NATIVE;
    assert(!direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d).action && u.confirm);
    usb_change=direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d);
    assert(usb_change.action==FULL_UI_USB_UPGRADE && usb_change.value==1 && !u.confirm);
    d.usb_upgrading=true;
    assert(!direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d).action && !u.confirm);
    direct_ui_key(&u,DIRECT_KEY_BACK,100,&d);assert(u.page==UI_USB_MODE);
    d.usb_upgrade_ready=true;
    d.usb_stats=(panel_usb_upgrade_stats_t){.pc_rx=254464,.uart_tx=254460,.uart_rx=1024,.idle_seconds=62};
    direct_ui_build(&u,&d,&usb_view);
    assert(strstr(usb_view.rows[1],"254464") && strstr(usb_view.rows[2],"254460"));
    assert(strstr(usb_view.rows[3],"1024") && strstr(usb_view.rows[4],"01:02 / 15:00"));
    assert(!direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d).action && u.confirm);
    usb_change=direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d);
    assert(usb_change.action==FULL_UI_USB_UPGRADE && !usb_change.value && !u.confirm);
    d.usb_upgrading=d.usb_upgrade_ready=false;d.usb_mode=PANEL_USB_COLLECTOR;u.confirm=true;
    direct_ui_key(&u,DIRECT_KEY_BACK,100,&d);
    direct_ui_key(&u,DIRECT_KEY_BACK,100,&d);
    assert(u.page==UI_SUBMENU && u.selected==7);
    direct_ui_key(&u,DIRECT_KEY_DOWN,100,&d);
    assert(!strcmp(direct_ui_submenu_name(4,u.selected),"Collector UART wiring"));
    direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d);
    assert(u.page==UI_GATEWAY_WIRING && u.selected==0 && u.draft==0);
    direct_ui_build(&u,&d,&usb_view);
    assert(strstr(usb_view.rows[0],"TX19 / RX18") && strstr(usb_view.rows[1],"正常"));
    d.gateway_rx_captures=35;d.gateway_pylon_queries=16;d.gateway_pylon_replies=15;
    d.gateway_rx_retries=2;
    snprintf(d.gateway_last_reply,sizeof(d.gateway_last_reply),"91");
    direct_ui_build(&u,&d,&usb_view);
    assert(!strcmp(usb_view.rows[3],"RX 35  PYL 16  TX 15"));
    d.gateway_trace.symbols=35;
    d.gateway_trace.shortest_low_us=104;
    d.gateway_trace.length=10;
    d.gateway_trace.result=PANEL_GATEWAY_RX_UNMATCHED;
    memcpy(d.gateway_trace.bytes,"~201146510",10);
    direct_ui_build(&u,&d,&usb_view);
    assert(strstr(usb_view.rows[4],"帧未匹配") && strstr(usb_view.rows[4],"RETRY 2"));
    assert(!strcmp(usb_view.rows[5],"RMT 35  LOW 104 us  LEN 10"));
    assert(!strcmp(usb_view.rows[6],"HEX 7E 32 30 31 31 34 36 35 31"));
    assert(!strcmp(usb_view.rows[7],"HEX 30"));
    memcpy(d.gateway_trace.bytes,"~20154661E00212FD2D\r",20);
    d.gateway_trace.length=20;
    direct_ui_build(&u,&d,&usb_view);
    assert(!strcmp(usb_view.rows[6],"7E 32 30 31 35 34 36 36 31 45"));
    assert(!strcmp(usb_view.rows[7],"30 30 32 31 32 46 44 32 44 0D"));
    d.gateway_trace.result=PANEL_GATEWAY_RX_UART_ERROR;
    d.gateway_trace.length=0;d.gateway_trace.error_run_us=12;d.gateway_trace.error_bit=1;
    direct_ui_build(&u,&d,&usb_view);
    assert(!strcmp(usb_view.rows[7],"ERR L 12 us  BIT 1"));
    d.gateway_tx_failures[PANEL_GATEWAY_TX_START_FAILED]=4;
    d.gateway_tx_failures[PANEL_GATEWAY_TX_STOP_FAILED]=2;
    direct_ui_build(&u,&d,&usb_view);
    assert(!strcmp(usb_view.rows[8],"TX错 P0 S4 T2"));
    direct_ui_key(&u,DIRECT_KEY_RIGHT,100,&d);
    direct_ui_key(&u,DIRECT_KEY_DOWN,100,&d);
    direct_ui_key(&u,DIRECT_KEY_RIGHT,100,&d);
    direct_ui_build(&u,&d,&usb_view);
    assert(strstr(usb_view.rows[0],"TX18 / RX19") && strstr(usb_view.rows[1],"反相"));
    assert(direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d).action==UI_ACT_NONE && u.confirm);
    d.ota_busy=true;
    assert(direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d).action==UI_ACT_NONE);
    d.ota_busy=false;
    direct_ui_event_t wiring=direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d);
    assert(wiring.action==FULL_UI_SAVE_GATEWAY_WIRING && wiring.value==PANEL_GATEWAY_WIRING_MASK);
    direct_ui_key(&u,DIRECT_KEY_BACK,100,&d);
    direct_ui_key(&u,DIRECT_KEY_BACK,100,&d);
    assert(u.page==UI_SUBMENU && u.selected==8 && d.gateway_wiring==0);
#else
    assert(direct_ui_submenu_count(4)==9);
#endif
    direct_ui_init(&u);u.page=UI_SUBMENU;u.menu_selected=4;
    direct_ui_key(&u,DIRECT_KEY_UP,100,&d);
    assert(!strcmp(direct_ui_submenu_name(4,u.selected),"Communication diagnostics"));
    direct_ui_event_t diagnostics=direct_ui_key(&u,DIRECT_KEY_ENTER,100,&d);
    assert(diagnostics.action==FULL_UI_OPEN_MODBUS && diagnostics.index==PANEL_PAGE_DIAG);
    assert(u.page==UI_SUBMENU && u.selected==direct_ui_submenu_count(4)-1 && u.submenu_selected==u.selected);
    direct_ui_key(&u,DIRECT_KEY_UP,101,&d);
    assert(!strcmp(direct_ui_submenu_name(4,u.selected),"Auto return home"));
    direct_ui_event_t home_setting=direct_ui_key(&u,DIRECT_KEY_ENTER,102,&d);
    assert(home_setting.action==FULL_UI_OPEN_MODBUS && home_setting.index==PANEL_PAGE_SETTINGS && home_setting.value==0x4131);
    assert(direct_ui_submenu_count(5)==7);
    u.page=UI_MENU;u.selected=2;
    direct_ui_event_t e=direct_ui_key(&u,2,100,&d);
    assert(e.action==FULL_UI_OPEN_MODBUS && e.index==PANEL_PAGE_POWER);
    const panel_page_t destinations[]={PANEL_PAGE_DETAIL_GROUPS,PANEL_PAGE_SETTING_GROUPS,PANEL_PAGE_POWER,PANEL_PAGE_ALARMS};
    for(unsigned i=0;i<4;i++){
        direct_ui_init(&u);u.page=UI_MENU;u.selected=(uint8_t)i;
        e=direct_ui_key(&u,2,100,&d);
        assert(e.action==FULL_UI_OPEN_MODBUS && e.index==destinations[i] && u.page==UI_MENU && u.selected==i);
    }
    for(unsigned i=0;i<2;i++){
        direct_ui_init(&u);u.page=UI_SUBMENU;u.menu_selected=5;u.selected=(uint8_t)(i+1);
        e=direct_ui_key(&u,2,100,&d);
        assert(e.action==FULL_UI_OPEN_MODBUS && e.index==(i?PANEL_PAGE_DIAG:PANEL_PAGE_COMM));
    }
    direct_ui_init(&u);
#if PANEL_FLOW_ONLY
    u.selected=PANEL_FLOW_STATUS;
    direct_ui_key(&u,DIRECT_KEY_RIGHT,98,&d);assert(u.page==UI_FLOW_STATUS);
    u.selected=FLOW_BMS;
#endif
    e=direct_ui_key(&u,6,100,&d);
    assert(e.action==UI_ACT_NONE && u.page==UI_BMS && u.detail_page==0);
    direct_ui_view_t bms_view;
    d.language_zh=true;
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[0],"电池未连接") && !strstr(bms_view.rows[1],"0.00"));
    d.bms_received=true;d.bms_online=true;d.bms.voltage_10mv=5245;
    d.bms.current_10ma=-105;d.bms.percent_divisor=10;d.bms.soc_percent=785;d.bms.soh_percent=998;
    d.bms_protocol=PANEL_BMS_PYLON;d.bms.address=2;d.bms.pylon_system_mv=52453;
    d.bms.gateway_cell_min_mv=3259;d.bms.gateway_cell_max_mv=3512;
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[1],"52.453 V"));
    assert(full_battery_pages(&d)==1 && strstr(bms_view.rows[5],"3259 mV") &&
           strstr(bms_view.rows[6],"3512 mV") && strstr(bms_view.rows[7],"253 mV"));
    d.bms.pylon_42=(direct_pylon_trace_t){.selector=2,.status=PYLON_SILENT};
    direct_ui_build(&u,&d,&bms_view);assert(strstr(bms_view.rows[0],"42/02 无应答"));
    d.bms.pylon_42=(direct_pylon_trace_t){.selector=1,.status=PYLON_FORMAT,.detail=61,.tag=1,.count=16};
    direct_ui_build(&u,&d,&bms_view);assert(strstr(bms_view.rows[0],"42/01 FMT 3D0110"));
    d.bms.pylon_42.status=PYLON_OK;
    d.bms.module_mv=50981;d.bms.cell_mv[0]=3397;u.detail_page=1;
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[0],"02  50.981 V") && strstr(bms_view.rows[1],"3397 mV"));
    u.detail_page=0;d.bms.pylon_system_mv=d.bms.module_mv=0;d.bms_protocol=PANEL_BMS_BBJ;
    d.bms.gateway_cell_min_mv=d.bms.gateway_cell_max_mv=0;
    for(unsigned i=0;i<16;i++)d.bms.cell_mv[i]=(uint16_t)(3200+i);
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[0],"电池已连接") && strstr(bms_view.rows[1],"52.45 V"));
    assert(strstr(bms_view.rows[2],"-1.05 A") && strstr(bms_view.rows[3],"78%") && strstr(bms_view.rows[4],"99%"));
    assert(strstr(bms_view.rows[7],"15 mV"));
    const char *battery_hints[6];
    direct_ui_key_hints(&u,&d,battery_hints);
    assert(!strcmp(battery_hints[1],"Prev") && !strcmp(battery_hints[4],"Next"));
    assert(!strcmp(battery_hints[2],"Prev") && !strcmp(battery_hints[3],"Next"));
    direct_ui_key(&u,6,101,&d);assert(u.page==UI_BMS && u.detail_page==1);
    direct_ui_build(&u,&d,&bms_view);assert(strstr(bms_view.rows[1],"01: 3200") && strstr(bms_view.rows[8],"08: 3207"));
    direct_ui_key(&u,6,102,&d);assert(u.detail_page==2);
    direct_ui_build(&u,&d,&bms_view);assert(strstr(bms_view.rows[1],"09: 3208") && strstr(bms_view.rows[8],"16: 3215"));
    d.bms_online=false;direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[0],"已断联") && strstr(bms_view.rows[1],"3208"));
    d.bms_online=true;direct_ui_build(&u,&d,&bms_view);assert(strstr(bms_view.rows[0],"电池已连接"));
    u.detail_page=0;d.inverter_battery=(direct_inverter_battery_t){.valid=7,.online=true,.values={520,(uint16_t)-12,67}};
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[0],"电池已连接") && strstr(bms_view.rows[3],"78%"));
    assert(full_battery_source(&d)==FULL_BATTERY_DIRECT && full_battery_pages(&d)==3);
    direct_ui_key(&u,DIRECT_KEY_RIGHT,102,&d);assert(u.detail_page==1);
    direct_ui_key(&u,DIRECT_KEY_LEFT,102,&d);assert(u.detail_page==0);
    direct_ui_build(&u,&d,&bms_view);assert(!strstr(bms_view.rows[0],"直连") && strstr(bms_view.rows[3],"78%"));
    e=direct_ui_key(&u,DIRECT_KEY_ENTER,102,&d);assert(e.action==UI_ACT_NONE && u.page==UI_BMS_PROTOCOL);
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[0],"自动识别") && bms_view.selected==0);
#ifdef PANEL_BMS_GATEWAY_ENABLED
    assert(!strstr(bms_view.rows[3],"逆变器电池协议"));
    d.bms_protocol=PANEL_BMS_CSERGY;
    d.bms_gateway_state=PANEL_BMS_GATEWAY_READY;
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[5],"辰烁") && strstr(bms_view.rows[6],"电池联动"));
    const direct_ui_page_t previous_parent=u.parent_page;
    u.parent_page=UI_CONFIG;
    snprintf(d.inverter_bms_protocol,sizeof(d.inverter_bms_protocol),"未读到");
    direct_ui_build(&u,&d,&bms_view);
    assert(!strcmp(bms_view.rows[3],"设置逆变器协议"));
    assert(!strcmp(bms_view.rows[6],"逆变器电池协议: 未读到"));
    d.bms_detection=PANEL_BMS_DETECT_RUNNING;
    direct_ui_key(&u,DIRECT_KEY_UP,102,&d);
    assert(u.selected==3);
    e=direct_ui_key(&u,DIRECT_KEY_ENTER,102,&d);
    assert(e.action==FULL_UI_OPEN_MODBUS && e.index==PANEL_PAGE_SETTINGS && e.value==PANEL_SETTING_GROUP_BMS);
    assert(panel_setting(panel_setting_group_index(e.value,0))->address==0x411e);
    d.bms_detection=PANEL_BMS_DETECT_IDLE;u.selected=0;
    panel_snapshot_t inverter={.config.profile_override=PANEL_PROFILE_3KU};
    panel_setting_format(&inverter,0x411e,0,d.inverter_bms_protocol,sizeof(d.inverter_bms_protocol));
    direct_ui_build(&u,&d,&bms_view);
    assert(!strcmp(bms_view.rows[6],"逆变器电池协议: 关闭"));
    panel_setting_format(&inverter,0x411e,4,d.inverter_bms_protocol,sizeof(d.inverter_bms_protocol));
    direct_ui_build(&u,&d,&bms_view);
    assert(!strcmp(bms_view.rows[6],"逆变器电池协议: 派能 PYL"));
    assert(!strcmp(bms_view.rows[8],"派能: 收16 回15 码91"));
    d.gateway_inverter_bms=PANEL_INVERTER_BMS_ONLINE;
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[7],"BMS在线"));
    d.gateway_inverter_bms=PANEL_INVERTER_BMS_OFFLINE;
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[7],"BMS离线"));
    d.gateway_inverter_bms=PANEL_INVERTER_BMS_UNKNOWN;
    u.parent_page=previous_parent;
    d.inverter_bms_protocol[0]=0;
    direct_ui_build(&u,&d,&bms_view);
    assert(!strcmp(bms_view.rows[5],"电池协议: 辰烁"));
    d.bms_gateway_state=PANEL_BMS_GATEWAY_IDLE;
    d.usb_mode_ready=false;
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[6],"采集器未就绪"));
    d.usb_mode_ready=true;
    d.bms_online=false;d.bms_no_reply=true;
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[6],"电池无有效应答"));
    d.bms_online=true;d.bms_no_reply=false;
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[6],"等待配置确认"));
    d.gateway_2ku=true;
    d.bms_age_ms=2000;direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[3],"数据已过期"));
    d.bms_age_ms=1999;direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[3],"通信正常"));
    strcpy(d.gateway_command_reply[1],"91");strcpy(d.gateway_command_reply[2],"00");
    direct_ui_build(&u,&d,&bms_view);
    assert(!strcmp(bms_view.rows[4],"应答: 61:-- 62:91 63:00"));
    assert(!strcmp(bms_view.rows[6],"2KU BMS丢失: --"));
    assert(!strcmp(bms_view.rows[8],"TX19 --: 61- 62- 63-"));
    memcpy(d.gateway_pad_result,"+XT",3);d.gateway_pad_baud=9601;
    d.gateway_wiring=PANEL_GATEWAY_SWAP;
    direct_ui_build(&u,&d,&bms_view);
    assert(!strcmp(bms_view.rows[8],"TX18 9601: 61+ 62X 63T"));
    u.parent_page=UI_CONFIG;
    direct_ui_build(&u,&d,&bms_view);
    assert(!strcmp(bms_view.rows[8],"TX18 9601: 61+ 62X 63T"));
    u.parent_page=previous_parent;d.gateway_wiring=0;
    d.gateway_loss_known=true;d.gateway_loss=true;
    direct_ui_build(&u,&d,&bms_view);
    assert(!strcmp(bms_view.rows[6],"2KU BMS丢失: 是"));
    d.gateway_loss=false;
    direct_ui_build(&u,&d,&bms_view);
    assert(!strcmp(bms_view.rows[6],"2KU BMS丢失: 否"));
    d.gateway_2ku=false;
    memset(d.gateway_command_reply,0,sizeof(d.gateway_command_reply));
    d.bms_protocol=PANEL_BMS_BBJ;
    direct_ui_key(&u,DIRECT_KEY_UP,102,&d);
    assert(u.selected==2);
    e=direct_ui_key(&u,DIRECT_KEY_ENTER,102,&d);
    assert(e.action==FULL_UI_OPEN_MODBUS && e.index==PANEL_PAGE_SETTINGS && e.value==2);
    direct_ui_key(&u,DIRECT_KEY_DOWN,102,&d);
#endif
    e=direct_ui_key(&u,DIRECT_KEY_ENTER,102,&d);assert(e.action==FULL_UI_DETECT_BMS);
    d.bms_detection=PANEL_BMS_DETECT_RUNNING;
    e=direct_ui_key(&u,DIRECT_KEY_ENTER,102,&d);assert(e.action==UI_ACT_NONE);
    direct_ui_key(&u,DIRECT_KEY_DOWN,103,&d);assert(u.selected==1);
    assert(direct_ui_key(&u,DIRECT_KEY_ENTER,104,&d).action==UI_ACT_NONE && !u.editing);
    direct_ui_key(&u,DIRECT_KEY_UP,105,&d);assert(u.selected==0);
    d.bms_detection=PANEL_BMS_DETECT_MISSING;
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[4],"未识别"));
    d.bms_detection=PANEL_BMS_DETECT_IDLE;
    direct_ui_key(&u,DIRECT_KEY_DOWN,102,&d);
    direct_ui_key(&u,DIRECT_KEY_ENTER,102,&d);assert(u.editing);
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[0],"比比赞") && strstr(bms_view.rows[1],"辰烁") &&
           !strcmp(bms_view.rows[2],"嘉佰达") && !strcmp(bms_view.rows[3],"派能") && bms_view.selected==0);
    d.language_zh=false;direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[0],"BBJ") && !strcmp(bms_view.rows[1],"CSERGY") &&
           !strcmp(bms_view.rows[2],"JBD") && !strcmp(bms_view.rows[3],"Pylon"));
    d.language_zh=true;direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[4],"通信正常"));
    d.bms_received=false;d.bms_online=false;
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[4],"正在检测")); /* Inverter data must not mark UART1 online. */
    d.bms_no_reply=true;direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[4],"无有效应答"));
    d.bms_no_reply=false;d.bms_received=true;direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[4],"已断联"));
    d.bms_online=true;
    direct_ui_key(&u,DIRECT_KEY_DOWN,102,&d);
    e=direct_ui_key(&u,DIRECT_KEY_ENTER,102,&d);assert(e.action==FULL_UI_SAVE_BMS_PROTOCOL && e.value==PANEL_BMS_CSERGY);
    direct_ui_key(&u,DIRECT_KEY_DOWN,102,&d);
    e=direct_ui_key(&u,DIRECT_KEY_ENTER,102,&d);assert(e.action==FULL_UI_SAVE_BMS_PROTOCOL && e.value==PANEL_BMS_JBD_A14);
    direct_ui_key(&u,DIRECT_KEY_DOWN,102,&d);
    e=direct_ui_key(&u,DIRECT_KEY_ENTER,102,&d);assert(e.action==FULL_UI_SAVE_BMS_PROTOCOL && e.value==PANEL_BMS_PYLON);
    direct_ui_key(&u,DIRECT_KEY_DOWN,102,&d);
    e=direct_ui_key(&u,DIRECT_KEY_ENTER,102,&d);assert(e.action==FULL_UI_SAVE_BMS_PROTOCOL && e.value==PANEL_BMS_BBJ);
    direct_ui_key(&u,DIRECT_KEY_BACK,102,&d);assert(u.page==UI_BMS_PROTOCOL && !u.editing);
    direct_ui_key(&u,DIRECT_KEY_BACK,102,&d);assert(u.page==UI_BMS);
    u.detail_page=0;d.inverter_battery.online=false;direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[0],"电池已连接") && strstr(bms_view.rows[3],"78%"));
    d.bms_online=false;direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[0],"上次数据") && strstr(bms_view.rows[3],"78%"));
    /* Legacy inverter caches cannot create a second battery or an online pack. */
    d.inverter_battery.online=true;d.bms_received=false;d.bms_online=false;
    direct_ui_build(&u,&d,&bms_view);
    assert(full_battery_source(&d)==FULL_BATTERY_NONE && full_battery_pages(&d)==1);
    assert(strstr(bms_view.rows[0],"电池未连接") && !strstr(bms_view.rows[1],"52.0"));
    d.bms_received=true;d.bms_online=true;d.bms.voltage_10mv=327670;
    direct_ui_build(&u,&d,&bms_view);
    assert(strstr(bms_view.rows[0],"电池未连接") && !strstr(bms_view.rows[1],"3276"));
    d.bms.voltage_10mv=5245;d.bms_protocol=PANEL_BMS_CSERGY;d.bms.cell_mv[31]=3400;
    assert(full_battery_pages(&d)==5);
    d.bms.cell_mv[31]=0;assert(full_battery_pages(&d)==3);
    u.parent_page=UI_PARAMETERS;
    e=direct_ui_key(&u,DIRECT_KEY_BACK,103,&d);
    assert(e.action==FULL_UI_OPEN_MODBUS && e.index==PANEL_PAGE_DETAIL_GROUPS && e.value==3);
    assert(u.parent_page==UI_HOME);
    direct_ui_key(&u,1,103,&d);assert(u.page==UI_HOME);
    d.language_zh=false;d.bms_received=false;d.bms_online=false;
    const char *hints[6];
#if PANEL_FLOW_ONLY
    for(unsigned old=0;old<PANEL_FOCUS_COUNT;old++){
        d.home_focus=old;direct_ui_init(&u);
        direct_ui_key_hints(&u,&d,hints);assert(!strcmp(hints[5],"Open"));
        direct_ui_key(&u,DIRECT_KEY_UP,100,&d);
        assert(u.page==UI_HOME && u.selected==PANEL_FLOW_SETTINGS);
        direct_ui_key(&u,DIRECT_KEY_ENTER,101,&d);assert(u.page==UI_MENU);
        direct_ui_key(&u,DIRECT_KEY_BACK,102,&d);assert(u.page==UI_HOME && u.selected==PANEL_FLOW_SETTINGS);
    }
#else
    direct_ui_init(&u);e=direct_ui_key(&u,4,100,&d);
    assert(e.action==FULL_UI_OPEN_MODBUS && e.index==PANEL_PAGE_ALARMS);
    direct_ui_init(&u);e=direct_ui_key(&u,5,100,&d);
    assert(e.action==FULL_UI_OPEN_MODBUS && e.index==PANEL_PAGE_DETAILS && e.value==0);
    e=direct_ui_key(&u,3,101,&d);
    assert(e.action==FULL_UI_OPEN_MODBUS && e.value==PANEL_DETAIL_PAGES-1);
    direct_ui_key_hints(&u,&d,hints);
    assert(!strcmp(hints[2],"Modes") && !strcmp(hints[3],"Grid"));
#endif
    direct_ui_key(&u,2,102,&d);assert(u.page==UI_MENU && u.selected==0);
    direct_ui_key(&u,DIRECT_KEY_DOWN,103,&d);assert(u.selected==3);
    direct_ui_key(&u,DIRECT_KEY_RIGHT,104,&d);assert(u.selected==4);
    direct_ui_key(&u,DIRECT_KEY_UP,105,&d);assert(u.selected==2);
    direct_ui_key(&u,DIRECT_KEY_LEFT,106,&d);assert(u.selected==0);
    const uint8_t neighbours[4][5]={{0,1,2,0,2},{1,1,0,1,3},{3,1,4,3,4},{2,0,2,4,4}};
    for(unsigned i=0;i<5;i++)for(uint8_t key=3;key<=6;key++){
        u.page=UI_MENU;u.selected=(uint8_t)i;
        direct_ui_key(&u,key,107,&d);
        assert(u.selected==neighbours[key-3][i]);
    }
    const unsigned selections[]={0,1,2,3,4,5,6};
    const direct_ui_page_t pages[]={UI_APPEARANCE,UI_TIME,UI_HELP,UI_PHONE_SETUP,UI_UPGRADE,UI_WIFI,UI_BMS_PROTOCOL};
    for(unsigned i=0;i<7;i++){
        direct_ui_init(&u);u.page=UI_SUBMENU;u.menu_selected=4;u.selected=(uint8_t)selections[i];
        direct_ui_key(&u,2,100,&d);assert(u.page==pages[i]);
    }
    direct_ui_key(&u,DIRECT_KEY_BACK,100,&d);assert(u.page==UI_SUBMENU && u.selected==6);
    direct_ui_init(&u);u.page=UI_UPGRADE;u.parent_page=UI_SUBMENU;
    d.ota_busy=true;d.ota.state=OTA_STATE_RECEIVING;
    e=direct_ui_key(&u,2,101,&d);assert(e.action==UI_ACT_NONE&&u.confirm);
    e=direct_ui_key(&u,1,102,&d);assert(e.action==UI_ACT_NONE&&!u.confirm&&u.page==UI_UPGRADE);
    direct_ui_key(&u,2,103,&d);
    e=direct_ui_key(&u,2,104,&d);assert(e.action==UI_ACT_OTA_CANCEL&&!u.confirm);
    d.ota.state=OTA_STATE_INSTALLING;
    e=direct_ui_key(&u,1,105,&d);assert(e.action==UI_ACT_NONE&&u.page==UI_UPGRADE);
    d.ota_busy=false;d.ota.state=OTA_STATE_SUCCEEDED;
    direct_ui_key(&u,1,106,&d);assert(u.page==UI_SUBMENU);
    direct_ui_init(&u);u.page=UI_SUBMENU;u.menu_selected=4;u.selected=1;
    d.clock_valid=true;d.year=2026;d.month=11;d.day=3;d.timezone_minutes=330;
    direct_ui_key(&u,2,107,&d);assert(u.page==UI_TIME&&!u.editing);
    u.selected=6;direct_ui_key(&u,DIRECT_KEY_LEFT,108,&d);assert(u.time_fields[6]==345);
    e=direct_ui_key(&u,2,109,&d);assert(e.action==UI_ACT_SET_TIME&&e.value==0);
    u.selected=4;direct_ui_key(&u,DIRECT_KEY_LEFT,110,&d);
    e=direct_ui_key(&u,2,111,&d);assert(e.action==UI_ACT_SET_TIME&&e.value==1);
    uint8_t metadata[DIRECT_FW_METADATA_SIZE]={'C','S','I','V',1,0,DIRECT_FW_DEVICE,0};
    memcpy(metadata+8,"CS-MB-PANEL",11);
    assert(direct_ota_image_identity_matches(metadata,sizeof(metadata),DIRECT_FW_DEVICE));
    assert(!direct_ota_image_identity_matches(metadata,sizeof(metadata),DIRECT_FW_FACTORY));
    memset(metadata+8,0,sizeof(metadata)-8);memcpy(metadata+8,"CS-L10-6K2",10);
    assert(!direct_ota_image_identity_matches(metadata,sizeof(metadata),DIRECT_FW_DEVICE));
    memset(metadata,0,sizeof(metadata)); /* Minimal v0.1 has no product metadata. */
    assert(!direct_ota_image_identity_matches(metadata,sizeof(metadata),DIRECT_FW_DEVICE));
    /* Allow three additional independent SOC readbacks within the snapshot budget. */
    assert(sizeof(panel_snapshot_t)-sizeof(((panel_snapshot_t *)0)->setting_reads)<2128);
    direct_ui_init(&u);u.page=UI_HELP;direct_ui_view_t view;
    direct_ui_build(&u,&d,&view);
    assert(!strcmp(view.rows[0],"CS-MB-PANEL"));
    assert(strstr(view.rows[4],"Wi-Fi") && strstr(view.rows[5],"Cloud"));
    assert(!strcmp(view.rows[6],"Font: MiSans"));
    d.language_zh=true;
    direct_ui_build(&u,&d,&view);
    assert(!strcmp(view.rows[6],"字体: MiSans"));
    d.language_zh=false;
    u.menu_selected=4;
    direct_ui_key(&u,DIRECT_KEY_LEFT,110,&d);assert(u.detail_page==0);
    direct_ui_key(&u,DIRECT_KEY_ENTER_BACK,111,&d);assert(u.page==UI_SUBMENU && u.menu_selected==5);
    e=direct_ui_key(&u,DIRECT_KEY_ENTER,112,&d);
    assert(e.action==FULL_UI_OPEN_MODBUS && e.index==PANEL_PAGE_SETTING_GROUPS);
    direct_ui_key(&u,DIRECT_KEY_BACK,113,&d);assert(u.page==UI_HELP && u.menu_selected==4);
    assert(direct_board_gpio_allowed(8,DIRECT_PIN_LCD_DC));
    assert(!direct_board_gpio_allowed(8,DIRECT_PIN_OTHER));
    assert(direct_board_gpio_allowed(2,DIRECT_PIN_KEY_DATA));
    assert(!direct_board_gpio_allowed(2,DIRECT_PIN_OTHER));
    assert(!direct_board_gpio_allowed(9,DIRECT_PIN_OTHER));
    assert(direct_board_gpio_allowed(9,DIRECT_PIN_LED_DATA));
    assert(!direct_board_gpio_allowed(9,DIRECT_PIN_LCD_DC));
    assert(full_write_result(PANEL_WRITE_CONFIRMED,true)==0);
    assert(full_write_result(PANEL_WRITE_CONFIRMED,false)==FULL_WRITE_UNCONFIRMED);
    assert(full_write_result(PANEL_WRITE_PROCESSED,true)==FULL_WRITE_UNCONFIRMED);
    assert(full_write_result(PANEL_WRITE_PROTOCOL_ACCEPTED,true)==FULL_WRITE_PROTOCOL_ACCEPTED);
    assert(full_write_result(PANEL_WRITE_PROTOCOL_ACCEPTED,false)==FULL_WRITE_UNCONFIRMED);
    assert(full_write_result(PANEL_WRITE_UNCERTAIN,true)==FULL_WRITE_UNCONFIRMED);
    assert(full_write_result(PANEL_WRITE_REJECTED,true)!=FULL_WRITE_UNCONFIRMED);
    u.page=UI_REVIEW;u.pending=true;
    direct_ui_write_result(&u,FULL_WRITE_UNCONFIRMED);
    assert(!u.pending && !strcmp(u.message,"Result unconfirmed"));
    direct_ui_init(&u);u.page=UI_SUBMENU;u.menu_selected=4;u.selected=0;
    direct_ui_key(&u,2,100,&d);assert(u.page==UI_APPEARANCE);
    direct_ui_key(&u,5,101,&d);direct_ui_key(&u,5,102,&d);assert(u.selected==2);
    direct_ui_key_hints(&u,&d,hints);
    assert(!strcmp(hints[1],"+") && !strcmp(hints[4],"-") && !strcmp(hints[5],"Save"));
    e=direct_ui_key(&u,DIRECT_KEY_RIGHT,103,&d);panel_display_settings_t prefs;
    assert(e.action==UI_ACT_APPEARANCE_PREVIEW && panel_display_unpack(e.index,&prefs) && prefs.brightness==90);
    direct_ui_key(&u,5,104,&d);
#if defined(PANEL_USB_UNIFIED_RELEASE) && !defined(PANEL_FLOW_TRIAL)
    assert(u.time_fields[1]==4 && panel_display_timeout_ms(prefs)==300000);
    const unsigned longer_timeout=5; /* 300 -> 600 s */
#else
    assert(u.time_fields[1]==2 && panel_display_timeout_ms(prefs)==60000);
    const unsigned longer_timeout=3; /* 60 -> 120 s */
#endif
    e=direct_ui_key(&u,DIRECT_KEY_LEFT,105,&d);
    assert(panel_display_unpack(e.index,&prefs) && prefs.timeout_index==longer_timeout);
    direct_ui_key(&u,5,106,&d);assert(u.selected==4);
    e=direct_ui_key(&u,2,107,&d);assert(e.action==UI_ACT_APPEARANCE_SAVE);
    assert(panel_display_unpack(e.index,&prefs) && prefs.brightness==90 && prefs.timeout_index==longer_timeout);
    assert(direct_ui_key(&u,1,108,&d).action==UI_ACT_APPEARANCE_CANCEL);
    d.valid[15]=true;d.config[15]=0;
    direct_ui_key(&u,2,109,&d);assert(u.page==UI_APPEARANCE && u.time_fields[1]==0);
    bool original_theme=u.appearance_theme;
    e=direct_ui_key(&u,2,110,&d);
    assert(e.action==UI_ACT_APPEARANCE_SAVE && u.selected==0 && u.appearance_theme==original_theme);
    puts("PASS full routes: original menus/phone/theme/clock/OTA, Modbus, cross-product OTA rejection, compact RAM");
}
