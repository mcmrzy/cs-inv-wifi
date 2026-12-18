"""Verify the TX-pad RMT route and comparator against the real I2S DMA bitstream."""
from pathlib import Path
import subprocess, sys, tempfile
root=Path(__file__).resolve().parents[1]
test=r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include "bms_gateway_codec.h"
#include "panel_usb_mode.h"
enum { ESP_OK=0, RMT_SIG_IN0_IDX=51,RMT_SIG_IN1_IDX=52, GATEWAY_RX_FILTER_NS=2000,
       PAD_SYMBOLS=5*BMS_GATEWAY_MAX_REPLY+4, pdTRUE=1 };
#define pdMS_TO_TICKS(x) (x)
typedef struct { unsigned duration0:15, level0:1, duration1:15, level1:1; } rmt_symbol_word_t;
typedef struct { unsigned signal_range_min_ns,signal_range_max_ns; } rmt_receive_config_t;
static union {uint32_t words[BMS_GATEWAY_TX_DMA_WORDS]; rmt_symbol_word_t pad[PAD_SYMBOLS];} s_tx_buffer;
static int s_tx_pin,s_rx_pin,s_rx_channel=2,GPIO,s_gateway_wiring;
static int route[2],capture_error,timeout,race,disabled;
static unsigned captured;
static int gpio_ll_get_in_signal_connected_io(int *hw,int signal){assert(hw==&GPIO);return route[signal-51];}
static int gpio_input_enable(int pin){assert(pin==s_tx_pin);return ESP_OK;}
static int gpio_get_level(int pin){assert(pin==s_tx_pin);return !(s_gateway_wiring&PANEL_GATEWAY_INVERT);}
static void esp_rom_gpio_connect_in_signal(int pin,int signal,bool inv){
 assert(inv==!!(s_gateway_wiring&PANEL_GATEWAY_INVERT));route[signal-51]=pin;
}
static int rmt_receive(int channel,void *buf,size_t size,const rmt_receive_config_t *config){
 assert(channel==2 && buf==s_tx_buffer.pad && size==sizeof(s_tx_buffer.pad));
 assert(config->signal_range_max_ns==1500000 && config->signal_range_min_ns==2000);
 return capture_error;
}
static int rmt_disable(int channel){assert(channel==2);disabled++;return 0;}
static int xTaskNotifyWait(unsigned a,unsigned b,uint32_t *count,unsigned ticks){
 assert(!a && b==UINT32_MAX);
 if(timeout && (ticks || !race))return 0;
 *count=captured;return 1;
}
#include "bms_gateway_probe.inc"
static unsigned runs;
static void run(bool high,unsigned bits,unsigned us) {
 assert(runs<2*PAD_SYMBOLS);
 rmt_symbol_word_t *p=&s_tx_buffer.pad[runs/2];
 if(runs%2){p->level1=high;p->duration1=bits*us;}
 else{p->level0=high;p->duration0=bits*us;}
 runs++;
}
static void synth(const uint8_t *wire,size_t n,unsigned us){
 uint32_t dma[BMS_GATEWAY_TX_DMA_WORDS];
 size_t bits=bms_gateway_tx_dma_words(wire,n,dma);
 memset(s_tx_buffer.pad,0,sizeof(s_tx_buffer.pad));runs=0;
 bool level=true;unsigned width=0;
 for(size_t i=0;i<bits;i++){
  bool next=!((dma[i/8]>>(28-4*(i%8)))&15U);
  if(next!=level){run(level,width,us);width=0;level=next;}
  width++;
 }
 assert(level && width==1);
 captured=(runs+1)/2;
}
int main(void){
 uint8_t reply[BMS_GATEWAY_MAX_REPLY];uint16_t baud=0;
 direct_bms_measurement_t b={.valid_groups=BMS_PACK|BMS_ALARMS,.voltage_10mv=1320,.soc_percent=72};
 panel_usb_gateway_probe(true);assert(atomic_load(&s_probe_view));
 assert(!s_pad_result[0] && !s_pad_baud[0]);
 for(int w=0;w<4;w++)for(int i=0;i<2;i++)for(int cmd=0x61;cmd<=0x63;cmd++){
  s_gateway_wiring=w;s_tx_pin=panel_gateway_pin(w,true);s_rx_pin=panel_gateway_pin(w,false);
  route[i]=s_rx_pin;route[!i]=-1;
  size_t n=bms_gateway_reply(0x12,cmd,&b,0,(char *)reply);
  assert(n==(cmd==0x61?116:cmd==0x62?26:36));
  probe_begin();assert(route[i]==s_tx_pin && route[!i]==-1);
  synth(reply,n,104);bool enabled=true;
  assert(probe_finish(reply,n,&enabled,&baud)=='+' && baud==9615 && enabled);
  assert(route[i]==s_rx_pin && s_probe_signal<0);
  run(true,12,104);captured=(runs+1)/2;
  assert(probe_compare(s_tx_buffer.pad,captured,reply,n,true,&baud)=='+');
  assert(probe_compare(s_tx_buffer.pad,captured,reply,n,false,&baud)=='X');
  reply[n-2]^=1;
  assert(probe_compare(s_tx_buffer.pad,captured,reply,n,true,&baud)=='X');
  reply[n-2]^=1;
  assert(probe_compare(s_tx_buffer.pad,captured-2,reply,n,true,&baud)=='X');
  synth(reply,n,108);assert(probe_compare(s_tx_buffer.pad,captured,reply,n,true,&baud)=='X');
  synth(reply,n,104);timeout=1;probe_begin();
  assert(probe_finish(reply,n,&enabled,&baud)=='T' && !enabled && route[i]==s_rx_pin);
  enabled=true;race=1;probe_begin();
  assert(probe_finish(reply,n,&enabled,&baud)=='+' && !enabled && route[i]==s_rx_pin);
  timeout=race=0;
  capture_error=1;probe_begin();capture_error=0;
  assert(s_probe_signal<0 && route[i]==s_rx_pin);
  assert(probe_finish(reply,n,&enabled,&baud)=='?' && !baud);
 }
 assert(disabled==48);
 route[0]=route[1]=s_rx_pin;probe_begin();assert(s_probe_signal<0);
 panel_usb_gateway_probe(false);assert(!atomic_load(&s_probe_view));
 puts("PASS 2KU TX pad: real 61/62/63 DMA runs, both RMT inputs, polarity/swap, mismatch, rate, timeout, late ISR, restore");
}
"""
with tempfile.TemporaryDirectory(dir=root/'tmp') as d:
    file=Path(d)/'pad.c'
    file.write_text(test,encoding='utf-8')
    subprocess.run([sys.argv[1],'-std=c11','-Wall','-Wextra','-Werror','-Imain','-Ifull',
                    '-I../esp32_direct/main/direct',str(file),'full/bms_gateway_codec.c',
                    'main/panel_modbus.c','main/panel_model.c','-o',str(file.with_suffix('.exe'))],cwd=root,check=True)
    subprocess.run([str(file.with_suffix('.exe'))],check=True)
