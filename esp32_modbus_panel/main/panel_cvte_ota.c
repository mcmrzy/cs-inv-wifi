#include "panel_cvte_ota.h"
#include "panel_modbus.h"
#include <string.h>

static uint16_t le(const uint8_t *p) { return p[0] | ((uint16_t)p[1]<<8); }
static uint16_t be(const uint8_t *p) { return ((uint16_t)p[0]<<8) | p[1]; }

/* Signed suffix, registry code, BIN product, live 0039 and 4097 must agree.
 * The other 12KU-family identifiers are reduced-power variants. */
static const cvte_profile_t profiles[]={
    {"cvte2","PWR2KH12H1","IVMH2KUA",PANEL_PROFILE_2KU,0x60,6},
    {"cvte3","3KU","IVMH3KUA",PANEL_PROFILE_3KU,0x50,1},
    {"cvte6p","6KU","IVMH6KUB",PANEL_PROFILE_6KU_PARALLEL,0x11,3},
    {"cvte12","12KU","IVH12KUA",PANEL_PROFILE_12KU,0x40,4},
};

const cvte_profile_t *cvte_identity_profile(uint16_t id)
{
    if(id==0x43)id=0x40;
    for(unsigned i=0;i<sizeof(profiles)/sizeof(profiles[0]);i++)
        if(profiles[i].id==id)return &profiles[i];
    return NULL;
}

bool cvte_model_matches(const cvte_target_t *target,const char *model)
{
    /* Older MQTT commands omit model. The signed suffix is mandatory. */
    return !model[0] || !strcmp(model,target->profile->model) ||
           (target->profile->profile==PANEL_PROFILE_2KU && !strcmp(model,"2KU"));
}

bool cvte_version(const char *s,cvte_target_t *target)
{
    const char *suffix=strrchr(s,'-');
    if(!suffix)return false;
    *target=(cvte_target_t){0};
    for(unsigned i=0;i<sizeof(profiles)/sizeof(profiles[0]);i++)
        if(!strcmp(suffix+1,profiles[i].suffix))target->profile=&profiles[i];
    if(!target->profile)return false;
    unsigned count=target->profile->profile==PANEL_PROFILE_6KU_PARALLEL?2:1;
    for(unsigned i=0;i<count;i++){
        uint32_t v=0;
        for(unsigned j=0;j<3;j++){
            unsigned part=0;
            if(*s<'0'||*s>'9'||(*s=='0' && s[1]>='0' && s[1]<='9'))return false;
            do {
                part=10*part+(*s++-'0');
                if(part>255)return false;
            }while(*s>='0' && *s<='9');
            if(*s++!=(j==2?'-':'.'))return false;
            v=(v<<8)|part;
        }
        if(!v)return false;
        target->app[i]=v;
    }
    return s==suffix+1;
}

static bool reply(const cvte_io_t *io,const uint8_t *tx,size_t n,uint8_t *rx,size_t len)
{
    io->delay(10);
    return io->exchange(tx,n,rx,len) && (rx[0]==tx[0] || rx[0]==0x88) &&
           rx[1]==tx[1] && panel_mb_crc(rx,len-2)==le(rx+len-2);
}

static bool read_words(const cvte_io_t *io,uint8_t id,uint16_t reg,unsigned count,uint16_t *out)
{
    uint8_t tx[8],rx[41];
    if(count>18 || panel_mb_read(id,reg,count,tx)!=8 ||
       !reply(io,tx,8,rx,5+2*count) || rx[2]!=count*2)return false;
    for(unsigned i=0;i<count;i++)out[i]=be(rx+3+i*2);
    return true;
}

static bool ack(const cvte_io_t *io,const uint8_t *frame,size_t n)
{
    uint8_t rx[8];
    return reply(io,frame,n,rx,8) && !memcmp(rx+2,frame+2,4);
}

static bool command(const cvte_io_t *io,uint16_t reg,uint16_t word)
{
    uint8_t tx[11];
    return panel_mb_write(1,reg,word,tx)==11 && ack(io,tx,11);
}

static bool versions(const cvte_io_t *io,const cvte_target_t *target,uint32_t v[2])
{
    uint16_t w[2];
    v[1]=0;
    for(unsigned i=0;i<(target->app[1]?2U:1U);i++){
        if(!read_words(io,1,i?0x40a9:0x1a,2,w) || w[0]==0xffff || w[1]>255)return false;
        v[i]=((uint32_t)w[0]<<8)|w[1];
        if(!v[i])return false;
    }
    return true;
}

static bool boot(const cvte_io_t *io,bool started)
{
    uint16_t w;
    for(unsigned i=0;i<50;i++){
        if((read_words(io,1,0x4092,1,&w) || read_words(io,0x88,0x4092,1,&w)) &&
           ((w&0xf0)==0x10 || (started && (w&0xf0)==0x20)))return true;
        io->delay(200);
    }
    return false;
}

const char *cvte_preflight(const cvte_io_t *io,const cvte_target_t *target,bool *rejected)
{
    *rejected=false;
    uint16_t w[18];
    uint32_t current[2];
    if(!read_words(io,1,0x39,1,w) || cvte_identity_profile(w[0])!=target->profile)return "model mismatch (0039)";
    if(!read_words(io,1,0x4092,1,w) || (w[0]&0xf0))return "PCS not in APP";
    if(!read_words(io,1,0x4095,target->app[1]?18:3,w) || !(w[1]&1) || w[2]!=target->profile->kind)return "incompatible PCS";
    if(!versions(io,target,current))return "read APP versions";
    /* A newly signed release may restore older PCS software. The release
     * counter and task replay checks are independent of both APP versions. */
    if(current[0]==target->app[0] && current[1]==target->app[1]){
        *rejected=true;
        return "same version";
    }
    if(!read_words(io,1,0x42,1,w))return "0042 read failed";
    if(w[0]!=2)return "standby required (0042=2)";
    return NULL;
}

const char *cvte_install(const cvte_io_t *io,size_t size,const cvte_target_t *target,unsigned *packet,uint32_t actual[2])
{
    uint8_t h[26];
    *packet=0;
    actual[0]=actual[1]=0;
    if(!io->read(io->file,0,h,sizeof(h)))return "header read";
    const uint32_t bytes=((uint32_t)le(h+8)<<16)|le(h+10);
    const unsigned blocks=le(h+24);
    if(le(h)!=0xbe18 || le(h+4)!=256 || le(h+6)!=248 || le(h+12)!=target->profile->kind ||
       le(h+14)!=1 || memcmp(h+16,target->profile->product,8) || !blocks || size>512*1024 ||
       size!=(blocks+2U)*256 || !bytes || bytes%4 || (bytes-1)/248+1!=blocks)
        return "invalid PCS image";

    bool rejected;
    const char *error=cvte_preflight(io,target,&rejected);
    if(error)return error;
    uint16_t w[18];
    uint32_t current[2];

    const uint32_t total=bytes+248U;
    io->progress(0,total);
    if(!command(io,0x4000,1))return "jump ACK";
    io->delay(350);
    if(!boot(io,false))return "boot handshake";
    if(!command(io,0x4094,1))return "program start";
    if(!command(io,0x4000,0x21))return "baud ACK";
    io->delay(200);
    if(!boot(io,true))return "boot at 9600";
    if(!command(io,0x4000,2))return "erase ACK";
    for(unsigned i=0;;i++){
        if(i==50)return "erase timeout";
        io->delay(200);
        if(read_words(io,1,0x4000,1,w) && !w[0])break;
    }

    /* Packet zero is the encrypted prefix. Subsequent blocks carry code.
     * This vendor extension uses 125 words, exceeding standard FC10 limits. */
    uint32_t confirmed=0;
    for(unsigned i=0;i<=blocks;i++){
        *packet=i;
        unsigned len=i==blocks?bytes-(i-1)*248:248;
        uint8_t tx[259]={1,0x10,0x40,1,0,1+len/2,2+len,i>>8,i};
        if(!io->read(io->file,128+i*256,tx+9,len))return "cache read";
        for(unsigned j=9;j<9+len;j+=2){
            uint8_t b=tx[j]; tx[j]=tx[j+1]; tx[j+1]=b;
        }
        uint16_t crc=panel_mb_crc(tx,9+len);
        tx[9+len]=crc; tx[10+len]=crc>>8;
        for(unsigned attempt=1;!ack(io,tx,11+len);attempt++){
            if(attempt==5)return "packet ACK";
            io->delay(100);
        }
        /* Count a block only after a matching acknowledgement, never on retry. */
        confirmed+=len;
        io->progress(confirmed,total);
    }
    if(!command(io,0x4094,2))return "finish ACK";
    io->delay(4000);

    for(unsigned i=0;i<40;i++){
        if(read_words(io,1,0x4092,1,w) && !(w[0]&0xf0) &&
           read_words(io,1,0x39,1,w) && cvte_identity_profile(w[0])==target->profile &&
           read_words(io,1,0x4090,1,w) && !(w[0]&0xf0) &&
           versions(io,target,current)){
            if(current[0]==target->app[0] && current[1]==target->app[1])return NULL;
            actual[0]=current[0];actual[1]=current[1];
        }
        io->delay(500);
    }
    return actual[0]?"APP version mismatch":"APP/status/version readback";
}
