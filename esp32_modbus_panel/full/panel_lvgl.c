#include "panel_lvgl.h"
#include "panel_display_settings.h"
#include "full_ui_bridge.h"
#include "direct_gfx_assets.h"
#include "direct_home.h"
#include "direct_ui_locale.h"
#include "lvgl.h"
#include "panel_home_art.h"
#include "panel_font_codec.h"
#include "panel_catalog.h"
#include "panel_wifi.h"
#include "panel_key_labels.h"
#include <stdio.h>
#include <string.h>

enum { WIDTH=320, HEIGHT=240, ROWS=9, HOME_CARD_WIDTH=94, HOME_CARD_HEIGHT=82,
       SCENE_SETTING_EDITOR=0x101U, SCENE_ALARMS=0x104U, SCENE_DASHBOARD=0x105U,
       SCENE_POWER_ACTION=0x106U, SCENE_UPGRADE_PROGRESS=0x107U, SCENE_FLOW=0x108U };
/* Each palette is shared by the home, controls and energy dashboards. */
enum { FLOW_BG=0x050507, FLOW_TEXT=0xffffff, FLOW_DETAIL=0xd8e5ed, FLOW_GRAY=0xa8bccb,
       FLOW_MINT=0x53edc4, FLOW_SELECT=0x0c3935, FLOW_LINE=0x1b3037, FLOW_SURFACE=0x101f27,
       FLOW_GRID=0x56caff, FLOW_SOLAR=0xffcb50, FLOW_BATTERY=0x53edc4, FLOW_LOAD=0xb4a5ff,
       FLOW_WARNING=0xffce66, FLOW_FAULT=0xff8073, FLOW_CAUTION=0x392710, FLOW_LEAD=0x122832 };
typedef struct { lv_obj_t *card,*label,*value; } row_t;
typedef struct {
    uint32_t bg,card,selected,text,muted,accent,line,warning,header,success;
    uint32_t detail,fault,caution,lead,wireless_off,energy[4];
} theme_t;
static const theme_t dark={
    .bg=FLOW_BG,.card=FLOW_SURFACE,.selected=FLOW_SELECT,.text=FLOW_TEXT,.muted=FLOW_GRAY,
    .accent=FLOW_MINT,.line=FLOW_LINE,.warning=FLOW_WARNING,.header=FLOW_BG,.success=FLOW_BATTERY,
    .detail=FLOW_DETAIL,.fault=FLOW_FAULT,.caution=FLOW_CAUTION,.lead=FLOW_LEAD,.wireless_off=0x515962,
    .energy={FLOW_GRID,FLOW_SOLAR,FLOW_BATTERY,FLOW_LOAD},
};
static const theme_t light={
    .bg=0xffffff,.card=0xffffff,.selected=0xd2f3e8,.text=0x102d32,.muted=0x465e65,
    .accent=0x005f4c,.line=0xb9d2ce,.warning=0x854500,.header=0xffffff,.success=0x00674f,
    .detail=0x1e3b41,.fault=0xb12a30,.caution=0xffeaca,.lead=0xffffff,.wireless_off=0x95aca9,
    .energy={0x006799,0x935300,0x00674f,0x61479f},
};
static const theme_t *theme=&dark;
static lv_obj_t *screen,*title,*subtitle,*page_number,*footer,*marker,*track,*indicator,*qr_box;
static lv_obj_t *dots[4];
static char key_hints[KEY_SLOTS][24];
static row_t rows[ROWS];
static lv_disp_draw_buf_t draw_buffer;
static lv_disp_drv_t driver;
static lv_disp_t *display;
static panel_lvgl_flush_fn write_pixels;
static uint32_t tick_ms;
static uint32_t scene=UINT32_MAX;
static int selection=-1;
static bool waiting,branded_header;
static const onboarding_qr_t *qr_data;
static uint32_t qr_generation;
static int home_wifi=-1;
static bool home_bluetooth;
static bool home_alarm;
static uint8_t home_motion,home_reverse;
static uint32_t home_started[4];
static unsigned product_mode,product_kind;
static void product_tile(lv_draw_ctx_t *ctx,const lv_area_t *area,unsigned index);
static bool bms_overview,bms_live,bms_has_soc;
static unsigned bms_soc;
static unsigned bms_page;
static full_battery_source_t bms_source;
static int wifi_key=-1;
static unsigned wifi_mode;
static bool wifi_zh;
static uint32_t splash_started;
static unsigned splash_elapsed;
#include "panel_device_art.inc"
#include "panel_wireless_icons.inc"
#include "panel_boot_logo.inc"
static void icon_bar(lv_draw_ctx_t *ctx,int x,int y,int w,int h,uint32_t color);
static void card_fill(lv_draw_ctx_t *ctx,const lv_area_t *area,uint32_t color)
{
    int x=area->x1,y=area->y1,w=lv_area_get_width(area),h=lv_area_get_height(area);
    /* The embedded LVGL build uses simple rectangles. Draw corners as spans. */
    icon_bar(ctx,x+3,y,w-6,1,color);
    icon_bar(ctx,x+1,y+1,w-2,2,color);
    icon_bar(ctx,x,y+3,w,h-6,color);
    icon_bar(ctx,x+1,y+h-3,w-2,2,color);
    icon_bar(ctx,x+3,y+h-1,w-6,1,color);
}

static void outline_card(lv_draw_ctx_t *ctx,const lv_area_t *area,uint32_t background,uint32_t border)
{
    card_fill(ctx,area,border);
    if(background!=border){
        const lv_area_t inside={area->x1+1,area->y1+1,area->x2-1,area->y2-1};
        card_fill(ctx,&inside,background);
    }
}
static void wireless_mask(lv_draw_ctx_t *ctx,const uint8_t *mask,const lv_area_t *bounds,
                          int level,uint32_t active,uint32_t inactive)
{
    lv_area_t clip;
    if(!_lv_area_intersect(&clip,bounds,ctx->clip_area))return;
    int width=lv_area_get_width(bounds);
    lv_color_t on=lv_color_hex(active),off=lv_color_hex(inactive);
    /* Blend into the already clipped RGB565 strip like the dial artwork.
     * Avoid setting up a full LVGL rectangle for each icon pixel. */
    int stride=lv_area_get_width(ctx->buf_area);
    for(int row=clip.y1;row<=clip.y2;row++)for(int col=clip.x1;col<=clip.x2;col++){
        unsigned index=(unsigned)((row-bounds->y1)*width+col-bounds->x1);
        unsigned pixel=(mask[index/2]>>(4*(index&1)))&15;
        unsigned alpha=(pixel&3)*85;
        if(!alpha)continue;
        lv_color_t ink=level>=(int)(pixel>>2)?on:off;
        lv_color_t *dst=(lv_color_t *)ctx->buf+(row-ctx->buf_area->y1)*stride+(col-ctx->buf_area->x1);
        *dst=alpha==255?ink:lv_color_mix(ink,*dst,alpha);
    }
}
#if !PANEL_FLOW_ONLY
static void wireless_icons(lv_draw_ctx_t *ctx)
{
    const lv_area_t wifi={270,5,291,22},bluetooth={297,4,312,23};
    wireless_mask(ctx,wifi_mask,&wifi,home_wifi,theme->accent,theme->muted);
    bool light_mode=theme==&light;
    if(light_mode && home_bluetooth){
        const lv_area_t badge={295,3,314,24};
        card_fill(ctx,&badge,theme->accent);
    }
    wireless_mask(ctx,bluetooth_mask,&bluetooth,home_bluetooth?1:0,
                  light_mode?theme->card:theme->accent,light_mode?theme->text:theme->muted);
}
static const lv_point_t wires[4][3]={
    {{102,68},{127,68},{127,82}},{{217,68},{192,68},{192,82}},
    {{102,178},{127,178},{127,162}},{{217,178},{192,178},{192,162}},
};
static const lv_point_t home_cards[4]={{8,35},{218,35},{8,126},{218,126}};
#endif

static uint32_t home_color(unsigned index)
{
    return theme->energy[index];
}

#if !PANEL_FLOW_ONLY
static void home_artwork(lv_draw_ctx_t *ctx)
{
    for(unsigned i=0;i<4;i++){
        const lv_point_t *p=wires[i];
        int left=LV_MIN(p[0].x,p[1].x),top=LV_MIN(p[1].y,p[2].y);
        icon_bar(ctx,left,p[0].y,LV_ABS(p[1].x-p[0].x)+1,2,theme->line);
        icon_bar(ctx,p[1].x,top,2,LV_ABS(p[2].y-p[1].y)+2,theme->line);
        const int x=home_cards[i].x,y=home_cards[i].y;
        const lv_area_t card={x,y,x+HOME_CARD_WIDTH-1,y+HOME_CARD_HEIGHT-1};
        outline_card(ctx,&card,theme->card,theme->line);
        icon_bar(ctx,x+7,y+9,2,12,home_color(i));
    }
    panel_home_art_draw(ctx,102,80);
}
#endif

/* Reuse the shipped, licensed CJK subset. LVGL packs pixels continuously
 * across rows while the legacy atlas padded each row to a whole byte. */
static bool glyph_info(const lv_font_t *font,lv_font_glyph_dsc_t *out,uint32_t ch,uint32_t next)
{
    (void)next;
    if(ch<32){*out=(lv_font_glyph_dsc_t){0};return true;}
    int size=(int)(uintptr_t)font->dsc;
    const direct_gfx_glyph_t *g=panel_font_glyph_info(ch,size);
    *out=(lv_font_glyph_dsc_t){.adv_w=g->advance,.box_w=g->width,.box_h=g->height,
        .ofs_y=size>=24?(g->height==20?2:4):size==12 && g->height==12?2:0,.bpp=4};
    return true;
}

static const uint8_t *glyph_pixels(const lv_font_t *font,uint32_t ch)
{
    if(ch<32)return NULL;
    int size=(int)(uintptr_t)font->dsc;
    const direct_gfx_glyph_t *g=direct_gfx_glyph(ch,size);
    if(g->bpp!=4)return NULL;
    if(!(g->width&1))return g->data;
    uint8_t *packed=(uint8_t *)g->data;
    unsigned count=(unsigned)g->width*g->height;
    unsigned pending=0;
    for(unsigned y=0;y<g->height;y++)for(unsigned x=0;x<g->width;x++){
        unsigned pixel=y*g->width+x;
        const uint8_t *row=g->data+y*g->stride;
        unsigned alpha=(row[x/2]>>(x&1?0:4))&15U;
        if(!(pixel&1))pending=alpha<<4;
        else packed[pixel/2]=(uint8_t)(pending|alpha);
    }
    if(count&1)packed[count/2]=(uint8_t)pending;
    return packed;
}

const lv_font_t panel_lvgl_body_font={.get_glyph_dsc=glyph_info,.get_glyph_bitmap=glyph_pixels,.line_height=20,.dsc=(const void *)16};
static const lv_font_t value_font={.get_glyph_dsc=glyph_info,.get_glyph_bitmap=glyph_pixels,.line_height=28,.dsc=(const void *)24};
static const lv_font_t small_font={.get_glyph_dsc=glyph_info,.get_glyph_bitmap=glyph_pixels,.line_height=20,.dsc=(const void *)12};
static int footer_spacing(const char *text,int width)
{
    lv_point_t extent;
    for(int spacing=0;spacing>-2;spacing--){
        lv_txt_get_size(&extent,text,&panel_lvgl_body_font,spacing,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
        if(extent.x<=width)return spacing;
    }
    return -2;
}
static const lv_font_t headline_font={.get_glyph_dsc=glyph_info,.get_glyph_bitmap=glyph_pixels,.line_height=36,.dsc=(const void *)32};
#if !PANEL_FLOW_ONLY
#include "panel_weather_art.inc"
#else
void panel_lvgl_weather(const panel_weather_snapshot_t *w){(void)w;}
#endif

static lv_area_t wifi_key_area(int i)
{
    int x,y,w;
    if(i<PANEL_WIFI_KEYS){x=8+i%PANEL_WIFI_COLUMNS*31;y=110+i/PANEL_WIFI_COLUMNS*21;w=29;}
    else if(i<PANEL_WIFI_ACTION_FIRST){x=8+(i-PANEL_WIFI_MODE_FIRST)*77;y=87;w=75;}
    else{x=9+(i-PANEL_WIFI_ACTION_FIRST)*101;y=198;w=98;}
    return (lv_area_t){x,y,x+w-1,y+19};
}

static void draw_wifi_keys(lv_draw_ctx_t *ctx)
{
    static const char *const zh[]={"退格","连接","取消"},*const en[]={"Delete","Connect","Cancel"};
    static const char *const modes[]={"abc","ABC","123","#+="};
    const char *chars=panel_wifi_charset(wifi_mode);unsigned count=(unsigned)strlen(chars);
    lv_draw_label_dsc_t text;
    lv_draw_label_dsc_init(&text);text.font=&panel_lvgl_body_font;text.align=LV_TEXT_ALIGN_CENTER;
    for(int i=0;i<PANEL_WIFI_ACTION_FIRST+3;i++){
        if(i<PANEL_WIFI_KEYS && i>=(int)count)continue;
        lv_area_t key=wifi_key_area(i),clip;
        if(!_lv_area_intersect(&clip,&key,ctx->clip_area))continue;
        if(theme==&light && i!=wifi_key)outline_card(ctx,&key,theme->card,theme->line);
        else icon_bar(ctx,key.x1,key.y1,lv_area_get_width(&key),20,i==wifi_key?theme->accent:theme->selected);
        text.color=lv_color_hex(i==wifi_key?theme->bg:theme->text);
        char c[]={i<(int)count?chars[i]:0,0};
        const char *caption=i>=PANEL_WIFI_ACTION_FIRST?(wifi_zh?zh:en)[i-PANEL_WIFI_ACTION_FIRST]:
            i>=PANEL_WIFI_MODE_FIRST?modes[i-PANEL_WIFI_MODE_FIRST]:
            c[0]==' '?(wifi_zh?"空":"_"):c;
        lv_draw_label(ctx,&text,&key,caption,NULL);
        if(i==PANEL_WIFI_MODE_FIRST+(int)wifi_mode)icon_bar(ctx,key.x1+4,key.y2-1,lv_area_get_width(&key)-8,2,theme->warning);
    }
}

/* Paint shared chrome without allocating another pair of retained objects. */
static void splash_draw(lv_draw_ctx_t *ctx)
{
    enum { SWEEP_BAND_WIDTH=6, SWEEP_BANDS=8, SWEEP_WIDTH=SWEEP_BAND_WIDTH*SWEEP_BANDS };
    const int width=panel_boot_logo_art.width,height=panel_boot_logo_art.height;
    const int left=(WIDTH-width)/2,top=(HEIGHT-height)/2;
    const lv_area_t *original_clip=ctx->clip_area;
    const lv_area_t bounds={left,top,left+width-1,top+height-1};
    lv_area_t clip;
    if(!_lv_area_intersect(&clip,original_clip,&bounds))return;

    unsigned elapsed=splash_elapsed;
    unsigned opacity=elapsed<200?elapsed*255/200:
        elapsed>1500?(PANEL_SPLASH_DURATION_MS-elapsed)*255/200:255;
    if(!opacity)return;
    int sweep=elapsed<200?-SWEEP_WIDTH:elapsed>=1100?width:
        (int)((elapsed-200)*(width+SWEEP_WIDTH)/900)-SWEEP_WIDTH;
    bool dark_mode=theme==&dark;
    lv_color_t gray=lv_color_hex(dark_mode?0x58616c:0x9aa8bb);
    uint8_t palette[sizeof(panel_boot_logo_palette)];
    panel_indexed_art_t art=panel_boot_logo_art;
    art.palette=palette;
    int last=clip.x2;
    ctx->clip_area=&clip;
    while(clip.x1<=last){
        int distance=clip.x1-left-sweep;
        int band=LV_CLAMP(0,(distance+SWEEP_BAND_WIDTH-1)/SWEEP_BAND_WIDTH,SWEEP_BANDS);
        clip.x2=band==SWEEP_BANDS?last:LV_MIN(last,left+sweep+band*SWEEP_BAND_WIDTH);
        lv_opa_t color_mix=(SWEEP_BANDS-band)*255/SWEEP_BANDS;
        for(unsigned i=0;i<sizeof(palette);i+=3){
            uint16_t rgb=(uint16_t)(panel_boot_logo_palette[i]|(panel_boot_logo_palette[i+1]<<8));
            lv_color_t target={.full=dark_mode && i<16*3?UINT16_MAX:rgb};
            lv_color_t color=lv_color_mix(target,gray,color_mix);
            palette[i]=(uint8_t)color.full;
            palette[i+1]=(uint8_t)(color.full>>8);
            palette[i+2]=(panel_boot_logo_palette[i+2]*opacity+127)/255;
        }
        panel_indexed_art_draw(ctx,&art,left,top);
        clip.x1=clip.x2+1;
    }
    ctx->clip_area=original_clip;
}

#include "panel_flow_home.inc"

static void chrome_draw(lv_event_t *event)
{
    lv_draw_ctx_t *ctx=lv_event_get_draw_ctx(event);
    if(scene==0x500U){splash_draw(ctx);return;}
    if(scene==SCENE_FLOW){flow_artwork(ctx);return;}
    if(ctx->clip_area->y1<28){
        if(PANEL_FLOW_ONLY || scene!=UI_HOME){
            if(branded_header)flow_logo(ctx,10,4);
            icon_bar(ctx,10,27,300,1,theme->line);
        }else{
            icon_bar(ctx,0,0,320,28,theme->header);
            icon_bar(ctx,0,5,3,18,theme->accent);
        }
    }
    icon_bar(ctx,0,218,320,1,theme->line);
    if(ctx->clip_area->y2>=220){
        lv_draw_label_dsc_t text;
        lv_draw_label_dsc_init(&text);
        text.font=&panel_lvgl_body_font;
        text.align=LV_TEXT_ALIGN_CENTER;
        for(int i=0;i<KEY_SLOTS;i++){
            int left=i*WIDTH/KEY_SLOTS,right=(i+1)*WIDTH/KEY_SLOTS;
            if(!key_hints[i][0] || right<=ctx->clip_area->x1 || left>ctx->clip_area->x2)continue;
            text.color=lv_color_hex(!PANEL_FLOW_ONLY && scene==UI_HOME && i==KEY_LEFT && home_alarm?theme->warning:
                i==KEY_ENTER?theme->accent:theme->muted);
            lv_area_t key={left,220,right-1,239};
            if(i==KEY_ENTER && (PANEL_FLOW_ONLY || scene!=UI_HOME))card_fill(ctx,&key,theme->selected);
            text.letter_space=footer_spacing(key_hints[i],right-left-6);
            lv_draw_label(ctx,&text,&key,key_hints[i],NULL);
        }
    }
#if !PANEL_FLOW_ONLY
    if(scene==UI_HOME){
        weather_home_draw(ctx);
        home_artwork(ctx);
        wireless_icons(ctx);
    }
#endif
    if(scene==UI_BMS && bms_overview){
        panel_indexed_art_draw(ctx,&storage_art,20,62);
        if(bms_has_soc){
            icon_bar(ctx,116,87,184,6,theme->line);
            if(bms_soc)icon_bar(ctx,116,87,(int)(184*bms_soc/100),6,bms_live?theme->accent:theme->muted);
        }
    }
    if(scene==SCENE_SETTING_EDITOR){
        const lv_area_t draft={164,58,311,161};
        outline_card(ctx,&draft,theme->selected,theme->accent);
    }
    if(scene==UI_UPGRADE || scene==SCENE_UPGRADE_PROGRESS){
        bool progress=scene==SCENE_UPGRADE_PROGRESS;
        const lv_area_t card={12,progress?42:72,307,progress?147:191};
        outline_card(ctx,&card,theme->card,theme->line);
        if(progress){
            const lv_area_t power={12,192,307,215};
            outline_card(ctx,&power,theme->card,theme->line);
            icon_bar(ctx,19,198,2,12,theme->warning);
        }
    }
    if(scene==UI_WIFI && wifi_key>=0)draw_wifi_keys(ctx);
}

static void visible(lv_obj_t *obj,bool show)
{
    if(show==lv_obj_has_flag(obj,LV_OBJ_FLAG_HIDDEN)){
        if(show)lv_obj_clear_flag(obj,LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(obj,LV_OBJ_FLAG_HIDDEN);
    }
}

static void fill(lv_obj_t *obj,uint32_t rgb)
{
    lv_color_t color=lv_color_hex(rgb);
    if(lv_obj_get_style_bg_color(obj,0).full!=color.full)lv_obj_set_style_bg_color(obj,color,0);
}

static void background_opacity(lv_obj_t *obj,lv_opa_t opacity)
{
    if(lv_obj_get_style_bg_opa(obj,0)!=opacity)lv_obj_set_style_bg_opa(obj,opacity,0);
}

static void text_font(lv_obj_t *obj,const lv_font_t *font)
{
    if(lv_obj_get_style_text_font(obj,0)!=font)lv_obj_set_style_text_font(obj,font,0);
}

static void text_align(lv_obj_t *obj,lv_text_align_t align)
{
    if(lv_obj_get_style_text_align(obj,0)!=align)lv_obj_set_style_text_align(obj,align,0);
}

static void text_spacing(lv_obj_t *obj,int spacing)
{
    if(lv_obj_get_style_text_letter_space(obj,0)!=spacing)
        lv_obj_set_style_text_letter_space(obj,spacing,0);
}

static void text_long_mode(lv_obj_t *obj,lv_label_long_mode_t mode)
{
    if(lv_label_get_long_mode(obj)!=mode)lv_label_set_long_mode(obj,mode);
}

static void label(lv_obj_t *obj,const char *text,uint32_t rgb)
{
    lv_color_t color=lv_color_hex(rgb);
    if(lv_obj_get_style_text_color(obj,0).full!=color.full)lv_obj_set_style_text_color(obj,color,0);
    if(strcmp(lv_label_get_text(obj),text))lv_label_set_text(obj,text);
}

static void footer_label(const char *text)
{
    int spacing=footer_spacing(text,312);
    lv_point_t extent;
    lv_txt_get_size(&extent,text,&panel_lvgl_body_font,spacing,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
    text_spacing(footer,spacing);
    lv_label_long_mode_t mode=extent.x>312?LV_LABEL_LONG_SCROLL_CIRCULAR:LV_LABEL_LONG_CLIP;
    if(lv_label_get_long_mode(footer)!=mode)lv_label_set_long_mode(footer,mode);
    label(footer,text,theme->muted);
}

static void place(lv_obj_t *obj,int x,int y,int width,int height)
{
    if(lv_obj_get_style_x(obj,0)!=x)lv_obj_set_x(obj,x);
    if(lv_obj_get_style_y(obj,0)!=y)lv_obj_set_y(obj,y);
    if(width>=0 && lv_obj_get_style_width(obj,0)!=width)lv_obj_set_width(obj,width);
    if(height>=0 && lv_obj_get_style_height(obj,0)!=height)lv_obj_set_height(obj,height);
}

static void notice(const char *text)
{
    visible(footer,*text!=0);
    if(*text){
        place(footer,4,198,312,-1);
        text_align(footer,LV_TEXT_ALIGN_CENTER);
        footer_label(text);
    }
}

static void key_caption(unsigned slot,const char *text)
{
    if(strcmp(key_hints[slot],text)){
        snprintf(key_hints[slot],sizeof(key_hints[slot]),"%s",text);
        const lv_area_t cell={slot*WIDTH/KEY_SLOTS,219,(slot+1)*WIDTH/KEY_SLOTS-1,HEIGHT-1};
        lv_obj_invalidate_area(screen,&cell);
    }
}

static void key_codes(const uint8_t keys[KEY_SLOTS],bool zh)
{
    static const char *const captions[][2]={
        {"",""},{"Back","返回"},{"Prev","上一页"},{"Next","下一页"},{"Up","上移"},{"Down","下移"},
        {"Open","进入"},{"Edit","修改"},{"Save","保存"},{"OK","确认"},{"Cancel","取消"},
        {"Send","发送"},{"Scan","扫描"},{"Refresh","刷新"},
        {"Type","输入"},{"Close","关闭"},{"-","减小"},{"+","增大"},
        {"Left","左移"},{"Right","右移"},{"Join","连接"},{"Update","升级"},{"Mode","切换"},{"Del","删除"},
        {"Fast+","快加"},{"Fast-","快减"},{"Info","说明"},{"Prev","上一项"},{"Next","下一项"},
        {"Index","目录"},{"Review","下一步"},{"History","历史"},{"BMS","BMS"},{"<","<"},{"PAR","并机"},
    };
    for(unsigned i=0;i<KEY_SLOTS;i++)key_caption(i,captions[keys[i]][zh]);
}

static lv_obj_t *box(lv_obj_t *parent,int radius)
{
    lv_obj_t *obj=lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_clear_flag(obj,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(obj,LV_OPA_COVER,0);
    lv_obj_set_style_radius(obj,radius,0);
    return obj;
}

static lv_obj_t *text_obj(lv_obj_t *parent,int x,int y,int width)
{
    lv_obj_t *obj=lv_label_create(parent);
    lv_obj_set_style_text_font(obj,&panel_lvgl_body_font,0);
    lv_label_set_long_mode(obj,LV_LABEL_LONG_CLIP);
    lv_obj_set_width(obj,width);
    lv_obj_set_pos(obj,x,y);
    lv_label_set_text(obj,"");
    return obj;
}

static void flush_cb(lv_disp_drv_t *disp,const lv_area_t *area,lv_color_t *pixels)
{
    write_pixels(area->x1,area->y1,lv_area_get_width(area),lv_area_get_height(area),(uint16_t *)pixels);
    lv_disp_flush_ready(disp);
}

static void align_flush(lv_disp_drv_t *disp,lv_area_t *area)
{
    (void)disp;
    /* Two RGB565 pixels form one DMA word. The physical width is even. */
    area->x1&=~1;
    area->x2|=1;
}

static void qr_draw(lv_event_t *event)
{
    int size=qr_data?onboarding_qr_size(qr_data):0;
    if(!size)return;
    lv_draw_ctx_t *ctx=lv_event_get_draw_ctx(event);
    lv_area_t box_area;lv_obj_get_coords(qr_box,&box_area);
    int scale=148/(size+8);
    if(!scale)return;
    int left=box_area.x1+(148-size*scale)/2,top=box_area.y1+(148-size*scale)/2;
    lv_draw_rect_dsc_t ink;lv_draw_rect_dsc_init(&ink);ink.bg_color=lv_color_black();
    for(int y=0;y<size;y++){
        int py=top+y*scale;
        if(py+scale<=ctx->clip_area->y1 || py>ctx->clip_area->y2)continue;
        for(int x=0;x<size;x++)if(onboarding_qr_module(qr_data,x,y)){
            lv_area_t a={left+x*scale,py,left+(x+1)*scale-1,py+scale-1};
            lv_draw_rect(ctx,&ink,&a);
        }
    }
}

static void icon_bar(lv_draw_ctx_t *ctx,int x,int y,int w,int h,uint32_t color)
{
    if(x>ctx->clip_area->x2 || x+w<=ctx->clip_area->x1 ||
       y>ctx->clip_area->y2 || y+h<=ctx->clip_area->y1)return;
    lv_draw_rect_dsc_t ink;lv_draw_rect_dsc_init(&ink);ink.bg_color=lv_color_hex(color);
    lv_area_t area={x,y,x+w-1,y+h-1};lv_draw_rect(ctx,&ink,&area);
}

static void tile_background(lv_draw_ctx_t *ctx,const lv_area_t *a,bool active)
{
    uint32_t border=active?theme->accent:theme->line;
    if(!active && theme==&dark)card_fill(ctx,a,theme->card);
    else outline_card(ctx,a,active?theme->selected:theme->card,border);
}

#include "panel_category_art.inc"
static const panel_indexed_art_t *dashboard_symbol(void)
{
    static const panel_indexed_art_t *const icons[]={&flow_grid_art,&flow_battery_art,&flow_pv_art,
        &flow_battery_art,NULL,NULL,&flow_load_art,NULL};
    return icons[product_kind%8];
}

/* One device portrait plus semantic menu icons. */
static void menu_icon(lv_event_t *event)
{
    unsigned index=(unsigned)(uintptr_t)lv_event_get_user_data(event);
    /* A fine rule separates white surfaces without tinting the data cells. */
    if(theme==&light && (scene==SCENE_DASHBOARD || (scene==SCENE_SETTING_EDITOR && index==1))){
        lv_area_t cell;lv_obj_get_coords(lv_event_get_target(event),&cell);
        lv_draw_ctx_t *ctx=lv_event_get_draw_ctx(event);
        if(scene==SCENE_SETTING_EDITOR)outline_card(ctx,&cell,theme->card,theme->line);
        else if(index==0 || index>2)
            icon_bar(ctx,cell.x1,index==0?cell.y2:cell.y1,lv_area_get_width(&cell),1,theme->line);
    }
    if(scene==SCENE_DASHBOARD && index==0){
        const panel_indexed_art_t *symbol=dashboard_symbol();
        if(symbol && lv_obj_get_style_text_align(rows[0].label,0)==LV_TEXT_ALIGN_LEFT)
            flow_symbol(lv_event_get_draw_ctx(event),symbol,32,75);
        return;
    }
    if(scene==UI_FLOW_STATUS && index<FLOW_STATUS_ITEMS-1){
        lv_area_t a;lv_obj_get_coords(lv_event_get_target(event),&a);
        icon_bar(lv_event_get_draw_ctx(event),a.x1+12,a.y2,276,1,theme->line);
        return;
    }
    if(product_mode<3 && (scene!=UI_MENU || index>=5))return;
    lv_area_t a;lv_obj_get_coords(lv_event_get_target(event),&a);
    lv_draw_ctx_t *ctx=lv_event_get_draw_ctx(event);
    if(product_mode>=3){product_tile(ctx,&a,index);return;}
    tile_background(ctx,&a,selection==(int)index);
    static const panel_indexed_art_t *const icons[]={
        &energy_category_art,&inverter_art,&power_category_art,&alarm_category_art,&system_category_art};
    static const uint8_t *const light_palettes[]={energy_category_light_palette,NULL,
        power_category_light_palette,alarm_category_light_palette,system_category_light_palette};
    panel_indexed_art_t art=*icons[index];
    if(theme==&light && light_palettes[index])art.palette=light_palettes[index];
    int left=a.x1+(lv_area_get_width(&a)-art.width)/2;
    panel_indexed_art_draw(ctx,&art,left,a.y1+(index==1?48:12));
}

bool panel_lvgl_init(uint16_t *buffer,panel_lvgl_flush_fn flush,uint32_t now)
{
    if(!buffer || !flush)return false;
    write_pixels=flush;tick_ms=now;
    lv_init();
    lv_disp_draw_buf_init(&draw_buffer,buffer,NULL,WIDTH*PANEL_LCD_DRAW_ROWS);
    lv_disp_drv_init(&driver);
    driver.hor_res=WIDTH;driver.ver_res=HEIGHT;driver.draw_buf=&draw_buffer;driver.flush_cb=flush_cb;
    driver.rounder_cb=align_flush;
    display=lv_disp_drv_register(&driver);
    if(!display)return false;
    screen=lv_scr_act();
    lv_obj_remove_style_all(screen);
    lv_obj_clear_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
    lv_obj_add_event_cb(screen,chrome_draw,LV_EVENT_DRAW_MAIN,NULL);
    for(unsigned i=0;i<4;i++){
        dots[i]=box(screen,3);lv_obj_set_size(dots[i],5,5);
    }
    title=text_obj(screen,10,3,300);
    subtitle=text_obj(screen,14,29,292);
    page_number=text_obj(screen,242,3,68);
    lv_obj_set_style_text_align(page_number,LV_TEXT_ALIGN_RIGHT,0);
    footer=text_obj(screen,4,220,312);
    for(unsigned i=0;i<ROWS;i++){
        rows[i].card=box(screen,2);
        lv_obj_add_event_cb(rows[i].card,menu_icon,LV_EVENT_DRAW_MAIN,(void *)(uintptr_t)i);
        rows[i].label=text_obj(rows[i].card,10,0,280);
        rows[i].value=text_obj(rows[i].card,204,0,84);
        lv_obj_set_style_text_align(rows[i].value,LV_TEXT_ALIGN_RIGHT,0);
    }
    marker=box(screen,2);track=box(screen,2);indicator=box(track,2);
    qr_box=box(screen,6);lv_obj_set_size(qr_box,148,148);lv_obj_set_pos(qr_box,10,49);
    fill(qr_box,0xffffff);
    lv_obj_add_event_cb(qr_box,qr_draw,LV_EVENT_DRAW_MAIN,NULL);
    return true;
}

static row_t *place_row(unsigned i,int x,int y,int w,int h)
{
    row_t *r=&rows[i];
    visible(r->card,true);
    place(r->card,x,y,w,h);
    if(lv_obj_get_style_border_width(r->card,0))lv_obj_set_style_border_width(r->card,0,0);
    if(lv_label_get_long_mode(r->label)!=LV_LABEL_LONG_DOT)lv_label_set_long_mode(r->label,LV_LABEL_LONG_DOT);
    return r;
}

static void apply_row(unsigned i,int x,int y,int w,int h,const char *left,const char *right,bool active)
{
    if(!*left && !*right){visible(rows[i].card,false);return;}
    row_t *r=place_row(i,x,y,w,h);
    bool battery=scene==UI_BMS;
    bool soc=battery && bms_overview && i==1;
    /* A changing serial trace has no artwork under the text. Paint its
     * background in the same strip as the new glyphs, even on inactive rows. */
    bool trace=scene==UI_GATEWAY_WIRING && i>=3;
#ifdef PANEL_BMS_VOLTAGE_TEST
    if(scene==UI_GATEWAY_WIRING && i>0)trace=true;
#endif
    bool caution=scene==SCENE_ALARMS || scene==SCENE_POWER_ACTION;
    fill(r->card,active?(caution?theme->caution:theme->selected):trace?theme->bg:theme->card);
    background_opacity(r->card,active || trace?LV_OPA_COVER:LV_OPA_TRANSP);
    text_font(r->label,&panel_lvgl_body_font);
    text_spacing(r->label,0);
    text_align(r->label,(*right || trace || (battery && i!=0) || scene==UI_HOME)?
               LV_TEXT_ALIGN_LEFT:LV_TEXT_ALIGN_CENTER);
    text_long_mode(r->value,LV_LABEL_LONG_CLIP);
    text_font(r->value,soc?&headline_font:&panel_lvgl_body_font);
    text_spacing(r->value,0);
    text_align(r->value,LV_TEXT_ALIGN_RIGHT);
    lv_point_t size;lv_txt_get_size(&size,right,&panel_lvgl_body_font,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
    int value_width=*right?size.x+4:0;
    int value_limit=scene==UI_HELP?w*2/3:w/2;
    if(scene==UI_BMS_PROTOCOL && value_width>value_limit){
        /* Reserve the measured caption plus a gap, then use the free space
         * for the inverter readback and the independent gateway state. */
        lv_txt_get_size(&size,left,&panel_lvgl_body_font,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
        const int room=w-24-size.x-8;
        if(room>value_limit)value_limit=room;
    }
    if(value_width>value_limit)value_width=value_limit;
    if(soc)value_width=114;
    int label_y=(h-(int)lv_font_get_line_height(&panel_lvgl_body_font))/2;
    int value_y=(h-(int)lv_font_get_line_height(soc?&headline_font:&panel_lvgl_body_font))/2;
    place(r->label,12,label_y,w-24-value_width,-1);
    place(r->value,w-12-value_width,value_y,value_width,-1);
    uint32_t ink=active?theme->accent:theme->text;
    label(r->label,left,battery && i==0?(bms_live?theme->accent:theme->warning):ink);
    label(r->value,right,active?theme->accent:theme->text);
}

static void marker_width(void *obj,int32_t width){lv_obj_set_width(obj,width);}
static void indicator_x(void *obj,int32_t x){lv_obj_set_x(obj,x);}

static void animate(lv_obj_t *obj,lv_anim_exec_xcb_t exec,int from,int to,uint32_t time,bool repeat)
{
    lv_anim_del(obj,exec);
    lv_anim_t animation;lv_anim_init(&animation);
    lv_anim_set_var(&animation,obj);lv_anim_set_exec_cb(&animation,exec);
    lv_anim_set_values(&animation,from,to);lv_anim_set_time(&animation,time);
    if(repeat)lv_anim_set_repeat_count(&animation,LV_ANIM_REPEAT_INFINITE);
    else lv_anim_set_path_cb(&animation,lv_anim_path_ease_out);
    lv_anim_start(&animation);
}

static bool counter_text(const char *s)
{
    bool digit=false,slash=false;
    for(;*s;s++){
        if(*s>='0' && *s<='9')digit=true;
        else if(*s=='/')slash=true;
        else if(*s!=' ')return false;
    }
    return digit && slash;
}

static void base(uint32_t next,bool light_mode,const char *heading,const char *hint)
{
    const theme_t *palette=light_mode?&light:&dark;
    if(theme!=palette)lv_obj_invalidate(screen);
    theme=palette;
    if(scene!=next){
        /* Screen-level artwork can change outside any retained label/card. */
        lv_obj_invalidate(screen);
        scene=next;selection=-1;qr_generation=UINT32_MAX;
        home_motion=0;
        lv_anim_del(marker,NULL);lv_anim_del(indicator,NULL);waiting=false;
        for(unsigned i=0;i<4;i++)visible(dots[i],false);
        visible(qr_box,false);
    }
    fill(screen,theme->bg);
    text_font(title,next==SCENE_FLOW?&small_font:&panel_lvgl_body_font);
    if(next!=SCENE_DASHBOARD)text_spacing(subtitle,0);
    if((!PANEL_FLOW_ONLY && next==UI_HOME) || next==SCENE_FLOW){
        text_font(subtitle,&panel_lvgl_body_font);
        visible(page_number,false);
        if(next==SCENE_FLOW){
            place(title,169,155,46,-1);
            text_align(title,LV_TEXT_ALIGN_CENTER);
            label(title,heading,theme->accent);
        }else{
            place(title,10,3,72,-1);
            text_align(title,LV_TEXT_ALIGN_LEFT);
            label(title,heading,theme->text);
        }
        place(subtitle,next==SCENE_FLOW?64:136,3,next==SCENE_FLOW?157:130,-1);
        text_align(subtitle,next==SCENE_FLOW?LV_TEXT_ALIGN_CENTER:LV_TEXT_ALIGN_RIGHT);
        return;
    }
    place(subtitle,14,29,292,-1);
    text_align(subtitle,LV_TEXT_ALIGN_CENTER);
    char header[96];snprintf(header,sizeof(header),"%s",heading);
    char *counter=strrchr(header,' ');
    const char *number=NULL;
    if(counter && counter_text(counter+1)){*counter++=0;number=counter;}
    if(counter_text(hint)){number=hint;hint="";}
    visible(page_number,number!=NULL);
    if(number)label(page_number,number,theme->accent);
    /* Keep the full title width for long diagnostic and translated names. */
    lv_point_t extent;
    lv_txt_get_size(&extent,header,&panel_lvgl_body_font,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
    bool brand=extent.x<=220;
    if(brand!=branded_header){
        branded_header=brand;
        const lv_area_t area={10,4,41,23};lv_obj_invalidate_area(screen,&area);
    }
    place(title,number?50:10,3,number?220:300,-1);
    text_align(title,LV_TEXT_ALIGN_CENTER);
    label(title,header,theme->text);
    if(next!=SCENE_DASHBOARD){
        text_font(subtitle,&panel_lvgl_body_font);
        label(subtitle,hint,theme->muted);
    }
}

static void layout(unsigned count,int top,int pitch,int selected,bool result,bool busy)
{
    for(unsigned i=count;i<ROWS;i++)visible(rows[i].card,false);
    int marker_row=result?2:selected;
    visible(marker,marker_row>=0);
    if(marker_row>=0){
        place(marker,10,top+pitch*marker_row+4,-1,pitch-10);
        fill(marker,theme->accent);
        if(selection!=marker_row)animate(marker,marker_width,7,3,120,false);
    }
    selection=marker_row;
    visible(track,busy);
    if(busy){
        place(track,10,218,300,1);fill(track,theme->line);
        if(!waiting)place(indicator,0,0,60,1);
        fill(indicator,theme->accent);
        if(!waiting)animate(indicator,indicator_x,0,240,850,true);
    }else if(waiting)lv_anim_del(indicator,indicator_x);
    waiting=busy;
}

#include "panel_product_ui.inc"

void panel_lvgl_show_modbus(const panel_view_t *v)
{
    product_begin(v->setting_groups?3:v->detail_groups?4:v->detail_dashboard?2:
        (v->setting_list || v->setting_editor) && !v->result?1:0,v->illustration);
    bool power_action=v->power_action && !v->result;
    uint32_t next=power_action?SCENE_POWER_ACTION:v->detail_dashboard?SCENE_DASHBOARD:v->alarm_list?SCENE_ALARMS:
        0x100U+v->setting_editor+2U*v->result;
    base(next,v->theme_light,v->title,v->subtitle);
    bool has_notice=v->footer_notice && !v->result && v->footer[0];
    notice(has_notice && !v->detail_dashboard?v->footer:"");
    key_codes(v->key_labels,!v->language_en);
    if(power_action){product_power_action(v);return;}
    if(v->setting_groups || v->detail_groups){product_gallery(v);return;}
    if(v->detail_dashboard){product_dashboard(v,has_notice);return;}
    if(v->alarm_list){
        layout(7,0,20,-1,false,false);
        apply_row(0,8,52,304,27,v->rows[0],"",v->alert);
        visible(rows[1].card,false);
        if(v->alert)label(rows[0].label,v->rows[0],theme->warning);
        for(unsigned i=2;i<7;i++){
            if(!v->rows[i][0]){visible(rows[i].card,false);continue;}
            bool historical=(v->stale_rows&(1U<<i))!=0;
            bool fault=(v->fault_rows&(1U<<i))!=0;
            apply_row(i,8,83+(int)(i-2)*26,304,23,v->rows[i],"",false);
            text_align(rows[i].label,LV_TEXT_ALIGN_LEFT);
            label(rows[i].label,v->rows[i],historical?theme->muted:theme->text);
            if(v->alert || historical){
                uint32_t color=historical?theme->line:
                    fault?theme->fault:theme->warning;
                lv_obj_set_style_border_side(rows[i].card,LV_BORDER_SIDE_LEFT,0);
                lv_obj_set_style_border_color(rows[i].card,lv_color_hex(color),0);
                lv_obj_set_style_border_width(rows[i].card,3,0);
            }
        }
        return;
    }
    if(v->setting_editor && !v->result){product_editor(v,has_notice);return;}
    if(v->result){
        layout(6,54,23,-1,false,false);
        apply_row(0,10,53,300,23,v->rows[0],"",false);
        if(v->rows[0][0])product_fit(rows[0].label,v->rows[0],&panel_lvgl_body_font,276);
        apply_row(1,10,78,300,23,v->rows[1],v->values[1],false);
        apply_row(2,10,106,300,38,v->rows[2],"",true);
        if(v->alert)fill(rows[2].card,theme->caution);
        label(rows[2].label,v->rows[2],v->alert?theme->warning:theme->success);
        for(unsigned i=3;i<6;i++)apply_row(i,10,148+(int)(i-3)*23,300,22,v->rows[i],"",false);
        visible(marker,true);
        place(marker,10,113,3,24);fill(marker,v->alert?theme->warning:theme->success);
        return;
    }
    if(v->setting_list){product_parameter(v,has_notice);return;}
    unsigned count=7;
    while(count && !v->rows[count-1][0] && !v->values[count-1][0])count--;
    int pitch=count<=5?28:has_notice?20:23;
    for(unsigned i=0;i<count;i++){
        bool result=v->result && i==2;
        apply_row(i,10,54+(int)i*pitch,300,pitch-3,v->rows[i],v->values[i],v->selected==(int)i || result);
        if(v->stale_rows&(1U<<i)){
            label(rows[i].label,v->rows[i],theme->muted);label(rows[i].value,v->values[i],theme->muted);
        }
        if(v->fault_rows&(1U<<i))label(rows[i].value,v->values[i],theme->fault);
        if(result && v->alert)label(rows[i].label,v->rows[i],theme->warning);
    }
    layout(count,54,pitch,v->selected,v->result,v->activity_frame!=0);
    if(v->result && v->alert)fill(marker,theme->warning);
}

static row_t *home_row(unsigned index,int x,int y,int width,int height)
{
    row_t *row=place_row(index,x,y,width,height);
    background_opacity(row->card,LV_OPA_TRANSP);
    /* The flow meters compute their final spacing in flow_label. Resetting
     * it here dirties compact readings on every unrelated key press. */
    if(scene!=SCENE_FLOW || index==8)text_spacing(row->label,0);
    text_long_mode(row->value,LV_LABEL_LONG_CLIP);
    if(scene!=SCENE_FLOW)text_spacing(row->value,0);
    return row;
}

static void home_text(unsigned index,int x,int y,int width,const char *text,const lv_font_t *font,uint32_t color)
{
    row_t *row=home_row(index,x,y,width,20);
    text_font(row->label,font);
    text_align(row->label,LV_TEXT_ALIGN_CENTER);
    place(row->label,0,0,width,-1);
    label(row->label,text,color);
    label(row->value,"",theme->text);
}

static void home_history_mark(char text[16])
{
    size_t length=strlen(text);
    if(length<15){text[length]='*';text[length+1]=0;}
}

#include "panel_flow_layout.inc"

static void home_flow(const direct_ui_state_t *u,const direct_ui_data_t *d,const panel_home_readings_t *readings)
{
    direct_home_values_t value;
    if(readings)memset(&value,0,sizeof(value));
    else direct_home_values(d,&value);
    char *const power[]={value.grid_power,value.pv_power,value.battery_power,value.load_power};
    char *const voltage[]={value.grid_voltage,value.pv_voltage,value.battery_voltage,value.load_voltage};
    bool active[]={d->run.ACInWatt!=0,d->run.Ppv!=0,value.battery_watts!=0,d->run.OutputWatt!=0};
    bool reverse[]={d->run.ACInWatt<0,false,value.battery_state==DIRECT_HOME_CHARGING,d->run.OutputWatt>=0};
    unsigned available[PANEL_HOME_COUNT],fresh[PANEL_HOME_COUNT];
    for(unsigned i=0;i<PANEL_HOME_COUNT;i++){
        available[i]=d->dsp_online || d->dsp_display_held?PANEL_HOME_POWER|PANEL_HOME_VOLTAGE:0;
        fresh[i]=d->dsp_online?available[i]:0;
        if(!readings)continue;
        const panel_home_meter_t *meter=&readings->meter[i];
        available[i]=meter->available;fresh[i]=meter->fresh;
        if(available[i]&PANEL_HOME_POWER)direct_home_format_power(power[i],meter->watts);
        else strcpy(power[i],"--W");
        if(available[i]&PANEL_HOME_VOLTAGE)snprintf(voltage[i],16,"%u.%uV",meter->decivolts/10U,meter->decivolts%10U);
        else strcpy(voltage[i],"--V");
        active[i]=meter->watts!=0;
        reverse[i]=i==PANEL_HOME_GRID?meter->watts<0:i==PANEL_HOME_LOAD && meter->watts>=0;
    }
    unsigned battery=PANEL_HOME_BATTERY;
    if(readings){
        active[battery]=active[battery] && readings->battery_direction!=0;
        reverse[battery]=readings->battery_direction<0;
        if(available[battery]&PANEL_HOME_SOC)
            snprintf(value.battery_soc,sizeof(value.battery_soc),"%u%%",readings->battery_soc);
        else strcpy(value.battery_soc,"--%");
    }
    bool direct=full_battery_source(d)==FULL_BATTERY_DIRECT;
    bool direct_online=direct && d->bms_online;
    bool direct_only=readings?direct_online && !(fresh[battery]&PANEL_HOME_POWER):direct && !d->dsp_online;
    if(direct_only){
        unsigned soc=direct_bms_percent(&d->bms,d->bms.soc_percent);
        snprintf(value.battery_power,sizeof(value.battery_power),"%u%%",soc>100?100:soc);
        snprintf(value.battery_voltage,sizeof(value.battery_voltage),"%u.%uV",
            (unsigned)(d->bms.voltage_10mv/100),(unsigned)(d->bms.voltage_10mv/10%10));
        available[battery]=PANEL_HOME_POWER|PANEL_HOME_VOLTAGE;
        fresh[battery]=d->bms_online?available[battery]:0;
        active[battery]=false;
    }else if(direct_online){
        snprintf(value.battery_soc,sizeof(value.battery_soc),"%u%%",direct_bms_percent(&d->bms,d->bms.soc_percent));
        available[battery]|=PANEL_HOME_SOC;fresh[battery]|=PANEL_HOME_SOC;
    }
    bool all_live=d->dsp_online,any_live=d->dsp_online,history=d->dsp_display_held;
    if(readings){
        all_live=true;any_live=false;history=false;
        for(unsigned i=0;i<PANEL_HOME_COUNT;i++){
            all_live=all_live && (fresh[i]&(PANEL_HOME_POWER|PANEL_HOME_VOLTAGE))==(PANEL_HOME_POWER|PANEL_HOME_VOLTAGE);
            any_live=any_live || fresh[i];
            unsigned old=available[i]&~fresh[i];
            if(old&PANEL_HOME_POWER)home_history_mark(power[i]);
            if(old&PANEL_HOME_VOLTAGE)home_history_mark(voltage[i]);
            if(old&PANEL_HOME_SOC)home_history_mark(value.battery_soc);
            if(old){history=true;all_live=false;}
        }
    }
    const bool flow=panel_home_is_flow(d->home_focus);
    if(flow && readings){
        unsigned old=readings->current_available&~readings->current_fresh;
        if(direct_only)old&=~(1U<<PANEL_HOME_BATTERY);
        history|=old!=0;
        unsigned currents=readings->current_fresh;
        if(direct_only)currents|=1U<<PANEL_HOME_BATTERY;
        all_live=all_live && !history && currents==(1U<<PANEL_HOME_COUNT)-1 &&
                 (direct_only || (fresh[battery]&PANEL_HOME_SOC));
        any_live|=readings->current_fresh!=0;
    }
#if !PANEL_FLOW_ONLY
    char status[48];
    const char *state=all_live?(d->language_zh?"实时":"Live"):
        any_live?(d->language_zh?"部分实时":"Partial live"):
        history?(d->language_zh?"上次数据":"Last data"):(d->language_zh?"等待数据":"Waiting");
    if(d->clock_valid)snprintf(status,sizeof(status),"%s %02d:%02d",state,d->hour,d->minute);
    else snprintf(status,sizeof(status),"%s",state);
#endif
    if(flow){
        char rating[16];
        flow_rating(rating,readings?readings->rated_watts:0);
        base(SCENE_FLOW,d->theme_light,rating,"");
    }
#if !PANEL_FLOW_ONLY
    else base(UI_HOME,d->theme_light,d->language_zh?"能源概览":"Energy",status);
#endif
    layout(ROWS,0,20,-1,false,false);
    uint8_t motion=0,directions=0;
    for(unsigned i=0;i<4;i++){
        bool power_live=(fresh[i]&PANEL_HOME_POWER)!=0;
        if(power_live && !d->ota_busy && active[i])motion|=(uint8_t)(1U<<i);
        if(reverse[i])directions|=(uint8_t)(1U<<i);
    }
    unsigned restart=motion & (~home_motion | (home_reverse^directions));
    for(unsigned i=0;i<4;i++)if(restart&(1U<<i))home_started[i]=tick_ms;
    home_motion=motion;home_reverse=directions;
    if(flow){
        flow_layout(u,d,readings,power,voltage,value.battery_soc,direct_only,available,fresh,all_live,any_live,history);
        return;
    }
#if !PANEL_FLOW_ONLY
    const char *const cn[]={"电网","光伏","电池","负载"},*const en[]={"Grid","Solar","Battery","Load"};
    int wifi=direct_home_wifi_level(d);
    if(wifi!=home_wifi || d->bluetooth_connected!=home_bluetooth){
        const lv_area_t icons={270,3,314,25};lv_obj_invalidate_area(screen,&icons);
        home_wifi=wifi;home_bluetooth=d->bluetooth_connected;
    }
    label(subtitle,status,all_live?theme->success:any_live || history?theme->warning:theme->muted);
    const int power_width=HOME_CARD_WIDTH-8;
    for(unsigned i=0;i<4;i++){
        const int x=home_cards[i].x,y=home_cards[i].y;
        const char *name=d->language_zh?cn[i]:en[i];
        bool power_live=(fresh[i]&PANEL_HOME_POWER)!=0;
        if(power_live && i==PANEL_HOME_GRID && active[i])
            name=reverse[i]?(d->language_zh?"电网馈电":"Grid out"):(d->language_zh?"电网取电":"Grid in");
        if(power_live && i==PANEL_HOME_BATTERY && active[i])
            name=reverse[i]?(d->language_zh?"电池充电":"Charge"):(d->language_zh?"电池放电":"Discharge");
        row_t *row=home_row(i,x,y,HOME_CARD_WIDTH,HOME_CARD_HEIGHT);
        text_font(row->label,&panel_lvgl_body_font);
        text_align(row->label,LV_TEXT_ALIGN_LEFT);
        place(row->label,13,5,HOME_CARD_WIDTH-20,-1);
        label(row->label,name,theme->muted);
        const lv_font_t *power_font=d->language_zh && product_text_width(power[i],&value_font,0)<=power_width?
            &value_font:&panel_lvgl_body_font;
        text_font(row->value,power_font);
        text_align(row->value,LV_TEXT_ALIGN_CENTER);
        place(row->value,4,d->language_zh?28:32,power_width,-1);
        uint32_t power_color=power_live?theme->text:
            readings && (available[i]&PANEL_HOME_POWER)?theme->warning:theme->muted;
        label(row->value,power[i],power_color);

        char detail[40];
        if(i==2 && !direct_only && strcmp(value.battery_soc,"--%"))
            snprintf(detail,sizeof(detail),"%s  %s",voltage[i],value.battery_soc);
        else snprintf(detail,sizeof(detail),"%s",voltage[i]);
        uint32_t detail_color=readings && (available[i]&~fresh[i]&(PANEL_HOME_VOLTAGE|PANEL_HOME_SOC))?
            theme->warning:theme->muted;
        home_text(i+4,x+5,y+57,HOME_CARD_WIDTH-10,detail,&small_font,detail_color);
    }
    home_alarm=full_inverter_alarm_active(d);
    bool legend=readings && history;
    const char *device=home_alarm?(d->language_zh?"查看告警":"View alarms"):
        legend?(d->language_zh?"* 上次数据":"* Last data"):direct_only?(d->language_zh?(d->bms_online?"电池已连接":"电池已断联"):
        (d->bms_online?"Battery online":"Battery offline")):(d->language_zh?"逆变器":"Inverter");
    char focus[32];
    if(!home_alarm && !legend && d->home_focus==1){
        if(d->energy_valid)snprintf(focus,sizeof(focus),"PV %lu.%02lu kWh",
            (unsigned long)d->today_pv_wh/1000,(unsigned long)d->today_pv_wh/10%100);
        else snprintf(focus,sizeof(focus),"PV -- kWh");
        device=focus;
    }else if(!home_alarm && !legend && d->home_focus==2 && value.battery_soc[0]){
        snprintf(focus,sizeof(focus),"SOC %.12s",value.battery_soc);
        device=focus;
    }
    home_text(8,105,191,110,device,&panel_lvgl_body_font,home_alarm || legend?theme->warning:theme->muted);
#endif
}

static const char *localized(const char *text,bool zh,char out[128])
{return direct_ui_translate(text,zh,out,128);}

static void upgrade_text(unsigned index,int x,int y,int width,const char *text,
                         const lv_font_t *font,lv_text_align_t align,uint32_t color)
{
    if(!*text){visible(rows[index].card,false);return;}
    row_t *row=home_row(index,x,y,width,lv_font_get_line_height(font));
    product_fit(row->label,text,font,width);
    text_align(row->label,align);
    place(row->label,0,0,width,-1);
    label(row->label,text,color);
    label(row->value,"",theme->text);
}

static void upgrade_progress(const direct_ui_state_t *u,const direct_ui_data_t *d,const direct_ui_view_t *v)
{
    bool zh=d->language_zh;
    unsigned progress=LV_MIN(d->ota.progress,100);
    char percent[5],transferred[32]="",text[128];
    snprintf(percent,sizeof(percent),"%u%%",progress);
    if(d->ota.total)snprintf(transferred,sizeof(transferred),"%lu / %lu B",
        (unsigned long)d->ota.received,(unsigned long)d->ota.total);
    upgrade_text(0,26,56,168,localized(v->rows[0],zh,text),&panel_lvgl_body_font,LV_TEXT_ALIGN_LEFT,theme->text);
    upgrade_text(1,190,48,104,percent,&headline_font,LV_TEXT_ALIGN_RIGHT,theme->accent);
    upgrade_text(2,26,85,268,localized(v->rows[1],zh,text),&panel_lvgl_body_font,LV_TEXT_ALIGN_LEFT,theme->muted);
    visible(track,true);
    place(track,26,113,268,10);fill(track,theme->line);
    place(indicator,0,0,268*progress/100,10);fill(indicator,theme->accent);
    upgrade_text(3,26,125,268,transferred,&small_font,LV_TEXT_ALIGN_RIGHT,theme->muted);
    upgrade_text(4,14,155,104,zh?"固件版本":"Version",&panel_lvgl_body_font,LV_TEXT_ALIGN_LEFT,theme->muted);
    upgrade_text(5,119,155,187,v->rows[3][0]?v->rows[3]:"--",&panel_lvgl_body_font,LV_TEXT_ALIGN_RIGHT,theme->text);
    bool confirming=!strcmp(v->rows[6],"Stop this firmware transfer?");
    bool detail=confirming || (u->message[0] && strcmp(v->rows[6],v->rows[4])) ||
        !strcmp(v->rows[6],"Waiting for target Boot") || !strcmp(v->rows[6],"Waiting for target response");
    upgrade_text(6,14,173,292,detail?localized(v->rows[6],zh,text):"",&panel_lvgl_body_font,
                 LV_TEXT_ALIGN_CENTER,confirming?theme->warning:theme->muted);
    upgrade_text(7,24,194,272,localized(v->rows[4],zh,text),&panel_lvgl_body_font,LV_TEXT_ALIGN_CENTER,theme->warning);
}

static void upgrade_catalog(const direct_ui_state_t *u,const direct_ui_data_t *d,const direct_ui_view_t *v)
{
    bool zh=d->language_zh,ready=v->rows[1][0]!=0;
    upgrade_text(0,14,39,106,zh?"当前版本":"Installed",&panel_lvgl_body_font,LV_TEXT_ALIGN_LEFT,theme->muted);
    upgrade_text(1,120,39,186,v->rows[0],&panel_lvgl_body_font,LV_TEXT_ALIGN_RIGHT,theme->text);
    upgrade_text(2,26,79,186,ready?(zh?"可用固件":"Available firmware"):"",
                 &panel_lvgl_body_font,LV_TEXT_ALIGN_LEFT,theme->muted);
    upgrade_text(3,214,79,80,v->rows[1],&panel_lvgl_body_font,LV_TEXT_ALIGN_RIGHT,theme->muted);
    upgrade_text(4,26,ready?101:116,268,v->rows[2],&panel_lvgl_body_font,
                 ready?LV_TEXT_ALIGN_LEFT:LV_TEXT_ALIGN_CENTER,ready?theme->accent:theme->text);
    upgrade_text(5,26,126,268,v->rows[3],&panel_lvgl_body_font,LV_TEXT_ALIGN_LEFT,theme->muted);
    for(unsigned i=0;i<2;i++)
        upgrade_text(6+i,26,148+(int)i*19,268,v->rows[4+i],&panel_lvgl_body_font,LV_TEXT_ALIGN_LEFT,theme->muted);
    bool alert=u->message[0] || d->ota.state==OTA_STATE_FAILED || d->ota.state==OTA_STATE_ROLLED_BACK;
    uint32_t status_color=alert?theme->warning:d->ota.state==OTA_STATE_SUCCEEDED?theme->success:theme->muted;
    upgrade_text(8,8,196,304,v->rows[6],&panel_lvgl_body_font,LV_TEXT_ALIGN_CENTER,status_color);
}

static void battery_row(unsigned row,int x,int y,int width,int height,const char *text,bool live)
{
    char name[96];snprintf(name,sizeof(name),"%s",text);
    char *value=strchr(name,':');
    if(value){*value++=0;while(*value==' ')value++;}
    apply_row(row,x,y,width,height,name,value?value:"",false);
    if(value && !live)label(rows[row].value,value,theme->muted);
}

static void show_local(const direct_ui_state_t *u,const direct_ui_data_t *d,
                       const direct_ui_view_t *v,const onboarding_qr_t *q,
                       const char *pin,bool has_wifi,bool bound)
{
    char a[128],b[128],keys[128]="";
    if(u->message[0])snprintf(keys,sizeof(keys),"%s",localized(u->message,d->language_zh,a));
    if(u->page==UI_HOME){
        home_flow(u,d,NULL);
        return;
    }
    if(u->page==UI_UPGRADE){
        uint32_t next=d->ota_busy?SCENE_UPGRADE_PROGRESS:UI_UPGRADE;
        bool entering=scene!=next;
        base(next,d->theme_light,localized(v->title,d->language_zh,a),"");
        if(entering)layout(0,0,20,-1,false,false);
        if(d->ota_busy)upgrade_progress(u,d,v);
        else upgrade_catalog(u,d,v);
        return;
    }
    if(u->page==UI_BMS){
        unsigned page=full_battery_page(u,d);
        full_battery_source_t source=full_battery_source(d);
        bool overview=!page && source!=FULL_BATTERY_NONE;
        bool live=source!=FULL_BATTERY_NONE && d->bms_online;
        bool has_soc=source!=FULL_BATTERY_NONE;
        unsigned soc=direct_bms_percent(&d->bms,d->bms.soc_percent);
        if(soc>100)soc=100;
        if(overview!=bms_overview || source!=bms_source || page!=bms_page){
            const lv_area_t content={0,28,WIDTH-1,217};
            lv_obj_invalidate_area(screen,&content);
        }else if(overview && (live!=bms_live || soc!=bms_soc || has_soc!=bms_has_soc)){
            const lv_area_t gauge={116,87,299,92};
            lv_obj_invalidate_area(screen,&gauge);
        }
        bms_source=source;bms_page=page;
        bms_overview=overview;bms_live=live;bms_soc=soc;bms_has_soc=has_soc;
        if(overview){
            base(UI_BMS,d->theme_light,v->title,"");
            layout(8,0,20,-1,false,false);
            apply_row(0,10,30,300,21,v->rows[0],"",false);
            battery_row(1,104,52,206,34,v->rows[3],bms_live);
            for(unsigned i=0;i<3;i++)
                battery_row(i+2,104,96+(int)i*24,206,22,v->rows[i==2?4:i+1],bms_live);
            for(unsigned i=0;i<3;i++)
                battery_row(i+5,10,163+(int)i*18,300,19,v->rows[i+5],bms_live);
            return;
        }
    }
    if(u->page==UI_PHONE_SETUP){
        base(UI_PHONE_SETUP,d->theme_light,d->language_zh?"连接辰烁 App":"Connect CSERGY App",
             d->language_zh?"扫描设备二维码":"Scan the device QR code");
        layout(7,0,20,-1,false,false);
        bool ready=q && q->ready;
        bool pin_ready=pin && strlen(pin)==6 && strspn(pin,"0123456789")==6;
        if(qr_data!=q || (q && qr_generation!=q->generation)){
            qr_data=q;qr_generation=q?q->generation:0;lv_obj_invalidate(qr_box);
        }
        visible(qr_box,ready);
        apply_row(0,162,50,148,25,d->language_zh?"1 打开手机 App":"1 Open the App","",false);
        apply_row(1,162,82,148,25,has_wifi?(d->language_zh?"2 添加设备":"2 Add device"):
                  (d->language_zh?"2 配网并添加":"2 Set up Wi-Fi"),"",false);
        apply_row(2,162,114,148,25,d->language_zh?"电站 PIN":"Station PIN","",false);
        apply_row(3,162,145,148,26,pin_ready?pin:"--","",true);
        apply_row(4,162,176,148,21,bound?(d->language_zh?"已绑定":"Device linked"):
                  (d->language_zh?"可稍后设置":"Set up later"),"",false);
        snprintf(b,sizeof(b),"SN %s",d->sn&&d->sn[0]?d->sn:"--");
        apply_row(5,10,199,300,19,b,"",false);
        const char *notice=pin_ready?(d->language_zh?"请手动输入 PIN":"Enter PIN"):
            d->sn && d->sn[0]?(d->language_zh?"未配置配对码":"PIN not ready"):
            (d->language_zh?"缺少设备身份":"Missing ID");
        apply_row(6,10,89,148,36,ready?"":notice,"",false);
        apply_row(7,10,128,148,31,ready||pin_ready?"":d->language_zh?"可用面板配网":"Use panel Wi-Fi","",false);
        return;
    }
    if(u->page==UI_WIFI){
        base(UI_WIFI,d->theme_light,v->title,"");
        int next=u->editing?(v->selected&63):-1;
        unsigned mode=u->editing?(unsigned)v->selected>>PANEL_WIFI_MODE_SHIFT:0;
        bool changed=mode!=wifi_mode || d->language_zh!=wifi_zh;
        if(next<0 || wifi_key<0 || changed){
            if(next!=wifi_key || changed){const lv_area_t body={0,28,WIDTH-1,217};lv_obj_invalidate_area(screen,&body);}
        }else if(next!=wifi_key){
            lv_area_t old=wifi_key_area(wifi_key),current=wifi_key_area(next);
            lv_obj_invalidate_area(screen,&old);lv_obj_invalidate_area(screen,&current);
        }
        wifi_key=next;wifi_mode=mode;wifi_zh=d->language_zh;
        if(u->editing){
            layout(3,0,20,-1,false,false);
            apply_row(0,10,29,300,19,keys[0]?keys:v->rows[0],"",false);
            apply_row(1,10,48,300,19,v->rows[1],"",false);
            apply_row(2,10,67,300,19,v->rows[2],"",false);
        }else{
            for(unsigned i=0;i<5;i++)apply_row(i,10,39+(int)i*34,300,31,v->rows[i],"",v->selected==(int)i);
            layout(5,39,34,v->selected,false,false);
        }
        return;
    }
    if(u->page==UI_HELP && u->detail_page){
        base(0x200U+u->detail_page,d->theme_light,d->language_zh?"屏幕对比测试":"LCD contrast test",
             u->detail_page==2?"B · INV ON":"A · INV OFF");
        layout(ROWS,0,20,-1,false,false);
        for(unsigned i=0;i<8;i++){
            apply_row(i,10+(int)i*38,76,34,35," ","",false);
            unsigned c=255*i/7;fill(rows[i].card,(c<<16)|(c<<8)|c);
            background_opacity(rows[i].card,LV_OPA_COVER);
        }
        static const uint32_t rgb[]={0xff0000,0x00ff00,0x0000ff};
        for(unsigned i=0;i<3;i++){
            visible(dots[i],true);place(dots[i],10+(int)i*101,116,93,12);
            fill(dots[i],rgb[i]);
            background_opacity(dots[i],LV_OPA_COVER);
        }
        apply_row(8,10,135,300,36,"0123456789  52.4 V","",true);
        return;
    }
    if(u->page==UI_MENU || u->page==UI_SUBMENU){
        bool main=u->page==UI_MENU;
        unsigned count=main?direct_ui_menu_count():direct_ui_submenu_count(u->menu_selected);
        unsigned per=main?5:6,start=u->selected/per*per;
        unsigned shown=count>start?count-start:0;
        if(shown>per)shown=per;
        const char *heading=main?"System menu":direct_ui_menu_name(u->menu_selected);
        snprintf(b,sizeof(b),"%u / %u",count?u->selected+1:0,count);
        base(main?UI_MENU:0x300U+u->menu_selected,d->theme_light,localized(heading,d->language_zh,a),b);
        if(main){
            int previous=selection;
            layout(5,0,20,-1,false,false);
            static const char *const en_names[]={"Live data","Inverter","Power","Alarms","Extras"};
            static const int left[]={128,10,221,128,221},top[]={35,35,35,125,125};
            for(unsigned i=0;i<5;i++){
                bool active=u->selected==i,large=i==1;
                int width=large?112:89,height=large?174:84;
                const char *name=d->language_zh?localized(direct_ui_menu_name(i),true,a):en_names[i];
                product_tile_label(i,left[i],top[i],width,height,2,large?11:57,width-4,
                                   name,true,active,previous);
            }
            selection=u->selected;
            return;
        }
        int selected=(int)(u->selected-start),pitch=main?32:27;
        for(unsigned i=0;i<shown;i++){
            const char *entry=main?direct_ui_menu_name(start+i):direct_ui_submenu_name(u->menu_selected,start+i);
            apply_row(i,10,51+(int)i*pitch,300,pitch-3,localized(entry,d->language_zh,a),">",selected==(int)i);
        }
        layout(shown,51,pitch,selected,false,false);
        return;
    }
    base(u->page,d->theme_light,localized(v->title,d->language_zh,a),"");
    int selected=u->page==UI_FACTORY?3:v->selected;
    unsigned count=ROWS;
    while(count && !v->rows[count-1][0])count--;
    int pitch=u->page==UI_WEATHER || count>6?23:28;
    if(count>7 || (keys[0] && count>6))pitch=20;
    if(u->page==UI_FLOW_STATUS)pitch=46;
    for(unsigned i=0;i<ROWS;i++){
        snprintf(a,sizeof(a),"%s",localized(v->rows[i],d->language_zh,b));
        char *value=NULL;
        if(u->page==UI_FLOW_STATUS || u->page==UI_BMS || u->page==UI_BMS_PROTOCOL || u->page==UI_GATEWAY_WIRING || u->page==UI_APPEARANCE ||
           u->page==UI_TIME || u->page==UI_HELP || u->page==UI_WEATHER){
            value=strchr(a,':');
            if(value){*value++=0;while(*value==' ')value++;}
        }
        apply_row(i,10,31+(int)i*pitch,300,pitch-(u->page==UI_FLOW_STATUS?4:1),a,value?value:"",selected==(int)i);
        if(u->page==UI_FLOW_STATUS && i==FLOW_ALARMS && full_inverter_alarm_active(d))
            label(rows[i].value,value?value:"",theme->warning);
    }
    layout(count,31,pitch,selected,false,false);
}

static void local_keys(const direct_ui_state_t *u,const direct_ui_data_t *d,const direct_ui_view_t *v)
{
    bool connected=u->page==UI_WIFI || u->page==UI_WEATHER || (u->page==UI_UPGRADE && !d->ota_busy);
    if(connected)key_codes(v->key_labels,d->language_zh);
    else{
        const char *hints[KEY_SLOTS];direct_ui_key_hints(u,d,hints);
        for(unsigned i=0;i<KEY_SLOTS;i++){
            const char *hint=hints[i]?hints[i]:"";
            if(u->page==UI_HOME && !panel_home_is_flow(d->home_focus) && i==KEY_LEFT && home_alarm){
                key_caption(i,d->language_zh?"有告警":"Alarm!");
                continue;
            }
            if(!strcmp(hint,"--"))hint="";
            if(!d->language_zh){
                if(!strcmp(hint,"Confirm"))hint="OK";
                else if(!strcmp(hint,"Overview"))hint="Home";
                else if(!strcmp(hint,"Settings"))hint="Setup";
            }
            char text[128];
            key_caption(i,localized(hint,d->language_zh,text));
        }
    }
}

void panel_lvgl_pairing_popup(bool shown,uint32_t pin,bool light_mode,bool chinese)
{
    static lv_obj_t *popup;
    static lv_obj_t *code;
    if(!shown){
        if(popup)lv_obj_del(popup);
        popup=NULL;
        return;
    }
    if(!display)return;
    const theme_t *colors=light_mode?&light:&dark;
    if(!popup){
        popup=box(lv_disp_get_layer_top(display),12);
        place(popup,26,52,268,136);
        fill(popup,colors->card);
        lv_obj_set_style_border_width(popup,2,0);
        lv_obj_set_style_border_color(popup,lv_color_hex(colors->accent),0);
        lv_obj_t *heading=text_obj(popup,4,12,256);
        text_align(heading,LV_TEXT_ALIGN_CENTER);
        label(heading,chinese?"蓝牙配对":"Bluetooth pairing",colors->text);
        code=text_obj(popup,4,40,256);
        text_align(code,LV_TEXT_ALIGN_CENTER);
        text_font(code,&headline_font);
        lv_obj_t *help=text_obj(popup,4,80,256);
        text_align(help,LV_TEXT_ALIGN_CENTER);
        label(help,chinese?"在手机配对窗口输入此 PIN":"Enter this PIN on your phone",colors->text);
        lv_obj_t *cancel=text_obj(popup,4,108,256);
        text_align(cancel,LV_TEXT_ALIGN_CENTER);
        label(cancel,chinese?"按返回取消":"Press Back to cancel",colors->muted);
    }
    char digits[7];
    snprintf(digits,sizeof(digits),"%06lu",(unsigned long)(pin%1000000U));
    label(code,digits,colors->accent);
}

void panel_lvgl_show_home(const direct_ui_state_t *u,const direct_ui_data_t *d,const panel_home_readings_t *readings)
{
    product_begin(0,0);
    home_flow(u,d,readings);
    local_keys(u,d,NULL);
    notice("");
}

void panel_lvgl_show_local(const direct_ui_state_t *u,const direct_ui_data_t *d,
                           const direct_ui_view_t *v,const onboarding_qr_t *q,
                           const char *pin,bool has_wifi,bool bound)
{
    product_begin(0,0);
    show_local(u,d,v,q,pin,has_wifi,bound);
    local_keys(u,d,v);
    if(u->message[0] && (u->page==UI_APPEARANCE || u->page==UI_TIME || u->page==UI_FACTORY ||
       (!u->editing && u->page==UI_WIFI))){
        char text[128];
        notice(localized(u->message,d->language_zh,text));
    }else notice("");
}

void panel_lvgl_splash(bool light_mode)
{
    base(0x500U,light_mode,"","");
    notice("");
    layout(0,0,20,-1,false,false);
    splash_started=tick_ms;splash_elapsed=0;
    lv_obj_invalidate(screen);
}

void panel_lvgl_request_repaint(void)
{
    if(screen)lv_obj_invalidate(screen);
}

void panel_lvgl_refresh(uint32_t now,bool redraw)
{
    if(!display)return;
    lv_tick_inc(now-tick_ms);tick_ms=now;
    if(scene==0x500U){
        unsigned elapsed=now-splash_started;
        if(elapsed>PANEL_SPLASH_DURATION_MS)elapsed=PANEL_SPLASH_DURATION_MS;
        if(elapsed!=splash_elapsed){
            splash_elapsed=elapsed;
            int x=(WIDTH-panel_boot_logo_art.width)/2,y=(HEIGHT-panel_boot_logo_art.height)/2;
            const lv_area_t logo={x,y,x+panel_boot_logo_art.width-1,y+panel_boot_logo_art.height-1};
            lv_obj_invalidate_area(screen,&logo);
        }
    }
    if((!PANEL_FLOW_ONLY && scene==UI_HOME) || scene==SCENE_FLOW){
        for(unsigned i=0;i<4;i++){
            bool moving=(home_motion&(1U<<i))!=0;
            visible(dots[i],moving);
            if(!moving)continue;
#if PANEL_FLOW_ONLY
            const lv_point_t *p=flow_wires[i];
#else
            const lv_point_t *p=scene==SCENE_FLOW?flow_wires[i]:wires[i];
#endif
            int horizontal=LV_ABS(p[1].x-p[0].x);
            int length=horizontal+LV_ABS(p[2].y-p[1].y);
            int distance=(int)(((now-home_started[i])/32U)%(unsigned)(length+1));
            int edge=LV_MIN(distance,length-distance);
            if(home_reverse&(1U<<i))distance=length-distance;
            int x=p[0].x+(p[1].x>p[0].x?1:-1)*LV_MIN(distance,horizontal);
            int y=p[1].y+(p[2].y>p[1].y?1:-1)*LV_MAX(0,distance-horizontal);
            place(dots[i],x-2,y-2,5,5);
            fill(dots[i],scene==SCENE_FLOW?theme->accent:home_color(i));
            background_opacity(dots[i],(lv_opa_t)(LV_MIN(edge,5)*51));
        }
    }
    if(redraw)lv_obj_invalidate(screen);
    lv_timer_handler();
    /* Key feedback is rendered on the current task pass. */
    lv_refr_now(display);
}
