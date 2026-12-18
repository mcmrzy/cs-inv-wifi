#pragma once

#include "direct_protocol.h"
#include "panel_types.h"

enum {
    BMS_GATEWAY_BAUD = 9600,
    BMS_GATEWAY_FRESH_MS = 2000,
    BMS_GATEWAY_ADDRESS_IDLE_MS = 15000,
    BMS_GATEWAY_BIT_US = 104,
    BMS_GATEWAY_MAX_REQUEST = 20,
    BMS_GATEWAY_MAX_REPLY = 116,
    PANEL_COLLECTOR_MAX_REPLY = 255,
    BMS_GATEWAY_TX_DMA_WORDS = 512,
};

typedef struct {
    char frame[BMS_GATEWAY_MAX_REQUEST];
    size_t length;
    unsigned bit;
    uint8_t byte;
    bool error;
} bms_gateway_rx_t;

typedef struct {
    uint32_t last_ms;
    uint8_t module;
} bms_gateway_station_t;

/* Pack 8N1 MSB-first for I2S, repeating each UART bit four times. Zero is idle. */
size_t bms_gateway_tx_dma_words(const uint8_t *wire, size_t length,
                                uint32_t words[BMS_GATEWAY_TX_DMA_WORDS]);
void bms_gateway_rx_run(bms_gateway_rx_t *rx, bool high, unsigned duration_us);
void bms_gateway_rx_finish(bms_gateway_rx_t *rx, bool idle_high);
/* Passive capture includes polls of other groups. Never use it to authorize TX. */
uint8_t bms_gateway_observe(const char *frame,size_t length,uint8_t *address);
uint8_t bms_gateway_command(const char *frame, size_t length, uint8_t *address);
/* One physical pack must not answer as multiple stations during a scan. */
bool bms_gateway_select_station(bms_gateway_station_t *station, uint8_t address, uint32_t now_ms);
size_t bms_gateway_reply_status(uint8_t address, uint8_t command, const direct_bms_measurement_t *sample,
                         uint32_t age_ms, char out[BMS_GATEWAY_MAX_REPLY], uint8_t *status);
static inline size_t bms_gateway_reply(uint8_t address, uint8_t command, const direct_bms_measurement_t *sample,
                         uint32_t age_ms, char out[BMS_GATEWAY_MAX_REPLY])
{
    uint8_t status;
    return bms_gateway_reply_status(address,command,sample,age_ms,out,&status);
}
size_t panel_collector_reply(const uint8_t *request, size_t length,
                             const panel_snapshot_t *snapshot, uint8_t out[PANEL_COLLECTOR_MAX_REPLY]);

#ifdef PANEL_BMS_GATEWAY_ENABLED
typedef enum {
    PANEL_BMS_GATEWAY_IDLE, PANEL_BMS_GATEWAY_SYNCING,
    PANEL_BMS_GATEWAY_DISABLED, PANEL_BMS_GATEWAY_READY, PANEL_BMS_GATEWAY_UNCONFIRMED
} panel_bms_gateway_state_t;
typedef enum {
    PANEL_INVERTER_BMS_UNKNOWN, PANEL_INVERTER_BMS_OFFLINE, PANEL_INVERTER_BMS_ONLINE
} panel_inverter_bms_link_t;

bool panel_bus_gateway_permitted(const direct_bms_measurement_t *sample);
void panel_bus_bms_gateway_sample(bool connected,uint32_t sampled_ms);
void panel_bus_bms_gateway_uncertain(void);
panel_bms_gateway_state_t panel_bus_bms_gateway_state(void);
bool panel_bms_gateway_snapshot(direct_bms_measurement_t *sample, uint32_t *age_ms, const char **reason);
#endif
