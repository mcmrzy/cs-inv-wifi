/* Unified C3 only. Included by offline_cache.c, serialized by s_mutex.
 * Variable records per erase sector. The first 12 bytes identify one
 * journal generation. No writes to otadata, no pseudo application header.
 * A committed record remains pending until its MQTT PUBACK is persisted. */
#ifndef SPARE_HOST
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_rom_crc.h"
#endif
#ifndef SPARE_HOST
_Static_assert(MAX_BATCH_ITEMS==1,"slot overflow requires one record per batch");
#endif
#define SLOT_SECTOR 4096U
#define SLOT_BYTES 0x1a0000U
#define SLOT_MAGIC 0x35474f4cU
#define SLOT_COMMIT 0x33aa55ccU
#define SLOT_LIMIT (3U*(SLOT_BYTES/SLOT_SECTOR))
typedef struct { uint32_t magic,gen[2],state[3]; } SpareHeader;
_Static_assert(sizeof(SpareHeader)+3*sizeof(OfflineCacheItem)<=SLOT_SECTOR,"slot record layout");
_Static_assert(sizeof(OfflineCacheItem)==1096,"change journal magic before changing record format");
static struct {
    const esp_partition_t *part;
    SpareHeader header;
    unsigned head,end,count;
    bool scanned,owned;
} spare;
static bool primary_mounted;

static const esp_partition_t *spare_partition(bool esp)
{
    const esp_partition_t *run=esp_ota_get_running_partition();
    const esp_partition_t *next=esp_ota_get_next_update_partition(NULL);
    if(!run || !next || run!=esp_ota_get_boot_partition() || run==next ||
       run->size!=SLOT_BYTES || next->size!=SLOT_BYTES || next->readonly || next->encrypted ||
       !((run->address==0x20000 && next->address==0x1c0000) ||
         (run->address==0x1c0000 && next->address==0x20000)))return NULL;
    esp_ota_img_states_t state;
    esp_err_t err=esp_ota_get_state_partition(run,&state);
    /* A serially provisioned image without otadata may take its first
     * signed ESP update, but may never start a journal or stage a PCS. */
    if(err==ESP_OK ? state!=ESP_OTA_IMG_VALID : !(esp && err==ESP_ERR_NOT_FOUND))return NULL;
    return next;
}

static size_t spare_state_offset(unsigned i){
    return (i/3)*SLOT_SECTOR+offsetof(SpareHeader,state)+(i%3)*4;
}
static size_t spare_record_offset(unsigned i){
    return (i/3)*SLOT_SECTOR+sizeof(SpareHeader)+(i%3)*sizeof(OfflineCacheItem);
}

/* Slot format v6. Each sector starts with an immutable generation header.
 * Write metadata and body first, commit last. State zero = PUBACK saved.
 * The 0.6.55 fixed journal stays readable until all its records are ACKed. */
#include "panel_slot_codec.inc"
#define SLOT_V6 0x36474f4cU
#define SLOT_START 12U
typedef struct {
    uint32_t state;
    uint16_t length, inverse;
    uint32_t timestamp, crc;
    uint8_t body[1088];
} SlotRecord;
#define SLOT_META offsetof(SlotRecord,body)
_Static_assert(SLOT_META==16 && offsetof(SpareHeader,state)==SLOT_START,"journal layout");
static unsigned slot_size(const SlotRecord *r){return r->length & 0xfffU;}
static unsigned slot_step(unsigned n){return SLOT_META+((n+3U)&~3U);}
static unsigned slot_sector(unsigned pos){return pos&~(SLOT_SECTOR-1U);}

static bool slot_read(unsigned pos,void *buf,unsigned n){
    return esp_partition_read(spare.part,pos,buf,n)==ESP_OK;
}
static bool slot_valid(const SlotRecord *r,unsigned pos){
    unsigned n=slot_size(r);
    return (r->length^r->inverse)==0xffff && n && n<=sizeof r->body &&
        (r->length>>12)<=SLOT_DELTA && pos+slot_step(n)<=slot_sector(pos)+SLOT_SECTOR;
}
static uint32_t slot_crc(const SlotRecord *r){
    uint32_t seed=esp_rom_crc32_le(0,(const uint8_t*)&r->length,8);
    return esp_rom_crc32_le(seed,r->body,slot_size(r));
}
static void slot_note(unsigned pos){
    if(!spare.count++)spare.head=pos;
}

static bool spare_scan(const esp_partition_t *p){
    if(!p)return false;
    if(spare.scanned)return spare.part==p;
    spare.part=p;
    spare.count=spare.end=0;
    SlotRecord r;
    for(unsigned sector=0;sector<SLOT_BYTES;sector+=SLOT_SECTOR){
        SpareHeader h;
        if(!slot_read(sector,&h,sizeof h))return false;
        if(!sector){
            if(h.magic!=SLOT_MAGIC && h.magic!=SLOT_V6)break;
            spare.header=h;
        }else if(memcmp(&h,&spare.header,SLOT_START))break;
        if(h.magic==SLOT_MAGIC){
            unsigned i=sector/SLOT_SECTOR*3;
            for(unsigned j=0;j<3;j++)
                if(h.state[j] && h.state[j]!=UINT32_MAX)slot_note(i+j);
            spare.end=i+3;
        }else{
            unsigned end=sector+SLOT_SECTOR;
            for(unsigned pos=sector+SLOT_START;pos+SLOT_META<=end;){
                if(!slot_read(pos,&r,SLOT_META))return false;
                if(r.state==UINT32_MAX)break;
                if(!slot_valid(&r,pos))return false;
                if(r.state)slot_note(pos);
                pos+=slot_step(slot_size(&r));
            }
            /* A reset can leave an uncommitted body at the tail. */
            spare.end=end;
        }
    }
    spare.scanned=true;
    return true;
}

/* Read only a sector's independent baseline. Raw-first sectors use full
 * frames until the next erase boundary. Never depend on a damaged base. */
static bool slot_base(unsigned pos,SlotRecord *r){
    unsigned start=slot_sector(pos)+SLOT_START;
    if(!slot_read(start,r,SLOT_META) || !slot_valid(r,start))return false;
    unsigned n=slot_size(r);
    return r->length>>12==SLOT_FULL && (n==SLOT_RUN || n==SLOT_BMS) &&
        slot_read(start+SLOT_META,r->body,n) && slot_crc(r)==r->crc;
}

static bool spare_append(OfflineCacheItem *item){
    if(spare.owned || !spare_scan(spare_partition(false)))return false;
    if(!spare.count){
        spare.head=spare.end=0;
        spare.header.magic=SLOT_V6;
        esp_fill_random(spare.header.gen,sizeof spare.header.gen);
    }
    if(spare.header.magic!=SLOT_V6 || spare.end>=SLOT_BYTES)return false;
    unsigned pos=spare.end;
    SlotRecord *r=malloc(sizeof *r);
    if(!r)return false;
    uint8_t frame[SLOT_BMS],delta[SLOT_MASK+SLOT_BMS];
    unsigned full=strcmp(item->topic,SLOT_ROUTE)?0:slot_heartbeat(item->payload,frame,0);
    unsigned kind=SLOT_RAW,n;
    if(full){
        kind=SLOT_FULL;n=full;
        if(pos!=slot_sector(pos) && slot_base(pos,r) && slot_size(r)==full){
            unsigned d=slot_delta(delta,frame,r->body,full,0);
            if(d<full && pos+slot_step(d)<=slot_sector(pos)+SLOT_SECTOR){
                n=d;kind=SLOT_DELTA;
            }
        }
        memcpy(r->body,kind==SLOT_FULL?frame:delta,n);
    }else{
        unsigned t=strlen(item->topic)+1;
        n=t+strlen(item->payload)+1;
        memcpy(r->body,item->topic,t);
        memcpy(r->body+t,item->payload,n-t);
    }
    if(pos+slot_step(n)>slot_sector(pos)+SLOT_SECTOR)pos=slot_sector(pos)+SLOT_SECTOR;
    if(pos>=SLOT_BYTES){free(r);return false;}
    const esp_partition_t *p=spare.part;
    if(pos==slot_sector(pos)){
        if(esp_partition_erase_range(p,pos,SLOT_SECTOR)!=ESP_OK ||
           esp_partition_write(p,pos,&spare.header,SLOT_START)!=ESP_OK)goto fail;
        pos+=SLOT_START;
    }
    r->length=n|(kind<<12);
    r->inverse=~r->length;
    r->timestamp=item->timestamp;
    r->crc=slot_crc(r);
    const uint32_t commit=SLOT_COMMIT;
    if(esp_partition_write(p,pos+4,&r->length,SLOT_META-4+n)!=ESP_OK ||
       esp_partition_write(p,pos,&commit,4)!=ESP_OK)goto fail;
    free(r);
    spare.end=pos+slot_step(n);
    slot_note(pos);
    return true;
fail:
    free(r);spare.scanned=false;
    return false;
}

static bool slot_unpack(SlotRecord *r,OfflineCacheItem *item,unsigned pos){
    unsigned n=slot_size(r),kind=r->length>>12;
    if(!slot_read(pos+SLOT_META,r->body,n) || r->crc!=slot_crc(r))return false;
    item->timestamp=r->timestamp;
    if(kind==SLOT_RAW){
        const uint8_t *sep=memchr(r->body,0,n);
        if(!sep || r->body[n-1])return false;
        unsigned t=sep-r->body+1;
        if(t>sizeof item->topic || n<=t || n-t>sizeof item->payload)return false;
        memcpy(item->topic,r->body,t);
        memcpy(item->payload,r->body+t,n-t);
        return true;
    }
    strcpy(item->topic,SLOT_ROUTE);
    if(kind==SLOT_FULL)return slot_heartbeat(item->payload,r->body,n)!=0;
    /* Scratch in the destination until the frame is reconstructed. */
    uint8_t *delta=(uint8_t*)item->payload,frame[SLOT_BMS];
    if(n>SLOT_MASK+SLOT_BMS)return false;
    memcpy(delta,r->body,n);
    if(!slot_base(pos,r))return false;
    unsigned full=slot_size(r);
    return slot_delta(delta,frame,r->body,full,n)==n && slot_heartbeat(item->payload,frame,full);
}

static bool slot_pending(OfflineCacheItem *item,unsigned *state_pos,unsigned *next){
    SlotRecord r;
    while(spare.head<spare.end){
        unsigned i=spare.head;
        if(spare.header.magic==SLOT_MAGIC){
            *state_pos=spare_state_offset(i);
            if(!slot_read(*state_pos,&r.state,4))return false;
            if(r.state && r.state!=UINT32_MAX){
                *next=i+1;
                return slot_read(spare_record_offset(i),item,sizeof *item) &&
                    !item->topic[sizeof item->topic-1] && !item->payload[sizeof item->payload-1] &&
                    item->index==esp_rom_crc32_le(0,(const uint8_t*)item,offsetof(OfflineCacheItem,index));
            }
            spare.head++;continue;
        }
        unsigned end=slot_sector(i)+SLOT_SECTOR;
        if(i==slot_sector(i)){spare.head+=SLOT_START;continue;}
        if(i+SLOT_META>end){spare.head=end;continue;}
        if(!slot_read(i,&r,SLOT_META))return false;
        if(r.state==UINT32_MAX){spare.head=end;continue;}
        if(!slot_valid(&r,i))return false;
        *next=i+slot_step(slot_size(&r));
        if(r.state){
            *state_pos=i;
            return slot_unpack(&r,item,i);
        }
        spare.head=*next;
    }
    return false;
}

static bool spare_replay(bool (*send)(const char *,const char *,uint32_t)){
    if(!spare.scanned || spare.owned || !spare.count || spare.part!=spare_partition(false))return false;
    OfflineCacheItem *item=malloc(sizeof *item);
    if(!item)return false;
    unsigned state_pos=0,next=0;
    bool ok=slot_pending(item,&state_pos,&next);
    unsigned i=spare.head;
    if(ok){
        xSemaphoreGive(s_mutex);
        ok=send(item->topic,item->payload,item->timestamp);
        xSemaphoreTake(s_mutex,portMAX_DELAY);
    }
    free(item);
    const uint32_t ack=0;
    if(!ok || i!=spare.head || spare.owned ||
       esp_partition_write(spare.part,state_pos,&ack,4)!=ESP_OK)return false;
    spare.head=next;spare.count--;
    return true;
}

/* Freeze overflow writes until the coordinator has released the OTA owner. */
const esp_partition_t *offline_slot_claim(bool esp){
    if(!s_initialized || xSemaphoreTake(s_mutex,portMAX_DELAY)!=pdTRUE)return NULL;
    const esp_partition_t *p=spare_partition(esp);
    if(spare.owned || !spare_scan(p) || spare.count || s_batch_count ||
       (primary_mounted && (s_total_msgs || find_min_seq()!=UINT32_MAX)))p=NULL;
    if(p){spare.owned=true;spare.scanned=false;}
    xSemaphoreGive(s_mutex);
    return p;
}
void offline_slot_release(void){
    if(!s_initialized)return;
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    spare.owned=false;
    xSemaphoreGive(s_mutex);
}
