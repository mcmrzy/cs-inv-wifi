#include "panel_settings_query.h"
#include "panel_catalog.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef struct {unsigned reads;uint16_t regs[16];uint32_t now;bool fallback,flags_error;uint16_t flags,timeout_reg;unsigned timeouts;} fake_t;
static uint32_t now(void *p){return ((fake_t *)p)->now;}
static panel_io_result_t read_reg(void *p,uint16_t reg,uint16_t count,uint16_t *value,uint8_t *exception){
    fake_t *f=p;assert(count==1);f->regs[f->reads++]=reg;f->now+=20;
    if(reg==f->timeout_reg && f->timeouts){f->timeouts--;return PANEL_IO_TIMEOUT;}
    if(reg==0x4105)*value=20;
    else if(reg==0x4109)*value=0xffff;
    else if(reg==0x177)*value=552;
    else if(reg==0x411f){*exception=2;return PANEL_IO_EXCEPTION;}
    else if(reg==0x0190)*value=0xffff;
    else if(reg==0x411e){*exception=3;return PANEL_IO_EXCEPTION;}
    else if(reg==0x410c)return PANEL_IO_TIMEOUT;
    else if(reg==0x2a0)*value=2; /* Unknown representation: ask R/W address. */
    else if(reg==0x4100)*value=2;
    else if(reg==0x15d)*value=0xffff; /* 3KU's independent unlimited setting. */
    else if(reg==0x350){if(f->flags_error){*exception=2;return PANEL_IO_EXCEPTION;}*value=f->flags;}
    else if(reg==0x19e)*value=20;
    else if(reg==0x4120)*value=0xffff;
    else assert(0);
    return PANEL_IO_OK;
}
int main(void){
    fake_t f={.now=100};panel_settings_query_t q;
    panel_snapshot_t s={.now_ms=100,.context_generation=1,.config={.address=1,.baud=9600,.parity=0,.profile_override=PANEL_PROFILE_6KU}};
    panel_store(&s,0x42,3,100);
    panel_control_io_t io={.context=&f,.now=now,.read=read_reg};
    uint16_t addresses[]={0x4105,0x4109,0x410a,0x411f,0x410c};
    panel_settings_query_start(&q,&s,addresses,5);
    for(unsigned i=0;i<5;i++)assert(panel_settings_query_tick(&q,&s,&io));
    assert(f.reads==5 && f.regs[0]==0x4105 && f.regs[1]==0x4109 && f.regs[2]==0x177);
    const panel_setting_read_t *r=panel_setting_read_find(&s,0x4105);
    assert(r && r->state==PANEL_SETTING_VALUE && r->value==20 && !r->independent);
    assert(panel_setting_read_find(&s,0x4109)->state==PANEL_SETTING_EMPTY);
    assert(panel_setting_read_find(&s,0x410a)->state==PANEL_SETTING_VALUE);
    assert(panel_setting_read_find(&s,0x411f)->state==PANEL_SETTING_UNSUPPORTED);
    assert(panel_setting_read_find(&s,0x410c)->state==PANEL_SETTING_UNREAD);
    assert(panel_settings_query_tick(&q,&s,&io) && f.reads==6 && f.regs[5]==0x410c);
    assert(panel_setting_read_find(&s,0x410c)->state==PANEL_SETTING_TIMEOUT);
    assert(!panel_settings_query_tick(&q,&s,&io));
    f.now+=15000;panel_store(&s,0x42,3,f.now);
    assert(!panel_settings_query_tick(&q,&s,&io) && f.reads==6);
    f.reads=0;
    addresses[0]=0x4100;panel_settings_query_start(&q,&s,addresses,1);
    assert(panel_settings_query_tick(&q,&s,&io) && q.fallback);
    assert(panel_settings_query_tick(&q,&s,&io) && !q.fallback);
    r=panel_setting_read_find(&s,0x4100);assert(r->value==2 && !r->independent);
    assert(f.regs[0]==0x2a0 && f.regs[1]==0x4100);
    panel_invalidate(&s,0x42);assert(!panel_settings_query_tick(&q,&s,&io));
    panel_store(&s,0x42,3,f.now);assert(!panel_settings_query_tick(&q,&s,&io) && f.reads==2);
    uint16_t merged[]={0x4105,0x4100};
    panel_settings_query_start(&q,&s,merged,2);
    assert(panel_settings_query_tick(&q,&s,&io) && f.regs[2]==0x4105);
    assert(!panel_settings_query_tick(&q,&s,&io) && f.reads==3);
    assert(panel_setting_read_find(&s,0x4100)->value==2);
    s.command_busy=true;assert(!panel_settings_query_tick(&q,&s,&io));s.command_busy=false;
    panel_config_t config=s.config;panel_device_context_reset(&s,&config);
    assert(!panel_setting_read_find(&s,0x4100));
    assert(!panel_settings_query_tick(&q,&s,&io));
    assert(panel_setting_read_find(&s,0x4100)->state==PANEL_SETTING_UNREAD);
    panel_store(&s,0x42,3,f.now);addresses[0]=0x411e;panel_settings_query_start(&q,&s,addresses,1);
    assert(panel_settings_query_tick(&q,&s,&io));
    assert(q.fallback && q.last_reg==0x190);
    assert(panel_settings_query_tick(&q,&s,&io));
    assert(panel_setting_read_find(&s,0x411e)->state==PANEL_SETTING_INVALID);
    s.config.profile_override=PANEL_PROFILE_3KU;
    addresses[0]=0x4119;panel_settings_query_start(&q,&s,addresses,1);
    assert(panel_settings_query_tick(&q,&s,&io));
    r=panel_setting_read_find(&s,0x4119);
    assert(r && r->independent && r->state==PANEL_SETTING_VALUE && r->value==0xfff2);
    /* A visible SOC percentage is only current when its enable switch agrees. */
    f.reads=0;f.flags=4;addresses[0]=0x4120;panel_settings_query_start(&q,&s,addresses,1);
    assert(panel_settings_query_tick(&q,&s,&io));
    assert(panel_settings_query_tick(&q,&s,&io));
    r=panel_setting_read_find(&s,0x4120);
    assert(f.regs[0]==0x350 && f.regs[1]==0x19e && r->independent && r->value==20);
    f.reads=0;f.flags=0;panel_settings_query_start(&q,&s,NULL,0);panel_settings_query_start(&q,&s,addresses,1);
    assert(panel_settings_query_tick(&q,&s,&io) && panel_settings_query_tick(&q,&s,&io));
    assert(panel_setting_read_find(&s,0x4120)->value==0xfff1);
    f.reads=0;f.flags_error=true;panel_settings_query_start(&q,&s,NULL,0);panel_settings_query_start(&q,&s,addresses,1);
    assert(panel_settings_query_tick(&q,&s,&io) && panel_settings_query_tick(&q,&s,&io));
    r=panel_setting_read_find(&s,0x4120);
    assert(!r->independent && r->state==PANEL_SETTING_EMPTY);
    f.reads=0;f.flags_error=false;f.now+=PANEL_FRESH_MS+1;
    s.now_ms=f.now;panel_store(&s,0x42,3,f.now);
    panel_settings_query_start(&q,&s,addresses,1);
    assert(panel_setting_read_find(&s,0x4120)->state==PANEL_SETTING_UNREAD);
    assert(panel_settings_query_tick(&q,&s,&io) && panel_settings_query_tick(&q,&s,&io));
    assert(f.reads==2 && panel_setting_read_find(&s,0x4120)->independent);
    panel_settings_query_start(&q,&s,NULL,0);panel_settings_query_start(&q,&s,addresses,1);
    f.reads=0;f.timeout_reg=0x350;f.timeouts=1;
    assert(panel_settings_query_tick(&q,&s,&io) && panel_setting_read_find(&s,0x4120)->state==PANEL_SETTING_UNREAD);
    assert(panel_settings_query_tick(&q,&s,&io) && f.regs[0]==0x350 && f.regs[1]==0x350);
    f.timeout_reg=0x19e;f.timeouts=1;
    assert(panel_settings_query_tick(&q,&s,&io) && panel_setting_read_find(&s,0x4120)->state==PANEL_SETTING_UNREAD);
    assert(panel_settings_query_tick(&q,&s,&io) && f.regs[2]==0x19e && f.regs[3]==0x19e);
    assert(panel_setting_read_find(&s,0x4120)->state==PANEL_SETTING_VALUE);
    puts("PASS setting queries: visible-page reads, independent/RW fallback, FFFF/timeout/exception, one-shot reads and context reset; no writes");
}
