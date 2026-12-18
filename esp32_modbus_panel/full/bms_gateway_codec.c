#include "bms_gateway_codec.h"
#include "panel_modbus.h"
#include "panel_usb_mode.h"
#include <string.h>

size_t bms_gateway_tx_dma_words(const uint8_t *wire, size_t length,
                                uint32_t words[BMS_GATEWAY_TX_DMA_WORDS])
{
    if (!length || length > PANEL_COLLECTOR_MAX_REPLY) return 0;
    _Static_assert(8 + PANEL_COLLECTOR_MAX_REPLY * 10 <= BMS_GATEWAY_TX_DMA_WORDS * 8,
                   "DMA buffer must hold the longest reply");
    memset(words, 0, BMS_GATEWAY_TX_DMA_WORDS * sizeof(*words));
    size_t position = 8; /* One 32-bit idle slot before the first start bit. */
    for (size_t i = 0; i < length; ++i) {
        const unsigned word = 0x200U | ((unsigned)wire[i] << 1);
        for (unsigned bit = 0; bit < 10; ++bit, ++position) {
            if (!(word & (1U << bit))) words[position / 8] |= UINT32_C(15) << (28 - 4 * (position % 8));
        }
    }
    return position;
}

static void receive_bit(bms_gateway_rx_t *rx, bool high)
{
    if (rx->bit == 0) {
        if (!high) {
            rx->byte = 0;
            rx->bit = 1;
        }
    } else if (rx->bit < 9) {
        if (high) rx->byte |= (uint8_t)(1U << (rx->bit - 1));
        ++rx->bit;
    } else if (high && rx->length < sizeof(rx->frame)) {
        rx->frame[rx->length++] = (char)rx->byte;
        rx->bit = 0;
    } else {
        rx->error = true;
    }
}

void bms_gateway_rx_run(bms_gateway_rx_t *rx, bool high, unsigned duration_us)
{
    if (!duration_us || rx->error || (high && rx->bit == 0)) return;
    /* A brief idle-line spike cannot be the first 9600-baud start bit.
     * Once reception starts, keep rejecting short runs as framing errors. */
    if (!high && !rx->length && !rx->bit && duration_us <= BMS_GATEWAY_BIT_US / 16U) return;
    unsigned bits = (duration_us + BMS_GATEWAY_BIT_US / 2U) / BMS_GATEWAY_BIT_US;
    if (!bits || (!high && bits > 9)) {
        rx->error = true;
        return;
    }
    for (unsigned i = 0; i < bits && !rx->error; ++i) receive_bit(rx, high);
}

void bms_gateway_rx_finish(bms_gateway_rx_t *rx, bool idle_high)
{
    /* RMT may omit the final idle run, which includes trailing high data bits. */
    while (!rx->error && idle_high && rx->bit) receive_bit(rx, true);
    if (rx->bit || !idle_high) rx->error = true;
}

size_t panel_collector_reply(const uint8_t *request, size_t length,
                             const panel_snapshot_t *snapshot, uint8_t out[PANEL_COLLECTOR_MAX_REPLY])
{
    if (!request || !out || length != 8 || request[0] != PANEL_USB_COLLECTOR_ADDRESS ||
        panel_mb_crc(request, length) != 0) return 0;

    const unsigned first = (unsigned)request[2] << 8 | request[3];
    const unsigned count = (unsigned)request[4] << 8 | request[5];
    unsigned error = 0;
    out[0] = request[0];
    out[1] = request[1];
    if (request[1] != 3 && request[1] != 4) error = 1;
    else if (!count || count > 125) error = 3;
    else if (first + count > 65536U) error = 2;

    for (unsigned i = 0; !error && i < count; ++i) {
        const uint16_t address = (uint16_t)(first + i);
        uint16_t value;
        if (panel_slot(address) >= PANEL_CACHE_SLOTS) error = 2;
        else if (!snapshot || !panel_fresh(snapshot, address) || !panel_value(snapshot, address, &value)) error = 0x0b;
        else {
            out[3 + 2 * i] = (uint8_t)(value >> 8);
            out[4 + 2 * i] = (uint8_t)value;
        }
    }
    if (error) out[1] |= 0x80U;
    out[2] = (uint8_t)(error ? error : count * 2U);
    const size_t payload = error ? 3 : 3 + count * 2U;
    const uint16_t crc = panel_mb_crc(out, payload);
    out[payload] = (uint8_t)crc;
    out[payload + 1] = (uint8_t)(crc >> 8);
    return payload + 2;
}

static unsigned hex_value(char c)
{
    if (c >= '0' && c <= '9') return (unsigned)(c - '0');
    if (c >= 'A' && c <= 'F') return (unsigned)(c - 'A') + 10U;
    return 16U;
}

static void write_hex(char *out, unsigned value, unsigned digits)
{
    static const char alphabet[] = "0123456789ABCDEF";
    while (digits) {
        out[--digits] = alphabet[value & 15U];
        value >>= 4;
    }
}

static uint16_t checksum(const char *ascii, size_t length)
{
    uint16_t sum = 0;
    for (size_t i = 0; i < length; ++i) sum += (unsigned char)ascii[i];
    return (uint16_t)(0U - sum);
}

uint8_t bms_gateway_observe(const char *frame, size_t length, uint8_t *address)
{
    if (!frame || !address || (length != 18 && length != 20) ||
        frame[length - 1] != '\r' || frame[8] < '0' || frame[8] > '3') return 0;
    uint8_t adr;
    if (length == 18 && !memcmp(frame, "~20", 3) && !memcmp(frame+4, "2466", 4) &&
        !memcmp(frame + 9, "0000", 4)) {
        /* Also record out-of-table x2 probes, without treating them as our station. */
        unsigned group=hex_value(frame[3]);
        if(group>15)return 0;
        adr=(uint8_t)((group<<4)|2);
    } else if (length == 20 && !memcmp(frame, "~2015466", 8) && !memcmp(frame + 9, "E00212", 6)) {
        adr = 0x15;
    } else {
        return 0;
    }
    const size_t checksum_pos = length - 5;
    unsigned received = 0;
    for (size_t i = checksum_pos; i < length - 1; ++i) {
        unsigned digit = hex_value(frame[i]);
        if (digit > 15) return 0;
        received = (received << 4) | digit;
    }
    if (received != checksum(frame + 1, checksum_pos - 1)) return 0;
    *address = adr;
    return (uint8_t)(0x60 + frame[8] - '0');
}

static bool gateway_address(uint8_t address)
{
    return address == 0x02 || address == 0x12 || address == 0x15;
}

static uint8_t gateway_module(uint8_t address)
{
    /* The 0x15 field request explicitly selects module 0x12 in INFO. */
    return address == 0x15 ? 0x12 : address;
}

bool bms_gateway_select_station(bms_gateway_station_t *station, uint8_t address, uint32_t now_ms)
{
    if (!gateway_address(address)) return false;
    const uint8_t module = gateway_module(address);
    if (station->module && station->module != module &&
        now_ms - station->last_ms < BMS_GATEWAY_ADDRESS_IDLE_MS) return false;
    station->module = module;
    station->last_ms = now_ms;
    return true;
}

uint8_t bms_gateway_command(const char *frame,size_t length,uint8_t *address)
{
    uint8_t adr;
    uint8_t command=bms_gateway_observe(frame,length,&adr);
    if(!command || !address || !gateway_address(adr))return 0;
    *address=adr;
    return command;
}

static size_t encode_reply(char *out, uint8_t address, unsigned status, const uint8_t *data, unsigned count)
{
    memcpy(out, "~200046", 7);
    write_hex(out + 3, address, 2);
    write_hex(out + 7, status, 2);
    const unsigned length = count * 2;
    const unsigned length_sum = (length >> 4) + (length & 15U);
    write_hex(out + 9, ((0U - length_sum) & 15U) << 12 | length, 4);
    for (unsigned i = 0; i < count; ++i) write_hex(out + 13 + 2 * i, data[i], 2);
    write_hex(out + 13 + length, checksum(out + 1, 12 + length), 4);
    out[17 + length] = '\r';
    return 18 + length;
}

static void put_u16(uint8_t *out, uint16_t value)
{
    out[0] = (uint8_t)(value >> 8);
    out[1] = (uint8_t)value;
}

static uint16_t decivolt_as_mv(uint16_t value)
{
    return value > 0 && value <= 655 ? (uint16_t)(value * 100U) : UINT16_MAX;
}

size_t bms_gateway_reply_status(uint8_t address, uint8_t command, const direct_bms_measurement_t *sample,
                         uint32_t age_ms, char out[BMS_GATEWAY_MAX_REPLY], uint8_t *status)
{
    *status=PANEL_GW_PACK;
    if (!gateway_address(address) || command < 0x60 || command > 0x63) return 0;
    if (!sample || !direct_bms_fresh(sample,BMS_PACK,age_ms,BMS_GATEWAY_FRESH_MS)) return encode_reply(out, address, 0x91, NULL, 0);

    uint8_t data[49];
    switch (command) {
    case 0x60:
        memset(data, 0, sizeof(data));
        memcpy(data, "BMS GW", 6);
#ifdef PANEL_USB_UNIFIED_RELEASE
        memcpy(data + 10, "CSERGY    ", 10);
#else
        memcpy(data + 10, "CSERGY LAB", 10);
#endif
        data[31] = 1;
        data[32] = 1;
        return encode_reply(out, address, 0, data, sizeof(data));
    case 0x61: {
        const uint16_t module = gateway_module(address);
        if (!sample->voltage_10mv || sample->voltage_10mv > 6553)
            return encode_reply(out, address, 0x06, NULL, 0);
        memset(data, 0xff, sizeof(data));
        put_u16(data, sample->pylon_system_mv ? sample->pylon_system_mv : (uint16_t)(sample->voltage_10mv * 10U));
        /* The panel uses discharge-positive 10 mA. Pylon example 0x61 uses
         * charge-positive signed mA. Out-of-range current is unavailable. */
        if (sample->current_10ma >= -3276 && sample->current_10ma <= 3276)
            put_u16(data + 2, (uint16_t)(-sample->current_10ma * 10));
        /* Pylon V3.5 pp. 24-25: one byte in whole percent (29% = 1D).
         * Reject invalid source units/ranges before integer division. */
        const unsigned scale=sample->percent_divisor ? sample->percent_divisor : 1U;
        if ((scale!=1 && scale!=10) || sample->soc_percent>100U*scale)
            return encode_reply(out, address, 0x06, NULL, 0);
        data[4] = (uint8_t)direct_bms_percent(sample, sample->soc_percent);
        unsigned soh = direct_bms_percent(sample, sample->soh_percent);
        if (soh <= 100) data[9] = data[10] = (uint8_t)soh;
        if (sample->gateway_pack_info) {
            /* One pack supplies both the group average and maximum. */
            put_u16(data+5,sample->gateway_cycles);
            put_u16(data+7,sample->pylon_system_mv?sample->pylon_max_cycles:sample->gateway_cycles);
            if(sample->pylon_system_mv)data[10]=sample->pylon_min_soh;
            for(unsigned k=0;k<3;k++){
                const uint16_t *t=sample->gateway_temp_dk[k];
                if(!t[1] || t[1]==UINT16_MAX || !t[2] || t[2]>t[1])continue;
                uint8_t *dst=data+19+10*k;
                if(t[0])put_u16(dst,t[0]);
                put_u16(dst+2,t[1]);put_u16(dst+4,module);
                put_u16(dst+6,t[2]);put_u16(dst+8,module);
            }
        }
        uint16_t lowest = UINT16_MAX, highest = 0;
        for (unsigned i = 0; i < sizeof(sample->cell_mv) / sizeof(sample->cell_mv[0]); ++i) {
            uint16_t mv = sample->cell_mv[i];
            if (!mv || mv > 8191) continue;
            if (mv < lowest) lowest = mv;
            if (mv > highest) highest = mv;
        }
        if(sample->pylon_system_mv){
            /* One addressed 42 module cannot describe every parallel pack. */
            highest=sample->gateway_cell_max_mv;
            lowest=sample->gateway_cell_min_mv;
        }else if(!direct_bms_fresh(sample,BMS_CELLS,age_ms,BMS_GATEWAY_FRESH_MS)){
            /* Summary values are contemporaneous with BMS_PACK. Never
             * promote them to a complete array of individual measurements. */
            highest=sample->gateway_pack_info?sample->gateway_cell_max_mv:0;
            lowest=sample->gateway_cell_min_mv;
        }
        if (lowest && lowest<=highest && highest<=8191) {
            put_u16(data + 11, highest);
            put_u16(data + 13, module);
            put_u16(data + 15, lowest);
            put_u16(data + 17, module);
        }
        return encode_reply(out, address, 0, data, sizeof(data));
    }
    case 0x62:
        if (!direct_bms_fresh(sample,BMS_ALARMS,age_ms,BMS_GATEWAY_FRESH_MS))
            return encode_reply(out,address,0x91,NULL,0);
        if (sample->gateway_alarm_words) {
            put_u16(data,sample->warning);
            put_u16(data+2,sample->protection);
            return encode_reply(out,address,0,data,4);
        }
        if (sample->warning && !sample->protection) return encode_reply(out, address, 0x06, NULL, 0);
        memset(data, 0, 4);
        if (sample->protection) data[3] = 0x08;
        return encode_reply(out, address, 0, data, 4);
    case 0x63:
#ifdef PANEL_BMS_VOLTAGE_TEST
#ifdef PANEL_USB_UNIFIED_RELEASE
#error "Voltage simulation must never be compiled into the release gateway"
#endif
        /* No voltage target from the unrelated pack. Both limits and
         * permission bits are zero, including during the REAL baseline. */
        *status=PANEL_GW_MODE;
        memset(data,0,9);
        memset(data,0xff,4);
        return encode_reply(out,address,0,data,9);
#endif
        /* Start from stop in BOTH directions, also for a partial response. */
        *status=PANEL_GW_LIMITS;
        memset(data, 0, 9);
        memset(data, 0xff, 4);
        if(direct_bms_fresh(sample,BMS_LIMITS,age_ms,BMS_GATEWAY_FRESH_MS)){
            put_u16(data, decivolt_as_mv(sample->charge_max_decivolt));
            put_u16(data + 2, decivolt_as_mv(sample->discharge_min_decivolt));
#ifdef PANEL_USB_UNIFIED_RELEASE
            const uint16_t high=sample->charge_max_decivolt,low=sample->discharge_min_decivolt;
            const uint32_t pack=sample->voltage_10mv;
            if(!direct_bms_pack_valid(sample) || pack<1000 || pack>6553 ||
               sample->current_10ma< -327660 || sample->current_10ma>327660)
                *status=PANEL_GW_PACK;
            else if(!direct_bms_fresh(sample,BMS_ALARMS,age_ms,BMS_GATEWAY_FRESH_MS))
                *status=PANEL_GW_ALARMS;
            else if(sample->warning || sample->protection)*status=PANEL_GW_FAULT;
            else if(high>655 || !low || high<=low || (sample->gateway_permits&0x3f))
                *status=PANEL_GW_LIMITS;
            else if(pack<low*10U || pack>high*10U)*status=PANEL_GW_VOLTAGE;
            else {
                if((sample->gateway_permits&0x80) && pack<high*10U &&
                   sample->gateway_charge && sample->gateway_charge<0x7fffU){
                    put_u16(data+4,sample->gateway_charge);
                    data[8]|=0x80;
                }
                if((sample->gateway_permits&0x40) && pack>low*10U &&
                   sample->gateway_discharge && sample->gateway_discharge<0x7fffU){
                    put_u16(data+6,sample->gateway_discharge);
                    data[8]|=0x40;
                }
                *status=data[8]==0xc0?PANEL_GW_BOTH:data[8]==0x80?PANEL_GW_CHARGE:
                    data[8]==0x40?PANEL_GW_DISCHARGE:
                    (pack==low*10U || pack==high*10U)?PANEL_GW_VOLTAGE:PANEL_GW_DENIED;
            }
#else
            *status=PANEL_GW_MODE;
#endif
        }
        return encode_reply(out, address, 0, data, 9);
    default:
        return 0;
    }
}
