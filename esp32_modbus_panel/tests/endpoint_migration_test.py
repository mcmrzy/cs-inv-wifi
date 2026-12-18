"""Exercise the live migration owner against controllable storage and MQTT."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
source = (root / "full/panel_endpoint_migration.c").read_text(encoding="utf-8")
core = source[source.index("enum {"):source.index("typedef struct {\n    char data[")]
tick = source[source.index("void panel_endpoint_migration_tick(bool provisioning)"):source.rindex("#else")]
test = r'''
#include "panel_endpoint_migration.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
enum { ESP_OK, ESP_ERR_NVS_NOT_FOUND, NVS_READONLY, NVS_READWRITE };
#define CONFIG_PANEL_ENDPOINT_CONFIG_ORIGIN ""
#define CONFIG_PANEL_ENDPOINT_CONFIG_PUBLIC_KEY "mock"
#define ESP_LOGW(tag,...) do { (void)(tag); } while(0)
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define pdPASS 1
#define PROTO_TOPIC_CMD_RESP "cmd/response"
typedef int nvs_handle_t;
typedef int esp_err_t;
static const char *g_device_sn="MB00001122334455";
static unsigned time_ms, trial_port, writes;
static bool online=true, admin, ota, commit_failure;
static char last_message[160];
static uint8_t saved[256], pending[256];
static size_t saved_len, pending_len;
static int64_t esp_timer_get_time(void){return (int64_t)time_ms*1000;}
static int nvs_open(const char *ns,int mode,int *handle){(void)ns;(void)mode;*handle=1;return ESP_OK;}
static int nvs_get_blob(int h,const char *name,void *out,size_t *length){
 (void)h;(void)name;if(!saved_len)return ESP_ERR_NVS_NOT_FOUND;
 assert(*length==saved_len);memcpy(out,saved,saved_len);return ESP_OK;
}
static int nvs_set_blob(int h,const char *name,const void *v,size_t n){
 (void)h;(void)name;assert(n<=sizeof(pending));memcpy(pending,v,n);pending_len=n;return ESP_OK;
}
static int nvs_commit(int h){(void)h;if(commit_failure)return 99;memcpy(saved,pending,pending_len);saved_len=pending_len;writes++;return ESP_OK;}
static void nvs_close(int h){(void)h;}
bool panel_endpoint_key(const char *value,uint8_t key[32]){(void)value;key[0]=1;return true;}
bool panel_endpoint_host_valid(const char *host){return host && strchr(host,'.')!=NULL;}
bool panel_endpoint_decode(const char *p,const char *s,const uint8_t k[32],const char *sn,panel_endpoint_t *out){
 (void)p;(void)s;(void)k;(void)sn;(void)out;return false;
}
static bool mqtt_is_connected(void){return online;}
static bool mqtt_is_connecting(void){return false;}
static bool wifi_sta_is_connected(void){return true;}
static bool ble_prov_is_connected(void){return false;}
static bool ota_service_admin_begin(void){if(ota||admin)return false;admin=true;return true;}
static void ota_service_admin_end(void){assert(admin);admin=false;}
static bool mqtt_set_cache_flush_paused(bool pause){(void)pause;return true;}
static bool mqtt_pause_for_local(void){assert(admin);online=false;return true;}
static bool mqtt_resume_after_local(void){
 panel_endpoint_t selected={0};
 trial_port=panel_endpoint_migration_route(&selected)?selected.port:0;
 return true;
}
static int mqtt_publish_volatile(const char *topic,const char *data,int len,int qos){
 assert(!strcmp(topic,"cmd/response") && qos==1 && len>0);
 snprintf(last_message,sizeof(last_message),"%s",data);return 1;
}
static int heap_caps_get_largest_free_block(int caps){(void)caps;return 0;}
static int xTaskCreate(void(*task)(void *),const char *name,int s,void *a,int priority,void *handle){
 (void)task;(void)name;(void)s;(void)a;(void)priority;(void)handle;assert(false);return 0;
}
static void discovery_worker(void *arg){(void)arg;assert(false);}
CORE
TICK
int main(void){
 panel_endpoint_migration_init();
 panel_endpoint_t next={.host="mqtt-new.example.test",.port=8883,.revision=7};
 assert(stage(&next));ota=true;panel_endpoint_migration_tick(false);
 assert(writes==0 && online && phase==WAIT_TRIAL);
 ota=false;panel_endpoint_migration_tick(false);
 assert(writes==1 && !online && trial_port==8883 && phase==TRIAL);
 assert(strstr(last_message,"\"status\":\"received\""));
 time_ms+=TRIAL_MS;
 panel_endpoint_migration_tick(false);
 assert(phase==RESTORE && record.receipt==ROLLED_BACK && !record.active.revision);
 panel_endpoint_migration_tick(false);
 assert(!admin && phase==IDLE && trial_port==0 && !stage(&next));

 next.revision=8;online=true;
 assert(stage(&next));panel_endpoint_migration_tick(false);
 online=true;panel_endpoint_migration_tick(false);
 time_ms+=2000;panel_endpoint_migration_tick(false);
 assert(phase==IDLE && record.active.revision==8 && record.receipt==APPLIED);
 panel_endpoint_migration_tick(false);
 assert(strstr(last_message,"\"status\":\"applied\""));
 online=false;panel_endpoint_migration_tick(false);
 time_ms+=ACTIVE_OUTAGE_FALLBACK_MS;panel_endpoint_migration_tick(false);
 assert(phase==RESTORE && record.receipt==ROLLED_BACK && !record.active.revision);
 panel_endpoint_migration_tick(false);
 assert(!admin && phase==IDLE && trial_port==0);

 next.revision=9;online=true;
 assert(stage(&next));panel_endpoint_migration_tick(false);
 online=true;panel_endpoint_migration_tick(false);
 commit_failure=true;time_ms+=2000;panel_endpoint_migration_tick(false);
 assert(record.receipt==RECEIVED && receipt==FAILED && phase==RESTORE);
 commit_failure=false;panel_endpoint_migration_tick(false);
 record=(migration_record_t){.version=1};receipt=NONE;
 panel_endpoint_migration_init();
 assert(receipt==ROLLED_BACK && receipt_revision==9 && !record.active.revision && !stage(&next));
 puts("PASS endpoint owner: OTA deferral, trial, rollback, commit failure, reboot and reply");
 return 0;
}
'''.replace("\nCORE\n", "\n" + core + "\n").replace("\nTICK\n", "\n" + tick + "\n")
path = root / "tmp/endpoint_migration_test.c"
path.write_text(test, encoding="utf-8")
exe = path.with_suffix(".exe")
subprocess.run(
    [sys.argv[1], "-std=c11", "-Wall", "-Wextra", "-Werror", "-I" + str(root / "full"), str(path), "-o", str(exe)],
    check=True,
)
subprocess.run([str(exe)], check=True)
