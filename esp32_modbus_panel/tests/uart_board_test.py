"""Execute the actual UART configuration function against driver spies."""
from pathlib import Path
import subprocess
import sys

root=Path(__file__).resolve().parents[1]
source=(root/'main/panel_bus.c').read_text(encoding='utf-8-sig')
start=source.index('static esp_err_t configure_uart(')
end=source.index('static panel_io_result_t exchange(',start)
function=source[start:end]
harness=r'''
#include "panel_types.h"
#include "panel_build_options.h"
#include "diag_test_sdk.h"
#include <assert.h>
#include <stdio.h>
static uart_config_t actual;
static unsigned mask,calls;
static int param_error,invert_error;
esp_err_t uart_param_config(int port,const uart_config_t *c)
{assert(port==UART_NUM_0);actual=*c;return param_error;}
esp_err_t uart_set_line_inverse(int port,uint32_t value)
{assert(port==UART_NUM_0);mask=value;calls++;return invert_error;}
''' + function + r'''
int main(void){
    const unsigned expected=0U;
    panel_config_t c={.address=1,.baud=9600};
    mask=expected^UART_SIGNAL_RXD_INV;
    assert(configure_uart(&c)==ESP_OK);
    assert(calls==1 && mask==expected);
    assert(actual.baud_rate==9600 && actual.data_bits==UART_DATA_8_BITS &&
           actual.parity==UART_PARITY_DISABLE && actual.stop_bits==UART_STOP_BITS_1 &&
           actual.flow_ctrl==UART_HW_FLOWCTRL_DISABLE);
    for(unsigned p=0;p<3;p++){
        c.parity=(uint8_t)p;c.baud=19200;
        mask=expected^UART_SIGNAL_TXD_INV;
        assert(configure_uart(&c)==ESP_OK && mask==expected);
    }
    assert(calls==4 && actual.parity==UART_PARITY_ODD);
    c.wiring=PANEL_WIRING_DIRECT;
    assert(configure_uart(&c)==ESP_OK && calls==5 && mask==0U);
    c.wiring=PANEL_WIRING_HARDWARE;
    assert(configure_uart(&c)==ESP_OK && calls==6 && mask==0U);
    param_error=71;assert(configure_uart(&c)==71 && calls==6);
    param_error=0;invert_error=72;assert(configure_uart(&c)==72 && calls==7);
    puts("PASS UART0: hardware inversion for legacy and current configs, all parities and driver errors");
    return 0;
}
'''
tmp=root/'tmp';tmp.mkdir(exist_ok=True)
test=tmp/'uart_board_test.c';test.write_text(harness,encoding='utf-8')
for invert in (0, 1):
    exe=tmp/f'uart_board_test_{invert}.exe'
    subprocess.run([sys.argv[1],'-save-temps=obj','-std=c11','-Wall','-Wextra','-Werror',f'-DPANEL_UART0_INVERT={invert}',
                   '-I'+str(root/'main'),'-I'+str(root.parent/'esp32_uart_diag/tests'),
                   str(test),'-o',str(exe)],check=True)
    result=subprocess.run([str(exe)],check=True,capture_output=True,text=True)
    print(result.stdout,end='')
