/* Uses the test panel's ST7789 setup and strip renderer. */
typedef struct {
    gpio_num_t gpio;
    uint32_t rises, falls;
} probe_pin_t;

typedef struct {
    uint32_t rises, falls;
    bool level;
} probe_sample_t;

static probe_pin_t probe_pins[] = {{.gpio = GPIO_NUM_18}, {.gpio = GPIO_NUM_19}};
static portMUX_TYPE probe_lock = portMUX_INITIALIZER_UNLOCKED;

static void probe_edge(void *context)
{
    probe_pin_t *pin = context;
    const bool level = gpio_get_level(pin->gpio);
    portENTER_CRITICAL_ISR(&probe_lock);
    if (level) ++pin->rises;
    else ++pin->falls;
    portEXIT_CRITICAL_ISR(&probe_lock);
}

static void probe_init(void)
{
    const gpio_config_t inputs = {
        .pin_bit_mask = (1ULL << GPIO_NUM_18) | (1ULL << GPIO_NUM_19),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&inputs));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    for (unsigned i = 0; i < 2; ++i) {
        probe_pin_t *pin = &probe_pins[i];
        ESP_ERROR_CHECK(gpio_isr_handler_add(pin->gpio, probe_edge, pin));
        ESP_ERROR_CHECK(gpio_set_intr_type(pin->gpio, GPIO_INTR_ANYEDGE));
        ESP_ERROR_CHECK(gpio_intr_enable(pin->gpio));
    }
}

static void probe_snapshot(probe_sample_t samples[2])
{
    portENTER_CRITICAL(&probe_lock);
    for (unsigned i = 0; i < 2; ++i) {
        const probe_pin_t *pin = &probe_pins[i];
        samples[i] = (probe_sample_t){
            .rises = pin->rises, .falls = pin->falls, .level = gpio_get_level(pin->gpio),
        };
    }
    portEXIT_CRITICAL(&probe_lock);
}

static void probe_render(const probe_sample_t samples[2])
{
    const char *const labels[] = {"GPIO18 / D-", "GPIO19 / D+"};
    char edges[2][40];
    for (unsigned i = 0; i < 2; ++i)
        snprintf(edges[i], sizeof(edges[i]), "RISE %lu  FALL %lu",
                 (unsigned long)samples[i].rises, (unsigned long)samples[i].falls);

    for (int row = 0; row < LCD_HEIGHT; row += STRIP_ROWS) {
        direct_gfx_t strip;
        direct_gfx_begin(&strip, pixels, LCD_WIDTH, STRIP_ROWS, row, 0x0862);
        direct_gfx_text(&strip, 16, 12, "TTL INPUT TEST", 24, 0xffff);
        for (unsigned i = 0; i < 2; ++i) {
            const int top = 52 + 76 * (int)i;
            const bool high = samples[i].level;
            direct_gfx_rect(&strip, 12, top, 296, 68, 0x1925);
            direct_gfx_text(&strip, 24, top + 10, labels[i], 16, 0xffff);
            direct_gfx_rect(&strip, 224, top + 7, 72, 27, high ? 0x034d : 0x7800);
            direct_gfx_text(&strip, 237, top + 12, high ? "HIGH" : "LOW", 16, 0xffff);
            direct_gfx_text(&strip, 24, top + 40, edges[i], 16, 0xe71c);
        }
        direct_gfx_text(&strip, 16, 213, "3.3V LOGIC / INPUT ONLY", 16, 0x9d59);
        lcd_flush_strip(row);
    }
}

void app_main(void)
{
    probe_init();
    lcd_init();
    probe_sample_t samples[2];
    probe_snapshot(samples);
    probe_render(samples);
    lcd_show();

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(200));
        probe_snapshot(samples);
        probe_render(samples);
    }
}
