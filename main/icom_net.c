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
// True once the rig has acknowledged memory mode (a 0x03 reply while in M mode
// proves it). While false, a channel select also re-asserts the bare 0x08 mode
// command to self-heal a possibly dropped V/M switch. Once true, re-sending
// 0x08 on every channel change is skipped: that command starts a brief
// non-answering window on the rig and was delaying the frequency read-back.
static bool s_mem_mode_confirmed;
// After a memory channel/bank change the rig needs time to switch and the TCP
// serial server may batch frames (~200 ms). Re-read 0x03 on a short interval
// until one reply arrives so the big frequency readout tracks the channel.
static icom_freq_reread_t s_freq_reread;
// Pause automatic reconnect retries (user pressed "cancel reconnect" on the
// web page). An explicit reconnect or a config save clears this flag.
static volatile bool s_retry_paused;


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

static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupSetBits(s_wifi_events, WIFI_FAIL_BIT);
        s_status.ip[0] = '\0';
        // Wi-Fi loss is a network event; leave the radio link state untouched.
        s_status.net = APP_NET_ERROR;
        publish_status();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)data;
        esp_ip4addr_ntoa(&event->ip_info.ip, s_status.ip, sizeof(s_status.ip));
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
        s_status.net = APP_NET_CONNECTED;
        publish_status();
    }
}

static esp_err_t wifi_sta_connect(void)
{
    app_config_t cfg;
    app_config_get(&cfg);

    // Already associated: avoid a redundant esp_wifi_connect() on every
    // radio-link retry (ESP-IDF warns "sta is connected" and churns the link).
    if (xEventGroupGetBits(s_wifi_events) & WIFI_CONNECTED_BIT) {
        return ESP_OK;
    }
    set_net(APP_NET_CONNECTING, "连接 Wi-Fi 中");

    xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
    wifi_config_t sta_cfg = {0};
    snprintf((char *)sta_cfg.sta.ssid, sizeof(sta_cfg.sta.ssid), "%s", cfg.wifi_ssid);
    snprintf((char *)sta_cfg.sta.password, sizeof(sta_cfg.sta.password), "%s", cfg.wifi_pass);
    sta_cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;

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

static void close_socket(void)
{
    if (s_civ_fd >= 0) {
        lwip_close(s_civ_fd);
        s_civ_fd = -1;
    }
    s_rx_len = 0;
    icom_freq_reread_stop(&s_freq_reread);
    // A fresh connection may find the rig in an unknown mode: re-assert 0x08
    // on the next channel select until a frequency reply confirms it.
    s_mem_mode_confirmed = false;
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

// Re-apply the remembered memory bank/channel to the rig. CI-V only supports
// writing these (08 A0 <bank> / 08 00 <ch>); the radio never reports them
// back, so the device must drive it to the recorded state after every connect
// or V->M switch. Otherwise a rebooted device shows bank A while the rig is
// still parked on bank B.
static void sync_mem_selection_to_radio(void)
{
    uint8_t bank_cmd[3];
    const size_t bn = icom_civ_select_mem_bank(bank_cmd, s_mem_bank);
    if (bn > 0) civ_send_raw(bank_cmd, bn);
    uint8_t ch_cmd[3];
    const size_t cn = icom_civ_select_mem_ch(ch_cmd, s_mem_ch);
    if (cn > 0) civ_send_raw(ch_cmd, cn);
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
                s_status.freq_hz = (uint32_t)icom_freq_bcd_to_hz(p + 1, 5);
                // A frequency reply while in memory mode proves the rig is
                // really in memory mode, so future channel changes need not
                // re-assert the bare 0x08 command (which causes a switch delay).
                if (s_mem_mode) {
                    s_mem_mode_confirmed = true;
                    // Cache the confirmed frequency of the selected memory
                    // channel so switching back to it shows instantly.
                    app_config_mem_cache_record_freq(s_mem_bank, s_mem_ch,
                                                     s_status.freq_hz);
                }
                // A frequency reply is the acknowledgement we were waiting
                // for after a memory channel/bank change: stop re-reading.
                icom_freq_reread_stop(&s_freq_reread);
                publish_status();
            }
            break;
        case 0x04: // read mode
            if (n >= 2) {
                s_status.mode_code = p[1];
                if (s_mem_mode) {
                    app_config_mem_cache_record_mode(s_mem_bank, s_mem_ch, p[1]);
                }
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
        uint8_t c[1];
        const size_t n = icom_civ_select_mem_mode(c);
        if (n > 0) civ_send_raw(c, n);
        sync_mem_selection_to_radio();
        icom_freq_reread_start(&s_freq_reread, esp_timer_get_time());
    }
    return true;
}

static void set_ptt_internal(bool on)
{
    if (!s_connected) {
        app_ui_toast("电台未连接，无法发射");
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
    static const uint8_t freq[1] = {0x03};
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
        switch (step % 7) {
            case 0: civ_send_raw(freq, sizeof(freq)); break;
            case 1: civ_send_raw(mode, sizeof(mode)); break;
            case 2: civ_send_raw(ptt, sizeof(ptt)); break;
            case 3: if (s_status.ptt) civ_send_raw(po, sizeof(po)); break;
            case 4: if (s_status.ptt) civ_send_raw(swr, sizeof(swr)); break;
            case 5: civ_send_raw(vd, sizeof(vd)); break;
            case 6: if (s_status.ptt) civ_send_raw(id, sizeof(id)); break;
            default: break;
        }
    }
    step = (uint8_t)((step + 1) % 7);
}

static void process_command(const net_cmd_t *cmd)
{
    app_config_t cfg;
    switch (cmd->kind) {
        case NET_CMD_CONNECT:
        case NET_CMD_RECONNECT:
            if (s_connected && s_status.ptt) set_ptt_internal(false);
            s_connected = false;
            close_socket();
            if (app_provision_active()) app_provision_stop();
            if (!app_config_wifi_ready() || !app_config_radio_ready()) {
                s_status.link = APP_LINK_IDLE;
                set_net(APP_NET_PROVISIONING, "请连接热点配网");
                snprintf(s_status.ip, sizeof(s_status.ip), "%s", "192.168.4.1");
                publish_status();
                (void)app_provision_start();
                break;
            }
            if (wifi_sta_connect() == ESP_OK) {
                (void)connect_radio();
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
            if (s_mem_mode) {
                // Entering memory mode: a fresh mode switch must be confirmed
                // again before we can skip the 0x08 re-assert on channel change.
                s_mem_mode_confirmed = false;
                uint8_t c[1];
                const size_t n = icom_civ_select_mem_mode(c);
                civ_send_raw(c, n);
                // Drive the rig to the remembered group/channel. The rig does
                // not report its current selection, so without this it may sit
                // on a different bank than the display after a reboot.
                sync_mem_selection_to_radio();
                // Re-read 0x03 until the rig answers with the active memory
                // channel's frequency. No repeating VFO poll in M mode.
                icom_freq_reread_start(&s_freq_reread, esp_timer_get_time());
            } else {
                icom_freq_reread_stop(&s_freq_reread);
                uint8_t c[1];
                const size_t n = icom_civ_select_vfo_mode(c);
                civ_send_raw(c, n);
            }
            app_ui_toast(s_mem_mode ? "已切换到记忆模式 M" : "已切换到频率模式 V");
            break;
        }
        case NET_CMD_SET_MEM_CH: {
            // Self-heal: these commands are only emitted when the UI is in
            // memory mode. If the V/M switch command was ever dropped, the rig
            // could still be in VFO mode, where 08 00 XX is silently ignored
            // and the periodic 0x03 poll keeps overwriting the display with
            // the VFO frequency. Re-assert memory mode and resynchronise the
            // local flag so the frequency always follows the selected channel.
            s_mem_mode = true;
            s_mem_ch = cmd->u8;
            (void)app_config_save_mem_selection(s_mem_bank, s_mem_ch);
            // Show any cached frequency/mode for this channel immediately so
            // switching back to a visited channel feels instant; the CI-V
            // read-back below then confirms or corrects it.
            app_mem_cache_entry_t cached;
            if (app_config_mem_cache_get(s_mem_bank, s_mem_ch, &cached)) {
                s_status.freq_hz = cached.freq_hz;
                s_status.mode_code = cached.mode;
                publish_status();
            }
            // Only re-assert the bare 0x08 mode command until the rig has once
            // acknowledged memory mode. Re-sending it on every channel change
            // opens a brief non-answering window that delays the frequency
            // read-back; once confirmed, 08 00 XX alone selects the channel.
            if (!s_mem_mode_confirmed) {
                uint8_t m[1];
                const size_t mn = icom_civ_select_mem_mode(m);
                if (mn > 0) civ_send_raw(m, mn);
            }
            uint8_t c[3];
            const size_t n = icom_civ_select_mem_ch(c, cmd->u8);
            if (n > 0) {
                civ_send_raw(c, n);
                // Re-read 0x03 after the rig's switch window to confirm the
                // cached value (or fill it on first visit).
                icom_freq_reread_start(&s_freq_reread, esp_timer_get_time());
                snprintf(s_status.status, sizeof(s_status.status), "记忆频道 M-%02u",
                         (unsigned)cmd->u8);
                publish_status();
            }
            break;
        }
        case NET_CMD_SET_MEM_BANK: {
            // Bank changes can also come from the settings menu while in VFO
            // mode, so do not force s_mem_mode here. Only re-assert the bare
            // 0x08 until memory mode is confirmed (same reasoning as channel
            // select): re-sending it once confirmed opens a switch dead window.
            if (s_mem_mode && !s_mem_mode_confirmed) {
                uint8_t m[1];
                const size_t mn = icom_civ_select_mem_mode(m);
                if (mn > 0) civ_send_raw(m, mn);
            }
            s_mem_bank = cmd->u8;
            (void)app_config_save_mem_selection(s_mem_bank, s_mem_ch);
            // Show a cached value for this bank/c channel immediately.
            app_mem_cache_entry_t cached;
            if (s_mem_mode && app_config_mem_cache_get(s_mem_bank, s_mem_ch, &cached)) {
                s_status.freq_hz = cached.freq_hz;
                s_status.mode_code = cached.mode;
                publish_status();
            }
            uint8_t c[3];
            const size_t n = icom_civ_select_mem_bank(c, cmd->u8);
            if (n > 0) {
                civ_send_raw(c, n);
                // Switching banks changes which memory channel is active, so
                // its frequency must be re-read as well.
                icom_freq_reread_start(&s_freq_reread, esp_timer_get_time());
                const char bank_name = (char)('A' + (cmd->u8 - 1U));
                snprintf(s_status.status, sizeof(s_status.status), "记忆组 %c", bank_name);
                publish_status();
            }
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

static void net_task(void *arg)
{
    (void)arg;
    enqueue_cmd(NET_CMD_CONNECT, 0, 0, 0, 0);
    while (s_running) {
        // Service PTT before anything else so a press/release is never held
        // behind queued commands or a meter-poll batch.
        const uint8_t ptt_req = s_ptt_request;
        if (ptt_req != 0U) {
            s_ptt_request = 0U;
            set_ptt_internal(ptt_req == 1U);
        }

        net_cmd_t cmd;
        if (xQueueReceive(s_cmd_queue, &cmd, pdMS_TO_TICKS(5)) == pdTRUE) {
            process_command(&cmd);
        }
        if (!s_connected) {
            const int64_t now = esp_timer_get_time();
            if (!s_retry_paused && s_status.link == APP_LINK_ERROR &&
                now - s_last_retry_us > CONNECT_RETRY_MS * 1000) {
                s_last_retry_us = now;
                enqueue_cmd(NET_CMD_CONNECT, 0, 0, 0, 0);
            }
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }

        pump_civ_rx();

        const int64_t now = esp_timer_get_time();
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
    close_socket();
    vTaskDelete(NULL);
}

esp_err_t icom_net_start(void)
{
    if (s_running) return ESP_OK;
    if (!s_wifi_initialised) {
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
    }
    s_wifi_events = xEventGroupCreate();
    s_cmd_queue = xQueueCreate(NET_CMD_QUEUE_DEPTH, sizeof(net_cmd_t));
    if (!s_wifi_events || !s_cmd_queue) return ESP_ERR_NO_MEM;

    (void)esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                              wifi_event_handler, NULL, NULL);
    (void)esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                              wifi_event_handler, NULL, NULL);

    s_retry_paused = false;
    s_mem_mode = false;
    app_config_get_mem_selection(&s_mem_bank, &s_mem_ch);
    icom_freq_reread_stop(&s_freq_reread);
    memset(&s_status, 0, sizeof(s_status));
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
    if (xTaskCreate(net_task, "icom_net", 6144, NULL, 5, &s_task) != pdPASS) {
        s_running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void icom_net_stop(void)
{
    s_running = false;
    if (s_task) {
        vTaskDelay(pdMS_TO_TICKS(80));
        s_task = NULL;
    }
    if (s_cmd_queue) { vQueueDelete(s_cmd_queue); s_cmd_queue = NULL; }
    if (s_wifi_events) { vEventGroupDelete(s_wifi_events); s_wifi_events = NULL; }
    close_socket();
}

void icom_net_request_reconnect(void)
{
    s_retry_paused = false;
    enqueue_cmd(NET_CMD_RECONNECT, 0, 0, 0, 0);
}

void icom_net_cancel_reconnect(void)
{
    // Stop the periodic auto-retry loop; the link stays as-is (idle/error).
    s_retry_paused = true;
}

void icom_net_start_provisioning(void)
{
    s_retry_paused = false;
    enqueue_cmd(NET_CMD_START_PROVISION, 0, 0, 0, 0);
}

void icom_net_stop_provisioning(void)
{
    // Close the hotspot and go back to the normal STA -> radio connection.
    s_retry_paused = false;
    enqueue_cmd(NET_CMD_RECONNECT, 0, 0, 0, 0);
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
