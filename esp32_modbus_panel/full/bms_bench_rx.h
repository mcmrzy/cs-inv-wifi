#pragma once
#ifndef PANEL_BMS_VOLTAGE_TEST
#error "Bench capture requires the isolated voltage test"
#endif
#include "panel_usb_mode.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t total;
    bench_rx_record_t frames[BENCH_RX_CAPACITY];
} bench_rx_ring_t;

/* Classification is diagnostic only. It can never enable a response. */
static inline char bench_rx_tag(const panel_gateway_rx_trace_t *t)
{
    if(t->result==PANEL_GATEWAY_RX_PYLON)return '+';
    if(t->result==PANEL_GATEWAY_RX_OTHER_ADDRESS)return '>';
    if(t->result==PANEL_GATEWAY_RX_FULL)return 'F';
    if(t->result==PANEL_GATEWAY_RX_UART_ERROR)return 'U';
    if(t->result==PANEL_GATEWAY_RX_EMPTY)return 'E';
    const unsigned n=t->length;
    const uint8_t *b=t->bytes;
    if((n!=18 && n!=20) || b[0]!='~' || b[n-1]!='\r')return '?';
    unsigned sum=0,received=0;
    for(unsigned i=1;i<n-1;i++){
        unsigned ch=b[i];
        if(!((ch>='0' && ch<='9') || (ch>='A' && ch<='F')))return '?';
        if(i<n-5)sum+=ch;
        else received=16*received+(ch<='9'?ch-'0':ch-'A'+10);
    }
    return ((sum+received)&65535U)?'!':'-';
}

static inline void bench_rx_add(bench_rx_ring_t *ring,const panel_gateway_rx_trace_t *t,uint32_t ms)
{
    bench_rx_record_t *r=&ring->frames[ring->total++%BENCH_RX_CAPACITY];
    r->ms=ms;
    r->length=t->length>sizeof(r->bytes)?sizeof(r->bytes):t->length;
    r->symbols=(uint8_t)t->symbols;
    r->tag=bench_rx_tag(t);
    memcpy(r->bytes,t->bytes,r->length);
}

static inline uint32_t bench_rx_first(uint32_t total)
{
    return total>BENCH_RX_CAPACITY?total-BENCH_RX_CAPACITY+1:total?1:0;
}

static inline void bench_rx_page(const bench_rx_ring_t *ring,uint32_t last,bench_rx_view_t *v)
{
    v->total=ring->total;
    const uint32_t first=bench_rx_first(v->total);
    if(!last || last>v->total)last=v->total;
    if(last<first+BENCH_RX_ROWS-1)
        last=v->total<first+BENCH_RX_ROWS-1?v->total:first+BENCH_RX_ROWS-1;
    v->last=last;
    v->first=last-first>=BENCH_RX_ROWS-1?last-BENCH_RX_ROWS+1:first;
    for(unsigned i=0;i<BENCH_RX_ROWS && v->first && v->first+i<=last;i++)
        v->rows[i]=ring->frames[(v->first+i-1)%BENCH_RX_CAPACITY];
}

/* Keep HEX exact. A dot in the optional ASCII column denotes a non-printable. */
static inline void bench_rx_line(char line[192],uint32_t seq,const bench_rx_record_t *r)
{
    char hex[2*PANEL_GATEWAY_TRACE_BYTES+1],ascii[PANEL_GATEWAY_TRACE_BYTES+1];
    static const char digits[]="0123456789ABCDEF";
    unsigned n=r->length;
    for(unsigned i=0;i<n;i++){
        unsigned b=r->bytes[i];
        hex[2*i]=digits[b>>4];hex[2*i+1]=digits[b&15];
        ascii[i]=b>=32 && b<=126?(char)b:'.';
    }
    hex[2*n]=ascii[n]=0;
    snprintf(line,192,"RX #%lu ms=%lu tag=%c rmt=%u len=%u HEX=%s ASCII=%s\r\n",
             (unsigned long)seq,(unsigned long)r->ms,r->tag,(unsigned)r->symbols,n,hex,ascii);
}

static inline bool bench_rx_emit(const bench_rx_ring_t *ring,bool (*send)(const char *))
{
    char line[192];
    const uint32_t total=ring->total,first=bench_rx_first(total);
    snprintf(line,sizeof(line),"\r\nBEGIN BMS RX total=%lu kept=%lu overwritten=%lu\r\n",
             (unsigned long)total,(unsigned long)(first?total-first+1:0),(unsigned long)(first?first-1:0));
    if(!send(line))return false;
    for(uint32_t n=first;n && n<=total;n++){
        bench_rx_line(line,n,&ring->frames[(n-1)%BENCH_RX_CAPACITY]);
        if(!send(line))return false;
    }
    return send("END BMS RX\r\n");
}
