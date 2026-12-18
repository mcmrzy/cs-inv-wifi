#include "panel_energy.h"
#include "panel_preferences.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static int64_t clock_us;
static time_t fake_wall;
static uint8_t storage[256];
static size_t size;
static unsigned writes, lock_depth;
static bool commit_fail, available=true;
static panel_snapshot_t bus;
static panel_preferences_t mock_prefs;

#define portMUX_TYPE unsigned
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(p) do { assert(!*(p)); ++*(p); ++lock_depth; } while (0)
#define portEXIT_CRITICAL(p) do { assert(*(p)); --*(p); --lock_depth; } while (0)
#define ESP_OK 0
#define ESP_ERR_NVS_NOT_FOUND 1
#define NVS_READONLY 0
#define NVS_READWRITE 1
typedef int esp_err_t;
typedef unsigned nvs_handle_t;
typedef struct {unsigned free_entries;} nvs_stats_t;
static unsigned free_entries=500;
static int nvs_get_stats(const char *p,nvs_stats_t *st){
    assert(!p && !lock_depth);
    st->free_entries=free_entries;
    return ESP_OK;
}
static int nvs_open(const char *name,int rw,nvs_handle_t *h){
    assert(!lock_depth && strlen(name)<=15);*h=rw;
    return !rw && !size ? ESP_ERR_NVS_NOT_FOUND : ESP_OK;
}
static int nvs_get_blob(nvs_handle_t h,const char *key,void *dst,size_t *len){
    assert(!h && !lock_depth && strlen(key)<=15 && *len>=size);
    memcpy(dst,storage,size);*len=size;return ESP_OK;
}
static int nvs_set_blob(nvs_handle_t h,const char *key,const void *src,size_t n){
    assert(h && !lock_depth && strlen(key)<=15 && n<=sizeof(storage));
    ++writes;
    if(!commit_fail){memcpy(storage,src,n);size=n;}
    return ESP_OK;
}
static int nvs_commit(nvs_handle_t h){assert(h && !lock_depth);return commit_fail?-1:ESP_OK;}
static void nvs_close(nvs_handle_t h){(void)h;}
static int64_t esp_timer_get_time(void){return clock_us;}
bool panel_preferences_try_get(panel_preferences_t *p){*p=mock_prefs;return true;}
bool panel_energy_sample(panel_energy_sample_t *out){
    return available && panel_energy_extract(&bus,out);
}
#define time(x) fake_wall
#include "../full/panel_energy.c"
#undef time

static void sample(unsigned delta,uint16_t pv,uint16_t load){
    fake_wall+=delta;clock_us+=(int64_t)delta*1000000;
    bus.now_ms=(uint32_t)(clock_us/1000);
    panel_store(&bus,0x42,3,bus.now_ms);
    panel_store(&bus,0x5b,load,bus.now_ms);
    panel_store(&bus,0xa0,pv,bus.now_ms);
    panel_store(&bus,0x98,pv/2U,bus.now_ms);
    panel_store(&bus,0x9b,pv-pv/2U,bus.now_ms);
    panel_energy_poll();
}

int main(void){
    panel_energy_day_t d;
    bus.config=(panel_config_t){.address=1,.profile_override=PANEL_PROFILE_6KU};
    clock_us=((int64_t)UINT32_MAX-7000)*1000;
    sample(1,100,200);sample(1,100,200);
    assert(!panel_energy_get(0,&d));
    mock_prefs.timezone=480;
    fake_wall=(time_t)21001*86400-28800-11;
    sample(1,3600,1800);
    for(unsigned i=0;i<10;i++)sample(1,3600,1800);
    assert(panel_energy_get(1,&d) && d.day==21000 && d.pv_wh==10 && d.load_wh==5 && d.seconds==10);
    assert(!panel_energy_get(0,&d) && !panel_energy_get(7,&d) && !panel_energy_get(0,NULL));
    sample(1,3600,0);
    sample(10,3600,0);
    sample(1,0xffff,0);sample(1,3600,0);
    sample(1,3600,0xffff);sample(1,3600,0);
    bus.scanning=true;sample(1,3600,0);bus.scanning=false;sample(1,3600,0);
    bus.context_generation++;sample(1,3600,0);
    fake_wall+=200;sample(1,3600,0);
    assert(panel_energy_get(0,&d) && d.seconds==1 && d.pv_wh==1 && d.load_wh==0);
    fake_wall-=100;sample(1,3600,0);sample(1,3600,0);
    assert(panel_energy_get(0,&d) && d.seconds==1);
    fake_wall+=100;sample(1,3600,0);
    bus.config.profile_override=PANEL_PROFILE_3KU;
    sample(1,2501,0);assert(!panel_energy_get(0,&d));
    sample(1,2501,0);assert(panel_energy_get(0,&d) && d.seconds==1);
    panel_energy_sample_t m;
    assert(panel_energy_extract(&bus,&m) && m.pv_w==2501);
    panel_store(&bus,0x98,0x8000,bus.now_ms);assert(!panel_energy_extract(&bus,&m));
    sample(1,2501,0);bus.now_ms+=2001;assert(!panel_energy_extract(&bus,&m));
    bus.config.address=2;sample(1,3600,1800);assert(!panel_energy_get(0,&d));
    for(unsigned i=0;i<3600;i++)sample(1,3600,1800);
    assert(panel_energy_get(0,&d) && d.pv_wh==3600 && d.load_wh==1800);
    assert(writes && writes<=4);
    history_t recovered={0};
    assert(load_history(&recovered) && recovered.profile==PANEL_PROFILE_3KU && recovered.address==2);
    assert(recovered.days[21001%7].seconds>=2700 && recovered.days[21001%7].seconds<=3600);
    recovered.days[21001%7].seconds=DAY_S+1;
    memcpy(storage,&recovered,sizeof(recovered));
    assert(!load_history(&recovered));
    uint32_t saved=writes;
    free_entries=8;
    for(unsigned i=0;i<3600;i++)sample(1,3600,1800);
    assert(saved==writes);
    free_entries=500;commit_fail=true;
    for(unsigned i=0;i<3600;i++)sample(1,3600,1800);
    assert(writes>saved && writes-saved<=4);
    commit_fail=false;
    for(unsigned day=1;day<=8;day++){
        sample(86400,3600,1800);sample(1,3600,1800);sample(1,3600,1800);
    }
    for(unsigned i=0;i<7;i++)assert(panel_energy_get(i,&d) && d.day==(int)(21009-i) && d.seconds==2);
    assert(!panel_energy_get(7,&d));
    sample(8*86400,3600,1800);assert(!panel_energy_get(6,&d));
    puts("PASS energy: measured Wh, coverage, 3KU, gaps, midnight, wrap, clock, context, NVS budget");
}
