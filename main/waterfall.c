// waterfall.c - tiny fixed-point 64-point FFT for the scrolling spectrum.
#include "waterfall.h"

#include <string.h>

typedef struct {
    int32_t re;
    int32_t im;
} wf_complex_t;

static uint16_t wf_reverse6(uint16_t v)
{
    uint16_t r = 0;
    for (int i = 0; i < 6; ++i) {
        r = (uint16_t)((r << 1) | (v & 1u));
        v >>= 1;
    }
    return r;
}

void app_wf_spectrum(const int16_t *pcm, size_t samples, uint8_t out[APP_WF_BINS])
{
    if (pcm == NULL || out == NULL) return;

    // 48 kHz / 64 bins = 750 Hz per bin. Average the 20 ms block down to one
    // sample per bin so the FFT stays cheap on the no-FPU ESP32-C3.
    wf_complex_t buf[APP_WF_BINS];
    memset(buf, 0, sizeof(buf));
    const size_t stride = samples / APP_WF_BINS;
    if (stride == 0) {
        memset(out, 0, APP_WF_BINS);
        return;
    }
    for (size_t i = 0; i < APP_WF_BINS; ++i) {
        int32_t sum = 0;
        for (size_t j = 0; j < stride; ++j) {
            sum += pcm[i * stride + j];
        }
        buf[i].re = sum / (int32_t)stride;
    }

    // Bit-reversal permutation.
    for (uint16_t i = 1; i < APP_WF_BINS; ++i) {
        const uint16_t j = wf_reverse6(i);
        if (j > i) {
            const wf_complex_t tmp = buf[i];
            buf[i] = buf[j];
            buf[j] = tmp;
        }
    }

    // Fixed-point twiddle factors for the 64-point radix-2 FFT, Q14.
    static const int16_t COS_Q14[32] = {
        16384, 16305, 16069, 15679, 15137, 14449, 13623, 12665,
        11585, 10394, 9102, 7723, 6270, 4756, 3196, 1606,
        0, -1606, -3196, -4756, -6270, -7723, -9102, -10394,
        -11585, -12665, -13623, -14449, -15137, -15679, -16069, -16305
    };
    static const int16_t SIN_Q14[32] = {
        0, 1606, 3196, 4756, 6270, 7723, 9102, 10394,
        11585, 12665, 13623, 14449, 15137, 15679, 16069, 16305,
        16384, 16305, 16069, 15679, 15137, 14449, 13623, 12665,
        11585, 10394, 9102, 7723, 6270, 4756, 3196, 1606
    };

    for (uint16_t size = 2; size <= APP_WF_BINS; size = (uint16_t)(size << 1)) {
        const uint16_t half = (uint16_t)(size >> 1);
        const uint16_t step = (uint16_t)(64 / size);
        for (uint16_t base = 0; base < APP_WF_BINS; base = (uint16_t)(base + size)) {
            for (uint16_t k = 0; k < half; ++k) {
                const uint16_t tw = (uint16_t)(k * step);
                const int16_t wr = COS_Q14[tw];
                const int16_t wi = -SIN_Q14[tw];
                const uint16_t p = (uint16_t)(base + k);
                const uint16_t q = (uint16_t)(p + half);
                const int32_t tr = (buf[q].re * wr - buf[q].im * wi) >> 14;
                const int32_t ti = (buf[q].re * wi + buf[q].im * wr) >> 14;
                buf[q].re = buf[p].re - tr;
                buf[q].im = buf[p].im - ti;
                buf[p].re += tr;
                buf[p].im += ti;
            }
        }
    }

    for (size_t i = 0; i < APP_WF_BINS; ++i) {
        const int32_t re = buf[i].re < 0 ? -buf[i].re : buf[i].re;
        const int32_t im = buf[i].im < 0 ? -buf[i].im : buf[i].im;
        const int32_t mag = (re > im) ? re + (im >> 1) : im + (re >> 1);
        int32_t v = (mag * 16) / 64; // normalise the 64-point FFT roughly
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        out[i] = (uint8_t)v;
    }
}

void app_waterfall_init(app_waterfall_t *wf)
{
    if (wf == NULL) return;
    memset(wf, 0, sizeof(*wf));
}

void app_waterfall_push(app_waterfall_t *wf, const uint8_t bins[APP_WF_BINS])
{
    if (wf == NULL || bins == NULL) return;
    wf->head = (uint16_t)((wf->head + 1u) % APP_WF_ROWS);
    memcpy(wf->rows[wf->head], bins, APP_WF_BINS);
}

const uint8_t *app_waterfall_row(const app_waterfall_t *wf, uint16_t age)
{
    if (wf == NULL || age >= APP_WF_ROWS) return NULL;
    const uint16_t index = (uint16_t)((wf->head + APP_WF_ROWS - age) % APP_WF_ROWS);
    return wf->rows[index];
}
