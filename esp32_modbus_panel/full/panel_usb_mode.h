#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    /* Values 0 and 1 are saved by earlier firmware. */
    PANEL_USB_NATIVE, PANEL_USB_COLLECTOR, PANEL_USB_AUTO, PANEL_USB_READ_ONLY,
    PANEL_USB_FACTORY, PANEL_USB_MODE_COUNT,
    /* Momentary action, never a boot preference. */
    PANEL_USB_UPGRADE=PANEL_USB_MODE_COUNT, PANEL_USB_CHOICES
} panel_usb_mode_t;

enum { PANEL_USB_COLLECTOR_ADDRESS = 2 };

#ifdef PANEL_BMS_VOLTAGE_TEST
typedef enum {
    BENCH_READY, BENCH_GATEWAY, BENCH_MODEL, BENCH_PACK, BENCH_DC
} bench_reason_t;
typedef struct {
    bench_reason_t reason;
    uint16_t reg,raw;
    bool present,stale;
} bench_check_t;
#endif

enum {
    PANEL_GATEWAY_SWAP = 1U << 0,
    PANEL_GATEWAY_INVERT = 1U << 1,
    PANEL_GATEWAY_WIRING_MASK = PANEL_GATEWAY_SWAP | PANEL_GATEWAY_INVERT,
};

enum { PANEL_GATEWAY_TRACE_BYTES = 20 };
typedef enum {
    PANEL_GATEWAY_RX_WAITING, PANEL_GATEWAY_RX_FULL, PANEL_GATEWAY_RX_UART_ERROR,
    PANEL_GATEWAY_RX_EMPTY, PANEL_GATEWAY_RX_UNMATCHED, PANEL_GATEWAY_RX_PYLON,
    PANEL_GATEWAY_RX_OTHER_ADDRESS,
} panel_gateway_rx_result_t;

typedef struct {
    uint16_t symbols, shortest_low_us, error_run_us;
    uint8_t length, result, error_bit;
    bool error_high;
    uint8_t bytes[PANEL_GATEWAY_TRACE_BYTES];
    uint8_t address,command,history[8]; /* Last eight checksummed system polls, oldest first. */
} panel_gateway_rx_trace_t;

#ifdef PANEL_BMS_VOLTAGE_TEST
enum { BENCH_RX_CAPACITY=192, BENCH_RX_ROWS=8 };
typedef struct {
    uint32_t ms;
    uint8_t length,symbols;
    char tag;
    uint8_t bytes[PANEL_GATEWAY_TRACE_BYTES];
} bench_rx_record_t;
typedef enum {
    BENCH_USB_OFF, BENCH_USB_SWITCH, BENCH_USB_READY, BENCH_USB_PRINT,
    BENCH_USB_DONE, BENCH_USB_RETRY, BENCH_USB_ERROR
} bench_usb_t;
typedef struct {
    uint32_t total,first,last;
    bench_usb_t usb;
    bench_rx_record_t rows[BENCH_RX_ROWS];
} bench_rx_view_t;
void panel_bench_rx_view(bench_rx_view_t *out,uint32_t last);
void panel_bench_usb_request(bool print);
#endif

typedef enum {
    PANEL_GATEWAY_TX_DONE,
    PANEL_GATEWAY_TX_LOAD_FAILED,
    PANEL_GATEWAY_TX_START_FAILED,
    PANEL_GATEWAY_TX_STOP_FAILED,
    PANEL_GATEWAY_TX_RESULT_COUNT,
} panel_gateway_tx_result_t;

/* Stable BLE panel_gateway status codes for the most recent 0x63 attempt. */
typedef enum {
    PANEL_GW_NONE, PANEL_GW_PACK, PANEL_GW_MODE, PANEL_GW_INVERTER,
    PANEL_GW_ALARMS, PANEL_GW_FAULT, PANEL_GW_LIMITS, PANEL_GW_VOLTAGE,
    PANEL_GW_DENIED, PANEL_GW_CHARGE, PANEL_GW_DISCHARGE, PANEL_GW_BOTH,
    PANEL_GW_TX_FAILED, PANEL_GW_STATUS_COUNT
} panel_gateway_status_t;

/* Cumulative 0x61 outcomes since boot. Keep the last 91 cause even after
 * a good poll replaces the short-lived per-command response. */
typedef struct {
    uint32_t ok, unavailable, stale_ms;
    char soc_hex[3]; /* SOC byte from a successful 61 frame, not the source sample. */
    const char *last_91; /* Static label from the snapshot or encoder check. */
} panel_gateway_61_t;
typedef struct {
    panel_gateway_61_t analog;
#ifdef PANEL_BMS_VOLTAGE_TEST
    uint32_t bench_replies;
#endif
    uint32_t rx_captures, rx_retries, pylon_queries, pylon_replies;
    uint32_t tx_failures[PANEL_GATEWAY_TX_RESULT_COUNT];
    char last_reply[3];
    char pad_result[3]; /* TX pad capture, independent of the protocol RTN. */
    uint16_t pad_baud;
    char command_reply[3][3]; /* 61,62,63: empty if stale, !! on local TX failure. */
    uint8_t management_status;
    char management[11]; /* Most recent successful 0x63 currents + grants, hex. */
    panel_gateway_rx_trace_t trace;
} panel_gateway_stats_t;

static inline unsigned panel_gateway_pin(unsigned wiring, bool tx)
{
    return tx != ((wiring & PANEL_GATEWAY_SWAP) != 0) ? 19U : 18U;
}

static inline __attribute__((always_inline)) bool panel_gateway_signal_level(unsigned wiring, bool high)
{
    return high != ((wiring & PANEL_GATEWAY_INVERT) != 0);
}

void panel_usb_mode_start(void);
panel_usb_mode_t panel_usb_mode_get(void);
panel_usb_mode_t panel_usb_mode_preference(void);
bool panel_usb_mode_save(panel_usb_mode_t mode);
unsigned panel_usb_gateway_wiring_get(void);
bool panel_usb_gateway_wiring_save(unsigned wiring);
bool panel_usb_mode_healthy(void);
bool panel_usb_gateway_active(void);
panel_gateway_stats_t panel_usb_gateway_stats(void);
void panel_usb_gateway_probe(bool viewing_diagnostics);
void panel_usb_mode_write_log(const char *line, size_t length);
