"""Exercise the production BLE snapshot and aux API with fake bus and clock."""
from pathlib import Path
import re
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
sdk = Path('D:/.espressif/v5.5.4/esp-idf/components/json/cJSON')
shared = root.parent / 'esp32_direct'
body = (root / 'full/panel_ble_aux.c').read_text(encoding='utf-8')
body = re.sub(r'^#include "[^\n]+"\s*$', '', body, flags=re.M)
uart = (root / 'full/bms_gateway_soft_uart.c').read_text(encoding='utf-8')
reply = uart[uart.index('        atomic_fetch_add(&s_pylon_queries, 1);'):uart.index('\n    }\n}', uart.index('        atomic_fetch_add(&s_pylon_queries, 1);'))]
publish = uart[uart.index('static void publish_rx_trace('):uart.index('static void capture_rx_run(')]
decode = uart[uart.index('        uint8_t address = 0;'):uart.index('        if (rx.error) continue;')]
stats = uart[uart.index('panel_gateway_stats_t panel_usb_gateway_stats('):uart.index('void panel_usb_mode_write_log(')]
fixture = r'''
#include "cJSON.h"
#include "panel_types.h"
#include "panel_catalog.h"
#include "panel_ui.h"
#include "panel_health.h"
#include "panel_energy.h"
#define MALLOC_CAP_8BIT 1
static unsigned esp_reset_reason(void){return 3;}
static unsigned esp_get_minimum_free_heap_size(void){return 16384;}
static unsigned heap_caps_get_largest_free_block(unsigned cap){return 8192*cap;}
bool panel_health_read(panel_health_t *h){
    *h=(panel_health_t){.point={[1]={.present=true,.faults=4,.ms=700,.valid=2}}};return true;
}
void panel_runtime_info(panel_runtime_info_t *r){
 *r=(panel_runtime_info_t){.boot=22,.count=2,.reasons={3,1},.main_stack=1400,.bridge_stack=900,
 .bms_stack=720,.heap=30890,.block=20980,.durable=true};
}
bool panel_fault_history(unsigned i,panel_fault_record_t *out){
 *out=(panel_fault_record_t){.boot=20,.address=1,.context=7,.point={[1]={.present=true,.ms=67000,.faults=4}}};
 return i==0;
}
bool panel_energy_get(unsigned ago,panel_energy_day_t *d){
    *d=(panel_energy_day_t){.day=20000,.seconds=900,.pv_wh=20};return !ago;
}
#include "panel_preferences.h"
#include "panel_bms_protocol.h"
#include "direct_protocol.h"
#include "ble_ct_cmd.h"
#include <assert.h>
#include <time.h>
#include <sys/time.h>
#include <stdio.h>
#include <string.h>

static uint16_t full_alarm_local_active(void){return 0x200;}
static panel_snapshot_t live;
static direct_bms_measurement_t pack;
static uint32_t pack_age;
static bool have_pack, connected, busy, write_fail;
static unsigned notifications, updates;
static char json[600], g_device_sn[] = "MB00001122334455";
static panel_preferences_t stored = {.alarm=1,.buzzer=1,.blank=1,
    .timezone=480,.style=2,.display={100,2},.feedback={24,3}};

static panel_snapshot_t *panel_ble_snapshot(void) { return &live; }
static bool panel_ble_read_uint(const cJSON *params,const char *key,uint32_t max,uint32_t *out) {
    const cJSON *item=cJSON_GetObjectItemCaseSensitive(params,key);
    if(!cJSON_IsNumber(item) || !(item->valuedouble>=0 && item->valuedouble<=max))return false;
    *out=(uint32_t)item->valuedouble;
    return item->valuedouble==*out;
}
static bool panel_ble_english(const cJSON *params) {
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(params,"en"));
}
static bool direct_bms_get_snapshot(direct_bms_measurement_t *b,uint32_t *age) {
    *b=pack;*age=pack_age;return have_pack;
}
static bool ota_service_is_busy(void) { return busy; }
static bool ble_prov_is_connected(void) { return connected; }
static int64_t esp_timer_get_time(void) { return (int64_t)live.now_ms*1000; }
static void ble_ct_telemetry_notify(const char *text,uint16_t len) {
    assert(len<sizeof(json));memcpy(json,text,len);json[len]=0;++notifications;
}
bool panel_preferences_get(panel_preferences_t *p) { *p=stored;return true; }
bool panel_preferences_reset(void) { return !write_fail; }
bool panel_preferences_update(const panel_preferences_t *p,unsigned mask) {
    ++updates;
    if(write_fail)return false;
    assert(mask==PANEL_PREF_BRIGHTNESS);
    stored.display.brightness=p->display.brightness;
    return true;
}
static void full_ui_reload_local_preferences(void) {}
bool panel_bms_protocol_set(panel_bms_protocol_t p) { return p==PANEL_BMS_CSERGY; }
bool panel_bms_detect_start(void) { return true; }
panel_bms_protocol_t panel_bms_protocol_get(void) { return PANEL_BMS_CSERGY; }
panel_bms_detection_t panel_bms_detection(void) { return PANEL_BMS_DETECT_MATCHED; }
bool panel_ui_view(const panel_ui_t *u,const panel_snapshot_t *s,panel_view_t *out) {
    (void)s;memset(out,0,sizeof(*out));
    strcpy(out->title,u->language_en?"Battery":"电池");
    strcpy(out->rows[0],u->language_en?"Battery voltage":"电池电压");
    if (u->have_live_soc) {
        strcpy(out->rows[2],"SOC");
        snprintf(out->values[2],sizeof(out->values[2]),"%u.%u %%",
                 u->live_soc_tenths/10,u->live_soc_tenths%10);
    }
    return true;
}
static struct tm *test_gmtime_r(const time_t *time,struct tm *result) {
    const struct tm *value=gmtime(time);
    if(!value)return NULL;
    *result=*value;
    return result;
}
static int test_settimeofday(const struct timeval *t,void *z) {(void)t;(void)z;return 0;}
#define gmtime_r test_gmtime_r
#define settimeofday test_settimeofday
#ifdef PANEL_BMS_GATEWAY_ENABLED
#include "panel_usb_mode.h"
#include "bms_gateway_codec.h"
#include <stdatomic.h>
static atomic_uint s_rx_captures,s_rx_retries,s_pylon_queries,s_pylon_replies,s_pylon_reply_code;
static atomic_uint s_tx_failures[PANEL_GATEWAY_TX_RESULT_COUNT];
static panel_gateway_rx_trace_t s_rx_trace;
static char s_management[11];
static uint8_t s_management_status;
static int64_t s_management_us;
static panel_gateway_61_t s_analog;
static int64_t s_command_us[3];
static char s_command_reply[3][3],s_pad_result[3];
static uint16_t s_pad_baud[3];
static bool rx_enabled=true;
static char probe_finish(const uint8_t *wire,size_t length,bool *enabled,uint16_t *baud){
 assert(*enabled && length>=18 && wire[0]=='~');*baud=9600;return '+';
}
static panel_usb_mode_t s_preference=PANEL_USB_COLLECTOR;
static panel_usb_mode_t s_mode=PANEL_USB_COLLECTOR;
static bms_gateway_station_t station;
static bool permitted=true;
static panel_gateway_tx_result_t tx_result;
#define portENTER_CRITICAL(x) ((void)0)
#define portEXIT_CRITICAL(x) ((void)0)
static const char *missing_reason="DETECT";
bool panel_bms_gateway_snapshot(direct_bms_measurement_t *b,uint32_t *age,const char **reason){
 *reason=have_pack?NULL:missing_reason;return direct_bms_get_snapshot(b,age);
}
bool panel_bus_gateway_permitted(const direct_bms_measurement_t *sample){assert(sample);return permitted;}
panel_usb_mode_t panel_usb_mode_get(void){return PANEL_USB_COLLECTOR;}
panel_usb_mode_t panel_usb_mode_preference(void){return s_preference;}
panel_bms_gateway_state_t panel_bus_bms_gateway_state(void){return PANEL_BMS_GATEWAY_READY;}
static panel_gateway_tx_result_t transmit_reply(uint8_t *data,size_t length){
    assert(data[0]=='~' && length>=18);return tx_result;
}
PUBLISH_BODY
static bool capture(const char *frame){
    bms_gateway_rx_t rx={.length=strlen(frame)};
    memcpy(rx.frame,frame,rx.length);
    panel_gateway_rx_trace_t trace={0};
    DECODE_BODY
    return command!=0;
}
static void emit(uint8_t command){
    uint8_t address=0x12,reply[PANEL_COLLECTOR_MAX_REPLY];
    REPLY_BODY
}
STATS_BODY
#endif
SOURCE

#ifdef PANEL_BMS_GATEWAY_ENABLED
static void check_gateway(int expected,const char *wire){
    cJSON *d=cJSON_CreateObject();
    assert(!panel_ble_aux_read("panel_gateway",NULL,d));
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(d,"status"))==expected);
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(d,"sync"))==PANEL_BMS_GATEWAY_READY);
    const cJSON *w=cJSON_GetObjectItem(d,"wire");
    if(wire)assert(cJSON_IsString(w) && !strcmp(w->valuestring,wire));
    else assert(cJSON_IsNull(w));
    char out[160];assert(cJSON_PrintPreallocated(d,out,sizeof(out),0));
    cJSON_Delete(d);
}
static void gateway_cases(void){
    assert(!capture("~200246610000FDAA\r") && !station.module);
    assert(capture("~201246610000FDAA\r"));
    assert(!capture("~204246610000FDA7\r"));
    assert(s_rx_trace.result==PANEL_GATEWAY_RX_OTHER_ADDRESS && s_rx_trace.address==0x42 && s_rx_trace.command==0x61);
    assert(!capture("~204246610000FDA0\r"));
    assert(s_rx_trace.result==PANEL_GATEWAY_RX_UNMATCHED);
    assert(s_rx_trace.history[6]==0x12 && s_rx_trace.history[7]==0x42);
    for(unsigned i=0;i<7;i++)assert(capture("~201246610000FDAA\r"));
    assert(s_rx_trace.history[0]==0x42 && s_rx_trace.history[7]==0x12);
    assert(capture("~20154661E00212FD2D\r"));
    assert(s_rx_trace.history[0]==0x12 && s_rx_trace.history[7]==0x15);
    live.now_ms+=14999;
    assert(!capture("~200246610000FDAB\r"));
    assert(s_rx_trace.result==PANEL_GATEWAY_RX_OTHER_ADDRESS && s_rx_trace.address==2 && s_rx_trace.command==0x61);
    live.now_ms++;
    assert(capture("~200246610000FDAB\r"));
    assert(capture("~200246620000FDAA\r") && capture("~200246630000FDA9\r"));
    assert(s_rx_trace.result==PANEL_GATEWAY_RX_PYLON && s_rx_trace.address==2 && s_rx_trace.command==0x63);
    assert(!capture("~201246610000FDAA\r") && !capture("~20154661E00212FD2D\r"));
    live.now_ms+=15000;
    assert(capture("~201246610000FDAA\r"));
    live.now_ms=100;have_pack=true;
    pack=(direct_bms_measurement_t){.valid_groups=BMS_PACK|BMS_ALARMS|BMS_LIMITS,
        .voltage_10mv=5200,.charge_max_decivolt=560,.discharge_min_decivolt=440,
        .gateway_charge=401,.gateway_discharge=600,.gateway_permits=0xc0,.soc_percent=50};
    check_gateway(PANEL_GW_NONE,NULL);
    emit(0x63);check_gateway(PANEL_GW_BOTH,"01910258C0");
    live.now_ms+=1999;emit(0x61);check_gateway(PANEL_GW_BOTH,"01910258C0");
    live.now_ms++;check_gateway(PANEL_GW_NONE,NULL);
    pack.voltage_10mv=5600;emit(0x63);check_gateway(PANEL_GW_DISCHARGE,"0000025840");
    pack.voltage_10mv=4400;emit(0x63);check_gateway(PANEL_GW_CHARGE,"0191000080");
    pack.voltage_10mv=4399;emit(0x63);check_gateway(PANEL_GW_VOLTAGE,"0000000000");
    pack.voltage_10mv=5200;pack.gateway_permits=0;emit(0x63);check_gateway(PANEL_GW_DENIED,"0000000000");
    pack.gateway_permits=0xc0;pack.warning=1;emit(0x63);check_gateway(PANEL_GW_FAULT,"0000000000");
    pack.warning=0;pack.valid_groups&=~BMS_ALARMS;emit(0x63);check_gateway(PANEL_GW_ALARMS,"0000000000");
    pack.valid_groups=BMS_PACK;emit(0x63);check_gateway(PANEL_GW_LIMITS,"0000000000");
    pack.valid_groups|=BMS_ALARMS|BMS_LIMITS;
    s_preference=PANEL_USB_AUTO;emit(0x63);check_gateway(PANEL_GW_MODE,"0000000000");
    s_preference=PANEL_USB_COLLECTOR;permitted=false;emit(0x63);check_gateway(PANEL_GW_INVERTER,"0000000000");
    permitted=true;emit(0x63);check_gateway(PANEL_GW_BOTH,"01910258C0");
    tx_result=PANEL_GATEWAY_TX_START_FAILED;emit(0x63);check_gateway(PANEL_GW_TX_FAILED,NULL);
    assert(!strcmp(panel_usb_gateway_stats().command_reply[2],"!!"));
    tx_result=PANEL_GATEWAY_TX_DONE;pack_age=2000;emit(0x63);check_gateway(PANEL_GW_PACK,NULL);
    assert(s_pylon_queries==s_pylon_replies+1);
    pack_age=0;pack.valid_groups=BMS_PACK;emit(0x62);
    live.now_ms+=500;emit(0x63);
    panel_gateway_stats_t codes=panel_usb_gateway_stats();
    assert(!strcmp(codes.command_reply[0],"00") && !strcmp(codes.command_reply[1],"91"));
    assert(codes.pad_baud==9600 && codes.pad_result[1]=='+' && codes.pad_result[2]=='+');
    assert(!strcmp(codes.command_reply[2],"00") && !strcmp(codes.last_reply,"00"));
    live.now_ms+=14500;codes=panel_usb_gateway_stats();
    assert(!codes.command_reply[0][0] && !codes.command_reply[1][0] && !strcmp(codes.command_reply[2],"00"));
    live.now_ms+=500;assert(!panel_usb_gateway_stats().command_reply[2][0]);
    assert(!panel_usb_gateway_stats().pad_baud && !panel_usb_gateway_stats().pad_result[2]);
    assert(codes.analog.ok==1 && !codes.analog.unavailable);
    pack_age=1999;emit(0x61);pack_age=2000;emit(0x61);
    codes=panel_usb_gateway_stats();
    assert(!strcmp(codes.command_reply[0],"91") && codes.pad_result[0]=='+');
    assert(codes.analog.ok==2 && codes.analog.unavailable==1 && codes.analog.stale_ms==2000);
    assert(!strcmp(codes.analog.last_91,"AGE"));
    pack_age=100;emit(0x61);live.now_ms+=15000;codes=panel_usb_gateway_stats();
    assert(!codes.command_reply[0][0] && codes.analog.ok==3 && codes.analog.stale_ms==2000);
    have_pack=false;emit(0x61);codes=panel_usb_gateway_stats();
    assert(codes.analog.unavailable==2 && !strcmp(codes.analog.last_91,"DETECT"));
    have_pack=true;pack.valid_groups=0;emit(0x61);codes=panel_usb_gateway_stats();
    assert(codes.analog.unavailable==3 && !strcmp(codes.analog.last_91,"PACK"));
    tx_result=PANEL_GATEWAY_TX_START_FAILED;emit(0x61);tx_result=PANEL_GATEWAY_TX_DONE;
    assert(panel_usb_gateway_stats().analog.unavailable==3);
    have_pack=false;pack_age=0;pack=(direct_bms_measurement_t){0};
    missing_reason="EMPTY";s_analog=(panel_gateway_61_t){0};
    emit(0x61);assert(!strcmp(panel_usb_gateway_stats().analog.last_91,"INIT"));
    have_pack=true;pack.valid_groups=BMS_PACK;pack.voltage_10mv=1320;pack.soc_percent=50;
    emit(0x61);assert(panel_usb_gateway_stats().analog.ok==1);
    assert(!strcmp(panel_usb_gateway_stats().analog.last_91,"INIT"));
    have_pack=false;emit(0x61);
    assert(!strcmp(panel_usb_gateway_stats().analog.last_91,"EMPTY"));
    have_pack=true;pack.soc_percent=29;emit(0x61);
    assert(!strcmp(panel_usb_gateway_stats().analog.soc_hex,"1D"));
    live.now_ms+=1999;emit(0x63);assert(!strcmp(panel_usb_gateway_stats().analog.soc_hex,"1D"));
    live.now_ms++;assert(!panel_usb_gateway_stats().analog.soc_hex[0]);
    pack.soc_percent=0;emit(0x61);assert(!strcmp(panel_usb_gateway_stats().analog.soc_hex,"00"));
    tx_result=PANEL_GATEWAY_TX_START_FAILED;emit(0x61);assert(!panel_usb_gateway_stats().analog.soc_hex[0]);
    tx_result=PANEL_GATEWAY_TX_DONE;emit(0x61);have_pack=false;emit(0x61);
    assert(!panel_usb_gateway_stats().analog.soc_hex[0]);
    missing_reason="DETECT";pack=(direct_bms_measurement_t){0};
    puts("PASS gateway UART -> BLE: all 13 outcomes, wire values, failed TX, expiry and no refresh on 61");
}
#endif
int main(void) {
#ifdef PANEL_BMS_GATEWAY_ENABLED
    gateway_cases();
#endif
    live.config.profile_override=PANEL_PROFILE_3KU;
    live.now_ms=1000;
    panel_store(&live,0x42,5,1000);
    panel_store(&live,0x81,1,1000);
    panel_store(&live,0x58,0x7fff,1000);
    panel_ble_aux_tick();assert(!notifications);
    connected=true;panel_ble_aux_tick();assert(notifications==1);
    cJSON *root=cJSON_Parse(json);assert(root);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(root,"online")));
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetObjectItem(root,"battery"),"current"))==-0.1);
    assert(cJSON_IsNull(cJSON_GetObjectItem(cJSON_GetObjectItem(root,"ac"),"voltage")));
    cJSON_Delete(root);
    live.now_ms+=999;panel_ble_aux_tick();assert(notifications==1);
    live.now_ms+=5001;panel_ble_aux_tick();assert(notifications==2);
    root=cJSON_Parse(json);assert(cJSON_IsFalse(cJSON_GetObjectItem(root,"online")));
    assert(cJSON_IsNull(cJSON_GetObjectItem(cJSON_GetObjectItem(root,"battery"),"current")));
    cJSON_Delete(root);
    pack.valid_groups=BMS_PACK|BMS_CELLS;
    live.uart_diagnostics.read_ok=97;live.uart_diagnostics.read_failed=3;live.uart_diagnostics.response_ms=26;
    cJSON *diag=cJSON_CreateObject();
    cJSON *alarms=cJSON_CreateObject();
    assert(!panel_ble_aux_read("panel_alarms",NULL,alarms));
    assert(cJSON_GetObjectItem(alarms,"panel_warn")->valueint==0x200);
    cJSON_Delete(alarms);
    assert(!panel_ble_aux_read("panel_diag",NULL,diag));
    assert(cJSON_GetObjectItem(diag,"model"));cJSON_Delete(diag);
    diag=cJSON_CreateObject();
    assert(!panel_ble_aux_read("panel_quality",NULL,diag));
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(diag,"response_ms"))==26);
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(diag,"success_pct"))==97);
    cJSON_Delete(diag);
    cJSON *page=cJSON_Parse("{\"page\":1}");diag=cJSON_CreateObject();
    assert(!panel_ble_aux_read("panel_fault",page,diag));
    assert(cJSON_IsNull(cJSON_GetObjectItem(diag,"battery_v")));
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(diag,"output_v"))==0);
    cJSON_Delete(diag);diag=cJSON_CreateObject();
    assert(!panel_ble_aux_read("panel_health",NULL,diag));
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(diag,"max_block"))==8192);
    cJSON_Delete(diag);diag=cJSON_CreateObject();
    assert(!panel_ble_aux_read("panel_boot",page,diag));
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(diag,"boot"))==21);
    cJSON_Delete(diag);diag=cJSON_CreateObject();
    assert(!panel_ble_aux_read("panel_stacks",NULL,diag));
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(diag,"bridge"))==900);
    cJSON_Delete(diag);diag=cJSON_CreateObject();
    cJSON_AddNumberToObject(page,"index",0);
    assert(!panel_ble_aux_read("panel_history",page,diag));
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(diag,"boot"))==20);
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(diag,"event_ms"))==67000);
    cJSON_Delete(diag);diag=cJSON_CreateObject();
    assert(!strcmp(panel_ble_aux_read("panel_energy",page,diag),"NOT_READY"));
    cJSON_Delete(page);page=cJSON_Parse("{\"page\":0}");
    assert(!panel_ble_aux_read("panel_energy",page,diag));
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(diag,"pv_wh"))==20);
    cJSON_Delete(page);cJSON_Delete(diag);
    have_pack=true;pack.voltage_10mv=5200;pack.current_10ma=-105;
    pack.percent_divisor=10;pack.soc_percent=780;pack.soh_percent=975;
    pack.cell_mv[0]=3200;pack.cell_mv[8]=3300;pack_age=6000;
    cJSON *query=cJSON_Parse("{\"page\":0}");cJSON *data=cJSON_CreateObject();
    assert(!panel_ble_aux_read("panel_battery",query,data));
    assert(cJSON_IsFalse(cJSON_GetObjectItem(data,"online")));
    assert(cJSON_IsNull(cJSON_GetObjectItem(data,"warning")) && cJSON_IsNull(cJSON_GetObjectItem(data,"protection")));
    cJSON *cells=cJSON_GetObjectItem(data,"cells");
    assert(cJSON_GetArraySize(cells)==8 && cJSON_GetNumberValue(cJSON_GetArrayItem(cells,0))==3200);
    assert(cJSON_IsNull(cJSON_GetArrayItem(cells,1)));
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(data,"count"))==9);
    cJSON_Delete(data);cJSON_Delete(query);
    query=cJSON_Parse("{\"page\":1,\"offset\":0,\"en\":true}");data=cJSON_CreateObject();
    assert(!panel_ble_aux_read("panel_metric",query,data));
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(data,"title")),"Battery"));
    assert(cJSON_GetArraySize(cJSON_GetObjectItem(data,"rows"))==1); /* expired */
    cJSON_Delete(data);data=cJSON_CreateObject();
    pack_age=100;pack.soc_percent=290;
    assert(!panel_ble_aux_read("panel_metric",query,data));
    cJSON *socrow=cJSON_GetArrayItem(cJSON_GetObjectItem(data,"rows"),1);
    assert(socrow && !strcmp(cJSON_GetStringValue(cJSON_GetArrayItem(socrow,1)),"29.0 %"));
    pack_age=6000;pack.soc_percent=780;
    cJSON_Delete(data);cJSON_Delete(query);
    live.config.profile_override=PANEL_PROFILE_6KU;
    panel_store(&live,0x42,2,live.now_ms);
    panel_store(&live,0x150,4,live.now_ms);
    pack.charge_max_deciamp=720;pack.charge_max_decivolt=560;
    pack.discharge_min_decivolt=440;
    assert(panel_ble_battery_suggestion(&live,0x4106)==0);
    pack_age=100;
    assert(!panel_ble_battery_suggestion(&live,0x4106));
    pack.valid_groups|=BMS_LIMITS|BMS_ALARMS;
    assert(panel_ble_battery_suggestion(&live,0x4106)==7);
    pack.protection=1;
    assert(panel_ble_battery_suggestion(&live,0x4106)==0);
    pack.protection=0;
    panel_store(&live,0x42,3,live.now_ms);
    assert(panel_ble_battery_suggestion(&live,0x4106)==0);
    assert(panel_ble_aux_write("panel_brightness",9)==BLE_CMD_OUT_OF_RANGE && updates==0);
    busy=true;assert(panel_ble_aux_write("panel_brightness",60)==BLE_CMD_UPGRADE_BUSY);
    busy=false;write_fail=true;
    assert(panel_ble_aux_write("panel_brightness",60)==BLE_WRITE_SAVE_FAILED);
    assert(!panel_ble_aux_take_preferences_changed());
    write_fail=false;assert(panel_ble_aux_write("panel_brightness",60)==BLE_CMD_OK);
    assert(stored.display.brightness==60 && panel_ble_aux_take_preferences_changed());
    have_pack=false;live.now_ms+=1100;
    live.detected_profile=live.config.profile_override=PANEL_PROFILE_6KU;
    panel_store(&live,0x38,1,live.now_ms);panel_store(&live,0x39,0x10,live.now_ms);
    panel_store(&live,0x41,2,live.now_ms);panel_store(&live,0x42,3,live.now_ms);
    panel_store(&live,0x48,0,live.now_ms);panel_store(&live,0x190,4,live.now_ms);
    panel_store(&live,0x84,29,live.now_ms);panel_store(&live,0x8a,29,live.now_ms);
    panel_ble_aux_tick();root=cJSON_Parse(json);assert(root);
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetObjectItem(root,"battery"),"soc"))==29);
    cJSON_Delete(root);
    puts("PASS BLE panel telemetry and preferences: freshness, sign, sentinels, BMS cells, guarded limits and committed save");
}
'''
source = root / 'tmp/panel_ble_aux_test.c'
source.write_text(fixture.replace('SOURCE', body).replace('REPLY_BODY',reply).replace('STATS_BODY',stats).replace('PUBLISH_BODY',publish).replace('DECODE_BODY',decode), encoding='utf-8')
exe = source.with_suffix('.exe')
includes = [sdk, root/'main', root/'full', shared/'main/direct', shared/'components/ble_ct']
for flags in ([], ['-DPANEL_BMS_GATEWAY_ENABLED=1', '-DPANEL_USB_UNIFIED_RELEASE=1',
                   str(root/'full/bms_gateway_codec.c'), str(root/'main/panel_modbus.c')]):
    subprocess.run([sys.argv[1], *flags, '-std=c11', '-Wall', '-Wextra', '-Werror',
    *[f'-I{path}' for path in includes], str(source), str(sdk/'cJSON.c'),
    str(root/'main/panel_model.c'), str(root/'main/panel_catalog.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
