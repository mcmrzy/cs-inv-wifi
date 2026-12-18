#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "direct_key_codec.h"

/* Call once before display initialization; events remain buffered during draws. */
esp_err_t direct_keys_init(void);
/* Wait for the next edge without consuming it, bounded by the display tick. */
void direct_keys_wait_ms(uint32_t timeout_ms);
bool direct_keys_pending(void);
/* Never blocks; returns 0 when the queue is empty. */
uint8_t direct_keys_get_event(void);
/* The timestamp is captured by the scanner, independent of rendering latency. */
bool direct_keys_get_timed_event(uint8_t *key, uint32_t *timestamp_ms);
/* press is false for hold-generated direction repeats. */
bool direct_keys_get_event_with_press(uint8_t *key, uint32_t *timestamp_ms, bool *press);
