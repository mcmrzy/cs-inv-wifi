"""Exercise the panel manifest checks using Monocypher and a disposable signing key."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
source = (root / 'full/ota_service.c').read_text(encoding='utf-8')
crypto = root.parent / 'esp32_direct/components/monocypher/src'
ota = root.parent / 'esp32_direct/main/ota'
functions = source[source.index('static bool valid_ascii_token('):source.index('static OtaResult check_available(')]
functions += source[source.index('static OtaResult check_security_version('):source.index('static void disable_wifi_ps(')]
test = r'''
#include <assert.h>
#include <stdio.h>
#include "ota_service.h"
#define PANEL_CVTE_OTA 1
#include "panel_cvte_ota.h"
#include "monocypher-ed25519.h"
#define OTA_CUSTOM_ORIGIN false
#define OTA_ALLOWED_URL(url) true
#define OTA_BMS_MAX_SIZE (256U*1024)
#define OTA_ARM_MAX_SIZE (256U*1024)
#define OTA_DSP_MAX_SIZE (256U*1024)
typedef struct {unsigned size;} esp_partition_t;
static const esp_partition_t partition={0x1a0000};
static const esp_partition_t *esp_ota_get_next_update_partition(void *p){(void)p;return &partition;}
static uint8_t test_public[32],decoded[64];
#if TEST_NO_KEY
#define OTA_RELEASE_PUBLIC_KEY NULL
#else
#define OTA_RELEASE_PUBLIC_KEY test_public
#endif
static bool readable=true;
static uint32_t floor_version=3;
const char *ota_target_name(OtaTarget target){return target==OTA_TARGET_ESP?"esp":target==OTA_TARGET_DSP?"dsp":"bms";}
static bool storage_get_ota_security_version_for_target(const char *t,uint32_t *v){
 assert(!strcmp(t,"esp")||!strcmp(t,"bms")||!strcmp(t,"dsp"));*v=floor_version;return readable;
}
/* Only the SDK Base64 decoder is substituted. The signature check uses real Ed25519. */
static int mbedtls_base64_decode(uint8_t *d,size_t n,size_t *length,const unsigned char *in,size_t bytes){
 assert(n==64 && bytes==88 && in[0]=='A');memcpy(d,decoded,n);*length=n;return 0;
}
FUNCTIONS
static OtaResult check(OtaManifest *m){
 OtaResult r=validate_manifest_cheap(m);
 return r==OTA_RESULT_OK?authenticate_manifest(m):r;
}
int main(void){
 uint8_t seed[32]={5},sk[64];crypto_ed25519_key_pair(sk,test_public,seed);
 for(int local=0;local<=1;local++){
  for(int bms=0;bms<=1;bms++){
   OtaManifest m={.source=local?OTA_SOURCE_LOCAL:OTA_SOURCE_MQTT,.target=bms?OTA_TARGET_BMS:OTA_TARGET_ESP,
     .task_id="panel-A",.version="0.6.15",.file_size=512,.timeout_seconds=300};
   if(!local)strcpy(m.url,"http://firmware.example/app.bin");
   memset(m.sha256,'a',64);
#if PANEL_OTA_BENCH
   assert(check(&m)==OTA_RESULT_OK);
#else
   assert(check(&m)==OTA_RESULT_SIGNATURE_REQUIRED);
#endif
   memset(m.signature,'A',86);strcpy(m.signature+86,"==");
   assert(check(&m)==OTA_RESULT_SIGNATURE_INVALID);
   m.security_version=4;
   char message[256];int len=snprintf(message,sizeof(message),
      "CS_INV_OTA_V1\ntarget=%s\nversion=0.6.15\nsize=512\nsha256=%s\nsecurity_version=4\n",bms?"bms":"esp",m.sha256);
   crypto_ed25519_sign(decoded,sk,(uint8_t *)message,len);
   if(TEST_NO_KEY){assert(check(&m)==OTA_RESULT_SIGNATURE_INVALID);continue;}
   assert(check(&m)==OTA_RESULT_OK);
   m.sha256[0]='b';assert(check(&m)==OTA_RESULT_SIGNATURE_INVALID);
   m.sha256[0]=0;assert(check(&m)==OTA_RESULT_HASH_MISMATCH);
   m.sha256[0]='a';m.file_size++;assert(check(&m)==OTA_RESULT_SIGNATURE_INVALID);m.file_size--;
   decoded[0]^=1;assert(check(&m)==OTA_RESULT_SIGNATURE_INVALID);decoded[0]^=1;
   readable=false;assert(check(&m)==OTA_RESULT_SECURITY_READ_FAILED);readable=true;
   floor_version=4;assert(check(&m)==OTA_RESULT_ROLLBACK_REJECTED);
   floor_version=5;assert(check(&m)==OTA_RESULT_ROLLBACK_REJECTED);floor_version=3;
  }
 }
 const char *models[]={"PWR2KH12H1","3KU","6KU","12KU"};
 const char *versions[]={"1.0.8-cvte2","1.2.3-cvte3","1.1.9-1.1.18-cvte6p","5.1.29-cvte12"};
 for(unsigned i=0;i<4;i++){
   OtaManifest m={.source=OTA_SOURCE_MQTT,.target=OTA_TARGET_DSP,.task_id="pcs-A",
     .url="http://firmware.example/app.bin",.file_size=i?254464:227840,.timeout_seconds=300};
   strcpy(m.model,models[i]);strcpy(m.version,versions[i]);memset(m.sha256,'a',64);
   assert(check(&m)==OTA_RESULT_SIGNATURE_REQUIRED);
   m.security_version=4;memset(m.signature,'A',86);strcpy(m.signature+86,"==");
   char msg[256];int n=snprintf(msg,sizeof(msg),
      "CS_INV_OTA_V1\ntarget=dsp\nversion=%s\nsize=%u\nsha256=%s\nsecurity_version=4\n",
      m.version,(unsigned)m.file_size,m.sha256);
   crypto_ed25519_sign(decoded,sk,(uint8_t *)msg,n);
   assert(check(&m)==(TEST_NO_KEY?OTA_RESULT_SIGNATURE_INVALID:OTA_RESULT_OK));
   strcpy(m.model,models[(i+1)%4]);assert(check(&m)==OTA_RESULT_INVALID_TARGET);
   m.model[0]=0;strcpy(m.version,versions[(i+1)%4]);assert(check(&m)==OTA_RESULT_SIGNATURE_INVALID);
   strcpy(m.version,versions[i]);m.source=OTA_SOURCE_LOCAL;assert(check(&m)==OTA_RESULT_INVALID_TARGET);
 }
 puts("PASS signed CVTE DSP profiles, model mismatch, suffix substitution and local rejection");
 puts("PASS panel OTA authenticity: ESP/BMS, network/local, signature/hash, monotone counter");
}
'''.replace('FUNCTIONS', functions)
path = root / 'tmp/panel_ota_auth_test.c'
path.parent.mkdir(exist_ok=True)
path.write_text(test,encoding='utf-8')
for bench,no_key in [(0,0),(1,0),(1,1)]:
    exe = root / f'tmp/panel_ota_auth_{bench}.exe'
    subprocess.run([sys.argv[1],'-save-temps=obj','-std=c11','-Wall','-Wextra','-Werror',
                    f'-DPANEL_OTA_BENCH={bench}',f'-DTEST_NO_KEY={no_key}',f'-I{ota}',f'-I{crypto}',f'-I{crypto}/optional',
                    f'-I{root/"main"}',str(path),str(root/'main/panel_cvte_ota.c'),str(root/'main/panel_modbus.c'),str(crypto/'monocypher.c'),str(crypto/'optional/monocypher-ed25519.c'),
                    '-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
