#include "full_modbus_map.h"
#include "panel_ui.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    panel_snapshot_t sample={.config={.address=1,.baud=9600,.profile_override=PANEL_PROFILE_3KU}};
    const uint16_t regs[]={0x42,0x50,0x53,0x58,0x5b,0x5e,0x80,0x81,0x84,0x85,0x96,0x98,0x9b};
    for(unsigned i=0;i<sizeof(regs)/sizeof(regs[0]);i++)assert(panel_store(&sample,regs[i],10,100));
    panel_store(&sample,0x42,4,100);
    panel_ui_t ui={.page=PANEL_PAGE_DETAILS};
    panel_view_t view;
    panel_home_readings_t home;

    sample.now_ms=30099;
    assert(!panel_online(&sample) && !panel_fresh(&sample,0x50));
    full_mb_home(&sample,NULL,&home);
    for(unsigned i=0;i<PANEL_HOME_COUNT;i++)
        assert((home.meter[i].fresh&(PANEL_HOME_VOLTAGE|PANEL_HOME_POWER))==
               (PANEL_HOME_VOLTAGE|PANEL_HOME_POWER));
    panel_ui_view(&ui,&sample,&view);
    assert(!(view.stale_rows&((1U<<0)|(1U<<3))));

    sample.now_ms=30100;
    full_mb_home(&sample,NULL,&home);
    for(unsigned i=0;i<PANEL_HOME_COUNT;i++){
        assert((home.meter[i].available&(PANEL_HOME_VOLTAGE|PANEL_HOME_POWER))==
               (PANEL_HOME_VOLTAGE|PANEL_HOME_POWER));
        assert(!home.meter[i].fresh);
    }
    panel_ui_view(&ui,&sample,&view);
    assert((view.stale_rows&((1U<<0)|(1U<<3)))==((1U<<0)|(1U<<3)));

    assert(panel_store(&sample,0x50,2300,sample.now_ms));
    full_mb_home(&sample,NULL,&home);
    assert(home.meter[PANEL_HOME_GRID].fresh==PANEL_HOME_VOLTAGE);
    assert(home.meter[PANEL_HOME_GRID].decivolts==2300);
    panel_ui_view(&ui,&sample,&view);
    assert(!(view.stale_rows&(1U<<0)) && (view.stale_rows&(1U<<3)));
    puts("PASS display age: cached readings become historical at 30 s and recover per reading; operational freshness stays strict");
}
