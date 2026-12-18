#include "simulator.h"

/* CVTE 3KU address table V1.20. One steady 24 V PV/charging operating point. */
static const uint16_t operating_values[0x0366] = {
    /* SIM3KU0000000001, a synthetic serial number. */
    [0x0000] = 0x5349, [0x0001] = 0x4d33, [0x0002] = 0x4b55,
    [0x0003] = 0x3030, [0x0004] = 0x3030, [0x0005] = 0x3030,
    [0x0006] = 0x3030, [0x0007] = 0x3031,
    [0x000f] = 0xa55a, [0x0010] = 1, [0x0011] = 8, [0x0013] = 27,
    [0x0038] = 0x0012, [0x0039] = 0x0050, /* Customer ID and 3KU model ID. */

    [0x0040] = 0x0407, [0x0041] = 2, [0x0042] = 4,
    [0x0043] = 0x0a62, [0x0044] = 0x0270,
    [0x0050] = 2300, [0x0052] = 5000,
    [0x0058] = 2300, [0x0059] = 400, [0x005a] = 5000,
    [0x005b] = 900, [0x005c] = 920, [0x005d] = 300,
    [0x0080] = 264, [0x0081] = (uint16_t)-100, [0x0084] = 680,
    [0x0085] = (uint16_t)-264, [0x0088] = 264, [0x0089] = (uint16_t)-1000,
    [0x008a] = 68, [0x008b] = 28, [0x008c] = 284,
    [0x008d] = 1000, [0x008e] = 680, [0x008f] = 2,
    [0x0096] = 1500, [0x0097] = 800, [0x0098] = 1200,
    [0x009c] = 26, [0x009d] = 432, [0x009e] = 1000,

    [0x0142] = 1, [0x0143] = 2, [0x0144] = 4,
    [0x0150] = 2, [0x0152] = 68, [0x0154] = 3800, [0x0155] = 264,
    [0x0157] = 100, [0x0158] = 300, [0x0159] = 238, [0x015c] = 230,
    [0x0176] = 1, [0x0177] = 284, [0x0178] = 276, [0x0179] = 6000,
    [0x017e] = 284, [0x017f] = 1, [0x0180] = 2, [0x0181] = 30,
    [0x0190] = 4, [0x0191] = 1, [0x0192] = 2, [0x0193] = 264,
    [0x0194] = 1000, [0x0195] = 280, [0x0196] = 68, [0x0197] = 100,
    [0x0198] = 680, [0x0199] = 1000, [0x019a] = 284,
    [0x019b] = 6000, [0x019c] = 10000, [0x019d] = 25,
    [0x019e] = 20, [0x019f] = 30, [0x01a0] = 80,
    [0x0218] = 2300, [0x0219] = 5000, [0x021a] = 400,
    [0x021c] = 900, [0x021d] = 920, [0x0220] = 300, [0x0222] = 180,
    [0x02a0] = 2300, [0x02a1] = 5000,
    [0x0330] = 36, [0x0331] = 40, [0x0332] = 34, [0x0334] = 27,
};

static bool valid_range(unsigned first, unsigned count)
{
    static const uint16_t ranges[][2] = {
        {0x0000, 0x009f}, {0x0140, 0x02df}, {0x0320, 0x0323},
        {0x0330, 0x0335}, {0x0350, 0x0365}, {0x4090, 0x40a8}, {0x4100, 0x41a6},
    };
    const unsigned last = first + count - 1;
    for (size_t i = 0; i < sizeof(ranges) / sizeof(ranges[0]); ++i)
        if (first >= ranges[i][0] && last <= ranges[i][1]) return true;
    return false;
}

size_t simulator_reply(const uint8_t *request, size_t length, bool reject_batches,
                       uint8_t response[PANEL_MB_MAX])
{
    if (!request || !response || length < 4 || length > PANEL_MB_MAX ||
        request[0] != SIMULATOR_ADDRESS || (request[1] & 0x80) ||
        panel_mb_crc(request, length) != 0) return 0;

    response[0] = SIMULATOR_ADDRESS;
    response[1] = request[1];
    size_t payload = 3;
    unsigned exception = 0;
    if (request[1] != 0x03) {
        exception = 1;
    } else {
        if (length != 8) return 0;
        const unsigned first = (unsigned)request[2] << 8 | request[3];
        const unsigned count = (unsigned)request[4] << 8 | request[5];
        if (!count || count > 125) exception = 3;
        else if (!valid_range(first, count) ||
                 (reject_batches && ((first == 0x41 && count == 4) || (first == 0x50 && count == 16)))) {
            exception = 2;
        } else {
            response[2] = (uint8_t)(2 * count);
            for (unsigned i = 0; i < count; ++i) {
                const unsigned address = first + i;
                const uint16_t value = address < sizeof(operating_values) / sizeof(operating_values[0])
                    ? operating_values[address] : address >= 0x4100 ? 0xffff : 0;
                response[payload++] = (uint8_t)(value >> 8);
                response[payload++] = (uint8_t)value;
            }
        }
    }
    if (exception) {
        response[1] |= 0x80;
        response[2] = (uint8_t)exception;
    }
    const uint16_t crc = panel_mb_crc(response, payload);
    response[payload++] = (uint8_t)crc;
    response[payload++] = (uint8_t)(crc >> 8);
    return payload;
}
