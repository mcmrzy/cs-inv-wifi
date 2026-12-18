#include "full_ui_bridge.h"
#ifdef PANEL_BMS_VOLTAGE_TEST
#include "bms_voltage_bench_ui.h"
#endif
#include "full_modbus_map.h"
#include "panel_bus.h"
#include "panel_ui.h"
#include "panel_energy.h"
#include "panel_health.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "panel_catalog.h"
#include "panel_locale.h"
#include "panel_lvgl.h"
#include "panel_wifi.h"
#include "panel_firmware_catalog.h"
#include "panel_weather.h"
#include "panel_pairing.h"
#include "panel_display_settings.h"
#include "panel_backlight.h"
#include "panel_indicators_hw.h"
#include "panel_ble_aux.h"
/* Included by direct_panel.c so rendering has one owner and one SPI stream. */
#include "direct_keys.h"
#include "direct_buzzer.h"
#include "panel_sound_feedback.h"
#include "direct_link.h"
#include "direct_display_sample.h"
#include "direct_display_events.h"
#include "direct_home.h"
#include "direct_ui.h"
#include "panel_preferences.h"
#ifdef PANEL_USB_UNIFIED_RELEASE
#include "panel_ha_udp.h"
#endif
#include "nvs.h"
#include "config.h"
#include "mqtt_handler.h"
#include "app_network.h"
#include "ota_service.h"
#include "factory_identity.h"
#include "onboarding_state.h"
#include "onboarding_qr.h"
#include "cloud_binding.h"
#include "nvs_storage.h"
#include "wifi_sta.h"
#include "ble_prov.h"
#include "esp_system.h"
#include "esp_attr.h"
#include <time.h>
#include <sys/time.h>

static direct_ui_state_t s_ui;
static bool s_modbus_active,s_modbus_drawn;
static uint32_t s_power_review_visible_ms;
static panel_ui_t s_modbus_ui;
static panel_page_t s_modbus_root;
static panel_snapshot_t s_modbus_snapshot;
static bool s_bms_settings_from_modbus;
static direct_ui_state_t s_bms_settings_return;
static panel_home_readings_t s_home_readings;
static panel_view_t s_modbus_view,s_modbus_previous;
static direct_ui_data_t s_ui_data;
static direct_display_sample_t s_display_sample;
static direct_dsp_status_t s_display_status;
static uint32_t s_display_status_ms,s_display_status_blocked_ms;
static bool s_display_status_valid,s_display_status_waiting;
static direct_ui_view_t s_view;
#include "panel_wifi_ui.inc"
#include "panel_firmware_ui.inc"
#include "panel_weather_ui.inc"
static char s_clock_text[24];
static factory_panel_identity_t s_identity;
static onboarding_state_t s_onboarding;
static onboarding_qr_t s_onboarding_qr;
static char s_pair_pin[7],s_dismissed_sn[33];
static direct_ui_page_t s_phone_return=UI_HOME;
static bool s_has_wifi,s_bound;
static bool s_have_previous;
static atomic_bool s_blank;
static enum { PANEL_VISIBLE, PANEL_REPAINT, PANEL_ENABLE } s_reveal;
static uint32_t s_last_input;
static unsigned s_restart_shortcut_step;
static direct_lcd_recovery_t s_recovery;
static bool s_manual_recovery_pending;
static bool s_pair_ready,s_pair_loaded;
static char s_pair_sn[17];
static uint32_t s_pair_refresh_ms;
static onboarding_inputs_t panel_onboarding_inputs(void){
 cloud_binding_state_t binding=cloud_binding_get();
 uint32_t now=now_ms();
 /* A changed SN must never leave the prior PIN or QR visible for a poll interval. */
 if(strcmp(s_pair_sn,g_device_sn)){
  memset(s_pair_pin,0,sizeof(s_pair_pin));memset(&s_onboarding_qr,0,sizeof(s_onboarding_qr));
  s_pair_ready=false;s_pair_loaded=false;
  snprintf(s_pair_sn,sizeof(s_pair_sn),"%.16s",g_device_sn);
 }
 s_has_wifi=panel_wifi_configured();
 /* A valid PIN depends only on the current SN and the built-in key.
  * Retry transient failures, without allocating a new HMAC every second. */
 if(!s_pair_loaded || (!s_pair_ready && (uint32_t)(now-s_pair_refresh_ms)>=1000U)){
  s_pair_loaded=true;s_pair_refresh_ms=now;
  s_pair_ready=panel_pairing_pin(g_device_sn,s_pair_pin);
  if(!s_pair_ready)s_pair_pin[0]=0;
 }
 s_bound=binding==CLOUD_BINDING_BOUND;
 onboarding_inputs_t input={.has_wifi=s_has_wifi,.bound=s_bound,.binding_known=binding!=CLOUD_BINDING_UNKNOWN,
  .identity_ready=s_pair_ready,.dismissed=!strcmp(s_dismissed_sn,g_device_sn),
  .alarm=direct_ui_has_alarm(&s_ui_data),.ota=s_ui_data.ota_busy,
  .editing=s_ui.editing||s_ui.pending||s_ui.page==UI_REVIEW||
    (s_ui.page!=UI_HOME&&s_ui.page!=UI_PHONE_SETUP)};
 return input;
}
static void panel_onboarding_close(void){
 s_ui.page=s_phone_return;if(s_phone_return==UI_SUBMENU)s_ui.selected=s_ui.submenu_selected;s_ui.dirty=true;s_have_previous=false;
}
static bool s_lcd_test_inverted=true;
static uint16_t s_local_alarm=1, s_local_buzzer=1, s_local_blank=1;
/* One atomic NVS style value: bit0 light, bit1 Chinese. Default Chinese/dark. */
static uint8_t s_saved_style=2, s_preview_style=2;
static panel_display_settings_t s_saved_display={PANEL_DISPLAY_DEFAULT_BRIGHTNESS,PANEL_DISPLAY_DEFAULT_TIMEOUT_INDEX},
    s_preview_display={PANEL_DISPLAY_DEFAULT_BRIGHTNESS,PANEL_DISPLAY_DEFAULT_TIMEOUT_INDEX};
static int16_t s_timezone=480;
/* ESP32-C3 internal BSS is DMA accessible. Keep the zero-filled strip out
 * of the app image and check its full range before enabling LVGL. */
static uint16_t s_strip_pixels[LCD_W*PANEL_LCD_DRAW_ROWS] __attribute__((aligned(4)));

static bool panel_alarm_feedback(void)
{
    static panel_sound_alarm_state_t state;
    panel_alarm_sample_t sample;
    bool received = panel_bus_alarm_sample(&sample);
    if(received)sample.grid_alerts=full_alarm_local_active() & PANEL_ALARM_GRID_BITS;
    panel_sound_play(panel_sound_alarm_update(&state, received ? &sample : NULL,
        s_ui_data.bms_online, s_ui_data.bms.warning, s_ui_data.bms.protection,
        s_local_alarm && s_local_buzzer));
    return direct_ui_has_alarm(&s_ui_data);
}
static void panel_update_backlight(void) {
    unsigned brightness=s_preview_display.brightness;
    if(s_ui_data.night && s_ui_data.clock_valid && (s_ui_data.hour>=22 || s_ui_data.hour<7) &&
       brightness>20 && s_ui.page!=UI_APPEARANCE)brightness=20;
    full_backlight_set(brightness,s_blank || s_reveal!=PANEL_VISIBLE);
}
static void panel_initialize_hidden(void) {
    s_reveal=PANEL_ENABLE;
    panel_update_backlight();
    atomic_store(&s_first_frame_done,false);
    s_panel_initialized=panel_hardware_initialize();
    s_lcd_test_inverted=true;
}
static void panel_set_blank(bool blank) {
    if(s_blank==blank)return;
    s_blank=blank;
    s_have_previous=false;
    s_modbus_drawn=false;
    if(blank){
        s_reveal=PANEL_VISIBLE;
        if(CONFIG_DIRECT_LCD_BL_PIN<0)command(0x28);
        panel_update_backlight();
        return;
    }
#if CONFIG_DIRECT_LCD_CS_PIN < 0 || CONFIG_DIRECT_LCD_CS_FIXED_LOW
    /* With CS held low, reset restores the serial interface as well as LCD registers. */
    panel_initialize_hidden();
#else
    s_reveal=CONFIG_DIRECT_LCD_BL_PIN<0 ? PANEL_ENABLE : PANEL_REPAINT;
#endif
}
static bool panel_finish_reveal(void) {
    if(s_reveal==PANEL_VISIBLE)return true;
    if(s_reveal==PANEL_ENABLE){
        unsigned errors=atomic_load(&s_lcd_tx_errors);
        direct_panel_enable_display();
        if(atomic_load(&s_lcd_tx_errors)!=errors){
            s_panel_initialized=false;
            return false;
        }
    }
    s_reveal=PANEL_VISIBLE;
    panel_update_backlight();
    return true;
}
static bool panel_wake_key(void) {
    s_last_input=now_ms();
    if(!s_blank)return s_reveal!=PANEL_VISIBLE;
    s_restart_shortcut_step=0;
    panel_set_blank(false);return true; /* First key wakes, never activates a control. */
}
static bool panel_key_current(uint32_t timestamp) {
    /* A press buffered during a long flash/driver operation belongs to the old
     * screen. Never replay it into a confirmation dialog after recovery. */
    return now_ms()-timestamp<=1000U;
}
static void panel_discard_preview(void) {
    s_preview_style=s_saved_style;s_preview_display=s_saved_display;
    panel_update_backlight();
}
static void panel_idle_tick(bool blocked) {
    if(blocked){s_last_input=now_ms();panel_set_blank(false);return;}
    if(panel_display_should_sleep(now_ms(),s_last_input,s_preview_display,s_local_blank!=0,false))panel_set_blank(true);
}
static void panel_apply_preferences(const panel_preferences_t *p,bool preview) {
    static bool feedback_configured;
    panel_feedback_settings_t feedback=p->feedback;
    if(!p->buzzer)feedback.beep_mode=PANEL_BEEP_OFF;
    panel_feedback_settings_t previous=panel_feedback_preferences();
    if(!feedback_configured || previous.beep_mode!=feedback.beep_mode){
        direct_buzzer_set_volume((uint8_t)panel_feedback_beep_percent(feedback.beep_mode));
        direct_buzzer_set_enabled(p->buzzer!=0);
    }
    if(!feedback_configured || previous.led_brightness!=feedback.led_brightness)
        full_indicators_set_brightness(feedback.led_brightness);
    panel_feedback_set_preferences(feedback);
    feedback_configured=true;
    s_local_alarm=p->alarm;s_local_buzzer=p->buzzer;s_local_blank=p->blank;
    s_ui_data.night=p->night;s_ui_data.home_focus=p->home_focus;
#ifdef PANEL_USB_UNIFIED_RELEASE
    s_ui_data.ha_enabled=p->ha_enabled;
#endif
    s_saved_style=p->style;s_saved_display=p->display;s_timezone=p->timezone;
    panel_display_set_preferences(s_saved_display);
    if(preview){s_preview_style=s_saved_style;s_preview_display=s_saved_display;}
}
static bool panel_save_local(unsigned fields) {
    panel_preferences_t next={.alarm=s_local_alarm,.buzzer=s_local_buzzer,.blank=s_local_blank,
        .timezone=s_timezone,.style=s_saved_style,.display=s_saved_display};
    if(!panel_preferences_update(&next,fields))return false;
    full_ui_reload_local_preferences();return true;
}
static void panel_load_local(void) {
    panel_preferences_t stored;
    if(panel_preferences_get(&stored)){panel_apply_preferences(&stored,true);panel_update_backlight();}
}
/* The admin lock also covers BLE memory handovers. It is a write interlock,
 * not an upgrade screen request. Only real transfer states change pages. */
static bool panel_ota_active(void) {
    /* Retain the last complete snapshot while the OTA task holds its lock. */
    ota_service_try_get_panel_status(&s_ui_data.ota,NULL,NULL);
    OtaState state=s_ui_data.ota.state;
    return (state>=OTA_STATE_ACCEPTED && state<=OTA_STATE_CANCELLING) || state==OTA_STATE_REBOOTING;
}
static bool panel_ota_blocks_action(bool include_admin) {
    bool upgrading,admin_busy;
    return !ota_service_try_get_panel_status(NULL,&upgrading,&admin_busy) ||
           upgrading || (include_admin && admin_busy);
}
static void panel_snapshot_identity(uint32_t sampled_ms)
{
    enum { IDENTITY_RETRY_MS=250 };
    static uint32_t read_revision,last_attempt_ms;
    static factory_result_t result;
    static bool attempted;
    uint32_t revision=factory_identity_revision();
    bool retry=(result!=FACTORY_OK && result!=FACTORY_UNPROVISIONED) &&
        sampled_ms-last_attempt_ms>=IDENTITY_RETRY_MS;
    if(!attempted || revision!=read_revision || retry){
        read_revision=revision;
        last_attempt_ms=sampled_ms;
        result=factory_identity_panel_read(&s_identity,false);
        /* A factory write can complete before the read acquires its lock. */
        attempted=revision==factory_identity_revision();
    }
    s_ui_data.model=FACTORY_PANEL_MODEL;s_ui_data.hardware="UNSET";
    if(attempted && result==FACTORY_OK){
        s_ui_data.model=s_identity.model;
        if(s_identity.hardware[0])s_ui_data.hardware=s_identity.hardware;
#if CONFIG_DIRECT_IDENTITY_PRODUCTION
        if(!s_identity.compact || !s_identity.pending_reboot)s_ui_data.sn=s_identity.sn;
#endif
    }
}
#ifdef PANEL_BMS_GATEWAY_ENABLED
static void panel_snapshot_inverter_bms_protocol(uint32_t context)
{
    static const uint16_t setting_address=0x411e;
    if(s_modbus_active)return;
    const bool viewing=s_ui.page==UI_BMS_PROTOCOL && !s_ui.editing;
    if(viewing && s_bms_settings_from_modbus)panel_bus_request_settings(&setting_address,1);
    else panel_bus_request_settings(NULL,0);
    if(!viewing && s_ui.page!=UI_GATEWAY_WIRING)return;
    const bool current=panel_bus_snapshot(&s_modbus_snapshot) &&
        s_modbus_snapshot.context_generation==context;
    s_ui_data.gateway_2ku=current && panel_effective_profile(&s_modbus_snapshot)==PANEL_PROFILE_2KU;
    s_ui_data.gateway_3ku=current && panel_effective_profile(&s_modbus_snapshot)==PANEL_PROFILE_3KU;
    s_ui_data.gateway_loss_known=false;
    s_ui_data.gateway_inverter_bms=PANEL_INVERTER_BMS_UNKNOWN;
    if(current && (panel_bms_profile(&s_modbus_snapshot) || panel_profile_supported(panel_effective_profile(&s_modbus_snapshot)))){
        uint16_t warnings;
        if(panel_online(&s_modbus_snapshot) && panel_fresh(&s_modbus_snapshot,0x0048) &&
           panel_value(&s_modbus_snapshot,0x0048,&warnings)){
            s_ui_data.gateway_loss_known=true;
            s_ui_data.gateway_loss=(warnings&0x40U)!=0;
        }
    }
    if(viewing && current && panel_online(&s_modbus_snapshot)){
        uint16_t link;
        if(panel_fresh(&s_modbus_snapshot,0x0041) && panel_value(&s_modbus_snapshot,0x0041,&link)){
            if(link==2)s_ui_data.gateway_inverter_bms=PANEL_INVERTER_BMS_ONLINE;
            else if(link==0)s_ui_data.gateway_inverter_bms=PANEL_INVERTER_BMS_OFFLINE;
        }
    }
    if(!viewing || !s_bms_settings_from_modbus)return;
    char *label=s_ui_data.inverter_bms_protocol;
    const size_t size=sizeof(s_ui_data.inverter_bms_protocol);
    const char *status="通信已断开";
    bool have_protocol=false;
    uint16_t raw=0;
    if(current && panel_online(&s_modbus_snapshot)){
        const panel_setting_read_t *read=panel_setting_read_find(&s_modbus_snapshot,setting_address);
        const unsigned state=read?read->state:PANEL_SETTING_UNREAD;
        const uint16_t readback=panel_setting_current_address(&s_modbus_snapshot,
            panel_setting_find(setting_address));
        have_protocol=readback!=0xffff && panel_value(&s_modbus_snapshot,readback,&raw) && raw<=6 &&
            (state==PANEL_SETTING_UNREAD || (int32_t)(panel_stamp(&s_modbus_snapshot,readback)-read->stamp)>=0);
        if(!have_protocol && state==PANEL_SETTING_VALUE && read->value<=6){
            raw=read->value;have_protocol=true;
        }
        switch(state){
        case PANEL_SETTING_UNREAD: status="正在读取";break;
        case PANEL_SETTING_EMPTY: status="未返回";break;
        case PANEL_SETTING_TIMEOUT: status="读取超时";break;
        case PANEL_SETTING_UNSUPPORTED: status="不支持";break;
        default: status="设备读取失败";break;
        }
    }
    if(have_protocol)panel_setting_format(&s_modbus_snapshot,setting_address,raw,label,size);
    else snprintf(label,size,"%s",status);
    if(!s_ui_data.language_zh)panel_locale_english(label,size);
}
#endif

static void panel_snapshot(void) {
    static uint32_t context_generation;
    static full_panel_link_sample_t link;
    static bool home_after_pause;
    uint32_t current_context=full_link_context_generation();
    if(context_generation!=current_context){
        context_generation=current_context;
        memset(&s_display_sample,0,sizeof(s_display_sample));
        memset(&s_display_status,0,sizeof(s_display_status));
        s_display_status_valid=false;s_display_status_waiting=false;
        s_display_status_ms=0;
    }
    const uint8_t night=s_ui_data.night,focus=s_ui_data.home_focus;
#ifdef PANEL_USB_UNIFIED_RELEASE
    bool ha_enabled=s_ui_data.ha_enabled;
#endif
    memset(&s_ui_data,0,sizeof(s_ui_data));
#ifdef PANEL_USB_UNIFIED_RELEASE
    s_ui_data.ha_enabled=ha_enabled;
    s_ui_data.ha_ipv4=panel_ha_ipv4();
#endif
    s_ui_data.night=night;s_ui_data.home_focus=focus;
    s_ui_data.wifi_connected=wifi_sta_is_connected();
    s_ui_data.bluetooth_connected=ble_prov_is_connected();
    panel_weather_snapshot(&s_weather);
    panel_lvgl_weather(&s_weather);
    s_ui_data.network_online=s_ui_data.wifi_connected && mqtt_is_connected();
    uint32_t sampled_ms=now_ms();
    if(s_ui_data.wifi_connected){
        int rssi=panel_wifi_cached_rssi(sampled_ms);
        s_ui_data.wifi_rssi_valid=rssi<0 && rssi>=-127;
        s_ui_data.wifi_rssi_dbm=rssi;
    }
    panel_preferences_t preferences;
    if(panel_preferences_try_get(&preferences))panel_apply_preferences(&preferences,s_ui.page!=UI_APPEARANCE);
    s_ui_data.theme_light=(s_preview_style&1)!=0;
    s_ui_data.language_zh=(s_preview_style&2)!=0;
    cloud_binding_state_t binding=cloud_binding_get();
    s_ui_data.phone_setup_needed=!s_has_wifi || binding==CLOUD_BINDING_UNBOUND;
    (void)full_panel_try_link_sample(&link);
    sampled_ms=now_ms();
    bool same_context=link.context==current_context && current_context==full_link_context_generation();
#if defined(PANEL_USB_UNIFIED_RELEASE) && !CONFIG_DIRECT_LCD_GPIO_SPI
    if(same_context){
        uint32_t hz=link.lcd_12ku?5000000U:CONFIG_DIRECT_LCD_SPI_CLOCK_HZ;
        if(s_lcd_clock_hz!=hz){
            s_lcd_clock_hz=hz;
            panel_lvgl_request_repaint();
        }
    }
#endif
    s_ui_data.polls=link.polls;s_ui_data.errors=link.errors;
    s_ui_data.ota_busy=panel_ota_active();
    if(s_ui_data.ota_busy)s_restart_shortcut_step=0;
    bool dsp_paused=s_ui_data.ota_busy || direct_dsp_boot_active();
    if(dsp_paused){
        s_display_status_valid=false;s_display_status_waiting=true;
        s_display_status_blocked_ms=now_ms();
        home_after_pause=true;
    }else{
        if(same_context && link.status_valid && sampled_ms-link.status_ms<=5000U &&
           (!s_display_status_waiting || (int32_t)(link.status_ms-s_display_status_blocked_ms)>0)){
            s_display_status=link.status;s_display_status_ms=link.status_ms;
            s_display_status_valid=true;s_display_status_waiting=false;
        }
    }
    s_ui_data.status_valid=s_display_status_valid && now_ms()-s_display_status_ms<5000U;
    s_ui_data.dsp_status_held=s_display_status_valid && !s_ui_data.status_valid;
    if(s_display_status_valid)s_ui_data.status=s_display_status;
    uint32_t display_age=UINT32_MAX;
    bool received=!dsp_paused && same_context && link.measured_ms &&
        sampled_ms-link.measured_ms<=FULL_MB_MEASUREMENT_FRESH_MS;
    bool display_available=direct_display_sample_update(&s_display_sample,now_ms(),
        dsp_paused,received,&link.measurement,link.measured_ms,&s_ui_data.run,&display_age);
    s_ui_data.measurement_age_ms=display_age;
    s_ui_data.dsp_online=display_available && display_age<2000U;
    s_ui_data.dsp_display_held=display_available && !s_ui_data.dsp_online;
    s_ui_data.bms_age_ms=UINT32_MAX;
    s_ui_data.bms_protocol=panel_bms_protocol_get();
    s_ui_data.bms_detection=panel_bms_detection();
    s_ui_data.bms_no_reply=panel_bms_probe_failed();
    s_ui_data.bms_received=link.bms_ms && link.bms_generation==full_panel_bms_generation();
    if(s_ui_data.bms_received){
        s_ui_data.bms=link.bms;
#ifdef PANEL_USB_UNIFIED_RELEASE
        if(link.pylon_dump[0])s_ui_data.pylon_dump=link.pylon_dump;
#endif
        s_ui_data.bms_age_ms=sampled_ms-link.bms_ms;
    }
    s_ui_data.bms_online=s_ui_data.bms_received && s_ui_data.bms_age_ms<5000U;
    if(!s_modbus_active && (s_ui.page==UI_HOME || s_ui.page==UI_BMS)){
        bool sampled=panel_bus_snapshot(&s_modbus_snapshot) && s_modbus_snapshot.context_generation==current_context;
        if(sampled)full_mb_battery(&s_modbus_snapshot,&s_ui_data.inverter_battery);
        if(s_ui.page==UI_HOME){
            if(home_after_pause && now_ms()-s_display_status_blocked_ms>=FULL_MB_MEASUREMENT_FRESH_MS)
                home_after_pause=false;
            const uint32_t *after=home_after_pause?&s_display_status_blocked_ms:NULL;
            full_mb_home(sampled && !dsp_paused?&s_modbus_snapshot:NULL,after,&s_home_readings);
        }
    }
    const unsigned local[]={14,15,41};const uint16_t values[]={s_local_alarm,s_local_blank,s_local_buzzer};
    for(unsigned i=0;i<3;i++){s_ui_data.config[local[i]]=values[i];s_ui_data.valid[local[i]]=true;}
    s_ui_data.version=FIRMWARE_VERSION;s_ui_data.sn=g_device_sn;
#ifdef PANEL_BMS_GATEWAY_ENABLED
    static bool was_upgrading;
    s_ui_data.usb_upgrading=panel_bus_usb_upgrading();
    s_ui_data.usb_upgrade_ready=panel_bus_usb_ready();
    if(s_ui_data.usb_upgrading || was_upgrading)panel_bus_usb_stats(&s_ui_data.usb_stats);
    s_ui_data.usb_stats.reset_reason=esp_reset_reason();
    if(was_upgrading && !s_ui_data.usb_upgrading && s_ui.page==UI_USB_MODE){
        s_ui.confirm=false;s_ui.dirty=true;
        static const char *const exits[][2]={
            [USB_EXIT_MANUAL]={"Polling resumed","已恢复轮询"},
            [USB_EXIT_IDLE]={"15 min idle: exit","无数据 900 秒退出"},
            [USB_EXIT_UNPLUGGED]={"USB disconnected","USB 断开退出"},
            [USB_EXIT_IO]={"USB/UART error","USB/串口错误退出"},
            [USB_EXIT_RESET]={"USB bus reset","USB 总线复位"},
            [USB_EXIT_TX_STALL]={"USB TX timeout","USB 发送超时"},
            [USB_EXIT_BAUD]={"UART rate error","波特率切换失败"}
        };
        snprintf(s_ui.message,sizeof(s_ui.message),"%s",exits[s_ui_data.usb_stats.reason][s_ui_data.language_zh]);
    }
    was_upgrading=s_ui_data.usb_upgrading;
    s_ui_data.usb_mode=panel_usb_mode_get();
    s_ui_data.usb_mode_preference=panel_usb_mode_preference();
    s_ui_data.usb_mode_ready=panel_usb_mode_healthy();
    s_ui_data.gateway_wiring=panel_usb_gateway_wiring_get();
    s_ui_data.bms_gateway_state=panel_bus_bms_gateway_state();
    const panel_gateway_stats_t gateway=panel_usb_gateway_stats();
    s_ui_data.gateway_analog=gateway.analog;
    s_ui_data.gateway_rx_captures=gateway.rx_captures;
    s_ui_data.gateway_rx_retries=gateway.rx_retries;
    s_ui_data.gateway_pylon_queries=gateway.pylon_queries;
    s_ui_data.gateway_pylon_replies=gateway.pylon_replies;
    memcpy(s_ui_data.gateway_tx_failures,gateway.tx_failures,sizeof(gateway.tx_failures));
    memcpy(s_ui_data.gateway_last_reply,gateway.last_reply,sizeof(s_ui_data.gateway_last_reply));
    memcpy(s_ui_data.gateway_command_reply,gateway.command_reply,sizeof(gateway.command_reply));
    s_ui_data.gateway_management_status=gateway.management_status;
    memcpy(s_ui_data.gateway_management,gateway.management,sizeof(gateway.management));
    s_ui_data.gateway_trace=gateway.trace;
    memcpy(s_ui_data.gateway_pad_result,gateway.pad_result,sizeof(gateway.pad_result));
    s_ui_data.gateway_pad_baud=gateway.pad_baud;
    panel_snapshot_inverter_bms_protocol(current_context);
#ifdef PANEL_BMS_VOLTAGE_TEST
    s_ui_data.bench_replies=gateway.bench_replies;
    if(s_ui.page==UI_GATEWAY_WIRING)panel_bench_rx_view(&s_ui_data.bench_rx,s_ui.bench_last);
    bench_ui_tick(&s_ui,&s_ui_data,&s_modbus_snapshot,
                  s_panel_initialized && !s_modbus_active && !s_blank && !s_onboarding.visible,current_context);
#endif
    panel_usb_gateway_probe(!s_modbus_active && !s_blank && s_ui_data.usb_mode_ready &&
        s_ui_data.usb_mode==PANEL_USB_COLLECTOR &&
        (s_ui.page==UI_GATEWAY_WIRING ||
         (s_ui_data.gateway_2ku && s_ui.page==UI_BMS_PROTOCOL && !s_ui.editing)));
#endif
    panel_snapshot_identity(sampled_ms);
    if(!PANEL_FLOW_ONLY && s_ui.page==UI_HOME && s_ui_data.home_focus==PANEL_FOCUS_PV){
        panel_energy_day_t day;
        s_ui_data.energy_valid=panel_energy_get(0,&day);
        if(s_ui_data.energy_valid)s_ui_data.today_pv_wh=day.pv_wh;
    }
    time_t utc=time(NULL);struct tm local_time={0};
    if(utc>1577836800){
        s_ui_data.clock_valid=true;
        time_t local=utc+s_timezone*60;gmtime_r(&local,&local_time);
        snprintf(s_clock_text,sizeof(s_clock_text),"%02d-%02d %02d:%02d",local_time.tm_mon+1,local_time.tm_mday,local_time.tm_hour,local_time.tm_min);
        s_ui_data.year=local_time.tm_year+1900;s_ui_data.month=local_time.tm_mon+1;s_ui_data.day=local_time.tm_mday;
        s_ui_data.hour=local_time.tm_hour;s_ui_data.minute=local_time.tm_min;s_ui_data.second=local_time.tm_sec;
    }else{
        snprintf(s_clock_text,sizeof(s_clock_text),"Time not synced");
        s_ui_data.year=2026;s_ui_data.month=1;s_ui_data.day=1;
    }
    s_ui_data.clock=s_clock_text;s_ui_data.timezone_minutes=s_timezone;
    panel_update_backlight();
}
static void panel_write_pixels(int x,int y,int width,int height,uint16_t *pixels)
{
    if(!pixels || x<0 || y<0 || width<1 || height<1 || x+width>LCD_W || y+height>LCD_H ||
       (size_t)width*height>LCD_W*PANEL_LCD_DRAW_ROWS)return;
    atomic_store(&s_panel_row,(unsigned)y);
    size_t count=(size_t)width*height;
    for(size_t i=0;i<count;i++)pixels[i]=(uint16_t)((pixels[i]>>8)|(pixels[i]<<8));
    window(x,y,width,height);
#if CONFIG_DIRECT_LCD_GPIO_SPI
    size_t bytes=count*sizeof(uint16_t);
    for(size_t at=0;at<bytes;at+=512){
        size_t left=bytes-at;
        tx(true,(const uint8_t *)pixels+at,left<512?left:512);
    }
#else
    tx(true,pixels,count*sizeof(uint16_t));
#endif
}
static bool panel_set_view_inversion(bool requested) {
    if(requested==s_lcd_test_inverted)return true;
    unsigned errors=atomic_load(&s_lcd_tx_errors);
    command(requested?0x21:0x20);
    if(errors!=atomic_load(&s_lcd_tx_errors))return false;
    s_lcd_test_inverted=requested;
    ESP_LOGI(TAG,"LCD_VIEW_TEST inversion=%s, transient only",requested?"ON":"OFF");
    return true;
}
static void panel_render(void) {
    bool ok=panel_set_view_inversion(!(s_ui.page==UI_HELP && s_ui.detail_page==1));
    if(!ok){s_have_previous=false;s_ui.dirty=true;return;}
    unsigned errors=atomic_load(&s_lcd_tx_errors);
    if(s_ui.page==UI_HOME)panel_lvgl_show_home(&s_ui,&s_ui_data,&s_home_readings);
    else panel_lvgl_show_local(&s_ui,&s_ui_data,&s_view,&s_onboarding_qr,s_pair_pin,s_has_wifi,s_bound);
    panel_lvgl_refresh(now_ms(),!s_have_previous);
    ok=atomic_load(&s_lcd_tx_errors)==errors && panel_finish_reveal();
    s_have_previous=ok;s_ui.dirty=!ok;
}

static bool panel_reset_display(void) {
    s_blank=false;
    panel_initialize_hidden();
    s_last_input=now_ms();s_have_previous=false;s_modbus_drawn=false;s_ui.dirty=true;
    return s_panel_initialized;
}

/* CS is strapped low and there is no readback. A successful transfer cannot
 * tell us whether the controller still scans out the intended framebuffer.
 * Repair at rest, without toggling RESET, blanking or consuming key events.
 * The normal rendering pass paints the current view, including overlays. */
static void panel_resync_if_idle(uint32_t now)
{
    static uint32_t last_sync, last_key;
    static unsigned seen_keys;
    static bool after_input;
    unsigned keys=atomic_load(&s_panel_key_events);
    if(keys!=seen_keys){
        seen_keys=keys;last_key=now;after_input=true;
    }
    if(s_blank || s_reveal!=PANEL_VISIBLE || !atomic_load(&s_first_frame_done) ||
       now-last_key<1000U || now-last_sync<(after_input?8000U:30000U) ||
       now-s_recovery.last_attempt_ms<3000U || direct_keys_pending() ||
       direct_dsp_boot_active() || panel_ota_blocks_action(false))return;
    last_sync=now;after_input=false;
    /* ST7789P3 9.1.12: SLPOUT is ignored when awake. Leave at least 5 ms
     * before the next command even if the first RTOS tick is partial. */
    command(0x11);
    vTaskDelay(pdMS_TO_TICKS(5)+1);
    command(0x13);
    command(0x38);
    command(0x36);data8(0x70);
    command(0x3a);data8(0x55);
    command(s_lcd_test_inverted?0x21:0x20);
    command(0x29);
    panel_lvgl_request_repaint();
}

static void panel_service_recovery(void) {
    const uint32_t now=now_ms();
    const bool manual=s_manual_recovery_pending;
    const unsigned errors=atomic_load(&s_lcd_tx_errors);
    if(!manual && s_panel_initialized && errors==s_recovery.baseline_errors){
        if(atomic_load(&s_first_frame_done) && now-s_recovery.last_attempt_ms>=30000U)
            s_recovery.auto_attempts=0;
        panel_resync_if_idle(now);
        return;
    }
    /* Two quick attempts, then keep retrying at low duty instead of leaving
     * a failed panel permanently offline. A deliberate reset bypasses backoff. */
    if(!manual && (s_blank || now-s_recovery.last_attempt_ms<
                   (s_recovery.auto_attempts>=2U?30000U:3000U)))return;
    if(direct_dsp_boot_active() || panel_ota_blocks_action(false))return;
    s_manual_recovery_pending=false;
    /* Do not replay navigation collected while the user could not see the UI. */
    uint8_t discarded_key;uint32_t discarded_ms;
    while(direct_keys_get_timed_event(&discarded_key,&discarded_ms)){}
    s_restart_shortcut_step=0;
    s_recovery.last_attempt_ms=now;
    if(!manual)s_recovery.auto_attempts++;
    ESP_LOGW(TAG,"LCD_RECOVERY begin source=%s auto_attempts=%u",manual?"manual":"spi_error",s_recovery.auto_attempts);
    const bool ok=panel_reset_display();
    s_recovery.last_attempt_ms=now_ms();
    s_recovery.baseline_errors=atomic_load(&s_lcd_tx_errors);
    if(ok)atomic_store(&s_recovery_error_baseline,s_recovery.baseline_errors);
    if(manual){
        panel_sound_play(ok ? PANEL_SOUND_SUCCESS : PANEL_SOUND_ERROR);
        snprintf(s_ui.message,sizeof(s_ui.message),"%s",ok?"Screen restored":"Screen reset failed");
        s_ui.dirty=true;
    }
    ESP_LOGW(TAG,"LCD_RECOVERY done ok=%u; full repaint requested",ok);
}
static bool panel_set_time(bool change_clock) {
    const int *f=s_ui.time_fields;
    struct timeval previous_time;
    if(change_clock){
        int64_t utc;
        if(!direct_ui_time_utc(f,&utc) || gettimeofday(&previous_time,NULL)!=0)return false;
        struct timeval next_time={.tv_sec=(time_t)utc};
        if(settimeofday(&next_time,NULL)!=0)return false;
    }
    int16_t previous=s_timezone;s_timezone=(int16_t)f[6];
    if(!panel_save_local(PANEL_PREF_TIME)){
        s_timezone=previous;
        if(change_clock)(void)settimeofday(&previous_time,NULL);
        return false;
    }
    return true;
}
static void panel_save_appearance(direct_ui_event_t event) {
    panel_display_settings_t display;
    if(!panel_display_unpack(event.index,&display))return;
    unsigned fields=PANEL_PREF_DISPLAY|PANEL_PREF_LAYOUT;
    unsigned edits=(unsigned)s_ui.time_fields[4];
    unsigned beep=(unsigned)s_ui.time_fields[3];
    panel_preferences_t next={
        .style=(uint8_t)(event.value&3),.display=display,
        .night=(uint8_t)s_ui.time_fields[5],.home_focus=(uint8_t)s_ui.time_fields[6],
        .buzzer=beep!=PANEL_BEEP_OFF,
        .feedback={(uint8_t)s_ui.time_fields[2],beep?(uint8_t)beep:PANEL_BEEP_HIGH}
    };
    if(edits&PANEL_FEEDBACK_LED_EDIT)fields|=PANEL_PREF_LED_BRIGHTNESS;
    if(edits&PANEL_FEEDBACK_BEEP_EDIT)fields|=PANEL_PREF_BEEP_MODE;
    if(!panel_preferences_update(&next,fields)){
        panel_sound_play(PANEL_SOUND_ERROR);
        panel_discard_preview();
        snprintf(s_ui.message,sizeof(s_ui.message),"Save failed / retry");
        s_ui.dirty=true;
        return;
    }
    s_ui_data.night=next.night;s_ui_data.home_focus=next.home_focus;
    s_saved_style=next.style;
    s_saved_display=display;
    s_local_blank=display.timeout_index!=0;
    panel_display_set_preferences(display);
    if(edits)panel_load_local();
    full_ui_reload_local_preferences();
    panel_discard_preview();
    s_ui.appearance_theme=(s_saved_style&1)!=0;
    s_ui.appearance_language=(s_saved_style&2)!=0;
    s_ui.time_fields[0]=s_saved_display.brightness;
    s_ui.time_fields[1]=s_local_blank?s_saved_display.timeout_index:0;
    panel_feedback_settings_t feedback=panel_feedback_preferences();
    s_ui.time_fields[2]=feedback.led_brightness;
    s_ui.time_fields[3]=feedback.beep_mode;
    s_ui.time_fields[4]=0;
    panel_sound_play(PANEL_SOUND_SUCCESS);
    snprintf(s_ui.message,sizeof(s_ui.message),"Appearance saved");
    s_ui.dirty=true;
}
static void panel_action(direct_ui_event_t event) {
#ifdef PANEL_BMS_VOLTAGE_TEST
    if(event.action==FULL_UI_BENCH_USB){
        if(!panel_ota_active())panel_bench_usb_request(event.value!=0);
        return;
    }
#endif
    if(event.action==FULL_UI_OPEN_MODBUS){
        if(panel_ota_active())return;
        panel_ui_init(&s_modbus_ui);
        s_modbus_root=(panel_page_t)event.index;s_modbus_ui.page=s_modbus_root;
        if(s_modbus_root==PANEL_PAGE_DETAILS)s_modbus_ui.detail=(uint8_t)(event.value%PANEL_DETAIL_PAGES);
        if(s_modbus_root==PANEL_PAGE_DETAIL_GROUPS)
            s_modbus_ui.selected=(uint16_t)(event.value%PANEL_DETAIL_PAGES);
        if(s_modbus_root==PANEL_PAGE_SETTINGS){
            s_modbus_ui.setting_group=event.value<PANEL_SETTING_GROUPS?(uint8_t)event.value:0;
            s_modbus_ui.selected=(uint16_t)panel_setting_group_index(s_modbus_ui.setting_group,0);
            if(event.value==0x4131){
                s_modbus_ui.setting_group=panel_setting_group_for(0x4131);
                s_modbus_ui.selected=(uint16_t)(panel_setting_find(0x4131)-panel_setting(0));
            }
            if(s_ui.page==UI_BMS_PROTOCOL && s_modbus_ui.setting_group==2){
                s_modbus_ui.battery_limits_page=true;
                const panel_setting_t *type=panel_setting_find(0x4107);
                if(type)s_modbus_ui.selected=(uint16_t)(type-panel_setting(0));
            }
        }
        s_modbus_active=true;s_modbus_drawn=false;
        return;
    }
#ifdef PANEL_BMS_GATEWAY_ENABLED
    if(event.action==FULL_UI_USB_UPGRADE){
        s_ui.confirm=false;s_ui.dirty=true;
        if(!panel_bus_usb_set_upgrade(event.value!=0)){
            panel_sound_play(PANEL_SOUND_ERROR);
            snprintf(s_ui.message,sizeof(s_ui.message),"%s",s_ui_data.language_zh?"检查 USB 或稍后重试":"Check USB / retry");
        }
        return;
    }
#endif
    /* Weather and BLE reserve the network without writing panel preferences. */
    bool needs_admin_idle=event.action==UI_ACT_RESTART || event.action==UI_ACT_LOCAL_RESET ||
        event.action==FULL_UI_SAVE_USB_MODE || event.action==FULL_UI_SAVE_GATEWAY_WIRING;
    bool needs_ota_idle=needs_admin_idle || event.action==UI_ACT_LCD_RESET ||
        event.action==UI_ACT_APPEARANCE_SAVE || event.action==UI_ACT_SET_TIME ||
        event.action==FULL_UI_SAVE_BMS_PROTOCOL || event.action==FULL_UI_SAVE_HA;
    if(needs_ota_idle && panel_ota_blocks_action(needs_admin_idle)){
        panel_sound_play(PANEL_SOUND_ERROR);
        snprintf(s_ui.message,sizeof(s_ui.message),"Settings busy / retry");s_ui.dirty=true;return;
    }
    if(event.action==UI_ACT_OTA_CANCEL){
        OtaSnapshot snapshot;
        if(!ota_service_try_get_panel_status(&snapshot,NULL,NULL) || ota_service_cancel(snapshot.task_id)!=OTA_RESULT_OK)
            snprintf(s_ui.message,sizeof(s_ui.message),"Upgrade cannot be cancelled");
        s_ui.dirty=true;return;
    }
#ifdef PANEL_BMS_GATEWAY_ENABLED
    if(event.action==FULL_UI_SAVE_USB_MODE || event.action==FULL_UI_SAVE_GATEWAY_WIRING){
        bool saved=event.action==FULL_UI_SAVE_USB_MODE?panel_usb_mode_save((panel_usb_mode_t)event.value):
            panel_usb_gateway_wiring_save(event.value);
        if(saved)esp_restart();
        panel_sound_play(PANEL_SOUND_ERROR);
        snprintf(s_ui.message,sizeof(s_ui.message),"Save failed / retry");
        s_ui.dirty=true;
        return;
    }
#endif
#ifdef PANEL_USB_UNIFIED_RELEASE
    if(event.action==FULL_UI_SAVE_HA){
        panel_preferences_t next={.ha_enabled=event.value!=0};
        bool saved=panel_preferences_update(&next,PANEL_PREF_HA);
        if(saved)s_ui_data.ha_enabled=next.ha_enabled;
        else snprintf(s_ui.message,sizeof(s_ui.message),"Save failed / retry");
        panel_sound_play(saved?PANEL_SOUND_SUCCESS:PANEL_SOUND_ERROR);
        s_ui.dirty=true;return;
    }
#endif
    if(event.action==FULL_UI_DETECT_BMS){
        if(panel_ota_active())snprintf(s_ui.message,sizeof(s_ui.message),"Upgrade busy");
        else if(!panel_bms_detect_start())snprintf(s_ui.message,sizeof(s_ui.message),"Target not ready");
        s_ui.dirty=true;
    }else if(event.action==FULL_UI_SAVE_BMS_PROTOCOL){
        bool saved=panel_bms_protocol_set((panel_bms_protocol_t)event.value);
        panel_sound_play(saved ? PANEL_SOUND_SUCCESS : PANEL_SOUND_ERROR);
        snprintf(s_ui.message,sizeof(s_ui.message),"%s",saved?"":"Save failed / retry");
        s_ui.dirty=true;
    }else if(event.action==UI_ACT_APPEARANCE_PREVIEW){s_preview_style=(uint8_t)(event.value&3);
        (void)panel_display_unpack(event.index,&s_preview_display);
        if(s_ui.selected==5 && (s_ui.time_fields[4]&PANEL_FEEDBACK_BEEP_EDIT))
            panel_sound_preview((uint8_t)panel_feedback_beep_percent((unsigned)s_ui.time_fields[3]));
        panel_update_backlight();s_ui.dirty=true;}
    else if(event.action==UI_ACT_APPEARANCE_CANCEL){
        panel_sound_preview(0);panel_discard_preview();s_ui.dirty=true;}
    else if(event.action==UI_ACT_APPEARANCE_SAVE)panel_save_appearance(event);
    else if(event.action==UI_ACT_REFRESH){arm_poll_request_config();arm_poll_request_info();}
    else if(event.action==UI_ACT_LCD_RESET)s_manual_recovery_pending=true;
    else if(event.action==UI_ACT_RESTART)esp_restart();
    else if(event.action==UI_ACT_LOCAL_RESET){
        bool saved=panel_preferences_reset();
        if(saved){
            full_ui_reload_local_preferences();panel_load_local();direct_ui_init(&s_ui);
            snprintf(s_ui.message,sizeof(s_ui.message),"Local settings restored");
        }else snprintf(s_ui.message,sizeof(s_ui.message),"Save failed / retry");
        panel_sound_play(saved ? PANEL_SOUND_SUCCESS : PANEL_SOUND_ERROR);
        s_ui.dirty=true;
    }else if(event.action==UI_ACT_SET_TIME){
        bool saved=panel_set_time(event.value!=0);
        panel_sound_play(saved ? PANEL_SOUND_SUCCESS : PANEL_SOUND_ERROR);
        if(saved)s_ui.editing=false;
        snprintf(s_ui.message,sizeof(s_ui.message),"%s",saved?(event.value?"Time saved":"Time zone saved"):"Invalid date / save failed");
        s_ui.dirty=true;
    }
}
static bool panel_restart_edge(unsigned *step,uint32_t *last,uint8_t key,uint32_t timestamp)
{
    static const uint8_t restart_sequence[] = {
        DIRECT_KEY_UP, DIRECT_KEY_UP, DIRECT_KEY_DOWN, DIRECT_KEY_DOWN,
        DIRECT_KEY_LEFT, DIRECT_KEY_RIGHT,
    };
    enum { RESTART_MAX_KEY_GAP_MS = 3000 };
    if(timestamp-*last>RESTART_MAX_KEY_GAP_MS)*step=0;
    *last=timestamp;
    if(key==restart_sequence[*step])(*step)++;
    else if(key==DIRECT_KEY_UP)*step=*step==2 ? 2 : 1;
    else *step=0;
    if(*step<sizeof(restart_sequence))return false;
    *step=0;
    return true;
}

#ifdef PANEL_USB_RTU
void direct_panel_stalled_key(uint8_t key,uint32_t timestamp)
{
    /* A wedged UI cannot drain its queue. Only count a complete sequence
     * during one continuous stall. Never access LVGL/SPI on the scanner. */
    static unsigned step;
    static uint32_t last,heartbeat;
    uint32_t tick=atomic_load(&s_panel_tick);
    if(heartbeat!=tick){heartbeat=tick;step=0;}
    if((int32_t)(timestamp-tick)<=2000 || !atomic_load(&s_first_frame_done) ||
       atomic_load(&s_blank) || direct_dsp_boot_active() || panel_ota_blocks_action(true)){
        step=0;
        return;
    }
    if(panel_restart_edge(&step,&last,key,timestamp) && ota_service_admin_begin()){
        if(tick==atomic_load(&s_panel_tick))esp_restart();
        ota_service_admin_end();
    }
}
#endif

static bool panel_reset_shortcut(uint8_t key, uint32_t timestamp, bool press)
{
    static uint32_t last_press_ms;

    if(!press)return false;
    if(key==DIRECT_KEY_LCD_RESET){
        s_restart_shortcut_step=0;
        ESP_LOGW(TAG,"RESET_SHORTCUT key=%u action=LCD",key);
        panel_action((direct_ui_event_t){.action=UI_ACT_LCD_RESET});
        return true;
    }
    /* Observe physical edges across page changes, including flow navigation.
     * Only the final RIGHT is consumed. */
    if(!s_restart_shortcut_step && key!=DIRECT_KEY_UP)return false;
    if(panel_ota_blocks_action(true)){
        s_restart_shortcut_step=0;
        return false;
    }
    if(!panel_restart_edge(&s_restart_shortcut_step,&last_press_ms,key,timestamp))return false;
    ESP_LOGW(TAG,"RESET_SHORTCUT key=%u action=RESTART",key);
    panel_action((direct_ui_event_t){.action=UI_ACT_RESTART});
    return true;
}
static void panel_recovery_keys(void)
{
    uint8_t key;uint32_t timestamp;bool press;
    while(direct_keys_get_event_with_press(&key,&timestamp,&press)){
        if(panel_key_current(timestamp) && panel_reset_shortcut(key,timestamp,press))return;
    }
}
#include "panel_diagnostics.inc"
/* Keep the latest verified option through short read gaps, never across
 * inverter contexts. No synthetic BACK/ENTER events or hidden saves. */
static void panel_auto_home_tick(bool protected_page)
{
    static bool enabled;
    static uint32_t context;
    const panel_snapshot_t *s=&s_modbus_snapshot;
    if(!s_modbus_active && s_ui.page==UI_HOME)return;
    if(!s_modbus_active && !panel_bus_snapshot(&s_modbus_snapshot))return;
    if(context!=s->context_generation){context=s->context_generation;enabled=false;}
    uint16_t flags,setting;
    if(!s->scanning && panel_fresh(s,0x351) && panel_value(s,0x351,&flags) &&
       panel_setting_decode_current(s,0x4131,flags,&setting))enabled=setting==1;
    if(!enabled || protected_page || s->scanning || s->command_busy ||
       now_ms()-s_last_input<60000U || s_ui_data.ota_busy)return;
    if(s_modbus_active){
        if(s_modbus_ui.pending || s_modbus_ui.editing || s_modbus_ui.review ||
           s_modbus_ui.model_setup || s_modbus_ui.battery_draft)return;
        panel_bus_request_settings(NULL,0);
        s_modbus_active=false;s_modbus_drawn=false;
        panel_ui_init(&s_modbus_ui);
    }else{
        if(s_ui.editing || s_ui.pending || s_ui.confirm)return;
        switch(s_ui.page){
        case UI_MENU:case UI_SUBMENU:case UI_BMS:case UI_ALARM:case UI_WEATHER:case UI_FLOW_STATUS:break;
        case UI_HELP:if(s_ui.detail_page)return;break;
        default:return;
        }
    }
    s_bms_settings_from_modbus=false;s_restart_shortcut_step=0;
    direct_ui_init(&s_ui);s_have_previous=false;
}
static void full_modbus_panel_tick(void)
{
    static uint32_t last_ota_query;
    s_modbus_ui.diag_pages=PANEL_DIAG_PAGES;
    if(!panel_bus_snapshot(&s_modbus_snapshot)){
        /* A failed driver start must leave the screen navigable. Empty cache
         * also prevents the UI from admitting inverter settings. */
        memset(&s_modbus_snapshot,0,sizeof(s_modbus_snapshot));
        s_modbus_snapshot.now_ms=now_ms();
    }
    if(s_modbus_ui.page==PANEL_PAGE_DIAG && s_modbus_ui.detail==1 && now_ms()-last_ota_query>5000U){
        panel_bus_request_ota_diagnostics();last_ota_query=now_ms();
    }
    s_modbus_ui.language_en=(s_preview_style&2)==0;
    s_modbus_ui.local_alarms=full_alarm_local_active();
    if(s_modbus_ui.page==PANEL_PAGE_ALARMS || s_modbus_ui.page==PANEL_PAGE_ALARM_HISTORY){
        static panel_alarm_history_view_t history;
        full_alarm_history_snapshot(&history);
        s_modbus_ui.alarm_history=&history;
    }
    if(s_modbus_ui.battery_limits_page){
        const direct_bms_measurement_t *b=&s_ui_data.bms;
        bool fresh=s_ui_data.bms_online && full_battery_sample_valid(&s_ui_data) &&
                   direct_bms_fresh(b,BMS_ALARMS,s_ui_data.bms_age_ms,5000U) &&
                   direct_bms_fresh(b,BMS_LIMITS,s_ui_data.bms_age_ms,5000U) &&
                   !b->protection && !b->warning;
        s_modbus_ui.battery_charge_deciamp=fresh?b->charge_max_deciamp:0;
        s_modbus_ui.battery_charge_decivolt=fresh?b->charge_max_decivolt:0;
        s_modbus_ui.battery_discharge_decivolt=fresh?b->discharge_min_decivolt:0;
    }
    bool was_pending = s_modbus_ui.pending;
    panel_ui_sync(&s_modbus_ui,&s_modbus_snapshot);
    if (was_pending && !s_modbus_ui.pending) {
        if (s_modbus_ui.pending_type == PANEL_CMD_CONFIG) {
            const panel_result_t *receipt = panel_result_find(&s_modbus_snapshot, s_modbus_ui.pending_sequence);
            panel_sound_play(receipt && receipt->state == PANEL_WRITE_IDLE ? PANEL_SOUND_SUCCESS : PANEL_SOUND_ERROR);
        } else if (s_modbus_ui.pending_type == PANEL_CMD_WRITE && s_modbus_ui.have_result) {
            switch (s_modbus_ui.last_result) {
            case PANEL_WRITE_CONFIRMED: panel_sound_play(PANEL_SOUND_SUCCESS); break;
            case PANEL_WRITE_PROTOCOL_ACCEPTED: panel_sound_play(PANEL_SOUND_CONFIRM); break;
            case PANEL_WRITE_PROCESSED:
            case PANEL_WRITE_UNCERTAIN:
            case PANEL_WRITE_REJECTED: panel_sound_play(PANEL_SOUND_ERROR); break;
            default: break;
            }
        }
    }
    const bool flow_detail=panel_home_is_flow(s_ui_data.home_focus) && s_modbus_root==PANEL_PAGE_DETAILS &&
        (s_ui.page==UI_HOME || s_ui.page==UI_FLOW_STATUS);
    uint8_t key;uint32_t timestamp;bool press;
    while(direct_keys_get_event_with_press(&key,&timestamp,&press)){
        if(!panel_track_key(key,timestamp,press))continue;
        bool page_turn=s_modbus_ui.page==PANEL_PAGE_DETAILS || s_modbus_ui.page==PANEL_PAGE_ALARMS ||
            s_modbus_ui.page==PANEL_PAGE_ALARM_HISTORY ||
            s_modbus_ui.page==PANEL_PAGE_DIAG ||
            (s_modbus_ui.page==PANEL_PAGE_SETTINGS && !s_modbus_ui.editing &&
             (key==DIRECT_KEY_LEFT || key==DIRECT_KEY_RIGHT));
        if(!press && page_turn)continue;
        unsigned sequence=atomic_fetch_add(&s_panel_key_events,1)+1;
        ESP_LOGI(TAG,"LCD_MB_KEY seq=%u key=%u page=%u edit=%u review=%u pending=%u",
                 sequence,key,s_modbus_ui.page,s_modbus_ui.editing,s_modbus_ui.review,s_modbus_ui.pending);
        if(panel_wake_key())continue;
        if(panel_reset_shortcut(key,timestamp,press))return;
        bool power=s_modbus_ui.page==PANEL_PAGE_POWER;
        bool deep_review=s_modbus_ui.page==PANEL_PAGE_COMM && s_modbus_ui.selected==5;
        if(deep_review && key==DIRECT_KEY_ENTER && !press)continue;
        bool reviewing=s_modbus_ui.review;
        /* A second press buffered before the confirmation frame cannot send. */
        if((power || deep_review) && reviewing && key==DIRECT_KEY_ENTER &&
           (!s_modbus_drawn || (int32_t)(timestamp-s_power_review_visible_ms)<=0))continue;
        if(flow_detail){
            if(key==DIRECT_KEY_LEFT)key=DIRECT_KEY_BACK;
            if(key!=DIRECT_KEY_BACK){
                if(s_ui.page==UI_HOME && (key==DIRECT_KEY_UP || key==DIRECT_KEY_DOWN)){
                    s_ui.selected=(uint8_t)((s_ui.selected+(key==DIRECT_KEY_UP?PANEL_FLOW_STATUS-1:1))%PANEL_FLOW_STATUS);
                    s_modbus_ui.detail=panel_flow_detail(s_ui.selected);
                }else if(s_ui.page==UI_HOME && s_ui.selected==PANEL_FLOW_BATTERY && key==DIRECT_KEY_ENTER){
                    panel_bus_request_settings(NULL,0);
                    s_modbus_active=false;s_have_previous=false;s_ui.dirty=true;
                    s_ui.page=UI_BMS;s_ui.parent_page=UI_BATTERY;s_ui.detail_page=0;
                    return;
                }
                continue;
            }
        }
        if(key==DIRECT_KEY_BACK && panel_ui_can_exit(&s_modbus_ui,&s_modbus_snapshot,s_modbus_root)){
            panel_bus_request_settings(NULL,0);
            s_modbus_active=false;s_have_previous=false;s_ui.dirty=true;
            return;
        }
        if(key==DIRECT_KEY_ENTER && s_modbus_ui.page==PANEL_PAGE_SETTING_GROUPS &&
           s_modbus_ui.selected==PANEL_SETTING_GROUP_BMS){
            panel_bus_request_settings(NULL,0);
            s_modbus_active=false;
            s_bms_settings_return=s_ui;
            s_bms_settings_from_modbus=true;
            s_ui.page=UI_BMS_PROTOCOL;
#ifdef PANEL_BMS_GATEWAY_ENABLED
            /* Track the settings entry while the native editor owns the display. */
            s_ui.parent_page=UI_CONFIG;
            s_ui.editing=false;
            s_ui.selected=0;
#else
            s_ui.editing=true;
            s_ui.selected=(uint8_t)panel_bms_protocol_get();
#endif
            s_ui.message[0]=0;
            s_ui.dirty=true;
            s_have_previous=false;
            return;
        }
        panel_command_t command={0};
        if(panel_ui_key(&s_modbus_ui,key,&s_modbus_snapshot,&command)){
            uint32_t sequence;
            bool accepted;
#ifdef PANEL_BMS_VOLTAGE_TEST
            if(s_modbus_ui.page==PANEL_PAGE_POWER && command.type==PANEL_CMD_WRITE &&
               command.address==0x4123 && command.value==2)
                accepted=panel_bus_bench_local_off(s_modbus_snapshot.context_generation,&sequence);
            else
#endif
                accepted=panel_bus_submit_in_context(&command,s_modbus_snapshot.context_generation,&sequence);
            if(accepted)panel_ui_submitted(&s_modbus_ui,sequence,command.type);
            else {
                panel_ui_submit_failed(&s_modbus_ui,command.type);
                panel_sound_play(PANEL_SOUND_ERROR);
            }
        }
        const panel_setting_t *item=s_modbus_ui.page==PANEL_PAGE_SETTINGS?panel_setting(s_modbus_ui.selected):NULL;
        ESP_LOGI(TAG,"LCD_MB_APPLY seq=%u page=%u item=%u reg=%04X edit=%u review=%u pending=%u blocked=%u reason=%s",
                 sequence,s_modbus_ui.page,s_modbus_ui.selected,item?item->address:0,
                 s_modbus_ui.editing,s_modbus_ui.review,s_modbus_ui.pending,s_modbus_ui.blocked,s_modbus_ui.message);
        if(s_modbus_ui.page==PANEL_PAGE_DETAILS)
            ESP_LOGD(TAG,"LCD_DETAIL page=%u/%u key=%u",(unsigned)s_modbus_ui.detail+1U,PANEL_DETAIL_PAGES,key);
        if((power || deep_review) && !reviewing && s_modbus_ui.review){
            s_modbus_drawn=false;
            break;
        }
    }
    /* Both the menu and the energy-flow shortcut use the same battery page.
     * Refresh after key handling so the first frame already has the pack SOC. */
    s_modbus_ui.have_live_soc=s_ui_data.bms_online &&
        direct_bms_live_soc_tenths(&s_ui_data.bms,s_ui_data.bms_age_ms,&s_modbus_ui.live_soc_tenths);
    panel_ui_view(&s_modbus_ui,&s_modbus_snapshot,&s_modbus_view);
    if(flow_detail){
        panel_view_t *v=&s_modbus_view;
        const char *name=panel_detail_group_label(s_modbus_ui.detail,v->language_en);
        memset(v->key_labels,0,sizeof(v->key_labels));
        v->key_labels[KEY_BACK]=KEY_RETURN;v->key_labels[KEY_LEFT]=KEY_GO_BACK;
        if(s_ui.page==UI_HOME){
            snprintf(v->title,sizeof(v->title),"%s %u/4",name,(unsigned)s_ui.selected+1);
            v->key_labels[KEY_UP]=KEY_PREV;v->key_labels[KEY_DOWN]=KEY_NEXT;
            if(s_ui.selected==PANEL_FLOW_BATTERY)v->key_labels[KEY_ENTER]=KEY_BMS;
        }else snprintf(v->title,sizeof(v->title),"%s",name);
    }
#ifdef PANEL_BMS_GATEWAY_ENABLED
    static uint32_t battery_query_ms;
    static bool battery_page;
    if(s_modbus_ui.page==PANEL_PAGE_DIAG && s_modbus_ui.detail==3){
        if(!battery_page || now_ms()-battery_query_ms>=4000U){
            battery_page=true;
            battery_query_ms=now_ms();
            panel_bus_request_bms_diagnostics();
            if(s_ui_data.bms_protocol==PANEL_BMS_JBD_A14 && s_ui_data.bms_online)
                panel_bms_request_jbd_version();
        }
    }else battery_page=false;
#endif
    if(s_modbus_ui.page==PANEL_PAGE_DIAG && s_modbus_ui.detail>=2)
        panel_diagnostics_view(&s_modbus_view,s_modbus_ui.detail,&s_modbus_snapshot,&s_ui_data);
    if(s_modbus_view.detail_dashboard && s_modbus_view.illustration==3){
        const direct_bms_measurement_t *b=&s_ui_data.bms;
        panel_view_t *v=&s_modbus_view;
        bool valid=full_battery_sample_valid(&s_ui_data);
        bool online=valid && s_ui_data.bms_online;
        snprintf(v->subtitle,sizeof(v->subtitle),"%s",
                 full_bms_display_name(s_ui_data.bms_protocol,!s_modbus_view.language_en));
        snprintf(v->values[3],sizeof(v->values[3]),"%s",v->language_en?
                 (online?"Connected":"Disconnected"):(online?"已连接":"未连接"));
        if(valid){
            unsigned voltage=b->voltage_10mv;
            int32_t current=b->current_10ma;
            unsigned magnitude=current<0?0U-(unsigned)current:(unsigned)current;
            snprintf(v->values[0],sizeof(v->values[0]),"%u.%02u V",voltage/100,voltage%100);
            snprintf(v->values[1],sizeof(v->values[1]),"%s%u.%02u A",current<0?"-":"",magnitude/100,magnitude%100);
            snprintf(v->values[2],sizeof(v->values[2]),"%u%%",direct_bms_percent(b,b->soc_percent));
            if(!online)v->stale_rows|=7;
        }
    }
    if(s_modbus_view.detail_dashboard && s_modbus_view.illustration==7 &&
       full_battery_sample_valid(&s_ui_data)){
        snprintf(s_modbus_view.values[3],sizeof(s_modbus_view.values[3]),"%s",
                 full_bms_display_name(s_ui_data.bms_protocol,!s_modbus_view.language_en));
        if(!s_ui_data.bms_online)s_modbus_view.stale_rows|=1U<<3;
    }
    if(!s_modbus_ui.editing && !s_modbus_ui.review && !s_modbus_ui.pending &&
       !s_modbus_ui.blocked && !s_modbus_ui.have_result)
        panel_bus_request_settings(s_modbus_view.setting_addresses,s_modbus_view.setting_count);
    s_modbus_view.activity_frame=s_modbus_ui.pending?1:0;
    atomic_store(&s_panel_page,0x100U+s_modbus_ui.page);
    s_modbus_view.theme_light=(s_preview_style&1)!=0;
    if(!s_blank && s_panel_initialized){
        bool changed=!s_modbus_drawn || memcmp(&s_modbus_view,&s_modbus_previous,sizeof(s_modbus_view));
        panel_stage(PANEL_RENDER);
        uint32_t draw_start=now_ms();
        if(!panel_set_view_inversion(true)){s_modbus_drawn=false;return;}
        unsigned errors=atomic_load(&s_lcd_tx_errors);
        if(changed)panel_lvgl_show_modbus(&s_modbus_view);
        panel_lvgl_refresh(now_ms(),!s_modbus_drawn);
        bool ok=atomic_load(&s_lcd_tx_errors)==errors && panel_finish_reveal();
        if(ok){
            if(!s_modbus_drawn && s_modbus_ui.review && (s_modbus_ui.page==PANEL_PAGE_POWER ||
               (s_modbus_ui.page==PANEL_PAGE_COMM && s_modbus_ui.selected==5)))
                s_power_review_visible_ms=now_ms();
            s_modbus_previous=s_modbus_view;s_modbus_drawn=true;
            if(changed)atomic_fetch_add(&s_panel_frames,1);
            atomic_store(&s_first_frame_done,true);
        }else s_modbus_drawn=false;
        panel_track_frame(draw_start);
    }
}

static bool panel_ble_pairing_popup(void)
{
    uint32_t pin=0;
    bool visible=ble_prov_pairing_pin(&pin);
    if(visible && panel_ota_active()){
        ble_prov_cancel_pairing();
        visible=false;
    }
    if(visible){
        uint8_t key;uint32_t sampled;bool press;
        while(direct_keys_get_event_with_press(&key,&sampled,&press)){
            if(press && key==DIRECT_KEY_LCD_RESET && panel_key_current(sampled)){
                panel_reset_shortcut(key,sampled,press);
                break;
            }
            if(press && key==DIRECT_KEY_BACK && panel_key_current(sampled)){
                ble_prov_cancel_pairing();
                visible=false;
            }
        }
    }
    panel_lvgl_pairing_popup(visible,pin,(s_preview_style&1U)!=0,(s_preview_style&2U)!=0);
    if(!visible)return false;
    panel_idle_tick(true);
    unsigned errors=atomic_load(&s_lcd_tx_errors);
    panel_lvgl_refresh(now_ms(),s_reveal!=PANEL_VISIBLE);
    if(errors!=atomic_load(&s_lcd_tx_errors))s_panel_initialized=false;
    else if(panel_finish_reveal())atomic_store(&s_first_frame_done,true);
    return true;
}

static void panel_task(void *arg) {
    (void)arg;
    panel_stage(PANEL_LOCAL);
    atomic_store(&s_panel_stack_free,uxTaskGetStackHighWaterMark(NULL));
    ESP_LOGI(TAG,"LCD_LVGL: RGB565 partial buffer=%u, menus=%u Modbus settings=%u",
             (unsigned)sizeof(s_strip_pixels),direct_ui_menu_count(),(unsigned)panel_setting_count());
    direct_ui_init(&s_ui);panel_load_local();onboarding_state_init(&s_onboarding);
    nvs_handle_t guide;if(nvs_open("phone_guide",NVS_READONLY,&guide)==ESP_OK){size_t n=sizeof(s_dismissed_sn);if(nvs_get_str(guide,"dismissed_sn",s_dismissed_sn,&n)!=ESP_OK)s_dismissed_sn[0]=0;nvs_close(guide);}
    /* Brand splash, drawn on the saved theme before the first UI frame.
     * Force a full repaint afterwards so the splash cannot bleed into it. */
    panel_stage(PANEL_SPLASH);
    if(!esp_ptr_dma_capable(s_strip_pixels) ||
       !esp_ptr_dma_capable((const uint8_t *)s_strip_pixels+sizeof(s_strip_pixels)-1) ||
       !panel_lvgl_init(s_strip_pixels,panel_write_pixels,now_ms())){
        ESP_LOGE(TAG,"LCD_LVGL initialization failed");
        panel_stage(PANEL_FAILED);vTaskDelete(NULL);return;
    }
    if(s_panel_initialized){
        panel_lvgl_splash((s_saved_style&1)!=0);
        unsigned errors=atomic_load(&s_lcd_tx_errors);
        panel_lvgl_refresh(now_ms(),true);
        /* Register init deliberately leaves DISPON off. The removed legacy
         * splash used to enable scanout; the LVGL boot path must do it after
         * the complete first frame, before starting the normal UI loop. */
        if(atomic_load(&s_lcd_tx_errors)==errors)direct_panel_enable_display();
        s_panel_initialized=atomic_load(&s_lcd_tx_errors)==errors;
        if(s_panel_initialized){
            panel_sound_play(PANEL_SOUND_BOOT);
            uint32_t started=now_ms();
            while(now_ms()-started<PANEL_SPLASH_DURATION_MS){
                vTaskDelay(pdMS_TO_TICKS(30));
                panel_lvgl_refresh(now_ms(),false);
                atomic_store(&s_panel_tick,now_ms());
                if(atomic_load(&s_lcd_tx_errors)!=errors){s_panel_initialized=false;break;}
            }
        }
        if(!s_panel_initialized)ESP_LOGW(TAG,"LCD_LVGL startup transfer failed; retrying through recovery owner");
    }
    s_have_previous=false;s_ui.dirty=true;
    uint32_t last_render=0;s_last_input=now_ms();
    uint32_t last_signature=0;
    s_recovery.last_attempt_ms=now_ms();
    s_recovery.baseline_errors=atomic_load(&s_recovery_error_baseline);
#ifdef PANEL_BMS_VOLTAGE_TEST
    bench_ui_boot(&s_ui);
#endif
    panel_stage(PANEL_SNAPSHOT);
    panel_snapshot();
    for(;;){
        atomic_store(&s_panel_tick,now_ms());
        panel_stage(PANEL_INPUT);
        panel_sound_volume_row(!s_modbus_active && !s_blank && s_ui.page==UI_APPEARANCE && s_ui.selected==5);
        panel_service_recovery();
        if(panel_ble_aux_take_preferences_changed()){
            panel_load_local();
            if(s_ui.page==UI_APPEARANCE){
                panel_feedback_settings_t feedback=panel_feedback_preferences();
                s_ui.appearance_theme=(s_saved_style&1U)!=0;
                s_ui.appearance_language=(s_saved_style&2U)!=0;
                s_ui.time_fields[0]=s_saved_display.brightness;
                s_ui.time_fields[1]=s_local_blank?s_saved_display.timeout_index:0;
                s_ui.time_fields[2]=feedback.led_brightness;
                s_ui.time_fields[3]=feedback.beep_mode;
                s_ui.time_fields[4]=0;
            }
            s_ui.dirty=true;
            s_have_previous=false;
        }
        if(!s_panel_initialized){
            panel_stage(PANEL_FAILED);
            panel_recovery_keys();
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if(panel_ble_pairing_popup()){
            panel_alarm_feedback();
            panel_stage(PANEL_WAIT);
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if(s_modbus_active && panel_ota_active()){
            s_modbus_active=false;s_have_previous=false;s_ui.dirty=true;
        }
        if(s_modbus_active){
            panel_stage(PANEL_SNAPSHOT);
            panel_snapshot();
            panel_stage(PANEL_INPUT);
            full_modbus_panel_tick();
            bool blocked=panel_alarm_feedback() || s_ui_data.ota_busy || s_modbus_snapshot.command_busy;
            panel_idle_tick(blocked);
            if(s_modbus_active)panel_auto_home_tick(blocked);
            panel_stage(PANEL_WAIT);
            static uint32_t last_stack_check;
            if(now_ms()-last_stack_check>=1000U){
                last_stack_check=now_ms();
                atomic_store(&s_panel_stack_free,uxTaskGetStackHighWaterMark(NULL));
            }
            if(s_modbus_active)direct_keys_wait_ms(20);
            continue;
        }
        bool handled_key=false;
        onboarding_inputs_t inputs=panel_onboarding_inputs();
        if(s_ui.page==UI_PHONE_SETUP&&!s_onboarding.visible){
         /* Manual settings entry: preserve navigation, allow missing PIN guidance. */
         inputs.editing=false;s_phone_return=UI_SUBMENU;
         if(onboarding_state_open(&s_onboarding,&inputs,now_ms())!=ONBOARDING_OPENED)panel_onboarding_close();
        }
        onboarding_change_t change=onboarding_state_tick(&s_onboarding,&inputs,now_ms(),true);
        if(change==ONBOARDING_OPENED){s_phone_return=UI_HOME;s_ui.page=UI_PHONE_SETUP;s_ui.dirty=true;}
        if(change==ONBOARDING_CLOSED)panel_onboarding_close();
        if(s_onboarding.visible)onboarding_qr_update(&s_onboarding_qr,g_device_sn,s_pair_pin);
        if(s_ui_data.ota_busy && s_ui.page!=UI_UPGRADE){
            s_bms_settings_from_modbus=false;
            if(s_ui.page==UI_APPEARANCE)panel_discard_preview();
            s_ui.page=UI_UPGRADE;s_ui.confirm=false;s_ui.message[0]=0;s_ui.dirty=true;
        }
        if(s_ui_data.ota_busy)firmware_home_due(now_ms());
        uint8_t key;uint32_t sampled;bool press;
        while(direct_keys_get_event_with_press(&key,&sampled,&press)){
            if(!panel_track_key(key,sampled,press))continue;
#ifdef PANEL_BMS_VOLTAGE_TEST
            if(!press && s_ui.page==UI_GATEWAY_WIRING)continue;
#endif
            if(!press && (s_ui.page==UI_FLOW_STATUS || (s_ui.page==UI_HOME && panel_home_is_flow(s_ui_data.home_focus)) ||
                          s_ui.page==UI_BMS || s_ui.page==UI_UPGRADE || s_ui.page==UI_HA ||
                          (s_ui.page==UI_SUBMENU && (key==DIRECT_KEY_LEFT || key==DIRECT_KEY_RIGHT))))continue;
            unsigned key_sequence=atomic_fetch_add(&s_panel_key_events,1)+1;
            ESP_LOGI(TAG,"LCD_KEY received seq=%u key=%u page=%u guide=%u blank=%u",
                     key_sequence,key,s_ui.page,s_onboarding.visible,s_blank);
            handled_key=true;
            bool woke=panel_wake_key();
            if(woke)continue;
#ifdef PANEL_BMS_GATEWAY_ENABLED
            if(s_ui.page==UI_USB_MODE && !press && key==DIRECT_KEY_ENTER)continue;
            if(!s_ui_data.usb_upgrading && panel_reset_shortcut(key,sampled,press))continue;
#else
            if(panel_reset_shortcut(key,sampled,press))continue;
#endif
            if(s_onboarding.visible){
             if(key==1){
              if(onboarding_state_back(&s_onboarding)==ONBOARDING_SAVE_DISMISSED){
               nvs_handle_t h;if(nvs_open("phone_guide",NVS_READWRITE,&h)==ESP_OK){if(nvs_set_str(h,"dismissed_sn",g_device_sn)==ESP_OK&&nvs_commit(h)==ESP_OK)snprintf(s_dismissed_sn,sizeof(s_dismissed_sn),"%s",g_device_sn);nvs_close(h);}
              }
              panel_onboarding_close();
              break;
             }else{
              onboarding_state_activity(&s_onboarding,now_ms());
             }
             continue;
            }
            if(s_ui.page==UI_WIFI){wifi_ui_key(key);continue;}
            if(s_ui.page==UI_UPGRADE && !panel_ota_active()){firmware_ui_key(key);continue;}
            if(s_ui.page==UI_WEATHER){weather_ui_key(key);continue;}
            if(s_bms_settings_from_modbus && s_ui.page==UI_BMS_PROTOCOL && key==DIRECT_KEY_BACK
#ifdef PANEL_BMS_GATEWAY_ENABLED
               && !s_ui.editing
#endif
            ){
                s_bms_settings_from_modbus=false;
                s_ui=s_bms_settings_return;
                s_ui.dirty=true;
#ifdef PANEL_BMS_GATEWAY_ENABLED
                panel_ui_init(&s_modbus_ui);
                s_modbus_root=s_modbus_ui.page=PANEL_PAGE_SETTING_GROUPS;
                s_modbus_ui.selected=PANEL_SETTING_GROUP_BMS;
#endif
                s_modbus_active=true;
                s_modbus_drawn=false;
                break;
            }
            direct_ui_page_t previous_page=s_ui.page;
            direct_ui_event_t event=direct_ui_key(&s_ui,key,sampled,&s_ui_data);panel_action(event);
            if(previous_page!=s_ui.page && (previous_page==UI_HOME || previous_page==UI_FLOW_STATUS))break;
            ESP_LOGI(TAG,"LCD_KEY applied seq=%u page=%u selected=%u action=%u",
                     key_sequence,s_ui.page,s_ui.selected,event.action);
            if(s_modbus_active)break;
        }
        if(!s_panel_initialized || s_modbus_active)continue;
        if(s_ui.page==UI_WIFI && !s_ui.detail_page){
            s_ui.detail_page=1;
            panel_wifi_status_t state=panel_wifi_status();
            if(state!=PANEL_WIFI_SCANNING && state!=PANEL_WIFI_CONNECTING)wifi_ui_scan();
        }else if(s_ui.page!=UI_WIFI && s_wifi_length)wifi_edit_reset();
#ifndef PANEL_BMS_GATEWAY_ENABLED
        panel_bus_request_settings(NULL,0);
#endif
        panel_stage(PANEL_SNAPSHOT);
        panel_snapshot();
        bool alarm=panel_alarm_feedback();
        bool hold_screen=alarm || direct_dsp_boot_active();
#ifdef PANEL_BMS_VOLTAGE_TEST
        hold_screen|=s_ui.page==UI_GATEWAY_WIRING && (s_ui.bench_wait || s_ui_data.bench_seconds);
#endif
        if(firmware_home_due(now_ms())){
            direct_ui_init(&s_ui);s_have_previous=false;s_catalog_open=false;
        }
        panel_idle_tick(hold_screen || s_ui_data.ota_busy || s_firmware_result);
        panel_auto_home_tick(hold_screen || s_onboarding.visible);
        atomic_store(&s_panel_page,s_ui.page);
        panel_stage(PANEL_RENDER);
        uint32_t draw_start=now_ms();
        bool catalog=firmware_ui_tick();
        if(s_ui.page==UI_WIFI)wifi_ui_view(&s_view,s_ui_data.language_zh);
        else if(s_ui.page==UI_WEATHER)weather_ui_view(&s_view,s_ui_data.language_zh);
        else if(catalog)firmware_ui_view(&s_view,s_ui_data.language_zh);
        else direct_ui_build(&s_ui,&s_ui_data,&s_view);
        uint32_t signature=direct_display_signature(&s_ui,&s_ui_data,&s_view);
        if(s_ui.page==UI_HOME){
            if(!PANEL_FLOW_ONLY)signature^=s_ui_data.today_pv_wh ^ (s_ui_data.home_focus<<24) ^ (s_ui_data.energy_valid<<22);
            const uint8_t *home=(const uint8_t *)&s_home_readings;
            for(size_t i=0;i<sizeof(s_home_readings);i++)signature=(signature^home[i])*16777619U;
            signature=(signature^full_inverter_alarm_active(&s_ui_data))*16777619U;
            full_battery_source_t battery=full_battery_source(&s_ui_data);
            signature=(signature^(uint32_t)battery)*16777619U;
            if(battery==FULL_BATTERY_DIRECT){
                signature=(signature^s_ui_data.bms.soc_percent)*16777619U;
                signature=(signature^s_ui_data.bms.voltage_10mv)*16777619U;
                if(panel_home_is_flow(s_ui_data.home_focus))
                    signature=(signature^(uint32_t)s_ui_data.bms.current_10ma)*16777619U;
                signature^=s_ui_data.bms_online;
            }else if(battery==FULL_BATTERY_INVERTER){
                signature=(signature^s_ui_data.inverter_battery.values[2])*16777619U;
                signature^=s_ui_data.inverter_battery.valid|(unsigned)s_ui_data.inverter_battery.online<<8;
            }
        }
        if(s_ui.page==UI_PHONE_SETUP){
            signature^=(uint32_t)s_has_wifi | ((uint32_t)s_bound<<1);
            signature=(signature^s_onboarding_qr.generation)*16777619U;
            signature^=(uint32_t)s_onboarding_qr.ready<<2;
            for(size_t i=0;s_pair_pin[i];i++)signature=(signature^s_pair_pin[i])*16777619U;
            for(size_t i=0;g_device_sn[i];i++)signature=(signature^g_device_sn[i])*16777619U;
        }
        /* Show one coherent collector snapshot instead of repainting the
         * counters, address and HEX separately on each RX and TX transition.
         * Navigation, confirmations and first frames stay immediate. */
        bool trace_due=(s_ui.page!=UI_GATEWAY_WIRING && !s_ui_data.usb_upgrading) || handled_key || s_ui.dirty ||
                       now_ms()-last_render>=200U;
        if(!s_blank && s_panel_initialized && (!s_have_previous || (trace_due && signature!=last_signature) ||
                       direct_display_should_render(now_ms(),last_render,s_ui.dirty))){
            bool first=!atomic_load(&s_first_frame_done);
            panel_render();
            last_render=now_ms();
            if(!s_have_previous)s_panel_initialized=false;
            atomic_fetch_add(&s_panel_frames,1);
            if(s_have_previous)last_signature=signature;
            if(first && s_have_previous)atomic_store(&s_first_frame_done,true);
            if(first){
                atomic_store(&s_panel_stack_free,uxTaskGetStackHighWaterMark(NULL));
                ESP_LOGW(TAG,"LCD_UI_FIRST_FRAME done, ok=%u stack_free=%u",s_have_previous,atomic_load(&s_panel_stack_free));
            }
        }else if(!s_blank && s_panel_initialized){
            unsigned errors=atomic_load(&s_lcd_tx_errors);
            panel_lvgl_refresh(now_ms(),false);
            if(atomic_load(&s_lcd_tx_errors)!=errors){s_have_previous=false;s_ui.dirty=true;}
        }
        panel_track_frame(draw_start);
        panel_stage(PANEL_WAIT);
        direct_keys_wait_ms(20);
    }
}

bool direct_panel_software_healthy(void){
    return atomic_load(&s_first_frame_done) &&
           atomic_load(&s_lcd_tx_errors)==atomic_load(&s_recovery_error_baseline) &&
           now_ms()-atomic_load(&s_panel_tick)<=2000U;
}
