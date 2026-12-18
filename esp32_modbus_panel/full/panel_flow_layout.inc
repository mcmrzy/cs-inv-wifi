/* Use the existing 16 px digits and 12 px units on one baseline. */
static const lv_font_t *flow_face(uint32_t ch)
{
    return ch=='k' || ch=='W' || ch=='%'?&small_font:&panel_lvgl_body_font;
}

static bool flow_metrics(const lv_font_t *font,lv_font_glyph_dsc_t *out,uint32_t ch,uint32_t next)
{
    (void)font;
    const lv_font_t *face=flow_face(ch);
    if(!glyph_info(face,out,ch,next))return false;
    if(face==&small_font)out->ofs_y++;
    return true;
}

static const uint8_t *flow_pixels(const lv_font_t *font,uint32_t ch)
{
    (void)font;
    return glyph_pixels(flow_face(ch),ch);
}

static const lv_font_t flow_meter_font={
    .get_glyph_dsc=flow_metrics,.get_glyph_bitmap=flow_pixels,.line_height=20
};

static void flow_label(lv_obj_t *obj,int x,int y,int width,const char *text,uint32_t color,const lv_font_t *font)
{
    int spacing=0;
    while(spacing>-2 && product_text_width(text,font,spacing)>width)spacing--;
    text_font(obj,font);text_align(obj,LV_TEXT_ALIGN_CENTER);text_spacing(obj,spacing);
    place(obj,x,y,width,-1);
    label(obj,text,color);
}

static void flow_power(char out[16],int32_t watts,bool old)
{
    unsigned n=watts<0?(unsigned)-(int64_t)watts:(unsigned)watts;
    if(n<1000)direct_home_format_power(out,watts);
    else{
        unsigned tenth=(n+50U)/100U;
        snprintf(out,16,"%s%u.%ukW",watts<0?"-":"",tenth/10,tenth%10);
    }
    if(old)home_history_mark(out);
}

static void flow_rating(char out[16],unsigned watts)
{
    if(!watts)strcpy(out,"--");
    else if(watts%1000)flow_power(out,(int32_t)watts,false);
    else snprintf(out,16,"%ukW",watts/1000);
}

static void flow_clock(const direct_ui_data_t *d,char out[48])
{
    static const char *const days[2][7]={
        {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"},
        {"周日","周一","周二","周三","周四","周五","周六"}
    };
    static const unsigned offsets[]={0,3,2,5,0,3,5,1,4,6,2,4};
    if(!d->clock_valid || d->month<1 || d->month>12 || d->year<1){
        strcpy(out,"----/--/--  --:--");return;
    }
    unsigned year=d->year-(d->month<3);
    unsigned weekday=(year+year/4-year/100+year/400+offsets[d->month-1]+d->day)%7;
    snprintf(out,48,"%04d/%02d/%02d  %02d:%02d  %s",d->year,d->month,d->day,d->hour,d->minute,days[d->language_zh][weekday]);
}

static void flow_layout(const direct_ui_state_t *u,const direct_ui_data_t *d,const panel_home_readings_t *r,
                        char *const power[],char *const volts[],const char *soc,bool direct_only,
                        const unsigned available[],const unsigned fresh[],bool all_live,bool any_live,bool history)
{
    bool zh=d->language_zh;
    bool alarm=full_inverter_alarm_active(d);
    int wifi=direct_home_wifi_level(d);
    if(flow_selection!=u->selected || flow_zh!=zh){
        for(unsigned i=0;i<PANEL_FLOW_ITEMS;i++){
            if(flow_zh==zh && i!=flow_selection && i!=u->selected)continue;
            int top=31+(int)i*35;
            const lv_area_t cell={0,top,65,top+31};
            lv_obj_invalidate_area(screen,&cell);
        }
        for(unsigned i=0;i<4;i++)if(i==flow_selection || i==u->selected){
            int x=flow_centers[i].x,y=flow_centers[i].y<100?90:133;
            const lv_area_t badge={x-28,y,x+27,y+19};lv_obj_invalidate_area(screen,&badge);
        }
        flow_selection=u->selected;flow_zh=zh;
    }
    if(home_wifi!=wifi || home_bluetooth!=d->bluetooth_connected || home_alarm!=alarm){
        const lv_area_t icons={215,0,319,25};lv_obj_invalidate_area(screen,&icons);
        home_wifi=wifi;home_bluetooth=d->bluetooth_connected;home_alarm=alarm;
    }
    const uint32_t amber=theme->warning;
    const char *status=alarm?(zh?"有告警":"Alarm!"):history?(zh?"* 上次数据":"* Last data"):
        all_live?(zh?"上下选择  确认进入":"Up/Down   OK"):any_live?(zh?"数据不全":"Partial"):(zh?"等待数据":"Waiting");
    label(subtitle,status,alarm?theme->fault:history?amber:theme->muted);
    for(unsigned i=0;i<4;i++){
        bool left=i<2,top=i==0 || i==3,battery=i==PANEL_HOME_BATTERY;
        int x=flow_centers[i].x,y=flow_centers[i].y;
        unsigned old=available[i]&~fresh[i];
        bool current_valid=r && (r->current_available&(1U<<i));
        bool current_live=r && (r->current_fresh&(1U<<i));
        int current=current_valid?r->deciamps[i]:0;
        if(battery && direct_only){
            int ma=d->bms.current_10ma;
            current=(ma+(ma<0?-5:5))/10;
            current_valid=true;current_live=d->bms_online;
        }
        char amps[20]="--A",badge[16]="--";
        if(current_valid){
            unsigned n=current<0?0U-(unsigned)current:(unsigned)current;
            snprintf(amps,sizeof(amps),"%s%u.%uA%s",current<0?"-":"",n/10,n%10,current_live?"":"*");
        }
        row_t *detail=home_row(i,left?131:202,y-21,52,42);
        flow_label(detail->label,0,top?0:21,52,volts[i],old&PANEL_HOME_VOLTAGE?amber:theme->detail,&small_font);
        flow_label(detail->value,0,top?21:3,52,amps,current_valid && !current_live?amber:theme->detail,&small_font);

        bool power_old=(old&PANEL_HOME_POWER)!=0;
        if(r && (available[i]&PANEL_HOME_POWER) && !(battery && direct_only))
            flow_power(power[i],r->meter[i].watts,power_old);
        const char *main_value=battery && !direct_only?soc:power[i];
        bool main_old=battery && !direct_only?(old&PANEL_HOME_SOC)!=0:power_old;
        unsigned rating=r?(i==PANEL_HOME_SOLAR?r->pv_max_watts:r->rated_watts):0;
        flow_rating(badge,rating);
        /* SOC and the load percentage register are not power measurements. */
        unsigned sweep=0;
        if(rating && (fresh[i]&PANEL_HOME_POWER) && !(battery && direct_only)){
            int32_t w=r->meter[i].watts;
            unsigned magnitude=w<0?0U-(unsigned)w:(unsigned)w;
            sweep=magnitude>=rating?180U:(magnitude*180U+rating/2U)/rating;
        }
        if(flow_sweep[i]!=sweep){
            flow_sweep[i]=(uint8_t)sweep;
            const lv_area_t arc={x-28,y-28,x+27,y-1};
            lv_obj_invalidate_area(screen,&arc);
        }
        row_t *meter=home_row(4+i,x-28,top?y+1:133,56,top?54:76);
        /* The lower arc is narrower than its bounding box. Keep a 4 px inset
         * and use the compact digits for long signed and historical values. */
        bool compact=product_text_width(main_value,&flow_meter_font,-1)>48;
        flow_label(meter->label,4,top?1:55,48,main_value,main_old && theme==&dark?FLOW_WARNING:FLOW_TEXT,
                   compact?&small_font:&flow_meter_font);
        flow_label(meter->value,1,top?33:0,54,badge,flow_selection==i?theme->accent:theme->muted,
                   &flow_meter_font);
    }
    char clock[48];flow_clock(d,clock);
    home_text(8,69,218,249,clock,&panel_lvgl_body_font,theme->detail);
}
