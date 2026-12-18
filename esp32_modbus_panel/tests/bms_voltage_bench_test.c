#include "bms_voltage_bench.h"
#include "bms_bench_rx.h"
#include "panel_usb_mode.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void check_wire(const char *wire,size_t n)
{
    unsigned sum=0,check;
    assert(n>=18 && wire[0]=='~' && wire[n-1]=='\r');
    for(size_t i=1;i<n-5;i++)sum+=(unsigned char)wire[i];
    assert(sscanf(wire+n-5,"%4x",&check)==1 && ((sum+check)&65535U)==0);
}

static void simulate(panel_profile_t model,uint16_t bus,uint8_t addr)
{
    const uint32_t start=UINT32_MAX-200;
    panel_snapshot_t s={.now_ms=start,.config.profile_override=model,.context_generation=33};
    assert(panel_store(&s,0x80,bus,start));
    direct_bms_measurement_t input={.voltage_10mv=5280,.current_10ma=-120,.soc_percent=64,
        .soh_percent=97,.valid_groups=BMS_PACK|BMS_ALARMS|BMS_LIMITS,.gateway_permits=0xc0,
        .gateway_charge=300,.gateway_discharge=400,.charge_max_decivolt=576,.discharge_min_decivolt=440,
        .gateway_alarm_words=true,.warning=0x1000,.protection=0x4000};
    bench_check_t why={0};
    assert(bench_voltage_target(&s,&input,20,&why)==bus && why.reason==BENCH_READY);
    /* A partial snapshot and non-standby telemetry must both work. */
    panel_snapshot_t bad=s;
    panel_invalidate(&bad,0x80);
    assert(!bench_voltage_target(&bad,&input,20,&why) && why.reg==0x80 && !why.present);
    panel_store(&bad,0x80,528,start);
    assert(!bench_voltage_target(&bad,&input,20,&why) && why.present && why.raw==528 && !why.stale);
    s.now_ms+=4601;assert(!bench_voltage_target(&s,&input,20,&why) && why.stale);s.now_ms=start;
    panel_store(&s,0x42,5,start);
    panel_store(&s,0x48,0x40,start);
    s.command_busy=true;
    assert(bench_voltage_target(&s,&input,20,&why)==bus);
    s.command_busy=false;
    input.voltage_10mv=2640;
    assert(!bench_voltage_target(&s,&input,20,&why) && why.reason==BENCH_PACK);
    input.voltage_10mv=5280;
    s.detected_profile=PANEL_PROFILE_6KU;assert(!bench_voltage_target(&s,&input,20,&why));s.detected_profile=0;
    assert(!bench_voltage_target(&s,&input,2000,&why));
    bench_voltage_t lease={0};
    direct_bms_measurement_t tmp=input;
    assert(!bench_voltage_apply(lease,33,start,0x61,&tmp,10));
    assert(bench_voltage_update(&lease,true,bus,33,start)==120);
    assert(!bench_voltage_apply(lease,33,start+400,0x61,&tmp,10));
    assert(!bench_voltage_apply(lease,34,start,0x61,&tmp,10));
    assert(!bench_voltage_apply(lease,33,start,0x61,&tmp,2000));
    assert(!bench_voltage_apply(lease,33,start,0x63,&tmp,10));
    assert(!bench_voltage_apply(lease,33,start,0x62,&tmp,10));
    assert(bench_voltage_apply(lease,33,start+250,0x61,&tmp,10));
    assert(input.voltage_10mv==5280 && tmp.voltage_10mv==bus*10U);
    char real[117]={0},sim[117]={0},limit[117]={0},alarm[117]={0};
    assert(bms_gateway_reply(addr,0x61,&input,10,real)==116);
    assert(bms_gateway_reply(addr,0x61,&tmp,10,sim)==116);
    assert(!memcmp(real+13,"CE40",4) && !memcmp(sim+13,bus==132?"3390":"6720",4));
    assert(!memcmp(real,sim,13) && !memcmp(real+17,sim+17,94));
    check_wire(real,116);check_wire(sim,116);
    assert(bms_gateway_reply(addr,0x63,&input,10,limit)==36);
    assert(!memcmp(limit+13,"FFFFFFFF0000000000",18));check_wire(limit,36);
    assert(bms_gateway_reply(addr,0x62,&input,10,alarm)==26);
    assert(!memcmp(alarm+13,"10004000",8));check_wire(alarm,26);
    input.valid_groups=BMS_PACK;
    assert(bms_gateway_reply(addr,0x62,&input,10,alarm)==18 && !memcmp(alarm+7,"91",2));
    assert(bms_gateway_reply(addr,0x61,&input,2000,alarm)==18 && !memcmp(alarm+7,"91",2));
    for(uint32_t t=250;t<120000;t+=250)assert(bench_voltage_update(&lease,true,bus,33,start+t));
    assert(!bench_voltage_apply(lease,33,start+120000,0x61,&tmp,10));
    assert(!bench_voltage_update(&lease,true,bus,33,start+120000));
    assert(bench_voltage_update(&lease,true,bus,33,1));
    assert(!bench_voltage_update(&lease,true,bus,34,2));
    assert(bench_voltage_update(&lease,true,bus,34,3));
    assert(!bench_voltage_update(&lease,false,bus,34,4));
    assert(!bench_voltage_apply(lease,34,5,0x61,&tmp,10));
    printf("PASS bench %02X: input 52.8 V -> %u.%u V; 61 checksum, 62 unchanged, 63 stop, expiry and stale gates\n",addr,bus/10,bus%10);
}
static unsigned sent_lines,fail_at;
static bool check_dump(const char *line)
{
    if(sent_lines==fail_at)return false;
    if(!sent_lines)assert(!strcmp(line,"\r\nBEGIN BMS RX total=203 kept=192 overwritten=11\r\n"));
    else if(sent_lines==193)assert(!strcmp(line,"END BMS RX\r\n"));
    else{
        unsigned n,ms;
        assert(sscanf(line,"RX #%u ms=%u",&n,&ms)==2 && n==11+sent_lines && n==ms);
    }
    sent_lines++;
    return true;
}
static void capture_test(void)
{
    bench_rx_ring_t ring={0};
    bench_rx_view_t page={0};
    bench_rx_page(&ring,0,&page);
    assert(!page.first && !page.last);
    panel_gateway_rx_trace_t t={.length=20,.symbols=56,.result=PANEL_GATEWAY_RX_UNMATCHED,
        };memcpy(t.bytes,"~20154661E00213FD2C\r",20);
    uint8_t adr;
    assert(!bms_gateway_command((char *)t.bytes,t.length,&adr));
    bench_rx_add(&ring,&t,123);
    bench_rx_page(&ring,0,&page);
    assert(page.rows[0].tag=='-' && page.first==1 && page.last==1);
    char line[192];
    bench_rx_line(line,1,&page.rows[0]);
    assert(!strcmp(line,"RX #1 ms=123 tag=- rmt=56 len=20 HEX=7E3230313534363631453030323133464432430D ASCII=~20154661E00213FD2C.\r\n"));
    t.bytes[18]='D';assert(bench_rx_tag(&t)=='!');
    t.bytes[19]='X';assert(bench_rx_tag(&t)=='?');
    t.result=PANEL_GATEWAY_RX_UART_ERROR;t.length=3;t.bytes[1]=0;t.bytes[2]=255;
    bench_rx_add(&ring,&t,124);
    bench_rx_line(line,2,ring.frames+1);
    assert(strstr(line,"tag=U") && strstr(line,"HEX=7E00FF ASCII=~.."));
    t.result=PANEL_GATEWAY_RX_FULL;t.length=0;
    assert(bench_rx_tag(&t)=='F');
    for(unsigned k=3;k<=203;k++)bench_rx_add(&ring,&t,k);
    bench_rx_page(&ring,0,&page);
    assert(page.first==196 && page.last==203 && page.rows[7].ms==203);
    bench_rx_page(&ring,1,&page);
    assert(page.first==12 && page.last==19 && page.rows[0].ms==12);
    bench_rx_page(&ring,120,&page);
    assert(page.first==113 && page.last==120 && page.rows[7].ms==120);
    fail_at=32;assert(!bench_rx_emit(&ring,check_dump) && sent_lines==32);
    sent_lines=0;fail_at=999;assert(bench_rx_emit(&ring,check_dump) && sent_lines==194);
    puts("PASS RX ring, wrap, unsupported valid poll, checksum, UART fragment, exact HEX");
}

int main(void)
{
    capture_test();
    simulate(PANEL_PROFILE_2KU,132,0x12);
    simulate(PANEL_PROFILE_3KU,264,0x12);
    simulate(PANEL_PROFILE_3KU,264,0x15);
    return 0;
}
