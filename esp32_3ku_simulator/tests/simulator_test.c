#include "simulator.h"
#include "panel_modbus.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static panel_mb_reply_t query(uint16_t start, uint16_t count, bool split)
{
    uint8_t request[8], response[PANEL_MB_MAX];
    assert(panel_mb_read(1, start, count, request) == sizeof(request));
    size_t length = simulator_reply(request, sizeof(request), split, response);
    assert(length >= 5 && panel_mb_crc(response, length) == 0);
    panel_mb_stream_t stream = {0};
    panel_mb_reply_t reply = {0};
    for (size_t i = 0; i < length; ++i)
        assert(panel_mb_feed(&stream, response[i], 1, 3, start, count, &reply) == (i + 1 == length));
    return reply;
}

int main(void)
{
    static const uint16_t panel_queries[][2] = {
        {0x38, 2}, {0x41, 4}, {0x42, 1}, {0x43, 2}, {0x46, 4}, {0x50, 16},
        {0x53, 12}, {0x50, 3}, {0x80, 16}, {0x96, 10}, {0x150, 16}, {0x330, 5},
        {0x140, 5}, {0x2a1, 1}, {0x2a0, 1}, {0x350, 2}, {0x176, 12}, {0x19e, 3},
        {0x91, 2}, {0x60, 16}, {0x70, 16}, {0x210, 2}, {0x218, 16},
        {0x4090, 1}, {0x4092, 1}, {0x4095, 14}, {0x4107, 1},
    };
    for (size_t i = 0; i < sizeof(panel_queries) / sizeof(panel_queries[0]); ++i) {
        panel_mb_reply_t reply = query(panel_queries[i][0], panel_queries[i][1], false);
        assert(!reply.exception && reply.count == panel_queries[i][1]);
    }
    panel_mb_reply_t identity = query(0x38, 2, false);
    assert(identity.values[0] == 0x12 && identity.values[1] == 0x50);
    assert(query(0x42, 1, false).values[0] == 4);
    assert(query(0x144, 1, false).values[0] == 4);
    assert(query(0x58, 1, false).values[0] == 2300);
    assert(query(0x5b, 1, false).values[0] == 900);
    assert(query(0x80, 1, false).values[0] == 264);
    assert((int16_t)query(0x81, 1, false).values[0] == -100);
    assert(query(0x8a, 1, false).values[0] == 68);
    assert(query(0x98, 1, false).values[0] == 1200);
    assert(query(0x4107, 1, false).values[0] == 0xffff);
    assert(query(0x10, 125, false).count == 125);

    assert(query(0x41, 4, true).exception == 2);
    assert(query(0x42, 1, true).values[0] == 4);
    assert(query(0x46, 4, true).count == 4);
    assert(query(0x50, 16, true).exception == 2);
    assert(query(0x53, 12, true).values[8] == 900);
    assert(query(0x50, 3, true).values[0] == 2300);
    assert(query(0x96, 11, false).exception == 2);
    assert(query(0xffff, 1, false).exception == 2);

    uint8_t request[11], response[PANEL_MB_MAX];
    assert(panel_mb_read(2, 0x42, 1, request) == 8);
    assert(simulator_reply(request, 8, false, response) == 0);
    assert(panel_mb_read(1, 0x42, 1, request) == 8);
    assert(simulator_reply(request, 7, false, response) == 0);
    request[7] ^= 1;
    assert(simulator_reply(request, 8, false, response) == 0);
    assert(panel_mb_write(1, 0x4123, 1, request) == 11);
    assert(simulator_reply(request, 11, false, response) == 5);
    assert(response[1] == 0x90 && response[2] == 1 && panel_mb_crc(response, 5) == 0);
    assert(query(0x42, 1, false).values[0] == 4);

    puts("PASS 3KU simulator: panel reads, signed telemetry, CRC, split fallback, and read-only behavior");
}
