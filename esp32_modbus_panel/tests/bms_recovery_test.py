"""Run the actual independent BMS task during absence and reconnection."""
from pathlib import Path
import subprocess
import sys
root=Path(__file__).resolve().parents[1]
source=(root/'full/direct_poll.c').read_text(encoding='utf-8')
task=source[source.index('static uint32_t bms_query_interval('):source.index('bool onlyread_sn_to_str(')]
health=source[source.index('bool direct_link_software_healthy('):source.index('bool direct_bms_identity_request(')]
gateway_snapshot=source[source.index('bool panel_bms_gateway_snapshot('):source.index('bool direct_bms_identity_request(')].split('\n#endif',1)[0]
harness=r'''
#include <assert.h>
#include <stdint.h>
#include <limits.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include "../full/panel_bms_protocol.h"
#define BMS_PORT 1
#define BMS_POLL_INTERVAL_MS 500U
#define CONFIG_DIRECT_BMS_7C 1
#define CONFIG_DIRECT_BMS_TX_PIN (TEST_BMS_DISABLED?-1:21)
#define CONFIG_DIRECT_BMS_RX_PIN (TEST_BMS_DISABLED?-1:20)
#define DIRECT_BMS_SUMMARY_SIZE 16
#define pdMS_TO_TICKS(ms) (ms)
#define pdTRUE 1
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGI ESP_LOGW
enum {BMS_PACK=1,BMS_CELLS=8};
enum {JBD_A14_RUNNING=2};
typedef struct {unsigned value,valid_groups,pack_ms,cells_ms,alarms_ms; struct {unsigned run_check;} jbd;} direct_bms_measurement_t;
static bool direct_bms_pack_valid(const direct_bms_measurement_t *sample){return sample->value!=0;}
static direct_bms_measurement_t s_bms;
static struct {uint8_t bytes[16];uint64_t received_ms;bool acquired;} s_bms_summary;
static atomic_uint s_bms_tick;
static atomic_uint s_bms_mode;
static atomic_uint s_bms_failed_mode=UINT32_MAX;
static atomic_uint s_bms_detection;
static unsigned scenario,csergy_queries,jbd_queries,pylon_queries,commits;
static uint32_t clock_ms=100,slow_start;
static jmp_buf done;
panel_bms_protocol_t panel_bms_protocol_get(void){return atomic_load(&s_bms_mode)&3U;}
panel_bms_detection_t panel_bms_detection(void){return atomic_load(&s_bms_detection);}
static bool bms_protocol_save_locked(panel_bms_protocol_t protocol){
 if(panel_bms_protocol_get()==protocol)return true;
 ++commits;
 if(scenario==4)return false;
 atomic_store(&s_bms_mode,((atomic_load(&s_bms_mode)&~3U)+4U)|protocol);return true;
}
static bool bms_csergy_poll(unsigned mode,direct_bms_measurement_t *sample)
{
 assert(scenario && mode==atomic_load(&s_bms_mode));
 csergy_queries++;sample->value=456;
 if(scenario==9){
  if(csergy_queries>1)assert(clock_ms-slow_start==720U);
  if(csergy_queries==5)longjmp(done,1);
  slow_start=clock_ms;clock_ms+=720;atomic_store(&s_bms_tick,clock_ms);return true;
 }
 return scenario==2 || scenario==4;
}
static bool bms_jbd_a14_poll(unsigned mode,direct_bms_measurement_t *sample){
 assert(scenario && mode==atomic_load(&s_bms_mode));
 jbd_queries++;sample->value=789;
 if(scenario==12){
  static const unsigned start[]={100,600,850,1100,1600};
  assert(jbd_queries<=5 && clock_ms==start[jbd_queries-1]);
  if(jbd_queries==5)longjmp(done,1);
  if(jbd_queries==2 || jbd_queries==3)sample->jbd.run_check=JBD_A14_RUNNING;
  return true;
 }
 return scenario==6 || (scenario==11 && jbd_queries>4);
}
static bool bms_pylon_poll(unsigned mode,direct_bms_measurement_t *sample){
 assert(scenario && mode==atomic_load(&s_bms_mode));
 pylon_queries++;sample->value=987;return scenario==7 || (scenario==10 && pylon_queries>4);
}
static atomic_uint s_bridge_tick;
static atomic_bool s_bridge_started,s_bms_started;
static atomic_bool s_quiet;
static unsigned s_lock,s_bms_last_ms;
static bool s_bms_identity_pending=true;
static uint32_t s_bms_identity_generation;
static uint32_t query_started,last_query;
static unsigned queries,early_queries,late_queries,identity_reads,owner_checks;
static uint32_t longest_query_gap,shortest_absent_gap=UINT32_MAX,first_recovery;
static uint32_t now_ms(void){return clock_ms;}
static uint64_t esp_timer_get_time(void){return (uint64_t)clock_ms*1000;}
static void vTaskDelay(unsigned ms){clock_ms+=ms;
 assert(clock_ms-atomic_load(&s_bms_tick)<400);
 if(!scenario && clock_ms>=7000 && clock_ms<15000)assert(atomic_load(&s_bms_failed_mode)==atomic_load(&s_bms_mode));
 if(clock_ms>=23000)longjmp(done,1);
}
static bool iap_owner_step(void){
 owner_checks++;
 if(scenario && scenario!=9 && scenario!=12 && panel_bms_detection()!=PANEL_BMS_DETECT_RUNNING &&
    !(scenario==8 && panel_bms_detection()==PANEL_BMS_DETECT_IDLE) &&
    !(scenario==10 && pylon_queries<5) && !(scenario==11 && jbd_queries<5))longjmp(done,1);
 return false;
}
static bool panel_bus_software_healthy(void){return true;}
static size_t direct_bms_make_7c_query(uint8_t *request){request[0]=0x7c;return 1;}
static void uart_flush_input(unsigned port){assert(port==1);}
static int uart_write_bytes(unsigned port,const void *request,size_t length){
 (void)request;assert(port==1 && length==1);queries++;
 uint32_t gap=clock_ms-last_query;if(last_query && gap>longest_query_gap)longest_query_gap=gap;
 if(last_query>=6000 && clock_ms<15000 && gap<shortest_absent_gap)shortest_absent_gap=gap;
 last_query=query_started=clock_ms;
 if(clock_ms<6000)early_queries++;if(clock_ms>=18000)late_queries++;
 return (int)length;
}
static int uart_read_bytes(unsigned port,uint8_t *out,size_t size,unsigned wait){
 (void)out;(void)size;assert(port==1);clock_ms+=wait;return 0;
}
static bool direct_bms_parse_7c(const uint8_t *bytes,size_t count,direct_bms_measurement_t *sample){
 (void)bytes;(void)count;sample->value=123;
 if(scenario)return scenario==1 || scenario==5;
 if(query_started>=15000){if(!first_recovery)first_recovery=query_started;return true;}return false;
}
static bool bms_bbj_find_response(const unsigned char *bytes,size_t count,size_t *offset,size_t *length){
 (void)bytes;*offset=0;*length=count;
 return scenario?scenario==1 || scenario==5:query_started>=15000;
}
static bool direct_bms_encode_summary_7c(const uint8_t *bytes,size_t count,uint8_t *summary){
 (void)bytes;(void)count;memset(summary,1,16);return true;
}
static bool xSemaphoreTake(unsigned lock,unsigned timeout){(void)lock;(void)timeout;return true;}
static void xSemaphoreGive(unsigned lock){(void)lock;}
static void panel_mb_hex_head(const uint8_t *b,size_t n,char *out,size_t cap){(void)b;(void)n;assert(cap);out[0]=0;}
static void bms_identity_step(void){identity_reads++;assert(scenario || query_started>=15000);}
#ifdef PANEL_BMS_GATEWAY_ENABLED
static atomic_bool s_gateway_sample_valid;
static void bms_bbj_gateway_sample(const uint8_t *bytes,size_t n,direct_bms_measurement_t *sample,uint32_t stamp){
 (void)bytes;(void)n;(void)sample;(void)stamp;
}
static unsigned present,absent,uncertain,s_bms_snapshot_lock;
static void portENTER_CRITICAL(unsigned *lock){assert(!*lock);*lock=1;}
static void portEXIT_CRITICAL(unsigned *lock){assert(*lock);*lock=0;}
enum { PANEL_USB_COLLECTOR=1 };
static unsigned panel_usb_mode_preference(void){return scenario==10?PANEL_USB_COLLECTOR:0;}
static bool panel_usb_gateway_active(void){return scenario==8 || scenario>=10;}
bool panel_bms_detect_start(void){
 assert(queries==3 && uncertain==3 && !absent && !present);
 atomic_store(&s_bms_detection,PANEL_BMS_DETECT_RUNNING);return true;
}
static void panel_bus_bms_gateway_uncertain(void){uncertain++;}
static void panel_bus_bms_gateway_sample(bool connected,uint32_t sampled_ms){
 assert(sampled_ms==(connected?s_bms_last_ms:0));
 if(connected){assert(s_bms_last_ms && atomic_load(&s_gateway_sample_valid));present++;}
 else{
  assert(panel_bms_detection()==PANEL_BMS_DETECT_MISSING);
  assert(queries==(scenario==8?5:2) && csergy_queries==2 && jbd_queries==2 && pylon_queries==2);
  absent++;
 }
}
#endif
TASK
HEALTH
int main(void){
 atomic_store(&s_bridge_started,true);atomic_store(&s_bridge_tick,clock_ms);atomic_store(&s_bms_tick,clock_ms);
 assert(direct_link_software_healthy()==(bool)TEST_BMS_DISABLED);
 atomic_store(&s_bms_started,true);assert(direct_link_software_healthy());
 atomic_store(&s_bms_tick,clock_ms-2001U);assert(direct_link_software_healthy()==(bool)TEST_BMS_DISABLED);
 assert(bms_query_interval(0)==500 && bms_query_interval(9)==500 && bms_query_interval(10)==5000);
 atomic_store(&s_bms_detection,PANEL_BMS_DETECT_MISSING);
 if(!setjmp(done))bms_task(NULL);
 assert(panel_bms_detection()==PANEL_BMS_DETECT_IDLE);
 assert(early_queries>=10 && queries<40 && late_queries>=7);
 assert(shortest_absent_gap>=5000 && longest_query_gap<=5050);
 assert(first_recovery>=15000 && first_recovery<=20000);
 assert(identity_reads && s_bms.value==123 && s_bms_summary.acquired);
 assert(atomic_load(&s_bms_failed_mode)==UINT_MAX);
 assert(!s_bms_identity_pending && s_bms_identity_generation==1);
 assert(owner_checks>300 && clock_ms-atomic_load(&s_bms_tick)<=50);
 printf("PASS BMS recovery: absent backoff=%u ms, queries=%u, recovered=%u ms, healthy owner/IAP checks=%u, normal 500ms resumed\n",shortest_absent_gap,queries,first_recovery,owner_checks);
 for(scenario=1;scenario<=7;scenario++){
   queries=csergy_queries=jbd_queries=pylon_queries=commits=0;clock_ms=100;last_query=0;
   s_bms.value=999;s_bms_last_ms=15;
#ifdef PANEL_BMS_GATEWAY_ENABLED
   present=absent=uncertain=0;
#endif
   atomic_store(&s_bms_mode,scenario==5?PANEL_BMS_CSERGY:PANEL_BMS_BBJ);
   atomic_store(&s_bms_detection,PANEL_BMS_DETECT_RUNNING);
   if(!setjmp(done))bms_task(NULL);
#ifdef PANEL_BMS_GATEWAY_ENABLED
   assert(absent==(scenario==3) && present==(scenario!=3 && scenario!=4));
#endif
   if(scenario==1){
     assert(queries==1 && !csergy_queries && !commits && s_bms.value==123);
     assert(panel_bms_detection()==PANEL_BMS_DETECT_MATCHED);
   }else if(scenario==2){
     assert(queries==2 && csergy_queries==1 && commits==1 && s_bms.value==456);
     assert(panel_bms_protocol_get()==PANEL_BMS_CSERGY && panel_bms_detection()==PANEL_BMS_DETECT_MATCHED);
   }else if(scenario==3){
     assert(queries==2 && csergy_queries==2 && jbd_queries==2 && pylon_queries==2 && !commits && s_bms.value==999 && s_bms_last_ms==15);
     assert(panel_bms_protocol_get()==PANEL_BMS_BBJ && panel_bms_detection()==PANEL_BMS_DETECT_MISSING);
   }else if(scenario==4){
     assert(queries==2 && csergy_queries==1 && commits==1 && s_bms.value==999 && s_bms_last_ms==15);
     assert(panel_bms_protocol_get()==PANEL_BMS_BBJ && panel_bms_detection()==PANEL_BMS_DETECT_SAVE_FAILED);
   }else if(scenario==5){
     assert(csergy_queries==2 && jbd_queries==2 && pylon_queries==2 && queries==1 && commits==1 && s_bms.value==123);
     assert(panel_bms_protocol_get()==PANEL_BMS_BBJ && panel_bms_detection()==PANEL_BMS_DETECT_MATCHED);
   }else if(scenario==6){
     assert(queries==2 && csergy_queries==2 && jbd_queries==1 && commits==1 && s_bms.value==789);
     assert(panel_bms_protocol_get()==PANEL_BMS_JBD_A14 && panel_bms_detection()==PANEL_BMS_DETECT_MATCHED);
   }else{
     assert(queries==2 && csergy_queries==2 && jbd_queries==2 && pylon_queries==1 && commits==1 && s_bms.value==987);
     assert(panel_bms_protocol_get()==PANEL_BMS_PYLON && panel_bms_detection()==PANEL_BMS_DETECT_MATCHED);
   }
 }
#ifdef PANEL_BMS_GATEWAY_ENABLED
 scenario=8;clock_ms=100;last_query=0;
 present=absent=uncertain=queries=csergy_queries=jbd_queries=pylon_queries=0;
 atomic_store(&s_bms_mode,PANEL_BMS_BBJ);
 atomic_store(&s_bms_detection,PANEL_BMS_DETECT_IDLE);
 if(!setjmp(done))bms_task(NULL);
 assert(uncertain==3 && !present && absent==1);
 puts("PASS gateway presence: three misses only trigger discovery, absence requires all four protocols twice");
 scenario=10;clock_ms=100;last_query=0;
 present=absent=uncertain=queries=csergy_queries=jbd_queries=pylon_queries=commits=0;
 atomic_store(&s_bms_mode,PANEL_BMS_PYLON);
 atomic_store(&s_bms_detection,PANEL_BMS_DETECT_IDLE);
 if(!setjmp(done))bms_task(NULL);
 assert(uncertain==4 && present==1 && !absent && pylon_queries==5 && !jbd_queries && !commits);
 assert(panel_bms_protocol_get()==PANEL_BMS_PYLON && s_bms.value==987);
 puts("PASS fixed gateway: Pylon recovers after four misses without changing input or retaining grants");
 scenario=11;clock_ms=100;last_query=0;
 present=absent=uncertain=queries=csergy_queries=jbd_queries=pylon_queries=commits=0;
 atomic_store(&s_bms_mode,PANEL_BMS_JBD_A14);
 atomic_store(&s_bms_detection,PANEL_BMS_DETECT_IDLE);
 if(!setjmp(done))bms_task(NULL);
 assert(uncertain==4 && present==1 && !absent && jbd_queries==5 && !pylon_queries && !commits);
 assert(panel_bms_protocol_get()==PANEL_BMS_JBD_A14 && s_bms.value==789);
 puts("PASS automatic USB mode: JBD retries FC04 without switching to Pylon");
 scenario=12;clock_ms=100;
 present=absent=uncertain=queries=csergy_queries=jbd_queries=pylon_queries=commits=0;
 if(!setjmp(done))bms_task(NULL);
 assert(present==4 && !absent && !uncertain && !pylon_queries && !commits);
 puts("PASS JBD wake: 500 ms asleep, 250 ms on transition, bounded disagreement, back to 500 ms");
#endif
 scenario=9;clock_ms=100;csergy_queries=0;
 atomic_store(&s_bms_mode,PANEL_BMS_CSERGY);
 atomic_store(&s_bms_detection,PANEL_BMS_DETECT_IDLE);
 if(!setjmp(done))bms_task(NULL);
 assert(csergy_queries==5);
 puts("PASS CSERGY slow rounds: no extra 500 ms after valid overdue poll");
 puts("PASS BMS auto detect: current match, switch both ways, no reply and save failure retain previous selection");
}
'''
cfile=root/'tmp/bms_recovery_test.c';exe=cfile.with_suffix('.exe')
cfile.write_text(harness.replace('TASK',task).replace('HEALTH',health),encoding='utf-8')
for disabled,gateway in ((0,False),(1,False),(0,True)):
 flags=['-DPANEL_BMS_GATEWAY_ENABLED=1'] if gateway else []
 subprocess.run([sys.argv[1],'-save-temps=obj','-std=c11','-Wall','-Wextra','-Werror','-Wno-misleading-indentation',f'-DTEST_BMS_DISABLED={disabled}',*flags,str(cfile),'-o',str(exe)],check=True)
 result=subprocess.run([str(exe)],capture_output=True,text=True)
 assert result.returncode==0,result.stdout+result.stderr
 print(f'Configured BMS disabled={disabled}: '+result.stdout,end='')

gateway_harness=r'''
#include <assert.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <limits.h>
#include <stdatomic.h>
enum { pdTRUE=1, PANEL_BMS_DETECT_RUNNING=1 };
enum { BMS_ALARMS=2 };
typedef struct { unsigned value,gateway_permits,valid_groups,gateway_pack_info; } direct_bms_measurement_t;
static direct_bms_measurement_t s_bms={.value=123};
static uint32_t s_bms_last_ms=1000;
static atomic_bool s_gateway_sample_valid;
static unsigned s_bms_snapshot_lock, s_lock=1, locks_taken;
static atomic_bool s_quiet, s_iap_busy;
static atomic_uint s_bms_mode;
static unsigned s_context_generation,s_status,s_status_last_ms,g_run_param,s_measurement_last_ms;
static struct { unsigned lcd_12ku_kw; } s_mb;
static bool s_status_valid, busy=true, held;
static struct {unsigned poll_count,err_count;} g_arm_stat;
typedef struct {
 unsigned context,polls,errors,status,status_ms,measurement,measured_ms,bms_ms,bms_generation;
 bool status_valid,lcd_12ku;
 direct_bms_measurement_t bms;
} full_panel_link_sample_t;
static unsigned detection;
static unsigned panel_bms_detection(void){return detection;}
static uint32_t now_ms(void){return 1100;}
static bool xSemaphoreTake(unsigned lock,unsigned timeout){
 assert(lock==s_lock && timeout==0 && !held);held=!busy;return held;
}
static void xSemaphoreGive(unsigned lock){assert(lock==s_lock && held);held=false;}
static void portENTER_CRITICAL(unsigned *lock){assert(*lock==0);*lock=1;locks_taken++;}
static void portEXIT_CRITICAL(unsigned *lock){assert(*lock==1);*lock=0;}
SNAPSHOT
LINK_SAMPLE
int main(void){
 full_panel_link_sample_t link={.measured_ms=500};
 assert(!full_panel_try_link_sample(&link) && link.measured_ms==500);
 busy=false;s_context_generation=3;s_measurement_last_ms=700;s_status_last_ms=800;
 s_status_valid=true;g_run_param=22;g_arm_stat.poll_count=6;atomic_store(&s_bms_mode,9);
 s_mb.lcd_12ku_kw=12;
 assert(full_panel_try_link_sample(&link) && !held && link.lcd_12ku);
 assert(link.context==3 && link.polls==6 && link.measurement==22 && link.measured_ms==700);
 assert(link.status_valid && link.status_ms==800 && link.bms.value==123 && link.bms_ms==1000 && link.bms_generation==9);
 busy=true;s_measurement_last_ms=1100;atomic_store(&s_bms_mode,14);
 assert(!full_panel_try_link_sample(&link) && link.measured_ms==700 && link.bms_generation!=full_panel_bms_generation());
 direct_bms_measurement_t sample={0};uint32_t age=0;const char *why=NULL;
 assert(panel_bms_gateway_snapshot(&sample,&age,&why));
 assert(!why && sample.value==123 && age==100 && locks_taken==1);
 s_bms.gateway_permits=0xc0;s_bms.valid_groups=BMS_ALARMS;s_bms.gateway_pack_info=true;
 assert(panel_bms_gateway_snapshot(&sample,&age,&why) && !sample.gateway_permits && !sample.gateway_pack_info && !(sample.valid_groups&BMS_ALARMS));
 atomic_store(&s_gateway_sample_valid,true);
 assert(panel_bms_gateway_snapshot(&sample,&age,&why) && sample.gateway_permits==0xc0 && sample.gateway_pack_info && (sample.valid_groups&BMS_ALARMS));
 atomic_store(&s_iap_busy,true);
 assert(!panel_bms_gateway_snapshot(&sample,&age,&why) && !strcmp(why,"IAP"));
 atomic_store(&s_iap_busy,false);atomic_store(&s_quiet,true);
 assert(!panel_bms_gateway_snapshot(&sample,&age,&why) && !strcmp(why,"PAUSE"));
 atomic_store(&s_quiet,false);
 detection=PANEL_BMS_DETECT_RUNNING;
 assert(!panel_bms_gateway_snapshot(&sample,&age,&why) && !strcmp(why,"DETECT"));
 detection=0;
 s_bms_last_ms=0;
 assert(!panel_bms_gateway_snapshot(&sample,&age,&why) && !strcmp(why,"EMPTY"));
 s_bms_last_ms=1090;
 assert(panel_bms_gateway_snapshot(&sample,&age,&why) && !why && age==10);
}
'''
link_sample=source[source.index('uint32_t full_panel_bms_generation('):source.index('bool direct_dsp_get_status_sample(')]
cfile.write_text(gateway_harness.replace('SNAPSHOT',gateway_snapshot).replace('LINK_SAMPLE',link_sample),encoding='utf-8')
subprocess.run([sys.argv[1],'-save-temps=obj','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-Wno-unused-variable',
                str(cfile),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True)
print('PASS gateway battery snapshot while the general mutex is busy, and during invalidation')
