#include <stdlib.h>
#include "panel_usb_service.h"
#include "panel_weather.h"
#include "factory_wire.h"
#include "factory_identity.h"
#include "factory_json.h"
#include "panel_pairing.h"
#include "panel_bus.h"
#include "panel_catalog.h"
#include "panel_control.h"
#include "panel_preferences.h"
#include "panel_indicators_hw.h"
#include "full_ui_bridge.h"
#include "direct_link.h"
#include "ota_service.h"
#include "cloud_binding.h"
#include "nvs_storage.h"
#include "config.h"
#include "mqtt_handler.h"
#include "cmd_handler.h"
#include "esp_heap_caps.h"
#include "firmware_identity.h"
#include "ota_image_identity.h"
#include "admin_sn_command.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_app_desc.h"
#include "esp_flash.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "mbedtls/platform_util.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
static atomic_bool usb_started;
static atomic_uint usb_tick;
static atomic_uint last_factory_ms;
bool panel_usb_service_recent(void){
 uint32_t last=atomic_load(&last_factory_ms);
 uint32_t now=(uint32_t)(esp_timer_get_time()/1000);
 return atomic_load(&usb_started) && ((last && now-last<30000U) ||
        (!last && now<90000U && usb_serial_jtag_is_connected()));
}
static uint32_t boot_session;
static factory_parser_t *parser;
/* Requests borrow the parser bytes. Process them synchronously before encoding
 * the reply into the same buffer, avoiding a second resident 4KB payload. */
static factory_frame_view_t request;
static admin_sn_input_t admin_input;
#define PANEL_BATCH_COMMAND 21U
#define PANEL_BATCH_V2_COMMAND 22U
#define PANEL_RUNTIME_CONFIG_V3_COMMAND 23U
#define PANEL_USB_CONFIG_COMMAND 24U
#define PANEL_USB_SN_CORRECTION_COMMAND 25U
#define PANEL_BATCH_HEADER 23U /* MAC (6), profile (1), SN (16) */
#define PANEL_BATCH_PASSWORD_MAX 64U
#define PANEL_BATCH_OPTIONS_MAX 1024U
#ifdef ESP_PLATFORM
#include "panel_servers.h"
#endif
extern bool admin_sn_password_valid(const char *);
static void factory_print_dsp_observation(void)
{
 direct_config_observation_t observed;
 bool have=direct_config_observed_snapshot_wire(&observed);
 if(!have)printf("[DSP_OBSERVED] available=0 source=25\n");
 else{
  printf("[DSP_OBSERVED] available=1 source=25 seq=%lu received_ms=%llu age_ms=%llu\n",
   (unsigned long)observed.sequence,(unsigned long long)observed.received_ms,(unsigned long long)observed.age_ms);
  for(unsigned i=0;i<DIRECT_DSP_CONFIG_COUNT;i++)if(observed.valid[i])
   printf("[DSP_OBSERVED_PARAM] index=%u wire_raw=%u\n",i,observed.values[i]);
 }
 direct_dsp_status_t status;uint32_t received_ms;
 if(direct_dsp_get_status_sample(&status,&received_ms))
  printf("[DSP_STATUS_RAW] received_ms=%lu fault=0x%08lX status0=0x%04X status1=0x%04X status2=0x%04X mode=%u\n",
   (unsigned long)received_ms,(unsigned long)status.fault,status.inverter_status[0],
   status.inverter_status[1],status.inverter_status[2],status.mode);
}

/* Original serial-tool commands are retained only to reject the private
 * protocol explicitly. They must never reserve OTA ownership or touch a store. */
static bool factory_private_command(admin_sn_result_t result){
 if(result==ADMIN_SN_DSP_VALID){
  memset(admin_input.dsp_bundle,0,sizeof(admin_input.dsp_bundle));
  printf("[SET_DSP] PROTOCOL_UNSUPPORTED; private DSP bundles are unavailable on CS-MB-PANEL\n");
 }else if(result==ADMIN_SN_DSP_STATUS){
  printf("[DSP_PARAMS] ready=0 durable=0 result=PROTOCOL_UNSUPPORTED sn=%s\n",g_device_sn);
 }else if(result==ADMIN_SN_DSP_BOOT || result==ADMIN_SN_DSP_RUN || result==ADMIN_SN_DSP_REBOOT){
  printf("[DSP_CONTROL] PROTOCOL_UNSUPPORTED; no Boot/control request sent\n");
 }else return false;
 return true;
}
static void serial_result(admin_sn_result_t result,const char *sn){
 if(result==ADMIN_SN_NONE)return;
 flockfile(stdout);
 if(factory_private_command(result)){fflush(stdout);funlockfile(stdout);return;}
 if(result==ADMIN_SN_STATUS){
  RunParamDef dsp={0};uint32_t tick=0;bool online=direct_dsp_get_measurement(&dsp,&tick);
  printf("[STATUS] firmware=%s sn=%s mqtt=%s dsp=%s heap=%lu reset=%d\n",FIRMWARE_VERSION,g_device_sn,mqtt_is_connected()?"CONNECTED":"DISCONNECTED",online?"ONLINE":"NO_FRESH_DATA",(unsigned long)esp_get_free_heap_size(),(int)esp_reset_reason());
  printf("[MEMORY] minimum_heap=%lu largest_block=%lu\n",(unsigned long)esp_get_minimum_free_heap_size(),
   (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  cmd_handler_stats_t commands;cmd_handler_get_stats(&commands);
  printf("[CMD] queued=%u queue_full=%lu retained_rejected=%lu expired=%lu cache_full=%lu control_static_bytes=%u\n",
   commands.queue_depth,(unsigned long)commands.queue_full,(unsigned long)commands.retained_rejected,
   (unsigned long)commands.expired,(unsigned long)commands.cache_full,commands.static_bytes);
  direct_dsp_diagnostics_t link={0};
  if(direct_dsp_get_diagnostics(&link)){
   uint32_t now=(uint32_t)(esp_timer_get_time()/1000);
   printf("[DSP] task=%s quiet=%u stack_min_free=%lu bytes\n",link.task_running?"RUNNING":"STOPPED",
    link.quiet,(unsigned long)link.stack_min_free_bytes);
   printf("[DSP_IO] tx=%lu rx_bytes=%lu frames=%lu tx_err=%lu rx_err=%lu\n",(unsigned long)link.tx_frames,
    (unsigned long)link.rx.rx_bytes,(unsigned long)link.rx.frames,(unsigned long)link.tx_errors,(unsigned long)link.rx_errors);
   printf("[DSP_TX_HEALTH] age_ms=%lu max_gap_ms=%lu gaps_over_500=%lu lock_misses=%lu hold=0x%02X\n",
    (unsigned long)(link.last_tx_ms?now-link.last_tx_ms:UINT32_MAX),(unsigned long)link.max_tx_gap_ms,
    (unsigned long)link.tx_gap_over_500_ms,(unsigned long)link.poll_lock_misses,link.poll_hold_reason);
   printf("[DSP_FRAMES] 03=%lu 04=%lu 25=%lu age04_ms=%lu\n",(unsigned long)link.cmd03,
    (unsigned long)link.cmd04,(unsigned long)link.cmd25,(unsigned long)(link.last_measurement_ms?now-link.last_measurement_ms:UINT32_MAX));
   printf("[DSP_ERRORS] crc=%lu len=%lu timeout=%lu rejected=%lu unknown=%lu\n",(unsigned long)link.rx.crc_errors,
    (unsigned long)link.rx.length_errors,(unsigned long)link.rx.timeouts,(unsigned long)link.rejected_frames,(unsigned long)link.unhandled_frames);
   printf("[DSP_LAST] sync=%lu last_cmd=0x%02X last_len=%u usb_stack_min_free=%lu bytes\n",
    (unsigned long)link.sync_requests,link.last_command,link.last_length,(unsigned long)uxTaskGetStackHighWaterMark(NULL));
   printf("[DSP_UART] fifo_overflow=%lu buffer_full=%lu frame_error=%lu\n",
     (unsigned long)link.uart_fifo_overflows,(unsigned long)link.uart_buffer_full,(unsigned long)link.uart_frame_errors);
   printf("[DSP_UART] parity_error=%lu break=%lu queue_full_seen=%lu\n",
     (unsigned long)link.uart_parity_errors,(unsigned long)link.uart_breaks,(unsigned long)link.uart_queue_full_observations);
   printf("[DSP_SYNC] ready=%u durable=%u pending=%u replies=%lu\n",link.sync_params_ready,
     link.sync_params_durable,link.sync_pending_mask,(unsigned long)link.sync_replies);
  }
  factory_print_dsp_observation();
  if(online){
   printf("[DSP_DATA] grid_V=%u output_V=%u output_W=%d\n",dsp.GridVolt,dsp.ACOutputVolt,(int16_t)dsp.OutputWatt);
   printf("[DSP_BAT] battery_dV=%u charge_dA=%u discharge_dA=%u\n",dsp.BatVolt,dsp.BatChgCurr,dsp.BatDischgCurr);
   printf("[DSP_PV] pv_W=%u temp_dC=%d\n",dsp.Ppv,(int16_t)dsp.InvertTemp);
  }
 }else if(result==ADMIN_SN_PIN_VALID){
  factory_result_t r=FACTORY_BUSY;
  if(ota_service_admin_begin()){
   r=strcmp(sn,g_device_sn)?FACTORY_INVALID_ARGUMENT:factory_identity_set_pairing(sn,admin_input.pin,!CONFIG_DIRECT_IDENTITY_PRODUCTION);
   ota_service_admin_end();
  }
  printf("[SET_PIN] %s\n",factory_result_name(r));
 }else if(result!=ADMIN_SN_VALID)printf("[SET_SN] ERROR %s\n",result==ADMIN_SN_AUTH_FAILED?"AUTH_FAILED":"INVALID_ARGUMENT");
 else if(!ota_service_admin_begin())printf("[SET_SN] ERROR OTA_BUSY_OR_STARTING\n");
 else{
  factory_result_t r=factory_identity_set_admin_sn(sn,!CONFIG_DIRECT_IDENTITY_PRODUCTION);
  ota_service_admin_end();
  if(r==FACTORY_OK)printf("[SET_SN] OK saved_sn=%s REBOOT_REQUIRED; current_sn=%s\n",sn,g_device_sn);
  else printf("[SET_SN] ERROR %s\n",factory_result_name(r));
 }
 fflush(stdout);funlockfile(stdout);
}
static panel_profile_t live_inverter_profile(const panel_snapshot_t *snapshot)
{
 return panel_online(snapshot) && panel_fresh(snapshot,0x38) && panel_fresh(snapshot,0x39)
     ? (panel_profile_t)snapshot->auto_profile : PANEL_PROFILE_UNKNOWN;
}

static void inspect_inverter(cJSON *obj){
 panel_snapshot_t snapshot;
 if(!panel_bus_snapshot(&snapshot))return;
 cJSON *data=cJSON_AddObjectToObject(obj,"inverter");
 if(!data)return;
 cJSON_AddBoolToObject(data,"online",panel_online(&snapshot));
 cJSON_AddBoolToObject(data,"automatic",snapshot.config.profile_override==PANEL_PROFILE_UNKNOWN);
 cJSON_AddStringToObject(data,"active_model",panel_profile_name(panel_effective_profile(&snapshot)));
 cJSON_AddStringToObject(data,"candidate",panel_profile_name(snapshot.detected_profile));
 cJSON_AddNumberToObject(data,"configured_profile",snapshot.config.profile_override);
 cJSON_AddNumberToObject(data,"live_profile",live_inverter_profile(&snapshot));
 cJSON_AddNumberToObject(data,"address",snapshot.config.address);
 cJSON_AddNumberToObject(data,"baud",snapshot.config.baud);
 cJSON_AddNumberToObject(data,"parity",snapshot.config.parity);
 cJSON_AddNumberToObject(data,"wiring",snapshot.config.wiring);
 cJSON_AddNumberToObject(data,"polls",snapshot.polls);
 cJSON_AddNumberToObject(data,"read_errors",snapshot.errors);
 cJSON_AddNumberToObject(data,"crc",snapshot.uart_diagnostics.crc);
 cJSON_AddNumberToObject(data,"nak",snapshot.uart_diagnostics.nak);
 cJSON_AddNumberToObject(data,"no_rx",snapshot.uart_diagnostics.no_rx);
 uint16_t raw;
 if(panel_fresh(&snapshot,0x38) && panel_value(&snapshot,0x38,&raw))cJSON_AddNumberToObject(data,"id38",raw);
 if(panel_fresh(&snapshot,0x39) && panel_value(&snapshot,0x39,&raw))cJSON_AddNumberToObject(data,"id39",raw);
}
static void inspect_preferences(cJSON *obj){
 panel_preferences_t preferences;
 if(panel_preferences_get(&preferences)){
  cJSON_AddNumberToObject(obj,"led_brightness",(preferences.feedback.led_brightness*100U+127U)/255U);
  cJSON_AddNumberToObject(obj,"display_brightness",preferences.display.brightness);
  cJSON_AddNumberToObject(obj,"display_timeout",preferences.blank?preferences.display.timeout_index:0);
 }
}

static void inspect(cJSON *obj){
 uint8_t mac[6]={0};esp_read_mac(mac,ESP_MAC_WIFI_STA);char text[18];snprintf(text,sizeof(text),"%02X:%02X:%02X:%02X:%02X:%02X",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
 cJSON_AddStringToObject(obj,"mac",text);cJSON_AddStringToObject(obj,"firmware",esp_app_get_description()->version);
 cJSON_AddStringToObject(obj,"model","CS-MB-PANEL");inspect_inverter(obj);
 uint32_t flash_size=0;esp_err_t err=esp_flash_get_size(NULL,&flash_size);cJSON_AddNumberToObject(obj,"flash_bytes",err==ESP_OK?flash_size:0);
 cJSON_AddNumberToObject(obj,"heap",esp_get_free_heap_size());cJSON_AddNumberToObject(obj,"reset_reason",esp_reset_reason());
 cJSON_AddBoolToObject(obj,"factory_write_enabled",false);
 cJSON_AddBoolToObject(obj,"panel_batch_v1",true);
 cJSON_AddBoolToObject(obj,"panel_batch_v2",true);
 cJSON_AddBoolToObject(obj,"panel_runtime_config_v3",true);
 cJSON_AddBoolToObject(obj,"panel_usb_config_v1",true);
 cJSON_AddBoolToObject(obj,"panel_usb_sn_correction_v1",true);
#ifdef ESP_PLATFORM
 panel_servers_t servers;
 if(panel_servers_read(&servers)){
  cJSON_AddBoolToObject(obj,"panel_server_config_v1",true);
  cJSON *settings=cJSON_AddObjectToObject(obj,"server_settings");
  if(settings){
   cJSON_AddStringToObject(settings,"mqtt_host",servers.mqtt_host);
   cJSON_AddNumberToObject(settings,"mqtt_port",servers.mqtt_port);
   cJSON_AddStringToObject(settings,"weather_forecast_url",servers.weather_forecast_url);
   cJSON_AddStringToObject(settings,"weather_city_url",servers.weather_city_url);
   cJSON_AddStringToObject(settings,"weather_location_url",servers.weather_location_url);
   cJSON_AddStringToObject(settings,"ota_origin",servers.ota_origin);
  }
 }
#endif
 inspect_preferences(obj);
 cJSON_AddNumberToObject(obj,"boot_session",boot_session);
 cJSON_AddBoolToObject(obj,"diagnostics_enabled",false);
 cJSON_AddNumberToObject(obj,"factory_api",3);
 cJSON_AddNumberToObject(obj,"identity_schema",FACTORY_RECORD_SCHEMA);
 cJSON_AddBoolToObject(obj,"provisioning_identity_v2",true);
 cJSON_AddStringToObject(obj,"chip","esp32c3");
 cJSON_AddNumberToObject(obj,"runtime_generation",factory_identity_runtime_generation());
 cJSON_AddBoolToObject(obj,"pairing_identity_v1",true);
 char pin[7]={0};cJSON_AddBoolToObject(obj,"pairing_ready",panel_pairing_pin(g_device_sn,pin));memset(pin,0,sizeof(pin));
 cJSON_AddStringToObject(obj,"runtime_sn",g_device_sn);
 cJSON_AddBoolToObject(obj,"production_build",CONFIG_DIRECT_IDENTITY_PRODUCTION);
 cJSON_AddStringToObject(obj,"firmware_profile",direct_ota_profile_name(direct_firmware_metadata()[6]));
 char app_hash[65];const uint8_t *hash=esp_app_get_description()->app_elf_sha256;for(unsigned i=0;i<32;i++)snprintf(app_hash+2*i,3,"%02x",hash[i]);
 cJSON_AddStringToObject(obj,"elf_sha256",app_hash);
 factory_record_t r;factory_result_t res=factory_identity_read(&r);
 factory_panel_identity_t panel={0};
 factory_result_t panel_status=factory_identity_panel_read(&panel,true);
 cJSON_AddStringToObject(obj,"identity_status",factory_result_name(panel.compact?panel_status:res));
 bool pending=res==FACTORY_OK && (strcmp(r.sn,g_device_sn) || r.generation!=factory_identity_runtime_generation());
 char saved_sn[17]={0};
 if(panel_status==FACTORY_OK && panel.compact){
  pending=panel.pending_reboot || strcmp(panel.sn,g_device_sn);
  cJSON_AddStringToObject(obj,"saved_sn",panel.sn);
  cJSON_AddBoolToObject(obj,"identity_locked",panel.locked);
 }else if(factory_identity_admin_sn(saved_sn,sizeof(saved_sn))){
  if(strcmp(saved_sn,g_device_sn))pending=true;
  cJSON_AddStringToObject(obj,"saved_sn",saved_sn);
 }else if(res==FACTORY_OK)cJSON_AddStringToObject(obj,"saved_sn",r.sn);
 if(panel_status==FACTORY_OK && panel.hardware[0] && strcmp(panel.hardware,"UNSET"))
  cJSON_AddStringToObject(obj,"hardware_code",panel.hardware);
 cJSON_AddBoolToObject(obj,"identity_pending_reboot",pending);
 if(res==FACTORY_OK){cJSON *id=cJSON_AddObjectToObject(obj,"identity");if(!factory_record_json(id,&r))cJSON_DeleteItemFromObject(obj,"identity");}
}
static void diagnostics(cJSON *obj){
 RunParamDef dsp={0};uint32_t received=0,age=0;direct_bms_measurement_t bms={0};
 bool dsp_ok=direct_dsp_get_measurement(&dsp,&received);
 bool bms_ok=direct_bms_get_snapshot(&bms,&age)&&age<5000;
 cJSON_AddBoolToObject(obj,"dsp_online",dsp_ok);cJSON_AddBoolToObject(obj,"bms_online",bms_ok);
 if(dsp_ok){cJSON *m=cJSON_AddObjectToObject(obj,"measurements");cJSON_AddNumberToObject(m,"battery_v",dsp.BatVolt/10.0);cJSON_AddNumberToObject(m,"output_v",dsp.ACOutputVolt);cJSON_AddNumberToObject(m,"grid_v",dsp.GridVolt);cJSON_AddNumberToObject(m,"output_w",dsp.OutputWatt);cJSON_AddNumberToObject(m,"inverter_c",dsp.InvertTemp/10.0);cJSON_AddNumberToObject(m,"received_ms",received);}
 if(bms_ok){cJSON *b=cJSON_AddObjectToObject(obj,"bms");cJSON_AddNumberToObject(b,"voltage_v",bms.voltage_10mv/100.0);cJSON_AddNumberToObject(b,"current_a",bms.current_10ma/100.0);cJSON_AddNumberToObject(b,"soc",bms.soc_percent/(double)(bms.percent_divisor?bms.percent_divisor:1U));cJSON_AddNumberToObject(b,"age_ms",age);}
 cJSON_AddStringToObject(obj,"calibration_write","UNSUPPORTED_NO_CONFIRMED_TARGET_PROTOCOL");
}
/* Factory-only port. The normal USB interface is owned by the RTU bridge. */
static bool reply_json(const char *payload){
 size_t length=strlen(payload);
 if(length>FACTORY_PAYLOAD_MAX){
  payload="{\"result\":\"RESPONSE_TOO_LARGE\"}";
  length=strlen(payload);
 }
 factory_frame_view_t reply={.command=request.command|0x80,.id=request.id,
    .length=(uint16_t)length,.payload=(const uint8_t*)payload};
 uint8_t *buffer=parser->bytes;
 size_t capacity=sizeof(parser->bytes);
 size_t bytes=factory_frame_view_encode(&reply,buffer,capacity);
 if(!bytes){
  static const uint8_t fallback[]="{\"result\":\"RESPONSE_TOO_LARGE\"}";
  reply.payload=fallback;reply.length=sizeof(fallback)-1U;
  bytes=factory_frame_view_encode(&reply,buffer,capacity);
 }
 flockfile(stdout);
 size_t sent=0;
 while(sent<bytes){
  size_t chunk=bytes-sent;
  if(chunk>512U)chunk=512U;
  int n=usb_serial_jtag_write_bytes(buffer+sent,chunk,pdMS_TO_TICKS(500));
  if(n<=0)break;
  sent+=(size_t)n;
 }
 funlockfile(stdout);
 return bytes!=0 && sent==bytes;
}

static bool correction_sn_format(const char *sn)
{
 for(unsigned i=0;i<16;i++)if(!((sn[i]>='A' && sn[i]<='Z') || (sn[i]>='0' && sn[i]<='9')))return false;
 return true;
}

static const char *correct_usb_sn(cJSON *obj,bool *restart)
{
 if(request.length!=38U)return "INVALID_ARGUMENT";
 const uint8_t *payload=request.payload;
 uint8_t mac[6];
 if(esp_read_mac(mac,ESP_MAC_WIFI_STA)!=ESP_OK || memcmp(payload,mac,sizeof(mac)))return "MAC_MISMATCH";
 char old_sn[17]={0},new_sn[17]={0};
 memcpy(old_sn,payload+6,16);
 memcpy(new_sn,payload+22,16);
 if(!correction_sn_format(old_sn) || !correction_sn_format(new_sn) || !strcmp(old_sn,new_sn))return "INVALID_ARGUMENT";
 static const char alphabet[]="0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
 if(new_sn[15]!=alphabet[(direct_crc16((const uint8_t *)new_sn,15)&0xffU)%36U])return "INVALID_SN_CHECKSUM";
 if(strcmp(g_device_sn,old_sn))return "OLD_SN_MISMATCH";
 if(!ota_service_admin_begin())return "BUSY";
 const cloud_binding_state_t cloud=cloud_binding_get();
 if(cloud==CLOUD_BINDING_BOUND){ota_service_admin_end();return "CLOUD_BOUND";}
 if(cloud==CLOUD_BINDING_UNKNOWN && (storage_has_wifi_config() || WIFI_DEFAULT_SSID[0] || mqtt_is_connected())){
  ota_service_admin_end();return "CLOUD_STATUS_UNKNOWN";
 }
 char mac_text[18];
 snprintf(mac_text,sizeof(mac_text),"%02X:%02X:%02X:%02X:%02X:%02X",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
 if(!cJSON_AddStringToObject(obj,"mac",mac_text) || !cJSON_AddStringToObject(obj,"previous_sn",old_sn) ||
    !cJSON_AddNumberToObject(obj,"boot_session",boot_session)){
  ota_service_admin_end();return "BUSY";
 }
 bool pairing_exists=false;
 factory_result_t result=factory_identity_panel_correct_sn(mac,old_sn,new_sn,&pairing_exists);
 if(result!=FACTORY_OK){ota_service_admin_end();return pairing_exists?"PAIRING_CONFIGURED":factory_result_name(result);}
 if(!cJSON_AddStringToObject(obj,"saved_sn",new_sn)){ota_service_admin_end();return "BUSY";}
 *restart=true;
 return "OK";
}

static const char *batch_write_config(panel_snapshot_t *snapshot,panel_config_t config)
{
 const panel_config_t old=snapshot->config;
 if(config.profile_override==old.profile_override && config.address==old.address &&
    config.baud==old.baud && config.parity==old.parity && config.wiring==old.wiring)return NULL;
 panel_command_t command={.type=PANEL_CMD_CONFIG,.config=config};
 uint32_t sequence;
 if(!panel_bus_submit_in_context(&command,snapshot->context_generation,&sequence))return "PROFILE_BUSY_AFTER_SN";
 int64_t deadline=esp_timer_get_time()+1500000;
 do {
  vTaskDelay(pdMS_TO_TICKS(20));
  if(!panel_bus_snapshot(snapshot))continue;
  const panel_result_t *result=panel_result_find(snapshot,sequence);
  if(!result)continue;
  const panel_config_t saved=snapshot->config;
  if(result->state!=PANEL_WRITE_IDLE || saved.profile_override!=config.profile_override ||
     saved.address!=config.address || saved.baud!=config.baud || saved.parity!=config.parity ||
     saved.wiring!=config.wiring)return "PROFILE_REJECTED_AFTER_SN";
  return NULL;
 }while(esp_timer_get_time()<deadline);
 return "PROFILE_UNCERTAIN_AFTER_SN";
}

typedef struct {const char *name;size_t offset,size;} batch_identity_field_t;
#define BATCH_ID_FIELD(name,field) {name,offsetof(factory_record_t,field),sizeof(((factory_record_t *)0)->field)}
static const batch_identity_field_t batch_identity_fields[]={
 BATCH_ID_FIELD("hw_system",hw_system),BATCH_ID_FIELD("hw_controller",hw_controller),
 BATCH_ID_FIELD("hw_dsp",hw_dsp),BATCH_ID_FIELD("hw_bms",hw_bms),BATCH_ID_FIELD("batch",batch),
 BATCH_ID_FIELD("production_time",production_time),BATCH_ID_FIELD("hardware_number",controller_sn),
 BATCH_ID_FIELD("work_order",work_order),BATCH_ID_FIELD("station_id",station_id),
};
#undef BATCH_ID_FIELD

typedef struct {
 panel_config_t config;
 panel_preferences_t preferences;
 unsigned preference_mask;
 factory_record_t identity;
 const char *hardware_code;
#ifdef ESP_PLATFORM
 panel_servers_t servers;
 bool write_servers;
#endif
 bool write_identity;
 bool restart;
} batch_options_t;

static bool batch_number(const cJSON *item,unsigned low,unsigned high,unsigned *value)
{
 if(!cJSON_IsNumber(item) || !(item->valuedouble>=low && item->valuedouble<=high))return false;
 *value=(unsigned)item->valuedouble;
 return item->valuedouble==*value;
}

static const char *batch_prepare_options(const cJSON *options,const uint8_t mac[6],const char *sn,
                                         bool compact,batch_options_t *prepared)
{
 factory_record_t old={0};
 if(!compact){
  factory_result_t read=factory_identity_read(&old);
  if(read!=FACTORY_OK && read!=FACTORY_UNPROVISIONED)return factory_result_name(read);
  char legacy_sn[17];
  if((read==FACTORY_OK && strcmp(old.sn,sn)) ||
     (read==FACTORY_UNPROVISIONED && factory_identity_admin_sn(legacy_sn,sizeof(legacy_sn)) && strcmp(legacy_sn,sn)))
   return "SN_ALREADY_ASSIGNED";
  if(read==FACTORY_OK){
   prepared->identity=old;
   /* Locked, identical records have an idempotent provisioning path. */
   prepared->identity.locked=false;
  }else{
   memcpy(prepared->identity.mac,mac,sizeof(prepared->identity.mac));
   strcpy(prepared->identity.product,FACTORY_PANEL_MODEL);
   strcpy(prepared->identity.model,FACTORY_PANEL_MODEL);
   strcpy(prepared->identity.hw_system,"UNSET");
   strcpy(prepared->identity.hw_controller,"UNSET");
   strcpy(prepared->identity.batch,"UNSET");
  }
  strcpy(prepared->identity.sn,sn);
 }
 for(const cJSON *item=options->child;item;item=item->next){
  const char *key=item->string;
  if(cJSON_GetObjectItemCaseSensitive(options,key)!=item)return "INVALID_ARGUMENT";
  unsigned value;
  if(!strcmp(key,"firmware")){
   if(!cJSON_IsString(item) || !item->valuestring[0])return "INVALID_ARGUMENT";
   if(strcmp(item->valuestring,esp_app_get_description()->version))return "FIRMWARE_MISMATCH";
  }else if(!strcmp(key,"restart")){
   if(!cJSON_IsBool(item))return "INVALID_ARGUMENT";
   prepared->restart=cJSON_IsTrue(item);
  }else if(!strcmp(key,"led_brightness")){
   if(!batch_number(item,0,100,&value))return "INVALID_ARGUMENT";
   prepared->preferences.feedback.led_brightness=(uint8_t)((value*255U+50U)/100U);
   prepared->preference_mask|=PANEL_PREF_LED_BRIGHTNESS;
  }else if(!strcmp(key,"display_brightness")){
   if(!batch_number(item,10,100,&value))return "INVALID_ARGUMENT";
   prepared->preferences.display.brightness=(uint8_t)value;
   prepared->preference_mask|=PANEL_PREF_BRIGHTNESS;
  }else if(!strcmp(key,"display_timeout")){
   if(!batch_number(item,0,PANEL_DISPLAY_TIMEOUT_COUNT-1,&value))return "INVALID_ARGUMENT";
   prepared->preferences.display.timeout_index=(uint8_t)value;
   prepared->preference_mask|=PANEL_PREF_TIMEOUT;
  }else if(!strcmp(key,"address")){
   if(!batch_number(item,1,247,&value))return "INVALID_ARGUMENT";
   prepared->config.address=(uint8_t)value;
  }else if(!strcmp(key,"baud")){
   if(!batch_number(item,1200,115200,&value))return "INVALID_ARGUMENT";
   prepared->config.baud=value;
  }else if(!strcmp(key,"parity")){
   if(!batch_number(item,0,2,&value))return "INVALID_ARGUMENT";
   prepared->config.parity=(uint8_t)value;
  }else if(!strcmp(key,"wiring")){
   if(!batch_number(item,0,2,&value))return "INVALID_ARGUMENT";
   prepared->config.wiring=PANEL_WIRING_HARDWARE;
  }else if(compact){
#ifdef ESP_PLATFORM
   if(!strcmp(key,"mqtt_port") || !strcmp(key,"mqtt_host") || !strcmp(key,"weather_forecast_url") ||
      !strcmp(key,"weather_city_url") || !strcmp(key,"weather_location_url") || !strcmp(key,"ota_origin")){
    if(!prepared->write_servers && !panel_servers_read(&prepared->servers))return "SERVER_STORAGE_READ_FAILED";
    if(!strcmp(key,"mqtt_port")){
     if(!batch_number(item,0,65535,&value))return "INVALID_ARGUMENT";
     prepared->servers.mqtt_port=(uint16_t)value;
    }else if(!cJSON_IsString(item) || !panel_servers_set_text(&prepared->servers,key,item->valuestring))return "INVALID_ARGUMENT";
    prepared->write_servers=true;
    prepared->restart=true;
    continue;
   }
#endif
   if(strcmp(key,"hw_controller") || !cJSON_IsString(item) || !item->valuestring[0])return "INVALID_ARGUMENT";
   prepared->hardware_code=item->valuestring;
  }else{
   const batch_identity_field_t *field=NULL;
   for(size_t i=0;i<sizeof(batch_identity_fields)/sizeof(batch_identity_fields[0]);i++)
    if(!strcmp(key,batch_identity_fields[i].name)){field=&batch_identity_fields[i];break;}
   if(!field || !cJSON_IsString(item) || strlen(item->valuestring)>=field->size)return "INVALID_ARGUMENT";
   char *destination=(char *)&prepared->identity+field->offset;
   memset(destination,0,field->size);
   strcpy(destination,item->valuestring);
   prepared->write_identity=true;
  }
 }
 if(!panel_config_valid(&prepared->config))return "INVALID_ARGUMENT";
 if(prepared->write_identity){
  if(!prepared->identity.production_time[0])return "PRODUCTION_TIME_REQUIRED";
  factory_result_t valid=factory_record_validate(&prepared->identity);
  if(valid!=FACTORY_OK)return factory_result_name(valid);
  if(old.locked && !factory_record_same_identity(&old,&prepared->identity))return "LOCKED";
 }
 return NULL;
}

static const char *batch_save(cJSON *obj,const uint8_t *mac,const char *sn,panel_profile_t profile,
                             const cJSON *options,bool compact,bool *restart)
{
 panel_snapshot_t snapshot;
 if(!panel_bus_snapshot(&snapshot))return "NOT_READY";
 if(snapshot.command_busy || snapshot.scanning)return request.command==PANEL_USB_CONFIG_COMMAND?"BUS_BUSY":"BUSY";
 if(snapshot.profile_locked && snapshot.config.profile_override!=profile)return "MODEL_LOCKED";
 panel_profile_t live=live_inverter_profile(&snapshot);
 if(profile!=PANEL_PROFILE_UNKNOWN && live!=PANEL_PROFILE_UNKNOWN && live!=profile){
  cJSON_AddNumberToObject(obj,"live_profile",live);
  return "MODEL_MISMATCH";
 }

 batch_options_t prepared={.config=snapshot.config};
 prepared.config.profile_override=profile;
 if(options){
  const char *error=batch_prepare_options(options,mac,sn,compact,&prepared);
  if(error)return error;
 }
 factory_result_t saved=compact?factory_identity_panel_provision(sn,prepared.hardware_code):
     prepared.write_identity?factory_identity_provision(&prepared.identity):
     factory_identity_set_admin_sn(sn,!CONFIG_DIRECT_IDENTITY_PRODUCTION);
 if(saved!=FACTORY_OK)return factory_result_name(saved);
 cJSON_AddStringToObject(obj,"saved_sn",sn);
 if(prepared.write_identity){
  /* A matching full record can repair the legacy override used at boot. */
  char legacy_sn[17];
  if(factory_identity_admin_sn(legacy_sn,sizeof(legacy_sn)) && strcmp(legacy_sn,sn) &&
     factory_identity_set_admin_sn(sn,!CONFIG_DIRECT_IDENTITY_PRODUCTION)!=FACTORY_OK)
   return "LEGACY_SN_FAILED_AFTER_IDENTITY";
 }

 const char *error=batch_write_config(&snapshot,prepared.config);
 if(error)return error;
#ifdef ESP_PLATFORM
 if(prepared.write_servers && !panel_servers_save(&prepared.servers))return "SERVER_SETTINGS_FAILED_AFTER_SN";
#endif
 if(prepared.preference_mask){
  if(!panel_preferences_update(&prepared.preferences,prepared.preference_mask))return "PREFERENCES_FAILED_AFTER_SN";
  panel_preferences_t actual;
  if(!panel_preferences_get(&actual) ||
     ((prepared.preference_mask&PANEL_PREF_LED_BRIGHTNESS) &&
      actual.feedback.led_brightness!=prepared.preferences.feedback.led_brightness) ||
     ((prepared.preference_mask&PANEL_PREF_BRIGHTNESS) &&
      actual.display.brightness!=prepared.preferences.display.brightness) ||
     ((prepared.preference_mask&PANEL_PREF_TIMEOUT) &&
      (actual.display.timeout_index!=prepared.preferences.display.timeout_index ||
       actual.blank!=(prepared.preferences.display.timeout_index!=0))))return "PREFERENCES_READBACK_AFTER_SN";
  if(prepared.preference_mask&PANEL_PREF_LED_BRIGHTNESS)
   full_indicators_set_brightness(actual.feedback.led_brightness);
  full_ui_reload_local_preferences();
 }

 char mac_text[18];
 snprintf(mac_text,sizeof(mac_text),"%02X:%02X:%02X:%02X:%02X:%02X",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
 cJSON_AddStringToObject(obj,"mac",mac_text);
 cJSON_AddNumberToObject(obj,"configured_profile",profile);
 cJSON_AddNumberToObject(obj,"boot_session",boot_session);
 if(options){
  cJSON_AddStringToObject(obj,"firmware",esp_app_get_description()->version);
  inspect_inverter(obj);
  inspect_preferences(obj);
  *restart=prepared.restart
#ifdef ESP_PLATFORM
      || prepared.write_servers
#endif
      ;
 }
 return "OK";
}

static bool batch_json_body_valid(const char *json,size_t length)
{
 if(!length || length>PANEL_BATCH_OPTIONS_MAX || memchr(json,0,length))return false;
 /* cJSON exposes strings as NUL-terminated pointers, so reject a decoded NUL. */
 for(size_t i=0;i+1<length;i++){
  if(json[i]!='\\')continue;
  i++;
  if(length-i>=5 && !memcmp(json+i,"u0000",5))return false;
 }
 return true;
}

static const char *batch_request(cJSON *obj,bool *restart)
{
 /* This command is reachable only from the native USB factory dispatcher. */
 const bool usb_config=request.command==PANEL_USB_CONFIG_COMMAND;
 const bool compact=usb_config || request.command==PANEL_RUNTIME_CONFIG_V3_COMMAND;
 const bool extended=compact || request.command==PANEL_BATCH_V2_COMMAND;
 if(request.length<=PANEL_BATCH_HEADER)return "INVALID_ARGUMENT";
 const uint8_t *payload=request.payload;
 size_t options_offset=PANEL_BATCH_HEADER;
 if(!usb_config){
  const size_t password_offset=PANEL_BATCH_HEADER+(extended?1U:0U);
  const size_t password_length=extended?payload[PANEL_BATCH_HEADER]:request.length-PANEL_BATCH_HEADER;
  options_offset=password_offset+password_length;
  if(!password_length || password_length>PANEL_BATCH_PASSWORD_MAX || options_offset>request.length)return "INVALID_ARGUMENT";
  char password[PANEL_BATCH_PASSWORD_MAX+1]={0};
  memcpy(password,payload+password_offset,password_length);
  bool valid=strlen(password)==password_length && admin_sn_password_valid(password);
  mbedtls_platform_zeroize(password,sizeof(password));
  if(!valid)return "AUTH_FAILED";
 }

 uint8_t mac[6];
 if(esp_read_mac(mac,ESP_MAC_WIFI_STA)!=ESP_OK || memcmp(mac,payload,sizeof(mac)))return "MAC_MISMATCH";
 panel_profile_t profile=(panel_profile_t)payload[6];
 if(profile!=PANEL_PROFILE_UNKNOWN && !panel_profile_supported(profile))return "INVALID_ARGUMENT";
 char sn[17]={0};
 for(unsigned i=0;i<16;i++){
  uint8_t c=payload[7+i];
  if(!((c>='A' && c<='Z') || (c>='0' && c<='9')))return "INVALID_ARGUMENT";
  sn[i]=(char)c;
 }
 cJSON *options=NULL;
 if(extended){
  const char *json=(const char *)(payload+options_offset);
  const size_t length=request.length-options_offset;
  if(!batch_json_body_valid(json,length))return "INVALID_ARGUMENT";
  const char *end=NULL;
  options=cJSON_ParseWithLengthOpts(json,length,&end,0);
  while(end && end<json+length && (*end==' ' || *end=='\r' || *end=='\n' || *end=='\t'))end++;
  if(!cJSON_IsObject(options) || end!=json+length){cJSON_Delete(options);return "INVALID_ARGUMENT";}
 }
 for(unsigned attempt=0;!ota_service_admin_begin();attempt++){
  if(!usb_config){cJSON_Delete(options);return "BUSY";}
  bool upgrading=false,admin=false;
  bool status=ota_service_try_get_panel_status(NULL,&upgrading,&admin);
  if(upgrading || attempt>=8){
   cJSON_Delete(options);
   return upgrading?"OTA_BUSY":!status?"ADMIN_NOT_READY":
          panel_weather_network_busy()?"WEATHER_BUSY":admin?"ADMIN_BUSY":"ADMIN_RETRY";
  }
  vTaskDelay(pdMS_TO_TICKS(100));
 }
 const char *result=batch_save(obj,mac,sn,profile,options,compact,restart);
 cJSON_Delete(options);
 if(!*restart)ota_service_admin_end();
 return result;
}

static void process(void){
 cJSON *obj=cJSON_CreateObject();
 if(!obj){reply_json("{\"result\":\"USB_NO_MEMORY\"}");return;}
 const char *result="OK";
 bool restart=false;
 if(request.command==1){inspect(obj);}
 else if(request.command==4){inspect(obj);diagnostics(obj);}
 else if(request.command==7){
  if(request.length!=1||request.payload[0]>1)result="INVALID_ARGUMENT";
  else if(request.payload[0] && ota_service_is_busy())result="BUSY";
  else if(request.payload[0] && !direct_bms_identity_request())result="BUSY_OR_UNAVAILABLE";
  direct_bms_identity_t id={0};bool pending=false;uint8_t queried=0;uint32_t age=UINT32_MAX;
  if(direct_bms_identity_snapshot(&id,&pending,&queried,&age)){
   cJSON_AddBoolToObject(obj,"pending",pending);cJSON_AddNumberToObject(obj,"queried",queried);
   cJSON_AddNumberToObject(obj,"valid_mask",id.valid_mask);cJSON_AddNumberToObject(obj,"age_ms",age);
   const char *names[]={"software","compile_time","cpuid","hardware","module_sn","pcb_sn","product"};
   const char *values[]={id.software,id.compile_time,id.cpuid,id.hardware,id.module_sn,id.pcb_sn,id.product};
   for(unsigned i=0;i<7;i++)if(id.valid_mask&(1U<<i))cJSON_AddStringToObject(obj,names[i],values[i]);
   if(id.valid_mask&0x80)cJSON_AddNumberToObject(obj,"app_crc32",id.app_crc32);
   cJSON_AddBoolToObject(obj,"upgrade_authorized",false);
   cJSON_AddStringToObject(obj,"capability",pending?"QUERYING":queried!=8?"NOT_QUERIED":!id.valid_mask?"UNSUPPORTED_OR_NO_REPLY":id.valid_mask!=255?"PARTIAL":"IDENTITY_READ_ONLY");
  }else result="BUSY";
 }else if(request.command>=PANEL_BATCH_COMMAND && request.command<=PANEL_USB_CONFIG_COMMAND)
  result=batch_request(obj,&restart);
 else if(request.command==PANEL_USB_SN_CORRECTION_COMMAND)result=correct_usb_sn(obj,&restart);
 else result="UNSUPPORTED";
 char *json=cJSON_AddStringToObject(obj,"result",result)?cJSON_PrintUnformatted(obj):NULL;
 /* A failed reply allocation here may follow a successful write. */
 bool replied=reply_json(json?json:"{\"result\":\"USB_REPLY_FAILED\"}");
 bool restart_sent=restart && json && replied;
 cJSON_free(json);
 cJSON_Delete(obj);
 if(restart){
  if(restart_sent && usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(500))==ESP_OK){
   vTaskDelay(pdMS_TO_TICKS(350));
   esp_restart();
  }
  ota_service_admin_end();
 }
}
typedef struct {
 TaskHandle_t owner;
 bool binary;
 admin_sn_result_t result;
 char sn[17];
} factory_work_t;
static void factory_worker(void *arg){
 factory_work_t *work=arg;
 if(work->binary)process();
 else serial_result(work->result,work->sn);
 xTaskNotifyGive(work->owner);
 vTaskSuspend(NULL);
}
/* Parsing owns the borrowed request until the worker finishes. Reclaim its
 * full validation stack synchronously before accepting another command. */
static void factory_execute(bool binary,admin_sn_result_t result,const char *sn){
 if(!binary && result==ADMIN_SN_NONE)return;
 if(binary && (request.command==1 || request.command==PANEL_USB_CONFIG_COMMAND))
  atomic_store(&last_factory_ms,(uint32_t)(esp_timer_get_time()/1000));
 factory_work_t work={.owner=xTaskGetCurrentTaskHandle(),.binary=binary,.result=result};
 if(sn)snprintf(work.sn,sizeof(work.sn),"%s",sn);
 TaskHandle_t worker=NULL;
 if(xTaskCreate(factory_worker,"panel_usb_cmd",12288,&work,2,&worker)!=pdPASS){
  if(binary)reply_json("{\"result\":\"USB_NO_MEMORY\"}");
  else printf("[PANEL_USB] BUSY_NO_MEMORY\n");
  return;
 }
 ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
 vTaskDelete(worker);
}
/* Only the factory protocol runs here, on an explicitly separate port mode. */
static void serial_byte(uint8_t byte,bool *discard){
 if(!parser && byte==0xc5){
  memset(&admin_input,0,sizeof(admin_input));
  parser=calloc(1,sizeof(*parser));
  if(!parser){*discard=true;return;}
 }
 if(parser){
  if(factory_parser_feed_view(parser,byte,&request)){
   if(request.command<16 || request.command>20)factory_execute(true,ADMIN_SN_NONE,NULL);
  }
  if(!parser->used){
   mbedtls_platform_zeroize(parser->bytes,sizeof(parser->bytes));
   free(parser);parser=NULL;
  }
  return;
 }
 char sn[17]={0};
 admin_sn_result_t result=admin_sn_input_byte(&admin_input,byte,admin_sn_password_valid,sn);
 factory_execute(false,result,sn);
 memset(admin_input.pin,0,sizeof(admin_input.pin));
 memset(admin_input.dsp_bundle,0,sizeof(admin_input.dsp_bundle));
}

static void factory_task(void *arg){
 (void)arg;uint8_t rx[64];int64_t last=0;bool discard=false;
 for(;;){uint32_t tick=(uint32_t)(esp_timer_get_time()/1000);atomic_store(&usb_tick,tick);
  int n=usb_serial_jtag_read_bytes(rx,sizeof(rx),pdMS_TO_TICKS(50));
  int64_t now=esp_timer_get_time();
  if(now-last>1000000){
   if(parser)mbedtls_platform_zeroize(parser->bytes,sizeof(parser->bytes));
   free(parser);parser=NULL;discard=false;
  }
  if(n>0){
   last=now;
   for(int i=0;i<n && !discard;i++)serial_byte(rx[i],&discard);
   mbedtls_platform_zeroize(rx,(size_t)n);
  }
 }
}
bool panel_usb_service_start(void){
 usb_serial_jtag_driver_config_t conf={.tx_buffer_size=1024,.rx_buffer_size=512};
 if(usb_serial_jtag_driver_install(&conf)!=ESP_OK)return false;
#ifndef PANEL_BMS_GATEWAY_ENABLED
 usb_serial_jtag_vfs_use_driver();setvbuf(stdout,NULL,_IONBF,0);
#endif
 boot_session=esp_random();
 /* Deep record validation uses an on-demand worker stack. */
 bool started=xTaskCreate(factory_task,"panel_usb",6144,NULL,2,NULL)==pdPASS;
 if(!started)(void)usb_serial_jtag_driver_uninstall();
 atomic_store(&usb_started,started);return started;
}
bool panel_usb_service_software_healthy(void){return atomic_load(&usb_started)&&
 (uint32_t)(esp_timer_get_time()/1000)-atomic_load(&usb_tick)<=2000U;}
