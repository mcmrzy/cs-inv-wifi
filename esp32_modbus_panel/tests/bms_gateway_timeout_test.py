"""Exercise gateway RX recovery and DMA TX sequencing with scripted driver events."""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'full/bms_gateway_soft_uart.c').read_text(encoding='utf-8')
receive_loop = source.split('static void gateway_task(void *arg)', 1)[1].split(
    '        atomic_fetch_add(&s_rx_captures, 1);', 1
)[0]
transmit = source[source.index('static panel_gateway_tx_result_t transmit_reply('):
                  source.index('static __attribute__((noinline)) size_t collector_reply(')]

stubs = r'''
#include "bms_gateway_codec.h"
#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>

typedef int esp_err_t;
typedef struct { unsigned signal_range_min_ns, signal_range_max_ns; } rmt_receive_config_t;
enum { ESP_OK, pdTRUE = 1, GATEWAY_RX_FILTER_NS = 2000, GATEWAY_RX_TIMEOUT_MS = 1000 };
#define pdMS_TO_TICKS(ms) (ms)
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGW(...) ((void)0)

static atomic_uint s_serial_tick, s_rx_retries;
static int s_rx_channel, s_rx_symbols[96];
static const char *events;
static jmp_buf complete;

static void event(char expected) { assert(*events++ == expected); }
unsigned xTaskGetTickCount(void) { return 1; }
void vTaskDelay(unsigned ticks) { assert(ticks > 0); event('Y'); }
int rmt_receive(int channel, void *buffer, unsigned size, const rmt_receive_config_t *config)
{
    assert(channel == s_rx_channel && buffer == s_rx_symbols && size == sizeof(s_rx_symbols));
    assert(config->signal_range_max_ns == 5100000);
    event('S');
    return ESP_OK;
}

int rmt_disable(int channel)
{
    assert(channel == s_rx_channel);
    if (*events == 'd') { event('d'); return 1; }
    event('D');
    return ESP_OK;
}
int rmt_enable(int channel)
{
    assert(channel == s_rx_channel);
    if (*events == 'e') { event('e'); return 1; }
    event('E');
    return ESP_OK;
}

int xTaskNotifyWait(unsigned on_entry, unsigned on_exit, uint32_t *count, unsigned ticks)
{
    assert(on_entry == 0 && on_exit == UINT32_MAX);
    const bool packet_ready = *events == 'N' || *events == 'q';
    if (ticks) {
        assert(ticks < 2000);
        event(packet_ready ? 'N' : 'W');
    } else {
        event(packet_ready ? 'q' : 'z');
    }
    *count = packet_ready ? 42 : 0;
    return packet_ready;
}
'''

scenarios = r'''
        assert(station.module == 0);
        assert(count == 42);
        event('C');
        longjmp(complete, 1);
    }
}

static void check(const char *script, unsigned retries)
{
    events = script;
    atomic_store(&s_rx_retries, 0);
    if (!setjmp(complete)) gateway_task(0);
    assert(!*events);
    assert(atomic_load(&s_rx_retries) == retries);
}

int main(void)
{
    check("SNC", 0);
    check("SWqC", 0);
    check("SWzDqC", 0);
    check("SWzdNC", 0);
    check("SWzDzESNC", 1);
    check("SWzDzeYESNC", 1);
    return 0;
}
'''

tx_stubs = r'''
#include <assert.h>
#include "bms_gateway_codec.h"
#include "panel_usb_mode.h"
#include <stdatomic.h>
static atomic_bool s_probe_view;
static void probe_begin(void){assert(0);}

#define pdMS_TO_TICKS(ms) (ms)
typedef int esp_err_t;
enum { ESP_OK, I2SO_SD_OUT_IDX=15, SIG_GPIO_OUT_IDX=128 };

static uint32_t s_tx_words[BMS_GATEWAY_TX_DMA_WORDS];
static unsigned s_tx_pin=19, s_gateway_wiring, s_tx_channel=1;
static const char *events;
static unsigned failure, expected_wait;

static void event(char expected) { assert(*events++ == expected); }
static bool gateway_tx_init(void) { event('I'); s_tx_channel = 1; return true; }
static void gateway_tx_release(void) { event('R'); s_tx_channel = 0; }
static int i2s_channel_preload_data(unsigned channel, void *data, size_t size, size_t *loaded)
{
    event('P');
    assert(channel && data == s_tx_words && size == sizeof(s_tx_words));
    assert(s_tx_words[0] == 0 && s_tx_words[1] != 0 && s_tx_words[BMS_GATEWAY_TX_DMA_WORDS-1] == 0);
    *loaded = failure == PANEL_GATEWAY_TX_LOAD_FAILED ? 0 : size;
    return ESP_OK;
}
static void esp_rom_gpio_connect_out_signal(unsigned pin, unsigned signal, bool invert, bool invert_enable)
{
    assert(pin == s_tx_pin && !invert_enable);
    if (signal == I2SO_SD_OUT_IDX) {
        assert(invert == !(s_gateway_wiring & PANEL_GATEWAY_INVERT));
        event('A');
    } else {
        assert(signal == SIG_GPIO_OUT_IDX && !invert);
        event('D');
    }
}
static int i2s_channel_enable(unsigned channel)
{
    assert(channel);
    event('E');
    return failure == PANEL_GATEWAY_TX_START_FAILED;
}
static void vTaskDelay(unsigned ticks) { event('W'); assert(ticks == expected_wait); }
static int i2s_channel_disable(unsigned channel)
{
    assert(channel);
    event('S');
    return failure == PANEL_GATEWAY_TX_STOP_FAILED;
}
'''

tx_scenarios = r'''
static void check(panel_gateway_tx_result_t expected, const char *script, size_t length, unsigned wait)
{
    const uint8_t bytes[PANEL_COLLECTOR_MAX_REPLY] = {0};
    failure = expected;
    expected_wait = wait;
    events = script;
    assert(transmit_reply(bytes, length) == expected);
    assert(!*events);
}
int main(void)
{
    check(PANEL_GATEWAY_TX_DONE, "PAEWDS", 116, 124);
    check(PANEL_GATEWAY_TX_LOAD_FAILED, "PR", 116, 0);
    check(PANEL_GATEWAY_TX_START_FAILED, "IPAEDR", 116, 0);
    s_gateway_wiring = PANEL_GATEWAY_INVERT;
    check(PANEL_GATEWAY_TX_STOP_FAILED, "IPAEWDSR", 116, 124);
    check(PANEL_GATEWAY_TX_DONE, "IPAEWDS", 255, 269);
    return 0;
}
'''

with tempfile.TemporaryDirectory(dir=root / 'tmp') as work:
    test = Path(work) / 'gateway_timeout.c'
    exe = test.with_suffix('.exe')
    test.write_text(stubs + '\nstatic void gateway_task(void *arg)' + receive_loop + scenarios,
                    encoding='utf-8')
    subprocess.run([sys.argv[1], '-save-temps=obj', '-std=c11', '-Wall', '-Wextra', '-Werror',
                    '-I', str(root / 'full'), '-I', str(root / 'main'),
                    '-I', str(root.parent / 'esp32_direct/main/direct'), str(test), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
    test.write_text(tx_stubs + transmit + tx_scenarios, encoding='utf-8')
    subprocess.run([sys.argv[1], '-save-temps=obj', '-std=c11', '-Wall', '-Wextra', '-Werror',
                    '-I', str(root / 'full'), '-I', str(root / 'main'),
                    '-I', str(root.parent / 'esp32_direct/main/direct'), str(test),
                    str(root / 'full/bms_gateway_codec.c'), str(root / 'main/panel_modbus.c'),
                    str(root / 'main/panel_model.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
    start = source[source.index('static panel_usb_mode_t s_mode'):source.index('static unsigned s_gateway_wiring')]
    select = source[source.index('static panel_usb_mode_t detect_boot_mode('):
                    source.index('bool panel_usb_mode_healthy(')]
    test.write_text(r'''
#include "panel_usb_mode.h"
#include <stdio.h>
#include <assert.h>
#include <stdatomic.h>
#include <string.h>
#define pdMS_TO_TICKS(ms) (ms)
#define PANEL_USB_UNIFIED_RELEASE 1
#define ESP_LOGW(...) ((void)0)
typedef unsigned TickType_t;
typedef int nvs_handle_t;
enum { ESP_OK, NVS_READONLY };
static atomic_bool s_usb_log, s_serial_started;
static unsigned now, connect_at, phy, usb, gateway, s_gateway_wiring;
static int saved_mode, legacy_mode;
static TickType_t xTaskGetTickCount(void) { return now; }
static void vTaskDelay(unsigned ms) { now += ms; }
static void usb_serial_jtag_ll_phy_set_defaults(void) { phy++; }
static bool usb_serial_jtag_is_connected(void) { return now < 5 || now >= connect_at; }
static bool gateway_start(void) { gateway++; return true; }
#define ESP_LOGE(...) ((void)0)
static bool panel_usb_service_start(void) { usb++; return true; }
static bool panel_bus_usb_start(void) { usb++; return true; }
static int nvs_open(const char *name, int access, nvs_handle_t *handle)
{ (void)name; (void)access; *handle = 1; return ESP_OK; }
static int nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *value)
{
    (void)handle;
    int v=!strcmp(key,"mode_v2")?saved_mode:!strcmp(key,"mode")?legacy_mode:-1;
    if(v<0)return 1;
    *value=(uint8_t)v;
    return ESP_OK;
}
static void nvs_close(nvs_handle_t handle) { (void)handle; }
''' + start + select + r'''
static void check(int legacy,int stored,unsigned host_at,panel_usb_mode_t expected,unsigned finished_at)
{
    saved_mode=stored;legacy_mode=legacy;
    connect_at=host_at;
    now=phy=usb=gateway=0;
    unsigned probe=finished_at || expected==PANEL_USB_FACTORY || expected==PANEL_USB_NATIVE;
    atomic_store(&s_usb_log,false);
    s_preference = PANEL_USB_NATIVE;
    panel_usb_mode_start();
    assert(s_mode == expected && now == finished_at && phy == probe);
    assert(usb == (unsigned)(expected == PANEL_USB_NATIVE || expected == PANEL_USB_FACTORY));
    assert(atomic_load(&s_usb_log)==(expected == PANEL_USB_FACTORY));
    assert(gateway == (unsigned)(expected == PANEL_USB_READ_ONLY || expected == PANEL_USB_COLLECTOR));
    if(finished_at)assert(s_preference==PANEL_USB_AUTO);
}
int main(void)
{
    check(-1,-1,2000,PANEL_USB_COLLECTOR,1500);
    check(-1,-1,0,PANEL_USB_NATIVE,60);
    check(PANEL_USB_NATIVE,-1,2000,PANEL_USB_COLLECTOR,1500);
    check(PANEL_USB_COLLECTOR,-1,400,PANEL_USB_NATIVE,440);
    check(PANEL_USB_FACTORY,-1,0,PANEL_USB_FACTORY,0);
    check(PANEL_USB_READ_ONLY,-1,0,PANEL_USB_READ_ONLY,0);
    check(-1,PANEL_USB_NATIVE,2000,PANEL_USB_NATIVE,0);
    check(-1,PANEL_USB_COLLECTOR,0,PANEL_USB_COLLECTOR,0);
    check(PANEL_USB_FACTORY,PANEL_USB_AUTO,400,PANEL_USB_NATIVE,440);
    check(-1,PANEL_USB_UPGRADE,2000,PANEL_USB_COLLECTOR,1500);
    check(-1,255,0,PANEL_USB_NATIVE,60);
    puts("PASS USB boot selection: USB host, Pylon fallback, legacy roles, explicit overrides");
}
''', encoding='utf-8')
    subprocess.run([sys.argv[1], '-save-temps=obj', '-std=c11', '-Wall', '-Wextra', '-Werror',
                    '-I', str(root / 'full'), str(test), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('gateway RX timeout recovery, DMA TX sequencing and boot mode selection PASS')
