#pragma once
#include "panel_catalog.h"
#include "direct_protocol.h"

typedef struct {
    uint32_t context,mode,last_check,limit_sequence,last_bms_write[4];
    uint32_t blocked_stamp;
    bool initialized,bms_write_attempted[4];
    unsigned pending_slot;
    struct panel_limit_state { uint16_t ceiling,applied; bool baseline_locked; } limits[4];
} panel_bms_manager_t;

/* Called under the bridge lock. Use the existing bus owner and context check.
 * Discard restoration ceilings when the pack or inverter changes. */
static inline void panel_bms_manage(panel_bms_manager_t *m,const panel_snapshot_t *s,
    const direct_bms_measurement_t *b,uint32_t stamp,uint32_t mode,
    bool paused,bool detecting,bool read_only,bool gateway)
{
    static const uint16_t registers[]={0x4107,0x4106,0x410b,0x410a};
    uint32_t age=s->now_ms-stamp;
    bool changed=m->initialized && (m->context!=s->context_generation || m->mode!=mode);
    if(!m->initialized || changed || !stamp || age>=5000U || detecting){
        /* A discovery cycle must not reset the per-register write cooldown.
         * Drop restoration state and wait for a new sample across a handover. */
        m->initialized=true;m->context=s->context_generation;m->mode=mode;
        m->pending_slot=0;m->limit_sequence=0;
        for(unsigned i=0;i<4;i++)m->limits[i]=(struct panel_limit_state){0};
        if(changed || !stamp || age>=5000U || detecting){
            m->blocked_stamp=stamp;
            return;
        }
    }
    if(stamp==m->blocked_stamp)return;
    m->blocked_stamp=0;
    if(paused || read_only || s->command_busy || s->scanning || !direct_bms_pack_valid(b) ||
       !direct_bms_fresh(b,BMS_PACK,age,5000U) || !direct_bms_fresh(b,BMS_ALARMS,age,5000U) ||
       !direct_bms_fresh(b,BMS_LIMITS,age,5000U) || !b->charge_max_deciamp || b->warning || b->protection ||
       s->now_ms-m->last_check<1000U)return;
    m->last_check=s->now_ms;
    uint16_t current[sizeof(registers)/sizeof(registers[0])]={0};
    bool current_known[sizeof(registers)/sizeof(registers[0])]={0};
    for(unsigned slot=1;slot<sizeof(registers)/sizeof(registers[0]);slot++){
        const panel_setting_t *setting=panel_setting_find(registers[slot]);
        uint16_t reg=panel_setting_current_address(s,setting),raw;
        if(reg!=0xffff && panel_fresh(s,reg) &&
           panel_value(s,reg,&raw))
            current_known[slot]=panel_setting_decode_current(s,registers[slot],raw,&current[slot]);
    }
    if(m->pending_slot){
        const panel_result_t *receipt=panel_result_find(s,m->limit_sequence);
        m->limits[m->pending_slot].applied=receipt && receipt->state==PANEL_WRITE_CONFIRMED &&
            receipt->readback_valid?receipt->readback_value:0;
        if(!m->limits[m->pending_slot].applied)m->limits[m->pending_slot].ceiling=0;
        m->pending_slot=0;
    }
    for(unsigned slot=0;slot<sizeof(registers)/sizeof(registers[0]);slot++){
        if(m->limits[slot].applied && current_known[slot] && current[slot]!=m->limits[slot].applied)
            m->limits[slot].ceiling=m->limits[slot].applied=0;
        if(m->bms_write_attempted[slot] && s->now_ms-m->last_bms_write[slot]<60000U)continue;
        uint16_t address=registers[slot],value;
        if(address==0x4107){
            if(gateway)continue;
            value=panel_battery_auto_custom_mode(s)?4:0;
        }
        else if(address==0x4106){
            value=panel_battery_auto_charge_limit(s,
                b->charge_max_deciamp,b->charge_max_decivolt,b->discharge_min_decivolt);
            if(!value)value=panel_battery_restore_charge_limit(s,
                b->charge_max_deciamp,b->charge_max_decivolt,b->discharge_min_decivolt,
                m->limits[slot].ceiling,m->limits[slot].applied);
        }else{
            value=panel_battery_auto_charge_voltage(s,address,
                b->charge_max_decivolt,b->discharge_min_decivolt);
            if(!value)value=panel_battery_restore_charge_voltage(s,address,
                b->charge_max_decivolt,b->discharge_min_decivolt,
                m->limits[slot].ceiling,m->limits[slot].applied);
        }
        if(!value)continue;
        panel_command_t command={.type=PANEL_CMD_WRITE,.address=address,.value=value};

        uint32_t sequence;
        if(panel_bus_submit_in_context(&command,s->context_generation,&sequence)){
            m->bms_write_attempted[slot]=true;
            m->last_bms_write[slot]=s->now_ms;
            if(address==0x4107){
                for(unsigned i=1;i<sizeof(registers)/sizeof(registers[0]);i++){
                    m->limits[i].ceiling=current[i];
                    m->limits[i].applied=0;
                    m->limits[i].baseline_locked=true;
                }
            }else{
                if(!m->limits[slot].baseline_locked)m->limits[slot].ceiling=current[slot];
                m->limits[slot].baseline_locked=true;
                m->limit_sequence=sequence;
                m->pending_slot=slot;
            }
        }
        break;
    }
}
