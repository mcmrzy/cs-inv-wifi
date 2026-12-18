#include "energy_lease.h"

#include <assert.h>
#include <stdio.h>

static energy_lease_sample_t healthy(void)
{
    return (energy_lease_sample_t){.binding = 12, .setting = 1, .soc = 500,
        .binding_known = true, .setting_fresh = true, .soc_fresh = true,
        .bms_ready = true, .permitted = true, .writer_idle = true};
}

static energy_lease_t start(energy_lease_sample_t *sample, energy_lease_direction_t direction)
{
    const energy_lease_record_t record = {.binding = 12, .token = 42, .baseline = 1, .temporary = 2};
    energy_lease_t lease;
    assert(energy_lease_begin(&lease, record, direction, direction == ENERGY_LEASE_CHARGE ? 800 : 300, 1000, 60000, true));
    energy_lease_decision_t apply = energy_lease_poll(&lease, 1000, *sample);
    assert(apply.action == ENERGY_LEASE_APPLY && apply.expected == 1 && apply.value == 2 && apply.binding == 12 && apply.token == 42);
    sample->setting = 2;
    sample->ownership = ENERGY_LEASE_OWNER_THIS_LEASE;
    assert(energy_lease_poll(&lease, 1200, *sample).phase == ENERGY_LEASE_ACTIVE);
    return lease;
}

static void restore_is_confirmed_after_expiry(void)
{
    energy_lease_sample_t sample = healthy();
    energy_lease_t lease = start(&sample, ENERGY_LEASE_CHARGE);
    assert(energy_lease_poll(&lease, 60999, sample).phase == ENERGY_LEASE_ACTIVE);
    energy_lease_decision_t restore = energy_lease_poll(&lease, 61000, sample);
    assert(restore.action == ENERGY_LEASE_RESTORE && restore.expected == 2 && restore.value == 1);
    assert(restore.reason == ENERGY_LEASE_DEADLINE);
    sample.setting = 1;
    assert(energy_lease_poll(&lease, 61500, sample).phase == ENERGY_LEASE_FINISHED);
}

static void only_restore_with_fresh_evidence_of_ownership(void)
{
    energy_lease_sample_t sample = healthy();
    energy_lease_t lease = start(&sample, ENERGY_LEASE_DISCHARGE);
    sample.soc = 300;
    sample.setting_fresh = false;
    energy_lease_decision_t waiting = energy_lease_poll(&lease, 1500, sample);
    assert(waiting.phase == ENERGY_LEASE_RESTORING && waiting.action == ENERGY_LEASE_NONE);
    assert(waiting.reason == ENERGY_LEASE_SOC_LIMIT);
    sample.setting_fresh = true;
    sample.ownership = ENERGY_LEASE_OWNER_OTHER;
    energy_lease_decision_t manual = energy_lease_poll(&lease, 1600, sample);
    assert(manual.phase == ENERGY_LEASE_FINISHED && manual.action == ENERGY_LEASE_NONE);
    assert(manual.reason == ENERGY_LEASE_SETTING_CHANGED);
}

static void release_on_bms_loss_and_stop_on_binding_change(void)
{
    energy_lease_sample_t sample = healthy();
    energy_lease_t lease = start(&sample, ENERGY_LEASE_CHARGE);
    sample.bms_ready = false;
    assert(energy_lease_poll(&lease, 1600, sample).reason == ENERGY_LEASE_BMS_NOT_READY);
    sample.binding = 13;
    energy_lease_decision_t replaced = energy_lease_poll(&lease, 1601, sample);
    assert(replaced.phase == ENERGY_LEASE_BLOCKED && replaced.action == ENERGY_LEASE_NONE);
    assert(replaced.reason == ENERGY_LEASE_BINDING_CHANGED);
}

static void recover_only_as_restore_and_wait_for_inflight_write(void)
{
    energy_lease_sample_t sample = healthy();
    const energy_lease_record_t record = {.binding = 12, .token = 42, .baseline = 1, .temporary = 2};
    energy_lease_t lease;
    assert(energy_lease_recover(&lease, record));
    sample.setting = 2;
    sample.writer_idle = false;
    assert(energy_lease_poll(&lease, 0, sample).action == ENERGY_LEASE_NONE);
    sample.writer_idle = true;
    assert(energy_lease_poll(&lease, 1, sample).action == ENERGY_LEASE_NONE);
    sample.ownership = ENERGY_LEASE_OWNER_THIS_LEASE;
    const energy_lease_decision_t restore = energy_lease_poll(&lease, 2, sample);
    assert(restore.action == ENERGY_LEASE_RESTORE && restore.reason == ENERGY_LEASE_REBOOT);
}

static void block_if_restore_cannot_be_confirmed(void)
{
    energy_lease_sample_t sample = healthy();
    energy_lease_t lease = start(&sample, ENERGY_LEASE_CHARGE);
    sample.soc_fresh = false;
    assert(energy_lease_poll(&lease, 1500, sample).action == ENERGY_LEASE_RESTORE);
    assert(energy_lease_poll(&lease, 1600, sample).action == ENERGY_LEASE_NONE);
    assert(energy_lease_poll(&lease, 3500, sample).action == ENERGY_LEASE_RESTORE);
    assert(energy_lease_poll(&lease, 5500, sample).action == ENERGY_LEASE_RESTORE);
    assert(energy_lease_poll(&lease, 7500, sample).reason == ENERGY_LEASE_RESTORE_UNCONFIRMED);
}

static void never_apply_at_reserve_or_without_fresh_setting(void)
{
    energy_lease_sample_t sample = healthy();
    energy_lease_t lease;
    const energy_lease_record_t record = {.binding = 12, .token = 42, .baseline = 1, .temporary = 2};
    assert(!energy_lease_begin(&lease, record, ENERGY_LEASE_DISCHARGE, 300, UINT64_MAX-1, 2, true));
    assert(energy_lease_begin(&lease, record, ENERGY_LEASE_DISCHARGE, 300, 1000, 60000, true));
    sample.soc = 300;
    assert(energy_lease_poll(&lease, 1100, sample).phase == ENERGY_LEASE_FINISHED);
    assert(energy_lease_begin(&lease, record, ENERGY_LEASE_DISCHARGE, 300, 1000, 60000, true));
    sample.soc = 500;
    sample.setting_fresh = false;
    assert(energy_lease_poll(&lease, 1100, sample).action == ENERGY_LEASE_NONE);
    assert(energy_lease_poll(&lease, 61000, sample).phase == ENERGY_LEASE_FINISHED);
}

int main(void)
{
    restore_is_confirmed_after_expiry();
    only_restore_with_fresh_evidence_of_ownership();
    release_on_bms_loss_and_stop_on_binding_change();
    recover_only_as_restore_and_wait_for_inflight_write();
    block_if_restore_cannot_be_confirmed();
    never_apply_at_reserve_or_without_fresh_setting();
    puts("energy lease tests passed");
    return 0;
}
