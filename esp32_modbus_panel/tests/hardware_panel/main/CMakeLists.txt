set(direct "${CMAKE_CURRENT_LIST_DIR}/../../../../esp32_direct/main/direct")
set(panel "${CMAKE_CURRENT_LIST_DIR}/../../../full")

idf_component_register(
    SRCS
        panel_test.c
        "${direct}/direct_keys.c"
        "${direct}/direct_key_codec.c"
        "${direct}/direct_gfx.c"
        "${direct}/direct_gfx_assets.c"
        "${direct}/status_led.c"
        "${direct}/status_led_rmt.c"
        "${panel}/panel_buzzer.c"
    INCLUDE_DIRS "${direct}" "${panel}"
    PRIV_REQUIRES esp_driver_gpio esp_driver_spi esp_driver_rmt esp_driver_ledc esp_timer
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    PANEL_FULL_DIRECT=1
    CONFIG_DIRECT_KEY_BS818A=1
    CONFIG_DIRECT_KEY_CLOCK_PIN=3
    CONFIG_DIRECT_KEY_DATA_PIN=2
    CONFIG_DIRECT_BUZZ_PIN=10
    CONFIG_DIRECT_BUZZ_ACTIVE_LEVEL=1
)
if(PANEL_GPIO_INPUT_TEST)
    if(NOT CONFIG_ESP_CONSOLE_NONE OR NOT CONFIG_ESP_CONSOLE_SECONDARY_NONE)
        message(FATAL_ERROR "GPIO18/19 input test requires both consoles disabled")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PANEL_GPIO_INPUT_TEST=1)
endif()
