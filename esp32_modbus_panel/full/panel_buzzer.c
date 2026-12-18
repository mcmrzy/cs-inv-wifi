#include "direct_buzzer.h"
#include "panel_sound.h"
#include "sdkconfig.h"
#include "driver/ledc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdatomic.h>
#include <stddef.h>

#ifndef CONFIG_PANEL_BUZZ_FREQUENCY_HZ
#define CONFIG_PANEL_BUZZ_FREQUENCY_HZ 2048
#endif

typedef struct {uint16_t hz,ms;} sound_note_t;
typedef struct {const sound_note_t *notes;uint8_t count,priority;} sound_pattern_t;
#define PATTERN(notes_,priority_) {notes_,sizeof(notes_)/sizeof(notes_[0]),priority_}
#define REST(ms) {0, ms}
#if defined(PANEL_BUZZER_DIAGNOSTIC)
/* Equal drive and durations make the frequency response audible. */
static const sound_note_t boot[]={
    {2000,400}, REST(400), {2500,400}, REST(400), {2700,400}, REST(400),
    {3200,400}, REST(400), {3600,400}, REST(400), {4000,400}, REST(400), {4500,400}
};
#elif CONFIG_PANEL_BUZZ_FREQUENCY_HZ == 2700
static const sound_note_t boot[]={
    {2450,45}, REST(20), {2570,55}, REST(20), {2700,90}
};
#else
static const sound_note_t boot[]={
    {1976,45}, REST(20), {2217,55}, REST(20), {2349,90}
};
#endif
#if CONFIG_PANEL_BUZZ_FREQUENCY_HZ == 2700
/* 0905 16R: anchor the key, preview and main notes at resonance.
 * Keep the shorter contrast notes nearby and preserve alert cadence. */
static const sound_note_t key[]={{2700,35}};
static const sound_note_t preview_note[]={{2700,180}};
static const sound_note_t confirm[]={{2450,30}, REST(15), {2700,45}};
static const sound_note_t back[]={{2700,45}, REST(15), {2450,30}};
static const sound_note_t success[]={{2450,55}, REST(20), {2700,55}, REST(20), {2700,90}};
static const sound_note_t error[]={{2700,70}, REST(30), {2450,100}};
static const sound_note_t warning[]={{2700,90}, REST(100), {2700,90}};
static const sound_note_t fault[]={
    {2700,100}, {2450,100}, REST(60),
    {2700,100}, {2450,100}, REST(60),
    {2700,100}, {2450,100}
};
static const sound_note_t recovery[]={{2570,60}, REST(20), {2700,90}};
#else
static const sound_note_t preview_note[]={{2093,120}};
static const sound_note_t key[]={{2093,12}};
static const sound_note_t confirm[]={{1976,22}, REST(12), {2349,36}};
static const sound_note_t back[]={{2217,20}, REST(10), {1976,25}};
static const sound_note_t success[]={{1976,55}, REST(20), {2349,55}, REST(20), {2349,90}};
static const sound_note_t error[]={{2093,70}, REST(30), {1865,100}};
static const sound_note_t warning[]={{2048,90}, REST(100), {2048,90}};
static const sound_note_t fault[]={
    {2349,100}, {2048,100}, REST(60),
    {2349,100}, {2048,100}, REST(60),
    {2349,100}, {2048,100}
};
static const sound_note_t recovery[]={{2217,60}, REST(20), {2349,90}};
#endif
static const sound_note_t pulse[]={{CONFIG_PANEL_BUZZ_FREQUENCY_HZ,70}};
static const sound_pattern_t patterns[PANEL_SOUND_COUNT]={
    [PANEL_SOUND_BOOT]=PATTERN(boot,2),
    [PANEL_SOUND_KEY]=PATTERN(key,1),
    [PANEL_SOUND_CONFIRM]=PATTERN(confirm,1),
    [PANEL_SOUND_BACK]=PATTERN(back,1),
    [PANEL_SOUND_SUCCESS]=PATTERN(success,3),
    [PANEL_SOUND_ERROR]=PATTERN(error,3),
    [PANEL_SOUND_WARNING]=PATTERN(warning,4),
    [PANEL_SOUND_FAULT]=PATTERN(fault,5),
    [PANEL_SOUND_RECOVERY]=PATTERN(recovery,3),
};
static const sound_pattern_t factory_pulse=PATTERN(pulse,1);
static const sound_pattern_t preview_pattern=PATTERN(preview_note,1);
static atomic_bool s_volume_row;
static uint8_t s_preview_volume;

static StaticSemaphore_t s_lock_storage;
static SemaphoreHandle_t s_lock;
static portMUX_TYPE s_init_mux=portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t s_timer;
static bool s_pwm_ready;
/* The panel's atomic preferences must be applied before any key/boot sound. */
static atomic_bool s_enabled;
static atomic_uchar s_volume=100;
/* Remember cancellation even when mute is toggled back before taking the lock. */
static atomic_uint s_cancel;
/* Retain an urgent request across a PWM update and let an all-clear wait
 * for the active alarm sound to finish. */
static panel_sound_effect_t s_pending_alarm;
static bool s_pending_recovery;
static unsigned s_applied_cancel;
static const sound_pattern_t *s_pattern;
static uint8_t s_note_index;
static int64_t s_deadline_us;
static uint16_t s_output_hz,s_output_duty;

#if defined(PANEL_BUZZER_PCM_EXPERIMENT) && CONFIG_DIRECT_BUZZ_PIN >= 0 && !defined(PANEL_BUZZER_DIAGNOSTIC)
#define PANEL_BOOT_PCM 1
#define PCM_SAMPLE_US 125
#define PCM_PWM_HZ 32000
static const uint8_t boot_pcm[]={
#include "panel_boot_pcm.inc"
};
static esp_timer_handle_t s_pcm_timer;
static int64_t s_pcm_start_us;
static bool s_pcm_active;
#endif

static bool take(void)
{
    taskENTER_CRITICAL(&s_init_mux);
    if(!s_lock)s_lock=xSemaphoreCreateMutexStatic(&s_lock_storage);
    taskEXIT_CRITICAL(&s_init_mux);
    return s_lock && xSemaphoreTake(s_lock,0)==pdTRUE;
}
static void clear_pattern(void)
{
#ifdef PANEL_BOOT_PCM
    if(s_pcm_active){
        s_pcm_active=false;
        esp_timer_stop(s_pcm_timer);
    }
#endif
    s_pattern=NULL;s_note_index=0;s_deadline_us=0;
}
#if CONFIG_DIRECT_BUZZ_PIN >= 0
static void fail_silent(void)
{
    /* LEDC idle is upstream of GPIO matrix polarity inversion. */
    if (s_pwm_ready) (void)ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, 0);
    s_pwm_ready=false;s_output_hz=s_output_duty=0;clear_pattern();
}
#endif
static void output_pwm(uint16_t hz, uint16_t duty)
{
#if CONFIG_DIRECT_BUZZ_PIN >= 0
    if(!s_pwm_ready)return;
    esp_err_t err=ESP_OK;
    /* Timer1/channel1 are exclusive to sound; backlight owns timer0/channel0. */
    if(duty && s_output_hz!=hz){
        err=ledc_set_freq(LEDC_LOW_SPEED_MODE,LEDC_TIMER_1,hz);
        if(err==ESP_OK)s_output_hz=hz;
    }
    if(err==ESP_OK && duty!=s_output_duty){
        err=ledc_set_duty(LEDC_LOW_SPEED_MODE,LEDC_CHANNEL_1,duty);
        if(err==ESP_OK)err=ledc_update_duty(LEDC_LOW_SPEED_MODE,LEDC_CHANNEL_1);
        if(err==ESP_OK)s_output_duty=duty;
    }
    if(err!=ESP_OK)fail_silent();
#else
    (void)hz;
    (void)duty;
#endif
}
static void output(uint16_t hz)
{
    const bool preview=s_pattern==&preview_pattern;
    unsigned volume=preview?s_preview_volume:atomic_load(&s_volume);
    /* Retain the previous warning and fault drive at each saved level. */
    if(s_pattern==&patterns[PANEL_SOUND_WARNING] || s_pattern==&patterns[PANEL_SOUND_FAULT]){
        if(volume==6)volume=25;
        else if(volume==20)volume=60;
    }
    const uint16_t duty=hz && (preview || atomic_load(&s_enabled))?(uint16_t)((volume*512U+50U)/100U):0;
    output_pwm(hz,duty);
}

#ifdef PANEL_BOOT_PCM
static void pcm_tick(void *arg)
{
    (void)arg;
    if(!take())return;
    if(s_pcm_active){
        const int64_t sample=(esp_timer_get_time()-s_pcm_start_us)/PCM_SAMPLE_US;
        const unsigned volume=atomic_load(&s_volume);
        if(sample>=(int64_t)sizeof(boot_pcm) || s_applied_cancel!=atomic_load(&s_cancel) ||
           !atomic_load(&s_enabled) || !volume){
            clear_pattern();
            output(0);
        }else{
            const int amplitude=((int)boot_pcm[sample]-128)*3;
            output_pwm(PCM_PWM_HZ,(uint16_t)((512+amplitude*(int)volume/100)));
        }
    }
    xSemaphoreGive(s_lock);
}

static bool start_pcm(int64_t now)
{
    if(!s_pcm_timer){
        const esp_timer_create_args_t args={
            .callback=pcm_tick,.name="boot_pcm",.skip_unhandled_events=true};
        if(esp_timer_create(&args,&s_pcm_timer)!=ESP_OK)return false;
    }
    if(esp_timer_start_periodic(s_pcm_timer,PCM_SAMPLE_US)!=ESP_OK)return false;
    s_pcm_start_us=now;
    s_pcm_active=true;
    return true;
}
#endif

static void advance(int64_t now)
{
    unsigned cancellation=atomic_load(&s_cancel);
    if(s_applied_cancel!=cancellation ||
       (s_pattern!=&preview_pattern && (!atomic_load(&s_enabled) || !atomic_load(&s_volume)))){
        s_applied_cancel=cancellation;clear_pattern();output(0);return;
    }
#ifdef PANEL_BOOT_PCM
    if(s_pcm_active)return;
#endif
    /* Catch up to absolute time; never stretch or replay expired notes. */
    while(s_pattern && now>=s_deadline_us){
        if(++s_note_index>=s_pattern->count)clear_pattern();
        else s_deadline_us+=(int64_t)s_pattern->notes[s_note_index].ms*1000;
    }
    output(s_pattern?s_pattern->notes[s_note_index].hz:0);
}

static void play_locked(const sound_pattern_t *pattern, int64_t now, bool restart_pulse)
{
    if (!s_timer || !s_pwm_ready || !atomic_load(&s_enabled) || !atomic_load(&s_volume) ||
        s_applied_cancel != atomic_load(&s_cancel)) return;
    if (s_pattern && pattern->priority <= s_pattern->priority &&
        !(restart_pulse && s_pattern == &factory_pulse)) return;
    clear_pattern();
    s_pattern = pattern;
#ifdef PANEL_BOOT_PCM
    if(pattern==&patterns[PANEL_SOUND_BOOT] && start_pcm(now))return;
#endif
    s_note_index = 0;
    s_deadline_us = now + (int64_t)pattern->notes[0].ms * 1000;
    output(pattern->notes[0].hz);
}

static void timer_tick(void *arg)
{
    (void)arg;
    if(!take())return;
    int64_t now = esp_timer_get_time();
    advance(now);
    taskENTER_CRITICAL(&s_init_mux);
    panel_sound_effect_t effect = s_pending_alarm;
    unsigned alarm_generation = atomic_load(&s_cancel);
    s_pending_alarm = PANEL_SOUND_NONE;
    if (effect == PANEL_SOUND_NONE && s_pending_recovery &&
        (!s_pattern || patterns[PANEL_SOUND_RECOVERY].priority > s_pattern->priority)) {
        effect = PANEL_SOUND_RECOVERY;
        s_pending_recovery = false;
    }
    taskEXIT_CRITICAL(&s_init_mux);
    if (effect != PANEL_SOUND_NONE && alarm_generation == s_applied_cancel)
        play_locked(&patterns[effect], now, false);
    xSemaphoreGive(s_lock);
}
esp_err_t direct_buzzer_init(void)
{
    if(!take())return ESP_ERR_NO_MEM;
    esp_err_t err=ESP_OK;
#if CONFIG_DIRECT_BUZZ_PIN >= 0
    if(!s_pwm_ready){
        const ledc_timer_config_t tone={.speed_mode=LEDC_LOW_SPEED_MODE,
            .duty_resolution=LEDC_TIMER_10_BIT,.timer_num=LEDC_TIMER_1,
            .freq_hz=CONFIG_PANEL_BUZZ_FREQUENCY_HZ,.clk_cfg=LEDC_AUTO_CLK};
        err=ledc_timer_config(&tone);
        if(err==ESP_OK){
            const ledc_channel_config_t channel={.gpio_num=CONFIG_DIRECT_BUZZ_PIN,
                .speed_mode=LEDC_LOW_SPEED_MODE,.channel=LEDC_CHANNEL_1,
                .timer_sel=LEDC_TIMER_1,.intr_type=LEDC_INTR_DISABLE,.duty=0,.hpoint=0,
                .flags.output_invert=!CONFIG_DIRECT_BUZZ_ACTIVE_LEVEL};
            err=ledc_channel_config(&channel);
        }
        if(err==ESP_OK){s_pwm_ready=true;s_output_hz=CONFIG_PANEL_BUZZ_FREQUENCY_HZ;s_output_duty=0;}
    }
    if(err==ESP_OK && !s_timer){
        const esp_timer_create_args_t args={.callback=timer_tick,.name="panel_beep"};
        esp_timer_handle_t timer;
        err=esp_timer_create(&args,&timer);
        if(err==ESP_OK){
            err=esp_timer_start_periodic(timer,5000);
            if(err==ESP_OK)s_timer=timer;else esp_timer_delete(timer);
        }
    }
    if(err!=ESP_OK)fail_silent();
#endif
    xSemaphoreGive(s_lock);return err;
}

static void cancel_playback(void)
{
    taskENTER_CRITICAL(&s_init_mux);
    s_pending_alarm = PANEL_SOUND_NONE;
    s_pending_recovery = false;
    atomic_fetch_add(&s_cancel, 1);
    taskEXIT_CRITICAL(&s_init_mux);
}

void direct_buzzer_set_enabled(bool enabled)
{
    atomic_store(&s_enabled,enabled);
    if(!enabled)cancel_playback();
    timer_tick(NULL);
}
void direct_buzzer_set_duration_ms(uint16_t duration_ms)
{
    /* Factory compatibility API: direct_buzzer_pulse remains a fixed 70ms. */
    (void)duration_ms;
}
void direct_buzzer_set_volume(uint8_t percent)
{
    atomic_store(&s_volume,percent>100?100:percent);
    if(!percent)cancel_playback();
    timer_tick(NULL);
}
static void play(const sound_pattern_t *pattern,bool restart_pulse)
{
    if(!take())return;
    const int64_t now=esp_timer_get_time();
    advance(now);
    play_locked(pattern,now,restart_pulse);
    xSemaphoreGive(s_lock);
}
void direct_buzzer_pulse(void)
{
    play(&factory_pulse,true);
}
void panel_sound_play(panel_sound_effect_t effect)
{
    if (effect == PANEL_SOUND_FAULT || effect == PANEL_SOUND_WARNING || effect == PANEL_SOUND_RECOVERY) {
        taskENTER_CRITICAL(&s_init_mux);
        if (atomic_load(&s_enabled) && atomic_load(&s_volume)) {
            s_pending_recovery = effect == PANEL_SOUND_RECOVERY;
            if (!s_pending_recovery && (s_pending_alarm == PANEL_SOUND_NONE || effect == PANEL_SOUND_FAULT))
                s_pending_alarm = effect;
        }
        taskEXIT_CRITICAL(&s_init_mux);
        timer_tick(NULL);
    } else if (effect > PANEL_SOUND_NONE && effect < PANEL_SOUND_COUNT) {
        play(&patterns[effect], false);
    }
}
void panel_sound_volume_row(bool selected)
{
    atomic_store(&s_volume_row,selected);
}

void panel_sound_preview(uint8_t percent)
{
    if(!take())return;
    const int64_t now=esp_timer_get_time();
    advance(now);
    /* A draft level can be auditioned even when the saved mode is off.
     * Only replace a key click or earlier sample, never a pending alert. */
    if(s_timer && s_pwm_ready && (!s_pattern || s_pattern==&preview_pattern ||
       s_pattern==&patterns[PANEL_SOUND_KEY])){
        clear_pattern();
        if(percent){
            s_preview_volume=percent>100?100:percent;
            s_pattern=&preview_pattern;
            s_deadline_us=now+(int64_t)preview_note[0].ms*1000;
        }
        output(percent?preview_note[0].hz:0);
    }
    xSemaphoreGive(s_lock);
}

void panel_sound_key(uint8_t key_code)
{
    if((key_code==4 || key_code==6) && atomic_load(&s_volume_row))return;
    if(key_code==1)panel_sound_play(PANEL_SOUND_BACK);
    else if(key_code==2)panel_sound_play(PANEL_SOUND_CONFIRM);
    else if(key_code>=3 && key_code<=6)panel_sound_play(PANEL_SOUND_KEY);
}
