#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "panel_types.h"

#ifndef PANEL_3KU_READ_PERIOD_MS
#define PANEL_3KU_READ_PERIOD_MS 100U
#endif

#ifndef PANEL_DISPLAY_TIMEOUT_MS
#define PANEL_DISPLAY_TIMEOUT_MS 30000U
#endif

static inline uint32_t panel_display_timeout_ms(uint32_t default_ms)
{
    return PANEL_DISPLAY_TIMEOUT_MS ? PANEL_DISPLAY_TIMEOUT_MS : default_ms;
}
