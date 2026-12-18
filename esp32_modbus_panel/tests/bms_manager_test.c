#include "panel_catalog.h"
#include "direct_protocol.h"
#include <assert.h>
#include <stdio.h>
static unsigned writes;
static bool panel_bus_submit_in_context(const panel_command_t *cmd,uint32_t context,uint32_t *seq)
{
    assert(context==7 && cmd->address==0x4106 && cmd->value==3);
    *seq=++writes;return true;
}
#include "panel_bms_manager.h"
int main(void)
{
    panel_snapshot_t s={.config={.address=1,.profile_override=PANEL_PROFILE_3KU},.context_generation=7,.now_ms=1200};
    panel_store(&s,0x42,2,1200);panel_store(&s,0x150,4,1200);panel_store(&s,0x179,6000,1200);
    direct_bms_measurement_t b={.voltage_10mv=5200,.charge_max_deciamp=399,.charge_max_decivolt=560,
        .discharge_min_decivolt=440,.pack_ms=1200,.limits_ms=1200,.alarms_ms=1200,.valid_groups=BMS_PACK|BMS_LIMITS};
    panel_bms_manager_t m={0};
    panel_bms_manage(&m,&s,&b,1200,1,false,false,false,false);assert(!writes);
    b.valid_groups|=BMS_ALARMS;
    for(unsigned i=0;i<3;i++){
        panel_bms_manage(&m,&s,&b,1200,1,i==0,i==1,i==2,false);
    }
    panel_bms_manage(&m,&s,&b,1200,1,false,false,false,false);assert(!writes);
    s.now_ms=1300;b.pack_ms=b.alarms_ms=b.limits_ms=1300;
    b.warning=1;panel_bms_manage(&m,&s,&b,1300,1,false,false,false,false);assert(!writes);
    b.warning=0;panel_bms_manage(&m,&s,&b,1300,1,false,false,false,false);
    assert(writes==1 && m.pending_slot==1);
    panel_result_t *r=panel_result_record(&s,1,PANEL_WRITE_CONFIRMED,0);
    r->readback_valid=true;r->readback_value=3;panel_store(&s,0x179,3000,2200);
    s.now_ms=2300;panel_bms_manage(&m,&s,&b,1300,1,false,false,false,false);
    assert(!m.pending_slot && m.limits[1].applied==3 && m.limits[1].ceiling==6);
    panel_bms_manage(&m,&s,&b,1300,2,false,false,false,false);
    assert(!m.limits[1].ceiling && !m.limits[1].applied);
    panel_store(&s,0x179,6000,2300);
    panel_bms_manage(&m,&s,&b,1300,2,false,false,false,false);
    assert(m.blocked_stamp==1300 && m.bms_write_attempted[1] && writes==1);
    panel_bms_manage(&m,&s,&b,1300,2,false,true,false,false);
    s.now_ms=2400;b.pack_ms=b.alarms_ms=b.limits_ms=2400;
    panel_bms_manage(&m,&s,&b,2400,2,false,false,false,false);
    assert(writes==1 && !m.blocked_stamp && m.last_bms_write[1]==1300);
    s.context_generation=8;s.now_ms=63000;
    panel_store(&s,0x42,2,63000);panel_store(&s,0x150,4,63000);panel_store(&s,0x179,6000,63000);
    b.pack_ms=b.alarms_ms=b.limits_ms=62900;
    for(unsigned i=0;i<3;i++)panel_bms_manage(&m,&s,&b,62900,2,false,false,false,false);
    assert(writes==1 && m.blocked_stamp==62900);
    s.context_generation=7;
    panel_bms_manage(&m,&s,&b,62900,2,false,false,false,false);
    b.pack_ms=b.alarms_ms=b.limits_ms=63000;
    panel_bms_manage(&m,&s,&b,63000,2,false,false,false,false);
    assert(writes==2);
    puts("PASS independent battery task: missing alarm, pause, detection, read-only, receipt, protocol change");
}
