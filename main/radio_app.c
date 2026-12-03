// radio_app.c - 双模式管理 + 网络收音机播放引擎。
//
// 设计要点：
//   1. 收音机与 IC-7100 控制台共用 ES8311/I2S，因此切换模式时必须
//      停掉对方的音频任务，避免 I2S 写入竞争与音轨串扰。
//   2. MP3 解码用 helix（来自源 Arduino 工程，已适配为 C3 无 PSRAM 版本）。
//   3. HTTP 拉流用 ESP-IDF 原生 esp_http_client，ICY 元数据按 icy-metaint 剥离。
//   4. 网络错误时自动重试当前台 N 次，之后顺序切下一台。
#include "radio_app.h"

#include "app_audio.h"
#include "app_config.h"
#include "bsp_audio.h"
#include "esp_err.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_task_wdt.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "icom_net.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"
#include "radio_mp3_bridge.h"
#include "radio_stations.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "radio_app";

// ---- 参数（对齐源 Arduino 工程行为）----
#define RADIO_UA              "AI-Passport-Radio/1.0"
// 读超时同时决定切台响应：旧连接读阻塞最长就是这个时间，新台要等它返回
// 才真正开始拉流。6s 会让切台明显发木，3s 足够直播流判定"暂时没数据"。
#define HTTP_TIMEOUT_MS       3000
#define NET_READ_CHUNK        512
// 连接重试收敛到 3 次：过去 5 次 × 10s 超时会让界面长时间停在"连接中"，
// 看起来像卡死。失败要尽快落到 ERROR 状态让用户能立即切台/返回。
#define RECONNECT_MAX         3
#define RECONNECT_MS          600
#define PREBUFFER_BYTES       (32 * 1024)
// helix IMDCT/Huffman 递归较深，8KB 不够；常驻任务只申请一次，20KB 留足余量
// 又不至于把本来只有几 KB 的剩余堆再压掉 8KB。
#define STREAM_TASK_STACK     20480
#define WIN_SIZE              (NET_READ_CHUNK * 4)  // 2048 字节解码窗口，给环形缓冲留堆
// 低水位：低于此值才补网络数据。esp_http_client_read() 会一直循环读满
// 请求的字节数才返回，一次请求 WIN_SIZE 在 64kbps 直播流上会阻塞约 500ms；
// 期间不解码、不写 I2S，而 I2S DMA 只有约 30ms 缓冲 -> 周期性 underrun 卡顿。
// 让窗口维持半满（约 256ms 音频）即可吸收网络抖动，无需额外分配内存。
#define WIN_LOW_WATER         (WIN_SIZE / 2)
// 网络读取与解码/I2S 写入必须解耦：esp_http_client_read() 即使只请求 512B，
// 在 128kbps 直播流上也会阻塞约 32ms，I2S DMA 只有约 30ms 缓冲，周期性
// underrun 就是"还在播但卡顿"。现在由独立 fetch 任务阻塞读 HTTP 并写入
// 环形缓冲，解码任务只从环形缓冲取数据，永远不等网络。
// 8KB 环 + 4KB 栈在起播后只剩 4~7KB 堆，源端一断流就连 fetch 任务的栈
// 都分配不出来（真机日志：create fetch task failed heap=6808），随后刷
// "播放失败"。收音机模式没有 PSRAM，4KB 环 + 3KB 栈留出重连余量优先。
#define FETCH_RING_SIZE       (4 * 1024)
#define FETCH_READ_CHUNK      NET_READ_CHUNK
#define FETCH_READ_TIMEOUT_MS 1200         // fetch 任务单独用，便于快速切台
#define FETCH_PREBUFFER       (2 * 1024)   // 开声前先在环形缓冲攒够
#define FETCH_TASK_STACK      3072
#define PCM_MAX_SAMPLES       (1152 * 2)
#define META_INT_DEFAULT      0

// ---- 模式与配置（NVS）----
#define NVS_NAMESPACE         "radio_app"
#define NVS_KEY_MODE          "mode"
#define NVS_KEY_STATION       "station"
#define NVS_KEY_STATION_KEY   "station_key"  // stable across list edits
#define NVS_KEY_VOLUME        "volume"

static radio_app_mode_t s_mode = RADIO_APP_MODE_CONSOLE;
static uint8_t s_volume = 70;
static uint16_t s_station = 0;
static uint16_t s_station_key = 0;
// UI status points at these, not at Flash/NVS strings: a web edit can change
// the station name while the panel is showing it.
static char s_station_name[RADIO_ST_NAME_MAX] = "";
static char s_station_group[RADIO_ST_GROUP_MAX] = "";

// ---- 播放状态（UI 快照）----
// LVGL 任务会在 radio_app_init() 之前跑 tick；静态初值必须可用，
// 否则收音机模式刚读出 mode=1 时 UI 会先看到 NULL 的 name/group 而崩溃。
static radio_status_t s_status = {
    .state = RADIO_PLAY_IDLE,
    .name = "",
    .group = "",
};
static TaskHandle_t s_stream_task = NULL;
static volatile bool s_stop_request = false;
// 串行化"任务退出"和"新请求"：离开收音机时任务可能还卡在 3s 的 HTTP 读里，
// 这期间又切回收音机会产生竞态——任务决定退出、新代码却以为任务还在。
static SemaphoreHandle_t s_stream_lock;
// 当前请求的台号。播放任务常驻，切台只改请求 + 递增代际，不再重建任务。
static volatile uint16_t s_req_index = 0;
// 播放代际：每次 start/stop 递增。任务持有创建时的代际，一旦发现自己过期
// 就主动退出，避免旧任务卡在 10s HTTP 读里、新任务又重置 s_stop_request
// 后出现的双任务并发（表现为连续切台时部分频道播放失败）。
static volatile uint32_t s_stream_epoch = 0;
static bool s_streaming = false;
static bool s_paused = false;
// Wi-Fi 重新拿到 IP 的序号。事件回调只递增这个计数（不能在那里做
// NVS/建任务这类重活），由播放任务在自己的循环里消费。
static volatile uint32_t s_net_ready_seq;

// ---- HTTP 抓取任务 <-> 解码任务的环形缓冲 ----
// 单生产者（fetch 任务）单消费者（stream 任务），ESP32-C3 单核，靠 volatile
// 索引与先写数据后更新尾指针的顺序即可保证一致性，不需要互斥量。
static uint8_t *s_fetch_ring;
static volatile size_t s_fetch_head;
static volatile size_t s_fetch_tail;
static volatile bool s_fetch_done;
static bool s_wdt_active;   // 播放任务已订阅看门狗时由自己喂狗
static volatile bool s_fetch_failed;
static volatile bool s_fetch_abort;
static volatile uint32_t s_fetch_bytes;
static radio_station_view_t s_fetch_station;
static TaskHandle_t s_fetch_task;

// ---- 内部辅助 ----

static void save_field_u16(const char *key, uint16_t v);
static void save_field_u32(const char *key, uint32_t v);

static void status_reset(void)
{
    memset(&s_status, 0, sizeof(s_status));
    s_status.state = RADIO_PLAY_IDLE;
    s_status.paused = false;
    s_station_name[0] = '\0';
    s_station_group[0] = '\0';
    s_status.name = s_station_name;
    s_status.group = s_station_group;
}

// Refresh the panel snapshot from the editable list and persist the stable
// station key so adding/deleting entries cannot silently retune the rig.
static void set_station_meta(uint16_t index)
{
    radio_station_view_t view;
    if (!radio_stations_get(index, &view)) {
        snprintf(s_station_name, sizeof(s_station_name), "--");
        snprintf(s_station_group, sizeof(s_station_group), "收音机");
        s_status.index = index;
        s_status.name = s_station_name;
        s_status.group = s_station_group;
        return;
    }
    snprintf(s_station_name, sizeof(s_station_name), "%s", view.name);
    snprintf(s_station_group, sizeof(s_station_group), "%s", view.group);
    s_status.index = index;
    s_status.name = s_station_name;
    s_status.group = s_station_group;
    s_station_key = view.key;
    save_field_u16(NVS_KEY_STATION, index);
    save_field_u32(NVS_KEY_STATION_KEY, (uint32_t)s_station_key);
}

static void load_config(void)
{
    status_reset();  // 先保证 UI 快照可用，再更新模式
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        uint8_t v = 0;
        if (nvs_get_u8(h, NVS_KEY_MODE, &v) == ESP_OK && v <= 1) {
            s_mode = (radio_app_mode_t)v;
        }
        if (nvs_get_u8(h, NVS_KEY_VOLUME, &v) == ESP_OK && v <= 100) {
            s_volume = v;
        }
        uint32_t key = 0;
        uint16_t idx = 0;
        if (nvs_get_u32(h, NVS_KEY_STATION_KEY, &key) == ESP_OK &&
            key <= 0xFFFFU &&
            radio_stations_find_key((uint16_t)key, &idx)) {
            s_station = idx;
            s_station_key = (uint16_t)key;
        } else {
            uint16_t st = 0;
            if (nvs_get_u16(h, NVS_KEY_STATION, &st) == ESP_OK &&
                st < radio_stations_count()) {
                s_station = st;
            }
        }
        nvs_close(h);
    }
    if (s_station >= radio_stations_count()) s_station = 0;
    status_reset();
    ESP_LOGI(TAG, "mode=%d volume=%u station=%u/%u", (int)s_mode,
             s_volume, s_station, (unsigned)radio_stations_count());
}

static void save_field_u8(const char *key, uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, key, v);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void save_field_u16(const char *key, uint16_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u16(h, key, v);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void save_field_u32(const char *key, uint32_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u32(h, key, v);
        nvs_commit(h);
        nvs_close(h);
    }
}

// 只有"当前代际且未停止"的任务才允许继续运行。过期任务会在下一个检查点
// 自行退出；这样即使它卡在 HTTP 读里、新任务又把 s_stop_request 清零，
// 也不会出现两个流任务同时写 I2S 的情况。
static inline bool stream_epoch_valid(uint32_t epoch)
{
    return epoch == s_stream_epoch && !s_stop_request;
}

// 只有"当前代际"的任务才允许写共享状态。切台后旧任务仍可能从 6s 的 HTTP
// 读超时里返回，此时它若写 RADIO_PLAY_ERROR，会把新任务刚设好的"播放中"
// 直接抹成"播放失败"——网络和音频其实都正常。所有状态写入都要先过这里。
static inline bool stream_current(uint32_t epoch)
{
    return epoch == s_stream_epoch;
}

// 环形缓冲保留一个空位区分满/空，因而可用容量为 FETCH_RING_SIZE - 1。
static inline size_t ring_used(void)
{
    const size_t h = s_fetch_head;
    const size_t t = s_fetch_tail;
    return t >= h ? t - h : FETCH_RING_SIZE - h + t;
}

static inline size_t ring_space(void)
{
    return (FETCH_RING_SIZE - 1) - ring_used();
}

static void ring_push(const uint8_t *data, size_t len)
{
    const size_t t = s_fetch_tail;
    size_t first = FETCH_RING_SIZE - t;
    if (first > len) first = len;
    memcpy(s_fetch_ring + t, data, first);
    if (len > first) memcpy(s_fetch_ring, data + first, len - first);
    s_fetch_tail = (t + len) % FETCH_RING_SIZE;
}

static size_t ring_pop(uint8_t *dst, size_t len)
{
    const size_t used = ring_used();
    if (len > used) len = used;
    const size_t h = s_fetch_head;
    size_t first = FETCH_RING_SIZE - h;
    if (first > len) first = len;
    memcpy(dst, s_fetch_ring + h, first);
    if (len > first) memcpy(dst + first, s_fetch_ring, len - first);
    s_fetch_head = (h + len) % FETCH_RING_SIZE;
    return len;
}

static void ring_reset(void)
{
    s_fetch_head = 0;
    s_fetch_tail = 0;
}

// 停止当前播放并等待任务退出。递增代际使任何仍在运行的任务失效。
static void stop_stream_internal(void)
{
    if (s_stream_lock) xSemaphoreTake(s_stream_lock, portMAX_DELAY);
    s_stop_request = true;
    s_stream_epoch++;
    s_fetch_abort = true;
    if (s_stream_lock) xSemaphoreGive(s_stream_lock);

    if (s_stream_task != NULL) {
        // 只短暂等待：任务若卡在 HTTP 读里，代际号已让它失效，它会在读
        // 返回后自行退出。不等它 3s，切程序才不会觉得卡。
        for (int i = 0; i < 20 && s_stream_task != NULL; ++i) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (s_stream_task != NULL) {
            ESP_LOGW(TAG, "流任务仍在退出中（卡在 HTTP 读），稍后自行结束");
        }
    }
    s_streaming = false;
    s_status.state = RADIO_PLAY_IDLE;
    s_station_name[0] = '\0';
    s_station_group[0] = '\0';
    s_status.name = s_station_name;
    s_status.group = s_station_group;
    s_status.sample_rate = 0;
    s_status.channels = 0;
    s_status.bitrate_kbps = 0;
}

// 用户暂停：停掉流并保留“已暂停”状态；恢复时重新拉流。
static void pause_stream_internal(void)
{
    stop_stream_internal();
    s_paused = true;
    s_status.paused = true;
    s_status.state = RADIO_PLAY_IDLE;
}

// ---- HTTP 流式播放任务 ----

static int parse_icy_metaint(esp_http_client_handle_t client)
{
    char *v = NULL;
    if (esp_http_client_get_header(client, "icy-metaint", &v) != ESP_OK || v == NULL) {
        return 0;
    }
    const int n = atoi(v);
    ESP_LOGI(TAG, "icy-metaint=%d", n);
    return n > 0 ? n : 0;
}

// 将解码后的 PCM 全部写入 I2S，写满或放弃本块。
static void write_all_pcm(const int16_t *pcm, size_t samples)
{
    size_t off = 0;
    const size_t total_bytes = samples * sizeof(int16_t);
    int guard = 0;
    while (off < total_bytes) {
        esp_err_t e = bsp_audio_write((const uint8_t *)pcm + off, total_bytes - off);
        if (e == ESP_OK) {
            off = total_bytes;  // bsp_audio_write 阻塞写，成功即全部写入
        } else if (++guard > 50) {
            // 音频未就绪时静默丢弃会表现为"在播放但没声音"。限频打印，
            // 方便现场从日志直接判断是 I2S 写失败还是没有 PCM。
            if (guard == 51) {
                ESP_LOGE(TAG, "I2S 写入持续失败: %s", esp_err_to_name(e));
            }
            break;  // 不中断整条流，仅丢弃本块
        }
    }
}

// 任务参数：代际 + 台号随任务一起传入。旧任务可能在切台之后才真正开始运行
// （24KB 栈的任务创建需要时间），若那时再从共享 s_status 里读台号，就会拿到
// 新台的编号，表现为"切了台却在播上一个台"。
// 任务参数已取消：播放任务常驻，切台只更新 s_req_index 与代际。

// 建立一次 HTTP 流连接。成功返回 client，失败返回 NULL。
static esp_http_client_handle_t stream_connect(uint32_t epoch,
                                               const radio_station_view_t *st)
{
    esp_http_client_config_t cfg = {
        .url = st->url,
        .user_agent = RADIO_UA,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .keep_alive_enable = false,
    };
    for (int attempt = 0; attempt < RECONNECT_MAX && stream_epoch_valid(epoch); ++attempt) {
        // 连接+重试最长可达 3×3s，期间若拿到 404 会长时间不返回；fetch 任务
        // 已订阅看门狗，必须在每次重试前喂一次，否则 5s 后整核 WDT 打印。
        (void)esp_task_wdt_reset();
        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        if (client == NULL) {
            ESP_LOGW(TAG, "http client init failed, retry %d/%d", attempt + 1, RECONNECT_MAX);
            vTaskDelay(pdMS_TO_TICKS(RECONNECT_MS));
            continue;
        }
        const esp_err_t err = esp_http_client_open(client, 0);
        if (err == ESP_OK) {
            // open() 只建立连接并发出请求；必须 fetch_headers() 后状态码和
            // icy-metaint 等响应头才有效。缺这一步会得到 status_code=0。
            const int fetch = esp_http_client_fetch_headers(client);
            if (fetch < 0) {
                ESP_LOGW(TAG, "http fetch headers failed: %s, retry %d/%d",
                         esp_err_to_name((esp_err_t)fetch), attempt + 1, RECONNECT_MAX);
            } else {
                const int status_code = esp_http_client_get_status_code(client);
                if (status_code >= 200 && status_code <= 399) {
                    return client;
                }
                ESP_LOGW(TAG, "http status %d, retry %d/%d", status_code,
                         attempt + 1, RECONNECT_MAX);
            }
        } else {
            ESP_LOGW(TAG, "http open failed: %s, retry %d/%d",
                     esp_err_to_name(err), attempt + 1, RECONNECT_MAX);
        }
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        vTaskDelay(pdMS_TO_TICKS(RECONNECT_MS));
    }
    return NULL;
}

// 独立 fetch 任务：阻塞读 HTTP、剥离 ICY 元数据、把干净的 MP3 字节写入
// 环形缓冲。HTTP 读在这里阻塞不会影响解码任务持续向 I2S 写 PCM。
static void stream_fetch_task(void *arg)
{
    const uint32_t epoch = (uint32_t)(uintptr_t)arg;
    // 取流任务整段生命周期内都由自己喂狗：它按固定节拍轮询，长期占用
    // 单核时 IDLE 排不上队，若仍由 IDLE 喂狗会每 5s 刷屏并拖慢串口。
    const bool wdt_ok = (esp_task_wdt_add(NULL) == ESP_OK);
    // 环形缓冲是否复位由 fetch_start 决定：首播要清空，原地补流必须保留
    // 正在播放的尾巴，否则每次源端分段关闭都会听出一个空隙。
    s_fetch_done = false;
    s_fetch_failed = false;
    s_fetch_bytes = 0;

    esp_http_client_handle_t client = stream_connect(epoch, &s_fetch_station);
    if (client == NULL) {
        if (stream_epoch_valid(epoch)) s_fetch_failed = true;
        s_fetch_done = true;
        s_fetch_task = NULL;
        if (wdt_ok) esp_task_wdt_delete(NULL);
        vTaskDelete(NULL);
        return;
    }
    // 连接阶段沿用 3s（给 DNS/TLS 足够时间），进入流式读取后缩短，
    // 这样切台/切程序最多等一个读周期，不会卡在旧连接里。
    esp_http_client_set_timeout_ms(client, FETCH_READ_TIMEOUT_MS);
    const int meta_int = parse_icy_metaint(client);
    size_t audio_until_meta = meta_int > 0 ? (size_t)meta_int : 0;
    size_t meta_left = 0;
    int64_t idle_since = esp_timer_get_time();
    uint8_t tmp[FETCH_READ_CHUNK];

    while (stream_epoch_valid(epoch) && !s_fetch_abort) {
        // 固定让出：4KB 环只有约 0.5s 余量，需要比大缓冲更勤地补充，
        // 但不能空转；6ms 足以跟上 512B/64ms 的来流节奏。
        vTaskDelay(pdMS_TO_TICKS(6));
        if (wdt_ok) esp_task_wdt_reset();
        const size_t space = ring_space();
        if (space == 0) {
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        size_t want = space < sizeof(tmp) ? space : sizeof(tmp);
        const int read = esp_http_client_read(client, (char *)tmp, want);
        if (read > 0) {
            idle_since = esp_timer_get_time();
            size_t i = 0;
            const size_t len = (size_t)read;
            while (i < len) {
                if (meta_left > 0) {
                    const size_t skip = meta_left < len - i ? meta_left : len - i;
                    meta_left -= skip;
                    i += skip;
                    continue;
                }
                // 下一个字节是 ICY 元数据长度（单位 16 字节）。
                if (meta_int > 0 && audio_until_meta == 0) {
                    meta_left = (size_t)tmp[i++] * 16;
                    audio_until_meta = (size_t)meta_int;
                    continue;
                }
                size_t take = len - i;
                if (meta_int > 0 && take > audio_until_meta) take = audio_until_meta;
                const size_t room = ring_space();
                if (take > room) take = room;
                if (take == 0) break;
                ring_push(tmp + i, take);
                s_fetch_bytes += take;
                i += take;
                if (meta_int > 0) audio_until_meta -= take;
            }
            continue;
        }
        if (read < 0) {
            // -ESP_ERR_HTTP_EAGAIN 只是本次 1.2s 读窗口内没等到数据，
            // 连接仍然有效。直播服务器常以突发方式发送，之前把它当断流
            // 会人为制造每隔十几秒一次的卡顿/重连。
            if (read == -ESP_ERR_HTTP_EAGAIN) {
                vTaskDelay(pdMS_TO_TICKS(2));
                continue;
            }
            ESP_LOGW(TAG, "fetch read error %d after %u bytes",
                     read, (unsigned)s_fetch_bytes);
            break;
        }
        if (esp_http_client_is_complete_data_received(client)) break;
        if (esp_timer_get_time() - idle_since > HTTP_TIMEOUT_MS * 1000LL) break;
        vTaskDelay(pdMS_TO_TICKS(2));
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    s_fetch_done = true;
    s_fetch_task = NULL;
    if (wdt_ok) esp_task_wdt_delete(NULL);
    vTaskDelete(NULL);
}

static esp_err_t fetch_start(uint32_t epoch, uint16_t index, bool reset_ring)
{
    if (!radio_stations_get(index, &s_fetch_station)) return ESP_ERR_NOT_FOUND;

    // 切台/重连前等上一个 fetch 任务退出。它独占自己的 HTTP client，
    // 但环形缓冲是共享的，必须等它彻底停止写入再动索引。
    int64_t wait_start = esp_timer_get_time();
    while (s_fetch_task != NULL && esp_timer_get_time() - wait_start < 2500000) {
        if (s_wdt_active) esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    if (s_fetch_task != NULL) {
        ESP_LOGW(TAG, "上一 fetch 任务仍在退出，稍后重试");
        return ESP_ERR_INVALID_STATE;
    }

    // 原地补流（reset_ring=false）必须保留环里正在消费的字节，否则源端每次
    // 分段关闭都会在听感上留下一个空隙。新旧流拼接交给 find_sync 对齐。
    if (reset_ring) ring_reset();
    s_fetch_done = false;
    s_fetch_failed = false;
    s_fetch_abort = false;
    s_fetch_bytes = 0;
    if (xTaskCreate(stream_fetch_task, "radio_fetch", FETCH_TASK_STACK,
                    (void *)(uintptr_t)epoch, 5, &s_fetch_task) != pdPASS) {
        s_fetch_task = NULL;
        ESP_LOGE(TAG, "create fetch task failed (heap=%u)",
                 (unsigned)esp_get_free_heap_size());
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

// 播放一段流，直到服务器断开/出错/被切台。返回 true 表示确实解出过音频，
// 用于区分"服务器正常换连接"和"根本没连上/没数据"。
static bool stream_play(uint32_t epoch, uint16_t index, radio_mp3_t *dec,
                        uint8_t *win, int16_t *pcm)
{
    size_t win_len = 0;
    int64_t idle_since = esp_timer_get_time();
    // 播放时长要按"本次开声到现在"算；idle_since 每次收到数据都会重置，
    // 拿它当起点会让 played_ms 永远是 0。
    const int64_t play_started_us = idle_since;
    uint32_t frames = 0;
    int64_t stat_at = play_started_us;
    int stall = 0;
    // 源端（蜻蜓）常以 8s 左右的分段关闭连接。播放任务原地补流，不退出、
    // 也不把界面打回"连接中"，听感只是一次短暂补流。
    int reconnects_left = 5;

    // 预缓冲：等 fetch 任务把环形缓冲攒到目标水位再开声。
    while (ring_used() < FETCH_PREBUFFER && !s_fetch_done &&
           stream_epoch_valid(epoch)) {
        if (s_wdt_active) esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    if (!stream_epoch_valid(epoch)) return false;
    if (ring_used() == 0) {
        ESP_LOGW(TAG, "no audio data received (fetch_failed=%d)",
                 (int)s_fetch_failed);
        return false;
    }
    ESP_LOGI(TAG, "prebuffered %u bytes", (unsigned)ring_used());

    // 音频硬件必须与控制台共用同一套 ES8311/I2S。控制台路径由
    // app_audio_start() 调 bsp_audio_init()，但收音机模式从不启动
    // app_audio，因此这里必须自己初始化，否则 set_format/write 都会
    // 因 s_initialized=false 静默返回 INVALID_STATE —— 表现就是"在播放
    // 但没声音"。bsp_audio_init() 幂等，重复调用安全。
    const esp_err_t audio_err = bsp_audio_init();
    if (audio_err != ESP_OK) {
        if (!stream_current(epoch)) return false;
        ESP_LOGE(TAG, "音频初始化失败: %s", esp_err_to_name(audio_err));
        return false;
    }
    // 上一次流结束/暂停时 cleanup 调过 bsp_audio_sleep()，恢复播放前必须唤醒。
    const esp_err_t wake_err = bsp_audio_wake();
    if (wake_err != ESP_OK) {
        if (!stream_current(epoch)) return false;
        ESP_LOGE(TAG, "音频唤醒失败: %s", esp_err_to_name(wake_err));
        return false;
    }
    // 不要先按 44100 猜一个格式再重建：48k 流会在真实格式到达前多开一次
    // codec，重建失败时返回值又被忽略，于是 48k 数据一直跑在 44.1k 时钟上
    // —— 听感就是整体慢放、音调偏低、发闷。等首帧解出真实采样率后一次性
    // 打开；格式之后若变化（拼接流/插播）也在这里重配。
    bool audio_ready = false;
    uint32_t audio_rate = 0;
    uint8_t audio_ch = 0;
    bsp_audio_set_volume(s_volume);
    if (stream_current(epoch)) s_status.state = RADIO_PLAYING;

    while (stream_epoch_valid(epoch)) {
        // 这里不能有固定延时：I2S 阻塞写本身就是节拍器，写满一帧正好是
        // 1152/采样率 秒。旧代码每轮再睡 8ms，等于每 24ms 音频多花 8ms，
        // 供给必然慢于消耗，表现为持续欠载（沙哑）且内容比真实时间短
        //（实测 260s 只放出 224s 音频）。只有取不到数据时才短暂让出。
        if (s_wdt_active) esp_task_wdt_reset();

        // ---- 从环形缓冲填充解码窗口 ----
        // 这里绝不碰 HTTP。fetch 任务在后台阻塞读网络；本任务只做纯内存
        // 拷贝、MP3 解码和 I2S 写入，PCM 供给不再随网络抖动停摆。
        const size_t want = WIN_SIZE - win_len;
        const size_t got = ring_pop(win + win_len, want);
        if (got > 0) {
            win_len += got;
            idle_since = esp_timer_get_time();
        } else if (win_len > 0) {
            // 只有环形缓冲没补上新字节时才让出 1ms，避免空转占满单核。
            vTaskDelay(pdMS_TO_TICKS(1));
        }

        if (win_len == 0) {
            if (s_fetch_done) {
                // 流被源端关闭（蜻蜓每段约 8s）：原地补一条连接，保留环形
                // 缓冲里尚未播完的尾巴。界面状态保持"播放中"，不再跳回
                // "连接中"——这正是现场看到"在放声音却显示连接中"的原因。
                if (reconnects_left-- > 0 &&
                    fetch_start(epoch, index, false) == ESP_OK) {
                    idle_since = esp_timer_get_time();
                    continue;
                }
                break;
            }
            if (esp_timer_get_time() - idle_since > HTTP_TIMEOUT_MS * 1000LL) {
                ESP_LOGW(TAG, "fetch idle timeout");
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }

        // ---- 同步字对齐 ----
        const int off = radio_mp3_find_sync(dec, win, (int)win_len);
        if (off < 0) {
            const size_t keep = win_len > 3 ? 3 : 0;
            const size_t dropped = win_len - keep;
            memmove(win, win + dropped, keep);
            win_len = keep;
            // 只保留可能的同步头残字节；ICY 元数据已由 fetch 任务剥离，
            // 解码窗口里现在全是干净的 MP3 数据。
            continue;
        }
        if (off > 0) {
            memmove(win, win + off, win_len - off);
            win_len -= off;
        }

        // ---- 解码一帧 ----
        int32_t bytes_left = (int32_t)win_len;
        size_t samples = 0;
        if (radio_mp3_decode(dec, win, &bytes_left, pcm, PCM_MAX_SAMPLES, &samples)) {
            stall = 0;
            uint32_t rate = 0, kbps = 0;
            uint8_t ch = 0;
            // info 只在采样率/声道变化时置位，因此这里天然兼顾"首帧开声"
            // 和"流中途换格式（插播/拼接）"两种情况。
            if (radio_mp3_info(dec, &rate, &ch, &kbps) &&
                (!audio_ready || rate != audio_rate || ch != audio_ch)) {
                esp_err_t fe = bsp_audio_set_format(rate, 16, ch);
                if (fe != ESP_OK) {
                    // 半关闭的 codec 状态常导致首次 open 失败，唤醒后再试一次。
                    ESP_LOGW(TAG, "codec 打开 %uHz/%uch 失败(%s)，重试",
                             (unsigned)rate, ch, esp_err_to_name(fe));
                    (void)bsp_audio_wake();
                    fe = bsp_audio_set_format(rate, 16, ch);
                }
                if (fe == ESP_OK) {
                    audio_ready = true;
                    audio_rate = rate;
                    audio_ch = ch;
                    bsp_audio_set_volume(s_volume);
                    ESP_LOGI(TAG, "audio %u Hz %u ch %u kbps", rate, ch, kbps);
                } else {
                    ESP_LOGE(TAG, "codec 打开 %uHz/%uch 持续失败: %s",
                             (unsigned)rate, ch, esp_err_to_name(fe));
                }
                s_status.sample_rate = rate;
                s_status.channels = ch;
                s_status.bitrate_kbps = kbps;
            }
            if (audio_ready) {
                write_all_pcm(pcm, samples);
                ++frames;
                reconnects_left = 5;   // 只要还在出声，补流预算就重置
                s_status.played_ms =
                    (uint32_t)((esp_timer_get_time() - play_started_us) / 1000);
                // 10s 一条健康统计：frames × 一帧时长 应约等于 wall。
                // 明显偏小说明 PCM 供给追不上 I2S（欠载），听感就是沙哑/慢放。
                const int64_t now = esp_timer_get_time();
                if (now - stat_at >= 10000000LL) {
                    stat_at = now;
                    ESP_LOGI(TAG, "stat wall=%ums frames=%u ring=%u heap=%u",
                             (unsigned)((now - play_started_us) / 1000), (unsigned)frames,
                             (unsigned)ring_used(), (unsigned)esp_get_free_heap_size());
                }
            }
        }
        const int consumed = (int)win_len - (int)bytes_left;
        if (consumed > 0) {
            memmove(win, win + consumed, win_len - consumed);
            win_len -= consumed;
        } else if (bytes_left < 0) {
            // 坏帧：丢 1 字节找下一个同步字
            memmove(win, win + 1, win_len - 1);
            win_len--;
        } else if (++stall >= 8 && win_len >= 2048) {
            // 解不出帧又完全不消耗输入（异常码流）：必须丢 1 字节重新找同步，
            // 否则 win 填满后不再从环形缓冲取数据，任务会在同一段数据上空转。
            memmove(win, win + 1, win_len - 1);
            win_len--;
            stall = 0;
        }
    }

    ESP_LOGI(TAG, "stream ended after %u frames", (unsigned)frames);
    return frames > 0;
}

// 播放指定台，直到被新请求/停止取代，或连续 3 次没解出音频。
// 解码器、窗口、PCM 缓冲由常驻任务复用：切台不再创建 24KB 栈的新任务，
// 否则旧任务还卡在 HTTP 读里时堆只剩十几 KB，xTaskCreate 直接失败，
// 界面就显示"播放失败"（旧固件真实的失败原因）。
static void play_station(uint32_t epoch, uint16_t index,
                         radio_mp3_t *dec, uint8_t *win, int16_t *pcm)
{
    radio_station_view_t view;
    if (!radio_stations_get(index, &view)) {
        if (stream_current(epoch)) s_status.state = RADIO_PLAY_ERROR;
        return;
    }
    const radio_station_view_t *st = &view;
    if (stream_current(epoch)) s_status.state = RADIO_PLAY_CONNECTING;
    ESP_LOGI(TAG, "play #%u/%u [%s] %s", index + 1,
             (unsigned)radio_stations_count(), st->group, st->name);

    // 收音机模式下没有 icom_net 任务，必须在这里单独把 Wi-Fi 起来。
    const esp_err_t wifi_err = icom_net_wifi_ensure_connected();
    if (wifi_err != ESP_OK) {
        if (stream_current(epoch)) {
            ESP_LOGE(TAG, "Wi-Fi 连接失败: %s", esp_err_to_name(wifi_err));
            s_status.state = RADIO_PLAY_ERROR;
        }
        return;
    }
    if (!stream_epoch_valid(epoch)) return;

    // 直播流对延迟敏感：Wi-Fi 省电会在 beacon 间隔里停射频，表现为整秒
    // 收不到数据 → fetch headers/read 超时 → 界面"播放失败"，但网络是通的。
    (void)esp_wifi_set_ps(WIFI_PS_NONE);

    // 直播流会被服务器定期断开，或遇到瞬时读错误。过去一次断开就置
    // "播放失败"，用户看到的就是"网络正常但播放失败"。这里改成连续
    // 3 次"没解出任何音频"才判失败；只要放出过声音，断开就重连。
    int fails = 0;
    while (stream_epoch_valid(epoch)) {
        // HTTP 连接、阻塞读和 ICY 剥离全部交给 fetch 任务；本任务只解码。
        const esp_err_t fe = fetch_start(epoch, index, true);
        if (fe != ESP_OK) {
            if (!stream_epoch_valid(epoch)) return;
            if (++fails >= 3) {
                if (stream_current(epoch)) s_status.state = RADIO_PLAY_ERROR;
                ESP_LOGE(TAG, "连续 %d 次拉流启动失败，停止重试", fails);
                return;
            }
            ESP_LOGW(TAG, "拉流启动失败 (%s)，稍后重试 (%d/3)",
                     esp_err_to_name(fe), fails);
            vTaskDelay(pdMS_TO_TICKS(RECONNECT_MS * 4));
            continue;
        }

        const bool played = stream_play(epoch, index, dec, win, pcm);
        // 消费者已停（正常流结束/音频初始化失败/切台）：通知 fetch 任务
        // 立即放弃阻塞读并释放 client，否则重连时会被旧任务挡住。
        s_fetch_abort = true;
        if (!stream_epoch_valid(epoch)) return;
        if (played) {
            fails = 0;
        } else if (++fails >= 3) {
            if (stream_current(epoch)) s_status.state = RADIO_PLAY_ERROR;
            ESP_LOGE(TAG, "连续 %d 次没有解出音频，停止重试", fails);
            return;
        }
        // 只在"这次完全没出过声"时才把界面打回连接中。播过声音的流断开
        // 由播放任务原地补流；这里再设一次会让界面在播放中/连接中之间闪。
        if (!played && stream_current(epoch)) s_status.state = RADIO_PLAY_CONNECTING;
        ESP_LOGW(TAG, "流中断，自动重连 (%d/3)", fails);
        vTaskDelay(pdMS_TO_TICKS(RECONNECT_MS * 2));
    }
}

// 常驻播放任务：只创建一次，切台靠 s_req_index + 代际。
static esp_err_t start_stream(uint16_t index);   // 定义在任务之后

static void stream_task(void *arg)
{
    (void)arg;
    // 先建音频通道，再分配大块缓冲。I2S DMA 需要内部 RAM 的连续块，
    // 若先拿 8KB 环 + 2KB 窗口把堆切碎，bsp_audio_init() 会返回
    // ESP_ERR_NO_MEM，界面表现为"播放失败"（真机日志已复现，重连一次才成功）。
    const esp_err_t pre_err = bsp_audio_init();
    if (pre_err != ESP_OK) {
        ESP_LOGW(TAG, "audio init deferred: %s", esp_err_to_name(pre_err));
    }
    s_wdt_active = (esp_task_wdt_add(NULL) == ESP_OK);
    uint8_t *win = (uint8_t *)heap_caps_malloc(WIN_SIZE, MALLOC_CAP_8BIT);
    int16_t *pcm = (int16_t *)heap_caps_malloc(PCM_MAX_SAMPLES * sizeof(int16_t), MALLOC_CAP_8BIT);
    s_fetch_ring = (uint8_t *)heap_caps_malloc(FETCH_RING_SIZE, MALLOC_CAP_8BIT);
    radio_mp3_t *dec = radio_mp3_create();
    uint32_t my_epoch = 0;
    const bool have_res = (win != NULL && pcm != NULL && s_fetch_ring != NULL && dec != NULL);

    if (!have_res) {
        ESP_LOGE(TAG, "OOM: win=%p pcm=%p ring=%p dec=%p",
                 win, pcm, s_fetch_ring, (void *)dec);
        if (s_mode == RADIO_APP_MODE_RECEIVER) s_status.state = RADIO_PLAY_ERROR;
        goto cleanup;
    }
    ESP_LOGI(TAG, "stream resources ready, heap=%u bytes",
             (unsigned)esp_get_free_heap_size());

restart:
    uint32_t seen_net = s_net_ready_seq;
    for (;;) {
        if (s_stream_lock) xSemaphoreTake(s_stream_lock, portMAX_DELAY);
        const bool stop = s_stop_request;
        const uint32_t epoch = s_stream_epoch;
        const uint16_t index = s_req_index;
        if (s_stream_lock) xSemaphoreGive(s_stream_lock);

        if (stop) break;
        if (epoch != my_epoch) {
            my_epoch = epoch;
            play_station(epoch, index, dec, win, pcm);
        } else {
            // 已播完/失败，等下一次请求。任务常驻，不再反复申请 24KB 栈。
            vTaskDelay(pdMS_TO_TICKS(30));
            if (s_wdt_active) esp_task_wdt_reset();
            // 网络断开时间超过重试预算会落到"播放失败"，之后即使 Wi-Fi
            // 恢复也没有人重新拉流（典型场景：在收音机里开配网热点再关掉）。
            // 拿到新 IP 时自动重播当前台。
            if (s_net_ready_seq != seen_net) {
                seen_net = s_net_ready_seq;
                if (s_mode == RADIO_APP_MODE_RECEIVER &&
                    s_status.state == RADIO_PLAY_ERROR) {
                    ESP_LOGI(TAG, "网络已恢复，重新拉起当前电台");
                    (void)start_stream(s_station);
                }
            }
        }
    }

cleanup:
    // 退出前再确认一次：如果"停止"和"重新进入收音机"几乎同时发生，
    // 新请求可能刚好落在这里，此时不能销毁资源，直接继续播。
    if (s_stream_lock) xSemaphoreTake(s_stream_lock, portMAX_DELAY);
    if (s_stream_task == xTaskGetCurrentTaskHandle()) {
        if (!s_stop_request && have_res && s_mode == RADIO_APP_MODE_RECEIVER &&
            s_stream_epoch != my_epoch) {
            if (s_stream_lock) xSemaphoreGive(s_stream_lock);
            goto restart;
        }
        s_stream_task = NULL;
        s_streaming = false;
    }
    if (s_stream_lock) xSemaphoreGive(s_stream_lock);

    // 切回控制台时不能在退出路径上把 codec 再睡下去：切模式只等最多 1s，
    // 旧任务常在控制台已经 app_audio_start() 之后才走到这里，一睡就把刚
    // 恢复的接收音频掐掉（现场表现：切回控制台后没有接收声音）。
    // 只有仍在收音机模式（暂停/失败退出）才需要休眠。
    if (s_mode == RADIO_APP_MODE_RECEIVER) bsp_audio_sleep();

    // fetch 任务可能在 HTTP 读里还没退出；等它走完再释放环形缓冲，
    // 否则它醒来后写向已释放内存。读超时已缩到 1.2s，这里留 2.5s 余量。
    int64_t fetch_wait = esp_timer_get_time();
    while (s_fetch_task != NULL && esp_timer_get_time() - fetch_wait < 2500000) {
        if (s_wdt_active) esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    if (s_fetch_task != NULL) {
        ESP_LOGW(TAG, "fetch task still active, skip ring free to avoid use-after-free");
    } else {
        heap_caps_free(s_fetch_ring);
        s_fetch_ring = NULL;
    }
    if (dec) radio_mp3_destroy(dec);
    if (win) heap_caps_free(win);
    if (pcm) heap_caps_free(pcm);
    if (s_wdt_active) {
        esp_task_wdt_delete(NULL);
        s_wdt_active = false;
    }
    vTaskDelete(NULL);
}

static esp_err_t stream_task_spawn(void)
{
    if (xTaskCreate(stream_task, "radio_stream", STREAM_TASK_STACK,
                    NULL, 5, &s_stream_task) != pdPASS) {
        s_stream_task = NULL;
        ESP_LOGE(TAG, "create stream task failed (heap=%u)",
                 (unsigned)esp_get_free_heap_size());
        if (s_mode == RADIO_APP_MODE_RECEIVER) s_status.state = RADIO_PLAY_ERROR;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static esp_err_t start_stream(uint16_t index)
{
    if (s_mode != RADIO_APP_MODE_RECEIVER) return ESP_ERR_INVALID_STATE;
    if (index >= radio_stations_count()) return ESP_ERR_INVALID_ARG;

    set_station_meta(index);
    s_status.played_ms = 0;
    s_status.paused = false;
    s_paused = false;

    bool spawn = false;
    if (s_stream_lock) xSemaphoreTake(s_stream_lock, portMAX_DELAY);
    s_req_index = index;
    s_stream_epoch++;      // 旧台（若还在读）看到代际变化就会放弃
    s_fetch_abort = true;  // 同时中止旧 fetch 任务，避免它继续占 HTTP client
    s_stop_request = false;
    spawn = (s_stream_task == NULL);
    s_streaming = true;
    if (s_stream_lock) xSemaphoreGive(s_stream_lock);

    if (spawn) return stream_task_spawn();
    return ESP_OK;
}

// ---- 公共 API ----

esp_err_t radio_app_init(void)
{
    radio_stations_init();
    load_config();
    if (s_stream_lock == NULL) s_stream_lock = xSemaphoreCreateMutex();
    return ESP_OK;
}

radio_app_mode_t radio_app_get_mode(void) { return s_mode; }
bool radio_app_is_receiver(void) { return s_mode == RADIO_APP_MODE_RECEIVER; }

// 严格互斥：切换到某模式时，完整停止另一个模式的全部运行任务。
// 控制台程序 = icom_net 任务 + app_audio 任务；收音机程序 = radio_stream 任务。
esp_err_t radio_app_set_mode(radio_app_mode_t mode)
{
    if (mode > RADIO_APP_MODE_RECEIVER) return ESP_ERR_INVALID_ARG;
    if (mode == s_mode) return ESP_OK;

    if (mode == RADIO_APP_MODE_RECEIVER) {
        // 停掉控制台的两个任务，释放 I2S/网络给收音机独占。
        icom_net_stop();
        app_audio_stop();
        s_mode = mode;
        save_field_u8(NVS_KEY_MODE, (uint8_t)s_mode);
        ESP_LOGI(TAG, "切换 -> 收音机（控制台已停止）");
        start_stream(s_station);
    } else {
        // 停掉收音机流任务，再拉起控制台的音频与网络任务。
        stop_stream_internal();
        s_paused = false;
        s_status.paused = false;
        s_mode = mode;
        save_field_u8(NVS_KEY_MODE, (uint8_t)s_mode);
        // 回到控制台：恢复 Wi-Fi 省电，降低待机功耗。
        (void)esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
        // 收音机流任务退出时会 bsp_audio_sleep()，先唤醒再启动控制台音频，
        // 否则 codec 仍在低功耗，app_audio 的写全会失败。
        bsp_audio_wake();
        app_config_t cfg;
        app_config_get(&cfg);
        const esp_err_t ae = app_audio_start(cfg.volume);
        if (ae != ESP_OK) ESP_LOGE(TAG, "控制台音频启动失败: %s", esp_err_to_name(ae));
        const esp_err_t ne = icom_net_start();
        if (ne != ESP_OK) ESP_LOGE(TAG, "控制台网络启动失败: %s", esp_err_to_name(ne));
        ESP_LOGI(TAG, "切换 -> 控制台（收音机已停止）");
    }
    return ESP_OK;
}

esp_err_t radio_app_start_initial(uint8_t volume_percent)
{
    if (s_mode == RADIO_APP_MODE_RECEIVER) {
        // 只运行收音机：不启动控制台的音频与网络任务。
        app_audio_stop();
        ESP_LOGI(TAG, "启动: 收音机模式（控制台任务未启动）");
        start_stream(s_station);
    } else {
        // 只运行控制台：确保收音机流任务未运行。
        stop_stream_internal();
        s_paused = false;
        s_status.paused = false;
        bsp_audio_wake();
        const esp_err_t ae = app_audio_start(volume_percent);
        if (ae != ESP_OK) ESP_LOGE(TAG, "控制台音频启动失败: %s", esp_err_to_name(ae));
        const esp_err_t ne = icom_net_start();
        if (ne != ESP_OK) ESP_LOGE(TAG, "控制台网络启动失败: %s", esp_err_to_name(ne));
        ESP_LOGI(TAG, "启动: 控制台模式（收音机任务未启动）");
    }
    return ESP_OK;
}

esp_err_t radio_app_play(uint16_t index) { return start_stream(index); }

uint16_t radio_app_get_station(void) { return s_station; }

void radio_app_get_station_label(uint16_t index, char *out, size_t len)
{
    radio_station_view_t view;
    if (out == NULL || len == 0) return;
    if (!radio_stations_get(index, &view)) {
        snprintf(out, len, "-- / --");
        return;
    }
    snprintf(out, len, "%u/%u %s", (unsigned)(index + 1),
             (unsigned)radio_stations_count(), view.name);
}

esp_err_t radio_app_select_station(uint16_t index)
{
    if (index >= radio_stations_count()) return ESP_ERR_INVALID_ARG;
    set_station_meta(index);
    // 播放中换台才重启流；空闲/暂停只改选择，等 OK 短按再播放。
    if (s_mode == RADIO_APP_MODE_RECEIVER && s_streaming) {
        return start_stream(index);
    }
    return ESP_OK;
}

esp_err_t radio_app_play_next(int delta)
{
    if (s_mode != RADIO_APP_MODE_RECEIVER) return ESP_ERR_INVALID_STATE;
    const int n = (int)radio_stations_count();
    int next = ((int)s_station + delta) % n;
    if (next < 0) next += n;
    return start_stream((uint16_t)next);
}

esp_err_t radio_app_toggle_play_pause(void)
{
    if (s_mode != RADIO_APP_MODE_RECEIVER) return ESP_ERR_INVALID_STATE;
    if (s_paused || s_status.state == RADIO_PLAY_IDLE ||
        s_status.state == RADIO_PLAY_ERROR) {
        return start_stream(s_station);
    }
    pause_stream_internal();
    return ESP_OK;
}

esp_err_t radio_app_stop(void)
{
    if (s_mode != RADIO_APP_MODE_RECEIVER) return ESP_ERR_INVALID_STATE;
    stop_stream_internal();
    s_paused = false;
    s_status.paused = false;
    return ESP_OK;
}

esp_err_t radio_app_set_volume(uint8_t percent)
{
    if (percent > 100) percent = 100;
    s_volume = percent;
    save_field_u8(NVS_KEY_VOLUME, s_volume);
    // Web volume slider must be the same setting the panel uses in both modes.
    (void)app_config_save_volume(s_volume);
    if (s_mode == RADIO_APP_MODE_RECEIVER) {
        bsp_audio_set_volume(s_volume);
    } else {
        app_audio_set_volume(s_volume);
    }
    return ESP_OK;
}

uint8_t radio_app_get_volume(void) { return s_volume; }

void radio_app_get_status(radio_status_t *out)
{
    if (out) *out = s_status;
}

void radio_app_notify_network_ready(void)
{
    // 可能在 Wi-Fi 事件任务里调用：只递增计数，具体重播交给播放任务。
    s_net_ready_seq++;
}

uint16_t radio_app_station_count(void) { return radio_stations_count(); }

// Called after a web edit: rebuild the current selection by stable key.
void radio_app_on_stations_changed(void)
{
    uint16_t idx = 0;
    if (!radio_stations_find_key(s_station_key, &idx)) {
        idx = 0;
    }
    if (idx >= radio_stations_count()) idx = 0;
    s_station = idx;
    set_station_meta(idx);
    if (s_mode == RADIO_APP_MODE_RECEIVER && s_streaming) {
        (void)start_stream(idx);
    }
}
