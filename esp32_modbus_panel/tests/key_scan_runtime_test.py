"""Exercise the real BS818A scan when DAT only signals key-state changes."""

from pathlib import Path
import subprocess
import sys


root = Path(__file__).resolve().parents[1]
shared = root.parent / 'esp32_direct/main/direct'
source = (shared / 'direct_keys.c').read_text(encoding='utf-8')
scan = source[source.index('static int read_bs818a('):source.index('static void keys_task(')]
assert 'const bool poll=state.held==DIRECT_KEY_LCD_RESET;' in source
assert 'read_bs818a(&raw,poll)' in source

test = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include "direct_key_codec.h"

#define CONFIG_DIRECT_KEY_CLOCK_PIN 3
#define CONFIG_DIRECT_KEY_DATA_PIN 2
#define taskENTER_CRITICAL(mux) ((void)(mux))
#define taskEXIT_CRITICAL(mux) ((void)(mux))
static int s_scan_mux;
static uint16_t frame;
static unsigned next_bit, transfers;
static bool data_ready, clock_low;

static void esp_rom_delay_us(unsigned delay) { assert(delay == 25); }
static int gpio_get_level(int pin)
{
    assert(pin == CONFIG_DIRECT_KEY_DATA_PIN);
    return clock_low ? ((frame >> next_bit) & 1U) : !data_ready;
}
static void gpio_set_level(int pin, int level)
{
    assert(pin == CONFIG_DIRECT_KEY_CLOCK_PIN);
    assert(clock_low == (level != 0));
    clock_low = level == 0;
    if (level && ++next_bit == 16) {
        next_bit = 0;
        data_ready = false;
        transfers++;
    }
}
''' + scan + r'''
static uint8_t update(direct_key_state_t *state, uint32_t now)
{
    uint16_t raw;
    int sample = read_bs818a(&raw, state->held == DIRECT_KEY_LCD_RESET);
    return direct_key_update(state, sample, now);
}
int main(void)
{
    direct_key_state_t state = {0};
    assert(update(&state, 0) == 0 && transfers == 0);
    frame = 0xa2ee; data_ready = true;
    assert(update(&state, 20) == 0 && state.held == DIRECT_KEY_LCD_RESET);
    assert(direct_key_scan_interval(state.held) == 200);
    for (uint32_t now = 220; now < 2020; now += 200)
        assert(update(&state, now) == 0);
    assert(update(&state, 2020) == DIRECT_KEY_LCD_RESET && state.press_edge);
    assert(update(&state, 2220) == 0);
    frame = 0xa0ff;
    assert(update(&state, 2420) == 0 && state.held == DIRECT_KEY_NONE);
    assert(transfers == 13);

    frame = 0xa2ee; data_ready = true;
    assert(update(&state, 2620) == 0);
    frame = 0xa0ff;
    assert(update(&state, 2820) == 0);
    frame = 0xa2ee; data_ready = true;
    assert(update(&state, 4820) == 0);
    puts("PASS BS818A scan: poll only after a reset chord, trigger once, rearm on release");
    return 0;
}
'''

path = root / 'tmp/key_scan_runtime_test.c'
path.parent.mkdir(exist_ok=True)
path.write_text(test, encoding='utf-8')
exe = path.with_suffix('.exe')
subprocess.run([sys.argv[1], '-std=c11', '-Wall', '-Wextra', '-Werror', '-DPANEL_FULL_DIRECT=1',
                '-I'+str(shared), str(path), str(shared/'direct_key_codec.c'), '-o', str(exe)], check=True)
subprocess.run([str(exe)], check=True)
