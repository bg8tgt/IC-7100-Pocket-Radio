// icom_protocol.c - byte-exact framing derived from the local OrbitLink source
// and the RS-BA1 implementation reference.
#include "icom_protocol.h"

#include <string.h>

static const uint8_t PASSCODE_SEQUENCE[160] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x47, 0x5D, 0x4C, 0x42, 0x66, 0x20, 0x23, 0x46, 0x4E, 0x57, 0x45, 0x3D, 0x67, 0x76, 0x60, 0x41,
    0x62, 0x39, 0x59, 0x2D, 0x68, 0x7E, 0x7C, 0x65, 0x7D, 0x49, 0x29, 0x72, 0x73, 0x78, 0x21, 0x6E,
    0x5A, 0x5E, 0x4A, 0x3E, 0x71, 0x2C, 0x2A, 0x54, 0x3C, 0x3A, 0x63, 0x4F, 0x43, 0x75, 0x27, 0x79,
    0x5B, 0x35, 0x70, 0x48, 0x6B, 0x56, 0x6F, 0x34, 0x32, 0x6C, 0x30, 0x61, 0x6D, 0x7B, 0x2F, 0x4B,
    0x64, 0x38, 0x2B, 0x2E, 0x50, 0x40, 0x3F, 0x55, 0x33, 0x37, 0x25, 0x77, 0x24, 0x26, 0x74, 0x6A,
    0x28, 0x53, 0x4D, 0x69, 0x22, 0x5C, 0x44, 0x31, 0x36, 0x58, 0x3B, 0x7A, 0x51, 0x5F, 0x52, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

uint16_t icom_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

uint32_t icom_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint16_t icom_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

uint32_t icom_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

void icom_put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}

void icom_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

void icom_put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFF);
}

void icom_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFF);
    p[1] = (uint8_t)((v >> 16) & 0xFF);
    p[2] = (uint8_t)((v >> 8) & 0xFF);
    p[3] = (uint8_t)(v & 0xFF);
}

void icom_encode_credentials(const char *text, uint8_t out[ICOM_CRED_LEN])
{
    memset(out, 0, ICOM_CRED_LEN);
    if (text == NULL) return;
    for (size_t i = 0; i < ICOM_CRED_LEN; ++i) {
        unsigned char ch = (unsigned char)text[i];
        if (ch == 0) break;
        int p = (int)ch + (int)i;
        if (p > 126) p = 32 + (p % 127);
        out[i] = PASSCODE_SEQUENCE[p];
    }
}

size_t icom_build_control(uint8_t *buf, uint16_t type, uint16_t seq,
                          uint32_t local_id, uint32_t remote_id, size_t total_len)
{
    if (buf == NULL || total_len < 16) return 0;
    memset(buf, 0, total_len);
    icom_put_le32(buf, (uint32_t)total_len);
    icom_put_le16(buf + 4, type);
    icom_put_le16(buf + 6, seq);
    icom_put_be32(buf + 8, local_id);
    icom_put_be32(buf + 12, remote_id);
    return total_len;
}

size_t icom_build_login(uint8_t *buf, uint32_t local_id, uint32_t remote_id,
                        uint16_t auth_seq, uint16_t token_request,
                        const char *user, const char *password)
{
    const size_t len = 0x80;
    if (icom_build_control(buf, 0x00, auth_seq, local_id, remote_id, len) != len) return 0;
    icom_put_be32(buf + 0x10, 0x70);
    buf[0x14] = 0x01;
    buf[0x15] = 0x00;
    icom_put_be16(buf + 0x16, auth_seq);
    icom_put_le16(buf + 0x1A, token_request);
    icom_encode_credentials(user, buf + 0x40);
    icom_encode_credentials(password, buf + 0x50);
    memcpy(buf + 0x60, "rigplane", 8);
    return len;
}

size_t icom_build_token(uint8_t *buf, uint32_t local_id, uint32_t remote_id,
                        uint16_t auth_seq, uint16_t token_request, uint32_t token,
                        uint8_t magic)
{
    const size_t len = 0x40;
    if (icom_build_control(buf, 0x00, auth_seq, local_id, remote_id, len) != len) return 0;
    icom_put_be32(buf + 0x10, 0x30);
    buf[0x14] = 0x01;
    buf[0x15] = magic;
    icom_put_be16(buf + 0x16, auth_seq);
    icom_put_le16(buf + 0x1A, token_request);
    icom_put_le32(buf + 0x1C, token);
    icom_put_be16(buf + 0x24, 0x0798);
    return len;
}

size_t icom_build_conninfo(uint8_t *buf, uint32_t local_id, uint32_t remote_id,
                           uint16_t auth_seq, uint16_t token_request, uint32_t token,
                           const char *user, uint16_t civ_local_port,
                           uint16_t audio_local_port)
{
    const size_t len = 0x90;
    if (icom_build_control(buf, 0x00, auth_seq, local_id, remote_id, len) != len) return 0;
    icom_put_be32(buf + 0x10, 0x80);
    buf[0x14] = 0x01;
    buf[0x15] = 0x03;
    icom_put_be16(buf + 0x16, auth_seq);
    icom_put_le16(buf + 0x1A, token_request);
    icom_put_le32(buf + 0x1C, token);
    icom_put_be16(buf + 0x27, 0x8010);
    memcpy(buf + 0x40, "ICOM-RADIO", 10);
    icom_encode_credentials(user, buf + 0x60);
    buf[0x70] = 0x01;
    buf[0x71] = 0x01;
    buf[0x72] = 0x04;
    buf[0x73] = 0x04;
    icom_put_be32(buf + 0x74, 48000);
    icom_put_be32(buf + 0x78, 48000);
    icom_put_be32(buf + 0x7C, civ_local_port);
    icom_put_be32(buf + 0x80, audio_local_port);
    icom_put_be32(buf + 0x84, 150);
    buf[0x88] = 0x01;
    return len;
}

size_t icom_build_open_stream(uint8_t *buf, uint32_t local_id, uint32_t remote_id,
                              uint16_t seq, bool open)
{
    const size_t len = 0x16;
    if (icom_build_control(buf, 0x00, seq, local_id, remote_id, len) != len) return 0;
    icom_put_be16(buf + 0x10, 0x01C0);
    icom_put_be16(buf + 0x13, seq);
    buf[0x15] = open ? 0x04 : 0x00;
    return len;
}

size_t icom_build_ping(uint8_t *buf, uint32_t local_id, uint32_t remote_id,
                       uint16_t seq, bool reply)
{
    const size_t len = 0x15;
    if (icom_build_control(buf, 0x05, seq, local_id, remote_id, len) != len) return 0;
    buf[0x10] = reply ? 0x01 : 0x00;
    return len;
}

size_t icom_build_civ(uint8_t *buf, uint32_t local_id, uint32_t remote_id,
                      uint16_t seq, uint16_t inner_seq,
                      const uint8_t *civ, size_t civ_len)
{
    if (buf == NULL || civ == NULL || civ_len == 0 || civ_len > 128) return 0;
    const size_t len = ICOM_CIV_HEADER_LEN + civ_len;
    if (icom_build_control(buf, 0x00, seq, local_id, remote_id, len) != len) return 0;
    buf[0x10] = 0xC1;
    icom_put_le16(buf + 0x11, (uint16_t)civ_len);
    icom_put_be16(buf + 0x13, inner_seq);
    memcpy(buf + ICOM_CIV_HEADER_LEN, civ, civ_len);
    return len;
}

size_t icom_build_audio(uint8_t *buf, icom_audio_part_t part,
                        uint32_t local_id, uint32_t remote_id, uint16_t inner_seq,
                        const uint8_t *pcm, size_t pcm_len)
{
    const size_t expected = (part == ICOM_AUDIO_PART1)
                                ? ICOM_AUDIO_PART1_BYTES : ICOM_AUDIO_PART2_BYTES;
    if (buf == NULL || pcm == NULL || pcm_len != expected) return 0;
    const size_t len = ICOM_AUDIO_HEADER_LEN + pcm_len;
    memset(buf, 0, len);
    icom_put_le32(buf, (uint32_t)len);
    icom_put_be32(buf + 8, local_id);
    icom_put_be32(buf + 12, remote_id);
    buf[16] = 0x80;
    buf[17] = 0x00;
    icom_put_be16(buf + 18, inner_seq);
    icom_put_be16(buf + 22, (uint16_t)pcm_len);
    memcpy(buf + ICOM_AUDIO_HEADER_LEN, pcm, pcm_len);
    return len;
}

bool icom_parse_login(const uint8_t *buf, size_t len, uint32_t *token,
                      uint16_t *token_request, uint32_t *error)
{
    if (buf == NULL || len < 0x40) return false;
    if (token != NULL) *token = icom_le32(buf + 0x1C);
    if (token_request != NULL) *token_request = icom_le16(buf + 0x1A);
    if (error != NULL) *error = icom_le32(buf + 0x30);
    return true;
}

bool icom_parse_civ_port(const uint8_t *buf, size_t len, uint16_t *port)
{
    if (buf == NULL || port == NULL) return false;
    if (len >= 0x80) {
        const uint32_t v = icom_be32(buf + 0x7C);
        if (v > 0 && v < 65536) {
            *port = (uint16_t)v;
            return true;
        }
    }
    if (len > 0x44) {
        const uint16_t v = icom_be16(buf + 0x42);
        if (v > 0) {
            *port = v;
            return true;
        }
    }
    return false;
}

bool icom_parse_ping_request(const uint8_t *buf, size_t len)
{
    return buf != NULL && len == 0x15 && icom_le16(buf + 4) == 0x05 && buf[0x10] == 0x00;
}

void icom_parse_civ_frames(const uint8_t *buf, size_t len,
                           icom_civ_frame_cb cb, void *user)
{
    if (buf == NULL || cb == NULL || len <= ICOM_CIV_HEADER_LEN) return;
    const uint8_t *stream = buf + ICOM_CIV_HEADER_LEN;
    size_t remaining = len - ICOM_CIV_HEADER_LEN;
    size_t i = 0;
    while (i + 1 < remaining) {
        if (stream[i] != 0xFE || stream[i + 1] != 0xFE) {
            ++i;
            continue;
        }
        size_t j = i + 2;
        while (j < remaining && stream[j] != 0xFD) ++j;
        if (j >= remaining) break;
        const size_t frame_len = j - i + 1;
        if (frame_len >= 6 && !cb(stream + i, frame_len, user)) return;
        i = j + 1;
    }
}

bool icom_parse_audio(const uint8_t *buf, size_t len, icom_audio_part_t *part,
                      uint16_t *transport_seq, uint16_t *inner_seq,
                      const uint8_t **pcm, size_t *pcm_len)
{
    if (buf == NULL || len < ICOM_AUDIO_HEADER_LEN) return false;
    const uint16_t total = (uint16_t)icom_le32(buf);
    if (total != len || buf[4] != 0 || buf[5] != 0) return false;
    icom_audio_part_t kind;
    if (buf[0] == 0x6C && buf[1] == 0x05 && buf[2] == 0 && buf[3] == 0 &&
        buf[4] == 0 && buf[5] == 0) {
        kind = ICOM_AUDIO_PART1;
    } else if (buf[0] == 0x44 && buf[1] == 0x02 && buf[2] == 0 && buf[3] == 0 &&
               buf[4] == 0 && buf[5] == 0) {
        kind = ICOM_AUDIO_PART2;
    } else {
        return false;
    }
    const uint16_t payload_len = icom_be16(buf + 22);
    const size_t expected = (kind == ICOM_AUDIO_PART1)
                                ? ICOM_AUDIO_PART1_BYTES : ICOM_AUDIO_PART2_BYTES;
    if (payload_len != expected || len != ICOM_AUDIO_HEADER_LEN + expected) return false;
    if (part != NULL) *part = kind;
    if (transport_seq != NULL) *transport_seq = icom_le16(buf + 6);
    if (inner_seq != NULL) *inner_seq = icom_be16(buf + 18);
    if (pcm != NULL) *pcm = buf + ICOM_AUDIO_HEADER_LEN;
    if (pcm_len != NULL) *pcm_len = payload_len;
    return true;
}

uint64_t icom_freq_bcd_to_hz(const uint8_t *bcd, size_t len)
{
    uint64_t hz = 0;
    uint64_t mult = 1;
    for (size_t i = 0; i < len; ++i) {
        const unsigned low = bcd[i] & 0x0F;
        const unsigned high = bcd[i] >> 4;
        hz += (uint64_t)low * mult;
        mult *= 10;
        hz += (uint64_t)high * mult;
        mult *= 10;
    }
    return hz;
}

size_t icom_freq_hz_to_bcd(uint64_t hz, uint8_t bcd[5])
{
    if (bcd == NULL || hz > 9999999999ULL) return 0;
    uint64_t v = hz;
    for (size_t i = 0; i < 5; ++i) {
        const uint64_t pair = v % 100;
        bcd[i] = (uint8_t)(((pair / 10) << 4) | (pair % 10));
        v /= 100;
    }
    return 5;
}

int icom_meter_bcd_to_int(uint16_t raw)
{
    // Wire bytes are 0xHH 0xLL, each nibble a decimal digit: 0x0129 -> 129.
    static const unsigned shift[4] = {12, 8, 4, 0};
    static const unsigned weight[4] = {1000, 100, 10, 1};
    int value = 0;
    for (size_t i = 0; i < 4; ++i) {
        const unsigned digit = (raw >> shift[i]) & 0x0FU;
        if (digit > 9U) return -1;
        value += (int)(digit * weight[i]);
    }
    return value;
}

// Piecewise linear interpolation over ascending calibration points.
static int meter_interp(int value, const int *points, const int *readings,
                        size_t count)
{
    if (value <= points[0]) return readings[0];
    for (size_t i = 1; i < count; ++i) {
        if (value <= points[i]) {
            const int span = points[i] - points[i - 1];
            const int rise = readings[i] - readings[i - 1];
            return readings[i - 1] +
                   (int)((int64_t)(value - points[i - 1]) * rise / span);
        }
    }
    return readings[count - 1];
}

int icom_meter_to_s(uint16_t raw)
{
    const int v = icom_meter_bcd_to_int(raw);
    if (v < 0) return -1;
    // 0..120 -> S0..S9; 120..241 -> S9+10..60 dB (encoded as 10..15).
    static const int points[3] = {0, 120, 241};
    static const int readings[3] = {0, 9, 15};
    return meter_interp(v, points, readings, 3);
}

int icom_power_to_percent(uint16_t raw)
{
    const int v = icom_meter_bcd_to_int(raw);
    if (v < 0) return -1;
    static const int points[3] = {0, 143, 213};
    static const int readings[3] = {0, 50, 100};
    const int percent = meter_interp(v, points, readings, 3);
    return percent > 100 ? 100 : percent;
}

int icom_swr_to_x10(uint16_t raw)
{
    const int v = icom_meter_bcd_to_int(raw);
    if (v < 0) return -1;
    static const int points[4] = {0, 48, 80, 120};
    static const int readings[4] = {10, 15, 20, 30};
    const int x10 = meter_interp(v, points, readings, 4);
    return x10 > 100 ? 100 : x10;
}

int icom_vd_to_x10(uint16_t raw)
{
    const int v = icom_meter_bcd_to_int(raw);
    if (v < 0) return -1;
    // 0013 (13) -> 10.0 V, 0241 (241) -> 16.0 V. Real 13.2 V reads ~0132.
    static const int points[3] = {0, 13, 241};
    static const int readings[3] = {0, 100, 160};
    const int vx10 = meter_interp(v, points, readings, 3);
    return vx10 > 300 ? 300 : vx10;
}

int icom_id_to_x10(uint16_t raw)
{
    const int v = icom_meter_bcd_to_int(raw);
    if (v < 0) return -1;
    static const int points[4] = {0, 97, 146, 241};
    static const int readings[4] = {0, 100, 150, 250};
    const int ax10 = meter_interp(v, points, readings, 4);
    return ax10 > 300 ? 300 : ax10;
}

bool icom_ptt_display_state(bool local_ptt, bool reported_ptt)
{
    if (local_ptt) return true;
    (void)reported_ptt;
    return false;
}

void icom_freq_reread_start(icom_freq_reread_t *r, int64_t now_us)
{
    if (r == NULL) return;
    r->active = true;
    r->start_us = now_us;
    // Delay the first query past the rig's channel-switch dead window: set
    // last_send so that (now - last_send) reaches INTERVAL only after the
    // initial delay has elapsed. START_DELAY > INTERVAL on purpose.
    r->last_send_us = now_us + (int64_t)ICOM_REREAD_FIRST_DELAY_US
                      - (int64_t)ICOM_REREAD_INTERVAL_US;
}

void icom_freq_reread_stop(icom_freq_reread_t *r)
{
    if (r == NULL) return;
    r->active = false;
    r->start_us = 0;
    r->last_send_us = 0;
}

icom_freq_reread_action_t icom_freq_reread_tick(icom_freq_reread_t *r,
                                                int64_t now_us)
{
    if (r == NULL || !r->active) return ICOM_REREAD_WAIT;
    if (now_us - r->start_us >= (int64_t)ICOM_REREAD_TIMEOUT_US) {
        return ICOM_REREAD_EXPIRED;
    }
    if (now_us - r->last_send_us >= (int64_t)ICOM_REREAD_INTERVAL_US) {
        r->last_send_us = now_us;
        return ICOM_REREAD_SEND;
    }
    return ICOM_REREAD_WAIT;
}

size_t icom_freq_hz_to_bcd_msb(uint64_t hz, uint8_t bcd[5])
{
    // MSB-first BCD for CI-V set-frequency commands (icom_lan.py uses
    // range(8,-2,-2)); the read-back frame is LSB-first and uses
    // icom_freq_bcd_to_hz().
    if (bcd == NULL || hz > 9999999999ULL) return 0;
    uint8_t lsb[5];
    (void)icom_freq_hz_to_bcd(hz, lsb);
    for (size_t i = 0; i < 5; ++i) bcd[i] = lsb[4 - i];
    return 5;
}

size_t icom_civ_select_vfo(uint8_t cmd[2], bool vfo_b)
{
    if (cmd == NULL) return 0;
    cmd[0] = 0x07;
    cmd[1] = vfo_b ? 0x01 : 0x00;  // IC-7100: VFO A=RX, VFO B=TX.
    return 2;
}

size_t icom_civ_set_mode(uint8_t cmd[2], uint8_t mode_code)
{
    if (cmd == NULL) return 0;
    // README.md / radio.py: IC-7100 "06 <mode>" uses exactly one mode byte.
    // Other Icom rigs append a filter byte; sending one to IC-7100 is invalid.
    cmd[0] = 0x06;
    cmd[1] = mode_code;
    return 2;
}

size_t icom_civ_set_freq(uint8_t cmd[6], uint32_t hz)
{
    if (cmd == NULL || hz > 999999999U) return 0;
    cmd[0] = 0x05;
    // README.md: 5-byte BCD, low byte first (icom_bcd() in radio.py).
    return (size_t)1 + icom_freq_hz_to_bcd(hz, cmd + 1);
}

size_t icom_civ_select_vfo_mode(uint8_t cmd[1])
{
    if (cmd == NULL) return 0;
    cmd[0] = 0x07;  // no sub-command: VFO mode
    return 1;
}

size_t icom_civ_select_mem_mode(uint8_t cmd[1])
{
    if (cmd == NULL) return 0;
    cmd[0] = 0x08;  // no sub-command: memory mode
    return 1;
}

size_t icom_civ_select_mem_ch(uint8_t cmd[3], uint16_t channel)
{
    if (cmd == NULL || channel == 0 || channel > 99) return 0;
    // 4-digit BCD shown MSB-first in the manual: 0001=M-CH01 ... 0099=M-CH99.
    // e.g. M-CH15 -> 08 00 15; M-CH01 -> 08 00 01.
    cmd[0] = 0x08;
    cmd[1] = 0x00;
    cmd[2] = (uint8_t)(((channel / 10) << 4) | (channel % 10));
    return 3;
}

size_t icom_civ_select_mem_bank(uint8_t cmd[3], uint8_t bank)
{
    if (cmd == NULL || bank == 0 || bank > 5) return 0;
    // IC-7100 Advanced Instructions, D command table:
    //   08 A0 01 = Select Memory Bank A ... 08 A0 05 = Bank E.
    cmd[0] = 0x08;
    cmd[1] = 0xA0;
    cmd[2] = bank;
    return 3;
}

size_t icom_civ_mem_write(uint8_t cmd[1])
{
    if (cmd == NULL) return 0;
    cmd[0] = 0x09;
    return 1;
}

size_t icom_civ_mem_to_vfo(uint8_t cmd[1])
{
    if (cmd == NULL) return 0;
    cmd[0] = 0x0A;
    return 1;
}

size_t icom_civ_build(uint8_t *buf, size_t buf_len, uint8_t radio_addr,
                      const uint8_t *cmd, size_t cmd_len)
{
    if (buf == NULL || cmd == NULL || cmd_len == 0) return 0;
    const size_t need = 5 + cmd_len;
    if (buf_len < need) return 0;
    buf[0] = 0xFE;
    buf[1] = 0xFE;
    buf[2] = radio_addr;
    buf[3] = ICOM_CTRL_ADDR;
    memcpy(buf + 4, cmd, cmd_len);
    buf[4 + cmd_len] = 0xFD;
    return need;
}

size_t icom_civ_stream_parse(const uint8_t *buf, size_t len,
                             icom_civ_frame_cb cb, void *user)
{
    if (buf == NULL || cb == NULL || len == 0) return 0;
    size_t consumed = 0;
    size_t i = 0;
    while (i + 1 < len) {
        if (buf[i] != 0xFE || buf[i + 1] != 0xFE) {
            ++i;
            ++consumed;
            continue;
        }
        size_t j = i + 2;
        while (j < len && buf[j] != 0xFD) ++j;
        if (j >= len) break; // incomplete frame; wait for more bytes
        const size_t frame_len = j - i + 1;
        if (!cb(buf + i, frame_len, user)) {
            consumed += j + 1;
            return consumed;
        }
        consumed += frame_len;
        i = j + 1;
    }
    return consumed;
}
