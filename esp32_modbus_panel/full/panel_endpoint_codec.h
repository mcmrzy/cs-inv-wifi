#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char host[64];
    uint16_t port;
    uint32_t revision;
} panel_endpoint_t;

bool panel_endpoint_key(const char *hex_key, uint8_t key[32]);
bool panel_endpoint_host_valid(const char *host);
bool panel_endpoint_decode(const char *payload, const char *signature, const uint8_t key[32],
                           const char *device_sn, panel_endpoint_t *out);
