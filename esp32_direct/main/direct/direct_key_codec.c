#include "direct_key_codec.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

uint32_t direct_key_scan_interval(int sample)
{
#if defined(PANEL_FULL_DIRECT) && PANEL_FULL_DIRECT
    /* DAT reports a state change. Observe releases between two quick taps;
     * held direction repeat remains independently limited in direct_key_update. */
    if(sample==DIRECT_KEY_LCD_RESET)return 200U;
    return sample>=DIRECT_KEY_BACK && sample<DIRECT_KEY_LCD_RESET ? 40U : 20U;
#else
    return sample>=DIRECT_KEY_BACK && sample<=DIRECT_KEY_LCD_RESET ? 200U : 20U;
#endif
}

int direct_key_decode(uint16_t frame)
{
    if ((frame & 0xf000U) != 0xa000U) return DIRECT_KEY_BAD_FRAME;
    if ((frame & 0x0f00U) == 0) return DIRECT_KEY_NONE;
    switch ((uint8_t)frame) {
#if (defined(PANEL_FULL_DIRECT) && PANEL_FULL_DIRECT) || \
    (defined(CONFIG_DIRECT_KEY_NEW_LAYOUT) && CONFIG_DIRECT_KEY_NEW_LAYOUT)
    /* New L10 and Modbus boards, KEY1..KEY6: ENTER, RIGHT, DOWN, UP, LEFT, ESC. */
    case 0xfe: return DIRECT_KEY_ENTER;
    case 0xfd: return DIRECT_KEY_RIGHT;
    case 0xfb: return DIRECT_KEY_DOWN;
    case 0xf7: return DIRECT_KEY_UP;
    case 0xef: return DIRECT_KEY_LEFT;
    case 0xdf: return DIRECT_KEY_BACK;
    case 0xde: return DIRECT_KEY_ENTER_BACK;
    case 0xee: return DIRECT_KEY_LCD_RESET; /* KEY1+KEY5 */
#else
    case 0xef: return DIRECT_KEY_BACK;
    case 0xfe: return DIRECT_KEY_ENTER;
    case 0xdf: return DIRECT_KEY_UP;
    case 0xf7: return DIRECT_KEY_LEFT;
    case 0xfb: return DIRECT_KEY_DOWN;
    case 0xfd: return DIRECT_KEY_RIGHT;
    case 0xee: return DIRECT_KEY_ENTER_BACK;
#endif
    case 0xff: return DIRECT_KEY_NONE;
    default: return DIRECT_KEY_BAD_FRAME;
    }
}

static uint8_t key_mask(uint8_t key)
{
    if (key == DIRECT_KEY_ENTER_BACK)
        return (1U << DIRECT_KEY_ENTER) | (1U << DIRECT_KEY_BACK);
    if (key == DIRECT_KEY_LCD_RESET)
        return (1U << DIRECT_KEY_ENTER) | (1U << DIRECT_KEY_LEFT);
    return key ? (uint8_t)(1U << key) : 0;
}

uint8_t direct_key_update(direct_key_state_t *state, int sample, uint32_t now_ms)
{
    state->press_edge = 0;
    /* The chip may keep DAT high between frames while a finger is still down.
     * Expiring held here would turn a long confirmation into a second press. */
    if (sample < 0 || sample > DIRECT_KEY_LCD_RESET) return 0;
    state->last_frame_ms = now_ms;
    if (sample == 0) {
        state->held = 0;
        state->combo_start_ms = 0;
        state->combo_reported = 0;
        state->chord_until_release = 0;
        return 0;
    }
    uint8_t previous = state->held;
    const uint8_t pressed=key_mask((uint8_t)sample);
    state->press_edge = (pressed & (uint8_t)~key_mask(previous)) != 0;
    if (state->chord_until_release) {
        if (pressed & key_mask(DIRECT_KEY_LCD_RESET)) {
            state->held = (uint8_t)sample;
            state->last_event_ms = now_ms;
            state->combo_start_ms = now_ms;
            state->combo_reported = 0;
            state->press_edge = 0;
            return 0;
        }
        /* A valid frame with neither reset key pressed also proves release. */
        state->chord_until_release = 0;
    }
    if (previous != sample) {
        state->held = (uint8_t)sample;
        state->last_event_ms = now_ms;
        state->combo_start_ms = now_ms;
        state->combo_reported = 0;
        if (sample == DIRECT_KEY_LCD_RESET) {
            state->press_edge = 0;
            return 0; /* A reset chord must survive the full hold window. */
        }
        /* Releasing one finger of ENTER+BACK is not pressing the other again. */
        return state->press_edge ? state->held : 0;
    }
    if (sample == DIRECT_KEY_LCD_RESET) {
        if (!state->combo_reported &&
            (uint32_t)(now_ms - state->combo_start_ms) >= DIRECT_KEY_RESET_HOLD_MS) {
            state->combo_reported = 1;
            state->last_event_ms = now_ms;
            state->press_edge = 1;
            state->chord_until_release = 1;
            return (uint8_t)sample;
        }
        return 0;
    }
    if (sample >= DIRECT_KEY_UP && sample <= DIRECT_KEY_RIGHT &&
        now_ms - state->last_event_ms >= 200U) {
        state->last_event_ms = now_ms;
        return (uint8_t)sample;
    }
    return 0;
}
