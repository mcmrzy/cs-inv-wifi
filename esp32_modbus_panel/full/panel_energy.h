#pragma once

#include "panel_types.h"

enum { PANEL_ENERGY_DAYS=7 };
typedef struct {
    int32_t day; /* Local calendar day, seconds since Unix epoch / 86400. */
    uint32_t pv_wh, load_wh, seconds; /* Coverage excludes all gaps. */
} panel_energy_day_t;

typedef struct {
    uint32_t context;
    uint16_t pv_w, load_w;
    uint8_t address, profile;
} panel_energy_sample_t;

/* The bridge provides a short locked read. NVS is never accessed under its lock. */
bool panel_energy_extract(const panel_snapshot_t *s, panel_energy_sample_t *out);
bool panel_energy_sample(panel_energy_sample_t *out);

/* Single writer on main_loop. The poll entry point throttles itself to 1 Hz. */
void panel_energy_poll(void);
/* Concurrent display/phone reads. 0 = today. False means no measured coverage. */
bool panel_energy_get(unsigned days_ago, panel_energy_day_t *out);
