#include "factory_identity.h"
#include "factory_store.h"
#include "factory_pairing_record.h"
#include <limits.h>
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stdio.h>
#include <stdatomic.h>
static SemaphoreHandle_t mutex;
static nvs_handle_t handle;
static uint8_t mac[6];
static bool initialized;
static uint32_t runtime_generation;
static atomic_uint identity_revision;
#ifdef PANEL_FULL_DIRECT
#define PANEL_IDENTITY_KEY "panel_id"
/* Version, STA MAC, terminated SN and terminated hardware code, in that order. */
enum { PANEL_ID_MAC=1, PANEL_ID_SN=7, PANEL_ID_HW=24, PANEL_ID_BYTES=40 };
static uint8_t boot_panel_identity[PANEL_ID_BYTES];
static bool serial_sn_valid(const char *sn);
static bool panel_code_valid(const char *value,size_t capacity)
{
 for(size_t i=0;i<capacity;i++){
  unsigned char c=(unsigned char)value[i];
  if(!c)return true;
  if(c<32 || c>126)return false;
 }
 return false;
}
static factory_result_t read_panel_identity(uint8_t wire[PANEL_ID_BYTES])
{
 size_t length=PANEL_ID_BYTES;
 esp_err_t err=nvs_get_blob(handle,PANEL_IDENTITY_KEY,wire,&length);
 if(err==ESP_ERR_NVS_NOT_FOUND)return FACTORY_UNPROVISIONED;
 if(err==ESP_ERR_NVS_INVALID_LENGTH)return FACTORY_CORRUPT;
 if(err!=ESP_OK)return FACTORY_STORAGE_ERROR;
 if(length!=PANEL_ID_BYTES || wire[0]!=1 || wire[PANEL_ID_HW-1]!=0 ||
    !serial_sn_valid((const char *)&wire[PANEL_ID_SN]) || strlen((const char *)&wire[PANEL_ID_SN])!=16 ||
    !panel_code_valid((const char *)&wire[PANEL_ID_HW],PANEL_ID_BYTES-PANEL_ID_HW))return FACTORY_CORRUPT;
 return memcmp(wire+PANEL_ID_MAC,mac,sizeof(mac))?FACTORY_MAC_MISMATCH:FACTORY_OK;
}
#endif
uint32_t factory_identity_runtime_generation(void){return runtime_generation;}
uint32_t factory_identity_revision(void){return atomic_load(&identity_revision);}
static const char *keys[]={"record0","record1"};
static bool read_slot(void *ctx,int slot,uint8_t *out,size_t *n){
 (void)ctx;esp_err_t err=nvs_get_blob(handle,keys[slot],out,n);
 if(err==ESP_ERR_NVS_NOT_FOUND){*n=0;return true;}
 if(err==ESP_ERR_NVS_INVALID_LENGTH){/* oversized/corrupt peer must not hide valid slot */*n=1;out[0]=0;return true;}
 return err==ESP_OK;
}
static bool write_slot(void *ctx,int slot,const uint8_t *in,size_t n){
 (void)ctx;if(nvs_set_blob(handle,keys[slot],in,n)!=ESP_OK)return false;
 esp_err_t err=nvs_erase_key(handle,"admin_sn");
 return (err==ESP_OK||err==ESP_ERR_NVS_NOT_FOUND)&&nvs_commit(handle)==ESP_OK;
}
/* Clear before identity mutation. A interrupted transition may lose pairing,
 * but must never resurrect credentials when an old SN is reused. */
static factory_result_t clear_pairing(void){
 for(int i=0;i<2;i++){esp_err_t e=nvs_erase_key(handle,i?"pair1":"pair0");if(e!=ESP_OK&&e!=ESP_ERR_NVS_NOT_FOUND)return FACTORY_STORAGE_ERROR;}
 return nvs_commit(handle)==ESP_OK?FACTORY_OK:FACTORY_STORAGE_ERROR;
}
static const factory_store_io_t io={read_slot,write_slot,NULL};
static factory_result_t sticky_lock(bool *locked){
 uint8_t value=0;esp_err_t err=nvs_get_u8(handle,"locked",&value);
 if(err==ESP_ERR_NVS_NOT_FOUND){*locked=false;return FACTORY_OK;}
 if(err!=ESP_OK||value!=1)return FACTORY_STORAGE_ERROR;
 *locked=true;return FACTORY_OK;
}
factory_result_t factory_identity_init(void){
 if(initialized)return FACTORY_OK;
 if(nvs_flash_init_partition("factory")!=ESP_OK)return FACTORY_STORAGE_ERROR; /* NEVER erase */
 if(nvs_open_from_partition("factory","identity",NVS_READWRITE,&handle)!=ESP_OK)return FACTORY_STORAGE_ERROR;
 if(esp_read_mac(mac,ESP_MAC_WIFI_STA)!=ESP_OK){nvs_close(handle);return FACTORY_STORAGE_ERROR;}
 mutex=xSemaphoreCreateMutex();if(!mutex){nvs_close(handle);return FACTORY_STORAGE_ERROR;}
 factory_record_t boot;
 if(factory_store_read(&io,mac,&boot,NULL)==FACTORY_OK)runtime_generation=boot.generation;
#ifdef PANEL_FULL_DIRECT
 if(read_panel_identity(boot_panel_identity)!=FACTORY_OK)memset(boot_panel_identity,0,sizeof(boot_panel_identity));
#endif
 initialized=true;return FACTORY_OK;
}
static bool take(void){return initialized&&xSemaphoreTake(mutex,pdMS_TO_TICKS(100))==pdTRUE;}
factory_result_t factory_identity_read(factory_record_t *r){
 if(!initialized)return FACTORY_NOT_INITIALIZED;
 if(!take())return FACTORY_BUSY;
 factory_result_t res=factory_store_read(&io,mac,r,NULL);
 bool locked=false;if(res==FACTORY_OK){res=sticky_lock(&locked);if(locked)r->locked=true;}
 xSemaphoreGive(mutex);return res;
}
factory_result_t factory_identity_provision(const factory_record_t *r){
 if(!initialized)return FACTORY_NOT_INITIALIZED;
 factory_result_t valid=factory_record_validate(r);
 if(valid!=FACTORY_OK)return valid;
 if(memcmp(r->mac,mac,6))return FACTORY_MAC_MISMATCH;
 if(r->locked)return FACTORY_INVALID_ARGUMENT;
 if(!take())return FACTORY_BUSY;
#ifdef PANEL_FULL_DIRECT
 uint8_t panel[PANEL_ID_BYTES];
 valid=read_panel_identity(panel);
 if(valid==FACTORY_OK && strcmp((const char *)panel+PANEL_ID_SN,r->sn))valid=FACTORY_LOCKED;
 if(valid!=FACTORY_OK && valid!=FACTORY_UNPROVISIONED){xSemaphoreGive(mutex);return valid;}
#endif
 bool locked=false;factory_result_t res=sticky_lock(&locked);
 if(res==FACTORY_OK&&locked){factory_record_t old;res=factory_store_read(&io,mac,&old,NULL);if(res==FACTORY_OK)res=factory_record_same_identity(&old,r)?FACTORY_OK:FACTORY_LOCKED;}
 else if(res==FACTORY_OK){
  factory_record_t old;factory_result_t prior=factory_store_read(&io,mac,&old,NULL);
  if(prior==FACTORY_OK&&factory_record_same_identity(&old,r)&&
     (old.schema==FACTORY_RECORD_SCHEMA||old.locked))res=FACTORY_OK;
  else if(prior==FACTORY_OK&&old.locked)res=FACTORY_LOCKED;
  else if(prior!=FACTORY_OK&&prior!=FACTORY_UNPROVISIONED)res=prior;
  else{res=clear_pairing();if(res==FACTORY_OK)res=factory_store_provision(&io,mac,r);}
 }
 atomic_fetch_add(&identity_revision,1);xSemaphoreGive(mutex);return res;
}
factory_result_t factory_identity_lock(void){
 if(!initialized)return FACTORY_NOT_INITIALIZED;
 if(!take())return FACTORY_BUSY;
 factory_record_t old;factory_result_t res=factory_store_read(&io,mac,&old,NULL);
#ifdef PANEL_FULL_DIRECT
 uint8_t panel[PANEL_ID_BYTES];
 if(res==FACTORY_UNPROVISIONED && read_panel_identity(panel)==FACTORY_OK){
  res=nvs_set_u8(handle,"locked",1)==ESP_OK && nvs_commit(handle)==ESP_OK?FACTORY_OK:FACTORY_STORAGE_ERROR;
  atomic_fetch_add(&identity_revision,1);xSemaphoreGive(mutex);return res;
 }
#endif
 /* Sticky lock survives record-slot fallback. Failure after this commit remains
  * locked; it cannot silently reopen provisioning after a corrupt peer. */
 if(res==FACTORY_OK&&(nvs_set_u8(handle,"locked",1)!=ESP_OK||nvs_commit(handle)!=ESP_OK))res=FACTORY_STORAGE_ERROR;
 if(res==FACTORY_OK)res=factory_store_lock(&io,mac);
 atomic_fetch_add(&identity_revision,1);xSemaphoreGive(mutex);return res;
}
bool factory_identity_ready(void){factory_record_t r;return factory_identity_read(&r)==FACTORY_OK;}
static bool serial_sn_valid(const char *sn){
 if(!sn)return false;
 size_t n=strlen(sn);if(!n||n>16)return false;
 for(size_t i=0;i<n;i++)if(!((sn[i]>='0'&&sn[i]<='9')||(sn[i]>='A'&&sn[i]<='Z')||(sn[i]>='a'&&sn[i]<='z')))return false;
 return true;
}
bool factory_identity_admin_sn(char *out,size_t capacity){
 if(!out||!capacity||!take())return false;
 size_t n=capacity;bool ok=nvs_get_str(handle,"admin_sn",out,&n)==ESP_OK&&serial_sn_valid(out);
 xSemaphoreGive(mutex);return ok;
}
factory_result_t factory_identity_set_admin_sn(const char *sn,bool allow_unprovisioned){
 if(!serial_sn_valid(sn))return FACTORY_INVALID_ARGUMENT;
 if(!initialized)return FACTORY_NOT_INITIALIZED;
 if(!take())return FACTORY_BUSY;
#ifdef PANEL_FULL_DIRECT
 uint8_t panel[PANEL_ID_BYTES];
 factory_result_t compact=read_panel_identity(panel);
 if(compact!=FACTORY_UNPROVISIONED){
  if(compact==FACTORY_OK && strcmp((const char *)panel+PANEL_ID_SN,sn))compact=FACTORY_LOCKED;
  xSemaphoreGive(mutex);return compact;
 }
#endif
 bool locked=false;factory_result_t res=sticky_lock(&locked);factory_record_t r;
 if(res==FACTORY_OK){
  res=factory_store_read(&io,mac,&r,NULL);
  if(locked){res=res==FACTORY_OK&&!strcmp(r.sn,sn)?FACTORY_OK:FACTORY_LOCKED;}
  else if(res==FACTORY_OK&&r.locked)res=!strcmp(r.sn,sn)?FACTORY_OK:FACTORY_LOCKED;
  else if(res==FACTORY_OK){
   if(strcmp(r.sn,sn))res=clear_pairing();
   if(res==FACTORY_OK){snprintf(r.sn,sizeof(r.sn),"%s",sn);res=factory_store_provision(&io,mac,&r);}
  }
  else if(res==FACTORY_UNPROVISIONED&&allow_unprovisioned){
   char old_sn[17]={0};size_t n=sizeof(old_sn);
   esp_err_t e=nvs_get_str(handle,"admin_sn",old_sn,&n);
   res=(e==ESP_OK&&!strcmp(old_sn,sn))?FACTORY_OK:clear_pairing();
  }
 }
 if(res==FACTORY_OK){
  if(nvs_set_str(handle,"admin_sn",sn)!=ESP_OK||nvs_commit(handle)!=ESP_OK)res=FACTORY_STORAGE_ERROR;
  else{char actual[17]={0};size_t n=sizeof(actual);if(nvs_get_str(handle,"admin_sn",actual,&n)!=ESP_OK||strcmp(actual,sn))res=FACTORY_READBACK_ERROR;}
 }
 atomic_fetch_add(&identity_revision,1);xSemaphoreGive(mutex);return res;
}

static factory_result_t effective_sn(char out[17],bool allow_unprovisioned){
#ifdef PANEL_FULL_DIRECT
 uint8_t panel[PANEL_ID_BYTES];
 factory_result_t compact=read_panel_identity(panel);
 if(compact!=FACTORY_UNPROVISIONED){
  if(compact==FACTORY_OK)memcpy(out,panel+PANEL_ID_SN,17);
  return compact;
 }
#endif
 factory_record_t identity;factory_result_t res=factory_store_read(&io,mac,&identity,NULL);
 if(res!=FACTORY_OK&&!(res==FACTORY_UNPROVISIONED&&allow_unprovisioned))return res;
 size_t n=17;esp_err_t err=nvs_get_str(handle,"admin_sn",out,&n);
 if(err==ESP_OK)return serial_sn_valid(out)?FACTORY_OK:FACTORY_CORRUPT;
 if(err!=ESP_ERR_NVS_NOT_FOUND)return FACTORY_STORAGE_ERROR;
 if(res!=FACTORY_OK)return FACTORY_UNPROVISIONED;
 if(strlen(identity.sn)>16)return FACTORY_INVALID_RECORD;
 memcpy(out,identity.sn,strlen(identity.sn)+1);return FACTORY_OK;
}

#ifdef PANEL_FULL_DIRECT
static factory_result_t read_legacy_sn(char saved[17])
{
 size_t length=17;
 esp_err_t err=nvs_get_str(handle,"admin_sn",saved,&length);
 if(err==ESP_ERR_NVS_NOT_FOUND)return FACTORY_UNPROVISIONED;
 if(err!=ESP_OK)return FACTORY_STORAGE_ERROR;
 return serial_sn_valid(saved)?FACTORY_OK:FACTORY_CORRUPT;
}

factory_result_t factory_identity_panel_read(factory_panel_identity_t *out,bool allow_legacy_admin)
{
 if(!out)return FACTORY_INVALID_ARGUMENT;
 if(!initialized)return FACTORY_NOT_INITIALIZED;
 if(!take())return FACTORY_BUSY;
 memset(out,0,sizeof(*out));
 uint8_t wire[PANEL_ID_BYTES];
 factory_result_t result=read_panel_identity(wire);
 if(result==FACTORY_OK){
  out->compact=true;
  memcpy(out->sn,wire+PANEL_ID_SN,sizeof(out->sn));
  memcpy(out->hardware,wire+PANEL_ID_HW,sizeof(out->hardware));
  strcpy(out->model,FACTORY_PANEL_MODEL);
  out->pending_reboot=memcmp(wire,boot_panel_identity,sizeof(wire))!=0;
  result=sticky_lock(&out->locked);
 }else if(result==FACTORY_UNPROVISIONED){
  factory_record_t legacy;
  result=factory_store_read(&io,mac,&legacy,NULL);
  if(result==FACTORY_OK){
   if(strlen(legacy.sn)>16)result=FACTORY_INVALID_RECORD;
   else{
    strcpy(out->sn,legacy.sn);
    strcpy(out->model,legacy.model);
    strcpy(out->hardware,legacy.hw_controller);
    out->pending_reboot=legacy.generation!=runtime_generation;
    result=sticky_lock(&out->locked);
    out->locked|=legacy.locked;
    if(result==FACTORY_OK && allow_legacy_admin){
     char saved[17];
     factory_result_t admin=read_legacy_sn(saved);
     if(admin==FACTORY_OK)strcpy(out->sn,saved);
     else if(admin!=FACTORY_UNPROVISIONED)result=admin;
    }
   }
  }else if(result==FACTORY_UNPROVISIONED && allow_legacy_admin){
   result=read_legacy_sn(out->sn);
   if(result==FACTORY_OK){strcpy(out->model,FACTORY_PANEL_MODEL);result=sticky_lock(&out->locked);}
  }
 }
 xSemaphoreGive(mutex);
 return result;
}

factory_result_t factory_identity_panel_provision(const char *sn,const char *hardware)
{
 if(!serial_sn_valid(sn) || strlen(sn)!=16 ||
    (hardware && !panel_code_valid(hardware,PANEL_ID_BYTES-PANEL_ID_HW)))return FACTORY_INVALID_ARGUMENT;
 if(!initialized)return FACTORY_NOT_INITIALIZED;
 if(!take())return FACTORY_BUSY;
 uint8_t old[PANEL_ID_BYTES]={0},next[PANEL_ID_BYTES]={1};
 factory_result_t result=read_panel_identity(old);
 bool locked=false,already_provisioned=result==FACTORY_OK;
 bool use_legacy=false;
 const char *current_hardware="";
 factory_record_t legacy;
 if(result==FACTORY_OK){
  if(strcmp((const char *)old+PANEL_ID_SN,sn))result=FACTORY_LOCKED;
  else current_hardware=(const char *)old+PANEL_ID_HW;
 }else if(result==FACTORY_UNPROVISIONED){
  result=factory_store_read(&io,mac,&legacy,NULL);
  if(result==FACTORY_OK || result==FACTORY_UNPROVISIONED){
   use_legacy=result==FACTORY_OK;
   char previous[17];
   factory_result_t admin=read_legacy_sn(previous);
   if(admin!=FACTORY_OK && admin!=FACTORY_UNPROVISIONED)result=admin;
   else if(use_legacy?strcmp(legacy.sn,sn):(admin==FACTORY_OK && strcmp(previous,sn)))result=FACTORY_LOCKED;
   else{
    already_provisioned=use_legacy || admin==FACTORY_OK;
    if(use_legacy)current_hardware=legacy.hw_controller;
    result=FACTORY_OK;
   }
  }
 }
 if(result==FACTORY_OK)result=sticky_lock(&locked);
 if(result==FACTORY_OK){
  if(!hardware)hardware=current_hardware;
  if(locked || (use_legacy && legacy.locked)){
   result=already_provisioned && !strcmp(hardware,current_hardware)?FACTORY_OK:FACTORY_LOCKED;
  }else{
   memcpy(next+PANEL_ID_MAC,mac,sizeof(mac));
   strcpy((char *)next+PANEL_ID_SN,sn);
   strcpy((char *)next+PANEL_ID_HW,hardware);
   if(memcmp(next,old,sizeof(next)) && !(use_legacy && !strcmp(hardware,current_hardware))){
    if(!already_provisioned)result=clear_pairing();
    if(result==FACTORY_OK && (nvs_set_blob(handle,PANEL_IDENTITY_KEY,next,sizeof(next))!=ESP_OK ||
                               nvs_commit(handle)!=ESP_OK))result=FACTORY_STORAGE_ERROR;
    if(result==FACTORY_OK && (read_panel_identity(old)!=FACTORY_OK || memcmp(next,old,sizeof(next))))
     result=FACTORY_READBACK_ERROR;
    atomic_fetch_add(&identity_revision,1);
   }
  }
 }
 xSemaphoreGive(mutex);
 return result;
}

factory_result_t factory_identity_panel_correct_sn(const uint8_t expected_mac[6],const char *old_sn,
                                                   const char *new_sn,bool *pairing_exists)
{
 if(!pairing_exists)return FACTORY_INVALID_ARGUMENT;
 *pairing_exists=false;
 if(!expected_mac || !serial_sn_valid(old_sn) || strlen(old_sn)!=16 ||
    !serial_sn_valid(new_sn) || strlen(new_sn)!=16 || !strcmp(old_sn,new_sn))return FACTORY_INVALID_ARGUMENT;
 if(!initialized)return FACTORY_NOT_INITIALIZED;
 if(memcmp(expected_mac,mac,sizeof(mac)))return FACTORY_MAC_MISMATCH;
 if(!take())return FACTORY_BUSY;
 uint8_t current[PANEL_ID_BYTES];
 factory_result_t result=read_panel_identity(current);
 bool locked=false;
 if(result==FACTORY_OK)result=sticky_lock(&locked);
 if(result==FACTORY_OK && locked)result=FACTORY_LOCKED;
 if(result==FACTORY_OK &&
    (strcmp((const char *)boot_panel_identity+PANEL_ID_SN,old_sn) ||
     memcmp(current+PANEL_ID_HW,boot_panel_identity+PANEL_ID_HW,PANEL_ID_BYTES-PANEL_ID_HW)))
  result=FACTORY_BUSY;
 if(result==FACTORY_OK && !strcmp((const char *)current+PANEL_ID_SN,new_sn)){
  /* The same request can commit its reboot if its first USB reply was lost. */
  xSemaphoreGive(mutex);
  return FACTORY_OK;
 }
 if(result==FACTORY_OK && strcmp((const char *)current+PANEL_ID_SN,old_sn))result=FACTORY_BUSY;
 for(unsigned index=0;result==FACTORY_OK && index<2;index++){
  size_t length=0;
  esp_err_t error=nvs_get_blob(handle,index?"pair1":"pair0",NULL,&length);
  if(error==ESP_OK){*pairing_exists=true;result=FACTORY_LOCKED;}
  else if(error!=ESP_ERR_NVS_NOT_FOUND)result=FACTORY_STORAGE_ERROR;
 }
 if(result==FACTORY_OK){
  memcpy(current+PANEL_ID_SN,new_sn,17);
  if(nvs_set_blob(handle,PANEL_IDENTITY_KEY,current,sizeof(current))!=ESP_OK || nvs_commit(handle)!=ESP_OK)
   result=FACTORY_STORAGE_ERROR;
  else{
   uint8_t stored[PANEL_ID_BYTES];
   if(read_panel_identity(stored)!=FACTORY_OK || memcmp(stored,current,sizeof(stored)))
    result=FACTORY_READBACK_ERROR;
  }
  atomic_fetch_add(&identity_revision,1);
 }
 xSemaphoreGive(mutex);
 return result;
}
#endif
static factory_result_t read_pairing(factory_pairing_record_t *r,int *slot){
 uint8_t data[2][FACTORY_PAIRING_WIRE_SIZE];size_t sizes[2]={sizeof(data[0]),sizeof(data[1])};
 for(int i=0;i<2;i++){
  esp_err_t e=nvs_get_blob(handle,i?"pair1":"pair0",data[i],&sizes[i]);
  if(e==ESP_ERR_NVS_NOT_FOUND)sizes[i]=0;
  else if(e==ESP_ERR_NVS_INVALID_LENGTH){sizes[i]=1;data[i][0]=0;}
  else if(e!=ESP_OK)return FACTORY_STORAGE_ERROR;
 }
 factory_result_t res=factory_pairing_select(data[0],sizes[0],data[1],sizes[1],r,slot);
 if(res==FACTORY_OK&&memcmp(r->mac,mac,6))res=FACTORY_MAC_MISMATCH;
 return res;
}
bool factory_identity_pairing(const char *sn,char pin[7]){
 if(pin)memset(pin,0,7);
 if(!sn||!pin||!take())return false;
 char actual[17];factory_pairing_record_t r;
 bool ok=effective_sn(actual,true)==FACTORY_OK&&!strcmp(actual,sn)&&read_pairing(&r,NULL)==FACTORY_OK&&!strcmp(r.sn,sn);
 if(ok)memcpy(pin,r.pin,7);
 xSemaphoreGive(mutex);return ok;
}
factory_result_t factory_identity_set_pairing(const char *sn,const char *pin,bool allow_unprovisioned){
 if(!factory_pairing_values_valid(sn,pin))return FACTORY_INVALID_ARGUMENT;
 if(!initialized)return FACTORY_NOT_INITIALIZED;
 if(!take())return FACTORY_BUSY;
 char actual[17];factory_result_t res=effective_sn(actual,allow_unprovisioned);
 if(res==FACTORY_OK&&strcmp(actual,sn))res=FACTORY_INVALID_ARGUMENT;
 bool locked=false;if(res==FACTORY_OK)res=sticky_lock(&locked);
 factory_pairing_record_t old,next={0};int selected=-1;
 if(res==FACTORY_OK){
  factory_result_t prior=read_pairing(&old,&selected);
  if(prior==FACTORY_OK&&!strcmp(old.sn,sn)&&!strcmp(old.pin,pin)){xSemaphoreGive(mutex);return FACTORY_OK;}
  if(locked)res=FACTORY_LOCKED;
  else if(prior!=FACTORY_OK&&prior!=FACTORY_UNPROVISIONED)res=prior;
  else if(prior==FACTORY_OK&&old.generation==UINT32_MAX)res=FACTORY_GENERATION_EXHAUSTED;
  else next.generation=prior==FACTORY_OK?old.generation+1:1;
 }
 if(res==FACTORY_OK){
  memcpy(next.mac,mac,6);memcpy(next.sn,sn,17);memcpy(next.pin,pin,7);
  uint8_t wire[FACTORY_PAIRING_WIRE_SIZE],check[FACTORY_PAIRING_WIRE_SIZE];size_t n=sizeof(check);
  res=factory_pairing_encode(&next,wire,sizeof(wire));
  const char *key=selected==0?"pair1":"pair0";
  if(res==FACTORY_OK&&(nvs_set_blob(handle,key,wire,sizeof(wire))!=ESP_OK||nvs_commit(handle)!=ESP_OK))res=FACTORY_STORAGE_ERROR;
  if(res==FACTORY_OK&&(nvs_get_blob(handle,key,check,&n)!=ESP_OK||n!=sizeof(wire)||memcmp(check,wire,n)))res=FACTORY_READBACK_ERROR;
 }
 xSemaphoreGive(mutex);return res;
}
