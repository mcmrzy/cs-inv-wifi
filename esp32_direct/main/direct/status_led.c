#include "status_led.h"
#include <math.h>

void panel_indicators_apply_network(const panel_led_network_t *net, panel_led_t out[PANEL_LED_COUNT])
{
    if (!net) return;
    if (net->local_warning && out[LED_ALM].color != LED_RED)
        out[LED_ALM] = (panel_led_t){LED_YELLOW, LED_STEADY};

    panel_led_t led = {LED_OFF, LED_STEADY};
    if (net->ble) led = (panel_led_t){LED_BLUE, LED_STEADY};
    else if (net->cloud) led = (panel_led_t){LED_GREEN, LED_STEADY};
    else if (net->provisioning) led = (panel_led_t){LED_BLUE, LED_BREATHE};
    else if (net->enabled && net->reconnecting) led = (panel_led_t){LED_RED, LED_BREATHE};
    else if (net->wifi) led = (panel_led_t){LED_YELLOW, LED_STEADY};
    out[LED_NET] = led;
}

static uint8_t breathing_level(uint32_t now, uint8_t ceiling)
{
    enum { FADE_MS = 1000, PEAK_HOLD_MS = 500, CYCLE_MS = 2 * FADE_MS + PEAK_HOLD_MS };
    if (ceiling <= 1) return ceiling;
    const uint32_t phase = now % CYCLE_MS;
    if (phase >= FADE_MS && phase <= FADE_MS + PEAK_HOLD_MS) return ceiling;

    const uint32_t ramp = phase < FADE_MS ? phase : CYCLE_MS - phase;
    const float x = (float)ramp / FADE_MS;
    const float eased = x + x * x * (1.0f - x);
    /* Ease into the peak and keep a nonzero slope at the trough. Apply
     * gamma 2.0 from the visible floor, rounding up to leave it immediately. */
    const float brightness = 1.0f + (sqrtf((float)ceiling) - 1.0f) * eased;
    const unsigned duty = (unsigned)ceilf(brightness * brightness);
    return (uint8_t)(duty > ceiling ? ceiling : duty);
}

void panel_indicators_grb(const panel_led_t in[4], uint32_t now, uint8_t brightness, uint8_t out[12])
{
    /* Blue is the reference for balancing the panel's visible LED colors. */
    static const uint8_t brightness_percent[] = {
        [LED_OFF] = 0, [LED_GREEN] = 70, [LED_BLUE] = 100, [LED_YELLOW] = 80, [LED_RED] = 90,
    };
    if (!out) return;
    for (unsigned i = 0; i < PANEL_LED_COUNT; ++i) {
        uint8_t *pixel = &out[i * 3U];
        pixel[0] = pixel[1] = pixel[2] = 0;
        if (!in) continue;
        const unsigned color = in[i].color;
        if (color >= sizeof(brightness_percent)) continue;
        const uint8_t ceiling = (uint8_t)((brightness * brightness_percent[color] + 50U) / 100U);
        const uint8_t level = in[i].pattern == LED_BREATHE ? breathing_level(now, ceiling) : ceiling;
        /* WS2812 wire order G7..G0 R7..R0 B7..B0. */
        if (color == LED_GREEN) pixel[0] = level;
        if (color == LED_YELLOW) pixel[0] = (uint8_t)((level + 1U) / 2U);
        if (color == LED_RED || color == LED_YELLOW) pixel[1] = level;
        if (color == LED_BLUE) pixel[2] = level;
    }
}
size_t panel_indicators_encode(const uint8_t grb[12],panel_led_pulse_t *out,size_t capacity)
{
    if(!grb || !out || capacity<PANEL_LED_SYMBOLS)return 0;
    for(unsigned i=0;i<96;i++)
        out[i]=(grb[i/8]&(0x80U>>(i%8)))?(panel_led_pulse_t){14,11}:(panel_led_pulse_t){7,18};
    /* 20MHz: 350/900ns for 0, 700/550ns for 1; 300us low latch. */
    out[96]=(panel_led_pulse_t){3000,3000};return PANEL_LED_SYMBOLS;
}
