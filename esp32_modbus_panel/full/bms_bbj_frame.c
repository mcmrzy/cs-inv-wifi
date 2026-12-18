#include "bms_bbj_frame.h"
#include "direct_protocol.h"
#include <string.h>

bool bms_bbj_find_response(const unsigned char *bytes,size_t count,
                           size_t *offset,size_t *length)
{
    if(!bytes || !offset || !length)return false;
    for(size_t i=0;i<count;i++){
        if(count-i<7)break;
        const uint8_t *frame=bytes+i;
        if(frame[0]!=0x7c || frame[3]!=0x80 || frame[4]!=1)continue;
        size_t n=7U+(size_t)(frame[5]|((uint16_t)frame[6]<<8));
        /* Strict summary validation also checks the CRC, cell/temperature
         * counts, full pack_info and scaled value ranges. The seven-byte
         * query echo has no pack_info and cannot pass this check. */
        if(n>256 || n>count-i)continue;
        uint8_t summary[DIRECT_BMS_SUMMARY_SIZE];
        if(!direct_bms_encode_summary_7c(frame,n,summary))continue;
        *offset=i;*length=n;return true;
    }
    return false;
}

#ifdef PANEL_BMS_GATEWAY_ENABLED
static void bbj_temperatures(const uint8_t *raw,unsigned count,direct_bms_measurement_t *sample)
{
    unsigned n[3]={0},sum[3]={0},high[3]={0},low[3]={255,255,255};
    bool invalid[3]={false};
    for(unsigned i=0;i<count;i++,raw+=2){
        /* Only the four documented BBJ V1.6 channel tags are understood.
         * Ambient is not a substitute for the PCB or cell sensor. */
        if(raw[1]&0x9f)return;
        if(raw[1]==0x20)continue;
        unsigned k=raw[1]==0?0:raw[1]==0x60?1:2;
        unsigned t=raw[0];
        if(t>165){invalid[k]=true;continue;} /* NTC table ends at 125 C, offset 40 */
        ++n[k];sum[k]+=t;
        if(t>high[k])high[k]=t;
        if(t<low[k])low[k]=t;
    }
    for(unsigned k=0;k<3;k++){
        if(!n[k] || invalid[k])continue;
        /* Pylon uses 2731 + Celsius*10. Average before rounding. */
        sample->gateway_temp_dk[k][0]=2331+(10*sum[k]+n[k]/2)/n[k];
        sample->gateway_temp_dk[k][1]=2331+10*high[k];
        sample->gateway_temp_dk[k][2]=2331+10*low[k];
    }
}

void bms_bbj_gateway_sample(const uint8_t *frame,size_t length,
                            direct_bms_measurement_t *sample,uint32_t stamp)
{
    /* BBJ V1.6 pack_info follows both variable-length arrays. Never copy
     * these vendor bits to the unrelated L10 summary alarm fields. */
    sample->valid_groups=BMS_PACK|BMS_CELLS;
    sample->pack_ms=sample->cells_ms=stamp;
    sample->gateway_alarm_words=false;
    sample->gateway_pack_info=false;
    memset(sample->gateway_temp_dk,0,sizeof(sample->gateway_temp_dk));
    if(!frame || length<72 || !frame[7] || frame[7]>16)return;
    const size_t tc=8U+2U*frame[7];
    if(frame[tc]>16 || tc+1U+2U*frame[tc]+61U!=length)return;
    const uint8_t *p=frame+length-61;
    sample->gateway_cycles=p[28]|((uint16_t)p[29]<<8);
    sample->gateway_pack_info=true;
    /* NTC, AFE acquisition or AFE communication fault: samples may be held. */
    if(!(p[16]&0x1c))bbj_temperatures(frame+tc+1,frame[tc],sample);
    if((p[19]&0xfe) || p[24] || p[25] || p[26] || p[27])return;
    uint16_t warning=(p[16]&0x10)?0x0010:0; /* AFE communication */
    uint16_t protection=(p[16]|p[17]|p[18]|p[19])?0x0008:0;
    /* In order: cell and pack OV/UV, charge/discharge OC, charge and
     * discharge cell OT/UT, ambient OT/UT, MOS OT/UT and PCB OT/UT. */
    static const uint16_t bits[16]={
        0x2000,0x1000,0x8000,0x4000,0x0040,0x0020,0x0800,0x0400,
        0x0800,0x0400,0,0,0x0200,0,0,0
    };
    for(unsigned i=0;i<16;i++){
        unsigned level=(p[20+i/4]>>(2*(i%4)))&3U;
        if(!level)continue;
        if(level==3 || !bits[i])return; /* unknown is never all-clear */
        if(level==2 || i==4 || i==5)protection|=bits[i];
        else warning|=bits[i];
    }
    sample->warning=warning;
    sample->protection=protection;
    sample->gateway_alarm_words=true;
    sample->alarms_ms=stamp;
    sample->valid_groups|=BMS_ALARMS;
}
#endif
