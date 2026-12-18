#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SPARE_HOST 1
#define ESP_OK 0
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_OTA_IMG_VALID 2
#define pdTRUE 1
#define portMAX_DELAY 1000
typedef int esp_err_t,esp_ota_img_states_t;
typedef struct { uint32_t address,size;bool readonly,encrypted; } esp_partition_t;
typedef struct { char topic[64],payload[1024];uint32_t timestamp,index; } OfflineCacheItem;
static esp_partition_t parts[]={{0x20000,0x1a0000,0,0},{0x1c0000,0x1a0000,0,0}};
static unsigned char mem[2][0x1a0000];
static int running,boot,state=ESP_OTA_IMG_VALID,err,locked,fail_write,fail_erase,read_err;
static bool s_initialized=true,ack;
static int s_mutex=1,s_batch_count,s_total_msgs;
static uint32_t seq=UINT32_MAX,nonce,expected;
static uint32_t find_min_seq(void){return seq;}
static int xSemaphoreTake(int m,int t){assert(m && t && !locked);return locked=1;}
static void xSemaphoreGive(int m){assert(m && locked);locked=0;}
static const esp_partition_t *esp_ota_get_running_partition(void){return parts+running;}
static const esp_partition_t *esp_ota_get_boot_partition(void){return parts+boot;}
static const esp_partition_t *esp_ota_get_next_update_partition(void *p){assert(!p);return parts+!running;}
static int esp_ota_get_state_partition(const esp_partition_t *p,int *s){assert(p==parts+running);*s=state;return err;}
static void esp_fill_random(void *p,size_t n){assert(n==8);memset(p,++nonce,n);}
static uint32_t esp_rom_crc32_le(uint32_t seed,const uint8_t *p,size_t n){
    while(n--)seed=seed*37u+*p++;
    return seed;
}
static unsigned char *addr(const esp_partition_t *p,size_t off,size_t len){
    assert(p==parts+!running && off<=p->size && len<=p->size-off);
    return mem[!running]+off;
}
static int esp_partition_read(const esp_partition_t *p,size_t off,void *out,size_t n){
    if(read_err)return -1;
    memcpy(out,addr(p,off,n),n);return 0;
}
static int esp_partition_erase_range(const esp_partition_t *p,size_t off,size_t n){
    assert(!(off%4096) && !(n%4096) && state==ESP_OTA_IMG_VALID && boot==running);
    if(fail_erase)return -1;
    memset(addr(p,off,n),255,n);return 0;
}
static int esp_partition_write(const esp_partition_t *p,size_t off,const void *bytes,size_t n){
    unsigned char *dest=addr(p,off,n);const unsigned char *src=bytes;
    if(fail_write && --fail_write==0)return -1;
    for(size_t i=0;i<n;i++){assert((dest[i]&src[i])==src[i]);dest[i]&=src[i];}
    return 0;
}
#include "../full/panel_spare.inc"
#include "../full/panel_cvte_stage.inc"
static void reset_ram(void){
    memset(&spare,0,sizeof spare);cvte_slot=NULL;cvte_bytes=cvte_limit=0;
    assert(!locked);
}
static bool send_item(const char *topic,const char *payload,uint32_t stamp){
    assert(!locked && !strcmp(topic,"v3/report") && !strcmp(payload,"{\"mode\":2}") && stamp==expected);
    if(ack)expected++;
    return ack;
}
static bool replay(void){
    xSemaphoreTake(1,1);bool ok=spare_replay(send_item);xSemaphoreGive(1);return ok;
}
static bool append(unsigned n){
    OfflineCacheItem item={.topic="v3/report",.payload="{\"mode\":2}",.timestamp=n};
    xSemaphoreTake(1,1);bool ok=spare_append(&item);xSemaphoreGive(1);return ok;
}
static void cycle(void){
    char d[96];
    reset_ram();memset(mem[running],0xe9,sizeof mem[0]);memset(mem[!running],0xe9,sizeof mem[0]);
    primary_mounted=true;
    state=1;assert(!append(1) && !offline_slot_claim(true) && !offline_slot_claim(false));
    state=ESP_OTA_IMG_VALID;boot=!running;assert(!append(1) && !offline_slot_claim(false));boot=running;
    err=ESP_ERR_NOT_FOUND;assert(!append(1) && !offline_slot_claim(false));
    assert(offline_slot_claim(true));offline_slot_release();err=0;
    parts[!running].readonly=true;assert(!offline_slot_claim(true));parts[!running].readonly=false;
    parts[!running].size--;assert(!offline_slot_claim(true));parts[!running].size++;
    read_err=1;assert(!offline_slot_claim(true));read_err=0;
    seq=8;assert(!offline_slot_claim(true));seq=UINT32_MAX;
    s_total_msgs=1;assert(!offline_slot_claim(false));s_total_msgs=0;
    s_batch_count=1;assert(!offline_slot_claim(true));s_batch_count=0;
    assert(mem[!running][0]==0xe9);
    expected=1;ack=false;
    assert(append(1) && append(2) && !replay());
    fail_write=2;assert(!append(3)); /* lost power after body, before commit */
    reset_ram();assert(spare_scan(spare_partition(false)) && spare.count==2);
    assert(append(3) && !offline_slot_claim(false) && !offline_slot_claim(true));
    ack=true;assert(replay());
    reset_ram();assert(spare_scan(spare_partition(false)) && spare.count==2 && expected==2);
    fail_write=1;assert(!replay());expected--; /* ACK was not persisted */
    reset_ram();assert(spare_scan(spare_partition(false)) && spare.count==2);
    unsigned corrupt=spare.head+SLOT_META;
    mem[!running][corrupt]^=1;
    assert(!replay() && !offline_slot_claim(true));mem[!running][corrupt]^=1;
    assert(replay() && replay() && !spare.count);
    expected=1;
    unsigned stored=0;
    while(append(stored+1))stored++;
    assert(stored>SLOT_LIMIT && !offline_slot_claim(true));
    reset_ram();assert(spare_scan(spare_partition(false)) && spare.count==stored);
    for(unsigned i=0;i<stored;i++)assert(replay());
    assert(!spare.count && expected==stored+1);
    primary_mounted=false;
    assert(cvte_stage_open(254464,d,sizeof d) && !offline_slot_claim(true) && !append(5));
    uint8_t data[1024],got[1024];memset(data,0x5a,sizeof data);data[0]=0xe9;
    fail_erase=1;assert(!cvte_stage_write(data,13));fail_erase=0;
    fail_write=1;assert(!cvte_stage_write(data,13));
    assert(cvte_stage_write(data,13) && !cvte_stage_read(NULL,0,got,13));
    for(size_t i=13;i<254464;){
        size_t n=254464-i;if(n>sizeof data)n=sizeof data;
        assert(cvte_stage_write(data,n));i+=n;
    }
    assert(!cvte_stage_write(data,1) && !cvte_stage_read(NULL,254463,got,2));
    assert(cvte_stage_read(NULL,13,got,sizeof got) && !memcmp(data,got,sizeof got));
    assert(cvte_stage_read(NULL,254463,got,1));
    assert(mem[!running][0]==255 && mem[!running][4096]==0xe9);
    reset_ram();assert(offline_slot_claim(true) && !append(99));offline_slot_release();
    assert(append(1));
    for(size_t i=0;i<sizeof mem[0];i++)assert(mem[running][i]==0xe9);
}
static void heartbeat(OfflineCacheItem *item,unsigned id,unsigned mode){
    strcpy(item->topic,SLOT_ROUTE);
    item->timestamp=id;
    uint32_t x=id*0x9e3779b1U;
    char *p=item->payload;
    p+=sprintf(p,"{\"run\":[");
    for(unsigned i=0;i<87;i++){
        if(i)*p++=',';
        x=x*1664525U+1013904223U;
        if(mode!=2 && i%10==0)p+=sprintf(p,"null");
        else p+=sprintf(p,"%u",mode==2?x>>16:(i%5==0?(i*123+id)%65536:i*12));
    }
    if(!mode){strcpy(p,"]}");return;}
    p+=sprintf(p,"],\"bms_summary\":{\"layout\":1,\"bytes\":[");
    for(unsigned i=0;i<100;i++){
        x=x*1664525U+1013904223U;
        p+=sprintf(p,"%s%u",i?",":"",mode==2?x>>24:(i%9?i:(id+i)%256));
    }
    sprintf(p,"],\"age_ms\":%u}}",id%2?id*5:UINT32_MAX);
}
static unsigned profile;
static bool check_frame(const char *t,const char *p,uint32_t stamp){
    OfflineCacheItem it;
    heartbeat(&it,expected,profile);
    assert(stamp==expected && !strcmp(t,it.topic) && !strcmp(p,it.payload));
    expected++;
    return true;
}
static bool next_frame(void){
    xSemaphoreTake(1,1);bool sent=spare_replay(check_frame);xSemaphoreGive(1);return sent;
}
static void capacity(unsigned mode){
    reset_ram();memset(mem[!running],255,SLOT_BYTES);profile=mode;
    OfflineCacheItem it;
    unsigned n=0;
    for(;;){
        heartbeat(&it,n+1,mode);
        if(!spare_append(&it))break;
        n++;
    }
    assert(n>=3360);
    printf("PASS slot profile %u: %u frames in 1664 KiB, %u bytes/frame including sector overhead\n",mode,n,SLOT_BYTES/n);
    reset_ram();assert(spare_scan(spare_partition(false)) && spare.count==n);
    expected=1;
    assert(next_frame());
    reset_ram();assert(spare_scan(spare_partition(false)) && spare.count==n-1);
    assert(!offline_slot_claim(true));
    while(spare.count)assert(next_frame());
    assert(expected==n+1 && offline_slot_claim(true));offline_slot_release();
}
static OfflineCacheItem raw;
static bool check_raw(const char *t,const char *p,uint32_t stamp){
    return !strcmp(t,raw.topic) && !strcmp(p,raw.payload) && stamp==raw.timestamp;
}
static void mixed(void){
    reset_ram();memset(mem[!running],255,SLOT_BYTES);
    profile=1;expected=1;
    OfflineCacheItem a;
    heartbeat(&a,1,1);assert(spare_append(&a));
    unsigned second=spare.end;
    heartbeat(&a,2,1);assert(spare_append(&a));
    assert(mem[!running][second+5]>>4==SLOT_DELTA);
    heartbeat(&a,3,1);fail_write=2;assert(!spare_append(&a));
    reset_ram();assert(spare_scan(spare_partition(false)) && spare.count==2);
    assert(next_frame());
    /* ACK does not erase the reference. A damaged baseline must stop replay. */
    mem[!running][SLOT_START+SLOT_META]^=1;
    assert(!next_frame() && !offline_slot_claim(true));
    mem[!running][SLOT_START+SLOT_META]^=1;
    assert(spare_append(&a) && next_frame() && next_frame());
    memset(&raw,'x',sizeof raw);raw.topic[63]=raw.payload[1023]=0;
    assert(spare_append(&raw));
    xSemaphoreTake(1,1);assert(spare_replay(check_raw));xSemaphoreGive(1);
    strcpy(raw.topic,SLOT_ROUTE);
    strcpy(raw.payload,"{\"run\":[-1,2],\"new\":true}");
    assert(spare_append(&raw));
    xSemaphoreTake(1,1);assert(spare_replay(check_raw));xSemaphoreGive(1);
    heartbeat(&a,4,0);assert(spare_append(&a));
    mem[!running][SLOT_START+6]^=1;
    reset_ram();assert(!offline_slot_claim(true) && !offline_slot_claim(false));
    mem[!running][SLOT_START+6]^=1;
    assert(spare_scan(spare_partition(false)) && spare.count==1);
    profile=0;assert(next_frame());
    puts("PASS flash faults: missing commit, ACKed reference corruption, invalid length, max raw and fallback");
}
static void legacy(void){
    reset_ram();memset(mem[!running],255,SLOT_BYTES);
    SpareHeader h={SLOT_MAGIC,{123,456},{0,SLOT_COMMIT,UINT32_MAX}};
    OfflineCacheItem item={.topic="v3/report",.payload="{\"mode\":2}",.timestamp=78};
    item.index=esp_rom_crc32_le(0,(const uint8_t*)&item,offsetof(OfflineCacheItem,index));
    memcpy(mem[!running],&h,sizeof h);
    memcpy(mem[!running]+spare_record_offset(1),&item,sizeof item);
    assert(!offline_slot_claim(false) && spare.count==1 && !append(79));
    ack=true;expected=78;
    assert(replay() && append(79) && replay());
}
static void wire(void){
    char p[1024],out[1024];uint8_t data[SLOT_BMS];
    unsigned count=0;
    while(fgets(p,sizeof p,stdin)){
        p[strcspn(p,"\r\n")]=0;
        unsigned n=slot_heartbeat(p,data,0);
        assert(n && slot_heartbeat(out,data,n)==n && !strcmp(p,out));count++;
    }
    assert(count>=8);printf("PASS %u production telemetry round trips\n",count);
}

int main(int argc,char **argv){
    if(argc>1){assert(!strcmp(argv[1],"wire"));wire();return 0;}
    cycle();running=boot=1;cycle();
    legacy();mixed();capacity(0);capacity(1);capacity(2);
    puts("PASS spare: A/B, rollback interlocks, legacy journal, retry, reset, CRC, ACK, 254464-byte staging");
    return 0;
}
