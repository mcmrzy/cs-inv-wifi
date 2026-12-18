#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "bms_gateway_codec.h"
#include "panel_modbus.h"
#include "panel_types.h"
#include "panel_usb_mode.h"

static void decode_waveform(const void *wire, size_t length, int jitter, bool idle, bms_gateway_rx_t *rx)
{
    const uint8_t *bytes = wire;
    unsigned level = 1, bits = 2;
    for (size_t i = 0; i < length; ++i) {
        unsigned uart = 0x200U | ((unsigned)bytes[i] << 1);
        for (unsigned bit = 0; bit < 10; ++bit) {
            unsigned next = (uart >> bit) & 1U;
            if (next != level) {
                bms_gateway_rx_run(rx, level, bits * 104 + jitter);
                level = next;
                bits = 0;
            }
            ++bits;
        }
    }
    /* The final idle run is omitted by some RMT captures. */
    bms_gateway_rx_finish(rx, idle);
}

static void check_tx_dma(const uint8_t *bytes, size_t length)
{
    uint32_t words[BMS_GATEWAY_TX_DMA_WORDS];
    memset(words, 0xff, sizeof(words));
    const size_t bits = bms_gateway_tx_dma_words(bytes, length, words);
    assert(bits == 8 + length * 10);
    for (size_t bit = 0; bit < sizeof(words) * 2; ++bit) {
        unsigned expected = 0;
        if (bit >= 8 && bit < bits) {
            size_t uart_bit = bit - 8;
            unsigned word = 0x200U | ((unsigned)bytes[uart_bit / 10] << 1);
            expected = ((word >> (uart_bit % 10)) & 1U) ? 0 : 15;
        }
        assert(((words[bit / 8] >> (28 - 4 * (bit % 8))) & 15U) == expected);
    }
}

static void test_tx_dma(void)
{
    for (unsigned i = 0; i <= UINT8_MAX; ++i) {
        const uint8_t byte = (uint8_t)i;
        check_tx_dma(&byte, 1);
    }
    uint8_t bytes[PANEL_COLLECTOR_MAX_REPLY];
    memset(bytes, 0x55, sizeof(bytes));
    check_tx_dma(bytes, sizeof(bytes));
    bytes[0] = 0xff;
    bytes[1] = 0x00;
    check_tx_dma(bytes, sizeof(bytes));
    uint32_t words[BMS_GATEWAY_TX_DMA_WORDS];
    assert(!bms_gateway_tx_dma_words(bytes, 0, words));
    assert(!bms_gateway_tx_dma_words(bytes, sizeof(bytes) + 1, words));
}

int main(void)
{
    for (unsigned wiring=0;wiring<=PANEL_GATEWAY_WIRING_MASK;wiring++) {
        const bool swapped=(wiring & PANEL_GATEWAY_SWAP)!=0;
        const bool inverted=(wiring & PANEL_GATEWAY_INVERT)!=0;
        assert(panel_gateway_pin(wiring,true)==(swapped?18U:19U));
        assert(panel_gateway_pin(wiring,false)==(swapped?19U:18U));
        assert(panel_gateway_signal_level(wiring,true)==!inverted);
        assert(panel_gateway_signal_level(wiring,false)==inverted);
    }
    panel_snapshot_t snapshot = {.now_ms = 100};
    unsigned slot = panel_slot(0x42);
    snapshot.values[slot] = 3;
    snapshot.updated_ms[slot] = 100;
    snapshot.valid_bits[slot / 32U] |= UINT32_C(1) << (slot % 32U);
    uint8_t request[8], response[255];
    panel_mb_read_input(2, 0x42, 1, request);
    bms_gateway_rx_t modbus = {0};
    decode_waveform(request, sizeof(request), 7, true, &modbus);
    assert(!modbus.error && modbus.length == sizeof(request));
    assert(!memcmp(modbus.frame, request, sizeof(request)));
    bms_gateway_rx_t trailing_high = {0};
    const uint8_t last_byte = 0xff;
    decode_waveform(&last_byte, 1, 0, true, &trailing_high);
    assert(!trailing_high.error && trailing_high.length == 1 && (uint8_t)trailing_high.frame[0] == last_byte);
    assert(panel_collector_reply(request, sizeof(request), &snapshot, response) == 7);
    assert(!memcmp(response, (uint8_t[]){2, 4, 2, 0, 3}, 5));
    assert(panel_mb_crc(response, 7) == 0);
    request[7] ^= 1;
    assert(!panel_collector_reply(request, sizeof(request), &snapshot, response));
    panel_mb_read(1, 0x42, 1, request);
    assert(!panel_collector_reply(request, sizeof(request), &snapshot, response));
    panel_mb_read(2, 0x42, 1, request);
    snapshot.now_ms += PANEL_FRESH_MS + 1;
    assert(panel_collector_reply(request, sizeof(request), &snapshot, response) == 5);
    assert(response[1] == 0x83 && response[2] == 0x0b);
    request[1] = 6;
    uint16_t crc = panel_mb_crc(request, 6);
    request[6] = (uint8_t)crc;
    request[7] = (uint8_t)(crc >> 8);
    assert(panel_collector_reply(request, sizeof(request), &snapshot, response) == 5);
    assert(response[1] == 0x86 && response[2] == 1);

    test_tx_dma();
    uint8_t address = 0;
    static const char query[] = "~201246610000FDAA\r";
    bms_gateway_rx_t rx = {0};
    /* A 2 us low during idle precedes an otherwise intact 9600 baud request. */
    bms_gateway_rx_run(&rx, false, 2);
    decode_waveform(query, sizeof(query) - 1, 7, true, &rx);
    assert(!rx.error && rx.length == sizeof(query) - 1);
    assert(!memcmp(rx.frame, query, rx.length));
    assert(bms_gateway_command(rx.frame, rx.length, &address) == 0x61);
    bms_gateway_rx_t damaged = {0};
    bms_gateway_rx_run(&damaged, false, 104);
    bms_gateway_rx_run(&damaged, true, 2);
    assert(damaged.error);
    memset(&rx, 0, sizeof(rx));
    decode_waveform(query, sizeof(query) - 1, -7, false, &rx);
    assert(rx.length < sizeof(query) - 1);
    assert(!bms_gateway_command("~201246610000FDA0\r", 18, &address));
    assert(!bms_gateway_command("~202246610000FDA9\r", 18, &address));
    uint8_t observed=0;
    assert(bms_gateway_observe("~204246610000FDA7\r",18,&observed)==0x61 && observed==0x42);
    assert(!bms_gateway_command("~204246610000FDA7\r",18,&address) && address==0x12);
    assert(!bms_gateway_observe("~204246610000FDAA\r",18,&observed));
    assert(!bms_gateway_observe("~204246610000FDA7!",18,&observed));
    assert(!bms_gateway_observe("~204246610000FDA7\r",17,&observed));
    for(unsigned g=0;g<16;g++)for(unsigned cmd=0x60;cmd<=0x63;cmd++){
        char poll[19],out[BMS_GATEWAY_MAX_REPLY];
        unsigned adr=g*16+2;
        assert(snprintf(poll,14,"~20%02X46%02X0000",adr,cmd)==13);
        unsigned sum=0;
        for(unsigned i=1;i<13;i++)sum+=(unsigned char)poll[i];
        assert(snprintf(poll+13,6,"%04X\r",(-sum)&65535)==5);
        assert(bms_gateway_observe(poll,18,&observed)==cmd && observed==adr);
        const bool local=adr==0x02 || adr==0x12;
        assert(bms_gateway_command(poll,18,&address)==(local?cmd:0));
        assert(address==(local?adr:0x12));
        if(!local)assert(!bms_gateway_reply(adr,cmd,NULL,0,out));
    }
    bms_gateway_station_t station={0};
    const uint32_t t=UINT32_MAX-7000;
    assert(!bms_gateway_select_station(&station,0x22,t));
    assert(bms_gateway_select_station(&station,0x02,t));
    assert(!bms_gateway_select_station(&station,0x12,t+1000));
    assert(bms_gateway_select_station(&station,0x02,t+2000));
    assert(!bms_gateway_select_station(&station,0x15,t+16999));
    assert(bms_gateway_select_station(&station,0x12,t+17000));
    assert(!bms_gateway_select_station(&station,0x02,t+17001));
    assert(bms_gateway_select_station(&station,0x15,t+32000));
    assert(bms_gateway_select_station(&station,0x12,t+32001));
    assert(!bms_gateway_select_station(&station,0x02,t+47000));
    assert(bms_gateway_select_station(&station,0x02,t+47001));
    assert(!bms_gateway_command("~200246610000FDAA\r",18,&address));
    assert(!bms_gateway_command("~20024661E00212FD31\r",20,&address));
    assert(!bms_gateway_command("~200246640000FDA8\r",18,&address));
    assert(!bms_gateway_command("~201246640000FDA7\r", 18, &address));
    assert(bms_gateway_command("~201246600000FDAB\r", 18, &address) == 0x60);
    assert(bms_gateway_command("~201246620000FDA9\r", 18, &address) == 0x62);
    assert(bms_gateway_command("~201246630000FDA8\r", 18, &address) == 0x63);

    assert(address == 0x12);
    static const char field_query[] = "~20154661E00212FD2D\r";
    memset(&rx, 0, sizeof(rx));
    decode_waveform(field_query, sizeof(field_query) - 1, 7, true, &rx);
    assert(!rx.error && rx.length == 20 && !memcmp(rx.frame, field_query, 20));
    assert(bms_gateway_command(rx.frame, rx.length, &address) == 0x61 && address == 0x15);
    assert(!bms_gateway_command(field_query, 18, &address));
    assert(!bms_gateway_command("~20154661E00212FD2E\r", 20, &address));
    assert(!bms_gateway_command("~20154661E00213FD2C\r", 20, &address));
    assert(!bms_gateway_command("~20154661E00212FD2D!", 20, &address));
    char reply[BMS_GATEWAY_MAX_REPLY];
    assert(bms_gateway_reply(address, 0x61, NULL, 0, reply) == 18);
    assert(!memcmp(reply, "~201546910000FDA4\r", 18));
    direct_bms_measurement_t sample = {
        .valid_groups=BMS_PACK|BMS_CELLS|BMS_LIMITS,
        .voltage_10mv = 5200, .current_10ma = -2500,
        .soc_percent = 988, .soh_percent = 1000, .percent_divisor = 10,
        .cell_mv = {3270, 3290, 3280}, .charge_max_decivolt = 560,
        .discharge_min_decivolt = 440, .charge_max_deciamp = 600,
    };
    assert(bms_gateway_reply(0x12, 0x60, &sample, 500, reply) == 116);
    assert(!memcmp(reply, "~201246008062", 13));
#ifdef PANEL_USB_UNIFIED_RELEASE
    assert(!memcmp(reply+33,"43534552475920202020",20));
#else
    assert(!memcmp(reply+33,"435345524759204C4142",20));
#endif
    assert(bms_gateway_reply(0x12, 0x61, &sample, 500, reply) == 116);
    assert(!memcmp(reply, "~201246008062CB2061A862FFFFFFFF64640CDA00120CC60012", 51));
    check_tx_dma((const uint8_t *)reply, 116);
    /* Validate BEFORE truncation. 100.1% must never become a legal 100%. */
    direct_bms_measurement_t invalid_soc=sample;
    invalid_soc.soc_percent=1001;
    assert(bms_gateway_reply(0x12,0x61,&invalid_soc,500,reply)==18);
    assert(!memcmp(reply,"~201246060000",13));
    invalid_soc.percent_divisor=2;invalid_soc.soc_percent=58;
    assert(bms_gateway_reply(0x12,0x61,&invalid_soc,500,reply)==18);
    direct_bms_measurement_t single=sample;
    single.gateway_pack_info=true;
    single.gateway_cycles=42;
    for(unsigned k=0;k<3;k++){
        single.gateway_temp_dk[k][1]=3000;
        single.gateway_temp_dk[k][2]=2900;
    }
    assert(bms_gateway_reply(0x02,0x61,&single,500,reply)==116);
    assert(!memcmp(reply,"~200246008062CB2061A862002A002A64640CDA00020CC60002",51));
    for(unsigned i=0;i<3;i++)assert(!memcmp(reply+55+20*i,"0BB800020B540002",16));
    unsigned single_sum=0;
    for(unsigned i=1;i<111;i++)single_sum+=(unsigned char)reply[i];
    char single_check[6];
    snprintf(single_check,sizeof(single_check),"%04X\r",(-single_sum)&65535U);
    assert(!memcmp(reply+111,single_check,5));
    assert(bms_gateway_reply(0x02,0x61,&single,2000,reply)==18);
    assert(!memcmp(reply,"~200246910000FDA8\r",18));
    assert(bms_gateway_reply(0x02,0x60,&single,500,reply)==116);
    assert(!memcmp(reply,"~200246008062",13));
    assert(bms_gateway_reply(address, 0x61, &sample, 500, reply) == 116);
    assert(!memcmp(reply, "~201546008062", 13) && reply[115] == '\r');
    assert(!memcmp(reply+39,"00120CC60012",12));
    unsigned sum = 0;
    for (unsigned i = 1; i < 111; ++i) sum += (unsigned char)reply[i];
    char expected[5];
    snprintf(expected, sizeof(expected), "%04X", (0U - sum) & 65535U);
    assert(!memcmp(reply + 111, expected, 4));
    sample.current_10ma = INT32_MIN;
    assert(bms_gateway_reply(0x12, 0x61, &sample, 500, reply) == 116);
    assert(!memcmp(reply + 17, "FFFF", 4));
    /* A pack with no independent alarm evidence cannot report all clear. */
    assert(bms_gateway_reply(0x12, 0x62, &sample, 500, reply) == 18);
    assert(!memcmp(reply, "~201246910000FDA7\r", 18));
    sample.valid_groups|=BMS_ALARMS;
    sample.alarms_ms=UINT32_MAX-1600;
    assert(bms_gateway_reply(0x12, 0x62, &sample, 500, reply) == 18);
    sample.alarms_ms=0;
    sample.protection = 1;
    assert(bms_gateway_reply(0x12, 0x62, &sample, 500, reply) == 26);
    assert(!memcmp(reply, "~20124600800800000008", 21));
    sample.warning = 1;
    sample.protection = 0;
    assert(bms_gateway_reply(0x12, 0x62, &sample, 500, reply) == 18);
    assert(!memcmp(reply, "~201246060000FDAB\r", 18));
    assert(bms_gateway_reply(0x12, 0x63, &sample, 500, reply) == 36);
    assert(!memcmp(reply, "~20124600D012DAC0ABE00000000000", 31));
    sample.current_10ma=0;sample.warning=0;sample.gateway_permits=0xc0;
    sample.gateway_charge=401;sample.gateway_discharge=600;
    assert(bms_gateway_reply(0x02,0x62,&sample,500,reply)==26);
    assert(!memcmp(reply,"~20024600800800000000FC22\r",26));
    assert(bms_gateway_reply(0x02,0x63,&sample,500,reply)==36);
    assert(!memcmp(reply,"~20024600D012DAC0ABE0",21));
#ifdef PANEL_USB_UNIFIED_RELEASE
    assert(!memcmp(reply+21,"01910258C0",10));
#else
    assert(!memcmp(reply+21,"0000000000",10));
#endif
    assert(bms_gateway_reply(0x02,0x63,&sample,2000,reply)==18 && !memcmp(reply+7,"91",2));
    puts("PASS Pylon 02: station selection, wraparound, module numbers, alarms, permissions and stale data");
    assert(bms_gateway_reply(0x12,0x63,&sample,500,reply)==36);
#ifdef PANEL_USB_UNIFIED_RELEASE
    assert(!memcmp(reply+13,"DAC0ABE001910258C0",18));
    sample.current_10ma=5000;
    assert(bms_gateway_reply(0x12,0x63,&sample,500,reply)==36 && !memcmp(reply+21,"01910258C0",10));
    sample.current_10ma=0;
    sample.gateway_permits=0x40;
    assert(bms_gateway_reply(0x15,0x63,&sample,500,reply)==36 && !memcmp(reply+21,"0000025840",10));
    sample.gateway_permits=0x80;
    assert(bms_gateway_reply(0x12,0x63,&sample,500,reply)==36 && !memcmp(reply+21,"0191000080",10));
    sample.gateway_permits=0xc0;
    sample.voltage_10mv=5600;
    assert(bms_gateway_reply(0x12,0x63,&sample,500,reply)==36 && !memcmp(reply+21,"0000025840",10));
    sample.voltage_10mv=4400;
    assert(bms_gateway_reply(0x12,0x63,&sample,500,reply)==36 && !memcmp(reply+21,"0191000080",10));
    sample.voltage_10mv=5200;
    for(unsigned i=0;i<11;i++){
        direct_bms_measurement_t bad=sample;
        switch(i){
        case 0:bad.warning=1;break;
        case 1:bad.protection=1;break;
        case 2:bad.valid_groups&=~BMS_ALARMS;break;
        case 3:bad.alarms_ms=UINT32_MAX-1499;break;
        case 4:bad.limits_ms=UINT32_MAX-1499;break;
        case 5:bad.charge_max_decivolt=660;break;
        case 6:bad.gateway_permits=0xff;break;
        case 7:bad.gateway_charge=0x7fff;bad.gateway_discharge=0xffff;break;
        case 8:bad.soc_percent=1001;break;
        case 9:bad.valid_groups&=~BMS_LIMITS;break;
        case 10:bad.current_10ma=INT32_MIN;break;
        }
        assert(bms_gateway_reply(0x12,0x63,&bad,500,reply)==36 && !memcmp(reply+21,"0000000000",10));
    }
#else
    assert(!memcmp(reply+21,"0000000000",10));
#endif
    sample.charge_max_decivolt = 0;
    sample.discharge_min_decivolt = 0;
    assert(bms_gateway_reply(0x12, 0x63, &sample, 500, reply) == 36);
    assert(!memcmp(reply, "~20124600D012FFFFFFFF0000000000", 31));
    assert(bms_gateway_reply(0x12, 0x63, &sample, 2000, reply) == 18);
    assert(!memcmp(reply, "~201246910000FDA7\r", 18));
    assert(bms_gateway_reply(0x12, 0x61, NULL, 0, reply) == 18);
    assert(!memcmp(reply, "~201246910000FDA7\r", 18));
    assert(!bms_gateway_reply(0x12, 0x64, &sample, 0, reply));
    puts("PASS USB collector: shared UART frames, Modbus read-only/address/CRC/staleness, Pylon responses and limits");
}
