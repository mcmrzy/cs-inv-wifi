#pragma once
#include "panel_types.h"

enum { HA_UDP_PORT=502, HA_READ_WORDS=16, HA_FRAME_BYTES=9+2*HA_READ_WORDS };
void panel_ha_tick(uint32_t now,bool available);
uint32_t panel_ha_ipv4(void); /* Host order, zero unless bound. */
size_t panel_bus_ha_reply(uint8_t *frame,size_t size);

/* Modbus UDP uses the TCP MBAP header, without an RTU CRC. Limit the
 * endpoint to live measurements. Never forward a request to the UART. */
static inline size_t panel_ha_reply(const panel_snapshot_t *s,uint8_t *f,size_t n)
{
    if(n<8 || n>HA_FRAME_BYTES || f[2] || f[3] || f[4] || f[5]!=n-6 || f[6]!=1)return 0;
    unsigned error=1;
    if(f[7]==3 || f[7]==4){
        if(n!=12)return 0;
        unsigned start=(unsigned)f[8]*256+f[9],count=(unsigned)f[10]*256+f[11];
        error=(!count || count>HA_READ_WORDS)?3:0;
        for(unsigned i=0;!error && i<count;i++){
            unsigned a=start+i;
            uint16_t v;
            if(!((a>=0x42 && a<=0x49) || (a>=0x50 && a<=0x5d) ||
                 a==0x80 || a==0x81 || a==0x84 || a==0x85 ||
                 (a>=0x96 && a<=0x9b) || a==0xa0 || (a>=0x330 && a<=0x336))){
                error=2;break;
            }
            if(!s || s->scanning || !panel_online(s)){error=11;break;}
            bool fresh;
            if(a==0xa0){
                uint32_t watts;
                if(!panel_pv_watts(s,&watts,&fresh) || !fresh || watts>UINT16_MAX){error=11;break;}
                v=(uint16_t)watts;
            }else if(a==0x53){
                int32_t watts;
                if(!panel_grid_watts(s,&watts,&fresh) || !fresh || watts<INT16_MIN || watts>INT16_MAX){error=11;break;}
                v=(uint16_t)watts;
            }else{
                if(!panel_fresh(s,a) || !panel_value(s,a,&v)){error=11;break;}
                if(a==0x84){
                    v=panel_reported_soc_tenths(s,v);
                    if(v>1000){error=11;break;}
                }
            }
            f[9+2*i]=(uint8_t)(v>>8);f[10+2*i]=(uint8_t)v;
        }
        if(!error){f[5]=3+2*count;f[8]=2*count;return 9+2*count;}
    }
    f[5]=3;f[7]|=0x80;f[8]=error;
    return 9;
}
