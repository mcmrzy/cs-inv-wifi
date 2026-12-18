#include "full_alarm_service.h"
#include "panel_alarm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <time.h>
#ifdef PANEL_ALARM_HOST
#include "alarm_service_test_sdk.h"
#else
#include "panel_bus.h"
#include "config.h"
#include "mqtt_handler.h"
#include "ota_service.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#endif
typedef struct {int id;uint32_t generation;} alarm_ack_t;
static panel_alarm_store_t s_store __attribute__((aligned(4)));
static StaticQueue_t s_ack_control;
static uint8_t s_ack_storage[16*sizeof(alarm_ack_t)];
static QueueHandle_t s_acks;
static atomic_uint s_generation;
static atomic_uint s_local_active;
static panel_grid_monitor_t s_grid;
static portMUX_TYPE s_history_lock=portMUX_INITIALIZER_UNLOCKED;
static panel_alarm_history_view_t s_history_view;
static nvs_handle_t s_nvs;
static char s_key[12],s_json[160];
static char s_durable_version;
static bool s_journal_dedicated;
static const char journal_partition[]="alarm_nvs";
static const char journal_namespace[]="mb_alarm";
static bool s_ready,s_dirty,s_write_error,s_enqueue_error,s_clock_waiting;
static int s_inflight=-1;
static uint32_t s_inflight_serial,s_inflight_generation,s_sent_ms,s_boot_serial,s_started_ms;
static uint32_t s_retry_ms,s_seen_generation,s_log_ms;
static uint32_t s_resume_ms;
static uint32_t s_health_ms;
static bool s_was_paused;
static const char *TAG="mb_alarm";
/* An NVS blob update must fit alongside its previous copy. */
enum { JOURNAL_RESERVE_ENTRIES=2*((sizeof(panel_alarm_store_t)+31)/32+4) };
static uint32_t clock_ms(void){return (uint32_t)(esp_timer_get_time()/1000);}
void full_alarm_transport_reset(void){atomic_fetch_add(&s_generation,1);}
static void transport_notice(int id)
{
    if(!s_acks)return;
    alarm_ack_t ack={id,atomic_load(&s_generation)};
    /* A lost ACK must not strand the journal forever. Replay is safe because
     * the persisted envelope keeps the same event timestamp and identity. */
    if(xQueueSend(s_acks,&ack,0)!=pdTRUE)full_alarm_transport_reset();
}
void full_alarm_puback(int id){if(id>=0)transport_notice(id);}
void full_alarm_expired(int id){if(id>=0)transport_notice(~id);}
bool full_alarm_needs_attention(void)
{
    return full_alarm_local_active()!=0;
}
uint16_t full_alarm_local_active(void)
{
    return atomic_load(&s_local_active);
}
void full_alarm_history_snapshot(panel_alarm_history_view_t *out)
{
    portENTER_CRITICAL(&s_history_lock);
    *out=s_history_view;
    portEXIT_CRITICAL(&s_history_lock);
}
static void publish_history(void)
{
    panel_alarm_history_view_t latest;
    panel_alarm_history_view(&s_store,&latest);
    portENTER_CRITICAL(&s_history_lock);
    s_history_view=latest;
    portEXIT_CRITICAL(&s_history_lock);
}
static void sample_service_health(uint32_t now)
{
    uint8_t active=0;
    if(!s_ready)active|=PANEL_ALARM_LOCAL_MASK(PANEL_ALARM_JOURNAL);
    if(s_write_error)active|=PANEL_ALARM_LOCAL_MASK(PANEL_ALARM_STORAGE);
    if(s_enqueue_error || (s_inflight>=0 && now-s_sent_ms>10000U))
        active|=PANEL_ALARM_LOCAL_MASK(PANEL_ALARM_DELIVERY);
    if(s_clock_waiting && now-s_started_ms>30000U)
        active|=PANEL_ALARM_LOCAL_MASK(PANEL_ALARM_CLOCK);
    s_dirty=panel_alarm_observe_health(&s_store,active,now)||s_dirty;
    const unsigned bus_mask=PANEL_ALARM_LOCAL_MASK(PANEL_ALARM_COMM)|
        PANEL_ALARM_LOCAL_MASK(PANEL_ALARM_LOSS)|PANEL_ALARM_LOCAL_MASK(PANEL_ALARM_UNKNOWN);
    atomic_store(&s_local_active,active|(s_store.sys_active&bus_mask)|panel_alarm_grid_mask(&s_store));
}

static esp_err_t read_journal(nvs_handle_t handle,char version,panel_alarm_store_t *out,bool *upgraded)
{
    char key[sizeof(s_key)];
    memcpy(key,s_key,sizeof(key));key[0]=version;
    size_t size=sizeof(*out);
    esp_err_t err=nvs_get_blob(handle,key,out,&size);
    if(err==ESP_OK && (!panel_alarm_restore(out,size) ||
                       strncmp(out->identity,g_device_sn,sizeof(out->identity))))return ESP_ERR_INVALID_STATE;
    if(err==ESP_OK && upgraded)*upgraded=size!=sizeof(*out);
    return err;
}

static esp_err_t read_shared_journal(nvs_handle_t handle,panel_alarm_store_t *out,char *version,bool *upgraded)
{
    for(char key='t';key>='q';key--){
        esp_err_t err=read_journal(handle,key,out,upgraded);
        if(err!=ESP_ERR_NVS_NOT_FOUND){if(version)*version=key;return err;}
    }
    return ESP_ERR_NVS_NOT_FOUND;
}

static bool reclaim_shared_journals(bool force)
{
    nvs_stats_t before;
    if(nvs_get_stats("nvs",&before)!=ESP_OK ||
       (!s_journal_dedicated && (s_durable_version<='q' ||
        (!force && before.available_entries>=JOURNAL_RESERVE_ENTRIES))))return false;

    panel_alarm_store_t *copy=malloc(sizeof(*copy));
    if(!copy)return false;
    nvs_handle_t shared=s_nvs;
    char end=s_durable_version;
    if(s_journal_dedicated){
        if(nvs_open(journal_namespace,NVS_READWRITE,&shared)!=ESP_OK){free(copy);return false;}
        char latest=0;
        /* Require an exact migrated copy before removing the previous primary.
         * A rollback may have written a different journal to shared NVS. */
        if(read_shared_journal(shared,copy,&latest,NULL)!=ESP_OK || memcmp(copy,&s_store,sizeof(*copy))){
            nvs_close(shared);free(copy);return false;
        }
        end=latest+1;
    }
    char key[sizeof(s_key)];
    memcpy(key,s_key,sizeof(key));
    unsigned removed=0;
    for(char version='q';version<end;version++){
        key[0]=version;
        if(read_journal(shared,version,copy,NULL)!=ESP_OK)continue;
        esp_err_t err=nvs_erase_key(shared,key);
        if(err!=ESP_OK){ESP_LOGW(TAG,"Old journal erase failed: %s",esp_err_to_name(err));break;}
        removed++;
    }
    free(copy);
    esp_err_t result=removed?nvs_commit(shared):ESP_OK;
    if(s_journal_dedicated)nvs_close(shared);
    nvs_stats_t after;
    if(nvs_get_stats("nvs",&after)==ESP_OK)
        ESP_LOGW(TAG,"NVS pressure: available=%u -> %u entries, old journals removed=%u, commit=%s",
            (unsigned)before.available_entries,(unsigned)after.available_entries,removed,esp_err_to_name(result));
    return removed && result==ESP_OK;
}
static bool checkpoint(void)
{
    if(!s_ready)return true; /* A damaged journal is preserved; use RAM until reboot. */
    if(!s_dirty)return true;
    panel_alarm_seal(&s_store);
    esp_err_t err=nvs_set_blob(s_nvs,s_key,&s_store,sizeof(s_store));
    if(err==ESP_ERR_NVS_NOT_ENOUGH_SPACE && !s_journal_dedicated && !s_write_error && reclaim_shared_journals(true))
        err=nvs_set_blob(s_nvs,s_key,&s_store,sizeof(s_store));
    if(err==ESP_OK)err=nvs_commit(s_nvs);
    s_write_error=err!=ESP_OK;
    if(s_write_error){
        if((int32_t)(clock_ms()-s_log_ms)>=0){ESP_LOGE(TAG,"Journal commit failed: %s; pending=%u retained, no new publish",esp_err_to_name(err),s_store.count);s_log_ms=clock_ms()+30000U;}
        s_retry_ms=clock_ms()+1000U;return false;
    }
    s_durable_version='t';s_dirty=false;return true;
}
static bool open_journal(void)
{
    uint32_t hash=2166136261U;
    for(const char *p=g_device_sn;*p;p++)hash=(hash^(uint8_t)*p)*16777619U;
    snprintf(s_key,sizeof(s_key),"t%08lx",(unsigned long)hash);
    esp_err_t err=nvs_flash_init_partition(journal_partition);
    s_journal_dedicated=err==ESP_OK;
    if(s_journal_dedicated)err=nvs_open_from_partition(journal_partition,journal_namespace,NVS_READWRITE,&s_nvs);
    else if(err==ESP_ERR_NOT_FOUND)err=nvs_open(journal_namespace,NVS_READWRITE,&s_nvs);
    if(err!=ESP_OK){ESP_LOGE(TAG,"Journal open failed: %s",esp_err_to_name(err));return false;}
    char stored_version=0;
    bool upgraded=false;
    if(s_journal_dedicated){
        err=read_journal(s_nvs,'t',&s_store,&upgraded);
        if(err==ESP_OK)stored_version='t';
        if(err==ESP_ERR_NVS_NOT_FOUND){
            nvs_handle_t shared;
            err=nvs_open(journal_namespace,NVS_READONLY,&shared);
            if(err==ESP_OK){
                err=read_shared_journal(shared,&s_store,NULL,NULL);
                nvs_close(shared);
            }
        }
    }else{
        err=read_shared_journal(s_nvs,&s_store,&stored_version,&upgraded);
    }
    if(err==ESP_ERR_NVS_NOT_FOUND){
        panel_alarm_init(&s_store);snprintf(s_store.identity,sizeof(s_store.identity),"%s",g_device_sn);s_dirty=true;
    }else if(err!=ESP_OK){
        ESP_LOGE(TAG,"Journal read failed (%s); retained for diagnosis, using RAM",esp_err_to_name(err));
        nvs_close(s_nvs);return false;
    }else{
        s_durable_version=stored_version;
        s_dirty=stored_version!='t' || upgraded;
    }
    ESP_LOGI(TAG,"RAW Modbus alarms ready: pending=%u lost_bursts=%lu V1 topic=alarm journal=%u bytes partition=%s",
        s_store.count,(unsigned long)s_store.loss_count,(unsigned)sizeof(s_store),
        s_journal_dedicated?journal_partition:"nvs");return true;
}
bool full_alarm_init(void)
{
    s_started_ms=clock_ms();
    s_grid=(panel_grid_monitor_t){0};
    s_durable_version=0;
    s_acks=xQueueCreateStatic(16,sizeof(alarm_ack_t),s_ack_storage,&s_ack_control);
    s_ready=s_acks && g_device_sn[0] && open_journal();
    if(!s_ready)panel_alarm_init(&s_store);
    s_boot_serial=s_store.next_serial;
    /* Reclaim only versions older than the last verified, durable journal. */
    if(s_ready && checkpoint())(void)reclaim_shared_journals(false);
    sample_service_health(s_started_ms);
    publish_history();
    return s_ready;
}
static bool sync_history_time(uint32_t epoch,uint32_t now)
{
    bool changed=panel_alarm_history_sync(&s_store,epoch,now,s_boot_serial);
    s_dirty=changed||s_dirty;
    return changed;
}
static void alarm_tick(uint32_t now,uint32_t epoch,bool *history_timed)
{
    uint32_t generation=atomic_load(&s_generation);
    alarm_ack_t ack;
    while(xQueueReceive(s_acks,&ack,0)==pdTRUE){
        if(s_inflight>=0 && ack.id==~s_inflight && ack.generation==s_inflight_generation && generation==s_inflight_generation){
            ESP_LOGW(TAG,"SDK expired id=%d; journal retained for replay",s_inflight);
            s_inflight=-1;s_retry_ms=now;s_enqueue_error=true;
        }
        if(s_inflight>=0 && ack.id==s_inflight && ack.generation==s_inflight_generation && generation==s_inflight_generation){
            if(panel_alarm_pop(&s_store,s_inflight_serial))s_dirty=true;
            ESP_LOGI(TAG,"PUBACK id=%d event=%lu; broker received (server ingest not confirmed)",ack.id,(unsigned long)s_inflight_serial);
            s_inflight=-1;s_enqueue_error=false;
        }
    }
    if(s_inflight>=0 && generation!=s_inflight_generation){s_inflight=-1;s_retry_ms=now;}
    bool connected=mqtt_is_connected();
    if(connected && generation!=s_seen_generation){
        s_seen_generation=generation;
        s_dirty=panel_alarm_resync(&s_store,now)||s_dirty;
    }
    panel_alarm_sample_t sample={0};
    if(!panel_bus_alarm_sample(&sample))
        sample=(panel_alarm_sample_t){.now_ms=now,.status_missing=true};
    if(sample.paused){s_was_paused=true;s_resume_ms=now+5000U;}
    if(s_was_paused && !sample.paused &&
       ((int32_t)(now-s_resume_ms)>=0 || (sample.fresh==15 && sample.reachable && !sample.status_missing)))s_was_paused=false;
    if(!s_was_paused)s_dirty=panel_alarm_observe(&s_store,&sample,now-s_started_ms>=10000U)||s_dirty;
    sample.paused=s_was_paused;
    s_dirty=panel_alarm_observe_grid(&s_store,&s_grid,&sample)||s_dirty;
    *history_timed=sync_history_time(epoch,clock_ms());
    /* Respect the existing flash/TLS quiet window without clearing alarms. */
    if(ota_service_is_busy())return;
    if((int32_t)(now-s_health_ms)>=0){
        ESP_LOGI(TAG,"ALARM_PIPE pending=%u mqtt=%u inflight=%d nvs_error=%u lost_bursts=%lu fresh=%X baseline=%04X/%04X/%04X/%04X",
            s_store.count,connected,s_inflight,s_write_error,(unsigned long)s_store.loss_count,sample.fresh,
            s_store.words[0],s_store.words[1],s_store.words[2],s_store.words[3]);
        s_health_ms=now+30000U;
    }
    if((int32_t)(now-s_retry_ms)<0)return;
    s_retry_ms=now; /* Keep the deadline near uptime across long runs/wrap. */
    if(!checkpoint())return;
    if(s_inflight>=0){
        if(now-s_sent_ms>10000U && (int32_t)(now-s_log_ms)>=0){
            ESP_LOGW(TAG,"Awaiting PUBACK id=%d; journal retained, SDK retries QoS1",s_inflight);s_log_ms=now+30000U;
        }
        return;
    }
    const panel_alarm_event_t *event=panel_alarm_front(&s_store);
    if(!event){s_clock_waiting=false;return;}
    if(!connected)return;
    if(!event->epoch && epoch<1577836800U){
        s_clock_waiting=true;
        if((int32_t)(now-s_log_ms)>=0){ESP_LOGW(TAG,"Waiting for valid UTC; pending=%u retained in NVS",s_store.count);s_log_ms=now+30000U;}
        return;
    }
    s_clock_waiting=false;
    if(panel_alarm_assign_time(&s_store,epoch,now,s_boot_serial)){s_dirty=true;if(!checkpoint())return;}
    event=panel_alarm_front(&s_store);
    if(panel_alarm_json(event,s_json,sizeof(s_json))<0){ESP_LOGE(TAG,"Journal event cannot encode");return;}
    generation=atomic_load(&s_generation);
    int id=full_alarm_mqtt_enqueue(s_json);
    if(id<0){if(id!=-1)s_enqueue_error=true;s_retry_ms=now+1000U;return;}
    s_enqueue_error=false;s_inflight=id;s_inflight_generation=generation;s_inflight_serial=event->serial;s_sent_ms=now;
    ESP_LOGI(TAG,"QUEUED event=%lu code=%u state=%u id=%d pending=%u estimated_time=%u; awaiting PUBACK",
        (unsigned long)event->serial,event->code,event->flags&1U,id,s_store.count,(event->flags>>7)&1U);
}
void full_alarm_tick(void)
{
    if(!s_acks || !g_device_sn[0])return;
    const uint32_t before=s_store.next_serial,now=clock_ms();
    const time_t wall=time(NULL);
    const uint32_t epoch=wall>=1577836800LL && (uint64_t)wall<=UINT32_MAX?(uint32_t)wall:0;
    bool history_timed=false;
    sample_service_health(now);
    alarm_tick(now,epoch,&history_timed);
    const uint32_t after_observation=s_store.next_serial;
    sample_service_health(clock_ms());
    if(after_observation!=s_store.next_serial)
        history_timed=sync_history_time(epoch,clock_ms())||history_timed;
    if(history_timed || before!=s_store.next_serial)publish_history();
}
