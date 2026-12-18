#pragma once

#include "panel_modbus.h"

enum { SIMULATOR_ADDRESS = 1, SIMULATOR_BAUD = 9600 };

/* Process one complete RTU frame. Zero means the simulator stays silent. */
size_t simulator_reply(const uint8_t *request, size_t length, bool reject_batches,
                       uint8_t response[PANEL_MB_MAX]);
