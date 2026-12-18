"""Exercise actual bus-owner recovery with faults and quiet transitions."""
from pathlib import Path
import subprocess
import sys
root=Path(__file__).resolve().parents[1]
source=(root/'main/panel_bus.c').read_text(encoding='utf-8')
owner=source[source.index('static void bus_task('):source.index('esp_err_t panel_bus_start(')]
setting_service=source[source.index('static uint16_t s_ble_setting;'):source.index('static void bus_task(')]
harness=r'''
#include "panel_control.h"
#include "panel_deep_scan.h"
#include "panel_parallel.h"
static panel_parallel_t s_parallel;
static unsigned par_reads[4],scan_reads,scan_last,extra_words;
#include "panel_catalog.h"
#include "panel_settings_query.h"
#include "panel_build_options.h"
#include <assert.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) (ms)
#define ESP_LOGI(...) ((void)0)
#undef ESP_LOGI
static const char *TAG="test";
static void test_log(const char *fmt,...){(void)fmt;}
#define ESP_LOGI(tag,...) do{(void)(tag);test_log(__VA_ARGS__);}while(0)
#define portMAX_DELAY 0
typedef struct {panel_command_t command;uint32_t sequence,context;} queued_command_t;
static panel_snapshot_t s_live,s_shared;
static panel_control_t s_control;
static panel_settings_query_t s_setting_query;
static uint16_t s_setting_requested[PANEL_SETTING_READ_SLOTS];
static unsigned s_setting_count,s_setting_version,s_setting_applied,s_lock=1,setting_reads;
static void xSemaphoreTake(unsigned lock,unsigned timeout){(void)lock;(void)timeout;}
static void xSemaphoreGive(unsigned lock){(void)lock;}
static atomic_uint s_tick;
static atomic_bool s_quiet,s_diag_request;
static unsigned s_active_sequence,s_commands,s_timeout;
static panel_command_type_t s_active_type;
static uint8_t s_target;
static uint32_t clock_ms=100,test_start,max_core_age,max_alarm_age;
static unsigned writes,completions,diagnostics,core_count,alarm_count;
static unsigned status_batch_failures,status_batch_recoveries,status_fallbacks,alarm_attempts;
static unsigned ac_full_naks,ac_power_reads,ac_grid_reads;
static unsigned background_reads;
static uint32_t max_state_age,max_terminal_age,max_primary_age,max_identity_age;
static uint32_t last_read_end;
static bool last_read_nak;
static unsigned optional_attempts[2],optional_recovered[2];
static uint32_t last_optional_attempt[2],min_optional_gap[2]={UINT32_MAX,UINT32_MAX};
static const uint16_t fast_regs[]={0x50,0x80,0x96,0x150,0x330};
static bool supplied,was_quiet,initial_identity_timeout;
static jmp_buf done;
static uint32_t uptime(void *context){(void)context;return clock_ms;}
static void sleep_ms(void *context,uint32_t ms){(void)context;clock_ms+=ms;}
static void vTaskDelay(unsigned ms){
 clock_ms+=ms;
 if(TEST_MODE==0){atomic_store(&s_quiet,clock_ms<1000);if(clock_ms>=1000)was_quiet=true;}
 if(TEST_MODE==1){atomic_store(&s_quiet,clock_ms>=500 && clock_ms<1300);if(clock_ms>=1300)was_quiet=true;}
 if(TEST_MODE==2)atomic_store(&s_diag_request,true);
 if(SCAN_CASE){
  if(SCAN_CASE==3 && scan_reads==6)atomic_store(&s_quiet,true);
  assert(clock_ms-test_start<60000U);return;
 }
 if(clock_ms-test_start>=(TEST_MODE==11?45000U:TEST_MODE>=7?30000U:12400U))longjmp(done,1);
}
static void log_link_health(void){s_live.now_ms=clock_ms;}
static void poll_uart_events(void){}
static void publish(void *context,const panel_snapshot_t *s){(void)context;s_shared=*s;}
static void complete(void){
 if(SCAN_CASE){
  assert(!s_live.scanning && s_target==7 && s_timeout==350 && !s_live.scan_round);
  assert(!writes && s_live.config.address==7);
  if(SCAN_CASE==1)assert(s_live.scan_found==2 && s_live.scan_matches==2 && scan_last==9 && s_live.scan_mode==2);
  if(SCAN_CASE==2 || SCAN_CASE==3)assert(!s_live.scan_found && !s_live.scan_matches && scan_reads==6);
  if(SCAN_CASE==4)assert(s_live.scan_found==3 && scan_reads==3);
  if(SCAN_CASE==5)assert(!s_live.scan_found && s_live.scan_matches==258 && scan_last==9);
  longjmp(done,1);
 }
 completions++;assert(s_live.write_state==(TEST_MODE==0?PANEL_WRITE_REJECTED:PANEL_WRITE_UNCERTAIN));
}
static void change_config(panel_config_t config){(void)config;assert(0);}
static int xQueueReceive(unsigned queue,queued_command_t *out,unsigned wait){
 (void)queue;(void)wait;
 if(SCAN_CASE){
  if(!supplied){supplied=true;*out=(queued_command_t){.command={.type=PANEL_CMD_SCAN,.deep_scan=SCAN_CASE!=4},.sequence=42};return pdTRUE;}
  if(SCAN_CASE==2 && scan_reads==6){*out=(queued_command_t){.command={.type=PANEL_CMD_SCAN_CANCEL},.sequence=43};return pdTRUE;}
  return 0;
 }
 if(supplied || TEST_MODE>=2)return 0;supplied=true;
 *out=(queued_command_t){.command={.type=PANEL_CMD_WRITE,.address=0x4101,.value=1},.sequence=41};return pdTRUE;
}
static panel_io_result_t read_regs(void *context,uint16_t start,uint16_t count,uint16_t *values,uint8_t *exception){
 (void)context;(void)exception;
 if(SCAN_CASE){
  assert(s_live.scanning && s_target==s_live.scan_address && (s_target==scan_last || s_target==scan_last+1));
  scan_reads++;scan_last=s_target;
  if(SCAN_CASE==4){
   assert(start==0x42 && count==1 && s_timeout==150);values[0]=3;
   return s_target==3?PANEL_IO_OK:PANEL_IO_TIMEOUT;
  }
  assert(s_timeout==450 && s_target<=9 && (start==0x42 || start==0x41 || start==0x38 || start==0x45));
  if(s_target!=2 && !(SCAN_CASE==5 && s_target==9)){clock_ms+=s_timeout;return PANEL_IO_TIMEOUT;}
  clock_ms+=380;
  if(start==0x38){values[0]=0;values[1]=0x11;}
  if(start==0x41)values[1]=3;
  if(start==0x42)values[0]=3;
  if(start==0x45)values[0]=1;
  return PANEL_IO_OK;
 }
 if(PAR_CASE==5){
  if(start==0x41 && count==4){status_batch_failures++;return PANEL_IO_TIMEOUT;}
  if(start==0x42 && count==1)status_fallbacks++;
  if((start==0x41 || start==0x43 || start==0x44) && count==1)extra_words|=1U<<(start-0x41);
 }
 if(start==0x45 || start==0x445 || start==0x458 || start==0x486){
  unsigned k=start==0x45?0:start==0x445?1:start==0x458?2:3;
  assert(PAR_CASE && count==((unsigned[]){1,5,4,2})[k]);
  par_reads[k]++;
  if(PAR_CASE==2 && k==1){clock_ms+=s_timeout;return PANEL_IO_TIMEOUT;}
  if(PAR_CASE==3 && !k)return PANEL_IO_EXCEPTION;
 }
 if(TEST_MODE==15){
  /* A slow but responsive 6KU must not lose identity and all settings. */
  clock_ms+=75U;s_live.uart_diagnostics.response_ms=95;
 }else if(TEST_MODE>=7){
  static uint32_t last_tx;
  uint32_t elapsed=clock_ms-last_read_end;
  uint32_t gap=last_read_nak?35U:7U;
  if(elapsed<gap)clock_ms+=gap-elapsed;
  /* Model the UART pacing verified by the exchange harness below. */
  const uint32_t min_gap=PANEL_3KU_READ_PERIOD_MS+1U;
  if(last_tx && clock_ms-last_tx<min_gap)clock_ms=last_tx+min_gap;
  last_tx=clock_ms;
 }else clock_ms+=7U;
 clock_ms+=(8U*10000U+9599U)/9600U;
 if(start>=0x4100){setting_reads++;clock_ms+=s_timeout;return PANEL_IO_TIMEOUT;}
 if(start>=0x4090){diagnostics++;clock_ms+=350;return PANEL_IO_ERROR;}
 if(TEST_MODE==9 && start==0x38 && !initial_identity_timeout){
  initial_identity_timeout=true;
  clock_ms+=s_timeout;
  last_read_end=clock_ms;
  return PANEL_IO_ERROR;
 }
 if((TEST_MODE==10 || TEST_MODE==14) && start==0x50 && count==16){
  ac_full_naks++;
  clock_ms+=40;
  last_read_end=clock_ms;
  last_read_nak=true;
  return PANEL_IO_NAK;
 }
 if(TEST_MODE==10 && start==0x53 && count==12)ac_power_reads++;
 if(TEST_MODE==10 && start==0x50 && count==3)ac_grid_reads++;
 if(TEST_MODE>=7 && TEST_MODE!=15){
  if(start==0x42 && count==1)status_fallbacks++;
  if(start==0x140 || start==0x91 || start==0x2a1)background_reads++;
  if(TEST_MODE!=9 && TEST_MODE!=10 && TEST_MODE!=12 && start==0x41 && count==4){
   if(TEST_MODE==11 && status_batch_failures){
    status_batch_recoveries++;
   }else{
    status_batch_failures++;
    if(TEST_MODE==8){*exception=2;return PANEL_IO_EXCEPTION;}
    if(TEST_MODE==11){clock_ms+=s_timeout;return PANEL_IO_ERROR;}
    clock_ms+=40;
    last_read_end=clock_ms;
    last_read_nak=true;
    return PANEL_IO_NAK;
   }
  }
  if((TEST_MODE==7 || TEST_MODE==14) && start==0x46 && alarm_attempts++==0){
   return PANEL_IO_NAK;
  }
 }
 if(TEST_MODE>=4 && TEST_MODE<=6 && (start==0x176 || start==0x19e)){
  unsigned i=start==0x176?0:1;
  if(optional_attempts[i]){
   uint32_t gap=clock_ms-last_optional_attempt[i];
   if(gap<min_optional_gap[i])min_optional_gap[i]=gap;
  }
  last_optional_attempt[i]=clock_ms;optional_attempts[i]++;
  if(TEST_MODE==4 || clock_ms-test_start<4600U){clock_ms+=s_timeout;return PANEL_IO_ERROR;}
  optional_recovered[i]++;
 }
 clock_ms+=((5U+2U*count)*10000U+9599U)/9600U;
 last_read_end=clock_ms;
 for(unsigned i=0;i<count;i++){
  unsigned address=start+i;
  values[i]=address==0x42?5:address==0x150?4:address==0x2a1?5000:0;
  if(PAR_CASE){
   if(address==0x38)values[i]=1;
   if(address==0x39)values[i]=0x11;
   if(address==0x45 || address==0x445 || address==0x141)values[i]=PAR_CASE==4?0:1;
   if(address==0x487)values[i]=712;
  }
  if(TEST_MODE==9 && address==0x38)values[i]=0x12;
  if(TEST_MODE==9 && address==0x39)values[i]=0x50;
  if(TEST_MODE==10 && address==0x5b)values[i]=276;
  if(TEST_MODE==10 && address==0x5e)values[i]=135;
 }
 return PANEL_IO_OK;
}
static panel_io_result_t write_reg(void *context,uint16_t reg,uint16_t value,uint8_t *exception){
 (void)context;(void)exception;assert(reg==0x4101 && value==1);assert(!was_quiet);writes++;return PANEL_IO_OK;
}
static panel_io_result_t poll_block(uint16_t start,uint16_t count){
 uint32_t previous=panel_stamp(&s_live,start),terminal=panel_stamp(&s_live,0x43);
 uint32_t state=panel_stamp(&s_live,0x42);
 bool is_core=false;
 for(unsigned i=0;i<sizeof(fast_regs)/sizeof(fast_regs[0]);i++)if(start==fast_regs[i])is_core=true;
 uint16_t values[32];uint8_t ex=0;assert(count<=32);
 panel_io_result_t result=read_regs(NULL,start,count,values,&ex);
 if(result==PANEL_IO_OK){
  if(start<=0x43 && start+count>0x43 && clock_ms-terminal>max_terminal_age)
   max_terminal_age=clock_ms-terminal;
  uint32_t age=clock_ms-previous;
  if(state && start<=0x42 && start+count>0x42 && clock_ms-state>max_state_age)
   max_state_age=clock_ms-state;
  if(previous && (start==0x50 || start==0x53 || start==0x80 || start==0x96) &&
     !(start==0x50 && count==3) && age>max_primary_age)max_primary_age=age;
  if(is_core){core_count++;if(age>max_core_age)max_core_age=age;}
  if(start==0x38 && age>max_identity_age)max_identity_age=age;
  if(start==0x46){alarm_count++;if(age>max_alarm_age)max_alarm_age=age;}
  if(start==0x38 && count==2)panel_observe_identity(&s_live,values[0],values[1],clock_ms);
  else for(unsigned i=0;i<count;i++)panel_store(&s_live,start+i,values[i],clock_ms);
 }
 s_live.now_ms=clock_ms;
 return result;
}
OWNER
int main(void){
 if(TEST_MODE==6)clock_ms=UINT32_MAX-5500U;
 test_start=clock_ms;
 s_timeout=350;
 s_live.now_ms=clock_ms;s_live.config=(panel_config_t){.address=1,.baud=9600,.parity=0,.profile_override=PANEL_PROFILE_6KU};
 if(TEST_MODE>=7 && TEST_MODE!=15)s_live.config.profile_override=TEST_MODE==9?PANEL_PROFILE_UNKNOWN:PANEL_PROFILE_3KU;
 if(PAR_CASE)s_live.config.profile_override=PAR_CASE==5?PANEL_PROFILE_6KU_PARALLEL:PANEL_PROFILE_UNKNOWN;
 if(SCAN_CASE)s_target=s_live.config.address=7;
 if(TEST_MODE<7)panel_store(&s_live,0x42,5,clock_ms);
 panel_store(&s_live,0x43,0,clock_ms);
 const uint16_t initial[]={0x50,0x80,0x96,0x150,0x330,0x46};
 for(unsigned i=0;i<sizeof(initial)/sizeof(initial[0]);i++)panel_store(&s_live,initial[i],0,clock_ms);
 if(TEST_MODE==0)atomic_store(&s_quiet,true);
 if((TEST_MODE>=3 && TEST_MODE<=6) || TEST_MODE==15){
  uint16_t settings[]={0x4105,0x4106,0x4109,0x410c,0x410d};panel_bus_request_settings(settings,5);
 }
 if(!setjmp(done))bus_task(NULL);
 s_live.now_ms=clock_ms;
 assert(!panel_control_active(&s_control));
 if(SCAN_CASE){
  printf("PASS scan owner case %d: %u reads, original target restored, no writes\n",SCAN_CASE,scan_reads);
  return 0;
 }
 if(PAR_CASE){
  if(PAR_CASE==5)assert(status_fallbacks>8 && status_batch_failures==1 && extra_words==13);
  printf("PASS parallel owner case %d: 0045=%u WF=%u/%u/%u max alarm gap=%u ms\n",
   PAR_CASE,par_reads[0],par_reads[1],par_reads[2],par_reads[3],max_alarm_age);
  assert(!writes && max_alarm_age<1300 && max_core_age<2000 && panel_online(&s_live));
  assert(par_reads[0]>0);
  if(PAR_CASE==1)assert(par_reads[1] && par_reads[2] && par_reads[3] && s_parallel.total[1]==712);
  if(PAR_CASE==2)assert(par_reads[1]==1 && !par_reads[2] && !par_reads[3]);
  if(PAR_CASE==3)assert(par_reads[0]==1 && !par_reads[1]);
  if(PAR_CASE==4)assert(!par_reads[1] && !par_reads[2] && !par_reads[3]);
  return 0;
 }
 if(TEST_MODE==0){
  /* No retries, apart from the quiet window ending at t=1000. */
  assert(max_primary_age<1500 && max_alarm_age<1300);
 }
 if(TEST_MODE==15){
  fprintf(stderr,"SLOW_6KU core_age=%u alarm_age=%u id_age=%u reads=%u\n",max_core_age,max_alarm_age,max_identity_age,setting_reads);
  assert(max_identity_age<PANEL_FRESH_MS && panel_fresh(&s_live,0x38));
  assert(setting_reads>=2 && max_core_age<2000 && max_alarm_age<1300);
 }else if(TEST_MODE==10){
  uint16_t raw;
  assert(ac_full_naks>=1 && ac_power_reads>=5 && ac_grid_reads>=1);
  assert(panel_stamp(&s_live,0x53)==panel_stamp(&s_live,0x5b));
  assert(panel_stamp(&s_live,0x53)==panel_stamp(&s_live,0x5e));
  assert(panel_fresh(&s_live,0x5b) && panel_value(&s_live,0x5b,&raw) && raw==276);
  assert(panel_fresh(&s_live,0x5e) && panel_value(&s_live,0x5e,&raw) && raw==135);
 }else if(TEST_MODE==9){
  assert(initial_identity_timeout && panel_effective_profile(&s_live)==PANEL_PROFILE_3KU);
  assert(background_reads>=2);
 }else if(TEST_MODE>=7 && TEST_MODE!=12){
  assert(status_batch_failures>=1 && status_fallbacks>=5);
  if(TEST_MODE==11)assert(status_batch_recoveries>=2);
  assert(panel_fresh(&s_live,0x41) && panel_fresh(&s_live,0x43) && panel_fresh(&s_live,0x44));
 }else if(TEST_MODE==12){
  assert(!status_batch_failures && background_reads>=5);
 }else if(TEST_MODE>=3){assert(writes==0 && completions==0 && setting_reads>=5);
  fprintf(stderr,"SETTING_BUDGET core=%u alarm=%u core_age=%u alarm_age=%u reads=%u\n",core_count,alarm_count,max_core_age,max_alarm_age,setting_reads);
  assert(core_count>25 && alarm_count>10 && max_core_age<2000 && max_alarm_age<1300);
  assert(panel_fresh(&s_live,0x140) && panel_fresh(&s_live,0x2a1) && panel_fresh(&s_live,0x2a0));
  if(TEST_MODE>=4){
   fprintf(stderr,"OPTIONAL_RETRY attempts=%u/%u recovered=%u/%u\n",optional_attempts[0],optional_attempts[1],optional_recovered[0],optional_recovered[1]);
   assert(optional_attempts[0]>=2 && optional_attempts[1]>=2);
   if(TEST_MODE==4)assert(min_optional_gap[0]>=2000 && min_optional_gap[1]>=2000);
   else assert(optional_recovered[0] && optional_recovered[1] && panel_fresh(&s_live,0x176) && panel_fresh(&s_live,0x19e));
  }
 }else if(TEST_MODE==2){assert(writes==0 && completions==0 && diagnostics>=3);
  assert(core_count>25 && alarm_count>10 && max_core_age<2000 && max_alarm_age<1300);
 }else{assert(writes==(TEST_MODE==0?0U:1U) && completions==1 && was_quiet);}
 if(TEST_MODE>=7 && TEST_MODE!=15){
  fprintf(stderr,"3KU_RECOVERY status=%u measurements=%u alarms=%u primary_age=%u alarm_age=%u status_age=%u terminal_age=%u background=%u\n",
          status_fallbacks,core_count,alarm_count,max_primary_age,max_alarm_age,max_state_age,max_terminal_age,background_reads);
  assert(panel_online(&s_live) && core_count>=18 && alarm_count>=5);
  assert(max_primary_age<PANEL_FRESH_MS && max_alarm_age<PANEL_FRESH_MS && max_state_age<PANEL_FRESH_MS);
  if(TEST_MODE>=12){
   if(TEST_MODE==14)assert(ac_full_naks && alarm_attempts>=2);
   assert(max_primary_age<1500 && max_state_age<1500 && max_alarm_age<1500);
   assert(max_core_age<2000);
  }
 }
 printf("PASS bus recovery: mode=%u writes=%u completions=%u diagnostics=%u core_age=%u alarm_age=%u\n",TEST_MODE,writes,completions,diagnostics,max_core_age,max_alarm_age);
}
'''
optional=source[source.index('static bool poll_parallel('):source.index('static panel_io_result_t poll_block(')]
for case in range(26):
 mode=case if case<16 else 3
 par=max(0,case-15) if case<21 else 0
 scan_case=max(0,case-20)
 cfile=root/f'tmp/bus_recovery_{case}.c';exe=cfile.with_suffix('.exe')
 cfile.write_text(harness.replace('OWNER',optional+setting_service+owner),encoding='utf-8')
 subprocess.run([sys.argv[1],'-save-temps=obj','-std=c11','-Wall','-Wextra','-Werror','-Wno-misleading-indentation',f'-DTEST_MODE={mode}',f'-DPAR_CASE={par}',f'-DSCAN_CASE={scan_case}',
  *(['-DPANEL_3KU_READ_PERIOD_MS=500U'] if 7<=mode<=11 else []),
  '-I'+str(root/'main'),str(cfile),str(root/'main/panel_control.c'),str(root/'main/panel_settings_query.c'),str(root/'main/panel_catalog.c'),str(root/'main/panel_model.c'),'-o',str(exe)],check=True)
 result=subprocess.run([str(exe)],capture_output=True,text=True)
 assert result.returncode==0,result.stdout+result.stderr
 print(result.stdout,end='')
 if mode>=4:print(result.stderr,end='')

exchange_source=source[source.index('static panel_io_result_t exchange('):source.index('static panel_io_result_t write_reg(')]
exchange_harness=r'''
#include "panel_control.h"
#include "panel_build_options.h"
#include "panel_modbus.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#define UART_NUM_0 0
#define ESP_OK 0
#define pdMS_TO_TICKS(ms) (ms)
#include "panel_rx_trace.h"
static panel_rx_sample_t s_status_sample;
#define xSemaphoreTake(a,b) ((void)0)
#define xSemaphoreGive(a) ((void)0)
static exchange_trace_t s_rx,s_failed_rx;
static panel_snapshot_t s_live;
static atomic_uint s_tick;
static uint32_t now=100,s_last_end=100,s_timeout=350,sent_at,s_read_at,s_last_request_start;
static bool s_have_request;
static bool s_have_read;
static uint8_t s_target=1;
static unsigned reads;
enum { REPLY_NAK, REPLY_NAK_THEN_VALID, REPLY_BAD_CRC, REPLY_EXCEPTION, REPLY_NONE };
static unsigned response;
static atomic_bool s_quiet;
static unsigned resets;
static bool active;
static panel_control_t s_control;
static bool recovery_busy(panel_control_t *ctrl){(void)ctrl;return active;}
#define panel_control_active recovery_busy
static int configure_uart(const panel_config_t *cfg){assert(cfg->baud==9600);return ++resets==1?-1:0;}
static uint32_t uptime(void *ctx){(void)ctx;return now;}
static void sleep_ms(void *ctx,uint32_t delay){(void)ctx;now+=delay;}
static void uart_flush_input(int uart){(void)uart;}
static void poll_uart_events(void){}
static int uart_write_bytes(int uart,const uint8_t *data,size_t length){
 (void)uart;(void)data;sent_at=now;return (int)length;
}
static int uart_wait_tx_done(int uart,uint32_t wait){(void)uart;(void)wait;return ESP_OK;}
static int uart_read_bytes(int uart,uint8_t *out,size_t length,uint32_t wait){
 (void)uart;(void)length;now+=wait;
 if(response==REPLY_NONE)return 0;
 if(response==REPLY_BAD_CRC || response==REPLY_EXCEPTION){
   if(reads++)return 0;
   if(response==REPLY_BAD_CRC){
     const uint8_t status[]={1,3,2,0,5,0x78,0x46};
     memcpy(out,status,sizeof(status));return sizeof(status);
   }
   const uint8_t exception[]={1,0x83,2};
   memcpy(out,exception,sizeof(exception));
   uint16_t crc=panel_mb_crc(out,sizeof(exception));
   out[3]=(uint8_t)crc;out[4]=(uint8_t)(crc>>8);return 5;
 }
 switch(reads++){
 case 0: memcpy(out,"NA",2);return 2;
 case 1: memcpy(out,"K\r",2);return 2;
 case 3: if(response==REPLY_NAK_THEN_VALID){
   const uint8_t status[]={1,3,2,0,5,0x78,0x47};
   memcpy(out,status,sizeof(status));return sizeof(status);
 }
 }
 return 0;
}
EXCHANGE
static panel_io_result_t run(panel_profile_t profile,panel_profile_t detected,bool scan,uint8_t function,unsigned reply_mode){
 reads=0;response=reply_mode;
 s_live.config=(panel_config_t){.address=1,.baud=9600,.parity=0,.profile_override=profile};s_live.scanning=scan;
 s_live.detected_profile=detected;
 panel_mb_reply_t reply={0};const uint8_t request[8]={0};
 panel_io_result_t result=exchange(request,sizeof(request),function,0x42,1,&reply);
 if(result==PANEL_IO_OK)assert(reply.values[0]==5);
 return result;
}
int main(void){
 assert(run(PANEL_PROFILE_3KU,PANEL_PROFILE_UNKNOWN,false,3,REPLY_NAK)==PANEL_IO_NAK);
 assert(!strcmp(s_failed_rx.result,"NAK") && s_failed_rx.bytes==4);
 assert(sent_at-100<35 && now-sent_at<100);
 uint32_t previous=sent_at;
 assert(run(PANEL_PROFILE_UNKNOWN,PANEL_PROFILE_3KU,false,3,REPLY_NAK)==PANEL_IO_NAK);
 assert(sent_at-previous>=PANEL_3KU_READ_PERIOD_MS && sent_at-previous<=PANEL_3KU_READ_PERIOD_MS+1 && now-sent_at<100);
 previous=sent_at;
 assert(run(PANEL_PROFILE_3KU,PANEL_PROFILE_UNKNOWN,false,3,REPLY_NAK_THEN_VALID)==PANEL_IO_OK);
 assert(sent_at-previous>=PANEL_3KU_READ_PERIOD_MS && sent_at-previous<=PANEL_3KU_READ_PERIOD_MS+1);
 previous=sent_at;
 assert(run(PANEL_PROFILE_UNKNOWN,PANEL_PROFILE_UNKNOWN,false,3,REPLY_NAK_THEN_VALID)==PANEL_IO_OK);
 assert(sent_at-previous>=PANEL_3KU_READ_PERIOD_MS && sent_at-previous<=PANEL_3KU_READ_PERIOD_MS+1);
 previous=now;
 assert(run(PANEL_PROFILE_6KU,PANEL_PROFILE_3KU,false,3,REPLY_NAK)==PANEL_IO_ERROR);
 assert(sent_at-previous<35 && now-sent_at>=350);
 assert(run(PANEL_PROFILE_3KU,PANEL_PROFILE_UNKNOWN,false,3,REPLY_NAK_THEN_VALID)==PANEL_IO_OK);
 previous=now;
 assert(run(PANEL_PROFILE_3KU,PANEL_PROFILE_UNKNOWN,true,3,REPLY_NAK)==PANEL_IO_ERROR && now-sent_at>=350);
 assert(sent_at-previous<35);
 assert(run(PANEL_PROFILE_3KU,PANEL_PROFILE_UNKNOWN,false,3,REPLY_NAK_THEN_VALID)==PANEL_IO_OK);
 previous=now;
 assert(run(PANEL_PROFILE_3KU,PANEL_PROFILE_UNKNOWN,false,0x10,REPLY_NAK)==PANEL_IO_ERROR && now-sent_at>=350);
 assert(sent_at-previous<35);
 assert(s_live.uart_diagnostics.nak==2);
 assert(run(PANEL_PROFILE_3KU,PANEL_PROFILE_UNKNOWN,false,3,REPLY_BAD_CRC)==PANEL_IO_ERROR);
 assert(!strcmp(s_failed_rx.result,"CRC_ERROR") && s_live.uart_diagnostics.crc==1);
 assert(run(PANEL_PROFILE_3KU,PANEL_PROFILE_UNKNOWN,false,3,REPLY_NONE)==PANEL_IO_TIMEOUT);
 assert(!strcmp(s_failed_rx.result,"NO_RX") && s_live.uart_diagnostics.no_rx==1);
 assert(run(PANEL_PROFILE_3KU,PANEL_PROFILE_UNKNOWN,false,3,REPLY_EXCEPTION)==PANEL_IO_EXCEPTION);
 assert(!strcmp(s_failed_rx.result,"EXCEPTION") && s_live.uart_diagnostics.exception==1);
 uint16_t v;
 uint8_t ex=0;
 response=REPLY_NAK_THEN_VALID;reads=0;
 assert(read_regs(NULL,0x42,1,&v,&ex)==PANEL_IO_OK && v==5);
 assert(s_live.uart_diagnostics.response_ms==40 && s_live.uart_diagnostics.read_ok==1);
 s_live.scanning=true;reads=0;
 assert(read_regs(NULL,0x42,1,&v,&ex)==PANEL_IO_OK && s_live.uart_diagnostics.read_ok==1);
 s_live.scanning=false;response=REPLY_NONE;reads=0;
 assert(read_regs(NULL,0x42,1,&v,&ex)==PANEL_IO_TIMEOUT);
 assert(s_live.uart_diagnostics.response_ms==40 && s_live.uart_diagnostics.read_failed==1);
 for(unsigned i=1;i<7;i++)assert(read_regs(NULL,0x42,1,&v,&ex)==PANEL_IO_TIMEOUT);
 assert(!resets);
 active=true;read_regs(NULL,0x42,1,&v,&ex);assert(!resets);active=false;
 atomic_store(&s_quiet,true);read_regs(NULL,0x42,1,&v,&ex);assert(!resets);
 atomic_store(&s_quiet,false);read_regs(NULL,0x42,1,&v,&ex);
 assert(resets==1 && s_live.uart_diagnostics.uart_reapply_failed==1);
 for(unsigned i=0;i<10;i++)read_regs(NULL,0x42,1,&v,&ex);
 assert(resets==1);now+=30000;
 response=REPLY_EXCEPTION;reads=0;read_regs(NULL,0x42,1,&v,&ex);
 response=REPLY_NONE;
 for(unsigned i=0;i<7;i++)read_regs(NULL,0x42,1,&v,&ex);
 assert(resets==1);
 read_regs(NULL,0x42,1,&v,&ex);
 assert(resets==2 && s_live.uart_diagnostics.uart_reapplied==1 && s_live.uart_diagnostics.read_ok==1);
 printf("PASS 3KU UART: >=%u ms between reads, NAK/CRC/exception/no response separated, scan/write/6KU cadence preserved\n",
        (unsigned)PANEL_3KU_READ_PERIOD_MS);
}
'''
cfile=root/'tmp/bus_recovery_exchange.c'
cfile.write_text(exchange_harness.replace('EXCHANGE',exchange_source),encoding='utf-8')
for period in (100, 500):
 exe=root/f'tmp/bus_recovery_exchange_{period}.exe'
 subprocess.run([sys.argv[1],'-save-temps=obj','-std=c11','-Wall','-Wextra','-Werror',f'-DPANEL_3KU_READ_PERIOD_MS={period}U','-I'+str(root/'main'),
  str(cfile),str(root/'main/panel_modbus.c'),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)

gateway_source=source[source.index('enum { GATEWAY_BMS_UNKNOWN,'):
                      source.index('\n#endif\n\ntypedef struct {',source.index('enum { GATEWAY_BMS_UNKNOWN,'))]
gateway_harness=r'''
#include "bms_gateway_codec.h"
#include "panel_catalog.h"
#include "panel_control.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static panel_snapshot_t s_live;
static uint32_t clock_ms=100;
static unsigned page_reads;
static void poll_block(uint16_t reg,uint16_t count){
    static const uint16_t order[]={0x19c,0x19b,0x350,0x19e};
    assert(page_reads<4 && reg==order[page_reads++] && count==1);
    assert(!panel_slot_valid(&s_live,panel_slot(reg)));
    if(reg!=0x19b)panel_store(&s_live,reg,reg==0x19c?0:4,clock_ms);
}
static uint16_t wire_protocol;
static bool port_active,read_ok=true,reconnect_on_read;
static unsigned reads,writes;
static uint16_t last_target;
static uint32_t uptime(void *ctx){(void)ctx;return clock_ms;}
static bool panel_usb_gateway_active(void){return port_active;}
static void publish(void *ctx,const panel_snapshot_t *s){(void)ctx;(void)s;}
static panel_io_result_t read_protocol(void *ctx,uint16_t reg,uint16_t count,uint16_t *raw,uint8_t *ex){
    (void)ctx;(void)ex;assert(reg==0x0190 && count==1);
    ++reads;*raw=wire_protocol;
    if(reconnect_on_read){reconnect_on_read=false;panel_bus_bms_gateway_sample(true,clock_ms);}
    return read_ok?PANEL_IO_OK:PANEL_IO_ERROR;
}
static bool panel_bus_submit_in_context(const panel_command_t *cmd,uint32_t ctx,uint32_t *seq){
    assert(ctx==s_live.context_generation && cmd->type==PANEL_CMD_WRITE &&
           cmd->address==0x411e && (cmd->value==0 || cmd->value==4));
    last_target=cmd->value;
    *seq=++writes;return true;
}
#ifdef PANEL_USB_UNIFIED_RELEASE
#include "panel_usb_mode.h"
#define pdTRUE 1
static unsigned s_lock=1;
static bool busy;
static atomic_bool s_quiet;
static panel_snapshot_t s_shared;
static bool xSemaphoreTake(unsigned lock,unsigned delay){assert(lock && !delay);return !busy;}
static void xSemaphoreGive(unsigned lock){assert(lock);}
static uint32_t panel_bus_context_generation(void){return s_live.context_generation;}
static panel_usb_mode_t preference=PANEL_USB_AUTO;
panel_usb_mode_t panel_usb_mode_preference(void){return preference;}
static direct_bms_measurement_t battery={.voltage_10mv=2600,.charge_max_decivolt=288,
    .valid_groups=BMS_PACK|BMS_ALARMS|BMS_LIMITS,.soc_percent=80,.soh_percent=99,
    .gateway_permits=0xc0,.gateway_charge=100,.gateway_discharge=200};
bool panel_bms_gateway_snapshot(direct_bms_measurement_t *b,uint32_t *age,const char **reason){
    *b=battery;*age=0;*reason=NULL;return true;
}
#endif
GATEWAY_SOURCE

static void new_context(panel_profile_t model){
    uint32_t context=s_live.context_generation+1U;
    s_live=(panel_snapshot_t){.context_generation=context,.config={.address=1,.profile_override=model}};
    panel_store(&s_live,0x42,2,clock_ms);
    panel_store(&s_live,0x41,2,clock_ms);
}
int main(void){
    panel_control_io_t io={.now=uptime,.read=read_protocol};
    new_context(PANEL_PROFILE_3KU);
    s_live.now_ms=clock_ms;
    panel_bus_request_bms_diagnostics();
    assert(!poll_battery_page() && !page_reads);
    port_active=true;
    assert(!service_bms_gateway(&io) && !reads && !writes);
    panel_bus_bms_gateway_sample(true,clock_ms);
    port_active=false;
    assert(!service_bms_gateway(&io) && !reads && !writes);
    port_active=true;
    new_context(PANEL_PROFILE_6KU);
    s_live.now_ms=clock_ms;
    panel_store(&s_live,0x19b,500,clock_ms);
    panel_bus_request_bms_diagnostics();panel_bus_request_bms_diagnostics();
    while(poll_battery_page()){}
    uint16_t limit;
    assert(page_reads==4 && !panel_value(&s_live,0x19b,&limit));
    assert(panel_value(&s_live,0x19c,&limit) && limit==0);
    assert(!service_bms_gateway(&io) && !reads && !writes);

    new_context(PANEL_PROFILE_3KU);
    panel_store(&s_live,0x42,5,clock_ms);
    assert(service_bms_gateway(&io) && reads==1 && writes==1 && last_target==4);
    assert(panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_SYNCING);
    panel_result_record(&s_live,1,PANEL_WRITE_PROTOCOL_ACCEPTED,0);
    assert(!service_bms_gateway(&io) && writes==1);
    assert(panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_UNCONFIRMED);
    clock_ms+=10000;
    panel_bus_bms_gateway_sample(true,clock_ms);
    panel_store(&s_live,0x42,5,clock_ms);
    wire_protocol=4;
    assert(service_bms_gateway(&io) && reads==2 && writes==1);
    assert(panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_READY);

#ifdef PANEL_USB_UNIFIED_RELEASE
    s_live.detected_profile=PANEL_PROFILE_3KU;
    panel_store(&s_live,0x38,1,clock_ms);panel_store(&s_live,0x39,0x50,clock_ms);
    panel_store(&s_live,0x41,2,clock_ms);
    s_shared=s_live;s_shared.now_ms=clock_ms;
    assert(panel_bus_gateway_permitted(&battery));
    s_shared.scanning=true;assert(!panel_bus_gateway_permitted(&battery));s_shared.scanning=false;
    busy=true;assert(!panel_bus_gateway_permitted(&battery));busy=false;
    atomic_store(&s_quiet,true);assert(!panel_bus_gateway_permitted(&battery));atomic_store(&s_quiet,false);
    s_shared.context_generation++;assert(!panel_bus_gateway_permitted(&battery));s_shared=s_live;
    panel_store(&s_shared,0x190,0,clock_ms);assert(!panel_bus_gateway_permitted(&battery));
    s_shared=s_live;clock_ms+=35001;panel_bus_bms_gateway_sample(true,clock_ms);panel_store(&s_shared,0x42,3,clock_ms);
    assert(!panel_bus_gateway_permitted(&battery));
    panel_store(&s_live,0x42,3,clock_ms);
#endif
    /* Loss bypasses the 30 s refresh period. Running mode also allows disabling. */
    panel_bus_bms_gateway_sample(false,0);
    assert(service_bms_gateway(&io) && reads==3 && writes==2 && last_target==0);
    panel_result_t *receipt=panel_result_record(&s_live,2,PANEL_WRITE_CONFIRMED,0);
    receipt->readback_valid=true;receipt->readback_value=0;
    assert(!service_bms_gateway(&io) && writes==2);
    assert(panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_DISABLED);
    wire_protocol=0;
    panel_bus_bms_gateway_sample(true,clock_ms);
    read_ok=false;
    assert(service_bms_gateway(&io) && reads==4 && writes==2);
    assert(panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_UNCONFIRMED);
    clock_ms+=5000;read_ok=true;panel_bus_bms_gateway_sample(true,clock_ms);
    panel_store(&s_live,0x42,3,clock_ms);
    assert(service_bms_gateway(&io) && reads==5 && writes==3 && last_target==4);
    receipt=panel_result_record(&s_live,3,PANEL_WRITE_CONFIRMED,0);
    receipt->readback_valid=true;receipt->readback_value=4;
    assert(!service_bms_gateway(&io) && writes==3);
    assert(panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_READY);
    /* Cold boot without a pack must never request 4. Verify 0 even when
     * 3KU previously had a battery connected, without repeated writes. */
    new_context(PANEL_PROFILE_3KU);
    panel_bus_bms_gateway_sample(false,0);wire_protocol=4;
    assert(service_bms_gateway(&io) && writes==4 && last_target==0);
    wire_protocol=0;
    receipt=panel_result_record(&s_live,4,PANEL_WRITE_CONFIRMED,0);
    receipt->readback_valid=true;receipt->readback_value=0;
    assert(!service_bms_gateway(&io) && panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_DISABLED);
    clock_ms+=30000;panel_store(&s_live,0x42,2,clock_ms);
    assert(service_bms_gateway(&io) && writes==4 && panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_DISABLED);
    /* Replug during a read: do not queue OFF using the old decision. */
    clock_ms+=30000;panel_store(&s_live,0x42,2,clock_ms);
    reconnect_on_read=true;wire_protocol=4;
    assert(service_bms_gateway(&io) && writes==4);
    assert(service_bms_gateway(&io) && writes==4 && panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_READY);
    panel_bus_bms_gateway_uncertain();
    assert(panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_IDLE);
    assert(!service_bms_gateway(&io) && writes==4);
    panel_bus_bms_gateway_sample(false,0);
    assert(service_bms_gateway(&io) && writes==5 && last_target==0);
    panel_bus_bms_gateway_uncertain(); /* another miss cannot undo absence */
    assert(!gateway_write_obsolete(5,0));
    panel_bus_bms_gateway_sample(true,clock_ms);
    assert(gateway_write_obsolete(5,0) && !gateway_write_obsolete(123,0));
    assert(service_bms_gateway(&io) && writes==5);
    panel_bus_bms_gateway_sample(false,0);wire_protocol=0;
    assert(service_bms_gateway(&io) && writes==5);
    panel_bus_bms_gateway_sample(true,clock_ms);
    assert(service_bms_gateway(&io) && writes==6 && last_target==4);
    panel_bus_bms_gateway_uncertain();
    assert(gateway_write_obsolete(6,4) && !service_bms_gateway(&io));
    /* A stalled BMS worker never reports a miss. The sample itself must expire. */
    clock_ms=UINT32_MAX-900U;
    new_context(PANEL_PROFILE_3KU);wire_protocol=0;
    panel_bus_bms_gateway_sample(true,clock_ms);
    clock_ms+=1999;panel_store(&s_live,0x42,2,clock_ms);
    assert(service_bms_gateway(&io) && writes==7 && last_target==4);
    assert(!gateway_write_obsolete(7,4));
    clock_ms++;
    assert(gateway_write_obsolete(7,4));
    assert(panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_IDLE);
    assert(!service_bms_gateway(&io) && writes==7);
    new_context(PANEL_PROFILE_3KU);
    assert(!service_bms_gateway(&io) && writes==7);
    panel_bus_bms_gateway_sample(true,clock_ms);
    assert(service_bms_gateway(&io) && writes==8 && last_target==4);
    panel_bus_bms_gateway_sample(true,clock_ms-2000U);
    assert(gateway_write_obsolete(8,4));
    assert(!service_bms_gateway(&io) && writes==8);
#ifdef PANEL_USB_UNIFIED_RELEASE
    const panel_profile_t models[]={PANEL_PROFILE_2KU,PANEL_PROFILE_3KU,PANEL_PROFILE_6KU,
        PANEL_PROFILE_6KU_PARALLEL,PANEL_PROFILE_12KU,PANEL_PROFILE_5KU,PANEL_PROFILE_4KL};
    const uint16_t ids[]={0x60,0x50,0x10,0x11,0x40,0x20,0x70};
    for(unsigned i=0;i<sizeof(models)/sizeof(*models);i++){
        new_context(models[i]);wire_protocol=0;port_active=true;
        if(i>=5){
            s_live.config.profile_override=PANEL_PROFILE_UNKNOWN;
            assert(!panel_observe_identity(&s_live,1,ids[i],clock_ms));
            assert(!panel_bms_profile(&s_live) && !panel_setting_allowed(&s_live,0x411e,4));
            assert(panel_observe_identity(&s_live,1,ids[i],clock_ms));
            assert(panel_bms_profile(&s_live)==models[i] && panel_effective_profile(&s_live)==PANEL_PROFILE_UNKNOWN);
            assert(panel_setting_access(&s_live,0x411e)==PANEL_ACCESS_EDITABLE);
            assert(panel_setting_allowed(&s_live,0x411f,0xfff1) && !panel_setting_allowed(&s_live,0x4107,4));
            assert(!panel_setting_allowed(&s_live,0x4123,1));
        }
        s_live.detected_profile=models[i];
        panel_store(&s_live,0x38,1,clock_ms);panel_store(&s_live,0x39,ids[i],clock_ms);
        panel_bus_bms_gateway_sample(true,clock_ms);
        unsigned base=writes;
        unsigned factor=i==0?1:(i==1 || i>=5)?2:4;
        battery.voltage_10mv=1300*factor;battery.charge_max_decivolt=144*factor;
        battery.discharge_min_decivolt=110*factor;
        if(i!=1){
            preference=PANEL_USB_AUTO;
            assert(!service_bms_gateway(&io) && writes==base);
            preference=PANEL_USB_COLLECTOR;
        }
        assert(service_bms_gateway(&io) && writes==base+1 && last_target==4);
        assert(!gateway_write_obsolete(writes,4));
        battery.valid_groups&=~BMS_LIMITS;
        assert(gateway_write_obsolete(writes,4));battery.valid_groups|=BMS_LIMITS;
        panel_invalidate(&s_live,0x39);assert(gateway_write_obsolete(writes,4));
        panel_store(&s_live,0x39,ids[i],clock_ms);
        panel_result_record(&s_live,writes,PANEL_WRITE_PROTOCOL_ACCEPTED,0);
        assert(!service_bms_gateway(&io) && panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_UNCONFIRMED);
        clock_ms+=10000;wire_protocol=4;
        panel_store(&s_live,0x38,1,clock_ms);panel_store(&s_live,0x39,ids[i],clock_ms);
        panel_store(&s_live,0x41,2,clock_ms);panel_store(&s_live,0x42,2,clock_ms);
        panel_bus_bms_gateway_sample(true,clock_ms);
        assert(service_bms_gateway(&io) && panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_READY);
        s_shared=s_live;
        assert(panel_bus_gateway_permitted(&battery));
        char wire[BMS_GATEWAY_MAX_REPLY];
        assert(bms_gateway_reply(2,0x63,&battery,0,wire)==36 && !memcmp(wire+21,"006400C8C0",10));
        battery.gateway_permits=0x40;
        assert(bms_gateway_reply(2,0x63,&battery,0,wire)==36 && !memcmp(wire+21,"000000C840",10));
        battery.gateway_permits=0xc0;battery.protection=1;
        assert(bms_gateway_reply(2,0x63,&battery,0,wire)==36 && !memcmp(wire+21,"0000000000",10));
        battery.protection=0;
        panel_invalidate(&s_shared,0x38);assert(!panel_bus_gateway_permitted(&battery));s_shared=s_live;
        battery.voltage_10mv=1300*(factor==1?4:1);
        assert(!panel_bus_gateway_permitted(&battery));
        battery.voltage_10mv=1300*factor;
        panel_store(&s_shared,0x41,1,clock_ms);assert(!panel_bus_gateway_permitted(&battery));
        panel_store(&s_shared,0x41,2,clock_ms);panel_store(&s_shared,0x42,7,clock_ms);
        assert(!panel_bus_gateway_permitted(&battery));
        s_shared=s_live;s_shared.detected_profile=PANEL_PROFILE_UNKNOWN;
        assert(!panel_bus_gateway_permitted(&battery));
        s_shared=s_live;panel_bus_bms_gateway_sample(false,0);
        assert(!panel_bus_gateway_permitted(&battery));
        assert(!service_bms_gateway(&io) && writes==base+1);
        panel_bus_bms_gateway_sample(true,clock_ms);wire_protocol=3;
        assert(service_bms_gateway(&io) && writes==base+1);
        assert(panel_bus_bms_gateway_state()==PANEL_BMS_GATEWAY_UNCONFIRMED);
    }
    puts("PASS managed gateway: 2KU 3KU 6KU 6KU parallel 12KU 5KU 4KL, serial, voltage class, loss, ACK and readback");
#endif
    puts("PASS gateway sample expiry: stalled poll, queued ON, clock wrap and recovery");
    puts("PASS automatic BMS protocol: confirmed presence/absence, running changes, independent readback and idempotency");
}
'''
cfile=root/'tmp/bms_gateway_configure.c';exe=cfile.with_suffix('.exe')
cfile.write_text(gateway_harness.replace('GATEWAY_SOURCE',gateway_source),encoding='utf-8')
shared=root.parent/'esp32_direct/main/direct'
subprocess.run([sys.argv[1],'-save-temps=obj','-std=c11','-Wall','-Wextra','-Werror','-DPANEL_BMS_GATEWAY_ENABLED=1',
 '-I'+str(root/'main'),'-I'+str(root/'full'),'-I'+str(shared),
 str(cfile),str(root/'main/panel_catalog.c'),str(root/'main/panel_model.c'),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True)

managed=source[source.index('static bool gateway_pack_matches('):source.index('enum { GATEWAY_BMS_UNKNOWN,')]
cfile.write_text(gateway_harness.replace('GATEWAY_SOURCE',managed+gateway_source),encoding='utf-8')
subprocess.run([sys.argv[1],'-save-temps=obj','-std=c11','-Wall','-Wextra','-Werror','-DPANEL_BMS_GATEWAY_ENABLED=1',
 '-DPANEL_USB_UNIFIED_RELEASE=1','-I'+str(root/'main'),'-I'+str(root/'full'),'-I'+str(shared),
 str(root/'full/bms_gateway_codec.c'),str(root/'main/panel_modbus.c'),
 str(cfile),str(root/'main/panel_catalog.c'),str(root/'main/panel_model.c'),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True)

# Execute the real completion handler and the main-loop handoff without NVS on UART0.
sleep_source=source[source.index('#ifdef PANEL_FULL_DIRECT\n/* Transfer a confirmed change'):
                    source.index('static bool s_config_uses_reserve;')]
sleep_harness=r'''
#include "panel_control.h"
#include <assert.h>
#include <stdio.h>
#include <stdarg.h>
static panel_snapshot_t s_live,s_shared;
static panel_control_t s_control;
static unsigned s_active_sequence,s_active_type=PANEL_CMD_WRITE;
static bool s_lock=true,held,s_reserved,s_commands;
enum {pdTRUE=1,portMAX_DELAY=100};
static bool xSemaphoreTake(bool lock,int wait){assert(lock && !held && (wait==100 || !wait));return held=true;}
static void xSemaphoreGive(bool lock){assert(lock && held);held=false;}
static int uxQueueMessagesWaiting(bool q){assert(held);return q;}
static void publish_locked(const panel_snapshot_t *s){assert(held && !s_reserved);s_shared=*s;}
static void mock_log(const char *fmt,...){(void)fmt;}
#define ESP_LOGI(tag,...) mock_log(__VA_ARGS__)
SLEEP_SOURCE
static void write_setting(unsigned reg,unsigned value,unsigned state,bool read,unsigned actual){
 s_live.write_address=reg;s_live.write_value=value;s_live.write_state=state;
 s_control.readback_valid=read;s_control.readback_value=actual;++s_active_sequence;complete();
}
int main(void){
 bool enabled=false;
 write_setting(0x4125,1,PANEL_WRITE_PROTOCOL_ACCEPTED,false,0);assert(!panel_bus_take_sleep_change(&enabled));
 write_setting(0x4125,1,PANEL_WRITE_UNCERTAIN,true,1);assert(!panel_bus_take_sleep_change(&enabled));
 write_setting(0x4125,1,PANEL_WRITE_CONFIRMED,true,0);assert(!panel_bus_take_sleep_change(&enabled));
 write_setting(0x4130,1,PANEL_WRITE_CONFIRMED,true,1);assert(!panel_bus_take_sleep_change(&enabled));
 write_setting(0x4125,1,PANEL_WRITE_CONFIRMED,true,1);assert(panel_bus_take_sleep_change(&enabled) && enabled);
 assert(!panel_bus_take_sleep_change(&enabled));
 write_setting(0x4125,0,PANEL_WRITE_CONFIRMED,true,0);assert(panel_bus_take_sleep_change(&enabled) && !enabled);
 write_setting(0x4125,1,PANEL_WRITE_CONFIRMED,true,1);s_shared.context_generation++;
 assert(!panel_bus_take_sleep_change(&enabled) && !held);
 puts("PASS linked sleep: confirmed 0x4125 only, deduplicated, mismatch and context guard");
}
'''
cfile=root/'tmp/sleep_handoff.c';exe=cfile.with_suffix('.exe')
cfile.write_text(sleep_harness.replace('SLEEP_SOURCE',sleep_source),encoding='utf-8')
subprocess.run([sys.argv[1],'-std=c11','-Wall','-Wextra','-Werror','-DPANEL_FULL_DIRECT=1','-I'+str(root/'main'),
 str(cfile),str(root/'main/panel_model.c'),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True)
