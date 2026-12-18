#pragma once
#include <stdint.h>

enum { USB_UPGRADE_IDLE_MS = 15U * 60U * 1000U };
typedef enum {
    USB_EXIT_MANUAL, USB_EXIT_IDLE, USB_EXIT_UNPLUGGED, USB_EXIT_IO,
    USB_EXIT_RESET, USB_EXIT_TX_STALL, USB_EXIT_BAUD
} panel_usb_exit_t;

typedef struct {
    uint32_t pc_rx, uart_tx, uart_rx, idle_seconds, baud;
    unsigned reset_reason;
    panel_usb_exit_t reason;
} panel_usb_upgrade_stats_t;

void panel_bus_usb_stats(panel_usb_upgrade_stats_t *out);
