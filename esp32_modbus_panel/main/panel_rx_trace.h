#pragma once
#include <stdint.h>
#include "panel_parallel.h"
#include <stdbool.h>
typedef struct {
    uint8_t address,reply_id,function,exception,head[24],head_length;
    uint16_t start,count;
    uint32_t bytes,at_ms;
    const char *result;
    bool valid,nak;
} exchange_trace_t;
typedef struct {
    exchange_trace_t status_rx;
    panel_parallel_t parallel;
    uint32_t context,unmatched,tx_error,ok_ms,silent;
    bool have_ok;
} panel_rx_sample_t;
void panel_bus_status_sample(panel_rx_sample_t *out);
