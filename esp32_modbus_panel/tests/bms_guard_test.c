#include <assert.h>
#include <stdio.h>
#include "panel_catalog.h"
static unsigned count;
static bool panel_bus_submit_in_context(const panel_command_t *c,uint32_t context,uint32_t *seq){
    assert(context==7 && c->address==0x4124 && c->value==1);
    *seq=++count;
    return true;
}
#include "panel_bms_guard.h"
int main(void){
    panel_snapshot_t s={.config={.address=1,.profile_override=PANEL_PROFILE_3KU},.context_generation=7};
    panel_bms_guard_t g={0};
    uint32_t start=UINT32_MAX-3000;
    for(unsigned i=0;i<=8000;i+=100){
        s.now_ms=start+i;panel_store(&s,0x42,3,s.now_ms);
        /* Automatic detection after 3 misses must not clear prior evidence. */
        panel_bms_guard_tick(&g,&s,i<1800?start:0,false);
        assert(count==(i>=5000));
    }
    assert(g.pending && g.sequence==1);
    panel_result_record(&s,1,PANEL_WRITE_UNCERTAIN,0);
    panel_bms_guard_tick(&g,&s,0,false);
    assert(!g.pending && g.result==PANEL_WRITE_UNCERTAIN);
    s.now_ms+=60000;panel_store(&s,0x42,3,s.now_ms);
    panel_bms_guard_tick(&g,&s,0,true);assert(count==1);
    panel_bms_guard_tick(&g,&s,0,false);assert(count==2);
    panel_result_record(&s,2,PANEL_WRITE_CONFIRMED,0);
    panel_bms_guard_tick(&g,&s,0,false);assert(g.result==PANEL_WRITE_CONFIRMED);
    s.now_ms+=61000;panel_store(&s,0x42,3,s.now_ms);
    panel_bms_guard_tick(&g,&s,0,false);assert(count==2);
    panel_bms_guard_tick(&g,&s,s.now_ms,false);
    s.context_generation++;
    panel_bms_guard_tick(&g,&s,s.now_ms,false);assert(!g.armed);
    s.now_ms+=6000;panel_store(&s,0x42,3,s.now_ms);
    panel_bms_guard_tick(&g,&s,0,false);assert(count==2);
    s.context_generation=7;s.now_ms=10000;g=(panel_bms_guard_t){0};
    panel_bms_guard_tick(&g,&s,s.now_ms,false);
    s.now_ms+=5000;panel_store(&s,0x42,3,s.now_ms);
    panel_bms_guard_tick(&g,&s,0,false);assert(count==3);
    panel_result_record(&s,3,PANEL_WRITE_PROTOCOL_ACCEPTED,0);
    panel_store(&s,0x81,0,s.now_ms);panel_store(&s,0x85,0,s.now_ms);
    panel_bms_guard_tick(&g,&s,0,false);
    assert(g.flow==PANEL_FLOW_UNKNOWN && g.result==PANEL_WRITE_PROTOCOL_ACCEPTED);
    for(unsigned i=1;i<=65;i++){
        s.now_ms+=1000;panel_store(&s,0x42,3,s.now_ms);
        panel_store(&s,0x81,0,s.now_ms);panel_store(&s,0x85,0,s.now_ms);
        for(int repeat=0;repeat<5;repeat++)panel_bms_guard_tick(&g,&s,0,false);
        assert((g.flow==PANEL_FLOW_NOT_CHARGING)==(i>=3));
        assert(count==3);
    }
    s.now_ms+=100;panel_store(&s,0x85,(uint16_t)-3,s.now_ms);
    panel_bms_guard_tick(&g,&s,0,true);assert(g.flow==PANEL_FLOW_UNKNOWN);
    panel_store(&s,0x81,0,s.now_ms);
    panel_bms_guard_tick(&g,&s,0,true);assert(g.flow==PANEL_FLOW_CHARGING);
    panel_bms_guard_tick(&g,&s,0,false);assert(count==4 && g.pending);
    panel_result_record(&s,4,PANEL_WRITE_PROTOCOL_ACCEPTED,0);
    panel_bms_guard_tick(&g,&s,0,false);
    for(unsigned i=0;i<5;i++){
        s.now_ms+=100;panel_store(&s,0x81,0x7fff,s.now_ms);panel_store(&s,0x85,0,s.now_ms);
        panel_bms_guard_tick(&g,&s,0,false);assert(g.flow==PANEL_FLOW_UNKNOWN);
    }
    panel_bms_guard_tick(&g,&s,s.now_ms,false);
    assert(!g.attempted && g.flow==PANEL_FLOW_UNKNOWN && g.result==PANEL_WRITE_IDLE);
    s.now_ms+=5100;panel_store(&s,0x42,3,s.now_ms);
    panel_bms_guard_tick(&g,&s,0,false);assert(count==5 && g.pending);
    s.now_ms+=100;panel_bms_guard_tick(&g,&s,s.now_ms,false);
    assert(!g.pending && g.result==PANEL_WRITE_IDLE);
    panel_result_record(&s,5,PANEL_WRITE_PROTOCOL_ACCEPTED,0);
    panel_bms_guard_tick(&g,&s,g.last_sample,false);
    assert(g.armed && !g.attempted && g.result==PANEL_WRITE_IDLE);
    puts("PASS BMS loss, real protocol receipt, 3 distinct samples, resumed charge, sentinels and recovery");
}
