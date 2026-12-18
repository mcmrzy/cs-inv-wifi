"""Exercise the actual OTA snapshot counters at every 6KU packet boundary."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
src = (root / "full/ota_service.c").read_text(encoding="utf-8")

def function(name):
    start = src.index("static void " + name + "(")
    return src[start:src.index("\n}", start) + 2]

test = r'''
#include "ota_service.h"
#include <stdio.h>
#include <assert.h>
#include <string.h>
#define pdTRUE 1
#define portMAX_DELAY 0
static int g_lock=1,locked,notifications;
static OtaSnapshot g_snapshot={.target=OTA_TARGET_DSP,.total=254464};
static int xSemaphoreTake(int lock,int delay){
    assert(lock && !delay && !locked);return locked=1;
}
static void xSemaphoreGive(int lock){assert(lock && locked);locked=0;}
static void notify_snapshot(const OtaSnapshot *s){
    assert(!locked && s->received<=s->total);
    assert(s->progress!=100 || s->state==OTA_STATE_SUCCEEDED);
    notifications++;
}
const char *ota_state_name(OtaState state){(void)state;return "stage";}
const char *ota_result_code(OtaResult result){(void)result;return "OK";}
#define strlcpy(dst,src,len) snprintf(dst,len,"%s",src)
FUNCTIONS
int main(void){
    update_snapshot_stage(OTA_STATE_DOWNLOADING,20,254464,OTA_RESULT_OK,"BIN","downloading",100);
    assert(g_snapshot.received==254464 && g_snapshot.total==254464);
    update_snapshot_stage(OTA_STATE_VERIFYING,20,254464,OTA_RESULT_OK,"SHA","verifying",0);
    cvte_progress(0,246072);
    assert(g_snapshot.received==0 && g_snapshot.total==246072 && !strcmp(g_snapshot.stage,"transferring"));
    int before=notifications;
    for(unsigned i=1;i<=992;i++){
        unsigned done=i*248;
        cvte_progress(done,246072);
        assert(!locked && g_snapshot.received==done && g_snapshot.total==246072);
        assert(g_snapshot.stage_progress==done*100U/246072 && g_snapshot.progress<100);
        assert(g_snapshot.state==OTA_STATE_INSTALLING);
    }
    assert(notifications-before==99);
    cvte_progress(246072,246072);
    assert(g_snapshot.state==OTA_STATE_VERIFYING && g_snapshot.progress==99);
    assert(!strcmp(g_snapshot.stage,"verifying") && g_snapshot.received==246072);
    update_snapshot_stage(OTA_STATE_SUCCEEDED,100,254464,OTA_RESULT_OK,"OK","succeeded",100);
    assert(g_snapshot.received==246072 && g_snapshot.total==246072 && g_snapshot.progress==100);
    puts("PASS CVTE download, 993 ACK snapshots, observer throttling, readback and success");
}
'''
test = test.replace("FUNCTIONS", "\n".join(function(n) for n in (
    "update_snapshot_counts", "update_snapshot_stage", "cvte_progress")))
path = root / "tmp/cvte_progress_test.c"
path.write_text(test, encoding="utf-8")
exe = path.with_suffix(".exe")
subprocess.run([sys.argv[1], "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I"+str(root.parent/"esp32_direct/main/ota"), str(path), "-o", str(exe)],check=True)
subprocess.run([str(exe)],check=True)
