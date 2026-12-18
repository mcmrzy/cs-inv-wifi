#include "panel_cvte_ota.h"
/* One FC03 per background slot. Never publish half a version pair or carry
 * it across a USB upgrade, a bus reconfiguration, or an identity change. */
static struct {
    uint32_t context,stamp,revision;
    uint32_t versions[2];
    const cvte_profile_t *profile;
} cvte_cache;

static const cvte_profile_t *cvte_identity(const panel_snapshot_t *s,uint32_t now)
{
    uint16_t id;
    if(!panel_value(s,0x39,&id) || now-panel_stamp(s,0x39)>=PANEL_FRESH_MS)return NULL;
    const cvte_profile_t *p=cvte_identity_profile(id);
    return p && p->profile==s->auto_profile?p:NULL;
}

uint32_t panel_cvte_info(const char *model,char *version)
{
    if(!s_lock || xSemaphoreTake(s_lock,pdMS_TO_TICKS(10))!=pdTRUE)return 0;
    uint32_t now=uptime(NULL),a=cvte_cache.versions[0],b=cvte_cache.versions[1];
    const cvte_profile_t *p=cvte_identity(&s_shared,now);
    uint32_t rev=p && !strcmp(p->model,model) && p==cvte_cache.profile && cvte_cache.context==s_shared.context_generation &&
        now-cvte_cache.stamp<180000U?cvte_cache.revision:0;
    xSemaphoreGive(s_lock);
    if(rev && version && !b)
        snprintf(version,32,"%u.%u.%u-%s",(unsigned)(a>>16)&255U,
            (unsigned)(a>>8)&255U,(unsigned)a&255U,p->suffix);
    else if(rev && version)
        snprintf(version,32,"%u.%u.%u-%u.%u.%u-cvte6p",
            (unsigned)(a>>16)&255U,(unsigned)(a>>8)&255U,(unsigned)a&255U,
            (unsigned)(b>>16)&255U,(unsigned)(b>>8)&255U,(unsigned)b&255U);
    return rev;
}

static bool cvte_poll_version(uint32_t now)
{
    static uint32_t next,context,primary,first_ms;
    static const cvte_profile_t *last;
    const cvte_profile_t *p=cvte_identity(&s_live,now);
    if(!p){
        primary=0;next=now;
        return false;
    }
    if(context!=s_live.context_generation || last!=p){
        last=p;
        context=s_live.context_generation;
        primary=0;next=now;
    }
    if((int32_t)(now-next)<0)return false;
    if(now-first_ms>5000U)primary=0;
    uint16_t w[2];
    uint8_t exception=0;
    if(read_regs(NULL,primary?0x40a9:0x1a,2,w,&exception)!=PANEL_IO_OK ||
       w[1]>255 || !(w[0]|w[1]) || w[0]==0xffff){
        primary=0;next=now+15000U;
        return true;
    }
    uint32_t v=((uint32_t)w[0]<<8)|w[1];
    if(!primary && p->profile==PANEL_PROFILE_6KU_PARALLEL){
        primary=v;first_ms=now;
    }else{
        if(!primary){primary=v;v=0;}
        xSemaphoreTake(s_lock,portMAX_DELAY);
        if(cvte_cache.profile!=p || cvte_cache.context!=context || cvte_cache.versions[0]!=primary ||
           cvte_cache.versions[1]!=v || now-cvte_cache.stamp>=180000U){
            cvte_cache.revision++;
            if(!cvte_cache.revision)cvte_cache.revision=1;
        }
        cvte_cache.profile=p;
        cvte_cache.context=context;
        cvte_cache.stamp=now;
        cvte_cache.versions[0]=primary;
        cvte_cache.versions[1]=v;
        xSemaphoreGive(s_lock);
        primary=0;next=now+60000U;
    }
    return true;
}
