#include "panel_energy.h"
#include "panel_preferences.h"
#include <string.h>
#include <time.h>
#ifdef ESP_PLATFORM
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"
#endif

/* Estimates over the intervals actually observed by the panel. Never extend
 * through gaps, clock resets, bus reconfiguration or a restart. */
enum { DAY_S=86400, MAX_GAP_S=3, CHECKPOINT_MS=900000, FRESH_MS=2000 };
typedef struct {
    int32_t day;
    uint32_t pv_ws,load_ws,seconds;
} bucket_t;
typedef struct {
    uint8_t address,profile;
    uint16_t version;
    bucket_t days[PANEL_ENERGY_DAYS];
} history_t;

static history_t history;
static int32_t today;
static portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;

bool panel_energy_get(unsigned ago,panel_energy_day_t *out)
{
    if(!out || ago>=PANEL_ENERGY_DAYS)return false;
    portENTER_CRITICAL(&lock);
    int32_t day=today-(int32_t)ago;
    bucket_t b=history.days[(uint32_t)day%PANEL_ENERGY_DAYS];
    portEXIT_CRITICAL(&lock);
    if(day<=0 || b.day!=day || !b.seconds)return false;
    *out=(panel_energy_day_t){day,b.pv_ws/3600U,b.load_ws/3600U,b.seconds};
    return true;
}

bool panel_energy_extract(const panel_snapshot_t *s,panel_energy_sample_t *out)
{
    if(!s || !out || s->scanning || !panel_online(s) || !s->config.address)return false;
    panel_profile_t p=panel_effective_profile(s);
    if(!panel_profile_supported(p) || (s->detected_profile!=PANEL_PROFILE_UNKNOWN &&
       !panel_profile_same_family(p,s->detected_profile)))return false;
    uint16_t load;
    uint32_t pv;
    bool fresh;
    /* Output W is signed. Do not count negative/invalid values as consumption.
     * Reject either PV sentinel before summing a dual-input 3KU. */
    if(!panel_fresh_at_age(s,0x5b,FRESH_MS) || !panel_value(s,0x5b,&load) ||
       load>=INT16_MAX || !panel_pv_watts_at_age(s,FRESH_MS,&pv,&fresh) ||
       !fresh || pv>=INT16_MAX)return false;
    *out=(panel_energy_sample_t){s->context_generation,(uint16_t)pv,load,s->config.address,p};
    return true;
}

static bool load_history(history_t *h)
{
    nvs_handle_t handle;
    esp_err_t e=nvs_open("panel_energy",NVS_READONLY,&handle);
    if(e==ESP_ERR_NVS_NOT_FOUND)return true;
    if(e!=ESP_OK)return false;
    size_t len=sizeof(*h);
    e=nvs_get_blob(handle,"week1",h,&len);
    nvs_close(handle);
    if(e==ESP_ERR_NVS_NOT_FOUND)return true;
    if(e!=ESP_OK || len!=sizeof(*h) || h->version!=1)return false;
    for(unsigned i=0;i<PANEL_ENERGY_DAYS;i++){
        const bucket_t *b=&h->days[i];
        if(b->seconds>DAY_S || b->pv_ws>b->seconds*32766U ||
           b->load_ws>b->seconds*32766U)return false;
    }
    return true;
}

static bool checkpoint(void)
{
    /* Leave existing settings and credentials headroom. NVS validates blob
     * checksums. The single writer never holds the UI lock during flash I/O. */
    nvs_stats_t st;
    nvs_handle_t handle;
    if(nvs_get_stats(NULL,&st)!=ESP_OK || st.free_entries<64 ||
       nvs_open("panel_energy",NVS_READWRITE,&handle)!=ESP_OK)return false;
    bool ok=nvs_set_blob(handle,"week1",&history,sizeof(history))==ESP_OK &&
        nvs_commit(handle)==ESP_OK;
    nvs_close(handle);
    return ok;
}

static void accumulate(int32_t day,uint32_t seconds,uint32_t pv,uint32_t load)
{
    if(!seconds)return;
    bucket_t *b=&history.days[(uint32_t)day%PANEL_ENERGY_DAYS];
    if(b->day!=day)*b=(bucket_t){.day=day};
    if(b->seconds+seconds>DAY_S)return;
    b->seconds+=seconds;
    b->pv_ws+=pv*seconds;
    b->load_ws+=load*seconds;
}

void panel_energy_poll(void)
{
    static bool started,can_save,dirty,ready;
    static uint32_t last_tick,last_save,last_ms;
    static int64_t last_wall;
    static panel_energy_sample_t prev;
    uint32_t now=(uint32_t)(esp_timer_get_time()/1000);
    if(started && now-last_tick<1000U)return;
    last_tick=now;
    if(!started){
        history_t saved={0};
        can_save=load_history(&saved);
        if(can_save){
            portENTER_CRITICAL(&lock);
            history=saved;
            portEXIT_CRITICAL(&lock);
        }
        started=true;
        last_save=now;
    }
    panel_preferences_t prefs;
    int64_t wall=time(NULL);
    if(wall<1577836800 || wall>=4102444800LL || !panel_preferences_try_get(&prefs)){
        ready=false;
        return;
    }
    wall+=prefs.timezone*60;
    int32_t day=(int32_t)(wall/DAY_S);
    panel_energy_sample_t cur;
    bool ok=panel_energy_sample(&cur);
    int64_t dt=wall-last_wall;
    uint32_t elapsed=now-last_ms;
    /* Seconds and monotonic uptime must describe the same short interval.
     * A backward clock correction must not count the same seconds twice. */
    bool valid=ok && ready && prev.context==cur.context && dt>0 && dt<=MAX_GAP_S &&
        elapsed<=MAX_GAP_S*1000U && elapsed>=(dt-1)*1000 && elapsed<=(dt+1)*1000;
    uint32_t into_day=(uint32_t)(wall%DAY_S);
    portENTER_CRITICAL(&lock);
    today=day;
    if(ok && (cur.address!=history.address || cur.profile!=history.profile)){
        history=(history_t){.profile=cur.profile,.address=cur.address,.version=1};
        valid=false;
        last_wall=0;
    }
    if(valid){
        uint32_t pv=(prev.pv_w+cur.pv_w+1U)/2U;
        uint32_t load=(prev.load_w+cur.load_w+1U)/2U;
        uint32_t current=(uint32_t)dt>into_day?into_day:(uint32_t)dt;
        accumulate(day-1,(uint32_t)dt-current,pv,load);
        accumulate(day,current,pv,load);
        dirty=true;
    }
    portEXIT_CRITICAL(&lock);
    ready=ok && wall>last_wall;
    if(ready){prev=cur;last_ms=now;last_wall=wall;}
    if(can_save && dirty && ok && now-last_save>=CHECKPOINT_MS){
        last_save=now;
        dirty=!checkpoint();
    }
}
