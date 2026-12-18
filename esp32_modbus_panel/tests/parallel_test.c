#include "panel_parallel.h"
#include <assert.h>
#include <stdio.h>
static void refresh(panel_snapshot_t *s,uint32_t now){
    s->now_ms=now;
    panel_store(s,0x38,1,now);panel_store(s,0x39,0x11,now);
    panel_store(s,0x42,3,now);
    for(int i=0x46;i<=0x49;i++)panel_store(s,i,0,now);
}
int main(void){
    panel_snapshot_t s={.context_generation=1,.config.address=1};
    panel_parallel_t p={0};
    refresh(&s,100);
    assert(!parallel_eligible(&s));
    s.detected_profile=PANEL_PROFILE_6KU_PARALLEL;
    assert(!parallel_eligible(&s));
    s.auto_profile=s.detected_profile;
    assert(parallel_eligible(&s));
    uint16_t v[5]={0};
    assert(parallel_due(&p,&s)==0);
    parallel_record(&p,0,v,100);
    assert(parallel_due(&p,&s)<0); /* single */
    refresh(&s,4100);v[0]=1;
    assert(parallel_due(&p,&s)==0);parallel_record(&p,0,v,4100);
    assert(parallel_due(&p,&s)==1);parallel_record(&p,1,v,4200);
    refresh(&s,4300);
    assert(parallel_due(&p,&s)==2);
    v[1]=(uint16_t)-25;v[3]=(uint16_t)-12;parallel_record(&p,2,v,4300);
    assert(parallel_due(&p,&s)==3);
    v[0]=123;v[1]=(uint16_t)-6554;parallel_record(&p,3,v,4300);
    assert((int16_t)p.ac[1]==-25 && (int16_t)p.total[1]*10==-65540);
    parallel_flags_t f=parallel_flags(&p,&s);
    assert(f.complete && !f.sync && !f.link && !f.f02);
    p.system[2]=1U<<7;assert(!parallel_flags(&p,&s).link && parallel_flags(&p,&s).phase);
    p.system[2]=1U<<2;assert(!parallel_flags(&p,&s).link && parallel_flags(&p,&s).serial);
    p.system[2]=1U<<11;assert(parallel_flags(&p,&s).link);
    p.system[2]=1U<<14;assert(parallel_flags(&p,&s).sync);
    p.system[2]=0;panel_store(&s,0x47,1U<<11,s.now_ms);
    assert(!parallel_flags(&p,&s).link);
    panel_store(&s,0x46,2,s.now_ms);assert(parallel_flags(&p,&s).f02);
    p.system[0]=2;assert(!parallel_flags(&p,&s).complete);
    p.system[0]=1;
    parallel_record(&p,1,NULL,s.now_ms);
    assert(!parallel_flags(&p,&s).complete && parallel_due(&p,&s)<0);
    refresh(&s,8200);parallel_record(&p,0,v,8200);
    assert(parallel_due(&p,&s)<0); /* invalid mode */
    v[0]=1;parallel_record(&p,0,v,8200);parallel_record(&p,1,NULL,8200);
    refresh(&s,12200);parallel_record(&p,0,v,12200);
    assert(parallel_due(&p,&s)!=1); /* unsupported block backs off */
    refresh(&s,70000);assert(parallel_due(&p,&s)==0);
    parallel_record(&p,0,v,s.now_ms);assert(parallel_due(&p,&s)==1);
    parallel_record(&p,1,v,s.now_ms);assert(parallel_flags(&p,&s).complete);
    s.now_ms+=5001;assert(!parallel_flags(&p,&s).complete);
    assert(parallel_due(&p,&s)<0);refresh(&s,s.now_ms);
    assert(parallel_due(&p,&s)==0 && !p.valid);
    parallel_record(&p,0,NULL,s.now_ms);assert(parallel_due(&p,&s)<0);
    s.context_generation++;assert(parallel_due(&p,&s)==0);
    s.config.profile_override=PANEL_PROFILE_3KU;assert(!parallel_eligible(&s));
    s.config.profile_override=0;s.scanning=true;assert(!parallel_eligible(&s));
    s.scanning=false;s.auto_profile=s.detected_profile=PANEL_PROFILE_6KU;
    assert(!parallel_eligible(&s));
    puts("PASS parallel: identity, single, WF_PARA, signed scaling, alarms, mode mismatch, loss, retry and recovery");
}
