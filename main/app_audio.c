// app_audio.c - full-duplex 48 kHz audio worker for the radio link.
#include "app_audio.h"

#include "bsp_audio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "icom_net.h"
#include "math.h"
#include <string.h>

#define AUDIO_TASK_STACK 6144
#define RX_SLOTS 5
#define AUDIO_SAMPLE_RATE 48000U
#define ALERT_HZ 880.0
#define ALERT_MS 140U

static const char *TAG = "app_audio";

static uint8_t s_rx_pool[RX_SLOTS][ICOM_AUDIO_PCM_BYTES];
static QueueHandle_t s_rx_free;
static QueueHandle_t s_rx_ready;
static TaskHandle_t s_task;
static volatile bool s_running;
static volatile bool s_ptt;
static volatile bool s_muted;
static volatile bool s_alert;
static uint8_t s_rx_accum[ICOM_AUDIO_PCM_BYTES];
static bool s_have_part1;
static bool s_have_part2;

static void audio_task(void *arg)
{
    (void)arg;
    TickType_t last_alert = 0;
    while (s_running) {
        uint8_t *frame = NULL;
        if (xQueueReceive(s_rx_ready, &frame, pdMS_TO_TICKS(20)) == pdTRUE) {
            if (!s_ptt && !s_muted) {
                (void)bsp_audio_write(frame, ICOM_AUDIO_PCM_BYTES);
            }
            (void)xQueueSend(s_rx_free, &frame, 0);
            continue;
        }

        if (s_running && s_ptt) {
            uint8_t *tx = icom_net_tx_alloc(0);
            if (tx != NULL) {
                if (bsp_audio_read(tx, ICOM_AUDIO_PCM_BYTES) == ESP_OK) {
                    icom_net_tx_submit(tx);
                } else {
                    icom_net_tx_release(tx);
                }
            }
            continue;
        }

        if (s_alert && (xTaskGetTickCount() - last_alert) > pdMS_TO_TICKS(ALERT_MS + 120U)) {
            static int16_t tone[960];
            const size_t count = AUDIO_SAMPLE_RATE * ALERT_MS / 1000U;
            for (size_t i = 0; i < count; ++i) {
                // Short raised-cosine envelope avoids a click on the speaker.
                const double env = 0.5 - 0.5 * cos(2.0 * 3.141592653589793 *
                                                   (double)i / (double)count);
                tone[i] = (int16_t)(9000.0 * env *
                                    sin(2.0 * 3.141592653589793 * ALERT_HZ *
                                        (double)i / (double)AUDIO_SAMPLE_RATE));
            }
            for (size_t i = count; i < 960; ++i) tone[i] = 0;
            (void)bsp_audio_write(tone, sizeof(tone));
            last_alert = xTaskGetTickCount();
            s_alert = false;
        }
    }
    // 由任务自己清句柄：stop() 只设 s_running=false，不能替任务宣布"已退出"。
    if (s_task == xTaskGetCurrentTaskHandle()) s_task = NULL;
    vTaskDelete(NULL);
}

esp_err_t app_audio_start(uint8_t volume_percent)
{
    if (s_running) return ESP_OK;
    // 上一个音频任务可能还没退干净：s_running 是共享标志，直接再起一个会让
    // 两者同时写 I2S。等它退出（最多 1s）再启动。
    for (int i = 0; i < 100 && s_task != NULL; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    esp_err_t err = bsp_audio_init();
    if (err != ESP_OK) return err;
    err = bsp_audio_set_format(AUDIO_SAMPLE_RATE, 16, 1);
    if (err != ESP_OK) return err;
    bsp_audio_set_volume(volume_percent);

    // 队列长期复用，不在 stop() 里删除：旧任务可能仍阻塞在 xQueueReceive /
    // xQueueSend 上，删掉正在使用的队列就是 use-after-free，会直接 panic
    // （现场表现：切程序时偶发重启，回来看到"播放失败"）。
    if (s_rx_free == NULL) s_rx_free = xQueueCreate(RX_SLOTS, sizeof(uint8_t *));
    if (s_rx_ready == NULL) s_rx_ready = xQueueCreate(RX_SLOTS, sizeof(uint8_t *));
    if (!s_rx_free || !s_rx_ready) return ESP_ERR_NO_MEM;
    // 清掉上一轮可能残留的槽位，再按 RX_SLOTS 重新发牌，避免缓冲池越用越少。
    xQueueReset(s_rx_free);
    xQueueReset(s_rx_ready);
    for (size_t i = 0; i < RX_SLOTS; ++i) {
        uint8_t *p = s_rx_pool[i];
        (void)xQueueSend(s_rx_free, &p, 0);
    }

    s_running = true;
    s_ptt = false;
    s_muted = false;
    s_alert = false;
    s_have_part1 = false;
    s_have_part2 = false;
    if (xTaskCreate(audio_task, "icom_audio", AUDIO_TASK_STACK, NULL, 6, &s_task) != pdPASS) {
        s_running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void app_audio_stop(void)
{
    if (!s_running) return;
    s_running = false;
    // 等任务真正退出（最多 1s：它可能正卡在一次阻塞 I2S 写上）。队列不删，
    // 由 app_audio_start() 复用时重置，杜绝"删除别人正在用的队列"。
    for (int i = 0; i < 100 && s_task != NULL; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_task != NULL) {
        ESP_LOGW(TAG, "音频任务尚未退出，队列保留复用");
    }
}

void app_audio_set_ptt(bool on)
{
    s_ptt = on;
    if (on) {
        s_have_part1 = false;
        s_have_part2 = false;
    }
}

void app_audio_set_muted(bool muted)
{
    s_muted = muted;
}

void app_audio_set_volume(uint8_t percent)
{
    bsp_audio_set_volume(percent);
}

void app_audio_play_alert(void)
{
    s_alert = true;
}

esp_err_t app_audio_enqueue_rx(icom_audio_part_t part, const uint8_t *pcm, size_t bytes)
{
    if (pcm == NULL || bytes == 0 || s_rx_free == NULL || s_rx_ready == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (part == ICOM_AUDIO_PART1) {
        if (bytes > ICOM_AUDIO_PART1_BYTES) return ESP_ERR_INVALID_SIZE;
        memcpy(s_rx_accum, pcm, bytes);
        s_have_part1 = true;
    } else {
        if (bytes > ICOM_AUDIO_PART2_BYTES) return ESP_ERR_INVALID_SIZE;
        memcpy(s_rx_accum + ICOM_AUDIO_PART1_BYTES, pcm, bytes);
        s_have_part2 = true;
    }
    if (s_have_part1 && s_have_part2) {
        s_have_part1 = false;
        s_have_part2 = false;
        if (s_ptt) return ESP_OK;
        uint8_t *frame = NULL;
        if (xQueueReceive(s_rx_free, &frame, 0) == pdTRUE) {
            memcpy(frame, s_rx_accum, ICOM_AUDIO_PCM_BYTES);
            if (xQueueSend(s_rx_ready, &frame, 0) != pdTRUE) {
                (void)xQueueSend(s_rx_free, &frame, 0);
            }
        }
    }
    return ESP_OK;
}
