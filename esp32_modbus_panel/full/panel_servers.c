#include "panel_servers.h"
#include "nvs.h"
#include <string.h>

static panel_servers_t active;
static const char nvs_namespace[]="panel_servers";
static const char nvs_key[]="endpoints_v1";

static bool alphanumeric(char c)
{
    return (c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9');
}

static bool host_valid(const char *host,size_t length)
{
    if(!length || length>63 || !alphanumeric(host[0]) || !alphanumeric(host[length-1]))return false;
    for(size_t i=0;i<length;i++){
        char c=host[i];
        if(alphanumeric(c) || c=='-')continue;
        if(c!='.' || i==0 || i+1==length || !alphanumeric(host[i-1]) || !alphanumeric(host[i+1]))return false;
    }
    return true;
}

static bool web_url_valid(const char *url,bool origin,bool query_allowed,bool allow_http)
{
    const char *host;
    if(!strncmp(url,"https://",8))host=url+8;
    else if(allow_http && !strncmp(url,"http://",7))host=url+7;
    else return false;
    const size_t authority_length=strcspn(host,"/?");
    const char *authority_end=host+authority_length;
    const char *port=memchr(host,':',authority_length);
    if(!host_valid(host,port?(size_t)(port-host):authority_length))return false;
    if(port){
        if(authority_end-port<2 || authority_end-port>6)return false;
        unsigned value=0;
        for(port++;port<authority_end;port++){
            if(*port<'0' || *port>'9')return false;
            value=value*10U+(unsigned)(*port-'0');
        }
        if(!value || value>65535)return false;
    }
    if(origin)return !*authority_end;
    if(!query_allowed && strchr(authority_end,'?'))return false;
    for(const char *at=authority_end;*at;at++)
        if(!alphanumeric(*at) && !strchr("/?:&=._~%+!,*;()-",*at))return false;
    return true;
}

bool panel_servers_set_text(panel_servers_t *out,const char *key,const char *value)
{
    char *field;
    size_t capacity;
    bool valid;
    if(!strcmp(key,"mqtt_host")){
        field=out->mqtt_host;capacity=sizeof(out->mqtt_host);valid=!*value || host_valid(value,strlen(value));
    }else if(!strcmp(key,"weather_forecast_url")){
        field=out->weather_forecast_url;capacity=sizeof(out->weather_forecast_url);valid=!*value || web_url_valid(value,false,false,false);
    }else if(!strcmp(key,"weather_city_url")){
        field=out->weather_city_url;capacity=sizeof(out->weather_city_url);valid=!*value || web_url_valid(value,false,false,false);
    }else if(!strcmp(key,"weather_location_url")){
        field=out->weather_location_url;capacity=sizeof(out->weather_location_url);valid=!*value || web_url_valid(value,false,true,false);
    }else if(!strcmp(key,"ota_origin")){
        field=out->ota_origin;capacity=sizeof(out->ota_origin);valid=!*value || web_url_valid(value,true,false,true);
    }else return false;
    const size_t length=strlen(value);
    if(!valid || length>=capacity)return false;
    memset(field,0,capacity);
    memcpy(field,value,length);
    return true;
}

bool panel_servers_read(panel_servers_t *settings)
{
    memset(settings,0,sizeof(*settings));
    nvs_handle_t handle;
    esp_err_t error=nvs_open(nvs_namespace,NVS_READONLY,&handle);
    if(error==ESP_ERR_NVS_NOT_FOUND)return true;
    if(error!=ESP_OK)return false;
    size_t size=sizeof(*settings);
    error=nvs_get_blob(handle,nvs_key,settings,&size);
    nvs_close(handle);
    return error==ESP_ERR_NVS_NOT_FOUND || (error==ESP_OK && size==sizeof(*settings) &&
        memchr(settings->mqtt_host,0,sizeof(settings->mqtt_host)) &&
        memchr(settings->weather_forecast_url,0,sizeof(settings->weather_forecast_url)) &&
        memchr(settings->weather_city_url,0,sizeof(settings->weather_city_url)) &&
        memchr(settings->weather_location_url,0,sizeof(settings->weather_location_url)) &&
        memchr(settings->ota_origin,0,sizeof(settings->ota_origin)));
}

bool panel_servers_save(const panel_servers_t *settings)
{
    panel_servers_t current;
    if(panel_servers_read(&current) && !memcmp(&current,settings,sizeof(current)))return true;
    nvs_handle_t handle;
    if(nvs_open(nvs_namespace,NVS_READWRITE,&handle)!=ESP_OK)return false;
    esp_err_t error=nvs_set_blob(handle,nvs_key,settings,sizeof(*settings));
    if(error==ESP_OK)error=nvs_commit(handle);
    nvs_close(handle);
    return error==ESP_OK && panel_servers_read(&current) && !memcmp(&current,settings,sizeof(current));
}

void panel_servers_init(void)
{
    if(!panel_servers_read(&active))memset(&active,0,sizeof(active));
}

const panel_servers_t *panel_servers_active(void){return &active;}

bool panel_servers_allow_ota(const char *url)
{
    const size_t length=strlen(active.ota_origin);
    return !length || (url && !strncmp(url,active.ota_origin,length) && (url[length]=='/' || !url[length]));
}
