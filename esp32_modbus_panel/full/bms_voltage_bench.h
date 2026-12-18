#pragma once
#if !defined(PANEL_BMS_VOLTAGE_TEST) || defined(PANEL_USB_UNIFIED_RELEASE)
#error "Voltage A/B test is bench only"
#endif
#include "bms_gateway_codec.h"
#include "panel_usb_mode.h"

enum { BENCH_DURATION_MS=120000U, BENCH_REFRESH_MS=400U };
typedef struct { uint32_t context,started,updated; uint16_t dv; } bench_voltage_t;

/* Isolated communication bench. Only the real pack and inverter DC
 * measurements supply the A/B test. Never infer DC voltage from the model. */
static inline uint16_t bench_voltage_target(const panel_snapshot_t *s,const direct_bms_measurement_t *b,
                                          uint32_t age,bench_check_t *check)
{
    *check=(bench_check_t){.reason=BENCH_PACK};
    if(!b || !(b->valid_groups&BMS_PACK))return 0;
    check->present=true;
    check->raw=b->voltage_10mv>65535U?65535U:(uint16_t)b->voltage_10mv;
    check->stale=!direct_bms_fresh(b,BMS_PACK,age,BMS_GATEWAY_FRESH_MS);
    if(check->stale || b->voltage_10mv<4000 || b->voltage_10mv>6000)return 0;
    *check=(bench_check_t){.reason=BENCH_MODEL};
    if(!s)return 0;
    const panel_profile_t model=panel_effective_profile(s);
    if((model!=PANEL_PROFILE_2KU && model!=PANEL_PROFILE_3KU) ||
       (s->detected_profile && s->detected_profile!=model))return 0;
    *check=(bench_check_t){.reason=BENCH_DC,.reg=0x80};
    check->present=panel_value(s,check->reg,&check->raw);
    if(!check->present)return 0;
    check->stale=!panel_fresh_at_age(s,check->reg,PANEL_FRESH_MS-BENCH_REFRESH_MS);
    if(check->stale)return 0;
    const uint16_t raw=check->raw;
    if(model==PANEL_PROFILE_2KU?(raw<100 || raw>150):(raw<200 || raw>300))return 0;
    check->reason=BENCH_READY;
    return raw;
}

/* Releasing the key is not an enable event. The visible page renews a
 * short lease. Page loss, stale telemetry and expiry require a new start. */
static inline unsigned bench_voltage_update(bench_voltage_t *v,bool requested,uint16_t dv,
                                            uint32_t context,uint32_t now)
{
    if(!requested || !dv || (v->dv && (context!=v->context ||
       now-v->updated>=BENCH_REFRESH_MS || now-v->started>=BENCH_DURATION_MS))){
        *v=(bench_voltage_t){0};return 0;
    }
    if(!v->dv){v->started=now;v->context=context;}
    v->dv=dv;v->updated=now;
    return (BENCH_DURATION_MS-(now-v->started)+999U)/1000U;
}

/* The caller owns a private, single-reply snapshot. No control, logging,
 * alarm, UI battery reading or cloud telemetry sees the simulated voltage. */
static inline bool bench_voltage_apply(bench_voltage_t v,uint32_t context,uint32_t now,
                                       uint8_t cmd,direct_bms_measurement_t *b,uint32_t age)
{
    if(cmd!=0x61 || !b || !v.dv || v.context!=context || now-v.updated>=BENCH_REFRESH_MS ||
       now-v.started>=BENCH_DURATION_MS || !direct_bms_fresh(b,BMS_PACK,age,BMS_GATEWAY_FRESH_MS) ||
       b->voltage_10mv<4000 || b->voltage_10mv>6000)return false;
    b->voltage_10mv=(uint32_t)v.dv*10U;
    return true;
}
unsigned panel_bench_renew(bool requested,uint16_t dv,uint32_t context);
