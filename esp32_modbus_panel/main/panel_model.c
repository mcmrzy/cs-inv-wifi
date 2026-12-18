#include "panel_types.h"
#include <string.h>

panel_result_t *panel_result_record(panel_snapshot_t *s,uint32_t sequence,panel_write_state_t state,uint8_t exception)
{
    if(!s)return NULL;
    panel_result_t *r=&s->results[s->result_next%PANEL_RESULT_SLOTS];
    *r=(panel_result_t){.sequence=sequence,.state=state,.exception=exception,
        .scan_found=s->scan_found,.valid=true};
    s->result_next=(s->result_next+1U)%PANEL_RESULT_SLOTS;
    return r;
}
const panel_result_t *panel_result_find(const panel_snapshot_t *s,uint32_t sequence)
{
    if(s)for(unsigned i=0;i<PANEL_RESULT_SLOTS;i++)
        if(s->results[i].valid && s->results[i].sequence==sequence)return &s->results[i];
    return NULL;
}
void panel_device_context_reset(panel_snapshot_t *s,const panel_config_t *config)
{
    if(!s || !config)return;
    memset(s->valid_bits,0,sizeof(s->valid_bits));memset(s->values,0,sizeof(s->values));
    memset(s->updated_ms,0,sizeof(s->updated_ms));
    memset(s->setting_reads,0,sizeof(s->setting_reads));
    s->config=*config;s->detected_profile=PANEL_PROFILE_UNKNOWN;s->auto_profile=PANEL_PROFILE_UNKNOWN;
    s->lcd_12ku_kw=0;
    s->scan_found=0;s->scan_matches=0;s->scan_round=0;s->scan_mode=0;s->ota_valid=0;s->context_generation++;
}
const panel_setting_read_t *panel_setting_read_find(const panel_snapshot_t *s,uint16_t address)
{
    if(s)for(unsigned i=0;i<PANEL_SETTING_READ_SLOTS;i++)
        if(s->setting_reads[i].address==address)return &s->setting_reads[i];
    return NULL;
}

unsigned panel_slot(uint16_t a)
{
    if(a<=0xa0)return a;
    if(a>=0x140 && a<=0x15f)return 161U+a-0x140;
    if(a>=0x176 && a<=0x181)return 193U+a-0x176;
    if(a>=0x210 && a<=0x227)return 205U+a-0x210;
    if(a>=0x2a0 && a<=0x2bf)return 229U+a-0x2a0;
    if(a>=0x330 && a<=0x336)return 261U+a-0x330;
    if(a>=0x350 && a<=0x351)return 268U+a-0x350;
    if(a==0x190)return 270U;
    if(a>=0x19e && a<=0x1a0)return 271U+a-0x19e;
    if(a==0x410e || a==0x410f)return 274U+a-0x410e;
    if(a==0x19b || a==0x19c)return 276U+a-0x19b;
    return PANEL_CACHE_SLOTS;
}

uint32_t panel_stamp(const panel_snapshot_t *s,uint16_t address)
{
    unsigned slot=panel_slot(address);
    return s && slot<PANEL_CACHE_SLOTS?s->updated_ms[slot]:0;
}

bool panel_store(panel_snapshot_t *s,uint16_t address,uint16_t value,uint32_t stamp)
{
    unsigned slot=panel_slot(address);
    if(!s || slot>=PANEL_CACHE_SLOTS)return false;
    if(address==0x140 && (!panel_slot_valid(s,slot) || s->values[slot]!=value)){
        panel_invalidate(s,0x410e);
        panel_invalidate(s,0x410f);
    }
    s->values[slot]=value;s->updated_ms[slot]=stamp;
    s->valid_bits[slot/32U]|=UINT32_C(1)<<(slot%32U);
    return true;
}

void panel_invalidate(panel_snapshot_t *s,uint16_t address)
{
    unsigned slot=panel_slot(address);
    if(s && slot<PANEL_CACHE_SLOTS)s->valid_bits[slot/32U]&=~(UINT32_C(1)<<(slot%32U));
}

bool panel_value(const panel_snapshot_t *s, uint16_t address, uint16_t *value)
{
    unsigned slot=panel_slot(address);
    if(!value || !panel_slot_valid(s,slot))return false;
    *value = s->values[slot];
    return true;
}

bool panel_fresh_at_age(const panel_snapshot_t *s,uint16_t address,uint32_t max_age_ms)
{
    unsigned slot=panel_slot(address);
    return panel_slot_valid(s,slot) &&
           s->now_ms - s->updated_ms[slot] <= max_age_ms;
}

bool panel_fresh(const panel_snapshot_t *s,uint16_t address)
{
    return panel_fresh_at_age(s,address,PANEL_FRESH_MS);
}

panel_profile_t panel_effective_profile(const panel_snapshot_t *s)
{
    if(!s)return PANEL_PROFILE_UNKNOWN;
    if(s->config.profile_override!=PANEL_PROFILE_UNKNOWN)return s->config.profile_override;
    if(panel_fresh(s,0x38) && panel_fresh(s,0x39) &&
       panel_profile_supported((panel_profile_t)s->auto_profile))
        return (panel_profile_t)s->auto_profile;
    return PANEL_PROFILE_UNKNOWN;
}

/* V1.27: 008A is BMS percent, 0084 is tenths. Some 6KU PYL units
 * mirror the whole percent into both words of one FC03 battery block.
 * Prefer the confirmed BMS reading only for that exact discrepancy. */
uint16_t panel_reported_soc_tenths(const panel_snapshot_t *s,uint16_t raw84)
{
    uint16_t bms,link,alarm,protocol;
    if(raw84>100 || s->scanning || !panel_online(s) ||
       !panel_profile_same_family(panel_bms_profile(s),PANEL_PROFILE_6KU) ||
       !panel_fresh_at_age(s,0x190,35000) || !panel_value(s,0x190,&protocol) || protocol!=4 ||
       !panel_fresh_at_age(s,0x41,2000) || !panel_value(s,0x41,&link) || link!=2 ||
       !panel_fresh(s,0x48) || !panel_value(s,0x48,&alarm) || (alarm&0x40U) ||
       !panel_fresh_at_age(s,0x8a,2000) || panel_stamp(s,0x84)!=panel_stamp(s,0x8a) ||
       !panel_value(s,0x8a,&bms) || bms!=raw84)return raw84;
    return (uint16_t)(bms*10U);
}

panel_profile_t panel_bms_profile(const panel_snapshot_t *s)
{
    const panel_profile_t model=s->config.profile_override==PANEL_PROFILE_UNKNOWN?
        (panel_profile_t)s->auto_profile:s->config.profile_override;
    if(!model || model>=PANEL_PROFILE_COUNT || !panel_profile_same_family(model,s->detected_profile) ||
       !panel_fresh(s,0x38) || !panel_fresh(s,0x39))return PANEL_PROFILE_UNKNOWN;
    if((model==PANEL_PROFILE_5KU || model==PANEL_PROFILE_4KL) &&
       s->config.profile_override!=PANEL_PROFILE_UNKNOWN)return PANEL_PROFILE_UNKNOWN;
    return model;
}

bool panel_grid_watts_at_age(const panel_snapshot_t *s,uint32_t max_age_ms,int32_t *value,bool *fresh)
{
    uint16_t grid,import;
    if(!panel_value(s,0x53,&grid))return false;
    *fresh=panel_fresh_at_age(s,0x53,max_age_ms);
    if(panel_is_3ku(s)){
        if(!panel_value(s,0x5e,&import))return false;
        const int32_t forward=(int16_t)import,reverse=(int16_t)grid;
        /* 3KU may return directional magnitudes or wRLinePower and its negation. */
        if(forward>=0 && reverse>=0)*value=forward-reverse;
        else if(forward+reverse==0)*value=forward;
        else return false;
        *fresh=*fresh && panel_fresh_at_age(s,0x5e,max_age_ms);
    }else{
        *value=(int16_t)grid;
        uint16_t flow;
        if(*fresh && panel_fresh_at_age(s,0x44,max_age_ms) && panel_value(s,0x44,&flow)){
            /* V1.27 defines direction in 0044. Use 0053 for the wattage when
             * only one direction is active. Preserve its sign otherwise. */
            bool importing=(flow&((1U<<0)|(1U<<1)))!=0;
            bool exporting=(flow&(1U<<7))!=0;
            if((importing && !exporting && *value<0) ||
               (exporting && !importing && *value>0))*value=-*value;
        }
    }
    return true;
}

bool panel_grid_watts(const panel_snapshot_t *s,int32_t *value,bool *fresh)
{
    return panel_grid_watts_at_age(s,PANEL_FRESH_MS,value,fresh);
}

bool panel_pv_watts_at_age(const panel_snapshot_t *s,uint32_t max_age_ms,uint32_t *value,bool *fresh)
{
    uint16_t pv1,pv2;
    if(panel_is_3ku(s)){
        if(!panel_value(s,0x98,&pv1) || !panel_value(s,0x9b,&pv2))return false;
        *fresh=panel_fresh_at_age(s,0x98,max_age_ms) && panel_fresh_at_age(s,0x9b,max_age_ms);
        *value=(uint32_t)pv1+pv2;
    }else{
        if(!panel_value(s,0xa0,&pv1))return false;
        *fresh=panel_fresh_at_age(s,0xa0,max_age_ms);
        *value=pv1;
    }
    return true;
}

bool panel_pv_watts(const panel_snapshot_t *s,uint32_t *value,bool *fresh)
{
    return panel_pv_watts_at_age(s,PANEL_FRESH_MS,value,fresh);
}
int panel_battery_direction(const panel_snapshot_t *s)
{
    uint16_t raw=0;
    if(!panel_fresh(s,0x81) || !panel_value(s,0x81,&raw))return 0;
    int16_t value=(int16_t)raw;
    if(!value && panel_is_3ku(s) && panel_fresh(s,0x85) &&
       panel_stamp(s,0x85)==panel_stamp(s,0x81) && panel_value(s,0x85,&raw))
        value=(int16_t)raw;
    return (value>0)-(value<0);
}

bool panel_online(const panel_snapshot_t *s)
{
    uint16_t state;
    return panel_fresh(s,0x42) && panel_value(s,0x42,&state) && state<=10;
}
bool panel_config_valid(const panel_config_t *config)
{
    static const uint32_t bauds[]={1200,2400,4800,9600,19200,38400,57600,115200};
    if(!config || !config->address || config->address>247 || config->parity>2 ||
       config->wiring>PANEL_WIRING_HARDWARE ||
       (config->profile_override!=PANEL_PROFILE_UNKNOWN &&
        !panel_profile_supported(config->profile_override)))return false;
    for(unsigned i=0;i<sizeof(bauds)/sizeof(bauds[0]);i++)
        if(config->baud==bauds[i])return true;
    return false;
}
