#pragma once

#include "panel_endpoint_codec.h"

void panel_endpoint_migration_init(void);
void panel_endpoint_migration_tick(bool provisioning);
bool panel_endpoint_migration_accept(const char *payload, const char *signature);
bool panel_endpoint_migration_route(panel_endpoint_t *route);
