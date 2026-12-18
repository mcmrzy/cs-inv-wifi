#pragma once
#include "direct_protocol.h"
#include "panel_bms_protocol.h"
#include <string.h>

/* Layout 1, little endian on ESP32-C3. Keep the original 100 byte envelope
 * so the worst case heartbeat and offline replay still fit in 1024 bytes. */
typedef struct {
    uint8_t protocol, groups;
    uint16_t soc;
    uint32_t voltage; /* Pylon mV, others 10 mV */
    int32_t current_10ma;
    uint16_t soh, warning, protection;
    uint16_t min_mv, max_mv, low_dk, high_dk;
    uint16_t charge_dv, discharge_dv, charge_da, discharge_da, cycles;
    uint16_t cells[32];
} panel_bms_wire_t;
_Static_assert(sizeof(panel_bms_wire_t)==DIRECT_BMS_SUMMARY_SIZE &&
               offsetof(panel_bms_wire_t,cells)==36,"panel BMS wire layout");
_Static_assert(PANEL_BMS_CSERGY==1 && PANEL_BMS_JBD_A14==2 && PANEL_BMS_PYLON==3,
               "panel BMS protocol numbers are part of the wire contract");

static inline void panel_bms_encode(direct_bms_summary_t *out,panel_bms_protocol_t protocol,
                                    const direct_bms_measurement_t *b,uint64_t received_ms)
{
    /* Optional words are meaningful only with their group bit. No implicit
     * all-clear, no ARM alarm bitmap conversion and no synthetic cells. */
    panel_bms_wire_t wire={
        .protocol=protocol,.groups=b->valid_groups|b->gateway_permits,
        .soc=b->soc_percent,.soh=b->soh_percent,
        .voltage=b->pylon_system_mv?b->pylon_system_mv:b->voltage_10mv,
        .current_10ma=b->current_10ma,.warning=b->warning,.protection=b->protection,
        .min_mv=b->gateway_cell_min_mv,.max_mv=b->gateway_cell_max_mv,
        .low_dk=b->gateway_temp_dk[0][2],.high_dk=b->gateway_temp_dk[0][1],
        .charge_dv=b->charge_max_decivolt,.discharge_dv=b->discharge_min_decivolt,
        .charge_da=b->gateway_charge,.discharge_da=b->gateway_discharge,.cycles=b->gateway_cycles,
    };
    memcpy(wire.cells,b->cell_mv,sizeof(wire.cells));
    memcpy(out->bytes,&wire,sizeof(wire));
    out->layout=1;
    out->received_ms=received_ms;
    out->acquired=true;
}
