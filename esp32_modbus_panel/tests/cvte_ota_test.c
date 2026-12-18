#include "panel_cvte_ota.h"
#include "panel_modbus.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t image[254464]={0x18,0xbe,0x67,0x84,0,1,248,0,3,0,0x40,0xc0,3,0,1,0,
                              'I','V','M','H','6','K','U','B',0xe0,3};
static bool real;
static unsigned id=0x11,kind=3,blocks=992,tail=56,first_crc=0x7d56,last_crc=0x56ae;
static uint32_t app;
static const char *single;
static size_t size=sizeof(image);
static unsigned step,packets,attempts,erase_reads,last_progress;
enum scenario { NORMAL, MODEL, MASK, TYPE, ACTIVE, SAME, DOWNGRADE, BOOT_TIMEOUT,
                ERASE_TIMEOUT, BAD_CRC, BAD_ACK, RETRY, OLD_APP, PCS_ERROR, ALTERNATE, BOTH_LOWER };
static enum scenario scenario;
static unsigned word(const uint8_t *p){return p[0]*256u+p[1];}
static void put(uint8_t *p,unsigned v){p[0]=v>>8;p[1]=v;}
static bool read_image(void *file,size_t off,uint8_t *p,size_t len){
    assert(file==image && off+len<=size);
    memcpy(p,image+off,len);return true;
}
static void delay(unsigned ms){assert(ms>=10 && ms<=4000);}
static void progress(uint32_t done,uint32_t total){
    assert(total==blocks*248U+tail);
    assert(done==(packets==blocks+1?total:packets*248U));
    if(done)assert(done-last_progress==(packets==blocks+1?tail:248U));
    else assert(!packets && !last_progress);
    last_progress=done;
}
static bool exchange(const uint8_t *tx,size_t n,uint8_t *r,size_t len)
{
    unsigned reg=word(tx+2),count=word(tx+4);
    assert((tx[0]==1 || tx[0]==0x88) && panel_mb_crc(tx,n)==0);
    memset(r,0,len);
    r[0]=tx[0];r[1]=tx[1];
    if(tx[1]==3){
        assert(n==8 && len==5+2*count);
        r[2]=count*2;
        switch(reg){
        case 0x39:put(r+3,scenario==MODEL?0x10:id);break;
        case 0x4092:
            if(step && step<5){
                if(scenario==BOOT_TIMEOUT || (scenario==ALTERNATE && tx[0]!=0x88))return false;
                put(r+3,step==3?0x20:0x10);
            }
            break;
        case 0x4095:assert(count==(single?3u:18u));put(r+5,scenario==MASK?2:1);put(r+7,scenario==TYPE?5:kind);break;
        case 0x1a:case 0x40a9:
            assert(count==2);
            if(single){
                assert(reg==0x1a);
                put(r+3,app>>8);
                put(r+5,(app&255)^((scenario==SAME || (step==5 && scenario!=OLD_APP))?0:1));
                break;
            }
            if(scenario==BOTH_LOWER){
                put(r+3,step==5?0x100:0x101);
                put(r+5,step==5?0:(reg==0x1a?9:18));
                break;
            }
            put(r+3,0x101);
            put(r+5,reg==0x1a?9:(scenario==DOWNGRADE && step!=5)?19:
                (scenario==SAME || (step==5 && scenario!=OLD_APP))?18:16);
            break;
        case 0x42:put(r+3,scenario==ACTIVE?4:2);break;
        case 0x4000:assert(step==4);erase_reads++;put(r+3,scenario==ERASE_TIMEOUT || erase_reads<3?2:0);break;
        case 0x4090:assert(step==5);put(r+3,scenario==PCS_ERROR?0x10:0);break;
        default:assert(0);
        }
    }else{
        assert(tx[1]==16 && tx[0]==1 && len==8 && n==9+count*2 && tx[6]==count*2);
        memcpy(r+2,tx+2,4);
        if(scenario==ALTERNATE)r[0]=0x88;
        if(reg!=0x4001){
            const unsigned regs[]={0x4000,0x4094,0x4000,0x4000,0x4094};
            const unsigned values[]={1,1,0x21,2,2};
            assert(step<5 && reg==regs[step] && count==1 && word(tx+7)==values[step]);
            if(step==4)assert(packets==blocks+1);
            step++;
        }else{
            assert(step==4 && erase_reads==3 && packets<=blocks && word(tx+7)==packets);
            assert(n==(packets==blocks?tail+11:259));
            for(unsigned j=0;j<n-11;j++)assert(tx[9+j]==image[128+256*packets+(j^1)]);
            if(real && (packets==0 || packets==blocks)){
                assert((tx[n-2]+256U*tx[n-1])==(packets?last_crc:first_crc));
            }
            if(packets==7 && (scenario==BAD_ACK || scenario==BAD_CRC || scenario==RETRY)){
                attempts++;
                if(scenario==BAD_ACK)r[5]--;
                else if(scenario==RETRY && attempts<3)return false;
                else if(scenario==RETRY)packets++;
            }else packets++;
        }
    }
    uint16_t crc=panel_mb_crc(r,len-2);r[len-2]=crc;r[len-1]=crc>>8;
    if(scenario==BAD_CRC && attempts)r[len-1]^=1;
    return true;
}

static const char *run(enum scenario s){
    step=packets=attempts=erase_reads=last_progress=0;
    scenario=s;
    cvte_target_t target;unsigned at;
    assert(cvte_version(single?single:s==BOTH_LOWER?"1.0.0-1.0.0-cvte6p":"1.1.9-1.1.18-cvte6p",&target));
    cvte_io_t io={image,read_image,exchange,delay,progress};
    uint32_t actual[2]={1,1};
    const char *err=cvte_install(&io,size,&target,&at,actual);
    if(s==OLD_APP && single)assert(actual[0]==(app^1) && !actual[1]);
    else if(s==OLD_APP)assert(actual[0]==0x010109 && actual[1]==0x010110);
    else assert(!actual[0] && !actual[1]);
    if(!err)assert(step==5 && packets==blocks+1 && last_progress==blocks*248+tail && at==blocks);
    if(s==BAD_CRC || s==BAD_ACK)assert(at==7 && attempts==5 && packets==7 && step==4 && last_progress==7*248);
    return err;
}

static void single_app_tests(void){
    const struct {
        const char *file,*version,*model,*product;
        unsigned id,kind,app,first,last;
    } cases[]={
        {"2","1.0.8-cvte2","PWR2KH12H1","IVMH2KUA",0x60,6,0x010008,0xd500,0xffa6},
        {"3","1.2.3-cvte3","3KU","IVMH3KUA",0x50,1,0x010203,0x4b6e,0xaf48},
        {"12","5.1.29-cvte12","12KU","IVH12KUA",0x40,4,0x05011d,0xbd76,0x2bd8}
    };
    const char *dir=getenv("CVTE_FIXTURES");
    for(unsigned i=0;i<3;i++){
        single=cases[i].version;id=cases[i].id;kind=cases[i].kind;app=cases[i].app;
        blocks=i?992:888;tail=i?56:200;size=(blocks+2)*256;
        first_crc=cases[i].first;last_crc=cases[i].last;
        real=dir && *dir;
        if(real){
            char path[512];snprintf(path,sizeof(path),"%s/%s.bin",dir,cases[i].file);
            FILE *f=fopen(path,"rb");assert(f);
            assert(fread(image,1,size,f)==size && fgetc(f)==EOF);fclose(f);
        }else{
            image[10]=i?0x40:0x10;image[11]=i?0xc0:0x5c;image[12]=kind;
            memcpy(image+16,cases[i].product,8);image[24]=blocks;image[25]=blocks>>8;
        }
        cvte_target_t target;
        assert(cvte_version(single,&target) && target.app[0]==app && !target.app[1]);
        assert(cvte_model_matches(&target,cases[i].model) && !cvte_model_matches(&target,"6KU"));
        assert(cvte_model_matches(&target,"2KU")==(!i));
        assert(!run(NORMAL) && !run(RETRY) && attempts==3);
        for(enum scenario s=MODEL;s<=SAME;s++)assert(run(s) && !step);
        assert(run(OLD_APP) && run(PCS_ERROR) && run(BAD_ACK));
        image[16]^=1;assert(run(NORMAL) && !step);image[16]^=1;
        image[12]^=1;assert(run(NORMAL) && !step);image[12]^=1;
        if(i==2){
            id=0x43;assert(!run(NORMAL));
            for(id=0x41;id<=0x45;id++)if(id!=0x43)assert(run(NORMAL) && !step);
        }
        printf("PASS %s %u packets, identity, ACK, APP readback (%s)\n",cases[i].model,blocks+1,real?"vendor":"synthetic");
    }
}

int main(void){
    const char *path=getenv("CVTE_TEST_BIN");
    if(path && *path){
        FILE *f=fopen(path,"rb");assert(f);
        assert(fread(image,1,sizeof(image),f)==sizeof(image) && fgetc(f)==EOF);fclose(f);
        real=true;
    }else for(size_t i=26;i<sizeof(image);i++)image[i]=(uint8_t)(i*37);
    cvte_target_t v;
    assert(cvte_version("1.0.8-cvte2",&v));
    assert(!cvte_version("1.1.9-1.1.256-cvte6p",&v));
    assert(!cvte_version("1.1.9-1.1.18-cvte6p-extra",&v));
    assert(!cvte_version("1.1.9-1.01.18-cvte6p",&v));
    cvte_io_t io={image,read_image,exchange,delay,progress};
    bool rejected=false;
    scenario=SAME;
    assert(cvte_version("1.0.0-1.0.0-cvte6p",&v));
    assert(!cvte_preflight(&io,&v,&rejected) && !rejected && !step);
    assert(cvte_version("1.1.8-1.1.18-cvte6p",&v));
    assert(!cvte_preflight(&io,&v,&rejected) && !rejected && !step);
    assert(cvte_version("1.1.9-1.1.18-cvte6p",&v));
    assert(!strcmp(cvte_preflight(&io,&v,&rejected),"same version") && rejected && !step);
    scenario=ACTIVE;assert(cvte_preflight(&io,&v,&rejected) && !rejected && !step);
    scenario=NORMAL;assert(!cvte_preflight(&io,&v,&rejected) && !rejected && !step);
    assert(!run(NORMAL) && !run(ALTERNATE));
    image[10]^=2;assert(run(NORMAL) && !step);image[10]^=2;
    for(enum scenario s=MODEL;s<=SAME;s++)assert(run(s) && !step);
    assert(!run(DOWNGRADE) && step==5 && packets==blocks+1);
    assert(!run(BOTH_LOWER) && step==5 && packets==blocks+1);
    assert(run(BOOT_TIMEOUT) && step==1);
    assert(run(ERASE_TIMEOUT) && erase_reads==50 && packets==0 && step==4);
    assert(run(BAD_CRC) && run(BAD_ACK));
    assert(!run(RETRY) && attempts==3);
    assert(!strcmp(run(OLD_APP),"APP version mismatch") && step==5);
    assert(run(PCS_ERROR) && step==5);
    printf("CVTE 6KU: 993 packets, ACK, guard and readback tests PASS (%s)\n",real?"vendor":"synthetic");
    single_app_tests();
    return 0;
}
