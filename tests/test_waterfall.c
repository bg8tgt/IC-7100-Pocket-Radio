#include "waterfall.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); exit(1); } } while (0)

int main(void)
{
    int16_t pcm[960];
    for (size_t i = 0; i < 960; ++i) {
        pcm[i] = (int16_t)(12000.0 * sin(2.0 * 3.141592653589793 * 12000.0 *
                                        (double)i / 48000.0));
    }
    uint8_t bins[APP_WF_BINS] = {0};
    app_wf_spectrum(pcm, 960, bins);
    size_t peak = 0;
    for (size_t i = 1; i < APP_WF_BINS; ++i) {
        if (bins[i] > bins[peak]) peak = i;
    }
    CHECK(peak >= 15 && peak <= 17);
    CHECK(bins[peak] > 10);

    app_waterfall_t wf;
    app_waterfall_init(&wf);
    for (size_t i = 0; i < APP_WF_ROWS; ++i) {
        uint8_t row[APP_WF_BINS];
        memset(row, (uint8_t)i, sizeof(row));
        app_waterfall_push(&wf, row);
    }
    CHECK(app_waterfall_row(&wf, 0)[0] == APP_WF_ROWS - 1);
    CHECK(app_waterfall_row(&wf, APP_WF_ROWS - 1)[0] == 0);
    CHECK(app_waterfall_row(&wf, APP_WF_ROWS) == NULL);

    puts("waterfall tests: PASS");
    return 0;
}
