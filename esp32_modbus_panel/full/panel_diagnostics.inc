#include "panel_rx_trace.h"
/* Rendered only by the LCD owner. No bus transactions or NVS reads here. */
static struct {
    bool pending;
    uint32_t stamp,queue,peak[3],worst,wait,draw,heap,expired;
} key_time;
static atomic_uint last_key_ms;

/* The main task only defers starting a new historical replay. Live reporting,
 * acknowledgements and an in-flight batch are never paused by navigation. */
bool full_ui_cache_flush_due(uint32_t now,uint32_t last_flush)
{
    uint32_t elapsed=now-last_flush;
    if(elapsed<=10000U)return false;
    return elapsed>=15000U || ((int32_t)(now-atomic_load(&last_key_ms))>=1500 && !direct_keys_pending());
}

static bool panel_track_key(uint8_t key,uint32_t stamp,bool press)
{
    bool current=panel_key_current(stamp);
    if(current)atomic_store(&last_key_ms,stamp);
    if(press && !s_blank && s_reveal==PANEL_VISIBLE && key!=DIRECT_KEY_LCD_RESET){
        if(!current)key_time.expired++;
        else if(!key_time.pending){
            key_time.pending=true;
            key_time.stamp=stamp;
            key_time.queue=now_ms()-stamp;
        }
    }
    return current;
}

/* Count the oldest physical press through the next UI pass, even if that
 * press crossed from the home screen to a Modbus view or back. */
static void panel_track_frame(uint32_t started)
{
    if(!key_time.pending)return;
    key_time.pending=false;
    uint32_t now=now_ms(),elapsed=now-key_time.stamp;
    unsigned link=!s_ui_data.wifi_connected?0:s_ui_data.network_online?2:1;
    if(elapsed>key_time.peak[link])key_time.peak[link]=elapsed;
    if(elapsed<=key_time.worst)return;
    key_time.worst=elapsed;
    key_time.wait=key_time.queue;
    key_time.draw=now-started;
    key_time.heap=esp_get_free_heap_size();
}

static const char *parallel_mode_text(bool en,unsigned mode)
{
    static const char *const modes[][2]={{"单机","Single"},{"单相并机","Parallel"},
        {"三相 A","3P A"},{"三相 B","3P B"},{"三相 C","3P C"}};
    return mode<5?modes[mode][en]:"--";
}

static void parallel_view(panel_view_t *v,unsigned page,const panel_snapshot_t *s)
{
    panel_rx_sample_t sample;
    panel_bus_status_sample(&sample);
    const panel_parallel_t *p=&sample.parallel;
    const bool en=v->language_en;
    bool online=panel_online(s) && !s->scanning;
    bool same=parallel_matches(p,s);
    bool mode=same && parallel_fresh(p,0,s->now_ms);
    bool system=mode && parallel_active(p,s->now_ms) && parallel_fresh(p,1,s->now_ms);
    parallel_flags_t f=parallel_flags(p,s);
    const char *title,*sub;
    char ages[64];
#define PAR_ROW(i,...) snprintf(v->rows[i],sizeof(v->rows[i]),__VA_ARGS__)
#define PAR_VAL(i,...) snprintf(v->values[i],sizeof(v->values[i]),__VA_ARGS__)
#define PAR_PAIR(i,zh,eng,text) do{PAR_ROW(i,"%s",en?eng:zh);PAR_VAL(i,"%s",text);}while(0)
    if(page==10){
        title=en?"Parallel overview":"并机概览";
        sub=f.f02?(en?"F02  Bus overvoltage":"F02  母线过压"):
            f.f13?(en?"F13  Negative power":"F13  负功保护"):
            f.conflict?(en?"Mode mismatch":"模式不一致"):
            f.serial?(en?"Parallel ID error":"并机序号异常"):
            f.phase?(en?"Phase missing":"并机缺相"):
            f.version?(en?"Version mismatch":"版本不一致"):
            f.difference?(en?"Check grid / battery":"检查市电 / 电池"):
            same && (p->attempted&1) && !(p->valid&1)?"0045  RX --":
            same && (p->attempted&2) && !(p->valid&2)?"WF_PARA  RX --":
            system?(en?"0045 / 0445   WF_PARA":"本机 0045 / 系统 0445"):
            mode && !p->mode?(en?"Single unit":"单机模式"):
            (en?"System data unavailable":"系统数据未知");
        uint16_t cfg=0;
        bool configured=online && panel_fresh(s,0x141) && panel_value(s,0x141,&cfg);
        PAR_PAIR(0,"面板通信","Panel link",online?(en?"Online":"在线"):(en?"Offline":"中断"));
        PAR_PAIR(1,"设置模式","Configured",configured?parallel_mode_text(en,cfg):"--");
        PAR_PAIR(2,"本机状态","Local mode",mode?parallel_mode_text(en,p->mode):"--");
        PAR_PAIR(3,"系统状态","System mode",system?parallel_mode_text(en,p->system[0]):"--");
        const char *alarm=en?"Alarm":"告警";
        const char *clear=f.complete?(en?"No alarm":"无告警"):"--";
        PAR_PAIR(4,"并机通信","Parallel link",f.link?alarm:clear);
        PAR_PAIR(5,"输出同步","Output sync",f.sync?alarm:(f.link || f.phase || f.version?"--":clear));
        PAR_PAIR(6,"故障 / 告警","Fault / alarm",f.f02?(en?"F02 Bus OV":"F02 母线过压"):
            f.f13?(en?"F13 Reverse":"F13 负功保护"):f.system_fault?(en?"System fault":"系统故障"):f.local_fault?(en?"Local fault":"本机故障"):f.warning?alarm:clear);
        v->fault_rows=(!online?1U:0U)|(f.conflict?12U:0U)|(f.link?16U:0U)|(f.sync?32U:0U)|
            (f.system_fault || f.local_fault?64U:0U);
    }else if(page==11){
        title=en?"Parallel readings":"并机运行参数";
        bool coherent=system && !f.conflict;
        sub=coherent?(en?"System totals / Phase A":"系统合计 / A 相数据"):(en?"System data unavailable":"系统数据未知");
        static const char *const names[][2]={{"本机输出功率","Local output"},{"系统总输出","Total output"},
            {"系统市电功率","Total grid"},{"本机输出电流","Local current"},{"系统 A 相电流","Phase A current"},
            {"系统 A 相功率","Phase A power"},{"系统 A 相电压","Phase A voltage"}};
        for(unsigned i=0;i<7;i++){
            PAR_ROW(i,"%s",names[i][en]);PAR_VAL(i,"--");
            uint16_t raw;
            if(i==0 || i==3){
                uint16_t reg=i?0x59:0x5b;
                if(!online || !panel_fresh(s,reg) || !panel_value(s,reg,&raw))continue;
            }else if(i<=2){
                if(!coherent || !parallel_fresh(p,3,s->now_ms))continue;
                raw=p->total[2-i];
            }else{
                if(!coherent || !parallel_fresh(p,2,s->now_ms))continue;
                raw=p->ac[i==4?1:i==5?3:0];
            }
            int n=(int16_t)raw,mag=n<0?-n:n;
            if(i==3 || i==4)PAR_VAL(i,"%s%d.%02d A",n<0?"-":"",mag/100,mag%100);
            else if(i==6)PAR_VAL(i,"%s%d.%d V",n<0?"-":"",mag/10,mag%10);
            else PAR_VAL(i,"%d W",n*(i?10:1));
        }
    }else{
        title=en?"Parallel RX":"并机通信诊断";
        const exchange_trace_t *x=&sample.status_rx;
        bool current=sample.context==s->context_generation && x->valid && x->address==s->config.address;
        char status[12]="--",load[12]="--";
        uint16_t raw;
        if(current && sample.have_ok)snprintf(status,sizeof(status),"%lus",
            (unsigned long)((int32_t)(s->now_ms-sample.ok_ms)>0?(s->now_ms-sample.ok_ms)/1000U:0U));
        if(panel_value(s,0x5b,&raw))snprintf(load,sizeof(load),"%lus",(unsigned long)((s->now_ms-panel_stamp(s,0x5b))/1000U));
        snprintf(ages,sizeof(ages),en?"Last OK  0042 %s   005B %s":"上次成功  状态 %s   输出 %s",status,load);
        sub=ages;
        char reply[4]="--";
        if(current && x->reply_id)snprintf(reply,sizeof(reply),"%u",x->reply_id);
        PAR_ROW(0,"%s %u    %s %s    %lu 8%c1",en?"ID":"目标",s->config.address,
            en?"Reply":"应答",reply,(unsigned long)s->config.baud,"NEO"[s->config.parity]);
        PAR_ROW(1,"%s %lu   %s %lu",en?"Miss":"未匹配",(unsigned long)(current?sample.unmatched:0),
            en?"TX err":"发送失败",(unsigned long)(current?sample.tx_error:0));
        if(current){
            PAR_ROW(2,"03  %04X x%u   RX %lu B",x->start,x->count,(unsigned long)x->bytes);
            PAR_ROW(3,"%s  %lu s",x->result,(unsigned long)((int32_t)(s->now_ms-x->at_ms)>0?(s->now_ms-x->at_ms)/1000U:0U));
            if(sample.silent){
                PAR_ROW(4,en?"No RX in a row   %lu":"连续无接收   %lu",(unsigned long)sample.silent);
                PAR_ROW(5,"0042  %s     005B  %s",status,load);
            }
            for(unsigned i=0;i<x->head_length && i<sizeof(x->head);i++)
                snprintf(v->rows[4+i/8]+(i%8)*3,4,"%02X ",x->head[i]);
        }
    }
    snprintf(v->title,sizeof(v->title),"%s  %u/3",title,page-9);
    snprintf(v->subtitle,sizeof(v->subtitle),"%s",sub);
#undef PAR_ROW
#undef PAR_VAL
#undef PAR_PAIR
}

#ifdef PANEL_BMS_GATEWAY_ENABLED
static const char *jbd_read_name(unsigned result)
{
    static const char *const codes[]={"--","E1","E2","E3","E4","E5","E6","E7","E8","E9","EA","EB",
                                     "OK","TO","CRC","IO","LATE","RX"};
    return result<sizeof(codes)/sizeof(*codes)?codes[result]:"?";
}
#endif
static void panel_diagnostics_view(panel_view_t *v,unsigned page,const panel_snapshot_t *s,
                                   const direct_ui_data_t *d)
{
    bool en=v->language_en;
    memset(v->rows,0,sizeof(v->rows));
    memset(v->values,0,sizeof(v->values));
    v->selected=-1;
    if(page>=10){parallel_view(v,page,s);return;}
    const char *title=en?"Device health":"设备状态";
    const char *subtitle=FIRMWARE_VERSION;
    const char *prefix="";
    panel_health_t h={0};
    bool known=(page==3 || page==5) && panel_health_read(&h) && h.context==s->context_generation;
#define DIAG_ROW(i,...) snprintf(v->rows[i],sizeof(v->rows[i]),__VA_ARGS__)
    if(page==2){
        const panel_uart_diagnostics_t *u=&s->uart_diagnostics;
        uint64_t n=(uint64_t)u->read_ok+u->read_failed;
        if(n){
            unsigned rate=(unsigned)(1000ULL*u->read_ok/n);
            DIAG_ROW(0,"%s   %s   %u.%u%%",panel_profile_name(panel_effective_profile(s)),
                     en?"Read OK":"读取成功",rate/10,rate%10);
        }else DIAG_ROW(0,"%s  --",en?"Read OK":"读取成功");
        if(u->read_ok)DIAG_ROW(1,"%s  %lu ms",en?"Mean response":"响应均值",(unsigned long)u->response_ms);
        else DIAG_ROW(1,"%s  -- ms",en?"Time":"时间");
        DIAG_ROW(2,"CRC %lu   No RX %lu",(unsigned long)u->crc,(unsigned long)u->no_rx);
        char rssi[16]="--";
        if(d->wifi_connected && d->wifi_rssi_valid)snprintf(rssi,sizeof(rssi),"%d dBm",d->wifi_rssi_dbm);
        DIAG_ROW(3,"Wi-Fi %s   MQTT %s",rssi,d->network_online?"ON":"OFF");
        DIAG_ROW(4,"%s  %lu h   Reset %u",en?"Uptime":"运行",(unsigned long)(esp_timer_get_time()/3600000000LL),(unsigned)esp_reset_reason());
        DIAG_ROW(5,"Heap min   %u KiB",(unsigned)(esp_get_minimum_free_heap_size()/1024));
        DIAG_ROW(6,"Max block   %u KiB",(unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)/1024));
    }else if(page==3){
        title=en?"Battery health":"电池状态";
        subtitle=en?"-- = unavailable":"-- 数据未知";
        const direct_bms_measurement_t *b=&d->bms;
        bool ok=d->bms_online && full_battery_sample_valid(d);
        DIAG_ROW(0,"BMS %s   %s",full_bms_display_name(d->bms_protocol,!en),ok?"ON":"OFF");
        if(d->bms_received)DIAG_ROW(1,"%s  %lu ms",en?"Last sample":"上次数据",(unsigned long)d->bms_age_ms);
        else DIAG_ROW(1,"%s  -- ms",en?"Time":"时间");
        bool alarms=ok && direct_bms_fresh(b,BMS_ALARMS,d->bms_age_ms,5000U);
        bool limits=ok && direct_bms_fresh(b,BMS_LIMITS,d->bms_age_ms,5000U);
        DIAG_ROW(2,"%s %s    %s %s",en?"Alarm":"告警",alarms?(b->warning||b->protection?"!":"OK"):"--",
                 en?"Limits":"限制",limits?"OK":"--");
        unsigned lo=65535,hi=0;
        if(ok && direct_bms_fresh(b,BMS_CELLS,d->bms_age_ms,5000U)){
            for(unsigned i=0;i<32;i++){
                unsigned mv=b->cell_mv[i];
                if(!mv || mv>=0x7fff)continue;
                if(mv<lo)lo=mv;
                if(mv>hi)hi=mv;
            }
        }
        if(ok && b->pylon_system_mv && b->gateway_cell_min_mv){
            lo=b->gateway_cell_min_mv;hi=b->gateway_cell_max_mv;
        }
        if(hi)DIAG_ROW(3,"%u - %u mV   %s %u mV",lo,hi,en?"Diff":"压差",hi-lo);
        else DIAG_ROW(3,"-- mV");
        if(ok)DIAG_ROW(4,"SOC %u%%   SOH %u%%",direct_bms_percent(b,b->soc_percent),direct_bms_percent(b,b->soh_percent));
        else DIAG_ROW(4,"SOC --   SOH --");
        const char *status=!known || h.stop==PANEL_WRITE_IDLE?"--":
            h.stop==PANEL_WRITE_CONFIRMED?"OK":h.stop==PANEL_WRITE_QUEUED?"...":
            h.stop==PANEL_WRITE_REJECTED?"ERR":h.stop==PANEL_WRITE_PROTOCOL_ACCEPTED?"ACK":"?";
        const char *flow=!known?"--":h.flow==PANEL_FLOW_CHARGING?(en?"Charging":"充电中"):
            h.flow==PANEL_FLOW_NOT_CHARGING?(en?"No charge":"未充电"):"--";
        DIAG_ROW(5,"%s  %s / %s",en?"Stop":"停止充电",status,flow);
#ifdef PANEL_BMS_GATEWAY_ENABLED
        /* The 61 field is one ASCII-hex encoded byte in whole percent.
         * 008A is whole percent and 0084 is tenths. Show unscaled decimal
         * register words, without replacing or changing the 3KU stop row. */
        if(!panel_is_3ku(s) && d->usb_mode==PANEL_USB_COLLECTOR){
            const char *tx=d->gateway_analog.soc_hex;
            char bms[6]="--",bat[6]="--";
            uint16_t value,link;
            if(panel_online(s)){
                if(panel_fresh_at_age(s,0x41,2000) && panel_value(s,0x41,&link) && link==2 &&
                   panel_fresh_at_age(s,0x8a,2000) && panel_value(s,0x8a,&value) && value<=1000)
                    snprintf(bms,sizeof(bms),"%u",value);
                if(panel_fresh_at_age(s,0x84,2000) && panel_value(s,0x84,&value) && value<=1000)
                    snprintf(bat,sizeof(bat),"%u",value);
            }
            DIAG_ROW(5,"61 %s   8A %s   84 %s",tx[0]?tx:"--",bms,bat);
        }
        const bool six=panel_profile_same_family(panel_effective_profile(s),PANEL_PROFILE_6KU);
        const bool pylon=d->bms_protocol==PANEL_BMS_PYLON;
        const bool jbd=d->bms_protocol==PANEL_BMS_JBD_A14 && (b->jbd.block || b->jbd.limits);
        if(ok && jbd){
            const direct_jbd_trace_t *j=&b->jbd;
            const bool whole=j->block==JBD_READ_OK;
            const uint16_t *demand=j->demand;
            char run[10]="--";
            if(whole || j->status==JBD_READ_OK)snprintf(run,sizeof(run),"%u",j->run);
            if(whole && j->status==JBD_READ_OK)snprintf(run,sizeof(run),"0/%u",j->run_check);
            DIAG_ROW(1,"10 %s   4 %s   1 %s",jbd_read_name(j->block),jbd_read_name(j->limits),jbd_read_name(j->status));
            DIAG_ROW(2,"1028 %s  MOS %02X  AL %s",run,j->state&0xffU,
                     alarms?(b->warning||b->protection?"!":"OK"):"--");
            if(whole || j->limits==JBD_READ_OK)DIAG_ROW(3,"C %u/%u   D %u/%u",demand[0],demand[1],demand[2],demand[3]);
            else DIAG_ROW(3,"C --/--   D --/--");
            if(j->model[0])DIAG_ROW(0,"V4 %.20s",j->model);
            else if(j->version_result==JBD_READ_OK)
                DIAG_ROW(0,"H%X A%X.%X P%X",j->version[0],j->version[1],j->version[2],j->version[4]);
            else DIAG_ROW(0,"JBD A14  V %s  %lu ms",jbd_read_name(j->version_result),(unsigned long)d->bms_age_ms);
        }
        if(ok && six && (jbd || pylon)){
                char amps[2][9]={"--","--"};
                char cut[8]="--",warn[6]="--";
                uint16_t raw,value;
                if(panel_online(s) && !s->scanning){
                    if(panel_fresh(s,0x41) && panel_value(s,0x41,&raw) && raw==2 &&
                       panel_fresh(s,0x48) && panel_value(s,0x48,&raw) && !(raw&0x40)){
                        for(unsigned k=0;k<2;k++)
                            if(panel_fresh(s,0x19b+k) && panel_value(s,0x19b+k,&raw) && raw<0x7fffU)
                                snprintf(amps[k],sizeof(amps[k]),"%u.%uA",raw/10,raw%10);
                    }
                    if(panel_fresh(s,0x19e) && panel_value(s,0x19e,&raw) &&
                       panel_setting_decode_current(s,0x4120,raw,&value)){
                        if(value==0xfff1)strcpy(cut,"OFF");
                        else if(value<=50)snprintf(cut,sizeof(cut),"%u%%",value);
                    }
                    if(panel_fresh(s,0x49) && panel_value(s,0x49,&raw) && raw!=0xffff)
                        snprintf(warn,sizeof(warn),"%04X",raw);
                }
                DIAG_ROW(4,"SOC %u%%   46 %s   49 %s",direct_bms_percent(b,b->soc_percent),cut,warn);
                if(pylon){
                    if(b->pylon_42.head[0])DIAG_ROW(0,"42 %.20s",b->pylon_42.head);
                    if(limits)DIAG_ROW(1,"RX  C %04X  D %04X  %02X",b->pylon_raw_charge,b->pylon_raw_discharge,b->pylon_raw_flags);
                    else DIAG_ROW(1,"RX  C --  D --  --");
                    DIAG_ROW(3,"6KU  C %s  D %s",amps[0],amps[1]);
                }else if(b->jbd.range>17){
                    DIAG_ROW(1,"FC04 %u OK  19C %s",b->jbd.range,amps[1]);
                }else if(b->jbd.member_result==JBD_READ_OK){
                    DIAG_ROW(1,"ADR %02X 1028 %u  19C %s",b->jbd.member_addr,b->jbd.member_run,amps[1]);
                }else if(b->jbd.member_result){
                    DIAG_ROW(1,"ADR %02X %s  19C %s",b->jbd.member_addr,jbd_read_name(b->jbd.member_result),amps[1]);
                }else if(b->jbd.block==JBD_READ_OK)
                    DIAG_ROW(1,"10 OK  1 %s  19C %s",jbd_read_name(b->jbd.status),amps[1]);
        }
        /* This describes the transmitted frame, not measured current. */
        static const char *const gateway_status[][2]={
            {"--","--"},{"电池数据无效","Battery unavailable"},{"采集模式","Monitor only"},
            {"逆变器未就绪","Inverter not ready"},{"告警未知","Alarms unknown"},
            {"电池告警或保护","Alarm / protection"},{"限值无效","Limits unavailable"},
            {"电压限制","Voltage limit"},{"无充放电许可","No permission"},
            {"只允许充电","Charge only"},{"只允许放电","Discharge only"},
            {"允许充放电","Charge / discharge"},{"发送失败","Failed"}
        };
        _Static_assert(sizeof(gateway_status)/sizeof(*gateway_status)==PANEL_GW_STATUS_COUNT,"Missing gateway status");
        unsigned code=d->gateway_management_status;
        if(code && code<PANEL_GW_STATUS_COUNT){
            prefix=en?"63 TX  ":"63 应答  ";
            subtitle=gateway_status[code][en];
        }
        const char *wire=d->gateway_management;
        if(wire[0])DIAG_ROW(6,"63  C %.4s  D %.4s  %.2s",wire,wire+4,wire+8);
        else DIAG_ROW(6,"Pylon  TX %lu  RX %lu",(unsigned long)d->gateway_pylon_replies,(unsigned long)d->gateway_pylon_queries);
#else
        DIAG_ROW(6,"Pylon  --");
#endif
    }else if(page==4){
        title=en?"Energy estimate":"电量统计";
        subtitle=en?"Day   PV / Load (Wh)   Time":"日期   光伏 / 负载 (Wh)   时间";
        for(unsigned i=0;i<7;i++){
            panel_energy_day_t day;
            const char *label=i?"D-":(en?"Today":"今日");
            char name[16];
            if(i)snprintf(name,sizeof(name),"D-%u",i);
            else snprintf(name,sizeof(name),"%s",label);
            if(panel_energy_get(i,&day))DIAG_ROW(i,"%s   %lu / %lu    %lu:%02lu",name,
                (unsigned long)day.pv_wh,(unsigned long)day.load_wh,
                (unsigned long)day.seconds/3600,(unsigned long)day.seconds/60%60);
            else DIAG_ROW(i,"%s   --",name);
        }
    }else if(page==5){
        title=en?"Last fault":"上次故障";
        subtitle=en?"Battery / Output / Load":"电池 / 输出 / 负载";
        for(unsigned i=0;i<3;i++){
            const panel_fault_point_t *p=&h.point[i];
            const char *name=i==0?(en?"Before":"故障前"):i==1?(en?"Fault":"故障"):(en?"After":"故障后");
            if(!known || !p->present){DIAG_ROW(i*2,"%s   --",name);continue;}
            DIAG_ROW(i*2,"%s   %08lX   %lu s",name,(unsigned long)p->faults,(unsigned long)p->ms/1000);
            char val[3][12]={"--","--","--"};
            for(unsigned k=0;k<2;k++)if(p->valid&(1U<<k))
                snprintf(val[k],sizeof(val[k]),"%u.%u V",p->raw[k]/10,p->raw[k]%10);
            if(p->valid&4)snprintf(val[2],sizeof(val[2]),"%d W",(int16_t)p->raw[2]);
            DIAG_ROW(i*2+1,"%s / %s / %s",val[0],val[1],val[2]);
        }
        DIAG_ROW(6,"%s",en?"RAM   Time since boot":"本次运行时间");
    }else if(page==9){
        title="LCD";
        subtitle="Key max (ms)";
        DIAG_ROW(0,"Wi-Fi OFF   %lu",(unsigned long)key_time.peak[0]);
        DIAG_ROW(1,"Wi-Fi ON / MQTT OFF   %lu",(unsigned long)key_time.peak[1]);
        DIAG_ROW(2,"MQTT ON   %lu",(unsigned long)key_time.peak[2]);
        DIAG_ROW(3,"Queue   %lu   Draw   %lu",(unsigned long)key_time.wait,(unsigned long)key_time.draw);
        DIAG_ROW(4,"Heap   %lu B",(unsigned long)key_time.heap);
        DIAG_ROW(5,"Key timeout   %lu",(unsigned long)key_time.expired);
#if defined(ESP_PLATFORM) && !CONFIG_DIRECT_LCD_GPIO_SPI
        int khz=0;
        spi_device_get_actual_freq(s_lcd,&khz);
        DIAG_ROW(6,"SPI %d MHz   ERR %u",khz/1000,atomic_load(&s_lcd_tx_errors));
#else
        DIAG_ROW(6,"SPI error   %u",atomic_load(&s_lcd_tx_errors));
#endif
    }else{
        panel_runtime_info_t r;
        panel_runtime_info(&r);
        subtitle=r.durable?(en?"Saved":"已保存"):(en?"RAM only":"未保存");
        if(page==6){
            title=en?"Fault history":"历史故障";
            DIAG_ROW(0,"%s",en?"Boot / ID / Code / Uptime":"启动 / 地址 / 故障 / 时间");
            for(unsigned i=0;i<PANEL_HISTORY_FAULTS;i++){
                panel_fault_record_t record;
                if(panel_fault_history(i,&record))
                    DIAG_ROW(i+1,"#%lu  %u  %08lX  %lu s",(unsigned long)record.boot,record.address,
                        (unsigned long)record.point[1].faults,(unsigned long)record.point[1].ms/1000);
                else DIAG_ROW(i+1,"--");
            }
        }else if(page==7){
            title=en?"Boot history":"重启历史";
            for(unsigned i=0;i<r.count;i++)
                DIAG_ROW(i,"#%lu   Reset %u",(unsigned long)(r.boot-i),r.reasons[i]);
        }else{
            title=en?"Task health":"运行状态";
            subtitle=en?"Stack low marks (bytes)":"Stack 最小可用 (B)";
            DIAG_ROW(0,"Main   %lu B",(unsigned long)r.main_stack);
            DIAG_ROW(1,"Bridge   %lu B",(unsigned long)r.bridge_stack);
            if(r.bms_stack)DIAG_ROW(2,"BMS   %lu B",(unsigned long)r.bms_stack);
            else DIAG_ROW(2,"BMS   --");
            DIAG_ROW(3,"Heap   %lu B",(unsigned long)r.heap);
            DIAG_ROW(4,"Max block   %lu B",(unsigned long)r.block);
            DIAG_ROW(5,"UART reset   %u",s->uart_diagnostics.uart_reapplied);
            DIAG_ROW(6,"UART error   %u",s->uart_diagnostics.uart_reapply_failed);
        }
    }
    snprintf(v->title,sizeof(v->title),"%s  %u/%u",title,page+1,PANEL_DIAG_PAGES);
    snprintf(v->subtitle,sizeof(v->subtitle),"%s%s",prefix,subtitle);
    snprintf(v->footer,sizeof(v->footer),"%s",en?"Left / Right   Back":"左右切换诊断  返回退出");
#undef DIAG_ROW
}
