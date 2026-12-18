#include "panel_key_labels.h"
#include "panel_font_codec.h"
/* LCD-owned catalog navigation; downloading and installation use the existing OTA owner. */
static bool s_catalog_open;
static panel_firmware_catalog_snapshot_t s_catalog;

/* Arm only for a session observed on the progress screen. An old result
 * must never close a catalog the user opens later. */
static bool s_firmware_session,s_firmware_result;
static inline bool firmware_home_due(uint32_t now)
{
    static uint32_t finished;
    if(s_ui.page!=UI_UPGRADE){
        s_firmware_session=s_firmware_result=false;
    }else if(s_ui_data.ota_busy){
        s_firmware_session=true;
        s_firmware_result=false;
    }else if(s_firmware_session){
        OtaState state=s_ui_data.ota.state;
        bool failed=state==OTA_STATE_FAILED || state==OTA_STATE_ROLLED_BACK;
        if(!failed && state!=OTA_STATE_SUCCEEDED && state!=OTA_STATE_CANCELLED){
            s_firmware_session=s_firmware_result=false;
            return false;
        }
        if(!s_firmware_result){
            s_firmware_result=true;
            finished=now;
            s_ui.confirm=false;
            s_ui.message[0]=0;
            s_ui.dirty=true;
        }
        if(now-finished>=(failed?8000U:3000U)){
            s_firmware_session=s_firmware_result=false;
            return true;
        }
    }
    return false;
}

static bool firmware_ui_tick(void)
{
    if(s_ui.page!=UI_UPGRADE || s_ui_data.ota_busy){s_catalog_open=false;return false;}
    if(s_firmware_result)return true;
    panel_firmware_catalog_snapshot(&s_catalog);
    if(!s_catalog_open || s_catalog.state==PANEL_CATALOG_IDLE){
        s_catalog_open=true;
        panel_firmware_catalog_refresh();
        panel_firmware_catalog_snapshot(&s_catalog);
    }
    return true;
}

static void firmware_ui_key(uint8_t key)
{
    if(s_firmware_session){
        if(key==DIRECT_KEY_BACK){
            s_firmware_session=s_firmware_result=false;
            s_ui.page=UI_HOME;s_ui.dirty=true;s_ui.confirm=false;s_ui.message[0]=0;
        }
        return;
    }
    s_ui.dirty=true;s_ui.message[0]=0;
    panel_firmware_catalog_snapshot(&s_catalog);
    if(key==DIRECT_KEY_BACK){s_catalog_open=false;s_ui.page=UI_SUBMENU;s_ui.selected=s_ui.submenu_selected;return;}
    if(key==DIRECT_KEY_RIGHT){panel_firmware_catalog_refresh();return;}
    if(s_catalog.state==PANEL_CATALOG_READY){
        if(key==DIRECT_KEY_UP && s_catalog.index)panel_firmware_catalog_select(s_catalog.index-1);
        else if(key==DIRECT_KEY_DOWN && s_catalog.index+1<s_catalog.total)panel_firmware_catalog_select(s_catalog.index+1);
        else if(key==DIRECT_KEY_ENTER && !s_catalog.current_version){
            OtaResult result=panel_firmware_catalog_start();
            if(result!=OTA_RESULT_OK && result!=OTA_RESULT_DUPLICATE)
                snprintf(s_ui.message,sizeof(s_ui.message),"%s",ota_result_code(result));
        }
    }else if(key==DIRECT_KEY_ENTER && s_catalog.state!=PANEL_CATALOG_LOADING)panel_firmware_catalog_refresh();
}

static void firmware_ui_description(direct_ui_view_t *v,const char *text)
{
    const unsigned dot_width=3*panel_font_glyph_info('.',16)->advance;
    for(unsigned line=4;line<6 && *text;line++){
        while(*text==' ' || *text=='\n' || *text=='\r')text++;
        const char *start=text,*space=NULL,*ellipsis=start;
        unsigned width=0;
        while(*text && *text!='\n' && *text!='\r'){
            const char *next=text;
            uint32_t cp=direct_gfx_utf8_next(&next);
            unsigned advance=panel_font_glyph_info(cp,16)->advance;
            if((size_t)(next-start)>=sizeof(v->rows[0]) || width+advance>268)break;
            if(cp==' ')space=text;
            text=next;width+=advance;
            if((size_t)(text-start)+3<sizeof(v->rows[0]) && width+dot_width<=268)ellipsis=text;
        }
        if(line==4 && space && *text>32 && (unsigned char)*text<128 &&
           text>space+1 && (unsigned char)text[-1]>32 && (unsigned char)text[-1]<128)text=space;
        const char *rest=text;
        while(*rest==' ' || *rest=='\n' || *rest=='\r')rest++;
        bool truncated=line==5 && *rest;
        if(truncated)text=ellipsis;
        size_t bytes=(size_t)(text-start);
        memcpy(v->rows[line],start,bytes);
        if(truncated)memcpy(v->rows[line]+bytes,"...",4);
    }
}

static void firmware_ui_view(direct_ui_view_t *v,bool zh)
{
    memset(v,0,sizeof(*v));v->selected=-1;
    v->key_labels[KEY_BACK]=KEY_RETURN;
    snprintf(v->title,sizeof(v->title),"%s",zh?"固件升级":"Firmware upgrade");
    snprintf(v->rows[0],sizeof(v->rows[0]),"%s",s_ui_data.version?s_ui_data.version:"--");
    if(s_firmware_result){
        snprintf(v->rows[2],sizeof(v->rows[2]),"%s",s_ui_data.ota.version);
    }else if(s_catalog.state==PANEL_CATALOG_READY){
        v->key_labels[KEY_RIGHT]=KEY_REFRESH;
        if(s_catalog.index)v->key_labels[KEY_UP]=KEY_PREV;
        if(s_catalog.index+1<s_catalog.total)v->key_labels[KEY_DOWN]=KEY_NEXT;
        if(!s_catalog.current_version)v->key_labels[KEY_ENTER]=KEY_RUN;
        snprintf(v->rows[1],sizeof(v->rows[1]),"%u / %u",s_catalog.index+1,s_catalog.total);
        snprintf(v->rows[2],sizeof(v->rows[2]),"%s",s_catalog.version);
        snprintf(v->rows[3],sizeof(v->rows[3]),"ESP  /  %lu KB%s",(unsigned long)((s_catalog.file_size+1023)/1024),
            s_catalog.current_version?(zh?"   已是当前版本":"   Already installed"):"");
        firmware_ui_description(v,s_catalog.changelog);
    }else{
        if(s_catalog.state!=PANEL_CATALOG_LOADING)v->key_labels[KEY_ENTER]=KEY_REFRESH;
        static const char *const cn[]={"按确认获取列表","正在获取固件列表","","暂无可用固件","请先连接云端","请求超时，请重试","获取失败，请重试"};
        static const char *const en[]={"Press OK to load","Loading firmware list","","No available firmware","Connect to cloud first","Request timed out","Could not load list"};
        snprintf(v->rows[2],sizeof(v->rows[2]),"%s",zh?cn[s_catalog.state]:en[s_catalog.state]);
    }
    switch(s_ui_data.ota.state){
    case OTA_STATE_FAILED:
        snprintf(v->rows[6],sizeof(v->rows[6]),"%s %s",zh?"升级失败":"Update failed",s_ui_data.ota.error_code);
        break;
    case OTA_STATE_ROLLED_BACK:
        snprintf(v->rows[6],sizeof(v->rows[6]),"%s",zh?"已恢复先前固件":"Previous firmware restored");
        break;
    case OTA_STATE_CANCELLED:
        snprintf(v->rows[6],sizeof(v->rows[6]),"%s",zh?"升级已取消":"Update cancelled");
        break;
    case OTA_STATE_SUCCEEDED:
        snprintf(v->rows[6],sizeof(v->rows[6]),"%s",s_ui_data.ota.target==OTA_TARGET_ESP?
            (zh?"升级成功":"Update successful"):(zh?"传输完成":"Transfer complete"));
        break;
    default:break;
    }
    if(s_ui.message[0])snprintf(v->rows[6],sizeof(v->rows[6]),"%s",s_ui.message);
}
