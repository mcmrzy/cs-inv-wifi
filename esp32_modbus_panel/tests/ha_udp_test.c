#include "panel_ha_udp.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static panel_snapshot_t s;
static uint8_t f[HA_FRAME_BYTES];
static size_t query(unsigned fn,unsigned address,unsigned count)
{
    uint8_t req[]={0xab,0xcd,0,0,0,6,1,fn,address>>8,address,count>>8,count};
    memcpy(f,req,sizeof req);
    size_t n=panel_ha_reply(&s,f,sizeof req);
    assert(f[0]==0xab && f[1]==0xcd && f[6]==1 && n==6U+f[5]);
    return n;
}
int main(void)
{
    assert(query(3,0x42,1)==9 && f[7]==0x83 && f[8]==11);
    s.now_ms=9000;
    panel_store(&s,0x42,5,s.now_ms);
    panel_store(&s,0x50,2301,s.now_ms);
    panel_store(&s,0x51,0xfffe,s.now_ms);
    assert(query(3,0x42,1)==11 && f[7]==3 && f[8]==2 && f[9]==0 && f[10]==5);
    assert(query(4,0x50,2)==13 && !memcmp(f+7,(uint8_t[]){4,4,8,253,255,254},6));
    assert(query(3,0x50,3)==9 && f[8]==11);
    assert(query(3,0x410e,1)==9 && f[8]==2);
    assert(query(3,65535,2)==9 && f[8]==2);
    assert(query(3,0x42,0)==9 && f[8]==3);
    assert(query(3,0x42,HA_READ_WORDS+1)==9 && f[8]==3);
    assert(query(6,0x42,2)==9 && f[7]==0x86 && f[8]==1);
    assert(query(16,0x42,1)==9 && f[7]==0x90 && f[8]==1);
    assert(query(3,0x42,1)==11 && f[10]==5);
    s.detected_profile=PANEL_PROFILE_3KU;
    panel_store(&s,0x98,200,s.now_ms);panel_store(&s,0x9b,300,s.now_ms);
    assert(query(3,0xa0,1)==11 && f[9]==1 && f[10]==244);
    panel_store(&s,0x84,1001,s.now_ms);
    assert(query(3,0x84,1)==9 && f[8]==11);
    s.scanning=true;assert(query(3,0x42,1)==9 && f[8]==11);s.scanning=false;
    s.now_ms+=PANEL_FRESH_MS+1;assert(query(3,0x42,1)==9 && f[8]==11);
    uint8_t req[]={0,1,0,0,0,6,1,3,0,66,0,1};
    for(unsigned n=0;n<sizeof req;n++)assert(!panel_ha_reply(&s,req,n));
    for(unsigned i=2;i<=6;i++){
        req[i]^=1;assert(!panel_ha_reply(&s,req,sizeof req));req[i]^=1;
    }
    assert(!panel_ha_reply(&s,req,HA_FRAME_BYTES+1));
    puts("PASS HA UDP MBAP, read-only cache, signed data, freshness, malformed requests");
}
