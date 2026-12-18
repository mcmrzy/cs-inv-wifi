"""Execute bus startup and command admission with resource-allocation faults."""
from pathlib import Path
import subprocess
import sys
root=Path(__file__).resolve().parents[1]
source=(root/'main/panel_bus.c').read_text(encoding='utf-8')
startup=source[source.index('esp_err_t panel_bus_start('):]
admission=source[source.index('static bool submit_sequence('):source.index('static void complete(')]
config_start=source.find('static bool s_config_uses_reserve;')
if config_start<0:config_start=source.index('static bool config_store(')
config=source[config_start:source.index('static esp_err_t configure_uart(')]
change=source[source.index('static void change_config('):source.index('/* The phone may request')]
events=source[source.index('static void poll_uart_events('):source.index('static void log_3ku_load(')]
test=r'''
#include "panel_types.h"
#include "panel_build_options.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
typedef int esp_err_t;
typedef int nvs_handle_t;
typedef int nvs_open_mode_t;
typedef struct {panel_command_t command;uint32_t sequence,context;} queued_command_t;
#define CONFIG_PANEL_SLAVE_ADDRESS 1
#define CONFIG_PANEL_BAUD 9600
#define CONFIG_PANEL_FACTORY_PROFILE 4
#define ESP_OK 0
#define ESP_ERR_NO_MEM -1
#define ESP_ERR_INVALID_ARG -2
#define ESP_ERR_INVALID_SIZE -3
#define ESP_ERR_NVS_NOT_FOUND -4
#define ESP_ERR_NVS_NOT_ENOUGH_SPACE -5
#define ESP_ERR_NVS_PART_NOT_FOUND -6
#define ESP_ERR_NVS_NOT_INITIALIZED -7
#define NVS_READWRITE 1
#define NVS_READONLY 0
#define UART_NUM_0 0
#define UART_PIN_NO_CHANGE -1
#define pdPASS 1
#define pdTRUE 1
#define portMAX_DELAY 999
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
enum { UART_EVENT_QUEUE_LENGTH=16 };
enum { UART_DATA, UART_FRAME_ERR, UART_PARITY_ERR, UART_BREAK, UART_FIFO_OVF, UART_BUFFER_FULL };
typedef struct {unsigned type;} uart_event_t;
static panel_snapshot_t s_live,s_shared;
static atomic_uint s_context_generation;
static atomic_bool s_quiet;
static bool s_running,s_reserved;
static uint8_t s_target;
static uint32_t s_sequence;
static void *s_lock,*s_commands,*s_uart_events;
static unsigned fail,driver,mutexes,queues,tasks,submitted;
static unsigned uart_events,flushes,uart_failures,configures;
static bool save_fails,s_have_read,s_have_request;
static uint32_t s_read_at;
static unsigned s_rx,s_failed_rx;
static panel_config_t driver_config;
static esp_err_t configure_uart(const panel_config_t *c){
 driver_config=*c;configures++;
 if(uart_failures){uart_failures--;return ESP_ERR_INVALID_ARG;}
 return ESP_OK;
}
static uint8_t stored_config[9]={1,7,2,PANEL_PROFILE_4KL,0,75,0,0},pending_config[9];
static uint8_t reserve_config[9];
static size_t stored_length=8,reserve_length;
static bool primary_full,reserve_full;
static esp_err_t nvs_open(const char *name,int mode,nvs_handle_t *h){(void)name;(void)mode;*h=1;return ESP_OK;}
esp_err_t nvs_open_from_partition(const char *partition,const char *name,int mode,nvs_handle_t *h){
 assert(!strcmp(partition,"factory") && !strcmp(name,"mb_panel"));
 if(mode==NVS_READONLY && !reserve_length)return ESP_ERR_NVS_NOT_FOUND;
 *h=2;return ESP_OK;
}
static esp_err_t nvs_get_blob(nvs_handle_t h,const char *key,void *data,size_t *len){
 (void)key;
 size_t size=h==2?reserve_length:stored_length;
 assert(*len>=size);memcpy(data,h==2?reserve_config:stored_config,size);*len=size;return ESP_OK;
}
static esp_err_t nvs_set_blob(nvs_handle_t h,const char *key,const void *data,size_t len){
 (void)key;
 if(h==2?reserve_full:primary_full)return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
 assert(len==sizeof(pending_config));memcpy(pending_config,data,len);return ESP_OK;
}
static esp_err_t nvs_commit(nvs_handle_t h){
 if(save_fails)return ESP_ERR_INVALID_ARG;
 if(h==2){memcpy(reserve_config,pending_config,sizeof(reserve_config));reserve_length=sizeof(reserve_config);}
 else{memcpy(stored_config,pending_config,sizeof(stored_config));stored_length=sizeof(stored_config);}
 return ESP_OK;
}
static void nvs_close(nvs_handle_t h){(void)h;}
static int uart_set_pin(int p,int tx,int rx,int rts,int cts){(void)p;(void)rts;(void)cts;assert(tx==1&&rx==0);return ESP_OK;}
static int uart_driver_install(int p,int rx,int tx,int n,void **q,int f){
 assert(p==0&&rx==2048&&tx==0&&n==UART_EVENT_QUEUE_LENGTH&&f==0);
 *q=(void*)3;driver++;return ESP_OK;
}
static void uart_driver_delete(int p){(void)p;assert(driver);driver--;}
static void uart_flush_input(int p){assert(p==0);flushes++;}
static int xQueueReceive(void *q,uart_event_t *event,unsigned wait){
 assert(q==s_uart_events && wait==0);if(!uart_events)return 0;
 event->type=(--uart_events)%6;return pdTRUE;
}
static void *xSemaphoreCreateMutex(void){if(fail==1)return NULL;mutexes++;return (void*)1;}
static void *xQueueCreate(unsigned count,unsigned size){assert(count==1&&size==sizeof(queued_command_t));if(fail==2)return NULL;queues++;return (void*)2;}
static void vQueueDelete(void *q){assert(q&&queues);queues--;}
static void vSemaphoreDelete(void *s){assert(s&&mutexes);mutexes--;}
static void publish(void *context,const panel_snapshot_t *s){(void)context;s_shared=*s;}
static void bus_task(void *arg){(void)arg;}
static int xTaskCreate(void (*task)(void*),const char *name,unsigned stack,void *arg,int priority,void *handle){
 (void)task;(void)name;(void)stack;(void)arg;(void)priority;(void)handle;if(fail==3)return 0;tasks++;return pdPASS;
}
static void xSemaphoreTake(void *m,unsigned wait){assert(m);(void)wait;}
static void xSemaphoreGive(void *m){assert(m);}
static int xQueueSend(void *q,const queued_command_t *cmd,unsigned wait){assert(q);(void)wait;assert(cmd->command.type<=PANEL_CMD_SCAN_CANCEL);submitted++;return pdTRUE;}
EVENTS
STARTUP
ADMISSION
CHANGE
int main(void){
 panel_config_t loaded={0};assert(config_store(&loaded,false));
 assert(loaded.address==7 && loaded.baud==19200 && loaded.parity==2 &&
        loaded.profile_override==PANEL_PROFILE_UNKNOWN && loaded.wiring==PANEL_WIRING_HARDWARE);
 loaded.profile_override=PANEL_PROFILE_5KU;assert(!panel_config_valid(&loaded));
 for(fail=1;fail<=3;fail++){
  assert(panel_bus_start()==ESP_ERR_NO_MEM);
  assert(!s_running&&!s_lock&&!s_commands&&!s_uart_events&&!driver&&!mutexes&&!queues&&!tasks);
 }
 fail=0;assert(panel_bus_start()==ESP_OK);assert(driver==1&&mutexes==1&&queues==1&&tasks==1);
 assert(s_live.profile_locked && s_live.config.profile_override==PANEL_PROFILE_12KU && s_live.config.address==7);
 assert(panel_bus_start()==ESP_OK);assert(driver==1&&mutexes==1&&queues==1&&tasks==1);
 uart_events=24;poll_uart_events();
 assert(uart_events==8);
 poll_uart_events();assert(uart_events==0);
 assert(s_live.uart_diagnostics.frame==4&&s_live.uart_diagnostics.parity==4&&s_live.uart_diagnostics.breaks==4&&
        s_live.uart_diagnostics.fifo_overflow==4&&s_live.uart_diagnostics.buffer_full==4);
 panel_config_t direct=s_live.config;direct.wiring=PANEL_WIRING_DIRECT;
 uint32_t context=s_live.context_generation;
 unsigned before=configures;
 change_config(direct);
 assert(configures==before && !flushes && s_live.config.wiring==PANEL_WIRING_HARDWARE);
 direct.address=8;
 uart_failures=1;change_config(direct);
 assert(configures==before+2 && !flushes && stored_length==8 && s_live.context_generation==context);
 assert(driver_config.wiring==PANEL_WIRING_HARDWARE && s_live.write_state==PANEL_WRITE_REJECTED);
 save_fails=true;change_config(direct);
 assert(configures==before+4 && !flushes && stored_length==8 && s_live.context_generation==context);
 assert(driver_config.wiring==PANEL_WIRING_HARDWARE && s_live.write_state==PANEL_WRITE_REJECTED);
 save_fails=false;change_config(direct);
 assert(configures==before+5 && flushes==1 && stored_length==9 && stored_config[0]==2);
 assert(s_live.config.wiring==PANEL_WIRING_HARDWARE && driver_config.wiring==PANEL_WIRING_HARDWARE &&
        s_live.context_generation==context+1U && s_live.write_state==PANEL_WRITE_IDLE &&
        s_live.uart_diagnostics.frame==0);
 assert(config_store(&loaded,false) && loaded.wiring==PANEL_WIRING_HARDWARE && loaded.address==8 &&
        loaded.baud==19200 && loaded.parity==2 && loaded.profile_override==PANEL_PROFILE_12KU);
 assert(!reserve_length);
 panel_config_t hardware=direct;hardware.wiring=PANEL_WIRING_HARDWARE;hardware.address=7;
 primary_full=reserve_full=true;change_config(hardware);
 assert(!reserve_length && s_live.write_state==PANEL_WRITE_REJECTED && driver_config.wiring==PANEL_WIRING_HARDWARE);
 reserve_full=false;change_config(hardware);
 assert(reserve_length==9 && s_live.write_state==PANEL_WRITE_IDLE && driver_config.wiring==PANEL_WIRING_HARDWARE);
 assert(stored_config[8]==PANEL_WIRING_HARDWARE && config_store(&loaded,false) && loaded.wiring==PANEL_WIRING_HARDWARE);
 assert(loaded.address==7 && loaded.baud==19200 && loaded.parity==2 && loaded.profile_override==PANEL_PROFILE_12KU);
 primary_full=false;change_config(direct);
 assert(reserve_config[8]==PANEL_WIRING_HARDWARE && config_store(&loaded,false) && loaded.wiring==PANEL_WIRING_HARDWARE);
 reserve_config[8]=PANEL_WIRING_DIRECT;
 assert(config_store(&loaded,false) && loaded.wiring==PANEL_WIRING_HARDWARE && loaded.address==8);
 reserve_length=0;
 stored_config[8]=PANEL_WIRING_DIRECT;
 assert(config_store(&loaded,false) && loaded.wiring==PANEL_WIRING_HARDWARE && loaded.address==8);
 stored_config[8]=9;assert(!config_store(&loaded,false) && loaded.wiring==PANEL_WIRING_HARDWARE);
 panel_command_t invalid={.type=(panel_command_type_t)99};assert(!panel_bus_submit_sequence(&invalid,NULL));assert(!submitted&&!s_reserved);
 panel_command_t valid={.type=PANEL_CMD_WRITE,.address=0x4101,.value=1};uint32_t seq=0;
 assert(!panel_bus_submit_in_context(&valid,0,&seq) && !submitted && !s_reserved);
 assert(panel_bus_submit_sequence(&valid,&seq)&&seq==1&&submitted==1&&s_reserved);
 assert(!panel_bus_submit_sequence(&valid,NULL)&&submitted==1);
 puts("PASS bus startup, legacy and runtime UART settings, rollback, bounded diagnostics, command admission");
}
'''
cfile=root/'tmp/bus_startup_test.c';exe=cfile.with_suffix('.exe')
cfile.write_text(test.replace('\nEVENTS\n','\n'+events).replace('\nSTARTUP\n','\n'+config+'\n'+startup)
                 .replace('\nADMISSION\n','\n'+admission).replace('\nCHANGE\n','\n'+change),encoding='utf-8')
subprocess.run([sys.argv[1],'-save-temps=obj','-std=c11','-Wall','-Wextra','-Werror','-I'+str(root/'main'),str(cfile),str(root/'main/panel_model.c'),'-o',str(exe)],check=True)
result=subprocess.run([str(exe)],capture_output=True,text=True)
assert result.returncode==0,result.stdout+result.stderr
print(result.stdout,end='')
