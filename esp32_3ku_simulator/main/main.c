#include "simulator.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#define SIM_UART UART_NUM_1
#define SIM_TX GPIO_NUM_1
#define SIM_RX GPIO_NUM_0
#define SIM_SPLIT_MODE GPIO_NUM_3

static const char *const TAG = "3ku_sim";

void app_main(void)
{
    const gpio_config_t mode_pin = {
        .pin_bit_mask = 1ULL << SIM_SPLIT_MODE,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&mode_pin));
    const bool reject_batches = gpio_get_level(SIM_SPLIT_MODE) == 0;

    const uart_config_t uart = {
        .baud_rate = SIMULATOR_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    QueueHandle_t events;
    ESP_ERROR_CHECK(uart_driver_install(SIM_UART, 1024, 0, 16, &events, 0));
    ESP_ERROR_CHECK(uart_param_config(SIM_UART, &uart));
    ESP_ERROR_CHECK(uart_set_pin(SIM_UART, SIM_TX, SIM_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_set_line_inverse(SIM_UART, 0));
    /* End the RTU frame after four UART symbol periods without a byte. */
    ESP_ERROR_CHECK(uart_set_rx_timeout(SIM_UART, 4));
    uart_set_always_rx_timeout(SIM_UART, true);
    ESP_LOGI(TAG, "slave=%u baud=%u 8N1 TX=GPIO%d RX=GPIO%d mode=%s",
             SIMULATOR_ADDRESS, SIMULATOR_BAUD, SIM_TX, SIM_RX, reject_batches ? "split-test" : "normal");

    uint8_t request[PANEL_MB_MAX], response[PANEL_MB_MAX], discard[128];
    size_t used = 0;
    bool oversized = false;
    unsigned replies = 0;
    for (;;) {
        uart_event_t event;
        if (xQueueReceive(events, &event, portMAX_DELAY) != pdTRUE) continue;
        if (event.type == UART_DATA) {
            size_t remaining = event.size;
            while (remaining) {
                const size_t chunk = remaining < sizeof(discard) ? remaining : sizeof(discard);
                oversized = oversized || chunk > sizeof(request) - used;
                uint8_t *dest = oversized ? discard : request + used;
                int received = uart_read_bytes(SIM_UART, dest, chunk, 0);
                if (received <= 0) { oversized = true; break; }
                if (!oversized) used += (size_t)received;
                remaining -= (size_t)received;
            }
            if (!event.timeout_flag) continue;

            size_t reply_length = oversized ? 0 : simulator_reply(request, used, reject_batches, response);
            if (reply_length) {
                int sent = uart_write_bytes(SIM_UART, response, reply_length);
                if (sent != (int)reply_length) ESP_LOGW(TAG, "UART reply write failed");
                else if (++replies <= 4 || replies % 32 == 0)
                    ESP_LOGI(TAG, "reply=%u fc=%02x start=%02x%02x bytes=%u",
                             replies, response[1], request[2], request[3], (unsigned)reply_length);
            }
            used = 0;
            oversized = false;
        } else if (event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL ||
                   event.type == UART_FRAME_ERR || event.type == UART_PARITY_ERR || event.type == UART_BREAK) {
            uart_flush_input(SIM_UART);
            xQueueReset(events);
            used = 0;
            oversized = false;
        }
    }
}
