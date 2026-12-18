#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "bms_bbj_frame.h"
#include "bms_gateway_codec.h"

static void le16(uint8_t *p, unsigned v){p[0]=v;p[1]=v>>8;}
static void crc(uint8_t *f,size_t n){le16(f+1,direct_crc16(f+3,n-3));}

static void check(unsigned cells,unsigned temps,uint32_t fault,uint64_t alarm,const char *expected)
{
    uint8_t buf[256]={0x7c,0,0,0x80,1,0,0},*f=buf+7;
    size_t n=9+cells*2+temps*2+61,off=0,len=0;
    f[0]=0x7c;f[3]=0x80;f[4]=1;le16(f+5,n-7);
    f[7]=cells;
    for(unsigned i=0;i<cells;i++)le16(f+8+2*i,3300);
    f[8+cells*2]=temps;
    uint8_t *p=f+n-61;
    le16(p+2,cells*33);le16(p+4,720);le16(p+6,980);
    for(unsigned i=0;i<4;i++)p[16+i]=fault>>(8*i);
    for(unsigned i=0;i<8;i++)p[20+i]=alarm>>(8*i);
    le16(p+56,100);le16(p+58,145);
    crc(f,n);
    assert(!bms_bbj_find_response(buf,n+6,&off,&len));
    f[1]^=1;
    assert(!bms_bbj_find_response(buf,n+7,&off,&len));
    f[1]^=1;
    assert(bms_bbj_find_response(buf,n+7,&off,&len) && off==7 && len==n);
    direct_bms_measurement_t b;
    assert(direct_bms_parse_7c(buf+off,len,&b));
    assert(direct_bms_pack_valid(&b));
    uint8_t summary[DIRECT_BMS_SUMMARY_SIZE];
    assert(direct_bms_encode_summary_7c(buf+off,len,summary));
    bms_bbj_gateway_sample(buf+off,len,&b,123);
    assert(b.pack_ms==123 && b.cells_ms==123 && !(b.valid_groups&BMS_LIMITS) && !b.gateway_permits);
    assert(!!(b.valid_groups&BMS_ALARMS)==!!expected);
    if(expected)assert(b.alarms_ms==123);
    for(unsigned i=19;i<=24;i++)assert(summary[i]==0);
    char reply[BMS_GATEWAY_MAX_REPLY];
    uint8_t address=0;
    assert(bms_gateway_command("~201246630000FDA8\r",18,&address)==0x63 && address==0x12);
    assert(bms_gateway_reply(address,0x61,&b,0,reply)==116 && !memcmp(reply+7,"00",2));
    if(!temps)for(int i=51;i<111;i++)assert(reply[i]=='F');
    assert(bms_gateway_reply(address,0x63,&b,0,reply)==36 && !memcmp(reply+7,"00D012FFFFFFFF0000000000",24));
    size_t size=bms_gateway_reply(address,0x62,&b,0,reply);
    if(!expected)assert(size==18 && !memcmp(reply,"~201246910000FDA7\r",18));
    else {
        assert(size==26 && !memcmp(reply+13,expected,8));
        if(!alarm && !fault)assert(!memcmp(reply,"~20124600800800000000FC21\r",26));
    }
    assert(bms_gateway_reply(address,0x62,&b,2000,reply)==18 && !memcmp(reply+7,"91",2));
}
/* A complete 4-cell frame with interleaved temperature channels. */
static void analog(uint32_t fault,unsigned cell2,unsigned tag2,unsigned cycles,
                   const char *cell_hex,const char *power_hex)
{
    uint8_t f[88]={0x7c,0,0,0x80,1,81,0,4};
    for(unsigned i=0;i<4;i++)le16(f+8+2*i,3300);
    f[16]=5;
    const uint8_t sensors[]={70,0x60,40,0,75,0x20,65,0x40,cell2,tag2};
    memcpy(f+17,sensors,sizeof(sensors));
    uint8_t *p=f+27;
    le16(p+2,132);le16(p+4,720);le16(p+6,980);
    le16(p+16,fault);le16(p+28,cycles);
    crc(f,sizeof(f));
    direct_bms_measurement_t b;
    uint8_t summary[DIRECT_BMS_SUMMARY_SIZE];
    assert(direct_bms_encode_summary_7c(f,sizeof(f),summary));
    assert(direct_bms_parse_7c(f,sizeof(f),&b));
    memset(b.gateway_temp_dk,0x77,sizeof(b.gateway_temp_dk));
    bms_bbj_gateway_sample(f,sizeof(f),&b,100);
    char reply[BMS_GATEWAY_MAX_REPLY];
    assert(bms_gateway_reply(0x12,0x61,&b,1999,reply)==116);
    assert(!memcmp(reply,"~2012460080623390000048",23));
    char cycle_hex[9];
    snprintf(cycle_hex,sizeof(cycle_hex),"%04X%04X",cycles,cycles);
    assert(!memcmp(reply+23,cycle_hex,8));
    assert(!memcmp(reply+51,cell_hex,20));
    assert(!memcmp(reply+71,power_hex,40));
    unsigned sum=0;
    for(unsigned i=1;i<111;i++)sum+=(unsigned char)reply[i];
    char check_hex[6];
    snprintf(check_hex,sizeof(check_hex),"%04X\r",(-sum)&0xffffU);
    assert(!memcmp(reply+111,check_hex,5));
    assert(bms_gateway_reply(0x12,0x61,&b,2000,reply)==18 && !memcmp(reply+7,"91",2));
    assert(bms_gateway_reply(0x12,0x63,&b,0,reply)==36 && !memcmp(reply+21,"0000000000",10));
}
int main(void){
    const char *power="0BD70BD700120BD700120BA50BA500120BA50012";
    const char *absent="FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF";
    /* Cell readings 0 and -5 C give -2.5 C average. MOS 30 C, PCB 25 C. */
    analog(0,35,0,0x1234,"0A920AAB00120A790012",power);
    analog(0,0xff,0,0,"FFFFFFFFFFFFFFFFFFFF",power);
    analog(4,35,0,0xffff,"FFFFFFFFFFFFFFFFFFFF",absent);
    analog(16,35,0,0,"FFFFFFFFFFFFFFFFFFFF",absent);
    analog(0,35,0x80,0,"FFFFFFFFFFFFFFFFFFFF",absent);
    check(4,2,0,0,"00000000");
    check(16,0,0,0,"00000000");
    check(4,16,0,1,"20000000");
    check(4,0,0,2U<<6,"00004000");
    check(4,1,0,(1U<<8)|(2U<<10),"00000060");
    check(16,8,0,(1U<<12)|(2U<<18)|(1U<<24),"0A000400");
    check(4,1,16,0,"00100008");
    check(4,1,1,1U<<4,"80000008");
    check(4,1,1U<<25,0,NULL);
    check(4,1,0,3,NULL);
    check(4,1,0,1U<<20,NULL);
    check(4,1,0,UINT64_C(1)<<32,NULL);
    check(4,1,UINT32_MAX,UINT64_MAX,NULL);
    puts("PASS BBJ pack -> Pylon 61/62/63, strict validity, no grants");
}
