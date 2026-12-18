#include "panel_health.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint8_t storage[512];
static size_t size;
static unsigned writes,lock_depth,reason=1;
static int64_t clock_us;
static bool commit_fail;
static panel_health_t live;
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
    assert(!strcmp(p,"alarm_nvs") && !lock_depth);
    st->free_entries=free_entries;
    return ESP_OK;
}
static int nvs_open_from_partition(const char *p,const char *name,int rw,nvs_handle_t *h){
    assert(!strcmp(p,"alarm_nvs") && !strcmp(name,"panel_health"));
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
static unsigned esp_reset_reason(void){return reason;}
static unsigned esp_get_free_heap_size(void){return 36000;}
#define MALLOC_CAP_8BIT 1
static unsigned heap_caps_get_largest_free_block(unsigned k){return 12000*k;}
static unsigned uxTaskGetStackHighWaterMark(void *task){(void)task;return 1234;}
void panel_stack_watermarks(uint32_t *a,uint32_t *b){*a=900;*b=700;}
bool panel_health_read(panel_health_t *h){*h=live;return true;}
#include "panel_history.c"
static void tick(uint32_t ms){clock_us=(int64_t)ms*1000;panel_history_tick();}
int main(void){
    panel_fault_record_t r;panel_runtime_info_t info;
    panel_history_init();assert(writes==1 && !panel_fault_history(0,&r));
    live=(panel_health_t){.context=7,.address=2,.profile=PANEL_PROFILE_3KU};
    live.point[1]=(panel_fault_point_t){.present=true,.ms=500,.faults=4};
    tick(500);assert(writes==1 && panel_fault_history(0,&r) && r.boot==1);
    live.point[2]=(panel_fault_point_t){.present=true,.ms=1500,.valid=1,.raw={512}};
    tick(1500);assert(writes==2 && !panel_fault_history(1,&r));
    for(unsigned i=2;i<7;i++){live.point[1].ms=i*1000;tick(i*1000);}
    assert(writes==2 && panel_fault_history(3,&r) && r.point[1].ms==3000);
    assert(!panel_fault_history(4,&r));
    free_entries=100;tick(62000);assert(writes==2);
    free_entries=500;commit_fail=true;tick(122000);
    panel_runtime_info(&info);assert(!info.durable && info.bms_stack==700);
    assert(info.main_stack==1234 && info.heap==36000 && info.block==12000);
    commit_fail=false;tick(182000);assert(writes==4);
    reason=5;panel_history_init();panel_runtime_info(&info);
    assert(info.durable && info.count==2 && info.boot==2 && info.reasons[0]==5 && info.reasons[1]==1);
    assert(panel_fault_history(0,&r) && r.point[1].ms==6000 && r.point[2].raw[0]==512 && r.boot==1);
    for(reason=6;reason<=14;reason++)panel_history_init();
    panel_runtime_info(&info);assert(info.count==6 && info.reasons[5]==9);
    storage[0]=99;unsigned before=writes;panel_history_init();tick(250000);
    assert(writes==before && storage[0]==99 && !lock_depth);
    puts("PASS health history: boot/fault rings, power cycle, delayed retry, NVS reserve and unknown format");
}
