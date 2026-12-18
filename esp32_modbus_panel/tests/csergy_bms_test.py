"""Drive the production CSERGY UART exchange and preference with host stubs."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
source = (root / 'full/direct_poll.c').read_text(encoding='utf-8')
preference = source[source.index('panel_bms_protocol_t panel_bms_protocol_get'):source.index('static direct_dsp_status_t s_status')]
poll = source[source.index('#define CSERGY_BMS_ADDRESS'):source.index('\n#endif\n\nstatic uint32_t bms_query_interval')]
fixture = r'''
#include "panel_bms_protocol.h"
#include "panel_bms_summary.h"
#include "direct_protocol.h"
#include "panel_modbus.h"
#include "bms_gateway_codec.h"
#include "panel_usb_mode.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define ESP_OK 0
#define NVS_READONLY 0
#define NVS_READWRITE 1
#define BMS_PORT 1
#define pdMS_TO_TICKS(ms) (ms)
typedef int nvs_handle_t;
static uint8_t persisted, staged;
static bool has_saved, fail_commit, locked;
static unsigned commits;
static atomic_bool s_quiet, s_iap_busy, s_bms_started;
static atomic_uint s_bms_mode, s_bms_tick;
static atomic_uint s_bms_detection;
static atomic_uint s_bms_failed_mode=UINT32_MAX;
static uint32_t s_bms_last_ms, s_bms_identity_last_ms, s_bms_identity_generation;
static bool s_bms_identity_pending;
static uint8_t s_bms_identity_next, s_bms_identity[4];
static direct_bms_summary_t s_bms_summary;
static bool arm_poll_take_param(void){assert(!locked);locked=true;return true;}
static void arm_poll_give_param(void){assert(locked);locked=false;}
static int nvs_open(const char *name,int mode,nvs_handle_t *h){
    assert(!strcmp(name,"direct_ui"));*h=mode;return ESP_OK;
}
static int nvs_get_u8(nvs_handle_t h,const char *key,uint8_t *value){
    assert(h==NVS_READONLY && !strcmp(key,"bms_protocol"));
    if(!has_saved)return -1;
    *value=persisted;return ESP_OK;
}
static int nvs_set_u8(nvs_handle_t h,const char *key,uint8_t value){
    assert(h==NVS_READWRITE && locked && !strcmp(key,"bms_protocol"));
    staged=value;return ESP_OK;
}
static int nvs_commit(nvs_handle_t h){
    assert(h==NVS_READWRITE && locked);++commits;
    if(fail_commit)return -1;
    persisted=staged;has_saved=true;return ESP_OK;
}
static void nvs_close(nvs_handle_t h){(void)h;}

static uint32_t clock_ms;
static unsigned writes, rx_len, rx_at;
static bool corrupt_status, exception_cells, disabled_limits,jbd_mode,jbd_bad_cells;
static uint16_t jbd_current=1234,jbd_state=4,jbd_soc=87,jbd_alarm=32,jbd_protection=16;
static uint16_t jbd_demand[10]={564,401,440,600,0,0,1,1,287,2};
static bool jbd_miss=true;
static unsigned jbd_split, short_limits, short_run, jbd_delay, run_check, version_reads;
static unsigned jbd_window, window_reads, window_crc, window_run;
static bool jbd_h3;
static bool miss_wake;
static atomic_bool s_gateway_sample_valid;
static direct_bms_measurement_t s_bms;
static unsigned v4_case, model_reads;
static uint16_t status_words[]={652,975,7000,(uint16_t)-125,270,(uint16_t)-30,3420,3320,100,123};
static uint8_t rx[320];
static const char *module_info;
static bool corrupt_module;
static unsigned module_queries, module_rtn, reply_delay, pending_delay;
static bool only_echo;
static bool pylon_mode, pylon_corrupt, lose_alarm, only_pack;
static bool field_pack, cut_reply, lf_reply;
static const char *module_header;
static unsigned member_reads, member_run;
static unsigned cell_probes;
static panel_usb_mode_t preference=PANEL_USB_NATIVE;
panel_usb_mode_t panel_usb_mode_preference(void){return preference;}
static uint8_t pylon_group='1';
static unsigned pylon_probes, pylon_groups;
static unsigned pylon_flags=0xb0;
static uint16_t charge_word=401,discharge_word=600;
static uint32_t now_ms(void){return clock_ms;}
static void vTaskDelay(unsigned ticks){clock_ms+=ticks;}
static void uart_flush_input(int port){assert(port==BMS_PORT);rx_at=rx_len=pending_delay=0;}
static int uart_write_bytes(int port,const uint8_t *bytes,size_t length){
    if(jbd_mode && bytes[0]==0xdd){
        assert(length==7 && !memcmp(bytes,"\xdd\xa5\x05\0\xff\xfb\x77",7));
        if(!v4_case)return (int)length;
        ++model_reads;
        memcpy(rx,bytes,7);
        memcpy(rx+7,"\xdd\x05\0\x0a" "0123456789" "\xfd\xe9\x77",17);
        if(v4_case==2)rx[22]^=1;
        if(v4_case==3)rx[8]=4;
        if(v4_case==4)rx[10]=255;
        rx_len=v4_case==5?23:24;
        return (int)length;
    }
    if(pylon_mode && bytes[0]!='~'){
        assert(length==8 && bytes[0]==0x10 && bytes[1]==4 && panel_mb_crc(bytes,length)==0);
        if(bytes[3]==0)cell_probes++;
        return (int)length;
    }
    if(pylon_mode && bytes[0]=='~'){
        assert(port==BMS_PORT);
        if(length==20){
            assert(!memcmp(bytes,"~20024642E00202FD33\r",20) ||
                   !memcmp(bytes,"~20024642E00201FD34\r",20) ||
                   !memcmp(bytes,"~20124642E00201FD33\r",20) ||
                   !memcmp(bytes,"~20724642E00201FD2D\r",20) ||
                   !memcmp(bytes,"~20124642E00212FD31\r",20) ||
                   !memcmp(bytes,"~20724642E00272FD25\r",20));
            assert(bytes[3]==pylon_group);
            ++module_queries;
            if(!module_info)return (int)length;
            memcpy(rx,bytes,length);
            if(only_echo){rx_len=length;return (int)length;}
            unsigned chars=(unsigned)strlen(module_info);
            unsigned lchk=(0U-(chars&15)-(chars>>4))&15;
            char *r=(char *)rx+length;
            int end=sprintf(r,"~20%c246%02X%X%03X%s",pylon_group,module_rtn,lchk,chars,module_info);
            if(module_header)memcpy(r+1,module_header,6);
            uint16_t sum=0;
            for(int i=1;i<end;i++)sum-=r[i];
            sprintf(r+end,"%04X\r",sum);
            rx_len=(unsigned)length+end+5;
            if(corrupt_module)rx[rx_len-2]^=1;
            if(cut_reply)rx_len--;
            if(lf_reply)rx[rx_len-1]='\n';
            return (int)length;
        }
        assert(length==18);
        const bool analog=bytes[8]=='1';
        const bool limits=bytes[8]=='3';
        assert(bytes[3]>='0' && bytes[3]<='7' && bytes[4]=='2');
        if(analog){
            pylon_probes++;
            pylon_groups|=1U<<(bytes[3]-'0');
        }
        if(bytes[3]!=pylon_group){assert(analog);return (int)length;}
        if(pylon_group=='0')
            assert(!memcmp(bytes,analog?"~200246610000FDAB\r":limits?"~200246630000FDA9\r":"~200246620000FDAA\r",length));
        else if(pylon_group=='1')
            assert(!memcmp(bytes,analog?"~201246610000FDAA\r":limits?"~201246630000FDA8\r":"~201246620000FDA9\r",length));
        if(!analog)pending_delay=reply_delay;
        if(lose_alarm && !analog && !limits)return (int)length;
        const char *response=analog?"~2012460080622E5361A86209D40B7462610DB800340CBB00140BAA0BB700350B9D00150BAA0BB800360B9C00160BAA0BB600370B9E0017E862\r":limits?"~20124600D012DCD35DC009C407E4B0F97E\r":"~20124600800800000000FC21\r";
        memcpy(rx,bytes,length);
        rx_len=(unsigned)(length+strlen(response));
        memcpy(rx+length,response,strlen(response));
        if(limits || pylon_group!='1' || field_pack){
            static const char hex[]="0123456789ABCDEF";
            uint8_t *r=rx+length;
            r[3]=pylon_group;
            if(field_pack && analog){
                memcpy(r+13,"CDD200001D",10);
                memcpy(r+35,"0CE000020CDA0002",16);
            }
            if(limits){r[29]=hex[pylon_flags>>4];r[30]=hex[pylon_flags&15];}
            const unsigned end=(unsigned)strlen(response)-5;
            uint16_t sum=0;
            for(unsigned i=1;i<end;i++)sum-=r[i];
            for(unsigned i=0;i<4;i++)r[end+i]=hex[(sum>>(12-4*i))&15];
        }
        if(pylon_corrupt)rx[rx_len-2]^=1;
        return (int)length;
    }
    assert(port==BMS_PORT && length==8 && (bytes[0]==0x10 || (jbd_mode && bytes[0]==0x11)) && (bytes[1]==4 || bytes[1]==3) && panel_mb_crc(bytes,length)==0);
    assert(bytes[4]==0);
    uint16_t words[58]={0};
    unsigned count=bytes[5];
    bool status=bytes[2]==0x10 && bytes[3]==0;
    bool alarms=bytes[2]==0x10 && bytes[3]==0x20;
    bool limits=bytes[2]==0x12 && bytes[3]==0 && bytes[1]==3;
    if(only_pack && !status)return (int)length;
    if(alarms && lose_alarm)return (int)length;
    if(jbd_mode && count!=21)pending_delay=jbd_delay;
    if(miss_wake){
        assert(!memcmp(bytes,"\x10\x04\x10\x28\x00\x01\xb6\x43",8));
        miss_wake=false;
        return (int)length;
    }
    if(jbd_mode && (count==58 || count==27)){
        assert(bytes[0]==0x10 && bytes[1]==4 && bytes[2]==0x10 && bytes[3]==(count==58?0:0x1f));
        ++window_reads;
        if(jbd_window!=count)return (int)length;
        if(count==58){
            words[0]=5269;words[1]=jbd_current;words[2]=29;words[3]=100;
            words[9]=666;words[11]=660;words[14]=jbd_state;
            words[17]=jbd_protection;words[19]=jbd_alarm;
        }
        uint16_t *d=words+count-27;
        memcpy(d,jbd_demand,sizeof(jbd_demand));d[9]=window_run;
        d[10]=16;
        memcpy(d+11,(uint16_t[]){3291,3296,3292,3292,3294,3289,3292,3291,
            3296,3293,3294,3296,3292,3293,3295,3294},32);
        if(jbd_bad_cells)d[26]=0xffff;
    }else if(bytes[0]==0x11){
        assert(bytes[1]==4 && bytes[2]==0x10 && bytes[3]==0x28 && count==1);
        member_reads++;words[0]=member_run;
    }else if(jbd_mode && status){
        assert(count==21);
        words[0]=5290;words[1]=jbd_current;words[2]=jbd_soc;words[3]=98;
        words[14]=jbd_state;words[17]=jbd_protection;words[19]=jbd_alarm;
        if(!jbd_miss){words[9]=755;words[11]=470;}
    }else if(jbd_mode && bytes[3]==0x1f){
        assert(bytes[1]==4 && bytes[2]==0x10 && (count==10 || count==4));
        if(count==4)short_limits++;
        if(jbd_miss || (jbd_split==1 && count==10))return (int)length;
        memcpy(words,jbd_demand,2*count);
    }else if(jbd_h3 && (bytes[3]==0x50 || bytes[3]==0x51)){
        assert(bytes[1]==4 && bytes[2]==0x10 && count==(bytes[3]==0x50?6:5));
        memcpy(words+count-5,(uint16_t[]){3,0x0a,2,0,0x24},10);
    }else if(jbd_mode && bytes[3]==0x50){
        assert(bytes[1]==4 && bytes[2]==0x10 && count==6);
        if(v4_case)return (int)length;
        ++version_reads;
        words[0]=0xbeef;words[1]=0x203;words[2]=2;words[3]=5;words[4]=8;words[5]=0x14;
    }else if(jbd_mode && bytes[3]==0x51){
        assert(bytes[1]==4 && bytes[2]==0x10 && count==5);
        if(v4_case)return (int)length;
        if(++version_reads==2)return (int)length;
        words[0]=0x103;words[1]=1;words[2]=4;words[3]=8;words[4]=0x14;
    }else if(jbd_mode && bytes[3]==0x28){
        assert(bytes[1]==4 && bytes[2]==0x10 && count==1);
        short_run++;
        if(jbd_split==3)return (int)length;
        words[0]=run_check?run_check:jbd_demand[9];
    }else if(jbd_mode){
        assert(bytes[2]==0x10 && bytes[3]==0x29 && count==17);
        words[0]=16;words[1]=3300;words[2]=jbd_bad_cells?0xffff:3310;
        for(unsigned j=3;j<=16;j++)words[j]=j<=13?3306:3308;
    }else if(limits){
        assert(count==5);words[0]=!disabled_limits;words[1]=charge_word;words[2]=discharge_word;words[3]=576;words[4]=440;
    }else if(status){
        assert(bytes[2]==0x10 && bytes[3]==0 && count==12);
        memcpy(words,status_words,sizeof(status_words));
    }else if(alarms){
        assert(bytes[2]==0x10 && bytes[3]==0x20 && count==4);
        words[1]=1; /* Balancing alone must not raise an alarm. */
    }else{
        assert(bytes[2]==0x11 && bytes[3]==0 && count==32);
        words[0]=3300;words[1]=UINT16_MAX;words[2]=0x7fff;words[3]=0x8000;
        words[4]=8192;words[5]=8191;words[31]=3400;
    }
    memcpy(rx,bytes,8); /* Local echo precedes the split response. */
    uint8_t *response=rx+8;
    response[0]=bytes[0];response[1]=bytes[1];response[2]=(uint8_t)(count*2);
    unsigned payload=3+count*2;
    for(unsigned i=0;i<count;i++){
        response[3+i*2]=(uint8_t)(words[i]>>8);response[4+i*2]=(uint8_t)words[i];
    }
    if(jbd_mode && jbd_split>=2 && (count==10 || (count==4 && jbd_split==4))){
        response[1]=0x84;response[2]=2;payload=3;
    }
    if(!status && !alarms && !limits && exception_cells){response[1]=0x84;response[2]=2;payload=3;}
    uint16_t crc=panel_mb_crc(response,payload);
    response[payload]=(uint8_t)crc;response[payload+1]=(uint8_t)(crc>>8);
    if(status && corrupt_status)response[payload]^=1;
    if(window_crc && (count==58 || count==27))response[payload]^=1;
    if(jbd_mode && jbd_split==5 && count==1)response[payload]^=1;
    rx_len=8+payload+2;++writes;return (int)length;
}
static int uart_read_bytes(int port,uint8_t *out,size_t capacity,unsigned wait){
    assert(port==BMS_PORT && capacity>=7);
    if(pending_delay>=wait && wait){pending_delay-=wait;clock_ms+=wait;return 0;}
    clock_ms+=pending_delay;pending_delay=0;
    unsigned count=rx_len-rx_at;
    if(count>7)count=7;
    memcpy(out,rx+rx_at,count);rx_at+=count;clock_ms+=count?1:wait;
    return (int)count;
}
'''
checks = r'''
static void check_cloud(panel_bms_protocol_t protocol,const direct_bms_measurement_t *sample){
    direct_bms_summary_t summary={0};
    panel_bms_encode(&summary,protocol,sample,123456);
    assert(summary.layout==1 && summary.acquired && summary.received_ms==123456);
    assert(summary.bytes[0]==protocol && (summary.bytes[1]&15)==sample->valid_groups);
    assert(!memcmp(summary.bytes+36,sample->cell_mv,64));
    char name[64];sprintf(name,"tmp/panel-bms-%u%s.json",protocol,
        protocol==PANEL_BMS_PYLON && (sample->valid_groups&BMS_CELLS) ? "-cells" : "");
    FILE *f=fopen(name,"wb");assert(f);
    fprintf(f,"{\"layout\":%u,\"age_ms\":300,\"bytes\":[",summary.layout);
    for(unsigned i=0;i<100;i++)fprintf(f,"%s%u",i?",":"",summary.bytes[i]);
    fprintf(f,"]}");assert(!fclose(f));
}
int main(void){
    bms_protocol_load();assert(panel_bms_protocol_get()==PANEL_BMS_BBJ);
    assert(!panel_bms_detect_start());
    atomic_store(&s_bms_started,true);
    assert(panel_bms_detect_start() && !panel_bms_detect_start());
    assert(!panel_bms_protocol_set(PANEL_BMS_CSERGY) && !commits);
    atomic_store(&s_bms_detection,PANEL_BMS_DETECT_MISSING);
    s_bms_last_ms=123;s_bms_summary.acquired=true;s_bms_identity_pending=true;
    atomic_store(&s_iap_busy,true);
    assert(!panel_bms_protocol_set(PANEL_BMS_CSERGY) && !commits);
    atomic_store(&s_iap_busy,false);
    fail_commit=true;
    assert(!panel_bms_protocol_set(PANEL_BMS_CSERGY) && s_bms_last_ms==123 && s_bms_summary.acquired);
    fail_commit=false;
    assert(panel_bms_protocol_set(PANEL_BMS_CSERGY) && persisted==PANEL_BMS_CSERGY);
    assert(!s_bms_last_ms && !s_bms_summary.acquired && !s_bms_identity_pending && s_bms_identity_generation==1);
    assert(panel_bms_protocol_set(PANEL_BMS_CSERGY) && commits==2);
    atomic_store(&s_bms_mode,0);bms_protocol_load();assert(panel_bms_protocol_get()==PANEL_BMS_CSERGY);
    unsigned mode=atomic_load(&s_bms_mode);
    atomic_store(&s_bms_failed_mode,mode);assert(panel_bms_probe_failed());
    direct_bms_measurement_t sample;
    assert(bms_csergy_poll(mode,&sample) && writes==4);
    assert(sample.soc_percent==652 && sample.soh_percent==975 && sample.percent_divisor==10);
    assert(sample.voltage_10mv==70000 && sample.current_10ma==1250);
    check_cloud(PANEL_BMS_CSERGY,&sample);
    assert(sample.cell_mv[0]==3300 && sample.cell_mv[1]==0 && sample.cell_mv[31]==3400);
    assert(!sample.cell_mv[2] && !sample.cell_mv[3] && !sample.cell_mv[4] && sample.cell_mv[5]==8191);
    assert(!sample.protection && !sample.warning);
    assert(sample.gateway_permits==0xc0 && sample.gateway_charge==401 && sample.gateway_discharge==600);
    assert(sample.charge_max_deciamp==401 && sample.charge_max_decivolt==576 && sample.discharge_min_decivolt==440);
    lose_alarm=true;
    assert(bms_csergy_poll(mode,&sample) && !(sample.valid_groups & BMS_ALARMS));
    assert((sample.valid_groups & (BMS_PACK|BMS_CELLS|BMS_LIMITS))==(BMS_PACK|BMS_CELLS|BMS_LIMITS));
    lose_alarm=false;writes=4;
    exception_cells=true;disabled_limits=true;
    assert(bms_csergy_poll(mode,&sample) && !sample.cell_mv[0] && !sample.charge_max_deciamp && writes==8);
    corrupt_status=true;
    assert(!bms_csergy_poll(mode,&sample) && writes==9);
    corrupt_status=false;
    const uint16_t invalid[][2]={{0,1001},{0,0x7fff},{1,1001},{1,0xffff},
        {2,0},{2,0x7fff},{2,0x8000},{2,0xffff},{3,0x7fff},{3,0x8000}};
    for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);i++){
        unsigned field=invalid[i][0];uint16_t old=status_words[field];
        direct_bms_measurement_t saved=sample;unsigned before=writes;
        status_words[field]=invalid[i][1];
        assert(!bms_csergy_poll(mode,&sample) && writes==before+1 && !memcmp(&sample,&saved,sizeof(sample)));
        status_words[field]=old;
    }
    exception_cells=false;status_words[3]=0xffff;
    assert(bms_csergy_poll(mode,&sample) && sample.current_10ma==10);
    status_words[3]=0;assert(bms_csergy_poll(mode,&sample) && sample.current_10ma==0);
    disabled_limits=false;status_words[2]=520;status_words[3]=125;
    char wire[BMS_GATEWAY_MAX_REPLY];
    assert(bms_csergy_poll(mode,&sample) && sample.current_10ma==-1250);
    assert(bms_gateway_reply(0x12,0x61,&sample,clock_ms-sample.pack_ms,wire)==116);
    assert(!memcmp(wire+17,"30D4",4));
    /* Age of the previous published pack just before the next publish.
     * Even back-to-back rounds must not make 61 stale on either poll format. */
    only_pack=true;
    clock_ms=UINT32_MAX-400;
    for(unsigned i=0;i<8;i++){
        const direct_bms_measurement_t previous=sample;
        assert(bms_csergy_poll(mode,&sample) && sample.valid_groups==BMS_PACK);
        const uint8_t addr=i%2?0x15:0x12;
        if(i){
            unsigned age=clock_ms-previous.pack_ms;
            fprintf(stderr,"pack-only %02X previous age at replacement %u ms\n",addr,age);
            assert(age<BMS_GATEWAY_FRESH_MS);
            assert(bms_gateway_reply(addr,0x61,&previous,age,wire)==116);
        }
        assert(bms_gateway_reply(addr,0x62,&sample,clock_ms-sample.pack_ms,wire)==18);
        assert(!memcmp(wire+7,"91",2));
        assert(bms_gateway_reply(addr,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
        assert(!memcmp(wire+21,"0000000000",10));
    }
    only_pack=false;
    assert(bms_csergy_poll(mode,&sample) && (sample.valid_groups&BMS_ALARMS));
    assert(bms_gateway_reply(0x12,0x61,&sample,clock_ms-sample.pack_ms,wire)==116);
    assert(!memcmp(wire+23,"007B007B",8)); /* measured cycle count */
    assert(!memcmp(wire+51,"FFFF0BB900120A8D0012",20)); /* mean unknown, +27/-3 C */
    status_words[2]=132;status_words[3]=0;status_words[4]=status_words[5]=0;
    status_words[9]=0;exception_cells=true;
    assert(bms_csergy_poll(mode,&sample) && !(sample.valid_groups&BMS_CELLS));
    assert(bms_gateway_reply(0x12,0x61,&sample,clock_ms-sample.pack_ms,wire)==116);
    assert(!memcmp(wire+13,"33900000",8) && !memcmp(wire+23,"00000000",8));
    assert(!memcmp(wire+35,"0D5C00120CF80012",16)); /* pack extrema, no invented cell array */
    assert(!memcmp(wire+51,"0AAB0AAB00120AAB0012",20));
    status_words[4]=0x7fff;status_words[6]=0xffff;status_words[9]=0xffff;
    assert(bms_csergy_poll(mode,&sample));
    assert(bms_gateway_reply(0x12,0x61,&sample,clock_ms-sample.pack_ms,wire)==116);
    assert(!memcmp(wire+23,"FFFFFFFF",8) && !memcmp(wire+35,"FFFFFFFFFFFFFFFF",16));
    assert(!memcmp(wire+51,"FFFFFFFFFFFFFFFFFFFF",20));
    status_words[2]=520;status_words[3]=125;exception_cells=false;
    assert(bms_csergy_poll(mode,&sample));
    assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
    assert(!memcmp(wire+13,"E100ABE001910258C0",18));
    charge_word=0;
    assert(bms_csergy_poll(mode,&sample) && sample.gateway_permits==0x40);
    assert(bms_gateway_reply(0x15,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
    assert(!memcmp(wire+21,"0000025840",10));
    discharge_word=0xffff;
    assert(bms_csergy_poll(mode,&sample) && !sample.gateway_permits);
    assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
    assert(!memcmp(wire+21,"0000000000",10));
    unsigned before_switch=writes;
    assert(panel_bms_protocol_set(PANEL_BMS_BBJ) && persisted==PANEL_BMS_BBJ);
    assert(!panel_bms_probe_failed());
    assert(!bms_csergy_poll(mode,&sample) && writes==before_switch);
    assert(panel_bms_protocol_set(PANEL_BMS_JBD_A14) && persisted==PANEL_BMS_JBD_A14);
    mode=atomic_load(&s_bms_mode);jbd_mode=true;
    assert(bms_jbd_a14_poll(mode,&sample));
    assert(sample.soc_percent==87 && sample.soh_percent==98 && sample.percent_divisor==1);
    assert(sample.voltage_10mv==5290 && sample.current_10ma==-1234);
    assert(sample.cell_mv[0]==3300 && sample.cell_mv[1]==3310);
    assert(sample.protection==16 && sample.warning==32 && !sample.charge_max_deciamp);
    assert(!(sample.valid_groups&BMS_LIMITS) && sample.gateway_cycles==UINT16_MAX);
    clock_ms+=5000U; /* A long gap clears the short-read preference. */
    jbd_miss=false;jbd_state=7;jbd_alarm=jbd_protection=0;
    assert(bms_jbd_a14_poll(mode,&sample) && sample.gateway_permits==0xc0);
    assert(sample.gateway_cycles==287 && sample.gateway_temp_dk[0][1]==2986 && sample.gateway_temp_dk[0][2]==2701);
    assert(sample.gateway_charge==401 && sample.gateway_discharge==600);
    assert(bms_gateway_reply(2,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
    assert(!memcmp(wire+21,"01910258C0",10));
    check_cloud(PANEL_BMS_JBD_A14,&sample);
    for(unsigned pct=0;pct<=100;pct++){
        jbd_soc=(uint16_t)pct;
        assert(bms_jbd_a14_poll(mode,&sample) && sample.soc_percent==pct);
        const uint8_t adr[]={0x02,0x12,0x15};
        for(unsigned id=0;id<3;id++){
            assert(bms_gateway_reply(adr[id],0x61,&sample,clock_ms-sample.pack_ms,wire)==116);
            assert(pylon_hex((const uint8_t *)wire+21,2)==(int)pct);
            assert(pylon_checksum((const uint8_t *)wire+1,110)==pylon_hex((const uint8_t *)wire+111,4));
            if(pct==29 && !id)printf("PASS JBD A14 SOC=29 -> Pylon 61 wire SOC=%.2s, 115 ASCII + CR: %.115s\n",wire+21,wire);
        }
    }
    jbd_soc=29;
    for(jbd_split=1;jbd_split<=5;jbd_split++){
        short_limits=short_run=0;
        assert(bms_jbd_a14_poll(mode,&sample));
        assert(short_limits==1 && short_run==(jbd_split!=4));
        assert(sample.gateway_cycles==UINT16_MAX && sample.soc_percent==29 && sample.jbd.state==7);
        assert(sample.jbd.block==(jbd_split==1?JBD_READ_TIMEOUT:2));
        assert(sample.jbd.limits==(jbd_split==4?2:JBD_READ_OK));
        assert(sample.jbd.status==(jbd_split==3?JBD_READ_TIMEOUT:jbd_split==4?0:jbd_split==5?JBD_READ_CRC:JBD_READ_OK));
        assert(clock_ms-sample.pack_ms<=720);
        assert(bms_gateway_reply(2,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
        if(jbd_split<=2){
            assert(sample.jbd.run==2 && sample.gateway_permits==0xc0 && !memcmp(wire+21,"01910258C0",10));
        }else{
            assert(!(sample.valid_groups&BMS_LIMITS) && !sample.gateway_permits && !memcmp(wire+21,"0000000000",10));
        }
    }
    jbd_split=2;jbd_demand[9]=3;
    assert(bms_jbd_a14_poll(mode,&sample) && !sample.gateway_permits && sample.jbd.run==3);
    jbd_demand[9]=2;jbd_state=1;
    assert(bms_jbd_a14_poll(mode,&sample) && sample.gateway_permits==0x40);
    jbd_state=7;jbd_protection=1;
    assert(bms_jbd_a14_poll(mode,&sample));
    assert(bms_gateway_reply(2,0x63,&sample,clock_ms-sample.pack_ms,wire)==36 && !memcmp(wire+21,"0000000000",10));
    jbd_split=0;short_limits=0;jbd_protection=0;jbd_demand[2]=0;
    assert(bms_jbd_a14_poll(mode,&sample) && sample.jbd.block==JBD_READ_OK && !short_limits);
    assert(!sample.gateway_permits && !(sample.valid_groups&BMS_LIMITS));
    jbd_demand[2]=440;
    puts("PASS A14 FC04 segmented fallback: timeout, EX02, CRC, missing run state, denial, no stale limits, 720 ms budget");
    /* A 500 ms timeout plus three 100 ms replies cannot fit in 720 ms.
     * The next sample must have a fresh budget for just the short reads. */
    jbd_delay=100;jbd_split=1;jbd_soc=29;
    assert(bms_jbd_a14_poll(mode,&sample) && !(sample.valid_groups&BMS_LIMITS));
    assert(sample.jbd.block==JBD_READ_TIMEOUT && !sample.gateway_permits);
    assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
    assert(!memcmp(wire+21,"0000000000",10));
    assert(bms_jbd_a14_poll(mode,&sample) && !sample.jbd.block);
    assert(sample.jbd.limits==JBD_READ_OK && sample.jbd.status==JBD_READ_OK);
    assert(sample.gateway_permits==0xc0 && sample.gateway_cycles==UINT16_MAX);
    assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
    assert(!memcmp(wire+21,"01910258C0",10) && clock_ms-sample.pack_ms<=720);
    jbd_demand[3]=0;
    assert(bms_jbd_a14_poll(mode,&sample) && !sample.jbd.block && sample.gateway_permits==0x80);
    jbd_demand[3]=600;jbd_split=3;
    assert(bms_jbd_a14_poll(mode,&sample) && !sample.jbd.block && !sample.gateway_permits);
    assert(!(sample.valid_groups&BMS_LIMITS) && !sample.jbd.run);
    jbd_split=0;jbd_delay=0;
    assert(bms_jbd_a14_poll(mode,&sample) && sample.jbd.block==JBD_READ_OK);
    puts("PASS JBD delayed FC04: fresh short-read budget, denial respected, failed status clears grants");
    /* Field capture: 10 OK, RUN 0, MOS 03, AL OK, 576/500 432/1000. */
    jbd_state=3;jbd_demand[0]=576;jbd_demand[1]=500;
    jbd_demand[2]=432;jbd_demand[3]=1000;jbd_demand[9]=0;
    for(run_check=0;run_check<=2;run_check+=2){
        assert(bms_jbd_a14_poll(mode,&sample) && sample.jbd.block==JBD_READ_OK);
        assert(sample.jbd.status==JBD_READ_OK && sample.jbd.run==0 && sample.jbd.run_check==run_check);
        assert(sample.gateway_permits==(run_check?0:0xc0));
        assert(!!(sample.valid_groups&BMS_LIMITS)==!run_check);
        assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
        assert(!memcmp(wire+21,run_check?"0000000000":"01F403E8C0",10));
    }
    run_check=0;
    jbd_split=2;
    assert(bms_jbd_a14_poll(mode,&sample) && sample.jbd.limits==JBD_READ_OK);
    assert(sample.jbd.status==JBD_READ_OK && !sample.jbd.run && sample.gateway_permits==0xc0);
    jbd_split=0;
    assert(!version_reads);
    panel_bms_request_jbd_version();
    assert(bms_jbd_a14_poll(mode,&sample) && sample.jbd.version_result==JBD_READ_OK);
    assert(sample.jbd.version[0]==0x103 && sample.jbd.version[4]==0x14 && sample.gateway_permits==0xc0);
    assert(bms_jbd_a14_poll(mode,&sample) && sample.jbd.version[4]==0x14 && version_reads==1);
    jbd_demand[9]=2;
    panel_bms_request_jbd_version();
    assert(bms_jbd_a14_poll(mode,&sample) && sample.jbd.version_result==JBD_READ_TIMEOUT);
    assert(!sample.jbd.version[4] && sample.gateway_permits==0xc0 && clock_ms-sample.pack_ms<=720);
    assert(clock_ms-sample.limits_ms>=500);
    panel_bms_request_jbd_version();
    assert(bms_jbd_a14_poll(mode,&sample) && sample.jbd.version_result==JBD_READ_OK);
    assert(sample.jbd.version[0]==0x203 && sample.jbd.version[4]==0x14);
    clock_ms+=5000;
    assert(bms_jbd_a14_poll(mode,&sample) && !sample.jbd.version_result);
    assert(bms_jbd_a14_poll(mode,&sample) && !sample.jbd.status && sample.gateway_permits==0xc0);
    assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
    assert(!memcmp(wire+21,"01F403E8C0",10));
    jbd_demand[0]=564;jbd_demand[1]=401;jbd_demand[2]=440;jbd_demand[3]=600;
    puts("PASS field RUN 0, MOS 03: stable 1028 grants, disagreement stops; new RUN 2 sample recovers");
    jbd_current=0x7fff;assert(!bms_jbd_a14_poll(mode,&sample));
    jbd_current=0x8000;assert(!bms_jbd_a14_poll(mode,&sample));jbd_current=1234;
    jbd_soc=0x8057;jbd_state=9;
    assert(bms_jbd_a14_poll(mode,&sample) && sample.gateway_permits==0x40 && sample.soc_percent==87 && sample.current_10ma==12340);
    jbd_state=0x83;
    assert(bms_jbd_a14_poll(mode,&sample) && sample.gateway_permits==0x40);
    jbd_state=2;
    assert(bms_jbd_a14_poll(mode,&sample) && sample.gateway_permits==0x80);
    jbd_state=3;jbd_demand[1]=0;jbd_demand[3]=0xffff;
    assert(bms_jbd_a14_poll(mode,&sample) && !sample.gateway_permits);
    jbd_demand[1]=401;jbd_demand[3]=600;jbd_demand[9]=3;
    assert(bms_jbd_a14_poll(mode,&sample) && !(sample.valid_groups&BMS_LIMITS));
    jbd_demand[9]=2;jbd_protection=1;
    assert(bms_jbd_a14_poll(mode,&sample));
    assert(bms_gateway_reply(2,0x63,&sample,clock_ms-sample.pack_ms,wire)==36 && !memcmp(wire+21,"0000000000",10));
    jbd_protection=0;jbd_miss=true;
    assert(bms_jbd_a14_poll(mode,&sample) && !sample.gateway_permits && !(sample.valid_groups&BMS_LIMITS));
    puts("PASS JBD A14 demand: FC04 101F, MOS, running state, full, current scale, protection, timeout and cycles");
    jbd_bad_cells=true;
    direct_bms_measurement_t last=sample;
    assert(!bms_jbd_a14_poll(mode,&sample) && !memcmp(&sample,&last,sizeof(sample)));
    puts("PASS JBD A14: verified FC04 blocks, pack SOC, charge direction, alarms, cells and invalid response");
    assert(panel_bms_protocol_set(PANEL_BMS_PYLON) && persisted==PANEL_BMS_PYLON);
    atomic_store(&s_bms_mode,0);bms_protocol_load();
    assert(panel_bms_protocol_get()==PANEL_BMS_PYLON);
    pylon_mode=true;mode=atomic_load(&s_bms_mode);
    assert(bms_pylon_poll(mode,&sample));
    assert(pylon_probes==2 && pylon_groups==3);
    assert(sample.address==0x12 && sample.voltage_10mv==1186 && sample.current_10ma==-2500);
    assert(sample.gateway_cell_min_mv==3259 && sample.gateway_cell_max_mv==3512);
    assert(sample.pylon_42.status==PYLON_SILENT && sample.pylon_42.selector==0x12);
    check_cloud(PANEL_BMS_PYLON,&sample);
    assert(!sample.cell_mv[0] && !(sample.valid_groups&BMS_CELLS));
    assert(sample.soc_percent==98 && sample.soh_percent==98 && !sample.warning && !sample.protection);
    assert(sample.gateway_permits==0x80 && sample.gateway_charge==250 && !sample.gateway_discharge);
    assert(sample.pylon_raw_charge==0x09c4 && sample.pylon_raw_discharge==0x07e4 && sample.pylon_raw_flags==0xb0);
    assert(sample.charge_max_decivolt==565 && sample.discharge_min_decivolt==240 && sample.charge_max_deciamp==250);
    pylon_flags=0x40;
    assert(bms_pylon_poll(mode,&sample) && sample.gateway_permits==0x40);
    assert(module_queries==1); /* System-only peer: throttle optional timeouts. */
    assert(sample.pylon_42.status==PYLON_SILENT && sample.pylon_42.selector==0x12);
    assert(!sample.gateway_charge && sample.gateway_discharge==202 && !sample.charge_max_deciamp);
    pylon_flags=0xc0;
    assert(bms_pylon_poll(mode,&sample) && sample.gateway_permits==0xc0);
    /* Example 0x61 and 0x63 come from different packs. Never enable a pack
     * outside the declared envelope. Exercise a consistent 52 V pair too. */
    assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
    assert(!memcmp(wire+21,"0000000000",10));
    sample.voltage_10mv=5200;
    assert(bms_gateway_reply(0x15,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
    assert(!memcmp(wire+21,"00FA00CAC0",10));
    pylon_flags=0x30;
    assert(bms_pylon_poll(mode,&sample) && !sample.gateway_permits);
    pylon_flags=0xff;
    assert(bms_pylon_poll(mode,&sample) && !sample.gateway_permits);
    puts("PASS 0x63: CSERGY and Pylon decode to conservative charge/discharge wire values and independent grants");
    lose_alarm=true;
    assert(bms_pylon_poll(mode,&sample) && sample.valid_groups==BMS_PACK);
    assert(!sample.pylon_raw_charge && !sample.pylon_raw_discharge && !sample.pylon_raw_flags);
    lose_alarm=false;
    pylon_group='7';pylon_flags=0xc0;
    assert(bms_pylon_poll(mode,&sample) && sample.address==0x72);
    pylon_group='0';pylon_probes=pylon_groups=0;
    assert(bms_pylon_poll(mode,&sample) && sample.address==0x02);
    assert(pylon_probes==2 && pylon_groups==0x81);
    assert(sample.valid_groups==(BMS_PACK|BMS_ALARMS|BMS_LIMITS));
    assert(sample.current_10ma==-2500 && sample.soc_percent==98 && sample.gateway_permits==0xc0);
    assert(sample.gateway_charge==250 && sample.gateway_discharge==202);
    pylon_probes=pylon_groups=0;
    assert(bms_pylon_poll(mode,&sample) && sample.address==0x02);
    assert(pylon_probes==1 && pylon_groups==1);
    /* V3.5 pp.13-14, recompute the checksum (printed E1A2 does not match). */
    module_info="11020F0D450D440D450D440D450D440D3E0D450D4A0D4A0D4B0D4A0D4A0D4A0D4A"
                "050BC30BC30BC30BCD0BCD0000C725FFFF04FFFF000200CA58012110";
    clock_ms+=60000;
    assert(bms_pylon_poll(mode,&sample) && (sample.valid_groups&BMS_CELLS));
    assert(sample.cell_mv[0]==3397 && sample.cell_mv[14]==3402 && !sample.cell_mv[15]);
    check_cloud(PANEL_BMS_PYLON,&sample);
    assert(sample.module_mv==50981 && sample.voltage_10mv==1186 && sample.cells_ms>=sample.pack_ms);
    assert(sample.pylon_42.status==PYLON_OK && sample.pylon_42.selector==1);
    assert(sample.pylon_system_mv==11859);
    assert(bms_gateway_reply(0x02,0x61,&sample,clock_ms-sample.pack_ms,wire)==116);
    assert(!memcmp(wire+13,"2E5361A86209D40B746261",22));
    assert(!memcmp(wire+35,"0DB800020CBB0002",16));
    assert(!memcmp(wire+51,"0BAA0BB700020B9D0002",20));
    assert(sample.gateway_permits==0xc0 && sample.gateway_charge==250);
    module_info="0002040CE40CE50CE60CE7010BAA0000339600000200010002";
    assert(bms_pylon_poll(mode,&sample) && sample.cell_mv[3]==3303 && !sample.cell_mv[4]);
    assert(sample.module_mv==13206);
    /* Delayed 62/63 must not starve 42. A vendor tail requires a matching sum. */
    reply_delay=290;
    module_info="0001040CE40CE50CE60CE7010BAA0000339600000200010002ABCD";
    assert(bms_pylon_poll(mode,&sample) && sample.cell_mv[3]==3303 && sample.pylon_42.selector==1);
    assert(sample.cells_ms-sample.pack_ms>580 && sample.gateway_permits==0xc0);
    reply_delay=0;
    char block[235];
    for(unsigned cells=16;cells<=32;cells+=16){
        int pos=sprintf(block,"0002%02X",cells);
        for(unsigned i=0;i<cells;++i)pos+=sprintf(block+pos,"%04X",3300+i);
        pos+=sprintf(block+pos,"10");
        for(unsigned i=0;i<16;++i)pos+=sprintf(block+pos,"0BAA");
        sprintf(block+pos,"0000%sFFFF04FFFF000200CA58012110",cells==16?"CEB8":"FFFF");
        module_info=block;
        assert(bms_pylon_poll(mode,&sample) && (sample.valid_groups&BMS_CELLS));
        assert(sample.cell_mv[cells-1]==3299+cells && sample.module_mv==(cells==16?52920:0));
    }
    const char *bad[]={"0002040CE40CE50CE60CE7010BAA000033960000020001",
        "0002040CE40CE50CE60CE7010BAA0000C72500000200010002ABCD",
        "0003040CE40CE50CE60CE7010BAA0000339600000200010002",
        "0002040CE4FFFF0CE60CE7010BAA0000339600000200010002",
        "0002040CE40CE50CE60CE7FF0BAA0000339600000200010002",
        "000221", "000200", "0002040CE40CE50CE60CE7010BAA0000339600000400010002"};
    for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i){
        clock_ms+=60000;module_info=bad[i];
        unsigned before=module_queries;
        assert(bms_pylon_poll(mode,&sample) && module_queries==before+1);
        assert(!(sample.valid_groups&BMS_CELLS) && !sample.module_mv && !sample.cell_mv[0]);
        assert(sample.pylon_42.status==PYLON_FORMAT);
        assert(sample.gateway_cell_min_mv==3259 && sample.gateway_cell_max_mv==3512);
    }
    clock_ms+=60000;corrupt_module=true;
    module_info="0002040CE40CE50CE60CE7010BAA0000339600000200010002";
    assert(bms_pylon_poll(mode,&sample) && !(sample.valid_groups&BMS_CELLS));
    assert(sample.pylon_42.status==PYLON_CHECK);
    clock_ms+=6000;corrupt_module=false;module_info="";module_rtn=4;
    assert(bms_pylon_poll(mode,&sample) && sample.pylon_42.status==PYLON_RTN && sample.pylon_42.detail==4);
    clock_ms+=6000;module_rtn=0;
    assert(bms_pylon_poll(mode,&sample) && sample.pylon_42.status==PYLON_RTN && sample.pylon_42.detail==0);
    clock_ms+=6000;only_echo=true;
    assert(bms_pylon_poll(mode,&sample) && sample.pylon_42.status==PYLON_SILENT);
    only_echo=false;
    puts("PASS Pylon V3.5 module data, system extrema, invalid lengths, address, cells and checksum");
    pylon_probes=pylon_groups=0;
    pylon_corrupt=true;
    assert(!bms_pylon_poll(mode,&sample));
    assert(pylon_probes==8 && pylon_groups==0xff);
    /* The photo proves ADR 12, selector 01, RX A8, 52690 mV and 3290..3296 mV.
     * The following 75-byte INFO and header variants are synthetic. */
    pylon_corrupt=false;pylon_group='1';pylon_flags=0xc0;field_pack=true;
    module_info=NULL;clock_ms+=6000;
    assert(bms_pylon_poll(mode,&sample) && sample.pylon_42.selector==0x12);
    int pos=sprintf(block,"0001100CDA0CE0");
    for(unsigned i=0;i<14;i++)pos+=sprintf(block+pos,"%04X",i<2?3294:3293);
    pos+=sprintf(block+pos,"06");
    for(unsigned i=0;i<6;i++)pos+=sprintf(block+pos,"0BAA");
    pos+=sprintf(block+pos,"0000CDD2FFFF04FFFF000200CA58012110");
    while(pos<150)block[pos++]='0';
    block[pos]=0;
    module_info=block;module_header="250146";clock_ms+=6000;
    assert(bms_pylon_poll(mode,&sample) && sample.pylon_42.selector==1);
    fprintf(stderr,"42/01 len=%02X status=%d cells=%u\n",rx_len-20,sample.pylon_42.status,sample.cell_mv[15]);
    assert(rx_len==20+168 && sample.pylon_42.status==PYLON_OK);
    assert(sample.cell_mv[0]==3290 && sample.cell_mv[1]==3296 && sample.cell_mv[15]==3293);
    assert(sample.soc_percent==29 && sample.pylon_system_mv==52690 && sample.gateway_permits==0xc0);
    pylon_publish_dump(PANEL_BMS_PYLON,&sample.pylon_42);
    assert(!s_42_published[0]);
    assert(!strcmp(sample.pylon_42.head,"2501460010960001100C"));
    assert(strlen(s_42_pending)==166 && !memcmp(s_42_pending,rx+21,166));
    uint8_t payload[75];
    /* Only 42 has a trace. Identical alternate headers must fail the
     * system decoder even with valid length and checksum. */
    assert(!pylon_reply(rx+20,168,0x12,payload,75,NULL));
    direct_pylon_trace_t trace={.selector=1};
    assert(pylon_reply(rx+20,168,0x12,payload,75,&trace) && trace.module_header);
    direct_bms_measurement_t candidate=sample;
    candidate.pylon_system_mv+=600;
    assert(!pylon_cells(payload,sizeof(payload),&candidate));
    candidate=sample;candidate.gateway_cell_min_mv-=51;
    assert(!pylon_cells(payload,sizeof(payload),&candidate));
    candidate=sample;candidate.gateway_cell_max_mv+=51;
    assert(!pylon_cells(payload,sizeof(payload),&candidate));
    direct_bms_summary_t cloud={0};panel_bms_encode(&cloud,PANEL_BMS_PYLON,&sample,1234);
    assert((cloud.bytes[1]&BMS_CELLS) && !memcmp(cloud.bytes+36,sample.cell_mv,64));
    assert(bms_pylon_poll(mode,&sample) && sample.cell_mv[15]==3293);
    lf_reply=true;
    assert(bms_pylon_poll(mode,&sample) && sample.cell_mv[0]==3290);
    lf_reply=false;
    module_header="250346";assert(bms_pylon_poll(mode,&sample) && !sample.cell_mv[0]);
    assert(bms_pylon_poll(mode,&sample) && !sample.cell_mv[0] && !cell_probes);
    module_header="201246";module_info=NULL;clock_ms+=6000;assert(bms_pylon_poll(mode,&sample));
    module_header="200146";module_info=block;clock_ms+=6000;
    assert(bms_pylon_poll(mode,&sample) && sample.cell_mv[0]==3290);
    corrupt_module=true;assert(bms_pylon_poll(mode,&sample) && !(sample.valid_groups&BMS_CELLS));
    corrupt_module=false;cut_reply=true;clock_ms+=6000;
    assert(bms_pylon_poll(mode,&sample) && !sample.cell_mv[0]);cut_reply=false;
    assert(sample.pylon_42.partial && sample.pylon_42.detail==167);
    pylon_publish_dump(PANEL_BMS_PYLON,&sample.pylon_42);
    assert(strlen(s_42_published)==166 && !memcmp(s_42_published,rx+21,166));
    pylon_publish_dump(PANEL_BMS_JBD_A14,&sample.pylon_42);
    assert(!s_42_published[0]);
    assert(!cell_probes);
    puts("PASS native Pylon 42/01 RX A8 variants, 16 cells, no Modbus, wrong peer, CRC and partial reply");
    assert(panel_bms_protocol_set(PANEL_BMS_JBD_A14));mode=atomic_load(&s_bms_mode);
    pylon_mode=false;preference=PANEL_USB_COLLECTOR;
    jbd_miss=jbd_bad_cells=false;jbd_alarm=jbd_protection=jbd_current=0;jbd_state=3;jbd_soc=29;
    memcpy(jbd_demand,(uint16_t[]){576,500,432,1000,0,0,1,1,287,0},sizeof(jbd_demand));
    member_reads=0;run_check=0;member_run=2;panel_bms_request_jbd_version();
    assert(bms_jbd_a14_poll(mode,&sample) && member_reads==1 && sample.gateway_permits==0xc0);
    assert(sample.jbd.member_addr==0x11 && sample.jbd.member_result==JBD_READ_OK && sample.jbd.member_run==2);
    assert(!sample.jbd.run && !sample.jbd.run_check);
    jbd_demand[6]=2;jbd_demand[7]=3;panel_bms_request_jbd_version();
    assert(bms_jbd_a14_poll(mode,&sample) && member_reads==1 && !sample.jbd.member_result && sample.gateway_permits==0xc0);
    jbd_demand[6]=jbd_demand[7]=1;
    assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
    assert(!memcmp(wire+21,"01F403E8C0",10));
    jbd_demand[9]=2;assert(bms_jbd_a14_poll(mode,&sample) && sample.gateway_permits==0xc0);
    assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
    assert(!memcmp(wire+21,"01F403E8C0",10));
    puts("PASS JBD-only FC04, separate module diagnostic, aggregate MOS independent of optional module reads");
    /* 0.6.68 field case. Emulate a board that populates RUN only in a
     * complete response. Check both stable states and all transitions. */
    for(jbd_window=58;jbd_window>=27;jbd_window-=31){
        assert(panel_bms_protocol_set(PANEL_BMS_BBJ) && panel_bms_protocol_set(PANEL_BMS_JBD_A14));
        mode=atomic_load(&s_bms_mode);window_reads=0;jbd_demand[9]=0;jbd_demand[8]=22;
        window_run=2;
        assert(bms_jbd_a14_poll(mode,&sample));
        assert(window_reads && sample.gateway_permits==0xc0);
        assert(sample.jbd.run==2 && sample.gateway_cycles==22 && sample.cell_mv[15]==3294);
        assert(sample.soc_percent==29 && sample.cell_mv[5]==3289);
        if(jbd_window==58)assert(sample.voltage_10mv==5269 && sample.soh_percent==100);
        assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
        assert(!memcmp(wire+13,"E100A8C001F403E8C0",18));
        window_run=0;
        static const char *const expected[]={"0000000000","000003E840","01F4000080","01F403E8C0"};
        for(jbd_state=0;jbd_state<4;jbd_state++){
            assert(bms_jbd_a14_poll(mode,&sample));
            assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
            assert(!memcmp(wire+21,expected[jbd_state],10));
        }
        jbd_state=0x83;
        assert(bms_jbd_a14_poll(mode,&sample) && sample.gateway_permits==0x40);
        jbd_state=3;jbd_demand[1]=125;jbd_demand[3]=0;
        assert(bms_jbd_a14_poll(mode,&sample) && sample.gateway_permits==0x80);
        assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
        assert(!memcmp(wire+21,"007D000080",10));
        jbd_demand[1]=500;jbd_demand[3]=1000;
        jbd_alarm=1;
        assert(bms_jbd_a14_poll(mode,&sample) && !sample.gateway_permits);
        jbd_alarm=0;
        for(jbd_split=3;jbd_split<=5;jbd_split+=2){
            assert(bms_jbd_a14_poll(mode,&sample) && !sample.gateway_permits);
            assert(sample.jbd.status==(jbd_split==3?JBD_READ_TIMEOUT:JBD_READ_CRC));
        }
        jbd_split=0;
        for(window_run=1;window_run<=5;window_run++){
            if(window_run==2)continue;
            assert(bms_jbd_a14_poll(mode,&sample) && !sample.gateway_permits);
            assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
            assert(!memcmp(wire+21,"0000000000",10));
        }
        window_run=2;jbd_state=2;
        assert(bms_jbd_a14_poll(mode,&sample) && sample.gateway_permits==0x80);
        jbd_state=3;jbd_protection=1;
        assert(bms_jbd_a14_poll(mode,&sample));
        assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
        assert(!memcmp(wire+21,"0000000000",10));
        jbd_protection=0;jbd_bad_cells=true;
        assert(!bms_jbd_a14_poll(mode,&sample));jbd_bad_cells=false;
        window_crc=1;assert(!bms_jbd_a14_poll(mode,&sample));window_crc=0;
        if(jbd_window==27)break;
    }
    puts("PASS JBD FC04 58/27: real 16-cell values, no stale grants, MOS, RUN, protection and CRC");
    window_run=0;
    for(v4_case=1;v4_case<=5;v4_case++){
        panel_bms_request_jbd_version();
        assert(bms_jbd_a14_poll(mode,&sample) && model_reads==v4_case && sample.gateway_permits==0xc0);
        assert(!strcmp(sample.jbd.model,v4_case==1?"0123456789":""));
        assert(clock_ms-sample.pack_ms<=720);
    }
    assert(bms_jbd_a14_poll(mode,&sample) && model_reads==5 && sample.gateway_permits==0xc0);
    puts("PASS JBD V4 read 05: vendor example, echo, checksum, command, length, truncation, no control");
    /* Reconstruct the visible 0.6.69 H3 AA.2 P24 fields, not a raw capture.
     * A Modbus success and a good 61 SOC do not imply a grant in 63. */
    assert(panel_bms_protocol_set(PANEL_BMS_BBJ) && panel_bms_protocol_set(PANEL_BMS_JBD_A14));
    mode=atomic_load(&s_bms_mode);v4_case=0;jbd_h3=true;jbd_window=58;
    memcpy(jbd_demand,(uint16_t[]){576,500,432,1000,0,0,1,1,22,0},sizeof(jbd_demand));
    window_run=run_check=0;jbd_state=3;jbd_alarm=jbd_protection=0;
    panel_bms_request_jbd_version();
    assert(bms_jbd_a14_poll(mode,&sample) && sample.jbd.range==58);
    assert(sample.jbd.version_result==JBD_READ_OK && sample.jbd.version[0]==3);
    assert(sample.jbd.version[1]==10 && sample.jbd.version[2]==2 && sample.jbd.version[4]==0x24);
    assert(sample.jbd.status==JBD_READ_OK && !sample.jbd.run && !sample.jbd.run_check);
    assert(!memcmp(sample.jbd.demand,(uint16_t[]){576,500,432,1000},8));
    assert(bms_gateway_reply(0x12,0x61,&sample,clock_ms-sample.pack_ms,wire)==116);
    assert(!memcmp(wire+13,"CDD200001D",10));
    uint8_t reason;
    assert(bms_gateway_reply_status(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire,&reason)==36);
    assert(reason==PANEL_GW_BOTH && !memcmp(wire+13,"E100A8C001F403E8C0",18));
    assert(pylon_checksum((const uint8_t *)wire+1,30)==pylon_hex((const uint8_t *)wire+31,4));
    panel_bms_encode(&cloud,PANEL_BMS_JBD_A14,&sample,1234);
    /* The supplied 100-byte layout-1 heartbeat is a separate observation.
     * It contains all 16 cells, but no RUN, MOS or valid management group. */
    static const uint8_t observed[100]={
        0x02,0x0b,0x1d,0,0x95,0x14,0,0,0,0,0,0,0x64,0,0,0,
        0,0,0,0,0,0,0x4b,0x0b,0x51,0x0b,0,0,0,0,0,0,0,0,0x16,0,
        0xdb,0x0c,0xe0,0x0c,0xdc,0x0c,0xdc,0x0c,0xde,0x0c,0xd9,0x0c,0xdc,0x0c,0xdb,0x0c,
        0xe0,0x0c,0xdd,0x0c,0xde,0x0c,0xe0,0x0c,0xdc,0x0c,0xdd,0x0c,0xdf,0x0c,0xde,0x0c
    };
    uint8_t mapped[100];
    memcpy(mapped,observed,sizeof(mapped));mapped[1]=0xcf;
    memcpy(mapped+26,(uint8_t[]){0x40,2,0xb0,1,0xf4,1,0xe8,3},8);
    assert(cloud.layout==1 && !memcmp(cloud.bytes,mapped,sizeof(mapped)));
    printf("PASS H3 AA.2 P24: FC04 58 RUN 0/0, 61 SOC 1D, 63 %.18s, cloud 02 CF\n",wire+13);
    /* Synthetic control: only change the running state in the next poll. */
    window_run=2;
    assert(bms_jbd_a14_poll(mode,&sample));
    assert(bms_gateway_reply_status(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire,&reason)==36);
    assert(reason==PANEL_GW_BOTH && !memcmp(wire+13,"E100A8C001F403E8C0",18));
    printf("PASS synthetic RUN 2 control: 63 %.18s\n",wire+13);
    window_run=0;
    assert(bms_jbd_a14_poll(mode,&sample));
    panel_bms_encode(&cloud,PANEL_BMS_JBD_A14,&sample,1235);
    assert(!memcmp(cloud.bytes,mapped,sizeof(mapped)));
    assert(bms_gateway_reply_status(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire,&reason)==36);
    assert(reason==PANEL_GW_BOTH && !memcmp(wire+13,"E100A8C001F403E8C0",18));
    for(unsigned age=clock_ms-sample.pack_ms;age<BMS_GATEWAY_FRESH_MS;age+=150){
        assert(bms_gateway_reply(0x12,0x61,&sample,age,wire)==116 && !memcmp(wire+13,"CDD200001D",10));
        assert(bms_gateway_reply(0x12,0x62,&sample,age,wire)==26 && !memcmp(wire+13,"00000000",8));
        assert(bms_gateway_reply(0x12,0x63,&sample,age,wire)==36 && !memcmp(wire+13,"E100A8C001F403E8C0",18));
        assert(!memcmp(sample.jbd.demand,(uint16_t[]){576,500,432,1000},8) && sample.jbd.state==3);
    }
    assert(bms_gateway_reply(0x12,0x63,&sample,BMS_GATEWAY_FRESH_MS,wire)==18 && !memcmp(wire+7,"91",2));
    s_bms=sample;atomic_store(&s_gateway_sample_valid,true);
    assert(bms_jbd_a14_poll(mode,&sample) && atomic_load(&s_gateway_sample_valid));
    jbd_demand[3]=275;
    assert(bms_jbd_a14_poll(mode,&sample) && !atomic_load(&s_gateway_sample_valid));
    assert(sample.gateway_discharge==275 && sample.gateway_permits==0xc0);
    jbd_demand[3]=1000;
    direct_bms_measurement_t sleep=sample;
    sleep.protection=8;
    assert(bms_gateway_reply(0x12,0x62,&sleep,1000,wire)==26 && !memcmp(wire+13,"00000008",8));
    assert(bms_gateway_reply(0x12,0x63,&sleep,1000,wire)==36 && !memcmp(wire+21,"0000000000",10));
    puts("PASS JBD sleep: raw 576/500/432/1000 MOS 03 retained, 61/62 available, no false alarm or stale grants");
    puts("PASS JBD RUN 0/2/0: no cached permissions, only management fields changed vs field heartbeat");
    /* Simulate wake by communication with the first request lost, then
     * external charge and discharge transitions with fresh MOS/demand. */
    clock_ms+=5100;miss_wake=true;window_run=2;jbd_state=3;
    unsigned start_wake=clock_ms;
    assert(bms_jbd_a14_poll(mode,&sample) && !miss_wake && sample.jbd.range==58);
    assert(sample.gateway_permits==0xc0 && clock_ms-start_wake<300);
    for(unsigned charging=0;charging<=1;charging++){
        atomic_store(&s_gateway_sample_valid,true);
        s_bms=sample;
        jbd_state=0;jbd_current=0;window_run=0;run_check=2;
        assert(bms_jbd_a14_poll(mode,&sample) && !sample.gateway_permits && sample.jbd.run_check==2);
        assert(!atomic_load(&s_gateway_sample_valid));
        s_bms=sample;
        atomic_store(&s_gateway_sample_valid,true);
        assert(bms_jbd_a14_poll(mode,&sample) && atomic_load(&s_gateway_sample_valid));
        window_run=2;run_check=0;jbd_state=charging?6:9;jbd_current=120;
        assert(bms_jbd_a14_poll(mode,&sample) && sample.gateway_permits==(charging?0x80:0x40));
        assert(sample.current_10ma==(charging?-120:120));
        assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
        assert(!memcmp(wire+21,charging?"01F4000080":"000003E840",10));
        jbd_protection=8;
        assert(bms_jbd_a14_poll(mode,&sample));
        assert(bms_gateway_reply(0x12,0x63,&sample,clock_ms-sample.pack_ms,wire)==36);
        assert(!memcmp(wire+21,"0000000000",10));jbd_protection=0;
        assert(!sample.gateway_permits && bms_jbd_a14_poll(mode,&sample) && sample.gateway_permits);
    }
    window_run=0;jbd_state=3;jbd_current=0;
    panel_bms_request_jbd_version();v4_case=1;
    assert(bms_jbd_a14_poll(mode,&sample) && sample.jbd.version_result==JBD_READ_OK);
    assert(!strcmp(sample.jbd.model,"0123456789") && sample.gateway_permits==0xc0);
    puts("PASS JBD communication wake, charge/discharge recovery, undervoltage veto, V4 name with A14 version");
    puts("PASS Pylon 02 polling: single cabinet, cached address, group 7, full scan and checksum rejection");
    puts("PASS Pylon: protocol examples, ASCII checksum, echo, scaled readings and corrupted reply");
    puts("PASS CSERGY BMS: FC04 RTU, signed scaling, 32 cells, exceptions, invalid CRC, persistent switching and OTA guard");
}
'''
generated = root / 'tmp/csergy_bms_test.c'
exe = generated.with_suffix('.exe')
generated.parent.mkdir(exist_ok=True)
generated.write_text(fixture + preference + '\n#define PANEL_BMS_GATEWAY_ENABLED 1\n' + poll + checks, encoding='utf-8')
subprocess.run([sys.argv[1], '-std=c11', '-Wall', '-Wextra', '-Werror', '-Ifull', '-Imain',
                '-I../esp32_direct/main/direct', str(generated), 'main/panel_modbus.c', '-DPANEL_USB_UNIFIED_RELEASE=1', 'full/bms_gateway_codec.c', 'main/panel_model.c', '-o', str(exe)],
               cwd=root, check=True)
subprocess.run([str(exe)], cwd=root, check=True)
