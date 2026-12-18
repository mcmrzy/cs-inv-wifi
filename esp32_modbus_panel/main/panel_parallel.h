#pragma once
#include "panel_types.h"

/* Private to the UART owner until copied under the snapshot mutex. WF_PARA
 * is beyond the ordinary sparse register map. No extra bytes per client. */
typedef struct {
    uint32_t context,stamp[4],due[4];
    uint16_t mode,system[5],ac[4],total[2],identity[2];
    uint8_t address,valid,attempted;
} panel_parallel_t;
typedef struct {
    bool complete,link,sync,f02,f13,conflict,system_fault,local_fault,warning;
    bool phase,serial,version,difference;
} parallel_flags_t;

static inline bool parallel_eligible(const panel_snapshot_t *s)
{
    return !s->scanning && panel_online(s) &&
        (s->detected_profile==PANEL_PROFILE_6KU_PARALLEL || s->detected_profile==PANEL_PROFILE_12KU) &&
        s->auto_profile==s->detected_profile && panel_fresh(s,0x38) && panel_fresh(s,0x39) &&
        panel_profile_same_family(panel_effective_profile(s),s->detected_profile);
}
static inline bool parallel_matches(const panel_parallel_t *p,const panel_snapshot_t *s)
{
    uint16_t a,b;
    return p->address==s->config.address && p->context==s->context_generation &&
        parallel_eligible(s) && panel_value(s,0x38,&a) && panel_value(s,0x39,&b) &&
        p->identity[0]==a && p->identity[1]==b;
}
static inline bool parallel_fresh(const panel_parallel_t *p,unsigned i,uint32_t now)
{
    return (p->valid&(1U<<i)) && now-p->stamp[i]<=8000U;
}
static inline bool parallel_active(const panel_parallel_t *p,uint32_t now)
{
    return parallel_fresh(p,0,now) && p->mode>=1 && p->mode<=4;
}
static inline bool parallel_coherent(const panel_parallel_t *p,uint32_t now)
{
    return parallel_active(p,now) && parallel_fresh(p,1,now) && p->mode==p->system[0];
}
static inline int parallel_due(panel_parallel_t *p,const panel_snapshot_t *s)
{
    if(!parallel_matches(p,s)){
        *p=(panel_parallel_t){0};
        if(!parallel_eligible(s))return -1;
        p->address=s->config.address;p->context=s->context_generation;
        panel_value(s,0x38,&p->identity[0]);panel_value(s,0x39,&p->identity[1]);
    }
    for(unsigned i=0;i<4;i++){
        if(i==1 && !parallel_active(p,s->now_ms))break;
        if(i==2 && !parallel_coherent(p,s->now_ms))break;
        if(!(p->attempted&(1U<<i)) || (int32_t)(s->now_ms-p->due[i])>=0)return (int)i;
    }
    return -1;
}
static inline void parallel_record(panel_parallel_t *p,unsigned i,const uint16_t *v,uint32_t now)
{
    unsigned bit=1U<<i;
    /* Discard dependent values before accepting a new operating mode. */
    if(!i && (!v || p->mode!=v[0] || !parallel_fresh(p,0,now))){
        p->valid=0;p->attempted&=1U;
    }
    if(i==1 && (!v || v[0]!=p->mode || !parallel_fresh(p,1,now)))p->valid&=3U;
    p->attempted|=bit;
    p->due[i]=now+(v?4000U:30000U);
    if(!v){p->valid&=~bit;return;}
    if(i==0)p->mode=v[0];
    else if(i==1)for(unsigned j=0;j<5;j++)p->system[j]=v[j];
    else if(i==2)for(unsigned j=0;j<4;j++)p->ac[j]=v[j];
    else {p->total[0]=v[0];p->total[1]=v[1];}
    p->stamp[i]=now;p->valid|=bit;
}
static inline parallel_flags_t parallel_flags(const panel_parallel_t *p,const panel_snapshot_t *s)
{
    parallel_flags_t f={0};
    if(!panel_online(s) || s->scanning)return f;
    bool present=parallel_matches(p,s) && parallel_active(p,s->now_ms) && parallel_fresh(p,1,s->now_ms);
    f.conflict=present && p->system[0]!=p->mode;
    uint16_t cfg;
    if(parallel_matches(p,s) && parallel_fresh(p,0,s->now_ms) && panel_fresh(s,0x141) &&
       panel_value(s,0x141,&cfg) && cfg!=p->mode)f.conflict=true;
    f.complete=present && !f.conflict;
    for(unsigned side=0;side<2;side++){
        uint16_t a[4]={0};
        if(side && !present)break;
        for(unsigned k=0;k<4;k++){
            if(side)a[k]=p->system[k+1];
            else if(!panel_fresh(s,0x46+k) || !panel_value(s,0x46+k,&a[k]))f.complete=false;
        }
        f.f02|=(a[0]&2U)!=0;
        f.f13|=(a[0]&0x1000U)!=0;
        f.link|=(a[1]&(side?0x0808U:0x0008U)) || (a[3]&1U);
        f.serial|=(a[1]&4U)!=0;
        f.phase|=(a[1]&0x80U) || (a[2]&0x4000U);
        f.version|=side && ((a[1]|a[2])&0x8000U);
        f.difference|=(a[1]&0x70U) || (a[3]&0x12U);
        f.sync|=(a[1]&(side?0x4100U:0x0100U)) || (a[2]&0x2000U);
        /* Local reserved bits are defined only in the system block. */
        if(!side){a[1]&=0x37ffU;a[2]&=0x776fU;a[3]&=0x1fffU;}
        bool fault=a[0] || a[1];
        if(side)f.system_fault=fault;else f.local_fault=fault;
        f.warning|=a[2] || a[3];
    }
    return f;
}
