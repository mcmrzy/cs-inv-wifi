#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char mqtt_host[64];
    uint16_t mqtt_port;
    char weather_forecast_url[160];
    char weather_city_url[160];
    char weather_location_url[160];
    char ota_origin[96];
} panel_servers_t;

void panel_servers_init(void);
const panel_servers_t *panel_servers_active(void);
bool panel_servers_read(panel_servers_t *settings);
bool panel_servers_save(const panel_servers_t *settings);
bool panel_servers_set_text(panel_servers_t *settings, const char *key, const char *value);
bool panel_servers_allow_ota(const char *url);
