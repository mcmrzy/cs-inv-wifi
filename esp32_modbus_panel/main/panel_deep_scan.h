#pragma once
#include "panel_catalog.h"

/* One FC03 transaction per owner turn. Keep observations out of the live
 * register cache. A delayed reply is not proof of identity or a valid mode. */
typedef struct {
    uint16_t first_id,customer;
    uint8_t step,status,first_status;
    uint8_t mode,first_mode;
    bool identified,foreign;
} panel_deep_scan_t;

enum { DEEP_ID, DEEP_SINGLE, DEEP_GROUP, DEEP_MODE, DEEP_CUSTOMER, DEEP_MODEL };
static inline void deep_request(const panel_deep_scan_t *d,uint16_t *reg,uint16_t *count)
{
    static const uint8_t regs[]={0x38,0x42,0x41,0x45,0x38,0x39};
    static const uint8_t sizes[]={2,1,4,1,1,1};
    *reg=regs[d->step];*count=sizes[d->step];
}

static inline bool deep_6ku(uint16_t customer,uint16_t model)
{
    return model==0x11 && panel_detect_profile(customer,model)==PANEL_PROFILE_6KU_PARALLEL;
}

/* Returns true when this station is finished. 0045 can be unsupported on
 * older controllers and does not by itself confirm or reject a station. */
static inline bool deep_accept(panel_deep_scan_t *d,panel_snapshot_t *s,unsigned id,
                               bool ok,const uint16_t v[4])
{
    switch(d->step++){
    case DEEP_ID:
        d->identified=ok && deep_6ku(v[0],v[1]);
        d->customer=ok?v[0]:0;
        /* A complete foreign identity must never be replaced by a retry. */
        d->foreign=ok && !d->identified;
        return false;
    case DEEP_SINGLE:
        if(ok && v[0]<=10)d->status|=1;
        return false;
    case DEEP_GROUP:
        if(ok && v[1]<=10)d->status|=2;
        return false;
    case DEEP_MODE:
        d->mode=ok && v[0]<=4?(uint8_t)(v[0]+1):0;
        if(!d->identified && d->status && !d->foreign)return false;
        break;
    case DEEP_CUSTOMER:
        if(ok){d->customer=v[0];return false;}
        break;
    case DEEP_MODEL:
        d->identified=ok && deep_6ku(d->customer,v[0]);
        break;
    }
    if(d->identified && d->status){
        if(s->scan_round==1){
            *d=(panel_deep_scan_t){.first_id=d->customer,.first_status=d->status,.first_mode=d->mode};
            s->scan_round=2;
            return false;
        }
        if(d->first_id==d->customer && (d->first_status&d->status)){
            s->scan_mode=d->mode==d->first_mode?d->mode:0;
            s->scan_matches|=(uint16_t)(1U<<(id-1));
        }
    }
    *d=(panel_deep_scan_t){0};
    s->scan_round=1;
    if(id==9){
        uint16_t hits=s->scan_matches;
        s->scan_found=0;
        if(hits&(hits-1))s->scan_mode=0;
        if(hits && !(hits&(hits-1))){
            while(hits){s->scan_found++;hits>>=1;}
        }
    }
    return true;
}
