#pragma once
#include "panel_types.h"
#include "panel_bms_protocol.h"
#include "direct_link.h"
#include "direct_ui.h"
#define FULL_MB_MEASUREMENT_FRESH_MS 2000U
typedef struct {
    RunParamDef measurement;
    direct_dsp_status_t status;
    direct_bms_measurement_t bms;
#ifdef PANEL_USB_UNIFIED_RELEASE
    char pylon_dump[PANEL_PYLON_DUMP_SIZE];
#endif
    uint32_t context, bms_generation, measured_ms, status_ms, bms_ms, polls, errors;
    bool status_valid,lcd_12ku;
} full_panel_link_sample_t;
/* On contention, leave the last sample and its original timestamps intact. */
bool full_panel_try_link_sample(full_panel_link_sample_t *out);
uint32_t full_panel_bms_generation(void);
enum { PANEL_HOME_GRID, PANEL_HOME_SOLAR, PANEL_HOME_BATTERY, PANEL_HOME_LOAD, PANEL_HOME_COUNT };
enum { PANEL_HOME_POWER=1U, PANEL_HOME_VOLTAGE=2U, PANEL_HOME_SOC=4U };
typedef struct {
    int32_t watts;
    uint16_t decivolts;
    uint8_t available,fresh;
} panel_home_meter_t;
typedef struct {
    panel_home_meter_t meter[PANEL_HOME_COUNT];
    uint8_t battery_soc;
    int8_t battery_direction; /* -1 charging, +1 discharging, 0 unknown or idle. */
    /* Current follows each displayed voltage (PV1 on dual MPPT units). */
    int16_t deciamps[PANEL_HOME_COUNT];
    uint8_t current_available,current_fresh;
    /* Per-unit nameplate values. Zero means no confirmed rating. */
    uint16_t rated_watts,pv_max_watts;
} panel_home_readings_t;
/* LCD readings use independent evidence. After a pause, only newer samples count as live. */
void full_mb_home(const panel_snapshot_t *,const uint32_t *after,panel_home_readings_t *);

/* Internal cloud command selector outside the scalar configuration indices. */
#define FULL_MB_AC_POWER_INDEX 0xff00U

/* Cloud-only selectors after the legacy wire fields in a Modbus snapshot. */
#define FULL_MB_POWER_SAVING 0xff10U
#define FULL_MB_AUTO_FREQUENCY 0xff11U
#define FULL_MB_BATTERY_OPEN_ALARM 0xff12U
#define FULL_MB_INVERTER_MUTE 0xff13U
/* Additional observations. Only explicitly mapped selectors accept writes. */
#define FULL_MB_PANEL_READBACKS(X) \
    X(BATTERY_MODE, "set_modbus_battery_mode", 0x4107, 1) \
    X(BATTERY_MODE_3KU, "set_modbus_3ku_battery_mode", 0x4107, 1) \
    X(BATTERY_LOW_ALARM, "set_modbus_battery_low_alarm_voltage", 0x4108, 10) \
    X(BATTERY_CV, "set_modbus_battery_cv_voltage", 0x410a, 10) \
    X(BATTERY_FLOAT, "set_modbus_battery_float_voltage", 0x410b, 10) \
    X(PARALLEL_MODE, "set_modbus_parallel_mode", 0x4110, 1) \
    X(OUTPUT2_CUTOFF, "set_modbus_output2_cutoff_voltage", 0x4118, 10) \
    X(OUTPUT2_DURATION, "set_modbus_output2_duration", 0x4119, 1) \
    X(GENERATOR_ENABLED, "set_modbus_generator_enabled", 0x411a, 1) \
    X(INVERTER_AUTO_BLANK, "set_modbus_inverter_auto_blank", 0x4125, 1) \
    X(RELAY_SOFT_START, "set_modbus_relay_soft_start", 0x412c, 1) \
    X(AUTO_HOME, "set_modbus_auto_home", 0x4131, 1)

enum {
    FULL_MB_PANEL_READBACK_BASE = FULL_MB_INVERTER_MUTE,
#define FULL_MB_READBACK_INDEX(index, key, address, scale) FULL_MB_PANEL_##index,
    FULL_MB_PANEL_READBACKS(FULL_MB_READBACK_INDEX)
#undef FULL_MB_READBACK_INDEX
    FULL_MB_CLOUD_CONFIG_END
};
#define FULL_MB_CLOUD_CONFIG_COUNT (CTRL_PARAM_COUNT + FULL_MB_CLOUD_CONFIG_END - FULL_MB_POWER_SAVING)
bool full_modbus_cloud_config_snapshot(uint16_t *, bool *, uint32_t *);
bool full_mb_measurement(const panel_snapshot_t *,RunParamDef *,uint32_t *received_ms);
typedef enum {FULL_MB_DATA_READY,FULL_MB_DATA_MISSING,FULL_MB_DATA_STALE,FULL_MB_DATA_INVALID} full_mb_data_state_t;
full_mb_data_state_t full_mb_measurement_check(const panel_snapshot_t *,uint16_t *problem_register);
bool full_mb_status(const panel_snapshot_t *,direct_dsp_status_t *,uint32_t *received_ms);
void full_mb_battery(const panel_snapshot_t *,direct_inverter_battery_t *);
bool full_mb_read_config(const panel_snapshot_t *,uint16_t index,bool wire,uint16_t *value);
bool full_mb_make_write(const panel_snapshot_t *,uint16_t index,uint16_t value,bool wire,panel_command_t *);
bool full_mb_config_writable(const panel_snapshot_t *,uint16_t index);
const char *full_mb_registry_model(const panel_snapshot_t *);
const char *full_modbus_registry_model(void);

/* The V3 cloud frame can publish available words when the full DSP view is incomplete. */
bool full_mb_partial_telemetry(const panel_snapshot_t *,RunParamDef *,bool words[RUN_PARAM_WORDS]);
bool direct_modbus_get_partial_telemetry(RunParamDef *,bool words[RUN_PARAM_WORDS]);
