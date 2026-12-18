"""Run the production preflight and remote worker with injected device and HTTP failures."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
source = (root / "full/ota_service.c").read_text(encoding="utf-8")

def definition(signature):
    start = source.index(signature + "\n{")
    return source[start:source.index("\n}", start) + 2]

test = r'''
#include "ota_service.h"
#include "panel_cvte_ota.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define PANEL_CVTE_OTA 1
#define OTA_BUFFER_SIZE 1024
#define ESP_OK 0
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#define detail_append_heap(...) ((void)0)
#define detail_append_tls_hint(...) ((void)0)
#define mqtt_publish_ota_trace(...) ((void)0)
#define vTaskSuspend(...) ((void)0)
#define xTaskNotifyGive(...) (++notified)
#define esp_http_client_close(...) (++closed)
#define esp_http_client_cleanup(...) (++cleaned)
#define ota_service_schedule_reboot(...) false
#define ota_target_name(...) "dsp"
#define ota_result_code(...) "failed"
typedef void *esp_http_client_handle_t;
enum { BUSY, SAME, NOT_READY, FULL, CANCEL, HTTP_INIT, HTTP_HEADERS, TRANSFER, SUCCESS };
static int mode, released, staged, http, notified, closed, cleaned, released_slot, failures;
static bool slot_owned;
static char g_arm_failure_detail[96],last[128];
static OtaResult code;
static bool cancel_requested(void){return mode==CANCEL && staged;}
bool panel_cvte_acquire(cvte_io_t *io){assert(io);return mode!=BUSY;}
void panel_cvte_release(void){++released;}
bool cvte_version(const char *v,cvte_target_t *out){(void)v;out->app[0]=out->app[1]=1;return true;}
const char *cvte_preflight(const cvte_io_t *io,const cvte_target_t *target,bool *reject){
    assert(io && target->app[1]==1 && !http);
    *reject=mode==SAME;
    return *reject?"same version":mode==NOT_READY?"standby required":NULL;
}
static bool cvte_stage_open(size_t n,char *detail,size_t cap){
    assert(released==1 && !http && n==254464);++staged;
    if(mode==FULL){snprintf(detail,cap,"slot busy");return false;}
    slot_owned=true;return true;
}
static void *http_client_init_with_fallback(OtaManifest *m,int *buf){
    assert(staged && slot_owned && buf);++http;return mode==HTTP_INIT?NULL:m;
}
static OtaResult headers(char *detail){
    if(mode==HTTP_HEADERS){strcpy(detail,"headers");return OTA_RESULT_HTTP_ERROR;}
    return OTA_RESULT_OK;
}
#define prepare_http_download(c,n,s,l,d,k) headers(d)
static OtaResult transfer(bool *done){
    slot_owned=false;released_slot++;
    *done=true;++closed;strcpy(g_arm_failure_detail,"slot write");
    return mode==TRANSFER?OTA_RESULT_FLASH_WRITE_FAILED:OTA_RESULT_OK;
}
#define install_stream(m,r,c,f,n,d) transfer(d)
static void finish_failure(OtaResult result,const char *msg){
    if(slot_owned){slot_owned=false;released_slot++;}++failures;code=result;strcpy(last,msg);
}
FUNCTIONS
#define PANEL_SLOT_REUSE 1
#define ulTaskNotifyTake(...) ((void)0)
#define pdMS_TO_TICKS(t) (t)
#define vTaskDelay(t) (now_us+=(t)*1000LL)
#define esp_timer_get_time() now_us
#define offline_cache_count() pending
#define mqtt_is_connected() online
#define ota_quiet_begin() (quiet=true)
#define telemetry_set_quiet(q) ((void)0)
#define offline_cache_set_quiet(q) (quiet=(q))
#define xSemaphoreTake(...) 1
#define pdTRUE 1
#define xSemaphoreGive(...) ((void)0)
#define vTaskDelete(...) ((void)0)
#define create_ota_task_with_retry(...) begin_download()
static bool quiet,paused,online,g_remote_cleanup_busy,g_lock=true;
static bool mqtt_set_cache_flush_paused(bool q){paused=q;return true;}
static int pending,attempts,ack_after,started;
static int64_t now_us;
static void *g_remote_task;
static OtaManifest g_manifest;
static void mqtt_flush_offline_cache(void){
    assert(quiet && !paused && online && pending);
    if(++attempts==ack_after)pending=0;
}
static bool begin_download(void){
    assert(quiet && paused && (!pending || g_manifest.target==OTA_TARGET_BMS));
    started++;
    return true;
}
COORDINATOR
static void check_wait(OtaTarget target,int ack,bool connected,bool cancel,int expected_attempts){
    g_manifest.target=target;g_remote_cleanup_busy=true;
    mode=cancel?CANCEL:SUCCESS;staged=1;
    pending=1;now_us=started=attempts=failures=0;online=connected;ack_after=ack;
    remote_coordinator(NULL);
    assert(!quiet && !paused && !g_remote_cleanup_busy && attempts==expected_attempts);
    assert(now_us==100000LL+250000LL*expected_attempts);
    if(cancel){assert(!started && failures && code==OTA_RESULT_OK && pending);}
    else if(!ack && target!=OTA_TARGET_BMS){
        assert(!started && failures && code==OTA_RESULT_BUSY && pending);
    } else assert(started==1 && !failures);
}
int main(void){
    check_wait(OTA_TARGET_DSP,4,true,false,4);
    check_wait(OTA_TARGET_ESP,0,true,false,480);
    check_wait(OTA_TARGET_DSP,0,false,false,0);
    check_wait(OTA_TARGET_DSP,0,true,true,0);
    check_wait(OTA_TARGET_BMS,0,true,false,0);
    puts("PASS remote OTA replay: wait for ACK, 120s timeout, disconnect, cancellation and BMS");

    OtaManifest m={.target=OTA_TARGET_DSP,.file_size=254464};
    for(mode=BUSY;mode<=SUCCESS;mode++){
        released=staged=http=notified=closed=cleaned=released_slot=failures=0;
        remote_worker(&m);
        assert(notified==1 && failures==(mode!=SUCCESS) && !slot_owned);
        assert(released==(mode!=BUSY) && staged==(mode>=FULL) && http==(mode>=HTTP_INIT));
        assert(released_slot==(mode>=CANCEL) && closed==(mode>=HTTP_HEADERS) && cleaned==closed);
        if(mode==BUSY)assert(code==OTA_RESULT_BUSY);
        if(mode==SAME)assert(code==OTA_RESULT_ROLLBACK_REJECTED && strstr(last,"same version"));
        if(mode==NOT_READY)assert(code==OTA_RESULT_TARGET_NOT_READY);
        if(mode==FULL)assert(code==OTA_RESULT_INSUFFICIENT_STORAGE && strstr(last,"slot busy"));
        if(mode==CANCEL)assert(code==OTA_RESULT_OK && strstr(last,"cancelled"));
        if(mode==HTTP_INIT || mode==HTTP_HEADERS)assert(code==OTA_RESULT_HTTP_ERROR);
        if(mode==TRANSFER)assert(code==OTA_RESULT_FLASH_WRITE_FAILED && strstr(last,"slot write"));
    }
    puts("PASS CVTE remote: admission before HTTP, cancellation, cleanup, errors and success");
}
'''
test = test.replace("FUNCTIONS", definition("static OtaResult prepare_cvte(const OtaManifest *m,char *detail,size_t cap)") + "\n" + definition("static void remote_worker(void* parameter)"))
# Run a single iteration of the permanent FreeRTOS task.
test = test.replace("COORDINATOR", definition("static void remote_coordinator(void* parameter)").replace("for (;;) {", "{", 1))
path = root / "tmp/cvte_remote_test.c"
path.write_text(test, encoding="utf-8")
exe = path.with_suffix(".exe")
subprocess.run([sys.argv[1], "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I" + str(root.parent / "esp32_direct/main/ota"), "-I" + str(root / "main"),
                str(path), "-o", str(exe)], check=True)
subprocess.run([str(exe)], check=True)
