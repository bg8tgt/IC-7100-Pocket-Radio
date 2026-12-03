// Host tests for the Icom wire framing helpers.
#include "icom_protocol.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); exit(1); } } while (0)

static bool capture_frame(const uint8_t *frame, size_t frame_len, void *user)
{
    uint8_t (*out)[16] = user;
    if (frame_len > 16) frame_len = 16;
    memcpy(*out, frame, frame_len);
    return false;
}

static int g_frame_count;
static uint8_t g_last_frame[16];
static bool count_frame(const uint8_t *frame, size_t frame_len, void *user)
{
    (void)user;
    ++g_frame_count;
    if (frame_len > 16) frame_len = 16;
    memcpy(g_last_frame, frame, frame_len);
    return true;
}

int main(void)
{
    uint8_t buf[256] = {0};

    uint8_t cred[16];
    icom_encode_credentials("admin", cred);
    static const uint8_t expected_admin[5] = {0x38, 0x40, 0x6A, 0x24, 0x4D};
    CHECK(memcmp(cred, expected_admin, sizeof(expected_admin)) == 0);

    CHECK(icom_build_login(buf, 0x00011234, 0x00015678, 7, 0x1234, "admin", "1234") == 0x80);
    CHECK(icom_le32(buf) == 0x80);
    CHECK(icom_le16(buf + 4) == 0);
    CHECK(icom_be32(buf + 8) == 0x00011234);
    CHECK(icom_be32(buf + 12) == 0x00015678);
    CHECK(icom_be32(buf + 0x10) == 0x70);
    CHECK(icom_be16(buf + 0x16) == 7);
    CHECK(icom_le16(buf + 0x1A) == 0x1234);
    CHECK(memcmp(buf + 0x60, "rigplane", 8) == 0);

    CHECK(icom_build_token(buf, 1, 2, 9, 0xABCD, 0x11223344, 2) == 0x40);
    CHECK(buf[0x15] == 2);
    CHECK(icom_le32(buf + 0x1C) == 0x11223344);

    CHECK(icom_build_conninfo(buf, 1, 2, 11, 0x2222, 0x44556677, "admin",
                              ICOM_CIV_PORT, ICOM_AUDIO_PORT) == 0x90);
    CHECK(buf[0x70] == 1 && buf[0x71] == 1 && buf[0x72] == 4 && buf[0x73] == 4);
    CHECK(icom_be32(buf + 0x74) == 48000);
    CHECK(icom_be32(buf + 0x7C) == ICOM_CIV_PORT);
    CHECK(icom_be32(buf + 0x80) == ICOM_AUDIO_PORT);
    CHECK(buf[0x88] == 1);

    static const uint8_t freq_cmd[] = {0xFE, 0xFE, ICOM_CIV_ADDR_7100, ICOM_CTRL_ADDR, 0x03, 0xFD};
    CHECK(icom_build_civ(buf, 1, 2, 3, 4, freq_cmd, sizeof(freq_cmd)) ==
          ICOM_CIV_HEADER_LEN + sizeof(freq_cmd));
    CHECK(icom_le32(buf) == ICOM_CIV_HEADER_LEN + sizeof(freq_cmd));
    CHECK(buf[0x10] == 0xC1);
    CHECK(icom_le16(buf + 0x11) == sizeof(freq_cmd));
    CHECK(icom_be16(buf + 0x13) == 4);
    CHECK(memcmp(buf + ICOM_CIV_HEADER_LEN, freq_cmd, sizeof(freq_cmd)) == 0);

    static const uint8_t civ_reply[] = {
        0xFE, 0xFE, ICOM_CTRL_ADDR, ICOM_CIV_ADDR_7100, 0x03,
        0x00, 0x00, 0x56, 0x38, 0x04, 0xFD
    };
    CHECK(icom_build_civ(buf, 1, 2, 3, 4, civ_reply, sizeof(civ_reply)) > 0);
    uint8_t frame[16] = {0};
    icom_parse_civ_frames(buf, ICOM_CIV_HEADER_LEN + sizeof(civ_reply), capture_frame, &frame);
    CHECK(frame[0] == 0xFE && frame[1] == 0xFE);
    CHECK(icom_freq_bcd_to_hz(frame + 5, 5) == 438560000ULL);

    uint8_t bcd[5] = {0};
    CHECK(icom_freq_hz_to_bcd(145500000ULL, bcd) == 5);
    CHECK(icom_freq_bcd_to_hz(bcd, 5) == 145500000ULL);

    // Raw CI-V passthrough frames (TCP serial server).
    uint8_t msb[5] = {0};
    CHECK(icom_freq_hz_to_bcd_msb(438560000ULL, msb) == 5);
    CHECK(msb[0] == 0x04 && msb[1] == 0x38 && msb[2] == 0x56 &&
          msb[3] == 0x00 && msb[4] == 0x00);
    uint8_t raw[16] = {0};
    const uint8_t cmd[] = {0x03};
    CHECK(icom_civ_build(raw, sizeof(raw), 0x88, cmd, sizeof(cmd)) == 6);
    CHECK(raw[0] == 0xFE && raw[1] == 0xFE && raw[2] == 0x88 &&
          raw[3] == 0xE0 && raw[4] == 0x03 && raw[5] == 0xFD);

    // IC-7100 command payloads per OrbitLink README.md / radio.py:
    // VFO A=RX / B=TX via 07 00/01; mode is a single byte (06 <mode>);
    // frequency is 05 + 5 BCD bytes, low byte first.
    uint8_t vfo[2] = {0};
    CHECK(icom_civ_select_vfo(vfo, false) == 2);
    CHECK(vfo[0] == 0x07 && vfo[1] == 0x00);
    CHECK(icom_civ_select_vfo(vfo, true) == 2);
    CHECK(vfo[0] == 0x07 && vfo[1] == 0x01);

    uint8_t mode_cmd[2] = {0};
    CHECK(icom_civ_set_mode(mode_cmd, 0x05) == 2);
    CHECK(mode_cmd[0] == 0x06 && mode_cmd[1] == 0x05);

    uint8_t setfreq_cmd[6] = {0};
    CHECK(icom_civ_set_freq(setfreq_cmd, 438560000ULL) == 6);
    CHECK(setfreq_cmd[0] == 0x05);
    CHECK(setfreq_cmd[1] == 0x00 && setfreq_cmd[2] == 0x00 && setfreq_cmd[3] == 0x56 &&
          setfreq_cmd[4] == 0x38 && setfreq_cmd[5] == 0x04);

    // VFO / memory mode commands (IC-7100 Advanced Instructions D table).
    uint8_t vm[3] = {0};
    CHECK(icom_civ_select_vfo_mode(vm) == 1 && vm[0] == 0x07);
    CHECK(icom_civ_select_mem_mode(vm) == 1 && vm[0] == 0x08);
    CHECK(icom_civ_select_mem_ch(vm, 1) == 3);
    CHECK(vm[0] == 0x08 && vm[1] == 0x00 && vm[2] == 0x01);
    CHECK(icom_civ_select_mem_ch(vm, 15) == 3);
    CHECK(vm[0] == 0x08 && vm[1] == 0x00 && vm[2] == 0x15);
    CHECK(icom_civ_select_mem_ch(vm, 99) == 3 && vm[2] == 0x99);
    CHECK(icom_civ_select_mem_ch(vm, 0) == 0);
    CHECK(icom_civ_select_mem_ch(vm, 100) == 0);
    // Memory Bank select: 08 A0 01=A .. 05=E.
    CHECK(icom_civ_select_mem_bank(vm, 1) == 3);
    CHECK(vm[0] == 0x08 && vm[1] == 0xA0 && vm[2] == 0x01);
    CHECK(icom_civ_select_mem_bank(vm, 5) == 3 && vm[2] == 0x05);
    CHECK(icom_civ_select_mem_bank(vm, 0) == 0);
    CHECK(icom_civ_select_mem_bank(vm, 6) == 0);
    CHECK(icom_civ_mem_write(vm) == 1 && vm[0] == 0x09);
    CHECK(icom_civ_mem_to_vfo(vm) == 1 && vm[0] == 0x0A);
    // Stream parse: leading noise + two frames + partial tail.
    uint8_t stream[32] = {0x11, 0xFE, 0xFE, 0xE0, 0x88, 0x03, 0x00, 0x00,
                          0x56, 0x38, 0x04, 0xFD, 0xFE, 0xFE, 0xE0, 0x88,
                          0x04, 0x05, 0xFD, 0xFE, 0xFE, 0xE0};
    g_frame_count = 0;
    const size_t consumed = icom_civ_stream_parse(stream, sizeof(stream),
                                                   count_frame, NULL);
    CHECK(g_frame_count == 2);
    CHECK(consumed == 19);

    // IC-7100 meter payloads are BCD, e.g. wire 00 32 -> decimal 32.
    CHECK(icom_meter_bcd_to_int(0x0032) == 32);
    CHECK(icom_meter_bcd_to_int(0x0129) == 129);
    CHECK(icom_meter_bcd_to_int(0x01A9) == -1);
    CHECK(icom_meter_to_s(0x0000) == 0);
    CHECK(icom_meter_to_s(0x0032) == 2);
    CHECK(icom_meter_to_s(0x0120) == 9);
    CHECK(icom_meter_to_s(0x0181) == 12);
    CHECK(icom_meter_to_s(0x0241) == 15);
    CHECK(icom_power_to_percent(0x0000) == 0);
    CHECK(icom_power_to_percent(0x008F) == 31);
    CHECK(icom_power_to_percent(0x0143) == 50);
    CHECK(icom_power_to_percent(0x0213) == 100);
    CHECK(icom_swr_to_x10(0x0000) == 10);
    CHECK(icom_swr_to_x10(0x0048) == 15);
    CHECK(icom_swr_to_x10(0x0080) == 20);
    CHECK(icom_swr_to_x10(0x0120) == 30);

    static uint8_t pcm1[ICOM_AUDIO_PART1_BYTES];
    static uint8_t pcm2[ICOM_AUDIO_PART2_BYTES];
    for (size_t i = 0; i < sizeof(pcm1); ++i) pcm1[i] = (uint8_t)i;
    for (size_t i = 0; i < sizeof(pcm2); ++i) pcm2[i] = (uint8_t)(i + 1);
    uint8_t audio_buf[ICOM_AUDIO_HEADER_LEN + ICOM_AUDIO_PART1_BYTES];
    CHECK(icom_build_audio(audio_buf, ICOM_AUDIO_PART1, 1, 2, 77,
                           pcm1, sizeof(pcm1)) == sizeof(audio_buf));
    icom_audio_part_t kind;
    uint16_t tseq = 0, iseq = 0;
    const uint8_t *payload = NULL;
    size_t payload_len = 0;
    CHECK(icom_parse_audio(audio_buf, sizeof(audio_buf), &kind, &tseq, &iseq,
                           &payload, &payload_len));
    CHECK(kind == ICOM_AUDIO_PART1);
    CHECK(iseq == 77);
    CHECK(payload_len == sizeof(pcm1));
    CHECK(memcmp(payload, pcm1, sizeof(pcm1)) == 0);

    CHECK(icom_build_ping(buf, 1, 2, 5, false) == 0x15);
    CHECK(icom_parse_ping_request(buf, 0x15));
    CHECK(icom_build_ping(buf, 1, 2, 5, true) == 0x15);
    CHECK(!icom_parse_ping_request(buf, 0x15));

    // Frequency re-read scheduler: skip the rig's switch dead window first,
    // then pace queries, then expire. The initial delay must exceed INTERVAL
    // so no 0x03 is sent while the rig is still switching channels.
    {
        icom_freq_reread_t r;
        const int64_t t0 = 1000000;
        icom_freq_reread_stop(&r);
        CHECK(icom_freq_reread_tick(&r, 0) == ICOM_REREAD_WAIT);
        icom_freq_reread_start(&r, t0);
        CHECK(r.active);
        // No query inside the initial dead window.
        CHECK(icom_freq_reread_tick(&r, t0) == ICOM_REREAD_WAIT);
        CHECK(icom_freq_reread_tick(&r, t0 + ICOM_REREAD_FIRST_DELAY_US - 1)
              == ICOM_REREAD_WAIT);
        // First query fires exactly after the initial delay.
        CHECK(icom_freq_reread_tick(&r, t0 + ICOM_REREAD_FIRST_DELAY_US)
              == ICOM_REREAD_SEND);
        // Subsequent queries are paced by INTERVAL.
        CHECK(icom_freq_reread_tick(&r, t0 + ICOM_REREAD_FIRST_DELAY_US
                                           + ICOM_REREAD_INTERVAL_US - 1)
              == ICOM_REREAD_WAIT);
        CHECK(icom_freq_reread_tick(&r, t0 + ICOM_REREAD_FIRST_DELAY_US
                                           + ICOM_REREAD_INTERVAL_US)
              == ICOM_REREAD_SEND);
        CHECK(icom_freq_reread_tick(&r, t0 + ICOM_REREAD_TIMEOUT_US)
              == ICOM_REREAD_EXPIRED);
        icom_freq_reread_stop(&r);
        CHECK(!r.active);
        CHECK(icom_freq_reread_tick(&r, 5000000) == ICOM_REREAD_WAIT);
        // A stop on a valid reply must cancel pending retries.
        icom_freq_reread_start(&r, 0);
        CHECK(icom_freq_reread_tick(&r, ICOM_REREAD_FIRST_DELAY_US - 1) == ICOM_REREAD_WAIT);
        CHECK(icom_freq_reread_tick(&r, ICOM_REREAD_FIRST_DELAY_US) == ICOM_REREAD_SEND);
        icom_freq_reread_stop(&r);  // e.g. a 0x03 reply arrived
        CHECK(icom_freq_reread_tick(&r, ICOM_REREAD_TIMEOUT_US) == ICOM_REREAD_WAIT);
    }

    // Vd/Id meter conversions (Advanced Instructions BCD calibration points).
    CHECK(icom_vd_to_x10(0x0000) == 0);
    CHECK(icom_vd_to_x10(0x0013) == 100);  // 10.0 V -> 100 (x10)
    CHECK(icom_vd_to_x10(0x0129) == 130);  // observed on this IC-7100: 13.0 V
    CHECK(icom_vd_to_x10(0x0241) == 160);  // 16.0 V
    CHECK(icom_id_to_x10(0x0000) == 0);
    CHECK(icom_id_to_x10(0x0097) == 100);  // 10.0 A
    CHECK(icom_id_to_x10(0x0146) == 150);  // 15.0 A
    CHECK(icom_id_to_x10(0x0241) == 250);  // 25.0 A
    CHECK(icom_ptt_display_state(true, false));
    CHECK(icom_ptt_display_state(true, true));
    CHECK(!icom_ptt_display_state(false, true));  // stale TX reply
    CHECK(!icom_ptt_display_state(false, false));

    puts("icom protocol tests: PASS");
    return 0;
}
