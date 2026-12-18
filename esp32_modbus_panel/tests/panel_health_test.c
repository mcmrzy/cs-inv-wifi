#include "panel_health.h"
#include <assert.h>
#include <stdio.h>
static void feed(panel_health_t *h,panel_snapshot_t *s,uint32_t at,uint16_t faults){
    s->now_ms=at;
    panel_store(s,0x46,faults,at);panel_store(s,0x47,0,at);
    panel_health_observe(h,s);
}
int main(void){
    panel_snapshot_t s={0};panel_health_t h={0};
    uint32_t t=UINT32_MAX-500U;
    panel_store(&s,0x80,528,t);panel_store(&s,0x58,0,t);panel_store(&s,0x5b,0x7fff,t);
    feed(&h,&s,t,0);feed(&h,&s,t+450,4);
    assert(h.point[0].present && h.point[0].valid==3 && h.point[1].faults==4);
    feed(&h,&s,t+850,4);assert(!h.point[2].present);
    feed(&h,&s,t+1550,4);assert(h.point[2].present && h.point[2].raw[0]==528);
    feed(&h,&s,t+5100,8);assert(!h.point[0].present && !h.point[1].valid);
    s.config.address=1;s.config.profile_override=PANEL_PROFILE_3KU;
    feed(&h,&s,t+5110,16);
    s.config.profile_override=PANEL_PROFILE_UNKNOWN;
    feed(&h,&s,t+5150,16);
    assert(h.address==1 && h.profile==PANEL_PROFILE_3KU);
    s.context_generation++;feed(&h,&s,t+5200,0);assert(!h.point[1].present);
    puts("PASS fault snapshots, wrap, measured zero, gaps and context reset");
}
