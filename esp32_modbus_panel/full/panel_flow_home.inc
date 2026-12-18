/* 320 x 240 flow home. Only the background is custom drawn. The existing
 * label pool and animated dots still own all changing meter values. */
#include "panel_flow_art.inc"
static const lv_point_t flow_wires[4][3]={
    /* Lower animation paths end at the badge, clear of the rating text. */
    {{130,56},{184,56},{184,84}},{{130,186},{184,186},{184,174}},
    {{254,186},{200,186},{200,174}},{{254,56},{200,56},{200,84}}
};
static const lv_point_t flow_centers[4]={{102,56},{102,186},{282,186},{282,56}};
static uint8_t flow_sweep[PANEL_HOME_COUNT];
static bool flow_zh;
static unsigned flow_selection;
static void flow_logo(lv_draw_ctx_t *ctx,int x,int y)
{
    panel_indexed_art_t logo=flow_brand_art;
    if(theme==&light)logo.palette=flow_brand_light_palette;
    panel_indexed_art_draw(ctx,&logo,x,y);
}

static void flow_symbol(lv_draw_ctx_t *ctx,const panel_indexed_art_t *source,int x,int y)
{
    panel_indexed_art_t icon=*source;
    if(theme==&light)icon.palette=flow_symbol_light_palette;
    panel_indexed_art_draw(ctx,&icon,x-icon.width/2,y-icon.height/2);
}

static void flow_gauge(lv_draw_ctx_t *ctx,unsigned meter,int x,int y)
{
    const lv_area_t area={x-28,y-28,x+27,y-1};
    lv_area_t clip;
    if(!_lv_area_intersect(&clip,&area,ctx->clip_area))return;
    lv_color_t active=lv_color_hex(theme->energy[meter]);
    lv_color_t empty=lv_color_hex(theme==&light?0xcddbdc:0x384850);
    int stride=lv_area_get_width(ctx->buf_area);
    /* Each sample is x, distance above the baseline, angle and edge coverage. */
    for(unsigned j=0;j<sizeof(flow_quadrant);j+=4){
        const uint8_t *p=flow_quadrant+j;
        int row=y-1-p[1];
        if(row<clip.y1 || row>clip.y2)continue;
        for(unsigned side=0;side<2;side++){
            int col=side?x+27-p[0]:x-28+p[0];
            if(col<clip.x1 || col>clip.x2)continue;
            unsigned angle=side?179-p[2]:p[2];
            lv_color_t *dst=(lv_color_t *)ctx->buf+(row-ctx->buf_area->y1)*stride+(col-ctx->buf_area->x1);
            *dst=lv_color_mix(angle<flow_sweep[meter]?active:empty,*dst,p[3]);
        }
    }
}

static void flow_artwork(lv_draw_ctx_t *ctx)
{
    static const char *const menu[PANEL_FLOW_ITEMS][2]={
        {"Grid","电网"},{"Solar","光伏"},{"Battery","电池"},{"Load","负载"},{"Status","状态"},{"Menu","设置"}};
    static const panel_indexed_art_t *const symbols[]={&flow_grid_art,&flow_pv_art,&flow_battery_art,&flow_load_art};
    if(ctx->clip_area->y1<26){
        flow_logo(ctx,17,5);
        const lv_area_t bt={236,4,251,23},wifi={264,5,285,22};
        wireless_mask(ctx,bluetooth_mask,&bt,home_bluetooth?1:0,theme->text,theme->wireless_off);
        wireless_mask(ctx,wifi_mask,&wifi,home_wifi,theme->text,theme->wireless_off);
        if(home_alarm)panel_indexed_art_draw(ctx,&flow_alarm_art,297,5);
    }
    if(ctx->clip_area->x1<66){
        lv_draw_label_dsc_t t;lv_draw_label_dsc_init(&t);
        t.align=LV_TEXT_ALIGN_CENTER;t.font=&panel_lvgl_body_font;
        for(unsigned i=0;i<PANEL_FLOW_ITEMS;i++){
            int top=31+(int)i*35;
            bool selected=flow_selection==i;
            const lv_area_t cell={0,top,65,top+31},caption={0,top+6,selected && flow_zh?56:64,top+25};
            if(ctx->clip_area->y1>cell.y2 || ctx->clip_area->y2<cell.y1)continue;
            if(selected){
                card_fill(ctx,&cell,theme->selected);
                icon_bar(ctx,0,top+5,3,22,theme->accent);
                if(flow_zh)for(int k=-4;k<=4;k++)
                    icon_bar(ctx,58-LV_ABS(k),top+16+k,2,1,theme->accent);
            }else if(i+1<PANEL_FLOW_ITEMS)icon_bar(ctx,9,top+31,47,1,theme->line);
            t.color=lv_color_hex(selected?theme->accent:theme->detail);
            t.letter_space=flow_zh?2:-1;
            lv_draw_label(ctx,&t,&caption,menu[i][flow_zh],NULL);
        }
    }
    if(ctx->clip_area->x2<74)return;
    for(unsigned i=0;i<4;i++){
        const lv_point_t *p=flow_wires[i];
        const int x=flow_centers[i].x,y=flow_centers[i].y;
        int badge=y<100?90:133;
        const lv_area_t box={x-28,badge,x+27,badge+19};
        card_fill(ctx,&box,flow_selection==i?theme->selected:theme->card);
        icon_bar(ctx,LV_MIN(p[0].x,p[1].x),y,LV_ABS(p[1].x-p[0].x)+1,1,0x208d98);
        icon_bar(ctx,p[1].x,LV_MIN(y,p[2].y),1,LV_ABS(y-p[2].y)+1,0x208d98);
        panel_indexed_art_draw(ctx,&flow_dial_art,x-28,y);
        flow_gauge(ctx,i,x,y);
        flow_symbol(ctx,symbols[i],x,y-12);
    }
    panel_indexed_art_draw(ctx,&flow_device_art,167,82);
    const lv_area_t rating={169,159,214,172};
    card_fill(ctx,&rating,theme->selected);
}
