// icom_net.c - Wi-Fi station and IC-7100 CI-V control over TCP serial
// passthrough (e.g. 192.168.1.100:4001). The radio is reached by sending raw
// CI-V frames FE FE <addr> E0 <cmd> FD; replies are FE FE E0 <addr> ... FD.
//
// This transport carries CI-V control/meters/PTT only. It does not carry
// audio; the audio task and buffers remain as a placeholder for a future
// audio gateway (RS-BA1 / dedicated stream).
#include "icom_net.h"

#include "app_audio.h"
#include "app_config.h"
#include "app_provision.h"
#include "app_ui.h"
#include "radio_app.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include <errno.h>
#include <string.h>
#include <sys/select.h>

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT BIT1
#define NET_CMD_QUEUE_DEPTH 16
#define CONNECT_RETRY_MS 5000
// A silent CI-V link is not necessarily a dead TCP connection: in memory mode
// the rig may not answer every VFO-style query. Only use silence to drop PTT
// (safety); a real disconnect is detected by recv()==0 in pump_civ_rx().
#define CIV_SILENT_PTT_MS 8000
// Icom CI-V at 19200 8N1 needs ~4 ms to shift an 8-byte frame. 35 ms was
// overly conservative and made PTT feel sluggish; 12 ms keeps the rig happy
// while letting a press reach the transmitter within one command slot.
#define CIV_MIN_INTERVAL_US 12000
#define RX_BUF_MAX 512
#define POLL_IDLE_MS 400
#define POLL_PTT_MS 150
// Frequency gets its own fast cadence. It used to ride the 7-item sweep, so a
// knob turn on the rig reached the screen only every ~420 ms. 200 ms keeps the
// display in step without crowding the CI-V bus.
#define FREQ_POLL_MS 200
// After we push a frequency/channel to the rig, ignore polled frequencies for
// this long so a late reply carrying the previous value cannot snap the display
// back while the rig is still applying the new one.
#define FREQ_QUIET_MS 500
// S-meter is refreshed on its own fast cadence so signal movement feels live.
#define METER_POLL_MS 80

typedef enum {
    NET_CMD_CONNECT = 1,
    NET_CMD_RECONNECT,
    NET_CMD_PTT_ON,
    NET_CMD_PTT_OFF,
    NET_CMD_SET_FREQ,
    NET_CMD_SET_MODE,
    NET_CMD_SET_NR,
    NET_CMD_SET_POWER,
    NET_CMD_RECALL,
    NET_CMD_TUNE,
    NET_CMD_POLL,
    NET_CMD_START_PROVISION,
    NET_CMD_SET_VM_MODE,    // u8: 0=VFO(frequency) mode, 1=memory mode
    NET_CMD_SET_MEM_CH,     // u8: memory channel number (1-99)
    NET_CMD_SET_MEM_BANK,   // u8: memory bank 1=A .. 5=E
    NET_CMD_MEM_WRITE,      // store displayed VFO into current memory channel
} net_cmd_kind_t;

typedef struct {
    net_cmd_kind_t kind;
    uint32_t u32;
    int32_t i32;
    uint8_t u8;
    char ch;
} net_cmd_t;

static const char *TAG = "icom_net";

static EventGroupHandle_t s_wifi_events;
static esp_netif_t *s_sta_netif;
static QueueHandle_t s_cmd_queue;
static TaskHandle_t s_task;
static bool s_running;
static bool s_wifi_initialised;
static bool s_connected;
// 事件处理器实例：切换模式时 icom_net 会 stop/start 多次，
// 必须成对注册/注销，否则处理器重复触发导致 Wi-Fi 事件被处理多次。
static esp_event_handler_instance_t s_wifi_handler;
static esp_event_handler_instance_t s_ip_handler;
static bool s_handlers_registered;
// PTT is latency-critical: the button callback sets this atomic request and
// the network task services it before polling, so a press is never stuck
// behind a batch of 5-6 meter-poll CI-V frames in the queue.
static volatile uint8_t s_ptt_request;   // 0=none, 1=on, 2=off
// The middle key is the only PTT source. Its held state wins over delayed CI-V
// status replies, so a stale "RX" answer cannot visually cut the transmit.
static volatile bool s_ptt_local_held;
static bool s_mem_mode;                  // false=VFO(freq) mode, true=memory mode
static uint8_t s_mem_bank = 1;           // 1=A .. 5=E, tracks the selected memory bank
static uint8_t s_mem_ch = 1;             // 1..99, tracks the selected memory channel
// 记忆频道切换的"请求目标"时间戳。IC-7100 没有"读当前记忆组/频道"的 CI-V
// 命令，一旦某一帧被串口服务器丢掉，电台就会停在别的组/频道，而本机却以为
// 切成功。因此每次切换都完整重放 08 → 08 A0 组 → 08 00 频道。
static int64_t s_reread_valid_after_us;
#define MEM_REREAD_VALID_US 40000
// After a memory channel/bank change the rig needs time to switch and the TCP
// serial server may batch frames (~200 ms). Re-read 0x03 on a short interval
// until one reply arrives so the big frequency readout tracks the channel.
static icom_freq_reread_t s_freq_reread;
// Pause automatic reconnect retries (user pressed "cancel reconnect" on the
// web page). An explicit reconnect or a config save clears this flag.
static volatile bool s_retry_paused;
// net_task 代际：切程序会 stop() 再 start()。旧任务可能还卡在一次 15s 的
// Wi-Fi 等待里，所以不能删它正在用的命令队列（vQueueDelete 后仍在
// xQueueReceive 上等待 = use-after-free，直接 panic）。改为：队列只创建一次
// 长期复用，旧任务按代际自行退出。
static volatile uint32_t s_net_epoch;
// UI 期望的 V/M 状态：-1=无请求，0=频率模式(V)，1=记忆模式(M)。
// 命令队列满时 enqueue 会失败，若只靠队列，UI 已切到 M 而电台还停在 V，
// 之后所有 08 00 XX 都会被电台静默忽略（频率不再跟着频道走）。保留期望值
// 由 net_task 反复对齐，命令丢了也能自愈。
static volatile int8_t s_vm_target = -1;
// 记忆模式进入序列：08（切记忆模式）→ 08 A0 bank → 08 00 ch。
// IC-7100 在切换记忆模式的瞬间不接收紧随其后的帧，背靠背连发（12ms 间隔）
// 会让"按 OK 切 M 模式"偶发不生效。分步定时发送，未确认时整组重发。
#define MEM_SYNC_MODE_SETTLE_US 120000
#define MEM_SYNC_BANK_SETTLE_US  60000
#define MEM_SYNC_CH_SETTLE_US    60000
typedef struct {
    uint8_t step;      // 0=idle 1=mode 2=bank 3=channel 4=reread
    int64_t due_us;
    uint8_t bank;      // 本次序列的目标组/频道：中途再切也不会混用
    uint8_t ch;
} mem_sync_t;
static mem_sync_t s_mem_sync;

// 配网开关在独立任务里执行：httpd handler 里同步 httpd_stop() 会自锁，
// 而且收音机模式没有 net_task 消费命令队列，enqueue 会被静默丢弃。
static volatile uint8_t s_prov_request;   // 0=none, 1=start hotspot, 2=stop hotspot
static TaskHandle_t s_prov_task;

// Wi-Fi 断开后的主动重连。ESP32-C3 在 AP 休眠/重启、弱信号时会抛
// STA_DISCONNECTED；过去只有控制台模式的 net_task 每 5s 投一次 CONNECT，
// 收音机模式没有 net_task，掉线后就再也拉不到流（界面停在"播放失败"）。
// 重连放在独立 worker：事件回调里不能阻塞，且要与配网开关热点互斥。
#define WIFI_RECONNECT_MAX_MS  30000   // 退避上限：30s，避免长期掉线刷屏
static TaskHandle_t s_wifi_reconnect_task;
static int64_t s_wifi_disconnected_us;
static uint32_t s_wifi_reconnect_backoff_ms = 1000;


static int s_civ_fd = -1;
static uint8_t s_civ_addr = ICOM_CIV_ADDR_7100;
static uint8_t s_rx_buf[RX_BUF_MAX];
static size_t s_rx_len;

static app_status_t s_status;
static int64_t s_ptt_start_us;
static int64_t s_last_rx_us;
static int64_t s_last_civ_send_us;
static int64_t s_last_poll_us;
static int64_t s_last_meter_us;
static int64_t s_last_retry_us;
static int64_t s_last_freq_poll_us;
static int64_t s_freq_quiet_until_us;
// Memory-channel switch tracking. A 0x03 reply that still carries the
// pre-switch frequency means the rig has not applied 08 00 XX yet; accepting it
// would leave the readout showing a channel the rig is not on.
static uint32_t s_reread_prev_freq;
static bool s_reread_expect_change;
static uint8_t s_reread_resends;
// 最近一次把"模式/记忆组/记忆频道"推给电台的时刻。切换瞬间电台可能还会
// 回一帧旧频率；用"值相同 + 距切换不足 1.5s"判定为旧值。窗口必须覆盖电台
// 最慢的切换耗时（08 + 组 + 频道分步下发约 0.3s，电台内部切换可能更久）；
// 新频道频率确实与旧值相同时，晚一点认也不影响显示。
#define MEM_SWITCH_STALE_US 1500000
static int64_t s_mem_switch_us;
// CI-V PTT is latched by the rig, but a lost command (or a front-panel change)
// can still end a transmission. Re-assert while the middle key is held.
#define PTT_REASSERT_MS 500
static int64_t s_last_ptt_reassert_us;

static void publish_status(void)
{
    app_ui_set_status(&s_status);
}

static void set_link(app_link_t link, const char *message)
{
    s_status.link = link;
    if (message != NULL) {
        snprintf(s_status.status, sizeof(s_status.status), "%s", message);
    }
    publish_status();
}

// Radio link and Wi-Fi network are independent: a Wi-Fi failure must not
// report "radio error" and vice versa. Keep their statuses separate.
static void set_net(app_net_t net, const char *message)
{
    s_status.net = net;
    if (message != NULL) {
        snprintf(s_status.status, sizeof(s_status.status), "%s", message);
    }
    publish_status();
}

// 真实 STA 连接判定：配网 esp_wifi_stop() 会触发 STA_DISCONNECTED，
// 但 WIFI_CONNECTED_BIT 可能残留为置位。只用事件位判断会误判"已连接"，
// 导致 wifi_sta_connect() 短路跳过真正的重连（关热点后不连 WiFi/电台、
// 收音机拉流卡死）。必须用 AP 关联信息二次确认。
static bool wifi_sta_is_connected(void)
{
    if (s_wifi_events == NULL) return false;
    if (!(xEventGroupGetBits(s_wifi_events) & WIFI_CONNECTED_BIT)) return false;
    wifi_ap_record_t ap = {0};
    return esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
}

// Wi-Fi 长期连接，跨程序切换不重启。网络状态必须从 WiFi 的真实连接状态
// 同步，而不是沿用被 memset 清零的值或被配网流程改写过的旧值。
static void sync_net_from_wifi(void)
{
    if (app_provision_active()) {
        s_status.net = APP_NET_PROVISIONING;
    } else if (wifi_sta_is_connected()) {
        s_status.net = APP_NET_CONNECTED;
    } else {
        s_status.net = APP_NET_IDLE;
    }
}

static void enqueue_cmd(net_cmd_kind_t kind, uint32_t u32, int32_t i32,
                        uint8_t u8, char ch)
{
    if (s_cmd_queue == NULL) return;
    const net_cmd_t cmd = {
        .kind = kind, .u32 = u32, .i32 = i32, .u8 = u8, .ch = ch,
    };
    // Never silently drop UI commands. The queue used to be written with
    // zero timeout, so a V/M mode-change command could be lost while the UI
    // had already flipped its own flag. That left the UI in memory mode while
    // the radio stayed in VFO mode, where 08 00 XX is ignored and the
    // frequency never changes. Wait briefly instead of dropping.
    if (xQueueSend(s_cmd_queue, &cmd, pdMS_TO_TICKS(20)) != pdTRUE) {
        ESP_LOGW(TAG, "cmd queue full, dropped kind=%d", (int)kind);
    }
}

static void wifi_reconnect_task(void *arg);

static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        // 必须清掉 CONNECTED_BIT：配网 esp_wifi_stop()/模式切换会触发这个
        // 事件，若只置 FAIL 而保留 CONNECTED，wifi_sta_connect() 会误判为
        // 已连接而短路，关热点后再也连不回记忆 WiFi（表现为卡在假连接）。
        if (s_wifi_events != NULL) {
            xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT);
            xEventGroupSetBits(s_wifi_events, WIFI_FAIL_BIT);
        }
        s_status.ip[0] = '\0';
        // 配网热点开启时会主动停掉/切换 Wi-Fi，这个断开是预期的，
        // 不能再把 UI 的"网络配网"状态覆盖成"网络异常"，也不能抢连。
        if (app_provision_active()) return;
        // Wi-Fi loss is a network event; leave the radio link state untouched.
        s_status.net = APP_NET_ERROR;
        publish_status();
        // 主动重连：收音机模式没有 net_task，控制台的 5s 轮询也只在
        // net_task 里跑。掉线后由这里拉起退避重连worker，两个程序都受益。
        // wifi_sta_connect() 内部还会等 15s 拿 IP，不能在该回调里直接调。
        if (!s_retry_paused && app_config_wifi_ready() && s_wifi_initialised &&
            s_wifi_reconnect_task == NULL) {
            const wifi_event_sta_disconnected_t *ev =
                (const wifi_event_sta_disconnected_t *)data;
            ESP_LOGW(TAG, "Wi-Fi 断开(reason=%d)，%ums 后重连",
                     ev != NULL ? (int)ev->reason : -1,
                     (unsigned)s_wifi_reconnect_backoff_ms);
            s_wifi_disconnected_us = esp_timer_get_time();
            if (xTaskCreate(wifi_reconnect_task, "wifi_reconn", 3072, NULL, 5,
                            &s_wifi_reconnect_task) != pdPASS) {
                s_wifi_reconnect_task = NULL;
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)data;
        esp_ip4addr_ntoa(&event->ip_info.ip, s_status.ip, sizeof(s_status.ip));
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
        // 配网热点用 APSTA，STA 侧也会拿到 IP；此时网络状态应保持"配网中"，
        // 不能被 GOT_IP 覆盖成"已连接"（与 DISCONNECTED 分支的保护对称）。
        if (app_provision_active()) {
            s_status.net = APP_NET_PROVISIONING;
        } else {
            s_status.net = APP_NET_CONNECTED;
        }
        publish_status();
        // 连接成功即按当前程序设置省电策略，而不是等 play_station()：
        // 开机直接进收音机、或掉线重连后，直播流都必须在拿 IP 的这一刻
        // 就关掉 modem sleep，否则 307ms 监听间隔会造成周期性卡顿。
        // 控制台模式恢复 MIN_MODEM 省电。
        (void)esp_wifi_set_ps(radio_app_is_receiver() ? WIFI_PS_NONE
                                                      : WIFI_PS_MIN_MODEM);
        // 连上了：清零退避，下次断开从 1s 重新开始。
        s_wifi_reconnect_backoff_ms = 1000;
        // 收音机模式不跑 net_task，断网落到"播放失败"后没人重拉流；
        // 由播放任务在拿到新 IP 时自动重播当前台。
        radio_app_notify_network_ready();
    }
}

static esp_err_t wifi_sta_connect(void)
{
    app_config_t cfg;
    app_config_get(&cfg);

    // Already associated: avoid a redundant esp_wifi_connect() on every
    // radio-link retry. Use the REAL AP association, not the cached bit —
    // the bit can survive a provisioning esp_wifi_stop() and cause a false
    // "connected" that skips the reconnect entirely.
    if (wifi_sta_is_connected()) {
        return ESP_OK;
    }
    set_net(APP_NET_CONNECTING, "连接 Wi-Fi 中");

    xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
    wifi_config_t sta_cfg = {0};
    snprintf((char *)sta_cfg.sta.ssid, sizeof(sta_cfg.sta.ssid), "%s", cfg.wifi_ssid);
    snprintf((char *)sta_cfg.sta.password, sizeof(sta_cfg.sta.password), "%s", cfg.wifi_pass);
    sta_cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    // ESP32-C3 省电时按 listen_interval 间隔唤醒收 beacon，IDF 规定该值
    // 写 0 也按 3 个 beacon（本现场 307ms）处理。直播流下我们已设
    // WIFI_PS_NONE，监听间隔不再生效；这里仍显式置 0，避免任何回退到
    // MIN/MAX_MODEM 的路径继承了隐性 3-beacon 延迟。
    sta_cfg.sta.listen_interval = 0;

    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) return err;
    err = esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
    if (err != ESP_OK) return err;
    err = esp_wifi_start();
    if (err != ESP_OK && err != ESP_ERR_WIFI_CONN) return err;
    err = esp_wifi_connect();
    if (err != ESP_OK && err != ESP_ERR_WIFI_CONN) return err;

    const EventBits_t bits = xEventGroupWaitBits(
        s_wifi_events, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE,
        pdMS_TO_TICKS(15000));
    if (bits & WIFI_CONNECTED_BIT) return ESP_OK;
    return ESP_ERR_TIMEOUT;
}

// Wi-Fi 断开后的退避重连 worker。事件回调里不能做阻塞连接（内部要等
// 最多 15s 拿 IP），所以放到独立任务；指数退避到 30s 上限，连上即退出。
// 配网热点开启、用户取消重连、或已经真连上时直接放弃，不抢连。
static void wifi_reconnect_task(void *arg)
{
    (void)arg;
    const uint32_t delay_ms = s_wifi_reconnect_backoff_ms;
    vTaskDelay(pdMS_TO_TICKS(delay_ms));

    // 等待期间可能已经由控制台 net_task 或配网流程连上/接管。
    if (app_provision_active() || s_retry_paused) {
        ESP_LOGI(TAG, "重连取消（配网中或用户暂停）");
        s_wifi_reconnect_task = NULL;
        vTaskDelete(NULL);
        return;
    }
    if (wifi_sta_is_connected()) {
        ESP_LOGI(TAG, "Wi-Fi 已由其它路径恢复，重连 worker 退出");
        s_wifi_reconnect_backoff_ms = 1000;
        s_wifi_reconnect_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "执行 Wi-Fi 重连（退避 %ums）", (unsigned)delay_ms);
    const esp_err_t err = wifi_sta_connect();
    if (err == ESP_OK) {
        s_wifi_reconnect_backoff_ms = 1000;
    } else {
        // 下次退避翻倍，封顶 30s。GOT_IP 成功也会清零，两条路径一致。
        s_wifi_reconnect_backoff_ms = s_wifi_reconnect_backoff_ms < WIFI_RECONNECT_MAX_MS
            ? s_wifi_reconnect_backoff_ms * 2 : WIFI_RECONNECT_MAX_MS;
        ESP_LOGW(TAG, "Wi-Fi 重连失败(%s)，下次退避 %ums",
                 esp_err_to_name(err), (unsigned)s_wifi_reconnect_backoff_ms);
    }
    s_wifi_reconnect_task = NULL;
    vTaskDelete(NULL);
}

static void close_socket(void)
{
    if (s_civ_fd >= 0) {
        lwip_close(s_civ_fd);
        s_civ_fd = -1;
    }
    s_rx_len = 0;
    icom_freq_reread_stop(&s_freq_reread);
    s_mem_sync.step = 0;
    s_reread_valid_after_us = 0;
    s_reread_expect_change = false;
}

// Send a raw CI-V command (without FE FE / FD delimiters).
static void civ_send_raw(const uint8_t *cmd, size_t len)
{
    if (s_civ_fd < 0 || cmd == NULL || len == 0) return;
    const int64_t now = esp_timer_get_time();
    const int64_t wait = CIV_MIN_INTERVAL_US - (now - s_last_civ_send_us);
    if (wait > 0) vTaskDelay(pdMS_TO_TICKS((wait + 999) / 1000));

    uint8_t frame[32];
    const size_t n = icom_civ_build(frame, sizeof(frame), s_civ_addr, cmd, len);
    if (n == 0) return;
    s_last_civ_send_us = esp_timer_get_time();
    const int sent = send(s_civ_fd, frame, n, 0);
    if (sent != (int)n) {
        ESP_LOGW(TAG, "CI-V 发送失败: %d/%d errno=%d", sent, (int)n, errno);
    }
}

// 启动记忆模式进入序列：切模式 → 记忆组 → 记忆频道 → 0x03 回读。
// CI-V 只能写这几项（08 / 08 A0 <bank> / 08 00 <ch>），电台从不回报当前
// 选择，所以必须由本机把它驱动到记录的状态。分步发送是因为 IC-7100 在
// 切换记忆模式的瞬间会忽略紧随其后的帧。
static void mem_sync_start(void)
{
    // 序列自己会在最后一步重新开一次回读，先把可能在跑的旧回读停掉，
    // 免得 0x03 夹在 08/bank/ch 中间。
    icom_freq_reread_stop(&s_freq_reread);
    // 锁定本次目标。序列执行期间用户可能又切了组/频道，这里用快照，
    // 否则会把 A 组的频道号配到 B 组上。
    s_mem_sync.bank = s_mem_bank;
    s_mem_sync.ch = s_mem_ch;
    s_mem_sync.step = 1;
    s_mem_sync.due_us = esp_timer_get_time();
    // 0x03 在这之前到达的都是上一轮请求的迟到应答，一律不认。
    s_reread_valid_after_us = 0;
}

// 由 net_task 每轮推进。最后一步启动回读，让频率显示跟着频道走。
static void mem_sync_service(int64_t now)
{
    if (s_mem_sync.step == 0 || !s_connected || now < s_mem_sync.due_us) return;
    switch (s_mem_sync.step) {
        case 1: {
            uint8_t c[1];
            const size_t n = icom_civ_select_mem_mode(c);
            if (n > 0) civ_send_raw(c, n);
            s_mem_sync.step = 2;
            s_mem_sync.due_us = now + MEM_SYNC_MODE_SETTLE_US;
            break;
        }
        case 2: {
            uint8_t c[3];
            const size_t n = icom_civ_select_mem_bank(c, s_mem_sync.bank);
            if (n > 0) civ_send_raw(c, n);
            s_mem_switch_us = now;
            s_mem_sync.step = 3;
            s_mem_sync.due_us = now + MEM_SYNC_BANK_SETTLE_US;
            break;
        }
        case 3: {
            uint8_t c[3];
            const size_t n = icom_civ_select_mem_ch(c, s_mem_sync.ch);
            if (n > 0) civ_send_raw(c, n);
            s_mem_switch_us = now;
            s_mem_sync.step = 4;
            s_mem_sync.due_us = now + MEM_SYNC_CH_SETTLE_US;
            break;
        }
        default: {
            s_mem_sync.step = 0;
            // 记住切换前的频率：0x03 若仍回旧值，说明电台还没切过去。
            s_reread_prev_freq = s_status.freq_hz;
            s_reread_expect_change = true;
            s_reread_resends = 2;
            s_reread_valid_after_us = now + MEM_REREAD_VALID_US;
            icom_freq_reread_start(&s_freq_reread, now);
            ESP_LOGI(TAG, "记忆序列完成: bank=%u ch=%u",
                     (unsigned)s_mem_sync.bank, (unsigned)s_mem_sync.ch);
            break;
        }
    }
}

// Per OrbitLink README.md / radio.py: IC-7100 uses VFO A=RX, VFO B=TX,
// selected with "07 00/01". Frequency is "05 <5 BCD bytes, low first>" and
// mode is "06 <mode>" with a single mode byte (an extra filter byte is
// invalid on this rig). Select the VFO first, then write frequency/mode.
static void select_vfo(bool vfo_b)
{
    uint8_t cmd[2];
    const size_t n = icom_civ_select_vfo(cmd, vfo_b);
    civ_send_raw(cmd, n);
}

static void set_freq_on_vfo(uint32_t hz)
{
    uint8_t cmd[6];
    const size_t n = icom_civ_set_freq(cmd, hz);
    civ_send_raw(cmd, n);
}

static void set_mode_on_vfo(uint8_t mode)
{
    uint8_t cmd[2];
    const size_t n = icom_civ_set_mode(cmd, mode);
    civ_send_raw(cmd, n);
}

static void set_freq_vfo(uint32_t hz, uint8_t vfo)
{
    select_vfo(vfo == 0x01);
    set_freq_on_vfo(hz);
}

static void set_mode_vfo(uint8_t mode, uint8_t vfo)
{
    select_vfo(vfo == 0x01);
    set_mode_on_vfo(mode);
}

static void apply_config_to_radio(void)
{
    app_config_t cfg;
    app_config_get(&cfg);
    s_civ_addr = cfg.civ_addr ? cfg.civ_addr : ICOM_CIV_ADDR_7100;
    // IC-7100 uses VFO A as RX display and VFO B as TX; keep both aligned.
    // Each VFO is selected with 07 00/01 before its 05/06 write, then leave
    // the rig on VFO A so the 03 poll reads the receive frequency.
    select_vfo(false);
    set_freq_on_vfo(cfg.ch_a_hz);
    set_mode_on_vfo(cfg.ch_a_mode);
    select_vfo(true);
    set_freq_on_vfo(cfg.ch_a_hz);
    set_mode_on_vfo(cfg.ch_a_mode);
    select_vfo(false);
    if (cfg.nr_on) {
        const uint8_t nr[3] = {0x16, 0x40, 0x01};
        civ_send_raw(nr, sizeof(nr));
    }
}

// Called for each complete raw CI-V frame (FE FE ... FD).
static bool civ_frame_cb(const uint8_t *frame, size_t frame_len, void *user)
{
    (void)user;
    s_last_rx_us = esp_timer_get_time();
    if (frame_len < 6 || frame[0] != 0xFE || frame[1] != 0xFE ||
        frame[2] != ICOM_CTRL_ADDR || frame[3] != s_civ_addr) {
        return true;
    }
    const uint8_t *p = frame + 4;
    const size_t n = frame_len - 5; // payload excluding trailing FD
    if (n == 0) return true;
    switch (p[0]) {
        case 0x03: // read frequency
            if (n >= 6) {
                const uint32_t hz = (uint32_t)icom_freq_bcd_to_hz(p + 1, 5);
                const int64_t now = esp_timer_get_time();
                // 记忆切换后最早这段时间里到达的 0x03 都是上一轮请求的
                // 迟到应答（串口服务器会攒帧），不能拿来显示或写缓存。
                if (s_mem_mode && now < s_reread_valid_after_us) break;
                // Right after a memory-channel switch the rig can answer with
                // the channel it is still leaving. Keep the current readout and
                // let the re-read timer ask again instead of latching a stale
                // frequency that would disagree with the radio. 超过 400ms 仍
                // 回同一个值，说明新频道频率本来就一样，可以认。
                if (s_mem_mode && s_reread_expect_change &&
                    hz == s_reread_prev_freq &&
                    now - s_mem_switch_us < MEM_SWITCH_STALE_US) {
                    break;
                }
                s_reread_expect_change = false;
                s_status.freq_hz = hz;
                // 不再写 NVS 缓存：频率以电台回读为准，缓存既可能过期，
                // 每次切频道还要在 net_task 里做一次 nvs_commit，阻塞 CI-V。
                // A frequency reply is the acknowledgement we were waiting
                // for after a memory channel/bank change: stop re-reading.
                icom_freq_reread_stop(&s_freq_reread);
                // 频率确认后再读模式：此时电台已经真的在新频道上，0x04 才
                // 对应该频道的模式（记忆模式下 poll_radio_step 不发 0x04）。
                if (s_mem_mode) {
                    static const uint8_t mode_q[1] = {0x04};
                    civ_send_raw(mode_q, sizeof(mode_q));
                }
                publish_status();
            }
            break;
        case 0x04: // read mode
            if (n >= 2) {
                s_status.mode_code = p[1];
                publish_status();
            }
            break;
        case 0x15: // meters
            if (n >= 4 && p[1] == 0x02) {
                s_status.s_value = icom_meter_to_s((uint16_t)((p[2] << 8) | p[3]));
                publish_status();
            } else if (n >= 4 && p[1] == 0x0A) {
                s_status.power_percent = icom_power_to_percent(
                    (uint16_t)((p[2] << 8) | p[3]));
                publish_status();
            } else if (n >= 4 && p[1] == 0x12) {
                s_status.swr_x10 = icom_swr_to_x10(
                    (uint16_t)((p[2] << 8) | p[3]));
                publish_status();
            } else if (n >= 4 && p[1] == 0x15) {
                s_status.vd_x10 = icom_vd_to_x10((uint16_t)((p[2] << 8) | p[3]));
                publish_status();
            } else if (n >= 4 && p[1] == 0x16) {
                s_status.id_x10 = icom_id_to_x10((uint16_t)((p[2] << 8) | p[3]));
                publish_status();
            }
            break;
        case 0x1C: // PTT state
            if (n >= 3 && p[1] == 0x00) {
                const bool reported = p[2] != 0;
                const bool effective = icom_ptt_display_state(s_ptt_local_held,
                                                               reported);
                if (effective != s_status.ptt) {
                    s_status.ptt = effective;
                    publish_status();
                }
            }
            break;
        default:
            break;
    }
    return true;
}

static void pump_civ_rx(void)
{
    if (s_civ_fd < 0) return;
    uint8_t chunk[128];
    const int n = recv(s_civ_fd, chunk, sizeof(chunk), 0);
    if (n > 0) {
        if (s_rx_len + (size_t)n <= RX_BUF_MAX) {
            memcpy(s_rx_buf + s_rx_len, chunk, (size_t)n);
            s_rx_len += (size_t)n;
        } else {
            s_rx_len = 0; // overflow: drop and resync
        }
        s_last_rx_us = esp_timer_get_time();
        const size_t consumed = icom_civ_stream_parse(s_rx_buf, s_rx_len,
                                                        civ_frame_cb, NULL);
        if (consumed > 0) {
            memmove(s_rx_buf, s_rx_buf + consumed, s_rx_len - consumed);
            s_rx_len -= consumed;
        }
    } else if (n == 0) {
        // Peer closed: the TCP link is really gone.
        close_socket();
        s_connected = false;
        // 发射中掉线时必须把本机的发射状态一起收回来：否则界面停在
        // "正在发射"、音频任务还留在 TX 模式，而电台已经断开——看起来
        // 就是发射卡死。CI-V 侧无连接可发，只能清本地状态。
        if (s_status.ptt || s_ptt_local_held) {
            s_ptt_local_held = false;
            s_status.ptt = false;
            app_audio_set_ptt(false);
        }
        set_link(APP_LINK_ERROR, "电台连接已断开");
    }
    // n < 0 with EAGAIN/EWOULDBLOCK is just the short read timeout expiring;
    // the link is still alive, so do NOT mark it disconnected here.
}

static bool connect_radio(void)
{
    app_config_t cfg;
    app_config_get(&cfg);
    s_civ_addr = cfg.civ_addr ? cfg.civ_addr : ICOM_CIV_ADDR_7100;

    struct sockaddr_in peer;
    memset(&peer, 0, sizeof(peer));
    peer.sin_family = AF_INET;
    peer.sin_port = htons(cfg.radio_port ? cfg.radio_port : ICOM_PASSTHROUGH_PORT);
    peer.sin_addr.s_addr = inet_addr(cfg.radio_host);

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        set_link(APP_LINK_ERROR, "无法创建套接字");
        return false;
    }
    // Short read timeout: net_task must stay responsive to PTT and must detect
    // a dead peer promptly. A 3 s blocking read hid PTT requests and made the
    // link look "connected" long after the TCP peer had gone away.
    struct timeval tv = {.tv_sec = 0, .tv_usec = 100000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if (connect(fd, (struct sockaddr *)&peer, sizeof(peer)) != 0) {
        lwip_close(fd);
        char msg[160];
        snprintf(msg, sizeof(msg), "连接电台失败 %s:%u",
                 cfg.radio_host, (unsigned)cfg.radio_port);
        set_link(APP_LINK_ERROR, msg);
        return false;
    }

    s_civ_fd = fd;
    s_rx_len = 0;
    s_connected = true;
    s_last_rx_us = esp_timer_get_time();
    s_last_civ_send_us = 0;
    s_last_poll_us = 0;
    s_last_meter_us = 0;
    s_last_freq_poll_us = 0;
    s_freq_quiet_until_us = 0;
    s_status.rtt_ms = 0;
    s_status.vd_x10 = -1;
    s_status.id_x10 = -1;
    s_status.loss_x10 = 0;
    set_link(APP_LINK_READY, "已连接 IC-7100");
    apply_config_to_radio();
    // apply_config_to_radio() selects VFO A and writes the stored frequency.
    // If the UI is in memory mode, that drags the rig back to VFO and a later
    // 08 00 XX would be ignored. Restore memory mode after the VFO setup, then
    // drive the rig to the remembered group/channel so its state matches what
    // the display shows.
    if (s_mem_mode) {
        // 分步发 08 → 08 A0 bank → 08 00 ch，最后回读频率/模式。
        mem_sync_start();
    }
    return true;
}

static void set_ptt_internal(bool on)
{
    if (!s_connected) {
        // 松手不是"发射失败"，不要每次都弹一条"无法发射"。
        if (on) app_ui_toast("电台未连接，无法发射");
        s_ptt_local_held = false;
        s_status.ptt = false;
        app_audio_set_ptt(false);
        publish_status();
        return;
    }
    const uint8_t cmd[3] = {0x1C, 0x00, on ? 1 : 0};
    civ_send_raw(cmd, sizeof(cmd));
    s_status.ptt = on;
    s_last_ptt_reassert_us = esp_timer_get_time();
    app_audio_set_ptt(on);
    if (on) {
        s_ptt_start_us = esp_timer_get_time();
    } else {
        s_status.tx_ms = (uint32_t)((esp_timer_get_time() - s_ptt_start_us) / 1000);
    }
    publish_status();
}

// Poll one item per call instead of blasting 4-6 CI-V frames in a single
// net_task iteration. This keeps the loop responsive: a PTT request raised
// between steps is serviced on the very next iteration (~10 ms), not after a
// whole meter batch. Each step still respects the inter-frame gap internally.
static void poll_radio_step(void)
{
    static const uint8_t mode[1] = {0x04};
    static const uint8_t po[2] = {0x15, 0x0A};
    static const uint8_t swr[2] = {0x15, 0x12};
    static const uint8_t vd[2] = {0x15, 0x15};
    static const uint8_t id[2] = {0x15, 0x16};
    static const uint8_t ptt[2] = {0x1C, 0x00};
    static uint8_t step;
    // S-meter (15 02) is polled separately at METER_POLL_MS for a live signal
    // display. In memory mode frequency/mode come from the selected M-Ch, so
    // skip VFO reads there to avoid overwriting the channel frequency.
    if (s_mem_mode) {
        switch (step % 5) {
            case 0: civ_send_raw(ptt, sizeof(ptt)); break;
            case 1: if (s_status.ptt) civ_send_raw(po, sizeof(po)); break;
            case 2: if (s_status.ptt) civ_send_raw(swr, sizeof(swr)); break;
            case 3: civ_send_raw(vd, sizeof(vd)); break;   // Vd (supply voltage)
            case 4: if (s_status.ptt) civ_send_raw(id, sizeof(id)); break; // Id
            default: break;
        }
    } else {
        switch (step % 6) {
            // Frequency has its own 200 ms cadence in the net loop; keeping it
            // here as well would double-query and only slow the sweep down.
            case 0: civ_send_raw(mode, sizeof(mode)); break;
            case 1: civ_send_raw(ptt, sizeof(ptt)); break;
            case 2: if (s_status.ptt) civ_send_raw(po, sizeof(po)); break;
            case 3: if (s_status.ptt) civ_send_raw(swr, sizeof(swr)); break;
            case 4: civ_send_raw(vd, sizeof(vd)); break;
            case 5: if (s_status.ptt) civ_send_raw(id, sizeof(id)); break;
            default: break;
        }
    }
    step = (uint8_t)((step + 1) % 6);
}

static void process_command(const net_cmd_t *cmd, uint32_t epoch)
{
    app_config_t cfg;
    switch (cmd->kind) {
        case NET_CMD_CONNECT:
        case NET_CMD_RECONNECT:
            if (s_connected && s_status.ptt) set_ptt_internal(false);
            s_connected = false;
            close_socket();
            if (app_provision_active()) {
                app_provision_stop();
                // esp_wifi_stop() 的 STA_DISCONNECTED 是异步抛出来的。若立刻
                // 重连，迟到的事件会把刚置位的 CONNECTED 清掉，wifi_sta_connect()
                // 白等 15s 超时（现场表现：关热点后第一次重连失败）。
                vTaskDelay(pdMS_TO_TICKS(300));
            }
            if (!app_config_wifi_ready() || !app_config_radio_ready()) {
                s_status.link = APP_LINK_IDLE;
                set_net(APP_NET_PROVISIONING, "请连接热点配网");
                snprintf(s_status.ip, sizeof(s_status.ip), "%s", "192.168.4.1");
                publish_status();
                (void)app_provision_start();
                break;
            }
            if (wifi_sta_connect() == ESP_OK) {
                // 等待 Wi-Fi 期间可能已经切到收音机程序（本任务代际失效）：
                // 这时再去连电台会把 CI-V socket 拉起来，跟"收音机模式不连
                // 电台"的互斥约定冲突。
                if (epoch == s_net_epoch) (void)connect_radio();
            } else {
                s_status.link = APP_LINK_IDLE;
                set_net(APP_NET_ERROR, "Wi-Fi 连接失败");
            }
            break;
        case NET_CMD_PTT_ON:
            set_ptt_internal(true);
            break;
        case NET_CMD_PTT_OFF:
            set_ptt_internal(false);
            break;
        case NET_CMD_SET_FREQ:
            set_freq_vfo(cmd->u32, 0x00);
            set_freq_vfo(cmd->u32, 0x01);
            s_status.freq_hz = cmd->u32;
            // Hold off the frequency poll so a reply still carrying the old
            // value cannot snap the readout back while the rig applies it.
            s_freq_quiet_until_us = esp_timer_get_time() + FREQ_QUIET_MS * 1000;
            s_reread_expect_change = false;
            publish_status();
            break;
        case NET_CMD_SET_MODE:
            app_config_get(&cfg);
            (void)app_config_save_channel('A', cfg.ch_a_hz, cmd->u8);
            set_mode_vfo(cmd->u8, 0x00);
            set_mode_vfo(cmd->u8, 0x01);
            s_status.mode_code = cmd->u8;
            publish_status();
            break;
        case NET_CMD_SET_NR: {
            const uint8_t nr[3] = {0x16, 0x40, cmd->u8 ? 1 : 0};
            civ_send_raw(nr, sizeof(nr));
            (void)app_config_save_nr(cmd->u8 != 0);
            break;
        }
        case NET_CMD_SET_POWER: {
            const uint16_t v = (uint16_t)(0x0255u * cmd->u8 / 100u);
            const uint8_t pwr[4] = {0x14, 0x0A, (uint8_t)(v >> 8), (uint8_t)(v & 0xFF)};
            civ_send_raw(pwr, sizeof(pwr));
            (void)app_config_save_power(cmd->u8);
            break;
        }
        case NET_CMD_RECALL:
            app_config_get(&cfg);
            if (cmd->ch == 'B') {
                set_freq_vfo(cfg.ch_b_hz, 0x00);
                set_freq_vfo(cfg.ch_b_hz, 0x01);
                set_mode_vfo(cfg.ch_b_mode, 0x00);
                set_mode_vfo(cfg.ch_b_mode, 0x01);
                s_status.freq_hz = cfg.ch_b_hz;
                s_status.mode_code = cfg.ch_b_mode;
            } else {
                set_freq_vfo(cfg.ch_a_hz, 0x00);
                set_freq_vfo(cfg.ch_a_hz, 0x01);
                set_mode_vfo(cfg.ch_a_mode, 0x00);
                set_mode_vfo(cfg.ch_a_mode, 0x01);
                s_status.freq_hz = cfg.ch_a_hz;
                s_status.mode_code = cfg.ch_a_mode;
            }
            s_freq_quiet_until_us = esp_timer_get_time() + FREQ_QUIET_MS * 1000;
            s_reread_expect_change = false;
            publish_status();
            break;
        case NET_CMD_TUNE:
            app_config_get(&cfg);
            if (cmd->i32 > 0 && cfg.ch_a_hz <= 470000000U - (uint32_t)cmd->i32) {
                cfg.ch_a_hz += (uint32_t)cmd->i32;
            } else if (cmd->i32 < 0 && cfg.ch_a_hz >= 30000U + (uint32_t)(-cmd->i32)) {
                cfg.ch_a_hz -= (uint32_t)(-cmd->i32);
            }
            (void)app_config_save_channel('A', cfg.ch_a_hz, cfg.ch_a_mode);
            set_freq_vfo(cfg.ch_a_hz, 0x00);
            set_freq_vfo(cfg.ch_a_hz, 0x01);
            s_status.freq_hz = cfg.ch_a_hz;
            s_freq_quiet_until_us = esp_timer_get_time() + FREQ_QUIET_MS * 1000;
            s_reread_expect_change = false;
            publish_status();
            break;
        case NET_CMD_POLL:
            poll_radio_step();
            break;
        case NET_CMD_START_PROVISION:
            if (s_connected && s_status.ptt) set_ptt_internal(false);
            s_connected = false;
            close_socket();
            if (app_provision_active()) app_provision_stop();
            s_status.link = APP_LINK_IDLE;
            set_net(APP_NET_PROVISIONING, "请连接热点配网");
            snprintf(s_status.ip, sizeof(s_status.ip), "%s", "192.168.4.1");
            publish_status();
            (void)app_provision_start();
            break;
        case NET_CMD_SET_VM_MODE: {
            // In memory mode the rig's VFO/mode is governed by the stored
            // channel, so stop the frequency polls from selecting VFOs.
            s_mem_mode = (cmd->u8 != 0U);
            s_vm_target = -1;      // 期望值已落地
            if (s_mem_mode) {
                // 每次进 M 都完整重放 08 → 组 → 频道。只发 08 会留在电台
                // 上一次的组/频道上，屏幕显示的 A/B 就可能与电台不一致。
                mem_sync_start();
            } else {
                s_mem_sync.step = 0;
                s_reread_valid_after_us = 0;
                s_reread_expect_change = false;
                icom_freq_reread_stop(&s_freq_reread);
                uint8_t c[1];
                const size_t n = icom_civ_select_vfo_mode(c);
                if (n > 0) civ_send_raw(c, n);
            }
            app_ui_toast(s_mem_mode ? "已切换到记忆模式 M" : "已切换到频率模式 V");
            break;
        }
        case NET_CMD_SET_MEM_CH: {
            // 频道只由收音机界面的上/中键发出。这里不做"已确认就只发
            // 08 00 XX"的捷径：电台没有回报当前组/频道的命令，一旦某一帧
            // 被串口服务器丢掉，捷径会让它永久停在别的频道上，而屏幕仍
            // 显示新频道——就是"预存与回读频率不对应"。
            s_mem_mode = true;
            s_vm_target = -1;
            s_mem_ch = cmd->u8;
            (void)app_config_save_mem_selection(s_mem_bank, s_mem_ch);
            snprintf(s_status.status, sizeof(s_status.status), "M-%c-%02u 读取中",
                     (char)('A' + (s_mem_bank - 1U)), (unsigned)cmd->u8);
            // 不再先把缓存频率贴到屏幕上：缓存可能来自旧固件的错位记录，
            // 先显示再被回读纠正，看起来就是"预存和电台不一致"。
            mem_sync_start();
            publish_status();
            break;
        }
        case NET_CMD_SET_MEM_BANK: {
            // 组切换同样完整重放 08 → 组 → 频道。只发 08 A0 在电台处于
            // VFO 模式时会被忽略，屏幕上的 A/B/C/D 就会和电台对不上。
            s_mem_bank = cmd->u8;
            (void)app_config_save_mem_selection(s_mem_bank, s_mem_ch);
            const char bank_name = (char)('A' + (cmd->u8 - 1U));
            snprintf(s_status.status, sizeof(s_status.status), "M-%c-%02u 读取中",
                     bank_name, (unsigned)s_mem_ch);
            if (s_mem_mode) {
                mem_sync_start();
            }
            publish_status();
            break;
        }
        case NET_CMD_MEM_WRITE: {
            uint8_t c[1];
            const size_t n = icom_civ_mem_write(c);
            civ_send_raw(c, n);
            app_ui_toast("已写入电台记忆频道");
            break;
        }
        default:
            break;
    }
}

// 配网热点开关 worker：httpd / 按键回调只投递请求，真正的 WiFi 启停在这里
// 执行。这样既避免 httpd handler 里同步 httpd_stop() 自锁，也保证收音机模式
// （没有 net_task 消费命令队列）关热点后能真正恢复记忆 WiFi。
static void schedule_provision(uint8_t req);

static void prov_worker_task(void *arg)
{
    (void)arg;
    // 一次 worker 要把队列里积压的请求全部做完。"开热点→马上关"会投递
    // 两个相反请求；原来只读取一次，第二个请求留在 s_prov_request 里，
    // 而 schedule_provision() 看到 worker 还在就提前返回 —— 请求被吞掉，
    // 热点一直开着，界面也不动。
    for (;;) {
        const uint8_t req = s_prov_request;
        s_prov_request = 0;
        if (req == 0U) break;

        if (req == 1U) {
            // 开热点：停电台 + 起 APSTA。net_task 在 s_retry_paused 保护下不会抢连。
            if (s_connected && s_status.ptt) set_ptt_internal(false);
            s_connected = false;
            close_socket();
            s_status.link = APP_LINK_IDLE;
            set_net(APP_NET_PROVISIONING, "请连接热点配网");
            snprintf(s_status.ip, sizeof(s_status.ip), "%s", "192.168.4.1");
            publish_status();
            const esp_err_t e = app_provision_start();
            if (e != ESP_OK) ESP_LOGE(TAG, "热点启动失败: %s", esp_err_to_name(e));
        } else if (req == 2U) {
            // 关热点：停 AP → 清残留位 → 无条件重连记忆 WiFi → 控制台模式主动连电台。
            app_provision_stop();
            // 等 esp_wifi_stop() 触发的 DISCONNECTED 事件处理完，否则清位后
            // 迟到的事件会把刚建立的 CONNECTED_BIT 又清掉。
            vTaskDelay(pdMS_TO_TICKS(500));
            if (s_wifi_events != NULL) {
                xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
            }
            const esp_err_t e = wifi_sta_connect();
            if (e == ESP_OK) {
                ESP_LOGI(TAG, "热点已关闭，记忆 WiFi 已恢复");
                if (s_running) {
                    // 控制台模式：主动恢复 IC-7100 CI-V 连接（收音机模式互斥不连）。
                    enqueue_cmd(NET_CMD_CONNECT, 0, 0, 0, 0);
                }
            } else {
                ESP_LOGE(TAG, "热点关闭后 WiFi 恢复失败: %s", esp_err_to_name(e));
                set_net(APP_NET_ERROR, "WiFi 恢复失败");
            }
        }
    }
    s_prov_task = NULL;
    // 退出前可能刚好来了新请求（schedule_provision 看到句柄非空就返回），
    // 这里补一次，保证请求不会丢。
    if (s_prov_request != 0U) schedule_provision(s_prov_request);
    vTaskDelete(NULL);
}

static void schedule_provision(uint8_t req)
{
    s_prov_request = req;
    if (s_prov_task != NULL) return;   // 上一个 worker 还在跑，请求合并
    if (xTaskCreate(prov_worker_task, "prov_worker", 5120, NULL, 5, &s_prov_task) != pdPASS) {
        s_prov_request = 0;
        ESP_LOGE(TAG, "prov_worker 创建失败");
    }
}

// 只有当前代际的任务才允许继续跑。切到收音机程序后 stop() 会递增代际；
// 旧任务即使还卡在一次 15s 的 Wi-Fi 等待里，回来也会发现自己已过期并退出，
// 不能再去连电台、也不能消费新任务队列里的命令。
static inline bool net_epoch_valid(uint32_t epoch)
{
    return s_running && epoch == s_net_epoch;
}

static void net_task(void *arg)
{
    const uint32_t epoch = (uint32_t)(uintptr_t)arg;
    enqueue_cmd(NET_CMD_CONNECT, 0, 0, 0, 0);
    while (net_epoch_valid(epoch)) {
        // Service PTT before anything else so a press/release is never held
        // behind queued commands or a meter-poll batch.
        const uint8_t ptt_req = s_ptt_request;
        if (ptt_req != 0U) {
            s_ptt_request = 0U;
            set_ptt_internal(ptt_req == 1U);
        }

        net_cmd_t cmd;
        if (s_cmd_queue != NULL &&
            xQueueReceive(s_cmd_queue, &cmd, pdMS_TO_TICKS(5)) == pdTRUE) {
            // 队列长期复用，过期任务可能取到新任务该处理的命令：直接丢弃退出。
            if (!net_epoch_valid(epoch)) break;
            process_command(&cmd, epoch);
        }
        if (!s_connected) {
            const int64_t now = esp_timer_get_time();
            // 配网热点开启期间禁止自动重连：NET_CMD_CONNECT 会
            // app_provision_stop() 关掉刚开的热点，表现为"热点被覆盖"。
            // 必须等用户保存配置或主动关闭热点才恢复连接。
            if (!s_retry_paused && !app_provision_active() &&
                s_status.link == APP_LINK_ERROR &&
                now - s_last_retry_us > CONNECT_RETRY_MS * 1000) {
                s_last_retry_us = now;
                enqueue_cmd(NET_CMD_CONNECT, 0, 0, 0, 0);
            }
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }

        pump_civ_rx();

        const int64_t now = esp_timer_get_time();
        // 推进记忆模式进入序列（08 → bank → ch → 回读）。放在频率回读之前，
        // 序列结束正好接上 0x03 查询。
        mem_sync_service(now);
        // V/M 期望状态自愈：命令队列满时 UI 已经切了模式，这里补发，
        // 否则电台会一直停在旧模式（表现为"按 OK 切 M 模式没反应"）。
        if (s_vm_target >= 0 && ((s_vm_target != 0) != s_mem_mode)) {
            enqueue_cmd(NET_CMD_SET_VM_MODE, 0, 0, (uint8_t)s_vm_target, 0);
        }
        // Frequency re-read after a channel/bank change runs ahead of the
        // regular poll so the readout catches up promptly. It is a short 0x03
        // frame and respects the CI-V gap; PTT was already serviced above and
        // is re-checked at the top of every loop, so this never blocks TX.
        const icom_freq_reread_action_t reread =
            icom_freq_reread_tick(&s_freq_reread, now);
        if (reread == ICOM_REREAD_SEND) {
            static const uint8_t freq_q[1] = {0x03};
            civ_send_raw(freq_q, sizeof(freq_q));
        } else if (reread == ICOM_REREAD_EXPIRED) {
            icom_freq_reread_stop(&s_freq_reread);
            if (s_reread_expect_change && s_reread_resends > 0) {
                s_reread_resends--;
                // 没有回读到目标频率，说明电台可能没接受选频道。整组重发，
                // 不能只补 08 00 ch —— 电台若还在 VFO 模式，那条会被忽略。
                if (s_mem_mode && s_mem_sync.step == 0) {
                    mem_sync_start();
                } else {
                    s_reread_expect_change = false;
                }
            } else {
                s_reread_expect_change = false;
            }
        }

        // Keep the latched CI-V PTT in sync with the physical middle key.
        // A re-assert is harmless while already transmitting, and recovers
        // from a single ON/OFF frame lost in the serial server.
        if (s_ptt_local_held && s_connected &&
            now - s_last_ptt_reassert_us > PTT_REASSERT_MS * 1000) {
            static const uint8_t ptt_on[3] = {0x1C, 0x00, 0x01};
            civ_send_raw(ptt_on, sizeof(ptt_on));
            s_last_ptt_reassert_us = now;
            s_status.ptt = true;
            app_audio_set_ptt(true);
        }

        // Frequency follow-up runs on its own fast cadence so a channel change
        // or a knob turn on the rig reaches the screen immediately. Skip while
        // a channel-change read-back is in flight (it is already querying) and
        // during the quiet window after we pushed a new frequency ourselves.
        static const uint8_t freq_q[1] = {0x03};
        if (!s_mem_mode && !s_freq_reread.active &&
            now >= s_freq_quiet_until_us &&
            now - s_last_freq_poll_us > FREQ_POLL_MS * 1000) {
            s_last_freq_poll_us = now;
            civ_send_raw(freq_q, sizeof(freq_q));
        }
        // S-meter on its own fast cadence for a live signal indication.
        static const uint8_t s_meter[2] = {0x15, 0x02};
        if (now - s_last_meter_us > METER_POLL_MS * 1000) {
            s_last_meter_us = now;
            civ_send_raw(s_meter, sizeof(s_meter));
        }
        // One poll item per ~60 ms: a full sweep stays near the old 400 ms
        // cadence, but PTT can slip in between steps.
        const int64_t poll_ms = s_status.ptt ? (POLL_PTT_MS / 3) : (POLL_IDLE_MS / 6);
        if (now - s_last_poll_us > poll_ms * 1000) {
            s_last_poll_us = now;
            poll_radio_step();
        }
        if (s_status.ptt) {
            s_status.tx_ms = (uint32_t)((now - s_ptt_start_us) / 1000);
            publish_status();
        }
        // CI-V silence alone does NOT mean the TCP link is dead (memory mode
        // legitimately answers fewer queries). Only drop an active transmit for
        // safety; a genuine disconnect is handled by recv()==0 above.
        if (s_status.ptt && now - s_last_rx_us > CIV_SILENT_PTT_MS * 1000) {
            set_ptt_internal(false);
        }
    }
    // 过期任务不许关 socket：新任务可能已经连上电台并占用了 s_civ_fd。
    if (net_epoch_valid(epoch)) close_socket();
    if (s_task == xTaskGetCurrentTaskHandle()) s_task = NULL;
    vTaskDelete(NULL);
}

static esp_err_t wifi_stack_init(void)
{
    if (s_wifi_initialised) return ESP_OK;

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;

    if (s_sta_netif == NULL) {
        esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_WIFI_STA();
        s_sta_netif = esp_netif_new(&netif_cfg);
        if (s_sta_netif == NULL) return ESP_ERR_NO_MEM;
        err = esp_netif_attach_wifi_station(s_sta_netif);
        if (err != ESP_OK) {
            esp_netif_destroy_default_wifi(s_sta_netif);
            s_sta_netif = NULL;
            return err;
        }
        err = esp_wifi_set_default_wifi_sta_handlers();
        if (err != ESP_OK) {
            esp_netif_destroy_default_wifi(s_sta_netif);
            s_sta_netif = NULL;
            return err;
        }
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) return err;
    s_wifi_initialised = true;
    return ESP_OK;
}

static esp_err_t wifi_events_ensure(void)
{
    if (s_wifi_events == NULL) {
        s_wifi_events = xEventGroupCreate();
        if (s_wifi_events == NULL) return ESP_ERR_NO_MEM;
    }
    if (!s_handlers_registered) {
        (void)esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                  wifi_event_handler, NULL, &s_wifi_handler);
        (void)esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                  wifi_event_handler, NULL, &s_ip_handler);
        s_handlers_registered = true;
    }
    return ESP_OK;
}

esp_err_t icom_net_wifi_ensure_connected(void)
{
    esp_err_t err = wifi_stack_init();
    if (err != ESP_OK) return err;
    err = wifi_events_ensure();
    if (err != ESP_OK) return err;
    return wifi_sta_connect();
}

esp_err_t icom_net_start(void)
{
    if (s_running) return ESP_OK;
    esp_err_t err = wifi_stack_init();
    if (err != ESP_OK) return err;
    err = wifi_events_ensure();
    if (err != ESP_OK) return err;

    // 队列只创建一次、长期复用。stop() 里删除队列会让仍阻塞在
    // xQueueReceive 上的旧任务踩到已释放内存（panic）。
    if (s_cmd_queue == NULL) {
        s_cmd_queue = xQueueCreate(NET_CMD_QUEUE_DEPTH, sizeof(net_cmd_t));
        if (s_cmd_queue == NULL) return ESP_ERR_NO_MEM;
    } else {
        xQueueReset(s_cmd_queue);
    }
    // 旧任务可能还没退出（卡在 Wi-Fi 等待里）：等一小会儿，避免两个
    // net_task 同时消费同一个队列。
    for (int i = 0; i < 50 && s_task != NULL; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    s_retry_paused = false;
    // 不要在这里把 s_mem_mode 清成 V：UI 的 V/M 状态是跨程序保留的。
    // 从收音机切回控制台时若强制回 V，connect 就会把电台拉到 VFO，屏幕却
    // 仍显示 M-x-xx，看起来就是"记忆组/预存全不对"。
    s_vm_target = -1;
    s_mem_sync.step = 0;
    s_reread_valid_after_us = 0;
    s_reread_expect_change = false;
    app_config_get_mem_selection(&s_mem_bank, &s_mem_ch);
    icom_freq_reread_stop(&s_freq_reread);
    // 保留 WiFi 状态（跨程序切换长期连接），只重置 CI-V/电台相关字段。
    // 之前 memset 清零会把 net 打回 IDLE，切回控制台就短暂显示"网络未连"。
    const app_net_t saved_net = s_status.net;
    char saved_ip[sizeof(s_status.ip)];
    snprintf(saved_ip, sizeof(saved_ip), "%s", s_status.ip);
    memset(&s_status, 0, sizeof(s_status));
    s_status.net = saved_net;
    snprintf(s_status.ip, sizeof(s_status.ip), "%s", saved_ip);
    sync_net_from_wifi();   // 以 WiFi 真实连接状态为准
    s_status.link = APP_LINK_IDLE;
    s_status.s_value = -1;
    s_status.power_percent = -1;
    s_status.swr_x10 = -1;
    s_status.vd_x10 = -1;
    s_status.id_x10 = -1;
    snprintf(s_status.status, sizeof(s_status.status), "启动中");
    publish_status();

    s_running = true;
    s_last_retry_us = esp_timer_get_time();
    s_net_epoch++;
    if (xTaskCreate(net_task, "icom_net", 6144, (void *)(uintptr_t)s_net_epoch, 5,
                    &s_task) != pdPASS) {
        s_running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void icom_net_stop(void)
{
    // 先失效代际再等任务退出：卡在 Wi-Fi 等待里的旧任务回来时会自行放弃，
    // 不会去连电台，也不会动新任务的状态。
    s_running = false;
    s_net_epoch++;
    for (int i = 0; i < 50 && s_task != NULL; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_task != NULL) {
        ESP_LOGW(TAG, "旧 net_task 尚未退出（代际已失效）");
    }
    // 命令队列不删除：由 icom_net_start() 复用时 xQueueReset()。
    // s_wifi_events 跟随 Wi-Fi 长期连接，也不能删除：否则 WIFI_CONNECTED_BIT
    // 丢失，切回控制台时 sync_net_from_wifi() 会误判为未连接。
    close_socket();
    s_connected = false;
    s_mem_sync.step = 0;
    s_vm_target = -1;
    s_ptt_local_held = false;
    s_ptt_request = 0;
    // 只停止 IC-7100 CI-V 相关的一切：任务、TCP socket、PTT。
    // Wi-Fi 保持长期连接（收音机与控制台共用），不注销事件处理器、
    // 也不断开 STA —— 切换程序时网络不闪断，收音机可直接拉流。
    // 若正在配网热点，保留热点供用户继续配置，不做任何 Wi-Fi 改动。
}

void icom_net_request_reconnect(void)
{
    s_retry_paused = false;
    // 收音机模式下没有 net_task，投递到命令队列没人消费：保存配网后热点
    // 一直开着、记忆 WiFi 也不会重连，收音机就永远拉不到流。配网页只在
    // 热点开启时可达，所以这里等价于"关热点并连回记忆 WiFi"，交给独立
    // 的配网 worker 执行（它会 app_provision_stop + wifi_sta_connect）。
    if (!s_running) {
        if (app_provision_active()) icom_net_stop_provisioning();
        return;
    }
    enqueue_cmd(NET_CMD_RECONNECT, 0, 0, 0, 0);
}

void icom_net_cancel_reconnect(void)
{
    // Stop the periodic auto-retry loop; the link stays as-is (idle/error).
    s_retry_paused = true;
}

void icom_net_start_provisioning(void)
{
    // 配网期间暂停自动重连，否则 CONNECT 会立刻把热点关掉。
    s_retry_paused = true;
    s_last_retry_us = esp_timer_get_time();
    // 关键：不能只 enqueue。httpd 回调里同步启停会自锁；收音机模式又没有
    // net_task 消费队列。统一投递到独立 worker 执行。
    schedule_provision(1);
}

void icom_net_stop_provisioning(void)
{
    // 关热点后必须主动恢复记忆 WiFi；控制台模式还要主动连回电台。
    s_retry_paused = false;
    schedule_provision(2);
}

void icom_net_set_ptt(bool on)
{
    // Overwrite any pending request: the latest physical state wins. This is
    // an atomic byte store from the button task; net_task consumes it first.
    s_ptt_local_held = on;
    s_ptt_request = on ? 1U : 2U;
}

void icom_net_set_frequency(uint32_t hz)
{
    enqueue_cmd(NET_CMD_SET_FREQ, hz, 0, 0, 0);
}

void icom_net_set_mode(uint8_t mode_code)
{
    enqueue_cmd(NET_CMD_SET_MODE, 0, 0, mode_code, 0);
}

void icom_net_set_nr(bool on)
{
    enqueue_cmd(NET_CMD_SET_NR, 0, 0, on ? 1 : 0, 0);
}

void icom_net_set_power(uint8_t percent)
{
    enqueue_cmd(NET_CMD_SET_POWER, 0, 0, percent, 0);
}

void icom_net_recall_channel(char name)
{
    enqueue_cmd(NET_CMD_RECALL, 0, 0, 0, name);
}

void icom_net_tune(int32_t delta_hz)
{
    enqueue_cmd(NET_CMD_TUNE, 0, delta_hz, 0, 0);
}

void icom_net_set_vm_mode(bool memory_mode)
{
    // 先记录期望状态：命令队列满时 enqueue 会失败，只靠队列会出现"UI 已切
    // 到 M、电台还停在 V"，之后所有 08 00 XX 都被电台忽略。net_task 会按
    // 期望值补发。
    s_vm_target = memory_mode ? 1 : 0;
    enqueue_cmd(NET_CMD_SET_VM_MODE, 0, 0, memory_mode ? 1U : 0U, 0);
}

void icom_net_set_mem_ch(uint8_t channel)
{
    enqueue_cmd(NET_CMD_SET_MEM_CH, 0, 0, channel, 0);
}

void icom_net_set_mem_bank(uint8_t bank)
{
    enqueue_cmd(NET_CMD_SET_MEM_BANK, 0, 0, bank, 0);
}

void icom_net_mem_write(void)
{
    enqueue_cmd(NET_CMD_MEM_WRITE, 0, 0, 0, 0);
}

void icom_net_poll_now(void)
{
    enqueue_cmd(NET_CMD_POLL, 0, 0, 0, 0);
}

// Audio transport is not part of the CI-V TCP passthrough. These remain as
// no-ops so the audio task can compile; wire them to a future audio gateway.
uint8_t *icom_net_tx_alloc(uint32_t timeout_ms)
{
    (void)timeout_ms;
    return NULL;
}

void icom_net_tx_submit(uint8_t *buffer)
{
    (void)buffer;
}

void icom_net_tx_release(uint8_t *buffer)
{
    (void)buffer;
}
