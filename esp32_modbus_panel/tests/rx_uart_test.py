from pathlib import Path
import subprocess,sys
src=Path("main/panel_bus.c").read_text(encoding="utf8")
assert "status_rx" in src, "No status RX sample in the published UART diagnostics"
pre=r"""
#include "panel_control.h"
#include "panel_rx_trace.h"
static panel_rx_sample_t s_status_sample;
#define xSemaphoreTake(a,b) ((void)0)
#define xSemaphoreGive(a) ((void)0)
#include "panel_modbus.h"
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include <assert.h>
#define UART_NUM_0 0
#define ESP_OK 0
#define PANEL_3KU_READ_PERIOD_MS 120
#define pdMS_TO_TICKS(x) (x)
#define poll_uart_events() ((void)0)
#define uart_flush_input(x) ((void)0)
#define uart_write_bytes(x,p,n) (tx_fail?-1:(int)(n))
#define uart_wait_tx_done(x,n) 0
#define recover_read_link(x) ((void)0)
static panel_snapshot_t s_live;
static unsigned s_last_end,s_last_request_start,s_read_at,s_timeout=350,now;
static bool s_have_request,s_have_read,tx_fail;
static unsigned char s_target=1,rx[64];
static unsigned rx_count;
static atomic_uint s_tick;
static exchange_trace_t s_rx,s_failed_rx;
static unsigned uptime(void *unused){return now;}
static void sleep_ms(void *unused,unsigned n){now+=n;}
static int uart_read_bytes(int u,uint8_t *buf,unsigned len,int t){
 now+=t;unsigned n=rx_count;memcpy(buf,rx,n);rx_count=0;return n;
}
"""
body=src[src.index("static panel_io_result_t exchange("):src.index("/* UART0 owner only. A valid exception")]
body+=src[src.index("static panel_io_result_t read_regs("):src.index("static panel_io_result_t write_reg(")]
post=r"""
static void feed(int a,int n){
 memset(rx,0,sizeof(rx));rx[0]=a;rx[1]=3;rx[2]=n*2;rx[6]=2;
 unsigned crc=panel_mb_crc(rx,n*2+3);rx[n*2+3]=crc;rx[n*2+4]=crc>>8;rx_count=n*2+5;
}
int main(void){
 uint16_t out[32]={0};uint8_t ex=0;panel_uart_diagnostics_t *d=&s_live.uart_diagnostics;
 s_live.config=(panel_config_t){.address=1,.baud=9600,.profile_override=PANEL_PROFILE_6KU_PARALLEL};
 feed(2,4);assert(read_regs(NULL,0x41,4,out,&ex)==PANEL_IO_ERROR);
 assert(s_status_sample.status_rx.valid && s_status_sample.status_rx.head[0]==2 && s_status_sample.status_rx.bytes==13 && !strcmp(s_status_sample.status_rx.result,"UNMATCHED_RX"));
 assert(s_status_sample.status_rx.reply_id==2);
 assert(s_live.polls==1&&s_live.errors==1&&!d->crc&&!d->no_rx&&!d->exception&&s_status_sample.unmatched==1);
 feed(1,4);assert(read_regs(NULL,0x46,4,out,&ex)==PANEL_IO_OK);assert(s_status_sample.status_rx.head[0]==2);
 s_live.scanning=true;read_regs(NULL,0x42,1,out,&ex);s_live.scanning=false;
 assert(s_status_sample.status_rx.head[0]==2);
 tx_fail=true;read_regs(NULL,0x41,4,out,&ex);tx_fail=false;
 assert(s_status_sample.tx_error==1&&!strcmp(s_status_sample.status_rx.result,"TX_ERROR")&&!s_status_sample.status_rx.bytes);
 read_regs(NULL,0x41,4,out,&ex);assert(!strcmp(s_status_sample.status_rx.result,"NO_RX")&&!s_status_sample.status_rx.head_length);
 assert(s_status_sample.silent==1);
 read_regs(NULL,0x41,4,out,&ex);assert(s_status_sample.silent==2);
 feed(1,4);rx[12]^=1;read_regs(NULL,0x41,4,out,&ex);assert(!strcmp(s_status_sample.status_rx.result,"CRC_ERROR") && !s_status_sample.status_rx.reply_id);
 feed(1,4);assert(read_regs(NULL,0x41,4,out,&ex)==PANEL_IO_OK && out[1]==2);
 assert(s_status_sample.status_rx.reply_id==1 && !s_status_sample.silent);
 assert(s_status_sample.have_ok && s_status_sample.ok_ms==s_status_sample.status_rx.at_ms);
 unsigned last=s_status_sample.ok_ms;

 assert(!strcmp(s_status_sample.status_rx.result,"MATCHED")&&s_status_sample.status_rx.head_length==13);
 read_regs(NULL,0x41,4,out,&ex);assert(s_status_sample.silent==1 && s_status_sample.ok_ms==last);
 memset(rx,0xaa,64);rx_count=64;read_regs(NULL,0x41,4,out,&ex);
 assert(s_status_sample.status_rx.bytes==64&&s_status_sample.status_rx.head_length==24&&s_status_sample.unmatched==2);
 s_live.context_generation++;
 feed(1,4);read_regs(NULL,0x41,4,out,&ex);
 assert(s_status_sample.context==1&&!s_status_sample.unmatched&&!s_status_sample.tx_error);
 rx[0]=1;rx[1]=0x83;rx[2]=2;rx[3]=0xc0;rx[4]=0xf1;rx_count=5;
 assert(read_regs(NULL,0x41,4,out,&ex)==PANEL_IO_EXCEPTION && ex==2);
 assert(s_status_sample.status_rx.reply_id==1 && !s_status_sample.silent);
 assert(!strcmp(s_status_sample.status_rx.result,"EXCEPTION") && s_status_sample.status_rx.head_length==5);
 puts("PASS RX: 6KU wrong address, matching/failed status, alarm and scan isolation, TX failure, silence, CRC and 24-byte cap");
}
"""
p=Path("tmp/rx_uart_test.c");p.write_text(pre+body+post,encoding="utf8")
subprocess.run([sys.argv[1] if len(sys.argv)>1 else "gcc","-std=c11","-Imain",str(p),"main/panel_modbus.c","-o","tmp/rx_uart_test.exe"],check=True)
subprocess.run(["tmp/rx_uart_test.exe"],check=True)
