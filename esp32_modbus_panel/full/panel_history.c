#include "panel_health.h"
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#endif

/* Only main_loop writes, after the existing alarm journal is initialized.
 * The LCD and BLE read RAM snapshots. Never erase, migrate, or reinitialize
 * an alarm partition when diagnostics have insufficient space. */
typedef struct {
    uint32_t version,boot;
    uint8_t reasons[PANEL_HISTORY_BOOTS],count;
    panel_fault_record_t faults[PANEL_HISTORY_FAULTS];
} history_store_t;
static portMUX_TYPE history_lock=portMUX_INITIALIZER_UNLOCKED;
static history_store_t store;
static panel_runtime_info_t runtime;
static bool writable,dirty,attempted;
static uint32_t last_write,last_sample;
static const char partition[]="alarm_nvs";

static bool save_history(void)
{
    nvs_stats_t stats;
    nvs_handle_t handle;
    if(!writable || nvs_get_stats(partition,&stats)!=ESP_OK || stats.free_entries<256 ||
       nvs_open_from_partition(partition,"panel_health",NVS_READWRITE,&handle)!=ESP_OK)return false;
    bool ok=nvs_set_blob(handle,"records1",&store,sizeof(store))==ESP_OK && nvs_commit(handle)==ESP_OK;
    nvs_close(handle);
    return ok;
}

void panel_history_init(void)
{
    nvs_handle_t h;
    esp_err_t err=nvs_open_from_partition(partition,"panel_health",NVS_READONLY,&h);
    size_t len=sizeof(store);
    if(err==ESP_OK){
        err=nvs_get_blob(h,"records1",&store,&len);
        nvs_close(h);
    }
    bool valid=err==ESP_OK && len==sizeof(store) && store.version==1 &&
               store.count<=PANEL_HISTORY_BOOTS;
    writable=valid || err==ESP_ERR_NVS_NOT_FOUND;
    if(!valid)store=(history_store_t){.version=1};
    if(store.boot==UINT32_MAX)store=(history_store_t){.version=1};
    store.boot++;
    memmove(store.reasons+1,store.reasons,PANEL_HISTORY_BOOTS-1);
    store.reasons[0]=(uint8_t)esp_reset_reason();
    if(store.count<PANEL_HISTORY_BOOTS)store.count++;
    runtime=(panel_runtime_info_t){.boot=store.boot,.count=store.count};
    memcpy(runtime.reasons,store.reasons,sizeof(store.reasons));
    runtime.durable=save_history();
    dirty=!runtime.durable;attempted=dirty;last_write=last_sample=0;
}

void panel_runtime_info(panel_runtime_info_t *out)
{
    portENTER_CRITICAL(&history_lock);
    *out=runtime;
    portEXIT_CRITICAL(&history_lock);
}

bool panel_fault_history(unsigned index,panel_fault_record_t *out)
{
    if(index>=PANEL_HISTORY_FAULTS || !out)return false;
    portENTER_CRITICAL(&history_lock);
    *out=store.faults[index];
    portEXIT_CRITICAL(&history_lock);
    return out->boot && out->point[1].present;
}

void panel_history_tick(void)
{
    uint32_t now=(uint32_t)(esp_timer_get_time()/1000);
    if(now-last_sample<500U)return;
    last_sample=now;
    panel_health_t health;
    if(panel_health_read(&health) && health.point[1].present && health.address){
        panel_fault_record_t *r=&store.faults[0];
        bool fresh=r->boot!=store.boot || r->context!=health.context ||
                   r->point[1].ms!=health.point[1].ms;
        if(fresh || (!r->point[2].present && health.point[2].present)){
            portENTER_CRITICAL(&history_lock);
            if(fresh)memmove(r+1,r,sizeof(store.faults)-sizeof(*r));
            r->boot=store.boot;r->context=health.context;
            r->address=health.address;r->profile=health.profile;
            memcpy(r->point,health.point,sizeof(r->point));
            runtime.durable=false;
            portEXIT_CRITICAL(&history_lock);
            dirty=true;
        }
    }
    /* Allow the after-sample to arrive. Coalesce repeated fault edges. */
    const panel_fault_record_t *latest=&store.faults[0];
    if(dirty && writable && (!attempted || now-last_write>=60000U) &&
       (latest->boot!=store.boot || latest->point[2].present || now-latest->point[1].ms>=3500U)){
        last_write=now;attempted=true;
        dirty=!save_history();
    }
    uint32_t bridge,bms;
    panel_stack_watermarks(&bridge,&bms);
    uint32_t main_stack=uxTaskGetStackHighWaterMark(NULL);
    uint32_t heap=esp_get_free_heap_size();
    uint32_t block=heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    portENTER_CRITICAL(&history_lock);
    runtime.durable=!dirty;
    runtime.main_stack=main_stack;runtime.bridge_stack=bridge;runtime.bms_stack=bms;
    runtime.heap=heap;runtime.block=block;
    portEXIT_CRITICAL(&history_lock);
}
