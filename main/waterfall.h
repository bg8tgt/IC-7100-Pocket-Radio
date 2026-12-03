// waterfall.h - bounded spectrum history, independent of LVGL and ESP-IDF.
#pragma once

#include <stddef.h>
#include <stdint.h>

#define APP_WF_BINS 64U
#define APP_WF_ROWS 48U

typedef struct {
    uint8_t rows[APP_WF_ROWS][APP_WF_BINS];
    uint16_t head;
} app_waterfall_t;

// Convert one 20 ms mono PCM block (960 samples at 48 kHz) into 64 log-scaled
// magnitude bins in the range 0..255.
void app_wf_spectrum(const int16_t *pcm, size_t samples, uint8_t out[APP_WF_BINS]);
void app_waterfall_init(app_waterfall_t *wf);
void app_waterfall_push(app_waterfall_t *wf, const uint8_t bins[APP_WF_BINS]);
const uint8_t *app_waterfall_row(const app_waterfall_t *wf, uint16_t age);
