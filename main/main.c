// main/main.c - IC-7100 handheld console application entry.
//
// Startup order matters: NVS -> display/LVGL -> UI -> audio -> keys -> network.
// The network task publishes status into the UI immediately, so the UI must
// already exist; the audio worker must be running before radio audio arrives.
#include "app_audio.h"
#include "app_config.h"
#include "bsp_battery.h"
#include "app_ui.h"
#include "bsp_button.h"
#include "bsp_display.h"
#include "bsp_i2c.h"
#include "bsp_pins.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "icom_net.h"
#include "key_guard.h"
#include "radio_app.h"
#include "nvs_flash.h"

#define INPUT_QUEUE_DEPTH 8
#define KEY_GUARD_MAX_US (10LL * 1000 * 1000)

static const char *TAG = "main";

typedef struct {
    bsp_btn_t btn;
    bsp_btn_ev_t ev;
} input_event_t;

static QueueHandle_t s_input_queue;
static TaskHandle_t s_input_task;
static key_guard_t s_key_guard;
static volatile bool s_input_ready;

static void input_task(void *arg)
{
    (void)arg;
    input_event_t input;
    for (;;) {
        if (xQueueReceive(s_input_queue, &input, portMAX_DELAY) == pdTRUE) {
            // UI key handler only updates plain snapshots and enqueues protocol
            // commands; it never touches lv_* objects.
            app_ui_key(input.btn, input.ev);
        }
    }
}

// Button callbacks run on the shared esp_timer task: enqueue only, never block.
static void on_key(bsp_btn_t btn, bsp_btn_ev_t ev, void *user)
{
    (void)user;
    const bool was_armed = s_key_guard.armed;
    if (key_guard_consume(&s_key_guard, ev == BSP_BTN_RELEASE, esp_timer_get_time())) {
        if (was_armed && !s_key_guard.armed) {
            ESP_LOGI(TAG, "唤醒键已松手,按键恢复响应");
        }
        return;
    }
    if (!s_input_ready || s_input_queue == NULL) return;
    const input_event_t input = { .btn = btn, .ev = ev };
    (void)xQueueSend(s_input_queue, &input, 0);
}

static esp_err_t input_dispatch_init(void)
{
    s_input_queue = xQueueCreate(INPUT_QUEUE_DEPTH, sizeof(input_event_t));
    if (s_input_queue == NULL) return ESP_ERR_NO_MEM;
    if (xTaskCreate(input_task, "console_input", 3072, NULL, 5, &s_input_task) != pdPASS) {
        vQueueDelete(s_input_queue);
        s_input_queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS 需要擦除后重建: %s", esp_err_to_name(err));
        (void)nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS 初始化失败: %s", esp_err_to_name(err));
        return;
    }
    err = app_config_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "配置读取失败: %s", esp_err_to_name(err));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "IC-7100 随身控制台启动");
    const uint32_t wake_causes = esp_sleep_get_wakeup_causes();
    if (wake_causes & (1u << ESP_SLEEP_WAKEUP_GPIO)) {
        key_guard_arm(&s_key_guard, esp_timer_get_time(), KEY_GUARD_MAX_US);
        ESP_LOGI(TAG, "按键唤醒:先屏蔽按键动作,直到那颗键松手");
    }

    init_nvs();
    bsp_i2c_init();

    // Fuel gauge is optional hardware: a missing/failed gauge must not block
    // the console. The UI shows the battery icon as unavailable in that case.
    const esp_err_t batt_err = bsp_battery_init();
    if (batt_err != ESP_OK) {
        ESP_LOGW(TAG, "电量计不可用(%s),界面将隐藏电量图标", esp_err_to_name(batt_err));
    }

    if (bsp_display_init() != ESP_OK || bsp_lvgl_init() == NULL) {
        ESP_LOGE(TAG, "显示/LVGL 初始化失败,控制台无法继续。"
                      "检查 SPI 接线(MOSI=%d SCLK=%d CS=%d DC=%d BL=%d)",
                 BSP_LCD_MOSI, BSP_LCD_SCLK, BSP_LCD_CS, BSP_LCD_DC, BSP_LCD_BL);
        return;
    }
    bsp_display_backlight(100);

    esp_err_t err = app_ui_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "界面初始化失败: %s", esp_err_to_name(err));
        return;
    }

    app_config_t cfg;
    app_config_get(&cfg);

    err = input_dispatch_init();
    if (err == ESP_OK) {
        err = bsp_button_init(on_key, NULL);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "按键初始化失败: %s", esp_err_to_name(err));
        if (s_input_task) {
            vTaskDelete(s_input_task);
            s_input_task = NULL;
        }
        if (s_input_queue) {
            vQueueDelete(s_input_queue);
            s_input_queue = NULL;
        }
    } else if (s_key_guard.armed) {
        const bool released = bsp_button_read_mv() >= BSP_BTN_MV_RELEASED_MIN;
        key_guard_sync_released(&s_key_guard, released);
    }
    s_input_ready = (err == ESP_OK);

    // 模式管理：按启动时恢复的模式拉起对应程序。
    // 两个程序严格互斥——同一时刻只运行控制台或收音机其中一个。
    err = radio_app_init();
    if (err != ESP_OK) ESP_LOGE(TAG, "模式管理初始化失败: %s", esp_err_to_name(err));
    err = radio_app_start_initial(cfg.volume);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "程序启动失败: %s", esp_err_to_name(err));
        app_ui_toast("程序启动失败");
    }

    ESP_LOGI(TAG, "就绪: 显示=OK 按键=%d 模式=%s",
             (int)s_input_ready,
             radio_app_is_receiver() ? "收音机" : "控制台");
}
