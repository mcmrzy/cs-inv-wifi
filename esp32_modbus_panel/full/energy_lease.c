#include "energy_lease.h"

enum { MAX_LEASE_MS = 24 * 60 * 60 * 1000, RESTORE_DELAY_MS = 2000, MAX_RESTORE_ATTEMPTS = 3 };

static bool record_valid(energy_lease_record_t record)
{
    return record.binding != 0 && record.token != 0 && record.baseline != record.temporary;
}

bool energy_lease_begin(energy_lease_t *lease, energy_lease_record_t record,
    energy_lease_direction_t direction, uint16_t soc_limit, uint64_t now_ms,
    uint64_t duration_ms, bool requires_bms)
{
    if (!lease || !record_valid(record) || soc_limit > 1000 || !duration_ms ||
        duration_ms > MAX_LEASE_MS || duration_ms > UINT64_MAX - now_ms ||
        (direction != ENERGY_LEASE_CHARGE && direction != ENERGY_LEASE_DISCHARGE)) {
        return false;
    }

    *lease = (energy_lease_t){.record = record, .direction = direction,
        .phase = ENERGY_LEASE_PREPARING, .soc_limit = soc_limit,
        .deadline_ms = now_ms + duration_ms, .last_ms = now_ms, .requires_bms = requires_bms};
    return true;
}

bool energy_lease_recover(energy_lease_t *lease, energy_lease_record_t record)
{
    if (!lease || !record_valid(record)) {
        return false;
    }

    *lease = (energy_lease_t){.record = record, .phase = ENERGY_LEASE_RESTORING,
        .reason = ENERGY_LEASE_REBOOT};
    return true;
}

static energy_lease_decision_t decision(const energy_lease_t *lease, energy_lease_action_t action)
{
    return (energy_lease_decision_t){.phase = lease->phase, .action = action,
        .reason = lease->reason, .binding = lease->record.binding, .token = lease->record.token,
        .expected = action == ENERGY_LEASE_APPLY ? lease->record.baseline : lease->record.temporary,
        .value = action == ENERGY_LEASE_APPLY ? lease->record.temporary : lease->record.baseline};
}

static energy_lease_decision_t end(energy_lease_t *lease, energy_lease_phase_t phase, energy_lease_reason_t reason)
{
    lease->phase = phase;
    lease->reason = reason;
    return decision(lease, ENERGY_LEASE_NONE);
}

static energy_lease_reason_t stopping_reason(const energy_lease_t *lease, uint64_t now_ms,
    energy_lease_sample_t sample)
{
    if (now_ms < lease->last_ms) return ENERGY_LEASE_CLOCK_RESET;
    if (now_ms >= lease->deadline_ms) return ENERGY_LEASE_DEADLINE;
    if (!sample.binding_known || !sample.permitted) return ENERGY_LEASE_INTERLOCK;
    if (lease->requires_bms && !sample.bms_ready) return ENERGY_LEASE_BMS_NOT_READY;
    if (!sample.soc_fresh || sample.soc > 1000) return ENERGY_LEASE_SOC_UNAVAILABLE;
    if (lease->direction == ENERGY_LEASE_CHARGE ? sample.soc >= lease->soc_limit : sample.soc <= lease->soc_limit) {
        return ENERGY_LEASE_SOC_LIMIT;
    }
    return ENERGY_LEASE_NO_REASON;
}

energy_lease_decision_t energy_lease_poll(energy_lease_t *lease, uint64_t now_ms, energy_lease_sample_t sample)
{
    if (lease->phase == ENERGY_LEASE_FINISHED || lease->phase == ENERGY_LEASE_BLOCKED) {
        return decision(lease, ENERGY_LEASE_NONE);
    }
    if (sample.binding_known && sample.binding != lease->record.binding) {
        energy_lease_phase_t phase = lease->phase == ENERGY_LEASE_PREPARING ? ENERGY_LEASE_FINISHED : ENERGY_LEASE_BLOCKED;
        return end(lease, phase, ENERGY_LEASE_BINDING_CHANGED);
    }

    if (lease->phase != ENERGY_LEASE_RESTORING) {
        energy_lease_reason_t reason = stopping_reason(lease, now_ms, sample);
        if (reason == ENERGY_LEASE_NO_REASON && lease->phase == ENERGY_LEASE_ACTIVE &&
            (!sample.setting_fresh || sample.ownership == ENERGY_LEASE_OWNER_UNKNOWN)) {
            reason = ENERGY_LEASE_READBACK_UNAVAILABLE;
        }
        if (reason != ENERGY_LEASE_NO_REASON) {
            if (lease->phase == ENERGY_LEASE_PREPARING) {
                return end(lease, ENERGY_LEASE_FINISHED, reason);
            }
            lease->phase = ENERGY_LEASE_RESTORING;
            lease->reason = reason;
        }
    }
    if (now_ms < lease->last_ms) lease->next_restore_ms = now_ms;
    lease->last_ms = now_ms;

    if (!sample.binding_known || !sample.setting_fresh || !sample.writer_idle) {
        return decision(lease, ENERGY_LEASE_NONE);
    }

    switch (lease->phase) {
    case ENERGY_LEASE_PREPARING:
        if (sample.setting != lease->record.baseline) {
            return end(lease, ENERGY_LEASE_FINISHED, ENERGY_LEASE_SETTING_CHANGED);
        }
        lease->phase = ENERGY_LEASE_APPLYING;
        return decision(lease, ENERGY_LEASE_APPLY);
    case ENERGY_LEASE_APPLYING:
        if (sample.setting != lease->record.temporary) {
            energy_lease_reason_t reason = sample.setting == lease->record.baseline ?
                ENERGY_LEASE_APPLY_UNCONFIRMED : ENERGY_LEASE_SETTING_CHANGED;
            return end(lease, ENERGY_LEASE_FINISHED, reason);
        }
        if (sample.ownership == ENERGY_LEASE_OWNER_OTHER) {
            return end(lease, ENERGY_LEASE_FINISHED, ENERGY_LEASE_SETTING_CHANGED);
        }
        if (sample.ownership != ENERGY_LEASE_OWNER_THIS_LEASE) break;
        lease->phase = ENERGY_LEASE_ACTIVE;
        return decision(lease, ENERGY_LEASE_NONE);
    case ENERGY_LEASE_ACTIVE:
        if (sample.setting != lease->record.temporary || sample.ownership == ENERGY_LEASE_OWNER_OTHER) {
            return end(lease, ENERGY_LEASE_FINISHED, ENERGY_LEASE_SETTING_CHANGED);
        }
        break;
    case ENERGY_LEASE_RESTORING:
        if (sample.setting == lease->record.baseline) {
            return end(lease, ENERGY_LEASE_FINISHED, lease->reason);
        }
        if (sample.setting != lease->record.temporary || sample.ownership == ENERGY_LEASE_OWNER_OTHER) {
            return end(lease, ENERGY_LEASE_FINISHED, ENERGY_LEASE_SETTING_CHANGED);
        }
        if (sample.ownership != ENERGY_LEASE_OWNER_THIS_LEASE) break;
        if (now_ms < lease->next_restore_ms) break;
        if (lease->restore_attempts >= MAX_RESTORE_ATTEMPTS) {
            return end(lease, ENERGY_LEASE_BLOCKED, ENERGY_LEASE_RESTORE_UNCONFIRMED);
        }
        lease->restore_attempts++;
        lease->next_restore_ms = now_ms > UINT64_MAX - RESTORE_DELAY_MS ? UINT64_MAX : now_ms + RESTORE_DELAY_MS;
        return decision(lease, ENERGY_LEASE_RESTORE);
    case ENERGY_LEASE_FINISHED:
    case ENERGY_LEASE_BLOCKED:
        break;
    }
    return decision(lease, ENERGY_LEASE_NONE);
}
