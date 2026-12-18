#include "panel_preferences.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "sdkconfig.h"
#else
#define CONFIG_PANEL_LED_BRIGHTNESS 128
#endif

static StaticSemaphore_t lock_storage;
static SemaphoreHandle_t lock;
static portMUX_TYPE init_guard=portMUX_INITIALIZER_UNLOCKED;
static bool loaded, using_reserve;
static panel_preferences_t committed;
#if defined(PANEL_USB_UNIFIED_RELEASE) || defined(PANEL_FLOW_TRIAL) || defined(PANEL_BMS_VOLTAGE_TEST)
#define DEFAULT_HOME PANEL_FOCUS_FLOW
#else
#define DEFAULT_HOME PANEL_FOCUS_POWER
#endif
static const panel_preferences_t defaults={1,1,1,480,2,{PANEL_DISPLAY_DEFAULT_BRIGHTNESS,PANEL_DISPLAY_DEFAULT_TIMEOUT_INDEX},
    {CONFIG_PANEL_LED_BRIGHTNESS,PANEL_BEEP_HIGH},0,DEFAULT_HOME,false};

static bool take(unsigned wait_ticks)
{
    taskENTER_CRITICAL(&init_guard);
    if(!lock)lock=xSemaphoreCreateMutexStatic(&lock_storage);
    taskEXIT_CRITICAL(&init_guard);
    return lock && xSemaphoreTake(lock,wait_ticks)==pdTRUE;
}
static bool valid(const panel_preferences_t *p)
{
    return p && p->night<=1 && p->home_focus<PANEL_FOCUS_COUNT && p->alarm<=1 && p->buzzer<=1 && p->blank<=1 && p->style<=3 &&
        p->timezone>=-720 && p->timezone<=840 && panel_display_valid(p->display) &&
        p->feedback.beep_mode>0 && p->feedback.beep_mode<PANEL_BEEP_COUNT;
}
static void decode(const uint8_t b[16],panel_preferences_t *p)
{
    /* Duration-era records used byte13 and had one fixed electrical amplitude.
     * Preserve that amplitude as HIGH, including a separately saved OFF flag.
     * New volume levels live in the spare extension so old firmware still sees
     * the normal 70ms mode if it reads this record after a rollback. */
    panel_feedback_settings_t feedback=defaults.feedback;
    if(b[13])feedback.led_brightness=b[12];
    if(b[15]==0xb2)feedback.beep_mode=b[14];
    *p=(panel_preferences_t){b[4],b[5],b[6],(int16_t)(b[8]|((uint16_t)b[9]<<8)),b[7],{b[10],b[11]},feedback,0,0,false};
    if(b[15]==0xb2){
        p->night=(b[13]>>4)&1U;
        /* Old b2 records used only the low beep-mode bits. Opt in explicitly. */
        p->ha_enabled=(b[13]&15U)==(PANEL_BEEP_NORMAL|8U);
        p->home_focus=(b[13]&0x80U)?PANEL_FOCUS_FLOW:(b[13]>>5)&3U;
        if(!(b[13]&0x80U) && p->home_focus==3)p->home_focus=PANEL_FOCUS_COUNT;
    }
}
static void encode(const panel_preferences_t *p,uint8_t b[16])
{
    memset(b,0,16);b[0]='M';b[1]='B';b[2]=1;b[3]=16;
    b[4]=(uint8_t)p->alarm;b[5]=(uint8_t)p->buzzer;b[6]=(uint8_t)p->blank;b[7]=p->style;
    b[8]=(uint8_t)p->timezone;b[9]=(uint8_t)((uint16_t)p->timezone>>8);
    b[10]=p->display.brightness;b[11]=p->display.timeout_index;
    /* Keep bits 5..6 valid for rollback. Older firmware sees Flow as Power. */
    b[12]=p->feedback.led_brightness;
    b[13]=PANEL_BEEP_NORMAL | (p->night<<4) | (p->home_focus==PANEL_FOCUS_FLOW?0x80U:(unsigned)p->home_focus<<5);
    if(p->ha_enabled)b[13]|=8U;
    b[14]=p->feedback.beep_mode;b[15]=0xb2;
}
static bool missing(esp_err_t err)
{return err==ESP_ERR_NVS_NOT_FOUND || err==ESP_ERR_NVS_TYPE_MISMATCH;}

static esp_err_t open_preferences(bool reserve,nvs_open_mode_t mode,nvs_handle_t *h)
{
    /* factory_identity_init() initializes this partition before the panel starts.
     * The separate namespace keeps preference writes away from identity keys. */
    return reserve?nvs_open_from_partition("factory","panel_prefs",mode,h):nvs_open("direct_ui",mode,h);
}

static esp_err_t load_reserve(void)
{
    nvs_handle_t h;
    esp_err_t err=open_preferences(true,NVS_READONLY,&h);
    if(err!=ESP_OK)return err;
    uint8_t b[16];size_t size=sizeof(b);
    err=nvs_get_blob(h,"prefs",b,&size);
    nvs_close(h);
    if(err!=ESP_OK)return err;
    if(size!=sizeof(b) || b[0]!='M' || b[1]!='B' || b[2]!=1 || b[3]!=sizeof(b))return ESP_ERR_INVALID_STATE;
    panel_preferences_t next;
    decode(b,&next);
    if(!valid(&next))return ESP_ERR_INVALID_STATE;
    committed=next;
    return ESP_OK;
}

static bool load(void)
{
    if(loaded)return true;
    committed=defaults;
    using_reserve=false;
    esp_err_t err=load_reserve();
    if(err==ESP_OK){using_reserve=true;loaded=true;return true;}
    if(err!=ESP_ERR_NVS_NOT_FOUND && err!=ESP_ERR_NVS_NOT_INITIALIZED && err!=ESP_ERR_NVS_PART_NOT_FOUND){
#ifdef ESP_PLATFORM
        ESP_LOGW("panel_prefs","Cannot read reserve settings: %s",esp_err_to_name(err));
#endif
        return false;
    }
    nvs_handle_t h;
    err=open_preferences(false,NVS_READONLY,&h);
    if(err==ESP_ERR_NVS_NOT_FOUND){loaded=true;return true;}
    if(err!=ESP_OK)return false;
    uint8_t b[16];size_t size=sizeof(b);
    panel_preferences_t next;
    err=nvs_get_blob(h,"prefs",b,&size);
    if(err==ESP_OK && size>=3 && b[0]=='M' && b[1]=='B'){
        if(b[2]>1)goto unavailable; /* Preserve a newer record on rollback. */
        if(size==sizeof(b) && b[2]==1 && b[3]==16){
            decode(b,&next);
            if(valid(&next)){committed=next;nvs_close(h);loaded=true;return true;}
        }
    }else if(err!=ESP_OK && !missing(err)){
        /* An oversized blob may be from a newer version. */
        goto unavailable;
    }
    /* Read old records only when the new authoritative blob is absent/corrupt.
     * Explicit legacy blank OFF wins over the old display timer word. */
    uint16_t v;int16_t tz;uint8_t style;uint32_t word;
#define READ_OLD(call, use) do {err=(call);if(err==ESP_OK){use;}else if(!missing(err))goto unavailable;} while(0)
    READ_OLD(nvs_get_u16(h,"alarm",&v), if(v<=1)committed.alarm=v);
    READ_OLD(nvs_get_u16(h,"buzzer",&v), if(v<=1)committed.buzzer=v);
    READ_OLD(nvs_get_u16(h,"blank",&v), if(v<=1)committed.blank=v);
    READ_OLD(nvs_get_i16(h,"tz",&tz), if(tz>=-720 && tz<=840)committed.timezone=tz);
    READ_OLD(nvs_get_u8(h,"style",&style), if(style<=3)committed.style=style);
    READ_OLD(nvs_get_u32(h,"display",&word), if((word>>16)==0xb105U &&
       panel_display_unpack((uint16_t)((word>>2)&0x7ffU),&next.display)){
        committed.display=next.display;committed.style=(uint8_t)(word&3U);
    });
#undef READ_OLD
    nvs_close(h);loaded=true;return true;
unavailable:
    nvs_close(h);return false;
}

static esp_err_t save(bool reserve,const uint8_t *b,size_t size)
{
    nvs_handle_t h;
    esp_err_t err=open_preferences(reserve,NVS_READWRITE,&h);
    if(err!=ESP_OK)return err;
    err=nvs_set_blob(h,"prefs",b,size);
    if(err==ESP_OK)err=nvs_commit(h);
    nvs_close(h);
    return err;
}

bool panel_preferences_get(panel_preferences_t *out)
{
    if(!out || !take(pdMS_TO_TICKS(200)))return false;
    bool ok=load();if(ok)*out=committed;xSemaphoreGive(lock);return ok;
}
bool panel_preferences_try_get(panel_preferences_t *out)
{
    if(!out || !take(0))return false;
    bool ok=load();
    if(ok)*out=committed;
    xSemaphoreGive(lock);
    return ok;
}
bool panel_preferences_update(const panel_preferences_t *p,unsigned fields)
{
    if(!p || !fields || (fields&~PANEL_PREF_ALL) || !take(pdMS_TO_TICKS(200)))return false;
    if(!load()){
        xSemaphoreGive(lock);
#ifdef ESP_PLATFORM
        ESP_LOGW("panel_prefs","Save blocked: cannot read committed settings, fields=0x%x",fields);
#endif
        return false;
    }
    panel_preferences_t next=committed;
    if(fields&PANEL_PREF_ALARM)next.alarm=p->alarm;
    if(fields&PANEL_PREF_BUZZER)next.buzzer=p->buzzer;
    if(fields&PANEL_PREF_BLANK){
        next.blank=p->blank;
        if(next.blank && !next.display.timeout_index)next.display.timeout_index=PANEL_DISPLAY_DEFAULT_TIMEOUT_INDEX;
    }
    if(fields&PANEL_PREF_DISPLAY){next.style=p->style;next.display=p->display;next.blank=p->display.timeout_index!=0;}
    if(fields&PANEL_PREF_BRIGHTNESS)next.display.brightness=p->display.brightness;
    if(fields&PANEL_PREF_TIMEOUT){
        next.display.timeout_index=p->display.timeout_index;
        next.blank=p->display.timeout_index!=0;
    }
    if(fields&PANEL_PREF_THEME)next.style=(next.style&2U)|(p->style&1U);
    if(fields&PANEL_PREF_LANGUAGE)next.style=(next.style&1U)|(p->style&2U);
    if(fields&PANEL_PREF_LAYOUT){next.night=p->night;next.home_focus=p->home_focus;}
    if(fields&PANEL_PREF_HA)next.ha_enabled=p->ha_enabled;
    if(fields&PANEL_PREF_TIME)next.timezone=p->timezone;
    if(fields&PANEL_PREF_LED_BRIGHTNESS)next.feedback.led_brightness=p->feedback.led_brightness;
    if(fields&PANEL_PREF_BEEP_MODE){
        next.buzzer=p->buzzer;
        next.feedback.beep_mode=p->feedback.beep_mode;
    }
    if(!valid(&next)){xSemaphoreGive(lock);return false;}
    uint8_t b[16],old[16];encode(&next,b);encode(&committed,old);
    if(!memcmp(b,old,sizeof(b))){xSemaphoreGive(lock);return true;}
    esp_err_t err=save(using_reserve,b,sizeof(b));
    if(!using_reserve && err==ESP_ERR_NVS_NOT_ENOUGH_SPACE){
        /* Save the merged record before switching. Leave the original intact. */
        err=save(true,b,sizeof(b));
        if(err==ESP_OK)using_reserve=true;
#ifdef ESP_PLATFORM
        ESP_LOGW("panel_prefs","Default NVS full, reserve save: %s",esp_err_to_name(err));
#endif
    }
    if(err==ESP_OK)committed=next;
    xSemaphoreGive(lock);
#ifdef ESP_PLATFORM
    if(err!=ESP_OK)ESP_LOGW("panel_prefs","NVS save failed, fields=0x%x: %s",fields,esp_err_to_name(err));
#endif
    return err==ESP_OK;
}
bool panel_preferences_reset(void)
{return panel_preferences_update(&defaults,PANEL_PREF_ALL);}
