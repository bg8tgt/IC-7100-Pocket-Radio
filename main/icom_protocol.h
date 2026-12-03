// icom_protocol.h - pure C helpers for the Icom LAN/CI-V/audio protocols.
// No ESP-IDF or LVGL dependency so the framing logic can be host-tested.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ICOM_CTRL_PORT 50001U
#define ICOM_CIV_PORT 50002U
#define ICOM_AUDIO_PORT 50003U
#define ICOM_PASSTHROUGH_PORT 4001U   // IC-7100 CI-V TCP serial-server passthrough
#define ICOM_CIV_ADDR_7100 0x88U
#define ICOM_CTRL_ADDR 0xE0U
#define ICOM_CIV_HEADER_LEN 0x15U
#define ICOM_AUDIO_HEADER_LEN 24U
#define ICOM_AUDIO_PCM_BYTES 1920U
#define ICOM_AUDIO_PART1_BYTES 1364U
#define ICOM_AUDIO_PART2_BYTES 556U
#define ICOM_CRED_LEN 16U

typedef enum {
    ICOM_AUDIO_PART1 = 0,
    ICOM_AUDIO_PART2 = 1,
} icom_audio_part_t;

typedef bool (*icom_civ_frame_cb)(const uint8_t *frame, size_t frame_len, void *user);

void icom_encode_credentials(const char *text, uint8_t out[ICOM_CRED_LEN]);

size_t icom_build_control(uint8_t *buf, uint16_t type, uint16_t seq,
                          uint32_t local_id, uint32_t remote_id, size_t total_len);
size_t icom_build_login(uint8_t *buf, uint32_t local_id, uint32_t remote_id,
                        uint16_t auth_seq, uint16_t token_request,
                        const char *user, const char *password);
size_t icom_build_token(uint8_t *buf, uint32_t local_id, uint32_t remote_id,
                        uint16_t auth_seq, uint16_t token_request, uint32_t token,
                        uint8_t magic);
size_t icom_build_conninfo(uint8_t *buf, uint32_t local_id, uint32_t remote_id,
                           uint16_t auth_seq, uint16_t token_request, uint32_t token,
                           const char *user, uint16_t civ_local_port,
                           uint16_t audio_local_port);
size_t icom_build_open_stream(uint8_t *buf, uint32_t local_id, uint32_t remote_id,
                              uint16_t seq, bool open);
size_t icom_build_ping(uint8_t *buf, uint32_t local_id, uint32_t remote_id,
                       uint16_t seq, bool reply);
size_t icom_build_civ(uint8_t *buf, uint32_t local_id, uint32_t remote_id,
                      uint16_t seq, uint16_t inner_seq,
                      const uint8_t *civ, size_t civ_len);
size_t icom_build_audio(uint8_t *buf, icom_audio_part_t part,
                        uint32_t local_id, uint32_t remote_id, uint16_t inner_seq,
                        const uint8_t *pcm, size_t pcm_len);

bool icom_parse_login(const uint8_t *buf, size_t len, uint32_t *token,
                      uint16_t *token_request, uint32_t *error);
bool icom_parse_civ_port(const uint8_t *buf, size_t len, uint16_t *port);
bool icom_parse_ping_request(const uint8_t *buf, size_t len);
void icom_parse_civ_frames(const uint8_t *buf, size_t len,
                           icom_civ_frame_cb cb, void *user);
bool icom_parse_audio(const uint8_t *buf, size_t len, icom_audio_part_t *part,
                      uint16_t *transport_seq, uint16_t *inner_seq,
                      const uint8_t **pcm, size_t *pcm_len);

uint64_t icom_freq_bcd_to_hz(const uint8_t *bcd, size_t len);
size_t icom_freq_hz_to_bcd(uint64_t hz, uint8_t bcd[5]);
size_t icom_freq_hz_to_bcd_msb(uint64_t hz, uint8_t bcd[5]);

// IC-7100 CI-V command payloads (contents between FE FE ... FD), host-testable.
// VFO select: 07 00 (VFO A / RX) or 07 01 (VFO B / TX) per icom_models.py.
size_t icom_civ_select_vfo(uint8_t cmd[2], bool vfo_b);
// Set mode: 06 <mode> — IC-7100 takes a single mode byte; an extra filter
// byte makes the command invalid (README.md / radio.py mode_single_byte).
size_t icom_civ_set_mode(uint8_t cmd[2], uint8_t mode_code);
// Set frequency: 05 <5-byte BCD, low byte first> (no VFO byte; VFO is
// selected separately with 07 00/01).
size_t icom_civ_set_freq(uint8_t cmd[6], uint32_t hz);

// IC-7100 VFO / memory mode commands (IC-7100 Advanced Instructions,
// D command table):
//   07            -> select VFO (frequency) mode
//   08            -> select memory mode
//   08 <ch_hi ch_lo> -> select memory channel (BCD, 0001=M-CH01 .. 0099=M-CH99)
//   09            -> memory write (store displayed VFO into current M-Ch)
//   0A            -> memory copy to VFO (recall current M-Ch to VFO)
size_t icom_civ_select_vfo_mode(uint8_t cmd[1]);
size_t icom_civ_select_mem_mode(uint8_t cmd[1]);
size_t icom_civ_select_mem_ch(uint8_t cmd[3], uint16_t channel);
// Select Memory Bank: 08 A0 <bank>, bank 1=A .. 5=E (IC-7100 D command table).
size_t icom_civ_select_mem_bank(uint8_t cmd[3], uint8_t bank);
size_t icom_civ_mem_write(uint8_t cmd[1]);
size_t icom_civ_mem_to_vfo(uint8_t cmd[1]);

// Raw CI-V frames for TCP serial passthrough (no RS-BA1 transport header).
// Frame layout: FE FE <radio> E0 <cmd...> FD
size_t icom_civ_build(uint8_t *buf, size_t buf_len, uint8_t radio_addr,
                      const uint8_t *cmd, size_t cmd_len);
// Extract complete FE FE ... FD frames from a raw TCP byte stream. Calls cb
// for each frame (including delimiters); returns bytes consumed.
size_t icom_civ_stream_parse(const uint8_t *buf, size_t len,
                             icom_civ_frame_cb cb, void *user);
// IC-7100 CI-V meter payloads are 4-digit BCD (0000..0255), not binary.
// Returns -1 when a nibble is not decimal.
int icom_meter_bcd_to_int(uint16_t raw);
// Meter conversions use the calibration points in IC-7100 Advanced Instructions:
//   S:   0000=S0, 0120=S9, 0241=S9+60 dB
//   PO:  0000=0%, 0143=50%, 0213=100%
//   SWR: 0000=1.0, 0048=1.5, 0080=2.0, 0120=3.0
//   Vd:  0000=0V, 0013=10V, 0241=16V
//   Id:  0000=0A, 0097=10A, 0146=15A, 0241=25A
// S result: 0..9 = S0..S9, 10..15 = S9+10..60 dB.
int icom_meter_to_s(uint16_t raw);
int icom_power_to_percent(uint16_t raw);
int icom_swr_to_x10(uint16_t raw);
int icom_vd_to_x10(uint16_t raw);
int icom_id_to_x10(uint16_t raw);
// A locally requested PTT wins over a stale/reordered CI-V status reply.
// Once the local key is released, a stale "TX" reply must not restart it.
bool icom_ptt_display_state(bool local_ptt, bool reported_ptt);

// Frequency re-read scheduler for memory-channel changes. After selecting a
// memory channel/bank the rig needs a moment to switch (a TCP serial server
// may batch frames for ~200 ms), so 0x03 must be retried until one reply
// arrives. Kept free of ESP-IDF/LVGL deps so the timing is host-testable.
#define ICOM_REREAD_INTERVAL_US 80000   // 80 ms between retries
#define ICOM_REREAD_TIMEOUT_US 1200000  // give up after 1.2 s of silence
// The rig stops answering briefly while it switches memory channels/banks and
// while the TCP serial server batches frames. 60 ms is past the CI-V switch
// window on an IC-7100 but still well under one UI refresh, so the readout
// follows a channel change immediately instead of lagging a quarter second.
#define ICOM_REREAD_FIRST_DELAY_US 60000  // 60 ms before the first 0x03

typedef struct {
    bool active;
    int64_t start_us;
    int64_t last_send_us;
} icom_freq_reread_t;

typedef enum {
    ICOM_REREAD_WAIT = 0,  // nothing to do on this tick
    ICOM_REREAD_SEND,      // caller should send a 0x03 query now
    ICOM_REREAD_EXPIRED,   // window timed out; caller should stop
} icom_freq_reread_action_t;

void icom_freq_reread_start(icom_freq_reread_t *r, int64_t now_us);
void icom_freq_reread_stop(icom_freq_reread_t *r);
icom_freq_reread_action_t icom_freq_reread_tick(icom_freq_reread_t *r,
                                                int64_t now_us);

uint16_t icom_le16(const uint8_t *p);
uint32_t icom_le32(const uint8_t *p);
uint16_t icom_be16(const uint8_t *p);
uint32_t icom_be32(const uint8_t *p);
void icom_put_le16(uint8_t *p, uint16_t v);
void icom_put_le32(uint8_t *p, uint32_t v);
void icom_put_be16(uint8_t *p, uint16_t v);
void icom_put_be32(uint8_t *p, uint32_t v);
