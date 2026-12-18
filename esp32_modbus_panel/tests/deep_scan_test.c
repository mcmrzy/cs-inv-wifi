#include "panel_deep_scan.h"
#include <assert.h>
#include <stdio.h>
static unsigned observed[6],calls;
static void scenario(unsigned test,unsigned expected){
    panel_deep_scan_t d={0};
    panel_snapshot_t s={.scanning=true,.config.address=7,.scan_round=1};
    unsigned id=1,previous=1;
    calls=0;
    while(id<=9){
        assert(id==previous || id==previous+1);
        previous=id;
        uint16_t start,n,v[4]={0};
        deep_request(&d,&start,&n);
        assert(++calls<=108 && s.scan_round>=1 && s.scan_round<=2);
        bool ok=id==2 || (test==7 && id==9);
        if(test==0)ok=false;
        if(start==0x38 && n==2){
            observed[0]++;v[1]=test==2?0x10:0x11;
            if(test==3 && s.scan_round==2)v[0]=1;
            if(test==8 || test==9)ok=false;
        }else if(start==0x42 && n==1){
            observed[1]++;v[0]=test==4?11:3;
            if(test==5 || (test==10 && s.scan_round==2))ok=false;
        }else if(start==0x41 && n==4){
            observed[2]++;v[1]=test==4?11:3;
            if(test==6 || (test==10 && s.scan_round==1))ok=false;
        }else if(start==0x45 && n==1){observed[3]++;v[0]=1;if(test==11)ok=false;}
        else if(start==0x38 && n==1){observed[4]++;}
        else {assert(start==0x39 && n==1);observed[5]++;v[0]=0x11;if(test==9)ok=false;}
        if(test==12 && s.scan_round==2)ok=false;
        if(deep_accept(&d,&s,id,ok,v))id++;
        assert(s.config.address==7 && !panel_online(&s) && !panel_fresh(&s,0x39));
    }
    assert(previous==9 && s.scan_matches==expected);
    assert(s.scan_found==(expected==2?2:0));
    assert(s.scan_mode==(expected==2 && test!=11?2:0));
}
int main(void){
    const unsigned matches[]={0,2,0,0,0,2,2,258,2,0,0,2,0};
    for(unsigned i=0;i<sizeof(matches)/sizeof(*matches);i++)scenario(i,matches[i]);
    for(unsigned i=0;i<6;i++)assert(observed[i]);
    puts("PASS deep scan: 1..9, double ID and status, stale/mixed replies, single/group, split identity, unsupported mode, multiple candidates");
}
