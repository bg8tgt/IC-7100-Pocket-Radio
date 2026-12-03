// app_state.h - shared, ESP-IDF/LVGL-independent state types for the Icom app.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define APP_FREQ_STR_LEN 24
#define APP_STATUS_STR_LEN 64

typedef enum {
    APP_LINK_IDLE = 0,
    APP_LINK_PROVISIONING,
    APP_LINK_CONNECTING,
    APP_LINK_READY,
    APP_LINK_ERROR,
} app_link_t;

// Wi-Fi/network state, kept separate from the radio (CI-V) link so the UI can
// show at a glance whether a failure is local (no Wi-Fi) or remote (no radio).
typedef enum {
    APP_NET_IDLE = 0,
    APP_NET_PROVISIONING,
    APP_NET_CONNECTING,
    APP_NET_CONNECTED,
    APP_NET_ERROR,
} app_net_t;

typedef enum {
    APP_SIDE_MODE = 0,      // Cycle LSB/USB/AM/CW/RTTY/FM/DV.
    APP_SIDE_STEP,          // Cycle the tuning step (100Hz..100kHz).
    APP_SIDE_RECONNECT,     // Drop and re-establish the radio link.
    APP_SIDE_MUTE,          // Mute/unmute received audio.
    APP_SIDE_NONE,          // Do nothing.
    APP_SIDE_COUNT,
} app_side_action_t;

typedef struct {
    app_link_t link;        // Radio CI-V link state.
    app_net_t net;          // Wi-Fi / local network state.
    bool ptt;
    bool muted;
    uint32_t freq_hz;       // Displayed VFO (IC-7100 VFO A / RX).
    uint8_t mode_code;      // CI-V mode byte.
    int s_value;            // 0..9 = S0..S9, 10..15 = S9+10..60 dB, -1 n/a.
    int swr_x10;            // SWR x 10, -1 when unavailable.
    int power_percent;      // 0..100, -1 when unavailable.
    int vd_x10;             // Supply voltage x 10 (e.g. 120 = 12.0V), -1 if n/a.
    int id_x10;             // Drain current x 10 (e.g. 15 = 1.5A), -1 if n/a.
    uint32_t tx_ms;         // Current or last transmission duration.
    int rtt_ms;
    int loss_x10;           // Percentage x 10.
    char ip[16];            // Device IPv4 address (STA or SoftAP), "" if none.
    char status[APP_STATUS_STR_LEN];
} app_status_t;

static inline const char *app_side_action_name(app_side_action_t action)
{
    switch (action) {
        case APP_SIDE_MODE: return "模式切换";
        case APP_SIDE_STEP: return "步进切换";
        case APP_SIDE_RECONNECT: return "重连电台";
        case APP_SIDE_MUTE: return "静音切换";
        case APP_SIDE_NONE: return "未设置";
        default: return "未知";
    }
}
