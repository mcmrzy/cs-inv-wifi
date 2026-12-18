#include "panel_alarm.h"
#include "panel_modbus.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define ALARM_LEGACY_MAGIC 0x4d424101U
#define ALARM_V2_MAGIC 0x4d424102U
#define ALARM_V3_MAGIC 0x4d424103U
#define ALARM_V4_MAGIC 0x4d424104U
#define ALARM_MAGIC 0x4d424105U
#define ALARM_MIN_EPOCH 1577836800U
enum {HISTORY_START_PENDING=1U,HISTORY_END_PENDING=2U};
static int slot(uint16_t code)
{
    unsigned reg=code>>8,bit=code&255U;
    if(reg>=0x46 && reg<=0x49 && bit<16)return (int)((reg-0x46)*16+bit);
    if(code>=PANEL_ALARM_COMM && code<=PANEL_ALARM_UNKNOWN)return (int)(64+code-PANEL_ALARM_COMM);
    if(reg>=0x56 && reg<=0x59 && bit<16)return (int)(PANEL_ALARM_LEGACY_SLOTS+(reg-0x56)*16+bit);
    if(code>=PANEL_ALARM_JOURNAL && code<=PANEL_ALARM_GRID_OVER_HZ)return (int)(PANEL_ALARM_INVERTER_SLOTS+code-PANEL_ALARM_JOURNAL);
    return -1;
}
static bool system_code(unsigned index){return (index>=64 && index<PANEL_ALARM_LEGACY_SLOTS) ||
    index>=PANEL_ALARM_INVERTER_SLOTS;}
static bool fault_code(unsigned index){return index<32 || index==64 ||
    (index>=PANEL_ALARM_LEGACY_SLOTS && index<PANEL_ALARM_LEGACY_SLOTS+32);}

static unsigned history_index(const panel_alarm_store_t *s,unsigned age)
{
    return (s->history_next+PANEL_ALARM_HISTORY_DEPTH-1U-age)%PANEL_ALARM_HISTORY_DEPTH;
}

static bool event_valid(const panel_alarm_event_t *e)
{
    int index=slot(e->code);
    if(index<0 || !e->serial || (e->flags&~0x83U))return false;
    return e->source==(system_code(index)?2:0) && ((e->flags&2U)!=0)==fault_code(index);
}
void panel_alarm_init(panel_alarm_store_t *s)
{memset(s,0,sizeof(*s));s->magic=ALARM_MAGIC;s->next_serial=1;panel_alarm_seal(s);}
void panel_alarm_seal(panel_alarm_store_t *s)
{s->crc=panel_mb_crc((const uint8_t *)s,offsetof(panel_alarm_store_t,crc));}
bool panel_alarm_validate(const panel_alarm_store_t *s)
{
    if(!s || s->magic!=ALARM_MAGIC || !s->next_serial || s->head>=PANEL_ALARM_DEPTH ||
       s->count>PANEL_ALARM_DEPTH || ((s->known|s->known_3ku)&~15U) ||
       ((s->sys_known|s->sys_active)&~0x7fU) || s->grid_active>3 || s->frequency_active>2 ||
       s->history_next>=PANEL_ALARM_HISTORY_DEPTH || s->history_count>PANEL_ALARM_HISTORY_DEPTH ||
       s->crc!=panel_mb_crc((const uint8_t *)s,offsetof(panel_alarm_store_t,crc)))return false;
    for(unsigned i=0;i<s->count;i++)if(!event_valid(&s->events[(s->head+i)%PANEL_ALARM_DEPTH]))return false;
    for(unsigned i=0;i<s->history_count;i++){
        const panel_alarm_episode_t *e=&s->history[history_index(s,i)];
        if(slot(e->code)<0 || !(e->start_serial || e->end_serial) ||
           (e->pending&~(HISTORY_START_PENDING|HISTORY_END_PENDING)))return false;
    }
    return true;
}
bool panel_alarm_restore(panel_alarm_store_t *s,size_t bytes)
{
    if(bytes==sizeof(*s))return panel_alarm_validate(s);
    size_t prefix=offsetof(panel_alarm_store_t,legacy_end);
    uint16_t old_crc;
    if(s->magic==ALARM_V4_MAGIC){
        prefix=offsetof(panel_alarm_store_t,grid_active);
        if(bytes!=prefix+sizeof(old_crc))return false;
    }else if(s->magic==ALARM_V3_MAGIC){
        prefix=offsetof(panel_alarm_store_t,history);
        if(bytes!=prefix+4U)return false;
    }else if(s->magic==ALARM_V2_MAGIC){
        prefix=offsetof(panel_alarm_store_t,last_epoch_health);
        if(bytes!=prefix+4U)return false; /* V2 CRC plus alignment padding. */
    }else if(bytes!=prefix+sizeof(old_crc) || s->magic!=ALARM_LEGACY_MAGIC || s->known_3ku)return false;
    memcpy(&old_crc,(uint8_t *)s+prefix,sizeof(old_crc));
    if(old_crc!=panel_mb_crc((const uint8_t *)s,prefix))return false;
    memset((uint8_t *)s+prefix,0,sizeof(*s)-prefix);
    s->magic=ALARM_MAGIC;
    panel_alarm_seal(s);
    return panel_alarm_validate(s);
}

static void history_record(panel_alarm_store_t *s,const panel_alarm_event_t *event)
{
    if(!(event->flags&1U)){
        for(unsigned age=0;age<s->history_count;age++){
            panel_alarm_episode_t *entry=&s->history[history_index(s,age)];
            if(entry->code!=event->code || entry->end_serial)continue;
            entry->recovered=event->uptime_ms;
            entry->end_serial=event->serial;
            entry->pending|=HISTORY_END_PENDING;
            return;
        }
    }
    panel_alarm_episode_t *entry=&s->history[s->history_next];
    memset(entry,0,sizeof(*entry));
    entry->code=event->code;
    if(event->flags&1U){
        entry->occurred=event->uptime_ms;
        entry->start_serial=event->serial;
        entry->pending=HISTORY_START_PENDING;
    }else{
        entry->recovered=event->uptime_ms;
        entry->end_serial=event->serial;
        entry->pending=HISTORY_END_PENDING;
    }
    s->history_next=(uint8_t)((s->history_next+1U)%PANEL_ALARM_HISTORY_DEPTH);
    if(s->history_count<PANEL_ALARM_HISTORY_DEPTH)s->history_count++;
}

static bool enqueue(panel_alarm_store_t *s,uint16_t code,bool active,uint32_t ms,uint32_t epoch,bool reserve)
{
    if(s->count>=(reserve?PANEL_ALARM_DEPTH:PANEL_ALARM_DEPTH-1))return false;
    int index=slot(code);if(index<0)return false;
    panel_alarm_event_t *e=&s->events[(s->head+s->count)%PANEL_ALARM_DEPTH];
    *e=(panel_alarm_event_t){.serial=s->next_serial++,.epoch=epoch,.uptime_ms=ms,.code=code,
        .source=(uint8_t)(system_code(index)?2:0),.flags=(uint8_t)((active?1:0)|(fault_code(index)?2:0))};
    if(!s->next_serial)s->next_serial=1;
    if(!epoch)history_record(s,e); /* Replay already has a timestamp and is not a new observation. */
    s->count++;return true;
}
static bool mark_loss(panel_alarm_store_t *s,uint32_t ms)
{
    if(s->sys_active&2U)return false;
    if(!enqueue(s,PANEL_ALARM_LOSS,true,ms,0,true))return false;
    s->sys_known|=2U;s->sys_active|=2U;s->loss_count++;return true;
}
static bool system_state(panel_alarm_store_t *s,unsigned bit,bool active,uint32_t ms)
{
    uint8_t mask=(uint8_t)(1U<<bit);bool known=(s->sys_known&mask)!=0;
    if(known && ((s->sys_active&mask)!=0)==active)return false;
    if(active || known){
        if(!enqueue(s,(uint16_t)(PANEL_ALARM_COMM+bit),active,ms,0,bit==1))return mark_loss(s,ms);
    }
    s->sys_known|=mask;
    if(active)s->sys_active|=mask;else s->sys_active&=(uint8_t)~mask;
    return true;
}
bool panel_alarm_observe(panel_alarm_store_t *s,const panel_alarm_sample_t *sample,bool grace)
{
    if(!s || !sample || sample->paused)return false;
    bool changed=false;
    uint8_t *known=sample->is_3ku?&s->known_3ku:&s->known;
    unsigned code_base=sample->is_3ku?0x4600U+PANEL_ALARM_3KU_OFFSET:0x4600U;
    for(unsigned word=0;word<4;word++)if(sample->fresh&(1U<<word)){
        uint16_t before=sample->is_3ku?s->words_3ku[word]:s->words[word],after=sample->words[word];
        if(!(*known&(1U<<word))){*known|=(uint8_t)(1U<<word);changed=true;}
        /* Newly active bits first, then recoveries. Every bit has its own key;
         * changes to one bit must not clear another still-active alarm. */
        for(unsigned phase=0;phase<2;phase++)for(unsigned bit=0;bit<16;bit++){
            uint16_t mask=(uint16_t)(1U<<bit);
            bool active=(after&mask)!=0;
            if(((before^after)&mask)==0 || active!=(phase==0))continue;
            if(enqueue(s,(uint16_t)(code_base+(word<<8)+bit),active,sample->now_ms,0,false)){
                before^=mask;
                changed=true;
            }else changed=mark_loss(s,sample->now_ms)||changed;
        }
        if(sample->is_3ku)s->words_3ku[word]=before;else s->words[word]=before;
    }
    if(grace || sample->reachable)changed=system_state(s,0,!sample->reachable,sample->now_ms)||changed;
    const bool complete=sample->fresh==15 && !sample->status_missing;
    if(grace || complete)changed=system_state(s,2,!complete,sample->now_ms)||changed;
    if((s->sys_active&2U) && s->count<PANEL_ALARM_DEPTH/2 && sample->fresh==15)
        changed=system_state(s,1,false,sample->now_ms)||changed;
    return changed;
}
bool panel_alarm_observe_health(panel_alarm_store_t *s,uint8_t active,uint32_t ms)
{
    bool changed=false;
    for(unsigned bit=PANEL_ALARM_JOURNAL-PANEL_ALARM_COMM;bit<=PANEL_ALARM_CLOCK-PANEL_ALARM_COMM;bit++)
        changed=system_state(s,bit,(active&(1U<<bit))!=0,ms)||changed;
    return changed;
}

enum { GRID_OK, GRID_LOW, GRID_HIGH, GRID_LOST, GRID_UNKNOWN };

uint16_t panel_alarm_grid_mask(const panel_alarm_store_t *s)
{
    return (s->grid_active ? PANEL_ALARM_LOCAL_MASK(PANEL_ALARM_GRID_LOW+s->grid_active-1U) : 0) |
           (s->frequency_active ? PANEL_ALARM_LOCAL_MASK(PANEL_ALARM_GRID_UNDER_HZ+s->frequency_active-1U) : 0);
}

/* 0050 is in tenths of a volt. The controller reports zero below its
 * measurement floor. Never interpret a missing sample as a power failure. */
static unsigned grid_condition(const panel_alarm_sample_t *p,unsigned active,bool armed)
{
    const unsigned v=p->grid_dv;
    if(!v)return p->grid_status==0 && armed ? GRID_LOST : GRID_UNKNOWN;
    if(v<200 || v==0xffff)return GRID_UNKNOWN;
    bool ups=p->grid_mode==1;
    bool low=p->grid_mode<=2 && (ups ? p->grid_low>=170 && p->grid_low<=200 :
                                           p->grid_low>=90 && p->grid_low<=154);
    unsigned high=ups?264:p->grid_high;
    bool high_valid=p->grid_mode<=2 && high>=264 && high<=280;
    if(low && v<p->grid_low*10U)return GRID_LOW;
    if(high_valid && v>high*10U)return GRID_HIGH;
    if(p->grid_status!=2)return GRID_UNKNOWN;
    if(active==GRID_LOW && (!low || v<(p->grid_low+9U)*10U))return GRID_UNKNOWN;
    if(active==GRID_HIGH && (!high_valid || v>(high-9U)*10U))return GRID_UNKNOWN;
    return GRID_OK;
}

/* 0052 is the measured utility input, in hundredths of a Hz. Only UPS
 * uses the 02A1 nominal setting to select the 50/60 Hz acceptance band. */
static unsigned frequency_condition(const panel_alarm_sample_t *p,unsigned active)
{
    unsigned hz=p->grid_chz,lo=4000,hi=7000,margin=50;
    if(!hz || hz>=0x8000 || p->grid_dv<200 || p->grid_dv==0xffff || p->grid_mode>2)return GRID_UNKNOWN;
    if(p->grid_mode==1){
        if(p->nominal_chz!=5000 && p->nominal_chz!=6000)return GRID_UNKNOWN;
        lo=p->nominal_chz-1000U;hi=p->nominal_chz+1000U;margin=350;
    }
    if(hz<lo)return GRID_LOW;
    if(hz>hi)return GRID_HIGH;
    if(p->grid_status!=2 || (active==GRID_LOW && hz<lo+margin) ||
       (active==GRID_HIGH && hz>hi-margin))return GRID_UNKNOWN;
    return GRID_OK;
}

static bool observe_edge(panel_alarm_store_t *s,panel_grid_edge_t *m,const panel_alarm_sample_t *p,
                         unsigned next,uint8_t *active,unsigned base,bool *armed)
{
    if(next==GRID_UNKNOWN){m->tracking=false;return false;}
    unsigned low=armed?p->grid_low:p->nominal_chz,high=armed?p->grid_high:0;
    /* Frozen readings cannot confirm an edge. Both AC and terminal status
     * must update over the debounce period, independently of the main tick. */
    if(!m->tracking || m->candidate!=next || p->now_ms-m->last_ms>5000U ||
       m->mode!=p->grid_mode || m->low!=low || m->high!=high){
        m->tracking=true;m->candidate=next;m->since_ms=m->last_ms=p->now_ms;
        m->voltage_stamp=p->grid_stamp;m->status_stamp=p->status_stamp;
        m->mode=p->grid_mode;m->low=low;m->high=high;
        return false;
    }
    if(p->grid_stamp==m->voltage_stamp || p->status_stamp==m->status_stamp)return false;
    m->last_ms=p->now_ms;m->voltage_stamp=p->grid_stamp;m->status_stamp=p->status_stamp;
    if(p->now_ms-m->since_ms<3000U)return false;
    if(armed && next==GRID_OK && p->running && p->grid_dv>=900 && p->grid_dv<=2800)*armed=true;
    if(next==*active)return false;
    unsigned needed=(*active!=0)+(next!=0);
    if(s->count+needed>PANEL_ALARM_DEPTH-1U)return mark_loss(s,p->now_ms);
    if(*active)enqueue(s,base+*active-1U,false,p->now_ms,0,false);
    if(next)enqueue(s,base+next-1U,true,p->now_ms,0,false);
    *active=next;
    return true;
}

bool panel_alarm_observe_grid(panel_alarm_store_t *s,panel_grid_monitor_t *m,const panel_alarm_sample_t *p)
{
    /* Only a confirmed live input on this uninterrupted run can arm a new
     * outage. A saved warning is history, never evidence that AC was present. */
    if(m->context!=p->context || p->now_ms-m->last_valid_ms>5000U)
        *m=(panel_grid_monitor_t){.context=p->context};
    if(!p->grid_valid || p->paused || !p->reachable || p->status_missing || p->grid_status>2){
        m->voltage.tracking=m->frequency.tracking=m->armed=false;
        return false;
    }
    m->last_valid_ms=p->now_ms;
    if(m->running!=p->running){
        m->running=p->running;
        m->voltage.tracking=m->armed=false;
    }
    bool changed=observe_edge(s,&m->voltage,p,grid_condition(p,s->grid_active,m->armed),
                              &s->grid_active,PANEL_ALARM_GRID_LOW,&m->armed);
    return observe_edge(s,&m->frequency,p,frequency_condition(p,s->frequency_active),
                        &s->frequency_active,PANEL_ALARM_GRID_UNDER_HZ,NULL) || changed;
}

static uint32_t alarm_epoch(const panel_alarm_store_t *s,unsigned index)
{
    if(index>=PANEL_ALARM_INVERTER_SLOTS+4U)return s->last_epoch_grid[index-PANEL_ALARM_INVERTER_SLOTS-4U];
    if(index>=PANEL_ALARM_INVERTER_SLOTS)return s->last_epoch_health[index-PANEL_ALARM_INVERTER_SLOTS];
    if(index>=PANEL_ALARM_LEGACY_SLOTS)return s->last_epoch_3ku[index-PANEL_ALARM_LEGACY_SLOTS];
    return s->last_epoch[index];
}
const panel_alarm_event_t *panel_alarm_front(const panel_alarm_store_t *s)
{return s && s->count?&s->events[s->head]:NULL;}
bool panel_alarm_pop(panel_alarm_store_t *s,uint32_t serial)
{
    if(!s || !s->count || s->events[s->head].serial!=serial)return false;
    memset(&s->events[s->head],0,sizeof(s->events[s->head]));
    s->head=(uint16_t)((s->head+1)%PANEL_ALARM_DEPTH);s->count--;return true;
}
static uint32_t observation_time(uint32_t epoch,uint32_t now,uint32_t observed)
{
    const uint32_t age=(now-observed)/1000U;
    return age<=epoch-ALARM_MIN_EPOCH?epoch-age:0;
}
bool panel_alarm_history_sync(panel_alarm_store_t *s,uint32_t epoch,uint32_t now,uint32_t boot_serial)
{
    if(epoch<ALARM_MIN_EPOCH)return false;
    bool changed=false;
    for(unsigned age=0;age<s->history_count;age++){
        panel_alarm_episode_t *e=&s->history[history_index(s,age)];
        if(!e->pending)continue;
        if(e->pending&HISTORY_START_PENDING)
            e->occurred=(int32_t)(e->start_serial-boot_serial)>=0?observation_time(epoch,now,e->occurred):0;
        if(e->pending&HISTORY_END_PENDING)
            e->recovered=(int32_t)(e->end_serial-boot_serial)>=0?observation_time(epoch,now,e->recovered):0;
        e->pending=0;
        changed=true;
    }
    return changed;
}
void panel_alarm_history_view(const panel_alarm_store_t *s,panel_alarm_history_view_t *out)
{
    memset(out,0,sizeof(*out));
    out->count=s->history_count;
    for(unsigned age=0;age<out->count;age++){
        const panel_alarm_episode_t *e=&s->history[history_index(s,age)];
        out->entries[age]=(panel_alarm_history_row_t){
            .occurred=(e->pending&HISTORY_START_PENDING)?0:e->occurred,
            .recovered=(e->pending&HISTORY_END_PENDING)?0:e->recovered,
            .code=e->code,.closed=e->end_serial!=0,.fault=fault_code((unsigned)slot(e->code)),
        };
    }
}
bool panel_alarm_assign_time(panel_alarm_store_t *s,uint32_t epoch,uint32_t ms,uint32_t boot_serial)
{
    if(!s || !s->count || epoch<ALARM_MIN_EPOCH)return false;
    panel_alarm_event_t *e=&s->events[s->head];if(e->epoch)return false;
    uint32_t stamp=epoch;
    if(e->serial>=boot_serial){
        uint32_t age=(ms-e->uptime_ms)/1000U;
        if(age<epoch-1577836800U)stamp-=age;
    }else e->flags|=0x80U; /* Original UTC unknown; do not claim exact occurrence time. */
    const int found=slot(e->code);
    if(found<0)return false;
    const unsigned index=(unsigned)found;
    uint32_t previous=alarm_epoch(s,index);
    if(stamp<=previous)stamp=previous+1U;
    e->epoch=stamp;
    if(index>=PANEL_ALARM_INVERTER_SLOTS+4U)s->last_epoch_grid[index-PANEL_ALARM_INVERTER_SLOTS-4U]=stamp;
    else if(index>=PANEL_ALARM_INVERTER_SLOTS)s->last_epoch_health[index-PANEL_ALARM_INVERTER_SLOTS]=stamp;
    else if(index>=PANEL_ALARM_LEGACY_SLOTS)s->last_epoch_3ku[index-PANEL_ALARM_LEGACY_SLOTS]=stamp;
    else s->last_epoch[index]=stamp;
    return true;
}
bool panel_alarm_resync(panel_alarm_store_t *s,uint32_t ms)
{
    if(!s)return false;
    bool changed=false;
    for(unsigned index=0;index<PANEL_ALARM_SLOTS;index++){
        bool is_3ku=index>=PANEL_ALARM_LEGACY_SLOTS && index<PANEL_ALARM_INVERTER_SLOTS;
        unsigned offset=is_3ku?index-PANEL_ALARM_LEGACY_SLOTS:index;
        uint32_t epoch=alarm_epoch(s,index);
        if(!epoch)continue;
        unsigned word=offset/16,bit=offset%16;
        bool system=system_code(index);
        unsigned system_bit=index>=PANEL_ALARM_INVERTER_SLOTS?
            PANEL_ALARM_JOURNAL-PANEL_ALARM_COMM+index-PANEL_ALARM_INVERTER_SLOTS:index-64;
        uint16_t code=(uint16_t)(system?PANEL_ALARM_COMM+system_bit:
            0x4600U+(word<<8)+bit+(is_3ku?PANEL_ALARM_3KU_OFFSET:0));
        bool active=system?((s->sys_active|panel_alarm_grid_mask(s))&(1U<<system_bit))!=0:
            ((is_3ku?s->words_3ku[word]:s->words[word])&(1U<<bit))!=0;
        bool pending=false;
        for(unsigned i=0;i<s->count;i++)if(s->events[(s->head+i)%PANEL_ALARM_DEPTH].code==code){pending=true;break;}
        if(pending)continue;
        if(enqueue(s,code,active,ms,epoch,false))changed=true;
        else changed=mark_loss(s,ms)||changed;
    }
    return changed;
}
int panel_alarm_json(const panel_alarm_event_t *e,char *out,size_t capacity)
{
    if(!e || !out || !capacity || !event_valid(e) || !e->epoch)return -1;
    int n=snprintf(out,capacity,"{\"t\":%"PRIu32",\"v\":1,\"data\":{\"source\":%u,\"code\":%u,\"level\":%u,\"state\":%u}}",
        e->epoch,e->source,e->code,(e->flags&2U)?2:1,e->flags&1U);
    return n>0 && (size_t)n<capacity?n:-1;
}
