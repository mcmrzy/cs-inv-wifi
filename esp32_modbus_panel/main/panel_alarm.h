#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define PANEL_ALARM_DEPTH 128U
#define PANEL_ALARM_HISTORY_DEPTH 32U
#define PANEL_ALARM_LEGACY_SLOTS 67U
#define PANEL_ALARM_INVERTER_SLOTS (PANEL_ALARM_LEGACY_SLOTS + 64U)
#define PANEL_ALARM_SLOTS (PANEL_ALARM_INVERTER_SLOTS + 9U)
#define PANEL_ALARM_3KU_OFFSET 0x1000U
#define PANEL_ALARM_COMM 0x4a00U
#define PANEL_ALARM_LOSS 0x4a01U
#define PANEL_ALARM_UNKNOWN 0x4a02U
#define PANEL_ALARM_JOURNAL 0x4a03U
#define PANEL_ALARM_STORAGE 0x4a04U
#define PANEL_ALARM_DELIVERY 0x4a05U
#define PANEL_ALARM_CLOCK 0x4a06U
#define PANEL_ALARM_GRID_LOW 0x4a07U
#define PANEL_ALARM_GRID_HIGH 0x4a08U
#define PANEL_ALARM_GRID_LOST 0x4a09U
#define PANEL_ALARM_GRID_UNDER_HZ 0x4a0aU
#define PANEL_ALARM_GRID_OVER_HZ 0x4a0bU
#define PANEL_ALARM_LOCAL_COUNT (PANEL_ALARM_GRID_OVER_HZ - PANEL_ALARM_COMM + 1U)
#define PANEL_ALARM_GRID_BITS (31U << (PANEL_ALARM_GRID_LOW-PANEL_ALARM_COMM))
#define PANEL_ALARM_LOCAL_MASK(code) (1U << ((code) - PANEL_ALARM_COMM))
typedef struct __attribute__((packed,aligned(4))) {
    uint32_t serial,epoch,uptime_ms;
    uint16_t code;
    uint8_t source,flags; /* bit0 active; bit1 fault; bit7 timestamp estimated after reboot */
} panel_alarm_event_t;
typedef struct {
    uint32_t occurred,recovered,start_serial,end_serial;
    uint16_t code;
    uint8_t pending;
} panel_alarm_episode_t;
typedef struct {
    uint32_t occurred,recovered;
    uint16_t code;
    bool closed,fault;
} panel_alarm_history_row_t;
typedef struct {
    panel_alarm_history_row_t entries[PANEL_ALARM_HISTORY_DEPTH];
    uint8_t count;
} panel_alarm_history_view_t;
typedef struct __attribute__((packed,aligned(4))) {
    uint32_t magic,next_serial,loss_count;
    uint16_t head,count,words[4];
    uint8_t known,sys_known,sys_active,known_3ku;
    uint32_t last_epoch[PANEL_ALARM_LEGACY_SLOTS];
    panel_alarm_event_t events[PANEL_ALARM_DEPTH];
    char identity[33];
    uint8_t legacy_end[3];
    uint16_t words_3ku[4];
    uint32_t last_epoch_3ku[64];
    uint32_t last_epoch_health[4];
    panel_alarm_episode_t history[PANEL_ALARM_HISTORY_DEPTH];
    uint8_t history_next,history_count;
    /* Append after the complete V4 history, preserving its binary offsets. */
    uint8_t grid_active,frequency_active;
    uint32_t last_epoch_grid[5];
    uint16_t crc;
} panel_alarm_store_t;
typedef struct {
    uint16_t words[4];uint8_t fresh;
    uint32_t now_ms;
    bool reachable,paused,is_3ku,status_missing;
    bool grid_valid,running;
    uint16_t grid_dv,grid_status,grid_mode,grid_low,grid_high;
    uint16_t grid_chz,nominal_chz;
    uint32_t grid_stamp,status_stamp,context;
    uint16_t grid_alerts; /* Debounced local warnings for sound feedback. */
} panel_alarm_sample_t;
typedef struct {
    uint32_t since_ms,last_ms,voltage_stamp,status_stamp;
    uint16_t mode,low,high;
    uint8_t candidate;
    bool tracking;
} panel_grid_edge_t;
typedef struct {
    panel_grid_edge_t voltage,frequency;
    uint32_t context,last_valid_ms;
    bool armed,running;
} panel_grid_monitor_t;
bool panel_alarm_observe_grid(panel_alarm_store_t *,panel_grid_monitor_t *,const panel_alarm_sample_t *);
uint16_t panel_alarm_grid_mask(const panel_alarm_store_t *);
void panel_alarm_init(panel_alarm_store_t *);
void panel_alarm_seal(panel_alarm_store_t *);
bool panel_alarm_validate(const panel_alarm_store_t *);
bool panel_alarm_restore(panel_alarm_store_t *,size_t bytes);
bool panel_alarm_observe(panel_alarm_store_t *,const panel_alarm_sample_t *,bool grace_expired);
bool panel_alarm_observe_health(panel_alarm_store_t *,uint8_t active,uint32_t now_ms);
bool panel_alarm_resync(panel_alarm_store_t *,uint32_t now_ms);
const panel_alarm_event_t *panel_alarm_front(const panel_alarm_store_t *);
bool panel_alarm_assign_time(panel_alarm_store_t *,uint32_t epoch,uint32_t now_ms,uint32_t boot_serial);
bool panel_alarm_pop(panel_alarm_store_t *,uint32_t serial);
int panel_alarm_json(const panel_alarm_event_t *,char *out,size_t size);
bool panel_alarm_history_sync(panel_alarm_store_t *,uint32_t epoch,uint32_t now_ms,uint32_t boot_serial);
void panel_alarm_history_view(const panel_alarm_store_t *,panel_alarm_history_view_t *);
