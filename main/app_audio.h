// app_audio.h - ES8311 playback/capture worker for received radio audio and
// the local transmit alert tone.
#pragma once

#include "esp_err.h"
#include "icom_protocol.h"
#include <stdbool.h>
#include <stdint.h>

esp_err_t app_audio_start(uint8_t volume_percent);
void app_audio_stop(void);
void app_audio_set_ptt(bool on);
void app_audio_set_muted(bool muted);
void app_audio_set_volume(uint8_t percent);
void app_audio_play_alert(void);

// Called from the network task; combines the two 20 ms Icom audio parts.
esp_err_t app_audio_enqueue_rx(icom_audio_part_t part, const uint8_t *pcm, size_t bytes);
