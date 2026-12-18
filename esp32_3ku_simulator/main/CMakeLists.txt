idf_component_register(SRCS "main.c" "simulator.c" "../../esp32_modbus_panel/main/panel_modbus.c"
    INCLUDE_DIRS "." "../../esp32_modbus_panel/main"
    PRIV_REQUIRES esp_driver_uart esp_driver_gpio)
