#pragma once
#include "panel_types.h"
enum { PANEL_FLOW_UNKNOWN, PANEL_FLOW_CHARGING, PANEL_FLOW_NOT_CHARGING };

typedef struct {
    uint32_t ms, faults;
    uint16_t raw[3]; /* Battery and AC output in 0.1 V, signed load in W. */
    uint8_t valid;
    bool present;
} panel_fault_point_t;
typedef struct {
    uint32_t context;
    panel_fault_point_t last, point[3];
    panel_write_state_t stop;
    uint8_t flow,address,profile;
} panel_health_t;

bool panel_health_read(panel_health_t *out);

enum { PANEL_DIAG_PAGES=13, PANEL_HISTORY_FAULTS=4, PANEL_HISTORY_BOOTS=6 };
typedef struct {
    uint32_t boot,context;
    uint8_t address,profile;
    panel_fault_point_t point[3];
} panel_fault_record_t;
typedef struct {
    uint32_t boot;
    uint8_t reasons[PANEL_HISTORY_BOOTS],count;
    bool durable;
    uint32_t main_stack,bridge_stack,bms_stack,heap,block;
} panel_runtime_info_t;
void panel_history_init(void);
void panel_history_tick(void);
void panel_runtime_info(panel_runtime_info_t *out);
bool panel_fault_history(unsigned index,panel_fault_record_t *out);
void panel_stack_watermarks(uint32_t *bridge,uint32_t *bms);

/* A snapshot is a sample of the latest fresh values at an alarm read.
 * Never combine fault halves from different responses or different devices. */
static inline void panel_health_observe(panel_health_t *h,const panel_snapshot_t *s)
{
    if(h->context!=s->context_generation)*h=(panel_health_t){.context=s->context_generation};
    uint16_t lo,hi;
    uint32_t stamp=panel_stamp(s,0x46);
    if(s->scanning || (h->last.present && stamp==h->last.ms) ||
       stamp!=panel_stamp(s,0x47) || !panel_fresh_at_age(s,0x46,2000U) ||
       !panel_value(s,0x46,&lo) || !panel_value(s,0x47,&hi))return;
    panel_fault_point_t p={.ms=stamp,.faults=lo|((uint32_t)hi<<16),.present=true};
    static const uint16_t regs[]={0x80,0x58,0x5b};
    for(unsigned i=0;i<3;i++){
        uint16_t v;
        if(!panel_fresh_at_age(s,regs[i],2000U) || !panel_value(s,regs[i],&v) ||
           v==0x7fff || v==0x8000 || (i<2 && v>0x7fff))continue;
        p.raw[i]=v;p.valid|=1U<<i;
    }
    if(p.faults & ~h->last.faults){
        /* Freeze event identity even if automatic model recognition expires. */
        h->address=s->config.address;h->profile=panel_effective_profile(s);
        h->point[0]=stamp-h->last.ms<=2000U?h->last:(panel_fault_point_t){0};
        h->point[1]=p;
        h->point[2]=(panel_fault_point_t){0};
    }else if(h->point[1].present && !h->point[2].present &&
             stamp-h->point[1].ms>=1000U && stamp-h->point[1].ms<=3000U){
        h->point[2]=p;
    }
    h->last=p;
}
