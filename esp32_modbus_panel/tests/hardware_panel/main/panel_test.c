#include "direct_buzzer.h"
#include "direct_gfx.h"
#include "direct_keys.h"
#include "status_led_rmt.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>

enum {
    LCD_WIDTH = 320,
    LCD_HEIGHT = 240,
    STRIP_ROWS = 8,
    BORDER_WIDTH = 4,
    KEYS_Y = 192,
    LED_LEVEL = 96,
    HUE_RANGE = 6 * 256,
};

static const gpio_num_t pin_rst = GPIO_NUM_4;
static const gpio_num_t pin_bl = GPIO_NUM_5;
static const gpio_num_t pin_sck = GPIO_NUM_6;
static const gpio_num_t pin_mosi = GPIO_NUM_7;
static const gpio_num_t pin_dc = GPIO_NUM_8;
static spi_device_handle_t lcd;
static DMA_ATTR uint16_t pixels[LCD_WIDTH * STRIP_ROWS];

#ifndef PANEL_GPIO_INPUT_TEST
static const char *TAG = "panel_test";
static const struct {
    uint8_t code;
    const char *label;
} keys[] = {
    {DIRECT_KEY_BACK, "BACK"}, {DIRECT_KEY_LEFT, "LEFT"},
    {DIRECT_KEY_UP, "UP"}, {DIRECT_KEY_DOWN, "DOWN"},
    {DIRECT_KEY_RIGHT, "RIGHT"}, {DIRECT_KEY_ENTER, "OK"},
};
#endif

static void lcd_write(bool data, const void *bytes, size_t len)
{
    ESP_ERROR_CHECK(gpio_set_level(pin_dc, data));
    esp_rom_delay_us(2);
    spi_transaction_t transfer = {.length = len * 8U, .tx_buffer = bytes};
    ESP_ERROR_CHECK(spi_device_polling_transmit(lcd, &transfer));
}

static void lcd_command(uint8_t command)
{
    lcd_write(false, &command, 1);
}

#define LCD_REGISTER(command, ...) do { \
    const uint8_t data[] = {__VA_ARGS__}; \
    lcd_command(command); \
    lcd_write(true, data, sizeof(data)); \
} while (0)

static void lcd_init(void)
{
    ESP_ERROR_CHECK(gpio_set_level(pin_rst, 0));
    const gpio_config_t reset = {.pin_bit_mask = 1ULL << pin_rst, .mode = GPIO_MODE_OUTPUT};
    ESP_ERROR_CHECK(gpio_config(&reset));

    ESP_ERROR_CHECK(gpio_set_level(pin_bl, 0));
    ESP_ERROR_CHECK(gpio_set_level(pin_sck, 1));
    ESP_ERROR_CHECK(gpio_set_level(pin_mosi, 0));
    ESP_ERROR_CHECK(gpio_set_level(pin_dc, 1));
    const gpio_config_t outputs = {
        .pin_bit_mask = (1ULL << pin_bl) | (1ULL << pin_sck) | (1ULL << pin_mosi) | (1ULL << pin_dc),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&outputs));
    const spi_bus_config_t bus = {
        .sclk_io_num = pin_sck, .mosi_io_num = pin_mosi, .miso_io_num = -1,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = sizeof(pixels),
    };
    const spi_device_interface_config_t device = {
        .clock_speed_hz = 40000000, .mode = 3, .spics_io_num = -1, .queue_size = 1,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &device, &lcd));
    vTaskDelay(pdMS_TO_TICKS(20));
    lcd_command(0x00); /* Prime SPI while RESET masks clocks, because CS is grounded. */
    ESP_ERROR_CHECK(gpio_set_level(pin_rst, 1));
    vTaskDelay(pdMS_TO_TICKS(150));
    lcd_command(0x01);
    vTaskDelay(pdMS_TO_TICKS(150));
    lcd_command(0x28);

    /* The production ST7789P3 IPS profile, including RGB565 RAM byte order. */
    LCD_REGISTER(0xb2, 0x0c, 0x0c, 0x00, 0x33, 0x33);
    LCD_REGISTER(0x36, 0x70);
    LCD_REGISTER(0x3a, 0x55);
    LCD_REGISTER(0xb0, 0x00, 0xf0);
    LCD_REGISTER(0xb7, 0x55);
    LCD_REGISTER(0xbb, 0x1a);
    LCD_REGISTER(0xc0, 0x2c);
    LCD_REGISTER(0xc2, 0x01);
    LCD_REGISTER(0xc3, 0x19);
    LCD_REGISTER(0xc6, 0x0f);
    LCD_REGISTER(0xd0, 0xa4, 0xa1);
    LCD_REGISTER(0xd6, 0xa1);
    LCD_REGISTER(0xe0, 0xf0, 0x03, 0x09, 0x0b, 0x0a, 0x16, 0x2b, 0x33, 0x41, 0x38, 0x14, 0x14, 0x29, 0x2f);
    LCD_REGISTER(0xe1, 0xf0, 0x04, 0x06, 0x09, 0x08, 0x04, 0x2b, 0x32, 0x41, 0x36, 0x12, 0x12, 0x2a, 0x30);
    lcd_command(0x21);
    lcd_command(0x11);
    vTaskDelay(pdMS_TO_TICKS(120));
    lcd_command(0x13);
}

static void lcd_flush_strip(int row)
{
    for (size_t i = 0; i < sizeof(pixels) / sizeof(pixels[0]); ++i)
        pixels[i] = __builtin_bswap16(pixels[i]);
    LCD_REGISTER(0x2a, 0, 0, (LCD_WIDTH - 1) >> 8, (LCD_WIDTH - 1) & 0xff);
    LCD_REGISTER(0x2b, 0, row, 0, row + STRIP_ROWS - 1);
    lcd_command(0x2c);
    lcd_write(true, pixels, sizeof(pixels));
}

static void lcd_show(void)
{
    lcd_command(0x29);
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_ERROR_CHECK(gpio_set_level(pin_bl, 1));
}

#ifdef PANEL_GPIO_INPUT_TEST
#include "gpio_input_test.inc"
#else
static void draw_pattern(direct_gfx_t *strip)
{
    static const uint16_t colors[] = {0xffff, 0xffe0, 0x07ff, 0x07e0, 0xf81f, 0xf800, 0x001f, 0};
    for (int i = 0; i < 8; ++i)
        direct_gfx_rect(strip, 40 * i, 0, 40, 128, colors[i]);
    for (int i = 0; i < 16; ++i) {
        const uint16_t gray = (2 * i << 11) | (4 * i << 5) | (2 * i);
        direct_gfx_rect(strip, 20 * i, 128, 20, 32, gray);
    }
    for (int i = 0; i < 20; ++i) {
        direct_gfx_rect(strip, 16 * i, 160, 16, 16, i % 2 ? 0xffff : 0);
        direct_gfx_rect(strip, 16 * i, 176, 16, 16, i % 2 ? 0 : 0xffff);
    }
}

static void draw_keys(direct_gfx_t *strip, unsigned tested, uint8_t last_key)
{
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        const int x = 5 + 52 * (int)i;
        const bool active = last_key == keys[i].code;
        const uint16_t background = active ? 0x07e0 : tested & (1U << i) ? 0x2325 : 0x3186;
        direct_gfx_rect(strip, x, KEYS_Y + 7, 50, 34, background);
        const int width = direct_gfx_text_width(keys[i].label, 16);
        direct_gfx_text(strip, x + (50 - width) / 2, KEYS_Y + 16, keys[i].label, 16, active ? 0 : 0xffff);
    }
}

static void render(int first_row, unsigned tested, uint8_t last_key)
{
    for (int row = first_row; row < LCD_HEIGHT; row += STRIP_ROWS) {
        direct_gfx_t strip;
        direct_gfx_begin(&strip, pixels, LCD_WIDTH, STRIP_ROWS, row, 0);
        if (row < KEYS_Y) draw_pattern(&strip);
        else draw_keys(&strip, tested, last_key);
        direct_gfx_rect(&strip, 0, 0, LCD_WIDTH, BORDER_WIDTH, 0xffff);
        direct_gfx_rect(&strip, 0, LCD_HEIGHT - BORDER_WIDTH, LCD_WIDTH, BORDER_WIDTH, 0xffff);
        direct_gfx_rect(&strip, 0, 0, BORDER_WIDTH, LCD_HEIGHT, 0xffff);
        direct_gfx_rect(&strip, LCD_WIDTH - BORDER_WIDTH, 0, BORDER_WIDTH, LCD_HEIGHT, 0xffff);
        lcd_flush_strip(row);
    }
}

static void rainbow(unsigned phase, uint8_t pixels_grb[PANEL_LED_BYTES])
{
    for (unsigned led = 0; led < PANEL_LED_COUNT; ++led) {
        /* Subtract the spatial offset so colors move from RUN toward ALM. */
        const unsigned hue = (phase + HUE_RANGE - led * (HUE_RANGE / PANEL_LED_COUNT)) % HUE_RANGE;
        const uint8_t rise = (hue % 256U) * LED_LEVEL / 255U;
        const uint8_t fall = LED_LEVEL - rise;
        const uint8_t wheel[6][3] = {
            {rise, LED_LEVEL, 0}, {LED_LEVEL, fall, 0}, {LED_LEVEL, 0, rise},
            {fall, 0, LED_LEVEL}, {0, rise, LED_LEVEL}, {0, LED_LEVEL, fall},
        };
        for (unsigned channel = 0; channel < 3; ++channel)
            pixels_grb[led * 3 + channel] = wheel[hue / 256U][channel];
    }
}

void app_main(void)
{
    const esp_err_t key_result = direct_keys_init();
    if (key_result == ESP_OK) direct_buzzer_set_enabled(true);
    else ESP_LOGE(TAG, "Key init failed: %s", esp_err_to_name(key_result));
    const bool led_ready = status_led_init(GPIO_NUM_9);
    if (!led_ready) ESP_LOGE(TAG, "WS2812 init failed");

    lcd_init();
    render(0, 0, DIRECT_KEY_NONE);
    lcd_show();

    unsigned tested = 0;
    uint8_t last_key = DIRECT_KEY_NONE;
    TickType_t next_frame = xTaskGetTickCount();
    for (unsigned phase = 0;; phase = (phase + 8) % HUE_RANGE) {
        if (led_ready) {
            uint8_t pixels_grb[PANEL_LED_BYTES];
            rainbow(phase, pixels_grb);
            status_led_send(pixels_grb);
        }
        bool redraw = false;
        for (uint8_t key; (key = direct_keys_get_event()) != DIRECT_KEY_NONE;) {
            for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
                if (key != keys[i].code) continue;
                redraw |= last_key != key;
                tested |= 1U << i;
                last_key = key;
                break;
            }
        }
        if (redraw) render(KEYS_Y, tested, last_key);
        vTaskDelayUntil(&next_frame, pdMS_TO_TICKS(20));
    }
}
#endif
