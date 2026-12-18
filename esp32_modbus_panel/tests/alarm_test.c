#include "panel_alarm.h"
#include "panel_modbus.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static panel_alarm_store_t store;
static panel_alarm_sample_t sample;
static void reset(void){panel_alarm_init(&store);sample=(panel_alarm_sample_t){.fresh=15,.reachable=true,.running=true,.now_ms=100};}
static panel_grid_monitor_t monitor;
static bool grid(uint32_t t,unsigned dv,unsigned status)
{
    sample.now_ms=sample.grid_stamp=sample.status_stamp=t;
    sample.grid_dv=dv;sample.grid_status=status;
    return panel_alarm_observe_grid(&store,&monitor,&sample);
}
static void test_grid(void)
{
    reset();
    sample.grid_valid=true;sample.grid_low=132;sample.grid_high=277;
    assert(!grid(0,0,0) && !grid(4000,0,0) && !store.count);
    assert(!grid(5000,2200,2) && !grid(8000,2200,2) && monitor.armed);
    assert(!grid(9000,2770,2) && !grid(10000,2771,1));
    sample.now_ms=13000;
    assert(!panel_alarm_observe_grid(&store,&monitor,&sample)); /* frozen */
    sample.grid_valid=false;assert(!grid(13100,2850,0));
    sample.grid_valid=true;
    assert(!grid(14000,2780,1) && !grid(16999,2800,0) && grid(17000,2800,0));
    assert(store.count==1 && store.events[0].code==PANEL_ALARM_GRID_HIGH &&
           store.events[0].flags==1 && store.events[0].source==2);
    assert(panel_alarm_grid_mask(&store)==0x100);
    assert(!grid(18000,2750,1) && !grid(22000,2750,1)); /* controller still checking */
    assert(!grid(22500,2681,2) && !grid(23000,2680,2) && grid(26000,2680,2));
    assert(!store.events[1].flags && store.history[0].end_serial && !store.grid_active);
    assert(!grid(27000,1320,2) && !grid(28000,1319,0) && grid(31000,1319,0));
    assert(panel_alarm_grid_mask(&store)==0x80);
    assert(!grid(32000,1409,2) && !grid(35000,1409,2));
    assert(!grid(36000,1410,2) && grid(39000,1410,2));
    assert(!grid(40000,0,1) && !grid(44000,0,1));
    assert(!grid(45000,0,0) && grid(48000,0,0) && panel_alarm_grid_mask(&store)==0x200);
    assert(!grid(49000,2200,2) && grid(52000,2200,2));
    sample.grid_mode=1;sample.grid_low=185;sample.grid_high=0xffff;
    assert(!grid(53000,2640,2) && !grid(54000,2641,1) && grid(57000,2641,1));
    assert(panel_alarm_grid_mask(&store)==0x100);
    assert(!grid(58000,1849,0) && grid(61000,1849,0) && panel_alarm_grid_mask(&store)==0x80);
    assert(store.events[7].code==PANEL_ALARM_GRID_HIGH && !store.events[7].flags);
    assert(store.events[8].code==PANEL_ALARM_GRID_LOW && store.events[8].flags==1);
    assert(!grid(62000,1940,2) && grid(65000,1940,2));
    sample.grid_mode=2;sample.grid_low=0xffff;sample.grid_high=0xffff;
    assert(!grid(66000,1100,0) && !grid(70000,1100,0));
    assert(!grid(71000,2900,0) && !grid(75000,2900,0) && !store.grid_active);
    sample.grid_high=270;
    assert(!grid(76000,2701,1) && grid(79000,2701,1));
    while(store.count){
        assert(panel_alarm_assign_time(&store,1800010000,80000,1));
        assert(panel_alarm_pop(&store,panel_alarm_front(&store)->serial));
    }
    panel_alarm_seal(&store);assert(panel_alarm_restore(&store,sizeof(store)));
    assert(panel_alarm_resync(&store,81000) && store.count==3);
    assert(store.events[(store.head+1)%PANEL_ALARM_DEPTH].flags==1);
    reset();sample.words[0]=1;panel_alarm_observe(&store,&sample,false);
    const size_t prefix=offsetof(panel_alarm_store_t,grid_active);
    store.magic=0x4d424104U;
    uint16_t crc=panel_mb_crc((const uint8_t *)&store,prefix);
    memcpy((uint8_t *)&store+prefix,&crc,sizeof(crc));
    assert(panel_alarm_restore(&store,prefix+sizeof(crc)));
    assert(store.history_count==1 && store.count==1 && !store.grid_active);
    puts("PASS grid alarms: hysteresis, UPS fixed high, configurable limits, disconnect, stale samples, recovery, replay, V4 migration");
}
static void test_outage_baseline(void)
{
    reset();monitor=(panel_grid_monitor_t){0};
    sample.grid_valid=true;sample.grid_low=154;sample.grid_high=264;
    /* An undervoltage, including a restored one, cannot arm an outage. */
    assert(!grid(0,1000,1) && grid(3000,1000,1));
    assert(!grid(4000,0,0) && !grid(7000,0,0) && store.count==1);
    monitor=(panel_grid_monitor_t){0};
    assert(!grid(8000,0,0) && !grid(11000,0,0) && store.count==1);
    assert(!grid(12000,2200,2) && grid(15000,2200,2) && monitor.armed);
    sample.running=false;
    assert(!grid(16000,2200,2) && !grid(19000,2200,2) && !monitor.armed);
    sample.running=true;
    assert(!grid(20000,0,0) && !grid(24000,0,0) && !store.grid_active);
    for(unsigned i=0;i<5;i++){
        uint32_t t=25000U+i*13000U;
        assert(!grid(t,2200,2) && !grid(t+3000,2200,2) && monitor.armed);
        if(i==0)sample.grid_valid=false;
        if(i==1)sample.paused=true;
        if(i==2)sample.context++;
        if(i==3)sample.status_missing=true;
        if(i!=4)assert(!grid(t+3100,0,0));
        sample.grid_valid=true;sample.paused=sample.status_missing=false;
        assert(!grid(t+8500,0,0) && !grid(t+11500,0,0) && !monitor.armed);
    }
    assert(!grid(91000,2200,2) && !grid(93999,2200,2) && !monitor.armed);
    assert(!grid(94000,0,0) && !grid(97000,0,0) && !store.grid_active);
    assert(!grid(98000,2200,2) && !grid(101000,2200,2) && monitor.armed);
    assert(!grid(102000,0,0) && !grid(104999,0,0) && grid(105000,0,0));
    assert(store.count==3 && store.events[2].code==PANEL_ALARM_GRID_LOST);
    monitor=(panel_grid_monitor_t){0};
    assert(!grid(106000,0,0) && !grid(110000,0,0) && store.count==3);
    assert(!grid(111000,2200,2) && grid(114000,2200,2));
    assert(store.count==4 && !store.events[3].flags && store.events[3].code==PANEL_ALARM_GRID_LOST);
    puts("PASS outage baseline: cold/offline, old warnings, standby, communication gaps, context change, reboot, recovery");
}

static void test_frequency(void)
{
    static const unsigned cases[][6]={
        {0,5000,4000,4050,7000,6950},{2,6000,4000,4050,7000,6950},
        {1,5000,4000,4350,6000,5650},{1,6000,5000,5350,7000,6650},
    };
    for(unsigned i=0;i<4;i++){
        const unsigned *c=cases[i];
        reset();monitor=(panel_grid_monitor_t){0};
        sample.grid_valid=true;sample.grid_mode=c[0];sample.nominal_chz=c[1];
        sample.grid_low=sample.grid_mode==1?185:154;sample.grid_high=264;
        sample.grid_chz=c[2];assert(!grid(0,2200,2) && !grid(3000,2200,2));
        sample.grid_chz=c[2]-1;assert(!grid(4000,2200,1) && grid(7000,2200,1));
        assert(panel_alarm_grid_mask(&store)==0x400 && store.events[0].code==PANEL_ALARM_GRID_UNDER_HZ);
        sample.grid_chz=c[3]-1;assert(!grid(8000,2200,2) && !grid(11000,2200,2));
        sample.grid_chz=c[3];assert(!grid(12000,2200,2) && grid(15000,2200,2));
        sample.grid_chz=c[4];assert(!grid(16000,2200,2) && !grid(19000,2200,2));
        sample.grid_chz=c[4]+1;assert(!grid(20000,2700,1) && grid(23000,2700,1));
        assert(panel_alarm_grid_mask(&store)==0x900 && store.events[3].code==PANEL_ALARM_GRID_OVER_HZ);
        sample.grid_chz=c[5]+1;assert(!grid(24000,2551,2) && !grid(27000,2551,2));
        sample.grid_chz=c[5];assert(!grid(28000,2550,2) && grid(31000,2550,2));
        assert(!panel_alarm_grid_mask(&store) && store.count==6);
        sample.grid_chz=0;assert(!grid(32000,0,0) && grid(35000,0,0));
        assert(panel_alarm_grid_mask(&store)==0x200);
        sample.grid_chz=0xffff;assert(!grid(36000,2200,2) && grid(39000,2200,2));
        assert(!panel_alarm_grid_mask(&store));
        sample.grid_mode=1;sample.nominal_chz=0;sample.grid_chz=7100;
        assert(!grid(40000,2200,1) && !grid(43000,2200,1));
        assert(!store.frequency_active);
    }
    puts("PASS grid frequency: APP/GEN, UPS 50/60 Hz, independent voltage edges, recovery bands, invalid/zero data");
}
int main(void){
    test_grid();test_frequency();test_outage_baseline();
    reset();assert(!panel_alarm_front(&store));
    sample.words[0]=0x8001;sample.words[1]=0x8000;sample.words[3]=0x8000;
    assert(panel_alarm_observe(&store,&sample,false));assert(store.count==4);
    const panel_alarm_event_t *e=panel_alarm_front(&store);
    assert(e && e->code==0x4600 && e->source==0 && (e->flags&3)==3);
    assert(store.events[1].code==0x460f && store.events[2].code==0x470f && store.events[3].code==0x490f);
    assert(!panel_alarm_observe(&store,&sample,false) && store.count==4);
    assert(!panel_alarm_assign_time(&store,0,200,1));
    assert(panel_alarm_assign_time(&store,1800000000,1100,1));
    char json[160];assert(panel_alarm_json(panel_alarm_front(&store),json,sizeof(json))>0);
    assert(strstr(json,"\"v\":1") && strstr(json,"\"code\":17920") && strstr(json,"\"level\":2") && strstr(json,"\"state\":1"));
    FILE *f=fopen("tmp/alarm_contract.jsonl","w");assert(f);
    for(unsigned index=0;index<PANEL_ALARM_SLOTS;index++)for(unsigned active=0;active<2;active++){
        bool health=index>=PANEL_ALARM_INVERTER_SLOTS;
        bool system=(index>=64 && index<PANEL_ALARM_LEGACY_SLOTS) || health;
        bool is_3ku=index>=PANEL_ALARM_LEGACY_SLOTS && !health;
        unsigned offset=is_3ku?index-PANEL_ALARM_LEGACY_SLOTS:index;
        unsigned code=system?PANEL_ALARM_COMM+index-64:0x4600+(offset/16)*256+offset%16;
        if(health)code=PANEL_ALARM_JOURNAL+index-PANEL_ALARM_INVERTER_SLOTS;
        if(is_3ku)code+=PANEL_ALARM_3KU_OFFSET;
        panel_alarm_event_t wire={.serial=index+1,.epoch=1800000000,.code=(uint16_t)code,
            .source=(uint8_t)(system?2:0),.flags=(uint8_t)(active|((offset<32 || index==64)?2:0))};
        assert(panel_alarm_json(&wire,json,sizeof(json))>0);fprintf(f,"%s\n",json);
    }
    fclose(f);
    panel_alarm_seal(&store);assert(panel_alarm_validate(&store));
    uint32_t serial=e->serial;assert(!panel_alarm_pop(&store,serial+1));assert(panel_alarm_pop(&store,serial));
    panel_alarm_store_t saved=store;panel_alarm_seal(&saved);assert(panel_alarm_validate(&saved));
    saved.events[saved.head].code^=1;assert(!panel_alarm_validate(&saved));
    /* No telemetry samples, voltage/current or model are needed to collect. */
    sample.fresh=0;sample.reachable=false;
    assert(panel_alarm_observe(&store,&sample,true));unsigned pending=store.count;
    assert(store.words[0]==0x8001 && store.words[1]==0x8000 && store.words[3]==0x8000);
    sample.paused=true;assert(!panel_alarm_observe(&store,&sample,true) && store.count==pending);
    sample.paused=false;sample.fresh=15;sample.reachable=true;memset(sample.words,0,sizeof(sample.words));
    assert(panel_alarm_observe(&store,&sample,true));assert(store.words[0]==0);
    bool recovered=false;
    for(unsigned i=0;i<store.count;i++){const panel_alarm_event_t *x=&store.events[(store.head+i)%128];if(x->code==0x460f && !(x->flags&1))recovered=true;}
    assert(recovered);
    reset();sample.words[0]=1;
    assert(panel_alarm_observe(&store,&sample,true));
    sample.is_3ku=true;
    assert(panel_alarm_observe(&store,&sample,true));
    assert(store.count==2 && store.events[0].code==0x4600 && store.events[1].code==0x5600);
    sample.fresh=0;sample.words[0]=0;
    panel_alarm_observe(&store,&sample,true);
    assert(store.words_3ku[0]==1);
    sample.fresh=15;
    assert(panel_alarm_observe(&store,&sample,true));
    assert(store.words[0]==1 && store.words_3ku[0]==0);
    /* Old queue bytes have the same prefix and original CRC. */
    reset();sample.words[1]=1;panel_alarm_observe(&store,&sample,false);
    const size_t prefix=offsetof(panel_alarm_store_t,legacy_end);
    store.magic=0x4d424101U;
    uint16_t crc=panel_mb_crc((const uint8_t *)&store,prefix);
    memcpy((uint8_t *)&store+prefix,&crc,sizeof(crc));
    assert(!panel_alarm_restore(&store,prefix+1));
    assert(panel_alarm_restore(&store,prefix+sizeof(crc)) && panel_alarm_validate(&store));
    assert(store.count==1 && store.words[1]==1 && !store.words_3ku[1]);
    reset();
    sample.is_3ku=true;sample.words[2]=1;
    assert(panel_alarm_observe(&store,&sample,false) && panel_alarm_assign_time(&store,1800000000,100,1));
    const size_t v2_prefix=offsetof(panel_alarm_store_t,last_epoch_health);
    store.magic=0x4d424102U;
    crc=panel_mb_crc((const uint8_t *)&store,v2_prefix);
    memcpy((uint8_t *)&store+v2_prefix,&crc,sizeof(crc));
    assert(panel_alarm_restore(&store,v2_prefix+4U));
    assert(store.count==1 && store.words_3ku[2]==1 && store.last_epoch_3ku[32]==1800000000);
    assert(panel_alarm_validate(&store));
    /* Known timestamps and pending events survive a restart unchanged. */
    reset();sample.words[2]=1;panel_alarm_observe(&store,&sample,false);
    uint32_t boot=store.next_serial;assert(panel_alarm_assign_time(&store,1800000000,1000,boot));
    assert(panel_alarm_front(&store)->flags&0x80);
    uint32_t timestamp=panel_alarm_front(&store)->epoch;serial=panel_alarm_front(&store)->serial;
    assert(!panel_alarm_assign_time(&store,1800000001,2000,boot));
    panel_alarm_pop(&store,serial);assert(panel_alarm_resync(&store,2100));
    assert(panel_alarm_front(&store)->epoch==timestamp); /* Broker reconnect replay is idempotent. */
    reset();for(unsigned i=0;i<150;i++){sample.words[0]^=1;panel_alarm_observe(&store,&sample,true);}
    assert(store.count<=128 && store.loss_count>0 && (store.sys_active&2));
    panel_alarm_seal(&store);assert(panel_alarm_validate(&store));
    reset(); sample.words[0]=1;
    assert(panel_alarm_observe(&store,&sample,false));
    sample.now_ms=2100; sample.words[0]=0;
    assert(panel_alarm_observe(&store,&sample,false));
    assert(panel_alarm_history_sync(&store,1800000005,5100,1));
    panel_alarm_history_view_t history;
    panel_alarm_history_view(&store,&history);
    assert(history.count==1 && history.entries[0].code==0x4600);
    assert(history.entries[0].occurred==1800000000 && history.entries[0].recovered==1800000002);
    assert(history.entries[0].closed && history.entries[0].fault);
    while(panel_alarm_front(&store)){
        panel_alarm_assign_time(&store,1800000005,5100,1);
        panel_alarm_pop(&store,panel_alarm_front(&store)->serial);
    }
    assert(panel_alarm_resync(&store,5200));
    panel_alarm_history_view(&store,&history);
    assert(history.count==1); /* ACKs and broker reconnect do not change local history. */
    panel_alarm_seal(&store);
    assert(panel_alarm_restore(&store,sizeof(store)));
    panel_alarm_history_view(&store,&history);
    assert(history.entries[0].recovered==1800000002);
    reset(); sample.is_3ku=true;sample.words[1]=1;
    assert(panel_alarm_observe(&store,&sample,false));
    const size_t v3_prefix=offsetof(panel_alarm_store_t,history);
    store.magic=0x4d424103U;
    crc=panel_mb_crc((const uint8_t *)&store,v3_prefix);
    memcpy((uint8_t *)&store+v3_prefix,&crc,sizeof(crc));
    assert(panel_alarm_restore(&store,v3_prefix+4U));
    assert(store.count==1 && store.words_3ku[1]==1 && !store.history_count);
    reset(); sample.words[0]=1;
    assert(panel_alarm_observe(&store,&sample,false));
    boot=store.next_serial; /* Power loss before clock sync. */
    sample.words[0]=0;sample.now_ms=200;
    assert(panel_alarm_observe(&store,&sample,false));
    assert(panel_alarm_history_sync(&store,1800000010,1200,boot));
    panel_alarm_history_view(&store,&history);
    assert(history.count==1 && history.entries[0].closed && !history.entries[0].occurred);
    assert(history.entries[0].recovered==1800000009);
    reset();
    for(unsigned i=0;i<PANEL_ALARM_HISTORY_DEPTH+2U;i++){
        sample.words[0]=1;sample.now_ms=1000U*i;
        assert(panel_alarm_observe(&store,&sample,false));
        sample.words[0]=0;sample.now_ms+=100;
        assert(panel_alarm_observe(&store,&sample,false));
    }
    assert(panel_alarm_history_sync(&store,1800000100,100000,1));
    panel_alarm_history_view(&store,&history);
    assert(history.count==PANEL_ALARM_HISTORY_DEPTH);
    assert(history.entries[0].occurred==1800000033 &&
           history.entries[PANEL_ALARM_HISTORY_DEPTH-1].occurred==1800000002);
    panel_alarm_seal(&store);assert(panel_alarm_validate(&store));
    puts("PASS alarms: first active/high bits, independent fresh words, missing never clears, active/recovered per bit, persistent CRC/queue, timestamp gate, reconnect replay and explicit overflow");return 0;
}
