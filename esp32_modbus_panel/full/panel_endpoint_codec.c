#include "panel_endpoint_codec.h"

#include "cJSON.h"
#include "monocypher-ed25519.h"
#include <stddef.h>
#include <string.h>

static int hex_digit(unsigned char c)
{
    if(c>='0' && c<='9')return c-'0';
    if(c>='a' && c<='f')return c-'a'+10;
    return -1;
}

static bool decode_hex(const char *text, uint8_t *bytes, size_t count)
{
    if(!text || strlen(text)!=2*count)return false;
    for(size_t i=0;i<count;i++){
        int high=hex_digit((unsigned char)text[2*i]);
        int low=hex_digit((unsigned char)text[2*i+1]);
        if(high<0 || low<0)return false;
        bytes[i]=(uint8_t)(high*16+low);
    }
    return true;
}

bool panel_endpoint_key(const char *hex_key, uint8_t key[32])
{
    if(!decode_hex(hex_key,key,32))return false;
    uint8_t nonzero=0;
    for(unsigned i=0;i<32;i++)nonzero|=key[i];
    return nonzero!=0;
}

static bool host_char(unsigned char c)
{
    return (c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9');
}

bool panel_endpoint_host_valid(const char *host)
{
    if(!host)return false;
    size_t length=strlen(host);
    if(!length || length>=sizeof(((panel_endpoint_t *)0)->host))return false;
    const char *label=host;
    for(const char *c=host; ; c++){
        if(*c=='.' || !*c){
            if(c==label || !host_char((unsigned char)*label) || !host_char((unsigned char)c[-1]))
                return false;
            if(!*c)return true;
            label=c+1;
        }else if(!host_char((unsigned char)*c) && *c!='-')return false;
    }
}

static int base64_digit(unsigned char c)
{
    if(c>='A' && c<='Z')return c-'A';
    if(c>='a' && c<='z')return c-'a'+26;
    if(c>='0' && c<='9')return c-'0'+52;
    if(c=='-')return 62;
    if(c=='_')return 63;
    return -1;
}

static size_t decode_base64url(const char *text,uint8_t *out,size_t capacity)
{
    if(!text)return 0;
    size_t length=strlen(text);
    if(!length || length>4*(capacity/3)+3 || length%4==1)return 0;
    unsigned carry=0,bits=0;
    size_t written=0;
    for(size_t i=0;i<length;i++){
        int digit=base64_digit((unsigned char)text[i]);
        if(digit<0)return 0;
        carry=(carry<<6)|(unsigned)digit;
        bits+=6;
        if(bits>=8){
            bits-=8;
            if(written==capacity)return 0;
            out[written++]=(uint8_t)(carry>>bits);
            carry&=(1U<<bits)-1U;
        }
    }
    return carry==0 ? written : 0;
}

static const cJSON *member(const cJSON *root,const char *name)
{
    const cJSON *found=NULL,*item=NULL;
    cJSON_ArrayForEach(item,root){
        if(item->string && !strcmp(item->string,name)){
            if(found)return NULL;
            found=item;
        }
    }
    return found;
}

static bool positive_integer(const cJSON *item,uint32_t max,uint32_t *out)
{
    if(!cJSON_IsNumber(item) || !(item->valuedouble>=1 && item->valuedouble<=max))return false;
    uint32_t value=(uint32_t)item->valuedouble;
    if(item->valuedouble!=(double)value)return false;
    *out=value;
    return true;
}

bool panel_endpoint_decode(const char *payload,const char *signature,const uint8_t key[32],
                           const char *device_sn,panel_endpoint_t *out)
{
    static const char prefix[]="CSERGY-ENDPOINTS-V1\n";
    enum { MAX_PAYLOAD=256 };
    uint8_t message[sizeof(prefix)-1+MAX_PAYLOAD+1],sig[64];
    uint8_t *json=message+(sizeof(prefix)-1);
    if(!key || !device_sn || !device_sn[0] || !out || !decode_hex(signature,sig,sizeof(sig)))return false;
    memcpy(message,prefix,sizeof(prefix)-1);
    size_t length=decode_base64url(payload,json,MAX_PAYLOAD);
    if(!length || memchr(json,0,length) ||
       crypto_ed25519_check(sig,key,message,sizeof(prefix)-1+length))return false;
    json[length]=0;
    cJSON *root=cJSON_ParseWithLengthOpts((const char *)json,length+1,NULL,true);
    if(!cJSON_IsObject(root)){cJSON_Delete(root);return false;}
    const cJSON *scope=member(root,"scope");
    const cJSON *sn=member(root,"sn");
    const cJSON *host=member(root,"mqtt_host");
    uint32_t revision,port;
    bool valid=cJSON_IsString(scope) && !strcmp(scope->valuestring,"panel") &&
        cJSON_IsString(sn) && !strcmp(sn->valuestring,device_sn) &&
        cJSON_IsString(host) && panel_endpoint_host_valid(host->valuestring) &&
        positive_integer(member(root,"revision"),INT32_MAX,&revision) &&
        positive_integer(member(root,"mqtt_port"),UINT16_MAX,&port);
    if(valid){
        *out=(panel_endpoint_t){.port=(uint16_t)port,.revision=revision};
        memcpy(out->host,host->valuestring,strlen(host->valuestring)+1);
    }
    cJSON_Delete(root);
    return valid;
}
