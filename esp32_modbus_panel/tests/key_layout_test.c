#include <assert.h>
#include <stdio.h>
#include "direct_key_codec.h"

int main(void)
{
    /* Two quick taps with a real release must not collapse into one hold. */
    direct_key_state_t fast={0};
    unsigned edges=0;
    for(uint32_t t=0;t<=220;){
        int sample=t<60 || (t>=120 && t<180)?DIRECT_KEY_DOWN:DIRECT_KEY_NONE;
        uint8_t event=direct_key_update(&fast,sample,t);
        if(event){assert(event==DIRECT_KEY_DOWN && fast.press_edge);edges++;}
        t+=direct_key_scan_interval(sample);
    }
    assert(edges==2);
    /* Schematic KEY1..KEY6: ENTER, RIGHT, DOWN, UP, LEFT, ESC.
     * The serial frame reports these channels as active-low bits 0..5. */
    const int expected[] = {DIRECT_KEY_ENTER, DIRECT_KEY_RIGHT, DIRECT_KEY_DOWN,
                           DIRECT_KEY_UP, DIRECT_KEY_LEFT, DIRECT_KEY_BACK};
    for (unsigned channel = 0; channel < 6; ++channel) {
        uint16_t frame = 0xa100U | (0xffU ^ (1U << channel));
        int decoded = direct_key_decode(frame);
        if (decoded != expected[channel]) {
            fprintf(stderr, "KEY%u frame=%04X: got=%d expected=%d\n",
                    channel + 1, frame, decoded, expected[channel]);
            return 1;
        }
        direct_key_state_t state = {0};
        assert(direct_key_update(&state, decoded, 0) == expected[channel]);
        assert(state.press_edge);
        assert(direct_key_update(&state, decoded, 199) == DIRECT_KEY_NONE);
        assert(direct_key_update(&state, decoded, 200) ==
               (channel == 0 || channel == 5 ? DIRECT_KEY_NONE : expected[channel]));
        assert(direct_key_update(&state, DIRECT_KEY_NONE, 220) == DIRECT_KEY_NONE);
        assert(direct_key_update(&state, decoded, 240) == expected[channel]);
    }
    assert(direct_key_decode(0xa1de) == DIRECT_KEY_ENTER_BACK); /* KEY1+KEY6 */
    assert(direct_key_decode(0xa1ee) == DIRECT_KEY_LCD_RESET);  /* KEY1+KEY5 */
    assert(direct_key_decode(0xa1dd) == DIRECT_KEY_BAD_FRAME); /* KEY2+KEY6 retired */
    assert(direct_key_decode(0xa1ff) == DIRECT_KEY_NONE);
    assert(direct_key_decode(0xa0df) == DIRECT_KEY_NONE);
    assert(direct_key_decode(0x91df) == DIRECT_KEY_BAD_FRAME);
    direct_key_state_t state = {0};
    assert(direct_key_update(&state, direct_key_decode(0xa1de), 0) == DIRECT_KEY_ENTER_BACK);
    assert(direct_key_update(&state, direct_key_decode(0xa1df), 200) == DIRECT_KEY_NONE);
    assert(!state.press_edge); /* Releasing ENTER must not create a BACK press. */

    direct_key_state_t combo = {0};
    assert(direct_key_update(&combo, DIRECT_KEY_LCD_RESET, 0) == 0);
    assert(!combo.press_edge);
    assert(direct_key_update(&combo, DIRECT_KEY_LCD_RESET, 1999) == 0);
    assert(!combo.press_edge);
    assert(direct_key_update(&combo, DIRECT_KEY_LCD_RESET, 2000) == DIRECT_KEY_LCD_RESET);
    assert(combo.press_edge);
    assert(direct_key_update(&combo, DIRECT_KEY_LCD_RESET, 2200) == 0);
    assert(!combo.press_edge);
    /* Releasing only KEY1 must not turn the held KEY5 into navigation. */
    assert(direct_key_update(&combo, DIRECT_KEY_LEFT, 2220) == 0);
    assert(!combo.press_edge);
    assert(direct_key_update(&combo, DIRECT_KEY_LEFT, 2420) == 0);
    assert(!combo.press_edge);
    /* The chip can miss the all-keys-up frame. An unrelated physical key
     * proves neither member of the reset chord remains held. */
    direct_key_state_t missed_release=combo;
    assert(direct_key_update(&missed_release,DIRECT_KEY_NO_FRAME,2440)==0);
    assert(direct_key_update(&missed_release,DIRECT_KEY_RIGHT,2460)==DIRECT_KEY_RIGHT);
    assert(missed_release.press_edge && !missed_release.chord_until_release);
    assert(direct_key_update(&missed_release,DIRECT_KEY_RIGHT,2490)==0);
    assert(direct_key_update(&combo, DIRECT_KEY_NONE, 2440) == 0);
    assert(direct_key_update(&combo, DIRECT_KEY_LEFT, 2460) == DIRECT_KEY_LEFT);

    direct_key_state_t wrapped = {0};
    assert(direct_key_update(&wrapped, DIRECT_KEY_LCD_RESET, UINT32_MAX - 100U) == 0);
    assert(direct_key_update(&wrapped, DIRECT_KEY_LCD_RESET, 1899) == DIRECT_KEY_LCD_RESET);
    puts("PASS keys: six-key map, maintenance chord, 2-second LCD reset and timestamp wrap");
    return 0;
}
