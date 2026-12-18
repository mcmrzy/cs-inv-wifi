#ifndef CSERGY_ENERGY_LEASE_H
#define CSERGY_ENERGY_LEASE_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    ENERGY_LEASE_CHARGE,
    ENERGY_LEASE_DISCHARGE
} energy_lease_direction_t;

typedef enum {
    ENERGY_LEASE_PREPARING,
    ENERGY_LEASE_APPLYING,
    ENERGY_LEASE_ACTIVE,
    ENERGY_LEASE_RESTORING,
    ENERGY_LEASE_FINISHED,
    ENERGY_LEASE_BLOCKED
} energy_lease_phase_t;

typedef enum {
    ENERGY_LEASE_NONE,
    ENERGY_LEASE_APPLY,
    ENERGY_LEASE_RESTORE
} energy_lease_action_t;

typedef enum {
    ENERGY_LEASE_NO_REASON,
    ENERGY_LEASE_DEADLINE,
    ENERGY_LEASE_SOC_LIMIT,
    ENERGY_LEASE_SOC_UNAVAILABLE,
    ENERGY_LEASE_BMS_NOT_READY,
    ENERGY_LEASE_INTERLOCK,
    ENERGY_LEASE_BINDING_CHANGED,
    ENERGY_LEASE_SETTING_CHANGED,
    ENERGY_LEASE_READBACK_UNAVAILABLE,
    ENERGY_LEASE_APPLY_UNCONFIRMED,
    ENERGY_LEASE_RESTORE_UNCONFIRMED,
    ENERGY_LEASE_REBOOT,
    ENERGY_LEASE_CLOCK_RESET
} energy_lease_reason_t;

typedef enum {
    ENERGY_LEASE_OWNER_UNKNOWN,
    ENERGY_LEASE_OWNER_THIS_LEASE,
    ENERGY_LEASE_OWNER_OTHER
} energy_lease_ownership_t;

/* Persist the reservation plus model and setting identity before the first
 * APPLY dispatch. Consult the record on boot before accepting normal writes.
 * BLOCKED means the journal must be retained for reconciliation. */
typedef struct {
    uint64_t binding;
    uint64_t token;
    uint16_t baseline;
    uint16_t temporary;
} energy_lease_record_t;

typedef struct {
    uint64_t binding;
    uint16_t setting;
    uint16_t soc; /* 0..1000 tenths of one percent */
    bool binding_known;
    bool setting_fresh;
    bool soc_fresh;
    bool bms_ready;
    bool permitted; /* Model, configuration and current electrical interlocks. */
    bool writer_idle;
    energy_lease_ownership_t ownership;
} energy_lease_sample_t;

typedef struct {
    energy_lease_phase_t phase;
    energy_lease_action_t action;
    energy_lease_reason_t reason;
    uint64_t binding;
    uint64_t token;
    uint16_t expected;
    uint16_t value;
} energy_lease_decision_t;

typedef struct {
    energy_lease_record_t record;
    energy_lease_direction_t direction;
    energy_lease_phase_t phase;
    energy_lease_reason_t reason;
    uint64_t deadline_ms;
    uint64_t last_ms;
    uint64_t next_restore_ms;
    uint16_t soc_limit;
    uint8_t restore_attempts;
    bool requires_bms;
} energy_lease_t;

/* Use a monotonic boot clock. The caller converts the authenticated window end
 * to its remaining duration once and never extends that duration. */
bool energy_lease_begin(energy_lease_t *lease, energy_lease_record_t record,
    energy_lease_direction_t direction, uint16_t soc_limit, uint64_t now_ms,
    uint64_t duration_ms, bool requires_bms);
bool energy_lease_recover(energy_lease_t *lease, energy_lease_record_t record);

/* Driver integration must serialize compare-and-write with all setting writers,
 * recheck binding and expected before dispatch, and fence RESTORE with the
 * journal token. Record other writers even if they submit the same setting.
 * Ownership cannot be inferred solely from matching the temporary value.
 * Fresh readback must follow settlement of the previous possible write.
 * This module performs no I/O. */
energy_lease_decision_t energy_lease_poll(energy_lease_t *lease, uint64_t now_ms, energy_lease_sample_t sample);

#endif
