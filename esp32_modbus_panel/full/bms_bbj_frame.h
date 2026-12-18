#pragma once
#include <stdbool.h>
#include <stddef.h>
/* Find a complete, strict BBJ 0x80/0x01 response in an accumulated UART
 * buffer. Echo/noise/incomplete headers never become a live battery sample.
 * Input and output offsets remain unchanged on failure. */
bool bms_bbj_find_response(const unsigned char *bytes,size_t count,
                           size_t *offset,size_t *length);

#ifdef PANEL_BMS_GATEWAY_ENABLED
#include "direct_protocol.h"
/* Only for a complete frame validated by direct_bms_encode_summary_7c. */
void bms_bbj_gateway_sample(const uint8_t *frame,size_t length,
                            direct_bms_measurement_t *sample,uint32_t stamp);
#endif
