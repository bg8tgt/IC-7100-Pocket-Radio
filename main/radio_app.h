// radio_app.h - 双模式应用管理：IC-7100 控制台 / 网络收音机。
#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    RADIO_APP_MODE_CONSOLE = 0,  // IC-7100 CI-V 控制台
    RADIO_APP_MODE_RECEIVER = 1, // 网络 MP3 收音机
} radio_app_mode_t;

typedef enum {
    RADIO_PLAY_IDLE = 0,
    RADIO_PLAY_CONNECTING,
    RADIO_PLAYING,
    RADIO_PLAY_ERROR,
} radio_play_state_t;

// 模式状态：NVS 持久化，启动时恢复。
esp_err_t radio_app_init(void);
// 按启动时恢复的模式拉起对应程序（控制台=icom_net+app_audio，收音机=流任务）。
// 严格互斥：任何时刻只运行其中一个程序的任务。
esp_err_t radio_app_start_initial(uint8_t volume_percent);
radio_app_mode_t radio_app_get_mode(void);
esp_err_t radio_app_set_mode(radio_app_mode_t mode); // 切换会启停各自任务/音频
bool radio_app_is_receiver(void);

// 收音机控制（仅在 RECEIVER 模式有效）
esp_err_t radio_app_play(uint16_t index);  // 播放指定台（0..RADIO_STATION_COUNT-1）
esp_err_t radio_app_play_next(int delta);  // 相对切台（+1/-1，循环）
esp_err_t radio_app_select_station(uint16_t index); // 设置里选台，不立即播放
uint16_t radio_app_get_station(void);
void radio_app_get_station_label(uint16_t index, char *out, size_t len);
esp_err_t radio_app_toggle_play_pause(void); // 短按 OK：播放/暂停
esp_err_t radio_app_stop(void);
esp_err_t radio_app_set_volume(uint8_t percent); // 0..100
uint8_t radio_app_get_volume(void);

// 收音机状态快照（UI 读取，线程安全快照）
typedef struct {
    radio_play_state_t state;
    bool paused;           // 播放被用户暂停（与失败/空闲区分）
    uint16_t index;
    const char *name;      // UTF-8 台名，空闲时为 ""
    const char *group;     // 分组标签
    uint32_t sample_rate;  // 当前解码采样率，0 未定
    uint8_t channels;
    uint32_t bitrate_kbps;
    uint32_t played_ms;
} radio_status_t;

void radio_app_get_status(radio_status_t *out);
// Wi-Fi 重新拿到 IP 时通知（可在事件回调里调用，只做计数）。
// 收音机若因断网落到"播放失败"，会据此自动重播当前台。
void radio_app_notify_network_ready(void);
uint16_t radio_app_station_count(void);
// Notify that the editable station list changed (called by radio_stations).
void radio_app_on_stations_changed(void);
