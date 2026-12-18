"""Exercise USB factory write formats with the SDK's cJSON parser."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
sdk_json = Path(sys.argv[2]) / 'components/json/cJSON'
factory = root.parent / 'esp32_direct/main/factory'
service = (root / 'full/factory_service.c').read_text(encoding='utf-8')
identity_source = (factory / 'factory_identity.c').read_text(encoding='utf-8')
startup = (root / 'full/app_main.c').read_text(encoding='utf-8').split('void app_main(void)', 1)[1]
assert startup.count('ota_service_init()') == 1
assert startup.index('ota_service_init()') < startup.index('panel_usb_mode_start()')
assert (startup.index('ota_service_init()') < startup.index('panel_usb_service_start()') <
        startup.index('if(!g_device_sn[0])') < startup.index('mqtt_init('))
constants = '\n'.join(line for line in service.splitlines() if line.startswith(
    ('#define PANEL_BATCH_', '#define PANEL_RUNTIME_CONFIG_V3_', '#define PANEL_USB_CONFIG_',
     '#define PANEL_USB_SN_CORRECTION_')))
inspect = service[service.index('static panel_profile_t live_inverter_profile('):service.index('static void inspect(cJSON')]
batch = service[service.index('static const char *batch_write_config('):service.index('static void process(void)')]
usb_correction = service[service.index('static bool correction_sn_format('):service.index('static const char *batch_write_config(')]
storage_correction = identity_source[identity_source.index('factory_result_t factory_identity_panel_correct_sn('):].split('#endif', 1)[0]

stubs = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "factory_identity.h"
#include "factory_wire.h"
#include "panel_catalog.h"
#include "panel_preferences.h"
#include "panel_servers.h"
#include "direct_protocol.h"
#include "cloud_binding.h"

#define ESP_OK 0
#define ESP_MAC_WIFI_STA 0
#define pdMS_TO_TICKS(ms) (ms)
#define mbedtls_platform_zeroize(bytes, length) memset(bytes, 0, length)
static const uint8_t mac[] = {0x24, 0x12, 0x34, 0x56, 0x78, 0x90};
static const char sn[] = "CS0123456789ABCD";
static const char credential[] = "host-fixture";
static const uint32_t boot_session = 7;
static factory_frame_view_t request;
static panel_snapshot_t state;
static factory_record_t identity;
static panel_preferences_t preferences;
static char legacy_sn[17];
static unsigned provision_count, legacy_count, config_count, prefs_count, refresh_count, auth_count;
static unsigned brightness;
static bool admin, force_busy, fail_prefs;
static bool upgrading, weather_busy, status_unavailable;
static unsigned short_busy;
static panel_servers_t servers;
static unsigned server_writes;
bool panel_servers_read(panel_servers_t *out){*out=servers;return true;}
bool panel_servers_save(const panel_servers_t *in){assert(admin);servers=*in;server_writes++;return true;}
static bool ota_service_try_get_panel_status(void *snapshot,bool *active,bool *busy)
{ assert(!snapshot && busy);if(status_unavailable)return false;*active=upgrading;*busy=force_busy;return true; }
static bool panel_weather_network_busy(void){return weather_busy;}
static const struct {const char *version;} app = {"0.5.10-modbus-full"};
#define esp_app_get_description() (&app)

static int esp_read_mac(uint8_t *out, int type)
{ assert(type == ESP_MAC_WIFI_STA); memcpy(out, mac, sizeof(mac)); return ESP_OK; }
static bool admin_sn_password_valid(const char *password)
{ auth_count++; return !strcmp(password, credential); }
static bool ota_service_admin_begin(void)
{ assert(!admin); if(short_busy){short_busy--;return false;}return admin = !force_busy; }
static void ota_service_admin_end(void)
{ assert(admin); admin = false; }
static int64_t esp_timer_get_time(void) { return 0; }
static void vTaskDelay(unsigned ms) { assert(ms == 20 || ms == 100); }
static bool panel_bus_snapshot(panel_snapshot_t *snapshot) { *snapshot = state; return true; }
static bool panel_bus_submit_in_context(const panel_command_t *command, uint32_t generation, uint32_t *seq)
{
 assert(admin && command->type == PANEL_CMD_CONFIG && generation == state.context_generation);
 state.config = command->config;
 *seq = ++config_count;
 panel_result_record(&state, *seq, PANEL_WRITE_IDLE, 0);
 return true;
}
factory_result_t factory_identity_read(factory_record_t *record)
{ *record = identity; return record->sn[0] ? FACTORY_OK : FACTORY_UNPROVISIONED; }
factory_result_t factory_identity_provision(const factory_record_t *record)
{
 assert(admin && factory_record_validate(record) == FACTORY_OK);
 bool locked = identity.locked;
 if (locked && !factory_record_same_identity(record, &identity)) return FACTORY_LOCKED;
 identity = *record;
 identity.locked = locked;
 provision_count++;
 return FACTORY_OK;
}
factory_result_t factory_identity_panel_provision(const char *next, const char *hardware)
{
 assert(admin && !strcmp(next,sn));
 return hardware && strlen(hardware)>15 ? FACTORY_INVALID_ARGUMENT : FACTORY_OK;
}
bool factory_identity_admin_sn(char *out, size_t size)
{ assert(size >= sizeof(legacy_sn)); strcpy(out, legacy_sn); return legacy_sn[0]; }
factory_result_t factory_identity_set_admin_sn(const char *next, bool allow_unprovisioned)
{
 assert(admin && allow_unprovisioned == !CONFIG_DIRECT_IDENTITY_PRODUCTION);
 if (!allow_unprovisioned && !identity.sn[0]) return FACTORY_UNPROVISIONED;
 legacy_count++;
 strcpy(legacy_sn, next);
 return FACTORY_OK;
}
bool panel_preferences_get(panel_preferences_t *out) { *out = preferences; return true; }
bool panel_preferences_update(const panel_preferences_t *next, unsigned mask)
{
 assert(admin);
 if (fail_prefs) return false;
 if (mask & PANEL_PREF_LED_BRIGHTNESS) preferences.feedback.led_brightness = next->feedback.led_brightness;
 if (mask & PANEL_PREF_BRIGHTNESS) preferences.display.brightness = next->display.brightness;
 if (mask & PANEL_PREF_TIMEOUT) {
  preferences.display.timeout_index = next->display.timeout_index;
  preferences.blank = next->display.timeout_index != 0;
 }
 prefs_count++;
 return true;
}
static void full_indicators_set_brightness(uint8_t raw) { brightness = raw; }
static void full_ui_reload_local_preferences(void) { refresh_count++; }

#define WIFI_DEFAULT_SSID ""
#define PANEL_IDENTITY_KEY "panel_id"
#define ESP_ERR_NVS_NOT_FOUND 1
typedef int esp_err_t;
enum {PANEL_ID_SN=7, PANEL_ID_HW=24, PANEL_ID_BYTES=40};
static char g_device_sn[17];
static uint8_t boot_panel_identity[PANEL_ID_BYTES], compact_storage[PANEL_ID_BYTES];
static unsigned identity_revision, compact_writes;
static bool initialized=true, have_compact=true, identity_locked, explicitly_paired, wifi;
static cloud_binding_state_t binding;
static int handle=1, mutex=1;
static bool take(void) { return true; }
static bool mqtt_is_connected(void) { return false; }
static bool storage_has_wifi_config(void) { return wifi; }
cloud_binding_state_t cloud_binding_get(void) { return binding; }
static void xSemaphoreGive(int key) { assert(key==mutex); }
#define atomic_fetch_add(revision, count) (*(revision)+=(count))
static factory_result_t read_panel_identity(uint8_t wire[PANEL_ID_BYTES])
{
 if(!have_compact)return FACTORY_UNPROVISIONED;
 memcpy(wire,compact_storage,PANEL_ID_BYTES);
 return FACTORY_OK;
}
static factory_result_t sticky_lock(bool *locked) { *locked=identity_locked;return FACTORY_OK; }
static bool serial_sn_valid(const char *value)
{
 if(!value || !*value || strlen(value)>16)return false;
 return strspn(value,"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz")==strlen(value);
}
static esp_err_t nvs_get_blob(int storage,const char *key,void *data,size_t *length)
{
 assert(storage==handle && data==NULL && length && (!strcmp(key,"pair0") || !strcmp(key,"pair1")));
 return explicitly_paired && !strcmp(key,"pair1")?ESP_OK:ESP_ERR_NVS_NOT_FOUND;
}
static esp_err_t nvs_set_blob(int storage,const char *key,const void *data,size_t length)
{
 assert(storage==handle && !strcmp(key,PANEL_IDENTITY_KEY) && length==PANEL_ID_BYTES);
 compact_writes++;
 memcpy(compact_storage,data,length);
 return ESP_OK;
}
static esp_err_t nvs_commit(int storage) { assert(storage==handle);return ESP_OK; }
'''
checks = r'''
static void check(unsigned mode, unsigned wrong_mac, const char *password, const char *options,
                  const char *expected, bool expect_restart)
{
 uint8_t payload[1200];
 memcpy(payload, mac, sizeof(mac));
 payload[0] ^= wrong_mac;
 payload[6] = PANEL_PROFILE_3KU;
 memcpy(payload + 7, sn, sizeof(sn) - 1);
 size_t length = PANEL_BATCH_HEADER;
 if (mode!=3) {
  size_t password_length = strlen(password);
  if (mode) payload[length++] = (uint8_t)password_length;
  memcpy(payload + length, password, password_length);
  length += password_length;
 }
 if (options) {
  memcpy(payload + length, options, strlen(options));
  length += strlen(options);
 }
 request = (factory_frame_view_t){.command = mode==3 ? PANEL_USB_CONFIG_COMMAND :
                                  mode==2 ? PANEL_RUNTIME_CONFIG_V3_COMMAND :
                                  mode ? PANEL_BATCH_V2_COMMAND : PANEL_BATCH_COMMAND,
                                 .length = (uint16_t)length, .payload = payload};
 cJSON *out = cJSON_CreateObject();
 bool restart = false;
 const char *result = batch_request(out, &restart);
 if (strcmp(result, expected)) fprintf(stderr, "expected %s, got %s\n", expected, result);
 assert(!strcmp(result, expected));
 assert(restart == expect_restart && admin == expect_restart);
 if (!strcmp(result, "OK")) {
  assert(!strcmp(cJSON_GetObjectItemCaseSensitive(out, "saved_sn")->valuestring, sn));
  if (mode) {
   unsigned percent = (preferences.feedback.led_brightness * 100U + 127U) / 255U;
   assert(cJSON_GetObjectItemCaseSensitive(out, "led_brightness")->valueint == (int)percent);
   cJSON *inverter = cJSON_GetObjectItemCaseSensitive(out, "inverter");
   assert(cJSON_GetObjectItemCaseSensitive(inverter, "wiring")->valueint == state.config.wiring);
  }
 }
 if (restart) ota_service_admin_end();
 cJSON_Delete(out);
}

static void check_sn_correction(const char *old_sn,const char *new_sn,bool wrong_mac,const char *expected)
{
 uint8_t payload[38];
 memcpy(payload,mac,sizeof(mac));
 payload[0]^=wrong_mac;
 memcpy(payload+6,old_sn,16);
 memcpy(payload+22,new_sn,16);
 request=(factory_frame_view_t){.command=PANEL_USB_SN_CORRECTION_COMMAND,.length=sizeof(payload),.payload=payload};
 cJSON *reply=cJSON_CreateObject();
 bool restart=false;
 const char *result=correct_usb_sn(reply,&restart);
 if(strcmp(result,expected))fprintf(stderr,"expected %s, got %s\n",expected,result);
 assert(!strcmp(result,expected));
 assert(restart==!strcmp(expected,"OK") && admin==restart);
 if(restart){
  assert(!strcmp(cJSON_GetObjectItemCaseSensitive(reply,"previous_sn")->valuestring,old_sn));
  assert(!strcmp(cJSON_GetObjectItemCaseSensitive(reply,"saved_sn")->valuestring,new_sn));
  assert(cJSON_GetObjectItemCaseSensitive(reply,"boot_session")->valueint==(int)boot_session);
  ota_service_admin_end();
 }
 cJSON_Delete(reply);
}

static void test_sn_correction(void)
{
 const char *next="H1DEA0012A00088V";
 strcpy(g_device_sn,sn);
 strcpy((char *)boot_panel_identity+PANEL_ID_SN,sn);
 strcpy((char *)boot_panel_identity+PANEL_ID_HW,"R3");
 memcpy(compact_storage,boot_panel_identity,sizeof(compact_storage));
 check_sn_correction(next,sn,false,"INVALID_SN_CHECKSUM");
 check_sn_correction(sn,"H1DEA0012A00088X",false,"INVALID_SN_CHECKSUM");
 check_sn_correction(sn,next,true,"MAC_MISMATCH");
 check_sn_correction("CS00000000000000",next,false,"OLD_SN_MISMATCH");
 have_compact=false;
 check_sn_correction(sn,next,false,"UNPROVISIONED");
 have_compact=true;
 identity_locked=true;
 check_sn_correction(sn,next,false,"LOCKED");
 identity_locked=false;
 explicitly_paired=true;
 check_sn_correction(sn,next,false,"PAIRING_CONFIGURED");
 explicitly_paired=false;
 binding=CLOUD_BINDING_BOUND;
 check_sn_correction(sn,next,false,"CLOUD_BOUND");
 binding=CLOUD_BINDING_UNKNOWN;
 wifi=true;
 check_sn_correction(sn,next,false,"CLOUD_STATUS_UNKNOWN");
 wifi=false;
 force_busy=true;
 check_sn_correction(sn,next,false,"BUSY");
 force_busy=false;
 assert(compact_writes==0);
 check_sn_correction(sn,next,false,"OK");
 check_sn_correction(sn,next,false,"OK");
 assert(compact_writes==1 && identity_revision==1);
 assert(!strcmp((char *)compact_storage+PANEL_ID_SN,next));
 assert(!strcmp((char *)compact_storage+PANEL_ID_HW,"R3"));
 strcpy(g_device_sn,next);
 check_sn_correction(sn,next,false,"OLD_SN_MISMATCH");
}

int main(void)
{
 test_sn_correction();
 state.config = (panel_config_t){.address=1,.baud=9600,.parity=0,.profile_override=PANEL_PROFILE_UNKNOWN};
 preferences.feedback.led_brightness = 128;
 check(false, 0, "wrong", NULL, "AUTH_FAILED", false);
 check(false, 1, credential, NULL, "MAC_MISMATCH", false);
 check(true, 0, "wrong", "{}", "AUTH_FAILED", false);
 check(true, 1, credential, "{}", "MAC_MISMATCH", false);
 check(true, 0, credential, "{}tail", "INVALID_ARGUMENT", false);
 check(true, 0, credential, "{\"restart\":1}", "INVALID_ARGUMENT", false);
 check(true, 0, credential, "{\"led_brightness\":5,\"led_brightness\":6}", "INVALID_ARGUMENT", false);
 check(true, 0, credential, "{\"led_brightness\":8.5}", "INVALID_ARGUMENT", false);
 check(true, 0, credential, "{\"baud\":1234}", "INVALID_ARGUMENT", false);
 check(true, 0, credential, "{\"firmware\":\"other\"}", "FIRMWARE_MISMATCH", false);
 check(true, 0, credential, "{\"firmware\":\"0.5.10-modbus-full\\u0000x\"}", "INVALID_ARGUMENT", false);
 check(true, 0, credential, "{\"hw_system\":\"R2\"}", "PRODUCTION_TIME_REQUIRED", false);
 force_busy = true;
 check(true, 0, credential, "{}", "BUSY", false);
 force_busy = false;
 assert(!legacy_count && !config_count && !provision_count && !prefs_count);

 if (CONFIG_DIRECT_IDENTITY_PRODUCTION) {
  check(false, 0, credential, NULL, "UNPROVISIONED", false);
  assert(!legacy_count && !config_count);
 } else {
  check(false, 0, credential, NULL, "OK", false);
  assert(!strcmp(legacy_sn, sn) && legacy_count == 1 && config_count == 1);
 }
 assert(!provision_count && !prefs_count && preferences.feedback.led_brightness == 128);
 const unsigned legacy_writes = legacy_count, config_writes = config_count;

 strcpy(legacy_sn, "CS00000000000000");
 check(true, 0, credential, "{}", "SN_ALREADY_ASSIGNED", false);
 assert(!provision_count && legacy_count == legacy_writes && config_count == config_writes);
 legacy_sn[0] = '\0';
 const char *production = "{\"restart\":true,\"firmware\":\"0.5.10-modbus-full\","
     "\"production_time\":\"2026-12-04T04:00:00Z\",\"hardware_number\":\"MB-000007\","
     "\"hw_controller\":\"R3\",\"address\":17,\"baud\":19200,\"parity\":2,\"wiring\":1,"
     "\"led_brightness\":50,\"display_brightness\":86}\r\n";
 fail_prefs = true;
 check(true, 0, credential, production, "PREFERENCES_FAILED_AFTER_SN", false);
 assert(!legacy_sn[0] && legacy_count == legacy_writes && config_count == config_writes + 1);
 assert(!prefs_count && !refresh_count);
 /* Early panels could have a stale admin override even with a matching record. */
 strcpy(legacy_sn, "CS00000000000000");
 fail_prefs = false;
 check(true, 0, credential, production, "OK", true);
 assert(!strcmp(identity.sn, sn) && !strcmp(identity.controller_sn, "MB-000007"));
 assert(!strcmp(legacy_sn, sn));
 assert(!strcmp(identity.hw_controller, "R3") && !strcmp(identity.production_time, "2026-12-04T04:00:00Z"));
 assert(provision_count == 2 && config_count == config_writes + 1 && legacy_count == legacy_writes + 1);
 assert(prefs_count == 1);
 assert(state.config.address == 17 && state.config.baud == 19200 && state.config.parity == 2);
 assert(state.config.wiring == PANEL_WIRING_HARDWARE && brightness == 128 && refresh_count == 1);
 assert(preferences.display.brightness == 86);
 check(true, 0, credential, "{\"led_brightness\":0}", "OK", false);
 assert(!brightness && preferences.display.brightness == 86);
 strcpy(identity.sn, "CS00000000000000");
 check(true, 0, credential, "{\"led_brightness\":75}", "SN_ALREADY_ASSIGNED", false);
 assert(!brightness && preferences.display.brightness == 86);
 strcpy(identity.sn, sn);
 identity.locked = true;
 check(true, 0, credential, "{\"hw_controller\":\"R4\"}", "LOCKED", false);
 assert(!strcmp(identity.hw_controller, "R3"));
 check(2, 0, credential, "{\"work_order\":\"NO\"}", "INVALID_ARGUMENT", false);
 check(2, 0, credential, "{\"hw_controller\":\"R3\"}", "OK", false);
 check(2, 0, "wrong", "{}", "AUTH_FAILED", false);
 unsigned previous_auth = auth_count;
 check(3, 1, NULL, "{}", "MAC_MISMATCH", false);
 check(3, 0, NULL, NULL, "INVALID_ARGUMENT", false);
 check(3, 0, NULL, "{\"work_order\":\"NO\"}", "INVALID_ARGUMENT", false);
 force_busy=true;
 const char *network="{\"mqtt_host\":\"broker.example.com\",\"mqtt_port\":8883}";
 check(3, 0, NULL, network, "ADMIN_BUSY", false);
 weather_busy=true;
 check(3, 0, NULL, network, "WEATHER_BUSY", false);
 weather_busy=false;
 status_unavailable=true;
 check(3, 0, NULL, network, "ADMIN_NOT_READY", false);
 status_unavailable=false;
 upgrading=true;
 check(3, 0, NULL, network, "OTA_BUSY", false);
 upgrading=false;
 force_busy=false;
 state.scanning=true;
 check(3, 0, NULL, network, "BUS_BUSY", false);
 state.scanning=false;
 state.command_busy=true;
 check(3, 0, NULL, network, "BUS_BUSY", false);
 state.command_busy=false;
 check(3, 0, NULL, "{\"mqtt_host\":\"bad host\"}", "INVALID_ARGUMENT", false);
 assert(!server_writes);
 strcpy(servers.weather_city_url,"https://example.com/city");
 short_busy=3;
 check(3, 0, NULL, network, "OK", true);
 assert(server_writes==1 && !strcmp(servers.mqtt_host,"broker.example.com") && servers.mqtt_port==8883);
 assert(!strcmp(servers.weather_city_url,"https://example.com/city"));
 check(3, 0, NULL, "{\"led_brightness\":60,\"restart\":true}", "OK", true);
 check(3, 0, NULL, "{\"display_timeout\":5}", "OK", false);
 assert(preferences.display.timeout_index==5 && preferences.blank && preferences.display.brightness==86);
 check(3, 0, NULL, "{\"display_timeout\":6}", "INVALID_ARGUMENT", false);
 assert(preferences.display.timeout_index==5);
 check(3, 0, NULL, "{\"display_timeout\":0}", "OK", false);
 assert(preferences.display.timeout_index==0 && !preferences.blank && preferences.display.brightness==86);
 assert(auth_count==previous_auth);
 printf("PASS USB factory (production=%d): legacy authentication, direct USB settings, MAC check, readback and retry\n",
        CONFIG_DIRECT_IDENTITY_PRODUCTION);
}
'''

path = root / 'tmp/factory_batch_v2_test.c'
path.parent.mkdir(exist_ok=True)
server_source = (root / 'full/panel_servers.c').read_text(encoding='utf-8')
validation = server_source[server_source.index('static bool alphanumeric'):server_source.index('bool panel_servers_read')]
path.write_text(stubs + '\n' + constants + '\n' + storage_correction + usb_correction + inspect +
                validation + '\n#define ESP_PLATFORM 1\n' + batch + checks, encoding='utf-8')
for production in (0, 1):
    exe = path.with_name(f'factory_batch_v2_test_{production}.exe')
    subprocess.run([sys.argv[1], '-std=c11', '-Wall', '-Wextra', '-Werror',
                    f'-DCONFIG_DIRECT_IDENTITY_PRODUCTION={production}', '-DPANEL_FULL_DIRECT=1',
                    '-I'+str(root/'main'), '-I'+str(root/'full'), '-I'+str(factory), '-I'+str(sdk_json),
                    '-I'+str(factory.parent/'direct'), '-I'+str(factory.parent/'onboarding'),
                    str(path), str(root/'main/panel_model.c'), str(root/'main/panel_catalog.c'),
                    str(factory/'factory_record.c'), str(factory.parent/'direct/direct_protocol.c'),
                    str(sdk_json/'cJSON.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
