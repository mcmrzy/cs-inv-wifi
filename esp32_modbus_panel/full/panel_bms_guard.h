#pragma once
#include "panel_catalog.h"
#include "panel_health.h"

/* Owned by the 100 ms bridge, independent of LCD, BLE and protocol discovery.
 * A fresh battery response arms loss detection. Never resume charging here. */
typedef struct {
    uint32_t context,last_sample,sequence,attempt_ms;
    uint32_t observed_ms;
    uint8_t flow,stable;
    bool armed,pending,attempted,initialized;
    panel_write_state_t result;
} panel_bms_guard_t;

/* 0x4124 only exposes a completion marker. Keep the receipt separate from
 * inverter current and signed watts. A repeated cache read is not a sample. */
static inline void panel_bms_observe_flow(panel_bms_guard_t *g,const panel_snapshot_t *s)
{
    uint16_t current,power;
    uint32_t stamp=panel_stamp(s,0x81);
    if(!g->attempted || g->pending || s->scanning || !panel_online(s) ||
       panel_effective_profile(s)!=PANEL_PROFILE_3KU ||
       stamp!=panel_stamp(s,0x85) || !panel_fresh_at_age(s,0x81,2000U) ||
       !panel_value(s,0x81,&current) || !panel_value(s,0x85,&power) ||
       current==0x7fff || current==0x8000 || power==0x7fff || power==0x8000){
        g->stable=0;g->flow=PANEL_FLOW_UNKNOWN;return;
    }
    if((int32_t)(stamp-g->observed_ms)<=0)return;
    if(stamp-g->observed_ms>2000U)g->stable=0;
    g->observed_ms=stamp;
    if((int16_t)current<0 || (int16_t)power<0){
        g->flow=PANEL_FLOW_CHARGING;g->stable=0;return;
    }
    if(g->stable<3)g->stable++;
    g->flow=g->stable==3?PANEL_FLOW_NOT_CHARGING:PANEL_FLOW_UNKNOWN;
}

static inline void panel_bms_guard_tick(panel_bms_guard_t *g,const panel_snapshot_t *s,
                                         uint32_t sample_ms,bool paused)
{
    uint32_t now=s->now_ms;
    if(!g->initialized || g->context!=s->context_generation){
        /* Do not arm the new inverter from the last pack on the previous bus. */
        uint32_t old=g->initialized?sample_ms:0;
        *g=(panel_bms_guard_t){.initialized=true,.context=s->context_generation,.last_sample=old};
    }
    if(g->pending){
        const panel_result_t *r=panel_result_find(s,g->sequence);
        if(r || (!s->command_busy && now-g->attempt_ms>=5000U)){
            g->pending=false;g->observed_ms=now;
            g->result=r?r->state:PANEL_WRITE_UNCERTAIN;
        }
    }
    if(sample_ms && sample_ms!=g->last_sample && now-sample_ms<5000U){
        g->armed=true;
        g->last_sample=sample_ms;
        g->attempted=false;g->stable=0;g->flow=PANEL_FLOW_UNKNOWN;
        /* A delayed receipt belongs to the preceding loss episode. */
        g->pending=false;g->result=PANEL_WRITE_IDLE;
        return;
    }
    panel_bms_observe_flow(g,s);
    if(!g->armed || paused || g->pending || now-g->last_sample<5000U ||
       (g->attempted && (g->result==PANEL_WRITE_CONFIRMED ||
           (g->result==PANEL_WRITE_PROTOCOL_ACCEPTED && g->flow==PANEL_FLOW_NOT_CHARGING) ||
           now-g->attempt_ms<60000U)) ||
       s->command_busy || s->scanning || panel_effective_profile(s)!=PANEL_PROFILE_3KU ||
       !panel_setting_allowed(s,0x4124,1))return;
    const panel_command_t stop={.type=PANEL_CMD_WRITE,.address=0x4124,.value=1};
    if(panel_bus_submit_in_context(&stop,g->context,&g->sequence)){
        g->attempt_ms=now;g->stable=0;g->flow=PANEL_FLOW_UNKNOWN;
        g->pending=g->attempted=true;
        g->result=PANEL_WRITE_QUEUED;
    }
}
