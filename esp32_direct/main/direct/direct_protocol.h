#ifndef DIRECT_PROTOCOL_H
#define DIRECT_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ARM App(10): [0]=0x01, [1]=command+payload length, [2]=command,
 * CRC16/Modbus low byte first. Length on the wire is byte[1]+4. */
#define DIRECT_DSP_MAX_FRAME 128U
#define DIRECT_DSP_CMD04_LEN 69U
#define DIRECT_DSP_CONFIG_COUNT 84U

typedef struct {
    uint32_t fault;
    uint16_t inverter_status[3];
    uint16_t warning[3];
    uint8_t mode;
} direct_dsp_status_t;

bool direct_dsp_parse_cmd03(const uint8_t *frame, size_t len,
                          direct_dsp_status_t *out);
bool direct_dsp_parse_cmd25(const uint8_t *frame, size_t len,
                          uint16_t values[DIRECT_DSP_CONFIG_COUNT],
                          bool valid[DIRECT_DSP_CONFIG_COUNT]);
/* Only commands active in App(10) ProcessDspCom are accepted. Values retain
 * the original Collector units; paired writes require both known values. */
bool direct_dsp_config_writable(uint16_t index);
size_t direct_dsp_make_config_write(uint16_t index, uint16_t value,
                          const uint16_t values[DIRECT_DSP_CONFIG_COUNT],
                          const bool valid[DIRECT_DSP_CONFIG_COUNT],
                          uint8_t out[16]);
size_t direct_dsp_make_charge_write(uint16_t bulk, uint16_t floating,
                                    uint16_t cutoff, uint8_t out[11]);

typedef struct {
    uint16_t grid_v;
    int16_t grid_i;
    uint16_t grid_hz_tenths;
    int16_t grid_w;
    int16_t grid_va;
    uint16_t grid_percent;
    uint16_t inverter_v;
    int16_t inverter_i;
    uint16_t inverter_hz_tenths;
    int16_t inverter_w;
    int16_t inverter_va;
    uint16_t inverter_percent;
    uint16_t load_v;
    int16_t load_i;
    uint16_t load_hz_tenths;
    int16_t load_w;
    int16_t load_va;
    uint16_t load_percent;
    uint16_t battery_v_tenths;
    int16_t battery_i_tenths;
    int16_t battery_w;
    uint16_t battery_soc;
    uint16_t bus_v_tenths;
    int16_t bus_i;
    uint16_t pv1_v;
    uint16_t pv1_i;
    uint16_t pv2_v;
    uint16_t pv2_i;
    uint16_t pv1_w;
    uint16_t pv2_w;
    uint16_t pv_total_w;
    int16_t inverter_temp_tenths;
} direct_dsp_measurement_t;

enum { PYLON_WAIT, PYLON_SILENT, PYLON_RX, PYLON_CHECK, PYLON_RTN, PYLON_FORMAT, PYLON_OK };
typedef struct {
    uint8_t selector, status, detail, tag, count;
    bool partial, module_header;
    char head[21]; /* First 20 ASCII hex digits after SOI, never control data. */
} direct_pylon_trace_t;

/* JBD UP Modbus A14 p.5, live input 0x1028. Not the history event
 * status, nor a field in the DD A5 General V4 protocol. */
enum { JBD_A14_SLEEP=0, JBD_A14_SELF_TEST=1, JBD_A14_RUNNING=2,
       JBD_A14_UPDATING=3, JBD_A14_SLEEP_PENDING=4 };
/* Local diagnostics only. 1..11 are FC04 exception codes, 0 = not tried. */
enum { JBD_READ_OK=12, JBD_READ_TIMEOUT, JBD_READ_CRC, JBD_READ_IO, JBD_READ_LATE, JBD_READ_FRAME };
typedef struct {
    uint16_t demand[4], state, run, run_check;
    uint8_t block, limits, status, range; /* FC04 registers ending at 1039 */
    uint16_t version[5]; /* FC04 1051..1055, diagnostic only */
    uint8_t version_result;
    uint8_t member_addr, member_result;
    uint16_t member_run;
    char model[32]; /* JBD General V4 read 05, local identification only */
} direct_jbd_trace_t;

typedef struct {
    uint8_t address;
    int32_t current_10ma;
    uint32_t voltage_10mv;
    uint16_t soc_percent;
    uint16_t soh_percent;
    /* Preserve wire values. BBJ and CSERGY use 0.1%, legacy Modbus uses 1%.
     * Zero keeps legacy/manual whole-percent snapshots compatible. */
    uint8_t percent_divisor;
    uint16_t warning;
    uint16_t protection;
    uint16_t cell_mv[32];
    /* Optional pack limits, available only when the battery protocol supplies
     * all three values. Zero means no limits were acquired. */
    uint16_t charge_max_deciamp, charge_max_decivolt, discharge_min_decivolt;
    /* Independent positive grants. Only protocols with explicit management
     * data populate these fields. The two currents are Pylon wire words. */
    uint16_t gateway_charge, gateway_discharge;
    uint8_t gateway_permits;
    /* Acquisition evidence is not part of the serialized BMS wire format. */
    uint8_t valid_groups;
    bool gateway_alarm_words; /* warning/protection already mapped to Pylon 0x62. */
    uint32_t pack_ms, alarms_ms, limits_ms, cells_ms;
    /* Single-pack 0x61 data shares the validated pack timestamp.
     * Temperatures in 0.1 K, indexed by cell/MOS/PCB and mean/high/low.
     * Zero means unavailable, including after a failed acquisition. */
    uint16_t gateway_cycles;
    uint16_t gateway_cell_max_mv, gateway_cell_min_mv; /* pack summary, never cell indices */
    uint16_t gateway_temp_dk[3][3];
    bool gateway_pack_info;
    /* Pylon V3.5 raw mV for display. Control continues to use voltage_10mv.
     * 61 is a group average, 42 is one module. Zero means unavailable. */
    uint16_t pylon_system_mv, module_mv;
    uint16_t pylon_max_cycles;
    uint8_t pylon_min_soh;
    direct_pylon_trace_t pylon_42;
    uint16_t pylon_raw_charge, pylon_raw_discharge;
    uint8_t pylon_raw_flags; /* Only meaningful with fresh Pylon BMS_LIMITS. */
    direct_jbd_trace_t jbd;
} direct_bms_measurement_t;
enum { BMS_PACK=1, BMS_ALARMS=2, BMS_LIMITS=4, BMS_CELLS=8 };

static inline bool direct_bms_pack_valid(const direct_bms_measurement_t *b)
{
    unsigned scale=b->percent_divisor?b->percent_divisor:1U;
    /* Do not promote decoded unavailable-register sentinels to pack data. */
    return b->voltage_10mv>0 && b->voltage_10mv!=327670U && b->voltage_10mv!=655350U &&
        b->current_10ma!=327670 && b->current_10ma!=-327680 &&
        b->soc_percent<=100U*scale && b->soh_percent<=100U*scale;
}

static inline bool direct_bms_fresh(const direct_bms_measurement_t *b,unsigned group,
                                    uint32_t age,uint32_t ttl)
{
    uint32_t stamp=group==BMS_ALARMS?b->alarms_ms:group==BMS_LIMITS?b->limits_ms:
                   group==BMS_CELLS?b->cells_ms:b->pack_ms;
    return (b->valid_groups & group) && age<ttl && b->pack_ms+age-stamp<ttl;
}


/* Physical pack SOC for display. A measured zero is valid. */
static inline bool direct_bms_live_soc_tenths(const direct_bms_measurement_t *b,
                                              uint32_t age_ms,uint16_t *out)
{
    if(!direct_bms_fresh(b,BMS_PACK,age_ms,5000U) || !direct_bms_pack_valid(b) ||
       (b->percent_divisor>1 && b->percent_divisor!=10))return false;
    *out=b->percent_divisor==10?b->soc_percent:(uint16_t)(10U*b->soc_percent);
    return true;
}

static inline uint16_t direct_bms_percent(const direct_bms_measurement_t *m,
                                          uint16_t raw)
{
    return (uint16_t)(raw / (m->percent_divisor ? m->percent_divisor : 1U));
}

uint16_t direct_crc16(const uint8_t *data, size_t len);
bool direct_dsp_validate(const uint8_t *frame, size_t len);
size_t direct_dsp_make_request(uint8_t command, int32_t bms_current_ma,
                               uint16_t bms_voltage, uint16_t bms_soc,
                               uint8_t out[9]);
bool direct_dsp_parse_cmd04(const uint8_t *frame, size_t len,
                            direct_dsp_measurement_t *out);
size_t direct_bms_make_query(uint8_t address, uint16_t start,
                             uint16_t words, uint8_t out[8]);
bool direct_bms_parse_modbus(const uint8_t *frame, size_t len,
                             uint8_t expected_address,
                             direct_bms_measurement_t *out);
size_t direct_bms_make_7c_query(uint8_t out[7]);
bool direct_bms_parse_7c(const uint8_t *frame, size_t len,
                         direct_bms_measurement_t *out);

/* Existing L10 heartbeat v3 BMS layout, not the native BBJ wire frame. */
#define DIRECT_BMS_SUMMARY_LAYOUT 0U
#define DIRECT_BMS_SUMMARY_SIZE 100U
typedef struct {
    uint8_t bytes[DIRECT_BMS_SUMMARY_SIZE];
    uint64_t received_ms;
    bool acquired;
    uint8_t layout; /* Zero-initialized CMD08/BBJ or panel layout 1. */
} direct_bms_summary_t;

/* A complete CRC-valid 0x01 reply only; leave out unchanged on failure.
 * Incompatible L10 warning/protection/fault fields remain reserved zero. */
bool direct_bms_encode_summary_7c(const uint8_t *frame, size_t len,
                                 uint8_t out[DIRECT_BMS_SUMMARY_SIZE]);

/* BMS Boot(9)/bmsBoot(7) wire codec only. No live OTA transport is enabled. */
typedef struct {
    uint8_t command;
    uint8_t device_type;
    uint8_t firmware_type;
    uint8_t error;
    uint8_t boot_type;
    uint8_t hardware_type_high;
    uint8_t hardware_type_low;
    uint8_t block_size_low;
} direct_bms_boot_reply_t;

size_t direct_bms_boot_make_frame(const uint8_t *payload, size_t payload_len,
                                  uint8_t *out, size_t out_capacity);
bool direct_bms_boot_parse_reply(const uint8_t *frame, size_t len,
                                 uint8_t expected_command,
                                 direct_bms_boot_reply_t *out);

#endif
