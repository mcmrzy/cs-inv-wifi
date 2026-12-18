#include "panel_ui.h"
#include "panel_alarm.h"
#include "panel_catalog.h"
#include "panel_key_labels.h"
#include "direct_key_codec.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static panel_snapshot_t sample(void)
{
    panel_snapshot_t s = {0};
    s.now_ms = 1000;
    s.config = (panel_config_t){.address=1,.baud=9600,.parity=0,.profile_override=PANEL_PROFILE_6KU};
    const uint16_t regs[] = {0x42,0x50,0x53,0x80,0x81,0x84,0x5b,0xa0,0x150,0x140};
    for (size_t i=0;i<sizeof(regs)/sizeof(regs[0]);i++) {
        assert(panel_store(&s,regs[i],0,1000));
    }
    s.values[panel_slot(0x42)]=3;s.values[panel_slot(0x150)]=4;
    return s;
}
static bool press(panel_ui_t *u,panel_snapshot_t *s,uint8_t key,panel_command_t *c)
{
    panel_ui_sync(u,s);
    return panel_ui_key(u,key,s,c);
}
int main(void)
{
    panel_ui_t u;panel_ui_init(&u);
    panel_snapshot_t s=sample();panel_command_t c={0};panel_view_t a,b;
    s.detected_profile=PANEL_PROFILE_6KU;
    panel_store(&s,0x38,1,1000);panel_store(&s,0x39,0x10,1000);
    panel_store(&s,0x41,2,1000);panel_store(&s,0x48,0,1000);panel_store(&s,0x190,4,1000);
    panel_store(&s,0x84,29,1000);panel_store(&s,0x8a,29,1000);
    panel_ui_view(&u,&s,&a);assert(strstr(a.rows[4],"29.0%"));
    u.page=PANEL_PAGE_DETAILS;u.detail=1;
    panel_ui_view(&u,&s,&a);assert(strstr(a.values[2],"29.0 %"));
    panel_store(&s,0x8a,3,1000);
    panel_ui_view(&u,&s,&a);assert(strstr(a.values[2],"2.9 %"));
    s=sample();panel_ui_init(&u);
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));
    assert(u.page==PANEL_PAGE_MENU);
    /* Menu -> power. First ENTER is only a review, second submits once. */
    for(unsigned i=0;i<3;i++)assert(!press(&u,&s,DIRECT_KEY_DOWN,&c));
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));
    assert(u.page==PANEL_PAGE_POWER);
    panel_store(&s,0x42,2,s.now_ms);
    panel_ui_view(&u,&s,&a);
    assert(a.key_labels[KEY_ENTER]==KEY_INFO);
    panel_store(&s,0x58,0,s.now_ms);
    panel_ui_view(&u,&s,&a);
    assert(!a.power_action && a.key_labels[KEY_ENTER]==KEY_REVIEW);
    assert(!press(&u,&s,DIRECT_KEY_RIGHT,&c) && u.selected==0);
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));
    assert(u.review);
    panel_ui_view(&u,&s,&a);
    assert(a.power_action && a.key_labels[KEY_ENTER]==KEY_SEND && a.key_labels[KEY_BACK]==KEY_CANCEL);
    assert(press(&u,&s,DIRECT_KEY_ENTER,&c));
    assert(c.type==PANEL_CMD_WRITE && c.address==0x4123 && c.value==1 && c.require_opposite_output);
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));
    assert(!press(&u,&s,DIRECT_KEY_RIGHT,&c));
    /* Terminal result for an earlier command must not unlock this one. */
    s.write_state=PANEL_WRITE_CONFIRMED;
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));
    s.command_sequence++;s.command_busy=false;
    panel_result_record(&s,s.command_sequence,PANEL_WRITE_CONFIRMED,0);
    panel_ui_sync(&u,&s);assert(!u.pending);
    panel_ui_view(&u,&s,&a);assert(!strcmp(a.title,"操作结果"));
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && !u.have_result);
    /* Back cancels the review and must never send a command. */
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));
    assert(u.review);
    assert(!press(&u,&s,DIRECT_KEY_BACK,&c));
    assert(!u.review);
    s.now_ms=10000;
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));
    assert(!u.pending);
    /* Real zero is preserved; unknown and stale are separately visible. */
    panel_ui_init(&u);s=sample();
    assert(panel_ui_view(&u,&s,&a));
    assert(strstr(a.rows[1],"0.0V")!=NULL);
    s.now_ms=1100;assert(panel_ui_view(&u,&s,&b));
    assert(memcmp(&a,&b,sizeof(a))==0);
    s.now_ms=10000;assert(panel_ui_view(&u,&s,&b));
    assert(memcmp(&a,&b,sizeof(a))!=0);
    panel_invalidate(&s,0x50);panel_ui_view(&u,&s,&a);
    assert(strstr(a.rows[1],"--")!=NULL);
    /* Communication address cannot wrap to the Modbus broadcast address. */
    panel_ui_init(&u);s=sample();u.page=PANEL_PAGE_COMM;
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));
    assert(u.editing);
    assert(!press(&u,&s,DIRECT_KEY_LEFT,&c) && u.comm_draft.address==2);
    assert(!press(&u,&s,DIRECT_KEY_RIGHT,&c));
    assert(u.comm_draft.address==1);
    for(unsigned i=0;i<300;i++)assert(!press(&u,&s,DIRECT_KEY_LEFT,&c));
    assert(u.comm_draft.address==247);
    assert(!press(&u,&s,DIRECT_KEY_BACK,&c));
    assert(!u.editing && !u.pending);
    /* A failed local configuration save is explicit and unlocks only on its completion. */
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));
    assert(press(&u,&s,DIRECT_KEY_ENTER,&c));
    assert(c.type==PANEL_CMD_CONFIG && c.config.address==1);
    s.command_sequence++;s.write_state=PANEL_WRITE_REJECTED;s.exception=0xff;
    panel_result_record(&s,s.command_sequence,PANEL_WRITE_REJECTED,0xff);
    panel_ui_sync(&u,&s);assert(!u.pending);
    panel_ui_view(&u,&s,&a);assert(strstr(a.footer,"失败")!=NULL);
    /* Read-only search may be cancelled with BACK even while commands are locked. */
    s=sample();panel_ui_init(&u);u.page=PANEL_PAGE_COMM;u.selected=4;
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.review);
    panel_ui_view(&u,&s,&a);assert(strstr(a.rows[6],"暂停")!=NULL);
    assert(!press(&u,&s,DIRECT_KEY_BACK,&c) && !u.review);
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.review);
    assert(press(&u,&s,DIRECT_KEY_ENTER,&c) && c.type==PANEL_CMD_SCAN);
    s.command_sequence++;s.command_busy=true;s.scanning=true;s.scan_address=24;
    assert(!press(&u,&s,DIRECT_KEY_RIGHT,&c));
    assert(press(&u,&s,DIRECT_KEY_BACK,&c) && c.type==PANEL_CMD_SCAN_CANCEL);
    uint32_t scan_sequence=u.pending_sequence;
    panel_ui_submit_failed(&u,c.type);
    assert(u.pending && u.pending_sequence==scan_sequence && u.pending_type==PANEL_CMD_SCAN);
    panel_ui_submitted(&u,++s.command_sequence,c.type);
    assert(!press(&u,&s,DIRECT_KEY_BACK,&c));
    s.command_busy=false;s.scanning=false;s.scan_found=0;
    panel_result_record(&s,s.command_sequence,PANEL_WRITE_IDLE,0);
    panel_ui_sync(&u,&s);assert(!u.pending);
    panel_ui_view(&u,&s,&a);assert(strstr(a.footer,"已停止")!=NULL);
    panel_ui_submit_failed(&u,PANEL_CMD_SCAN);assert(!u.pending);
    panel_ui_view(&u,&s,&a);assert(strstr(a.footer,"未提交")!=NULL);
    /* Deep scan only produces a candidate. Two new presses and a visible
     * review are required to save the panel address. */
    s=sample();panel_ui_init(&u);u.page=PANEL_PAGE_COMM;u.selected=4;
    assert(!press(&u,&s,DIRECT_KEY_DOWN,&c) && u.selected==5);
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.review);
    assert(press(&u,&s,DIRECT_KEY_ENTER,&c) && c.type==PANEL_CMD_SCAN && c.deep_scan);
    s.scan_found=2;s.scan_matches=2;panel_result_record(&s,++s.command_sequence,PANEL_WRITE_IDLE,0);
    panel_ui_sync(&u,&s);assert(!u.pending && !u.review && u.scan_offer==2 && s.config.address==1);
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.review);
    assert(!press(&u,&s,DIRECT_KEY_BACK,&c) && !u.review && !u.scan_offer && s.config.address==1);
    u.scan_offer=2;
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.review);
    assert(press(&u,&s,DIRECT_KEY_ENTER,&c) && c.type==PANEL_CMD_CONFIG && c.config.address==2);
    assert(c.config.baud==s.config.baud && c.config.profile_override==s.config.profile_override && s.config.address==1);
    panel_ui_init(&u);u.page=PANEL_PAGE_COMM;u.selected=5;
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));assert(press(&u,&s,DIRECT_KEY_ENTER,&c));
    s.scan_matches=3;s.scan_found=0;panel_result_record(&s,++s.command_sequence,PANEL_WRITE_IDLE,0);
    panel_ui_sync(&u,&s);assert(!u.scan_offer && !u.review);
    panel_ui_view(&u,&s,&a);assert(strstr(a.rows[6],"1 2"));
    u.scan_offer=2;s.context_generation++;panel_ui_sync(&u,&s);assert(!u.scan_offer);
    /* Distinguish unavailable current-value queries from missing samples. */
    panel_ui_init(&u);u.page=PANEL_PAGE_SETTINGS;s=sample();
    size_t absent=0;
    while(absent<panel_setting_count() && panel_setting(absent)->read_address!=0xffff)absent++;
    assert(absent<panel_setting_count());u.selected=(uint16_t)absent;
    panel_ui_view(&u,&s,&a);
    assert(a.setting_list && strstr(a.values[a.selected],"正在读取")!=NULL);
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.editing);
    panel_ui_view(&u,&s,&a);
    assert(!strcmp(a.values[1],"正在读取") && !strcmp(a.values[2],"--"));
    press(&u,&s,DIRECT_KEY_BACK,&c);
    u.selected=(uint16_t)(panel_setting_find(0x4101)-panel_setting(0));
    panel_ui_view(&u,&s,&a);
    assert(strstr(a.values[a.selected],"正在读取")!=NULL);
    panel_invalidate(&s,0x42);
    panel_ui_view(&u,&s,&a);
    assert(!strcmp(a.values[a.selected],"已断联"));
    panel_store(&s,0x42,3,s.now_ms);
    panel_store(&s,0x02a1,5000,s.now_ms);
    panel_ui_view(&u,&s,&a);
    assert(strstr(a.subtitle,"在线")!=NULL && !strcmp(a.values[a.selected],"50 Hz"));
    u.selected=(uint16_t)(panel_setting_find(0x4107)-panel_setting(0));
    s.config.profile_override=PANEL_PROFILE_4KL;
    panel_ui_view(&u,&s,&a);
    assert(strstr(a.values[a.selected],"正在读取")!=NULL);
    u.have_result=true;u.result_address=0x4100;u.result_value=2;
    u.last_result=PANEL_WRITE_PROTOCOL_ACCEPTED;
    panel_ui_view(&u,&s,&a);
    assert(!a.alert && !strcmp(a.rows[2],"设备已受理") && strstr(a.rows[4],"完成应答"));
    u.last_result=PANEL_WRITE_PROCESSED;
    panel_ui_view(&u,&s,&a);
    assert(a.alert && strstr(a.rows[2],"设置未生效"));
    /* A real 03 value from the R/W address is displayed and seeds the draft,
     * but is labelled as returned data rather than independent confirmation. */
    panel_ui_init(&u);u.page=PANEL_PAGE_SETTINGS;u.setting_group=2;s=sample();
    u.selected=(uint16_t)(panel_setting_find(0x4105)-panel_setting(0));
    s.setting_reads[0]=(panel_setting_read_t){0x4105,20,s.now_ms,PANEL_SETTING_VALUE,false};
    panel_ui_view(&u,&s,&a);assert(a.setting_count==5 && a.setting_addresses[0]==0x4105);
    assert(!strcmp(a.values[0],"20 A"));
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.draft==20 && !u.edit_original_valid);
    panel_ui_view(&u,&s,&a);assert(!strcmp(a.rows[1],"设备返回值") && !strcmp(a.values[1],"20 A"));
    assert(!a.rows[5][0] && a.setting_count==1 && a.setting_addresses[0]==0x4105);
    s.setting_reads[0].state=PANEL_SETTING_EMPTY;
    panel_ui_view(&u,&s,&a);assert(!strcmp(a.values[1],"设备未返回当前值"));
    u.editing=false;u.have_result=true;u.last_result=PANEL_WRITE_UNCERTAIN;
    u.result_address=0x4105;u.result_value=20;u.result_profile=PANEL_PROFILE_6KU;
    s.setting_reads[0].state=PANEL_SETTING_VALUE;s.setting_reads[0].stamp=s.now_ms-PANEL_FRESH_MS-1U;
    panel_ui_view(&u,&s,&a);
    assert(a.result && !a.stale_rows && !a.values[1][0] && strstr(a.footer,"关闭") && !strstr(a.footer,"刷新"));
    u.have_result=false;s.now_ms+=15000;panel_store(&s,0x42,3,s.now_ms);
    panel_ui_view(&u,&s,&a);
    assert(!strcmp(a.values[0],"20 A") && !(a.stale_rows&1) && !strstr(a.footer,"刷新"));
    /* A diagnostic model candidate is not permission to use model voltage limits. */
    panel_ui_init(&u);u.page=PANEL_PAGE_SETTINGS;s=sample();
    s.config.profile_override=PANEL_PROFILE_UNKNOWN;s.detected_profile=PANEL_PROFILE_6KU;
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));assert(!u.editing && !u.pending);
    puts("PASS UI: confirmation, old completion, pending, cancel, stale/zero, address bounds, unknown settings");
    /* Completion belongs to the submitted sequence even if another owner is busy. */
    panel_ui_init(&u);s=sample();u.page=PANEL_PAGE_POWER;
    panel_store(&s,0x42,2,s.now_ms);panel_store(&s,0x58,0,s.now_ms);
    press(&u,&s,DIRECT_KEY_ENTER,&c);assert(press(&u,&s,DIRECT_KEY_ENTER,&c));
    panel_ui_submitted(&u,41,c.type);
    s.command_sequence=42;s.command_busy=true;s.write_state=PANEL_WRITE_REJECTED;
    panel_result_record(&s,41,PANEL_WRITE_CONFIRMED,0);
    panel_ui_sync(&u,&s);assert(!u.pending && strstr(u.message,"设置已生效"));
    s.command_busy=false;press(&u,&s,DIRECT_KEY_DOWN,&c);panel_ui_view(&u,&s,&a);
    assert(!u.have_result && !strstr(a.footer,"回读确认") && !strstr(a.footer,"失败"));
    panel_ui_init(&u);s=sample();u.page=PANEL_PAGE_POWER;u.language_en=true;
    assert(!press(&u,&s,DIRECT_KEY_UP,&c) && u.selected==2);
    panel_ui_view(&u,&s,&a);
    assert(a.selected==2 && !strcmp(a.rows[2],"Disable remote power control"));
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.review);
    assert(!press(&u,&s,DIRECT_KEY_BACK,&c) && !u.review && !u.pending);
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.review);
    assert(press(&u,&s,DIRECT_KEY_ENTER,&c) && c.address==0x4123 && c.value==0);
    /* A later unrelated completion must never finish an unobserved request. */
    u.pending=true;u.pending_sequence=43;s.command_sequence=44;s.command_busy=false;
    panel_result_record(&s,44,PANEL_WRITE_CONFIRMED,0);
    panel_ui_sync(&u,&s);assert(u.pending);
    const uint8_t directions[]={DIRECT_KEY_LEFT,DIRECT_KEY_UP,DIRECT_KEY_DOWN,DIRECT_KEY_RIGHT};
    const uint8_t group_keys[]={KEY_RETURN,KEY_ARROW_LEFT,KEY_UPWARD,KEY_DOWNWARD,KEY_ARROW_RIGHT,KEY_OPEN};
    const uint8_t detail_keys[]={KEY_RETURN,KEY_PREV,KEY_PREV,KEY_NEXT,KEY_NEXT,KEY_INDEX};
    const uint8_t detail_neighbors[PANEL_DETAIL_PAGES][4]={
        {0,0,2,1},{0,1,3,1},{2,0,4,3},{2,1,5,3},
        {4,2,6,5},{4,3,7,5},{6,4,6,7},{6,5,7,7},
    };
    panel_ui_init(&u);s=sample();u.page=PANEL_PAGE_MENU;
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.page==PANEL_PAGE_DETAIL_GROUPS);
    assert(panel_ui_view(&u,&s,&a) && !memcmp(a.key_labels,group_keys,sizeof(group_keys)));
    for(unsigned group=0;group<PANEL_DETAIL_PAGES;group++){
        for(unsigned key=0;key<sizeof(directions);key++){
            u.selected=group;
            assert(!press(&u,&s,directions[key],&c) && u.selected==detail_neighbors[group][key]);
        }
        u.selected=group;
        assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.page==PANEL_PAGE_DETAILS && u.detail==group);
        assert(panel_ui_view(&u,&s,&a) && !memcmp(a.key_labels,detail_keys,sizeof(detail_keys)));
        for(unsigned key=0;key<sizeof(directions);key++){
            u.detail=group;
            unsigned expected=key<2?(group?group-1:0):(group+1<PANEL_DETAIL_PAGES?group+1:group);
            assert(!press(&u,&s,directions[key],&c) && u.detail==expected);
        }
        unsigned detail=u.detail;
        assert(!press(&u,&s,DIRECT_KEY_BACK,&c) && u.page==PANEL_PAGE_DETAIL_GROUPS && u.selected==detail);
    }
    panel_ui_init(&u);s=sample();u.page=PANEL_PAGE_ALARMS;
    for(unsigned reg=0x46;reg<0x4a;reg++)panel_store(&s,reg,0xffff,s.now_ms);
    const uint8_t alarm_keys[]={KEY_RETURN,KEY_PREV,KEY_PREV,KEY_NEXT,KEY_NEXT,KEY_HISTORY};
    const uint8_t page_keys[]={KEY_RETURN,KEY_PREV,KEY_PREV,KEY_NEXT,KEY_NEXT,KEY_NONE};
    u.selected=11;
    assert(panel_ui_view(&u,&s,&a) && strstr(a.title,"12/13") &&
           !memcmp(a.key_labels,alarm_keys,sizeof(alarm_keys)));
    assert(!press(&u,&s,DIRECT_KEY_UP,&c) && u.selected==10);
    assert(!press(&u,&s,DIRECT_KEY_DOWN,&c) && u.selected==11);
    assert(!press(&u,&s,DIRECT_KEY_RIGHT,&c) && u.selected==12);
    assert(!press(&u,&s,DIRECT_KEY_DOWN,&c) && u.selected==12);
    assert(!press(&u,&s,DIRECT_KEY_LEFT,&c) && u.selected==11);
    for(unsigned reg=0x46;reg<0x4a;reg++)panel_store(&s,reg,0x00ff,s.now_ms);
    assert(panel_ui_view(&u,&s,&a) && strstr(a.title,"7/7"));
    assert(!press(&u,&s,DIRECT_KEY_UP,&c) && u.selected==5);
    panel_ui_init(&u);memset(&s,0,sizeof(s));u.page=PANEL_PAGE_ALARMS;
    u.local_alarms=PANEL_ALARM_LOCAL_MASK(PANEL_ALARM_COMM)|PANEL_ALARM_LOCAL_MASK(PANEL_ALARM_STORAGE);
    assert(panel_ui_view(&u,&s,&a) && a.alert && !a.fault_rows);
    assert(strstr(a.rows[2],"4A00") && strstr(a.rows[3],"4A04"));
    u.language_en=true;
    assert(panel_ui_view(&u,&s,&a) && strstr(a.rows[3],"Alarm journal write failed"));
    u.local_alarms=PANEL_ALARM_GRID_BITS;
    assert(panel_ui_view(&u,&s,&a) && strstr(a.rows[5],"Grid underfrequency") &&
           strstr(a.rows[6],"Grid overfrequency"));
    assert(panel_ui_view(&u,&s,&a) && strstr(a.rows[2],"Grid undervoltage") &&
           strstr(a.rows[3],"Grid overvoltage") && strstr(a.rows[4],"Grid power lost"));
    assert(strstr(a.rows[2],"W33 ") && strstr(a.rows[3],"W34 ") && strstr(a.rows[4],"W35 ") &&
           strstr(a.rows[5],"W36 ") && strstr(a.rows[6],"W37 "));
    u.local_alarms=(1U<<PANEL_ALARM_LOCAL_COUNT)-1U;
    assert(!press(&u,&s,DIRECT_KEY_RIGHT,&c) && u.selected==1);
    assert(panel_ui_view(&u,&s,&a) && strstr(a.title,"2/3") && strstr(a.rows[3],"4A06"));
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.page==PANEL_PAGE_ALARM_HISTORY);
    assert(!panel_ui_can_exit(&u,&s,PANEL_PAGE_ALARMS));
    assert(panel_ui_view(&u,&s,&a) && !strcmp(a.rows[2],"No alarm history"));
    const panel_alarm_history_view_t grid_history={.count=1,.entries={{.code=0x4a09,.closed=true}}};
    u.alarm_history=&grid_history;
    assert(panel_ui_view(&u,&s,&a) && strstr(a.rows[2],"W35 Grid power lost") && !strstr(a.rows[2],"4A09"));
    const panel_alarm_history_view_t history={.count=2,.entries={
        {.code=PANEL_ALARM_STORAGE,.occurred=1800000000,.recovered=1800000300,.closed=true},
        {.code=0x5600,.fault=true},
    }};
    u.alarm_history=&history;
    assert(panel_ui_view(&u,&s,&a) && strstr(a.title,"1/2") && !a.alert);
    assert(strstr(a.rows[2],"4A04") && strstr(a.rows[3],"Occurred 2027") && strstr(a.rows[4],"Recovered 2027"));
    assert(!press(&u,&s,DIRECT_KEY_RIGHT,&c) && u.selected==1);
    u.language_en=false;
    assert(panel_ui_view(&u,&s,&a) && strstr(a.title,"2/2") && !strcmp(a.rows[0],"逆变器故障"));
    assert(strstr(a.rows[2],"F01 母线软启故障") && strstr(a.rows[3],"时间未知") && strstr(a.rows[4],"尚未收到恢复"));
    assert(!press(&u,&s,DIRECT_KEY_BACK,&c) && u.page==PANEL_PAGE_ALARMS);
    assert(panel_ui_can_exit(&u,&s,PANEL_PAGE_ALARMS));
    panel_ui_init(&u);s=sample();u.page=PANEL_PAGE_DIAG;
    s.config.wiring=PANEL_WIRING_DIRECT;s.config.parity=2;s.config.baud=19200;
    panel_invalidate(&s,0x42);assert(!panel_online(&s));
    s.uart_diagnostics=(panel_uart_diagnostics_t){.frame=1,.parity=2,.breaks=3,.fifo_overflow=4,
        .buffer_full=5,.crc=6,.nak=7,.exception=8};
    assert(panel_ui_view(&u,&s,&a) && !memcmp(a.key_labels,page_keys,sizeof(page_keys)));
    assert(strstr(a.rows[0],"硬件反相") && strstr(a.rows[4],"CRC 6  NAK 7  EX 8"));
    assert(strstr(a.subtitle,"INV OFF"));
    assert(strstr(a.rows[5],"FRM 1  BRK 3  PAR 2") && strstr(a.rows[6],"FIFO 4  BUF 5"));
    assert(!press(&u,&s,DIRECT_KEY_DOWN,&c) && u.detail==1);
    assert(panel_ui_view(&u,&s,&a) && !memcmp(a.key_labels,page_keys,sizeof(page_keys)));
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && !u.editing);
    assert(!press(&u,&s,DIRECT_KEY_RIGHT,&c) && u.detail==1);
    assert(!press(&u,&s,DIRECT_KEY_UP,&c) && u.detail==0);
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && !u.editing && !u.review && !u.pending);
    panel_ui_init(&u);s=sample();u.page=PANEL_PAGE_MENU;u.selected=2;
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.page==PANEL_PAGE_SETTING_GROUPS);
    assert(panel_ui_view(&u,&s,&a) && !strcmp(a.title,"逆变器设置"));
    assert(!memcmp(a.key_labels,group_keys,sizeof(group_keys)));
    const uint8_t neighbors[PANEL_SETTING_GROUPS][4]={
        {0,0,3,1},{0,1,4,2},{1,2,5,2},
        {3,0,6,4},{3,1,7,5},{4,2,8,5},
        {6,3,6,7},{6,4,7,8},{7,5,8,8},
    };
    for(unsigned group=0;group<PANEL_SETTING_GROUPS;group++){
        for(unsigned key=0;key<sizeof(directions);key++){
            u.selected=group;
            assert(!press(&u,&s,directions[key],&c) && u.selected==neighbors[group][key]);
        }
        u.selected=group;
        assert(!press(&u,&s,DIRECT_KEY_ENTER,&c));
        assert(u.page==PANEL_PAGE_SETTINGS && u.setting_group==group);
        assert(u.selected==panel_setting_group_index(group,0));
        assert(!press(&u,&s,DIRECT_KEY_BACK,&c));
        assert(u.page==PANEL_PAGE_SETTING_GROUPS && u.selected==group);
    }
    u.selected=3;press(&u,&s,DIRECT_KEY_ENTER,&c);
    assert(u.page==PANEL_PAGE_SETTINGS && u.setting_group==3);
    unsigned start=u.selected;
    for(unsigned i=0;i<panel_setting_group_count(3);i++)press(&u,&s,DIRECT_KEY_DOWN,&c);
    assert(u.selected==start);
    press(&u,&s,DIRECT_KEY_BACK,&c);
    assert(u.page==PANEL_PAGE_SETTING_GROUPS && u.selected==3);
    u.selected=0;press(&u,&s,DIRECT_KEY_ENTER,&c);
    assert(panel_ui_view(&u,&s,&a));
    assert(a.key_labels[KEY_LEFT]==KEY_PREV && a.key_labels[KEY_RIGHT]==KEY_NEXT);
    assert(a.key_labels[KEY_UP]==KEY_PREV_ITEM && a.key_labels[KEY_DOWN]==KEY_NEXT_ITEM);
    assert(!press(&u,&s,DIRECT_KEY_RIGHT,&c));
    assert(panel_setting_group_position(0,u.selected)==5);
    assert(!press(&u,&s,DIRECT_KEY_DOWN,&c));
    assert(panel_setting_group_position(0,u.selected)==6);
    assert(!press(&u,&s,DIRECT_KEY_LEFT,&c));
    assert(panel_setting_group_position(0,u.selected)==1);
    /* Battery limits can supply a draft in standby, but never write on entry.
     * A change in the battery limit before confirmation invalidates the draft. */
    panel_ui_init(&u);s=sample();u.page=PANEL_PAGE_SETTINGS;u.setting_group=2;
    u.selected=(uint16_t)(panel_setting_find(0x4106)-panel_setting(0));
    u.battery_limits_page=true;
    u.battery_charge_deciamp=499;u.battery_charge_decivolt=568;u.battery_discharge_decivolt=448;
    panel_store(&s,0x42,2,s.now_ms);
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.battery_draft && u.draft==4);
    u.battery_charge_deciamp=301;
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && !u.editing);
    assert(!press(&u,&s,DIRECT_KEY_ENTER,&c) && u.battery_draft && u.draft==3);
    assert(press(&u,&s,DIRECT_KEY_ENTER,&c) && c.address==0x4106 && c.value==3);
    return 0;
}
