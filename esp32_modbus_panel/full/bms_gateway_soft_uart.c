#include "bms_gateway_codec.h"
#include "panel_bus.h"
#include "panel_usb_mode.h"
#include "panel_usb_service.h"

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "driver/rmt_rx.h"
#include "driver/usb_serial_jtag.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/gpio_ll.h"
#include "hal/rmt_ll.h"
#include "hal/usb_serial_jtag_ll.h"
#include "nvs.h"
#include "soc/gpio_sig_map.h"
#include "soc/soc.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

enum {
    RX_SYMBOLS = 96,
    GATEWAY_RX_FILTER_NS = 2000,
    GATEWAY_RX_TIMEOUT_MS = 1000,
    TX_DMA_FRAMES_PER_DESC = 32,
    TX_DMA_DESC_COUNT = BMS_GATEWAY_TX_DMA_WORDS / (2 * TX_DMA_FRAMES_PER_DESC),
    TX_I2S_FRAME_RATE_HZ = BMS_GATEWAY_BAUD / 16,
};

/* The glitch filter counts at the RMT group's APB clock, before the 1 MHz divider. */
_Static_assert((uint64_t)APB_CLK_FREQ * GATEWAY_RX_FILTER_NS <=
               (uint64_t)RMT_LL_MAX_FILTER_VALUE * 1000000000ULL,
               "BMS gateway RX filter exceeds the RMT filter register");

static const char *TAG = "bms_gateway";
static rmt_channel_handle_t s_rx_channel;
static i2s_chan_handle_t s_tx_channel;
static TaskHandle_t s_task;
static rmt_symbol_word_t s_rx_symbols[RX_SYMBOLS];
enum { PAD_SYMBOLS=5*BMS_GATEWAY_MAX_REPLY+4 };
static union {
    uint32_t words[BMS_GATEWAY_TX_DMA_WORDS];
    rmt_symbol_word_t pad[PAD_SYMBOLS];
} s_tx_buffer;
#define s_tx_words s_tx_buffer.words
static panel_usb_mode_t s_mode = PANEL_USB_NATIVE;
static panel_usb_mode_t s_preference = PANEL_USB_AUTO;
static unsigned s_gateway_wiring;
static gpio_num_t s_tx_pin, s_rx_pin;
static atomic_bool s_serial_started;
static atomic_bool s_usb_log;
static atomic_uint s_serial_tick;
static atomic_uint s_rx_retries;
static atomic_uint s_rx_captures, s_pylon_queries, s_pylon_replies, s_pylon_reply_code;
static atomic_uint s_tx_failures[PANEL_GATEWAY_TX_RESULT_COUNT];
static panel_gateway_rx_trace_t s_rx_trace;
static char s_management[11];
static uint8_t s_management_status;
static int64_t s_management_us;
static panel_gateway_61_t s_analog;
static int64_t s_command_us[3];
static char s_command_reply[3][3];
static portMUX_TYPE s_rx_trace_lock = portMUX_INITIALIZER_UNLOCKED;
_Static_assert((unsigned)PANEL_GATEWAY_TRACE_BYTES >= (unsigned)BMS_GATEWAY_MAX_REQUEST,
               "RX trace must hold one decoded frame");

#ifdef PANEL_BMS_VOLTAGE_TEST
#include "bms_bench_rx.h"
static bench_rx_ring_t s_bench_rx;
static atomic_uint s_bench_usb;
#endif

static void publish_rx_trace(const panel_gateway_rx_trace_t *trace)
{
    portENTER_CRITICAL(&s_rx_trace_lock);
#ifdef PANEL_BMS_VOLTAGE_TEST
    bench_rx_add(&s_bench_rx,trace,(uint32_t)(esp_timer_get_time()/1000));
#endif
    uint8_t history[sizeof(trace->history)];
    memcpy(history,s_rx_trace.history,sizeof(history));
    if(trace->command){
        memmove(history,history+1,sizeof(history)-1);
        history[sizeof(history)-1]=trace->address;
    }
    s_rx_trace = *trace;
    memcpy(s_rx_trace.history,history,sizeof(history));
    portEXIT_CRITICAL(&s_rx_trace_lock);
}

static void capture_rx_run(bms_gateway_rx_t *rx, panel_gateway_rx_trace_t *trace,
                           bool high, uint16_t duration_us)
{
    if (!high && duration_us && (!trace->shortest_low_us || duration_us < trace->shortest_low_us))
        trace->shortest_low_us = duration_us;
    if (rx->error) return;
    const unsigned first_bit = rx->bit;
    bms_gateway_rx_run(rx, high, duration_us);
    if (rx->error) {
        trace->error_run_us = duration_us;
        trace->error_bit = first_bit;
        trace->error_high = high;
    }
}

static inline __attribute__((always_inline)) void gateway_tx_level(bool high)
{
    gpio_ll_set_level(&GPIO, s_tx_pin, panel_gateway_signal_level(s_gateway_wiring, high));
}

static bool IRAM_ATTR receive_done(rmt_channel_handle_t channel,
                                   const rmt_rx_done_event_data_t *event, void *context)
{
    (void)channel;
    (void)context;
    BaseType_t woken = pdFALSE;
    xTaskNotifyFromISR(s_task, (uint32_t)event->num_symbols, eSetValueWithOverwrite, &woken);
    return woken == pdTRUE;
}

static bool gateway_tx_init(void)
{
    i2s_chan_config_t tx = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    tx.dma_desc_num = TX_DMA_DESC_COUNT;
    tx.dma_frame_num = TX_DMA_FRAMES_PER_DESC;
    tx.auto_clear_after_cb = true;
    i2s_std_config_t tx_std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(TX_I2S_FRAME_RATE_HZ),
        .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = -1, .bclk = -1, .ws = -1, .dout = -1, .din = -1},
    };
    /* 40 MHz / (130 + 5/24) / 8 = 38,400 Hz, four clocks per UART bit. */
    tx_std.clk_cfg.clk_src = I2S_CLK_SRC_XTAL;
    tx_std.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_512;
    if (i2s_new_channel(&tx, &s_tx_channel, NULL) != ESP_OK) return false;
    if (i2s_channel_init_std_mode(s_tx_channel, &tx_std) == ESP_OK) return true;
    i2s_del_channel(s_tx_channel);
    s_tx_channel = NULL;
    return false;
}

static void gateway_tx_release(void)
{
    if (i2s_del_channel(s_tx_channel) == ESP_OK) s_tx_channel = NULL;
}

#include "bms_gateway_probe.inc"
#ifdef PANEL_BMS_VOLTAGE_TEST
#include "bms_voltage_bench.h"
#include "bms_bench_usb.inc"
static bench_voltage_t s_voltage_test;
static uint32_t s_bench_replies;
unsigned panel_bench_renew(bool requested,uint16_t dv,uint32_t context)
{
    portENTER_CRITICAL(&s_rx_trace_lock);
    unsigned left=bench_voltage_update(&s_voltage_test,requested,dv,context,
                                        (uint32_t)(esp_timer_get_time()/1000));
    portEXIT_CRITICAL(&s_rx_trace_lock);
    return left;
}
#endif

static panel_gateway_tx_result_t transmit_reply(const uint8_t *wire, size_t length)
{
    if (!s_tx_channel && !gateway_tx_init()) return PANEL_GATEWAY_TX_START_FAILED;
    const size_t bits = bms_gateway_tx_dma_words(wire, length, s_tx_words);
    size_t loaded = 0;
    if (!bits || i2s_channel_preload_data(s_tx_channel, s_tx_words, sizeof(s_tx_words), &loaded) != ESP_OK ||
        loaded != sizeof(s_tx_words)) {
        gateway_tx_release();
        return PANEL_GATEWAY_TX_LOAD_FAILED;
    }

    if(wire[0]=='~' && atomic_load(&s_probe_view))probe_begin();
    /* The DMA ring contains the entire UART frame followed by idle. Attach
     * before starting so task scheduling cannot consume any start bits. */
    esp_rom_gpio_connect_out_signal(s_tx_pin, I2SO_SD_OUT_IDX,
                                    panel_gateway_signal_level(s_gateway_wiring, true), false);
    const esp_err_t started = i2s_channel_enable(s_tx_channel);
    if (started == ESP_OK) {
        const unsigned wire_ms = (bits * 1000 + BMS_GATEWAY_BAUD - 1) / BMS_GATEWAY_BAUD;
        /* Wait until all stop bits have reached the pin, even when woken just
         * before a tick. The hardware continues sending idle until detached. */
        vTaskDelay(pdMS_TO_TICKS(wire_ms) + 2);
    }
    esp_rom_gpio_connect_out_signal(s_tx_pin, SIG_GPIO_OUT_IDX, false, false);
    if (started != ESP_OK) {
        gateway_tx_release();
        return PANEL_GATEWAY_TX_START_FAILED;
    }
    if (i2s_channel_disable(s_tx_channel) == ESP_OK) return PANEL_GATEWAY_TX_DONE;
    gateway_tx_release();
    return PANEL_GATEWAY_TX_STOP_FAILED;
}

static __attribute__((noinline)) size_t collector_reply(const bms_gateway_rx_t *rx, uint8_t *out)
{
    if (rx->length != 8 || (uint8_t)rx->frame[0] != PANEL_USB_COLLECTOR_ADDRESS) return 0;
    panel_snapshot_t snapshot;
    return panel_collector_reply((const uint8_t *)rx->frame, rx->length,
                                 panel_bus_snapshot(&snapshot) ? &snapshot : NULL, out);
}

static void gateway_task(void *arg)
{
    (void)arg;
    const rmt_receive_config_t config = {
        .signal_range_min_ns = GATEWAY_RX_FILTER_NS,
        /* Include the final high data/stop run plus the Modbus RTU frame gap. */
        .signal_range_max_ns = 5100000,
    };
    esp_err_t last_error = ESP_OK;
    bool rx_enabled = true;
    bms_gateway_station_t station = {0};
    for (;;) {
        esp_err_t error = ESP_OK;
#ifdef PANEL_BMS_VOLTAGE_TEST
        if(atomic_load(&s_bench_usb)==BENCH_USB_SWITCH)bench_usb_session(rx_enabled);
#endif
        if (!rx_enabled) {
            error = rmt_enable(s_rx_channel);
            rx_enabled = error == ESP_OK;
        }
        if (rx_enabled) error = rmt_receive(s_rx_channel, s_rx_symbols, sizeof(s_rx_symbols), &config);
        if (error != ESP_OK) {
            if (error != last_error) {
                ESP_LOGE(TAG, "RMT receive start failed: %s", esp_err_to_name(error));
                last_error = error;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        last_error = ESP_OK;
        atomic_store(&s_serial_tick, xTaskGetTickCount());
        uint32_t count = 0;
        while (xTaskNotifyWait(0, UINT32_MAX, &count, pdMS_TO_TICKS(GATEWAY_RX_TIMEOUT_MS)) != pdTRUE) {
            atomic_store(&s_serial_tick, xTaskGetTickCount());
            if (xTaskNotifyWait(0, UINT32_MAX, &count, 0) == pdTRUE) break;

            /* The RMT driver must leave its running state before rearming. */
            error = rmt_disable(s_rx_channel);
            if (error != ESP_OK) {
                ESP_LOGW(TAG, "RMT receive timeout recovery failed: %s", esp_err_to_name(error));
                continue;
            }
            rx_enabled = false;
            /* A capture may have completed just before the driver stopped. */
            if (xTaskNotifyWait(0, UINT32_MAX, &count, 0) != pdTRUE) {
                count = 0;
                atomic_fetch_add(&s_rx_retries, 1);
            }
            break;
        }
        if (!count) continue;
        atomic_fetch_add(&s_rx_captures, 1);
        panel_gateway_rx_trace_t trace = {.symbols = (uint16_t)count};
        if (count >= RX_SYMBOLS) {
#ifdef PANEL_BMS_VOLTAGE_TEST
            /* Keep the decodable prefix, but never answer a full capture. */
            bms_gateway_rx_t prefix={0};
            for(unsigned i=0;i<RX_SYMBOLS && !prefix.error;i++){
                const rmt_symbol_word_t sym=s_rx_symbols[i];
                capture_rx_run(&prefix,&trace,sym.level0,sym.duration0);
                capture_rx_run(&prefix,&trace,sym.level1,sym.duration1);
            }
            trace.length=(uint8_t)prefix.length;
            memcpy(trace.bytes,prefix.frame,prefix.length);
#endif
            trace.result = PANEL_GATEWAY_RX_FULL;
            publish_rx_trace(&trace);
            continue;
        }
        bms_gateway_rx_t rx = {0};
        for (unsigned i = 0; i < count; ++i) {
            rmt_symbol_word_t symbol = s_rx_symbols[i];
            capture_rx_run(&rx, &trace, symbol.level0, symbol.duration0);
            capture_rx_run(&rx, &trace, symbol.level1, symbol.duration1);
        }
        /* GPIO reads the pad directly. RMT symbols are already normalized by its input matrix. */
        bms_gateway_rx_finish(&rx, panel_gateway_signal_level(s_gateway_wiring, gpio_get_level(s_rx_pin)));
        uint8_t address = 0;
        uint8_t command = rx.error ? 0 : bms_gateway_command(rx.frame, rx.length, &address);
        trace.command=command;
        trace.address=address;
        if(!rx.error && !command)
            trace.command=bms_gateway_observe(rx.frame,rx.length,&trace.address);
        /* Retain the original address/command for diagnostics on rejected probes. */
        if (command && s_mode != PANEL_USB_READ_ONLY &&
            !bms_gateway_select_station(&station, address, (uint32_t)(esp_timer_get_time()/1000)))
            command = 0;
        trace.result = rx.error ? PANEL_GATEWAY_RX_UART_ERROR :
            !rx.length ? PANEL_GATEWAY_RX_EMPTY :
            command ? PANEL_GATEWAY_RX_PYLON :
            trace.command ? PANEL_GATEWAY_RX_OTHER_ADDRESS : PANEL_GATEWAY_RX_UNMATCHED;
        trace.length = (uint8_t)rx.length;
        memcpy(trace.bytes, rx.frame, rx.length);
        publish_rx_trace(&trace);
        if (rx.error) continue;
        uint8_t reply[PANEL_COLLECTOR_MAX_REPLY];
        if (rx.frame[0] != '~') {
            size_t length = collector_reply(&rx, reply);
            if (length) transmit_reply(reply, length);
            continue;
        }
        if (!command || s_mode==PANEL_USB_READ_ONLY) continue;
        atomic_fetch_add(&s_pylon_queries, 1);

        direct_bms_measurement_t sample;
        uint32_t age_ms = 0;
        const char *reason=NULL;
        bool acquired = panel_bms_gateway_snapshot(&sample, &age_ms, &reason);
#ifdef PANEL_BMS_VOLTAGE_TEST
        bool simulated=false;
        if(acquired && command==0x61){
            portENTER_CRITICAL(&s_rx_trace_lock);
            const bench_voltage_t bench=s_voltage_test;
            portEXIT_CRITICAL(&s_rx_trace_lock);
            simulated=bench_voltage_apply(bench,panel_bus_context_generation(),
                                (uint32_t)(esp_timer_get_time()/1000),command,&sample,age_ms);
        }
#endif
        uint8_t status,blocked=PANEL_GW_NONE;
        if(acquired && command==0x63){
            if(s_preference!=PANEL_USB_COLLECTOR)blocked=PANEL_GW_MODE;
            else if((sample.valid_groups&BMS_LIMITS) && !panel_bus_gateway_permitted(&sample))blocked=PANEL_GW_INVERTER;
            if(blocked)sample.gateway_permits=0;
        }
        size_t length = bms_gateway_reply_status(address,command,acquired ? &sample : NULL,
                                                 age_ms,(char *)reply,&status);
        const panel_gateway_tx_result_t result = transmit_reply(reply, length);
        uint16_t baud=0;
        char pad=probe_finish(reply,length,&rx_enabled,&baud);
        portENTER_CRITICAL(&s_rx_trace_lock);
        const int64_t sent_us=esp_timer_get_time();
        if(command>=0x61 && command<=0x63){
            unsigned index=command-0x61;
            s_pad_result[index]=result==PANEL_GATEWAY_TX_DONE?pad:'!';
            s_pad_baud[index]=baud;
            s_command_us[index]=sent_us;
            memcpy(s_command_reply[index],result==PANEL_GATEWAY_TX_DONE?(char *)reply+7:"!!",2);
        }
        if(command==0x61){
            s_analog.soc_hex[0]=0;
            if(result==PANEL_GATEWAY_TX_DONE && length==116 && reply[7]=='0' && reply[8]=='0')
                memcpy(s_analog.soc_hex,reply+21,2);
        }
        if(command==0x61 && result==PANEL_GATEWAY_TX_DONE){
            if(reply[7]=='0' && reply[8]=='0'){
                s_analog.ok++;
#ifdef PANEL_BMS_VOLTAGE_TEST
                if(simulated)s_bench_replies++;
#endif
            }
            if(reply[7]=='9' && reply[8]=='1'){
                s_analog.unavailable++;
                /* Remember the phase at the failure, not when the screen
                 * is opened. INIT means no sample before the first 61/00. */
                s_analog.last_91=reason && !s_analog.ok && !strcmp(reason,"EMPTY")?"INIT":
                    reason?reason:(age_ms>=BMS_GATEWAY_FRESH_MS?"AGE":"PACK");
                s_analog.stale_ms=age_ms;
            }
        }
        if(command==0x63){
            s_management_us=sent_us;
            s_management_status=result!=PANEL_GATEWAY_TX_DONE?PANEL_GW_TX_FAILED:
                (length==36 && blocked)?blocked:status;
            if(result==PANEL_GATEWAY_TX_DONE && length==36)
                memcpy(s_management,reply+21,10);
            else s_management[0]=0;
        }
        portEXIT_CRITICAL(&s_rx_trace_lock);
        if (result == PANEL_GATEWAY_TX_DONE) {
            atomic_store(&s_pylon_reply_code, ((unsigned)reply[7] << 8) | reply[8]);
            atomic_fetch_add(&s_pylon_replies, 1);
        } else {
            atomic_fetch_add(&s_tx_failures[result], 1);
        }
    }
}

static bool gateway_start(void)
{
    s_tx_pin = panel_gateway_pin(s_gateway_wiring, true);
    s_rx_pin = panel_gateway_pin(s_gateway_wiring, false);
    const bool inverted = (s_gateway_wiring & PANEL_GATEWAY_INVERT) != 0;
    const rmt_rx_channel_config_t rx = {
        .gpio_num = s_rx_pin, .clk_src = RMT_CLK_SRC_DEFAULT,
        /* The LED uses three RMT blocks. RX streams into the larger buffer. */
        .resolution_hz = 1000000, .mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL,
        .flags.invert_in = inverted,
    };
    const rmt_rx_event_callbacks_t rx_callbacks = {.on_recv_done = receive_done};

    /* GPIO mux selection releases the ESP32-C3 USB Serial/JTAG pads. */
    gpio_reset_pin(s_rx_pin);
    gpio_reset_pin(s_tx_pin);
    gateway_tx_level(true);
    gpio_set_direction(s_tx_pin, GPIO_MODE_OUTPUT);
    esp_err_t error = rmt_new_rx_channel(&rx, &s_rx_channel);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "RMT RX channel allocation failed: %s", esp_err_to_name(error));
        goto failed;
    }
    if (gpio_set_pull_mode(s_rx_pin, inverted ? GPIO_PULLDOWN_ONLY : GPIO_PULLUP_ONLY) != ESP_OK ||
        !gateway_tx_init() ||
        rmt_rx_register_event_callbacks(s_rx_channel, &rx_callbacks, NULL) != ESP_OK ||
        rmt_enable(s_rx_channel) != ESP_OK) goto failed;
    if (xTaskCreate(gateway_task, "usb_collector", 5632, NULL, 8, &s_task) == pdPASS) {
        ESP_LOGI(TAG, "Collector UART TX=%d RX=%d invert=%u", s_tx_pin, s_rx_pin, (unsigned)inverted);
        return true;
    }

    rmt_disable(s_rx_channel);
failed:
    if (s_tx_channel) gateway_tx_release();
    if (s_rx_channel) rmt_del_channel(s_rx_channel);
    gpio_reset_pin(s_tx_pin);
    return false;
}

panel_usb_mode_t panel_usb_mode_get(void)
{
    return s_mode;
}

panel_usb_mode_t panel_usb_mode_preference(void)
{
    return s_preference;
}

static bool save_usb_setting(const char *key, uint8_t value)
{
    nvs_handle_t nvs;
    if (nvs_open("panel_usb", NVS_READWRITE, &nvs) != ESP_OK) return false;
    bool saved = nvs_set_u8(nvs, key, value) == ESP_OK && nvs_commit(nvs) == ESP_OK;
    nvs_close(nvs);
    return saved;
}

bool panel_usb_mode_save(panel_usb_mode_t mode)
{
#ifdef PANEL_USB_UNIFIED_RELEASE
    return (unsigned)mode < PANEL_USB_MODE_COUNT && save_usb_setting("mode_v2", (uint8_t)mode);
#else
    return (unsigned)mode < PANEL_USB_MODE_COUNT && save_usb_setting("mode", (uint8_t)mode);
#endif
}

unsigned panel_usb_gateway_wiring_get(void)
{
    return s_gateway_wiring;
}

bool panel_usb_gateway_wiring_save(unsigned wiring)
{
    return wiring <= PANEL_GATEWAY_WIRING_MASK && save_usb_setting("gw_wiring", (uint8_t)wiring);
}

static panel_usb_mode_t detect_boot_mode(void)
{
    /* Restore the native PHY on warm restart before touching the gateway GPIOs.
     * The IDF connection monitor starts true and then follows host SOF packets. */
    usb_serial_jtag_ll_phy_set_defaults();
    const TickType_t start = xTaskGetTickCount();
    unsigned consecutive = 0;
    do {
        vTaskDelay(pdMS_TO_TICKS(20));
        if (usb_serial_jtag_is_connected()) {
            if (++consecutive == 3) return PANEL_USB_NATIVE;
        } else {
            consecutive = 0;
        }
    } while (xTaskGetTickCount() - start < pdMS_TO_TICKS(1500));
    return PANEL_USB_COLLECTOR;
}

void panel_usb_mode_start(void)
{
    nvs_handle_t nvs;
    s_preference = PANEL_USB_AUTO;
    if (nvs_open("panel_usb", NVS_READONLY, &nvs) == ESP_OK) {
        uint8_t mode, wiring;
#ifdef PANEL_USB_UNIFIED_RELEASE
        /* Old fixed USB/gateway selections predate automatic boot selection.
         * Preserve dedicated service roles and every new explicit override.
         * Leave the old key intact for rollback. */
        if (nvs_get_u8(nvs, "mode_v2", &mode) == ESP_OK && mode < PANEL_USB_MODE_COUNT)
            s_preference = mode;
        else if (nvs_get_u8(nvs, "mode", &mode) == ESP_OK &&
                 (mode == PANEL_USB_FACTORY || mode == PANEL_USB_READ_ONLY))
            s_preference = mode;
#else
        if (nvs_get_u8(nvs, "mode", &mode) == ESP_OK && mode < PANEL_USB_MODE_COUNT)
            s_preference = mode;
#endif
        if (nvs_get_u8(nvs, "gw_wiring", &wiring) == ESP_OK && wiring <= PANEL_GATEWAY_WIRING_MASK)
            s_gateway_wiring = wiring;
        nvs_close(nvs);
    }
    s_mode = s_preference == PANEL_USB_AUTO ? detect_boot_mode() : s_preference;
    if (s_mode == PANEL_USB_NATIVE || s_mode == PANEL_USB_FACTORY) {
        if (s_preference != PANEL_USB_AUTO) usb_serial_jtag_ll_phy_set_defaults();
        if (s_mode == PANEL_USB_FACTORY) atomic_store(&s_usb_log, panel_usb_service_start());
        else if (!panel_bus_usb_start()) ESP_LOGE(TAG, "USB Modbus start failed");
    } else {
        atomic_store(&s_serial_started, gateway_start());
    }
}

bool panel_usb_mode_healthy(void)
{
    if (s_mode == PANEL_USB_NATIVE) return panel_bus_usb_healthy();
    if (s_mode == PANEL_USB_FACTORY) return panel_usb_service_software_healthy();
    return atomic_load(&s_serial_started) &&
           (uint32_t)xTaskGetTickCount() - atomic_load(&s_serial_tick) < pdMS_TO_TICKS(2000);
}

bool panel_usb_gateway_active(void)
{
#ifdef PANEL_BMS_VOLTAGE_TEST
    if(atomic_load(&s_bench_usb)!=BENCH_USB_OFF)return false;
#endif
    return atomic_load(&s_serial_started) && s_mode==PANEL_USB_COLLECTOR;
}

panel_gateway_stats_t panel_usb_gateway_stats(void)
{
    panel_gateway_stats_t stats = {0};
    stats.pylon_replies = atomic_load(&s_pylon_replies);
    stats.pylon_queries = atomic_load(&s_pylon_queries);
    stats.rx_captures = atomic_load(&s_rx_captures);
    stats.rx_retries = atomic_load(&s_rx_retries);
    for (unsigned result = PANEL_GATEWAY_TX_LOAD_FAILED; result < PANEL_GATEWAY_TX_RESULT_COUNT; ++result) {
        stats.tx_failures[result] = atomic_load(&s_tx_failures[result]);
    }
    const unsigned reply_code = atomic_load(&s_pylon_reply_code);
    stats.last_reply[0] = (char)(reply_code >> 8);
    stats.last_reply[1] = (char)(reply_code & 0xff);
    portENTER_CRITICAL(&s_rx_trace_lock);
    const int64_t now=esp_timer_get_time();
    for(unsigned i=0;i<3;i++){
        if(now-s_command_us[i]<15000000LL){
            memcpy(stats.command_reply[i],s_command_reply[i],3);
            stats.pad_result[i]=s_pad_result[i];
            if(!stats.pad_baud)stats.pad_baud=s_pad_baud[i];
        }
    }
    if(now-s_management_us<BMS_GATEWAY_FRESH_MS*1000LL){
        stats.management_status=s_management_status;
        memcpy(stats.management,s_management,sizeof(stats.management));
    }
#ifdef PANEL_BMS_VOLTAGE_TEST
    stats.bench_replies=s_bench_replies;
#endif
    stats.analog=s_analog;
    if(now-s_command_us[0]>=BMS_GATEWAY_FRESH_MS*1000LL)stats.analog.soc_hex[0]=0;
    stats.trace = s_rx_trace;
    portEXIT_CRITICAL(&s_rx_trace_lock);
    return stats;
}

void panel_usb_mode_write_log(const char *line, size_t length)
{
    if (!atomic_load(&s_usb_log) || !usb_serial_jtag_is_connected()) return;
    /* Share the factory response lock so log bytes cannot split a response. */
    if (ftrylockfile(stdout) != 0) return;
    (void)usb_serial_jtag_write_bytes(line, length, 0);
    funlockfile(stdout);
}
