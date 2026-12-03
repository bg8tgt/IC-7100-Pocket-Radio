// app_ui.c - IC-7100 handheld console UI.
//
// Design notes:
//   * This is a purpose-built instrument panel, not the baseline demo menu.
//   * Cross-task data is copied into plain volatile snapshots. Every lv_* call
//     happens inside the LVGL timer callback (i.e. the LVGL task), so no lock is
//     needed and there is no risk of a key/protocol task deadlocking on LVGL.
//   * Chinese glyphs come from main/app_font_cjk_16.c, a generated subset built
//     by tools/build_ui_font.py. The LVGL built-in Source Han Sans SC subset is
//     missing 49 of the 129 code points used here. Coverage is verified by
//     tools/check_font_coverage.py on every host-test run.
#include "app_ui.h"

#include "app_audio.h"
#include "app_config.h"
#include "app_provision.h"
#include "battery_status.h"
#include "bsp_battery.h"
#include "bsp_display.h"
#include "bsp_pins.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "icom_net.h"
#include "radio_app.h"
#include "lvgl.h"
#include <stdio.h>
#include <string.h>

#define UI_W 240
#define UI_H 320

// Palette: dark instrument panel with cyan accent.
#define C_BG      0x08111FU
#define C_PANEL   0x111F33U
#define C_PANEL2  0x17283FU
#define C_GRID    0x22364FU
#define C_TEXT    0xE6F1FFU
#define C_DIM     0x8296B0U
#define C_CYAN    0x22D3EEU
#define C_GREEN   0x34D399U
#define C_RED     0xF87171U
#define C_AMBER   0xFBBF24U

#define SPEC_W 200
#define SPEC_H 64
#define SPEC_HISTORY_TOP 16

static const char *TAG = "app_ui";

// Generated CJK subset (see tools/build_ui_font.py). It also contains printable
// ASCII; the Montserrat fallback covers any glyph it does not define.
LV_FONT_DECLARE(app_font_cjk_16);
static lv_font_t s_ui_font;

// ---------------------------------------------------------------------------
// Shared snapshots (written by protocol / input tasks, read by LVGL timer).
// ---------------------------------------------------------------------------
static volatile app_status_t s_status;
static volatile uint8_t s_bins[APP_WF_BINS];
static volatile bool s_has_status;
static volatile bool s_has_spectrum;
static volatile char s_toast[64];
static volatile int64_t s_toast_until_us;
static volatile char s_provision_ssid[32];
static volatile bool s_provisioning;
static volatile bool s_settings_open;
static volatile bool s_network_open;
static volatile uint8_t s_setting_index;
static volatile bool s_channel_b;
static volatile bool s_muted;
static volatile bool s_mem_mode;        // false=VFO(freq) mode, true=memory mode
static volatile uint8_t s_mem_bank = 1; // memory bank 1=A .. 5=E (IC-7100 native)
static volatile uint8_t s_mem_ch = 1;   // current memory channel (1-99)

// Battery snapshot: written by the LVGL tick (which reads the gauge at a low
// rate), read only by the LVGL task. -1 means unavailable.
static volatile int s_batt_soc = -1;
static volatile int s_batt_mv = -1;
static volatile bool s_batt_charging;
static volatile bool s_batt_present;

static app_config_t s_cfg;
static app_waterfall_t s_waterfall;
static uint8_t s_spec_phase;
static uint32_t s_ui_ticks;

// ---------------------------------------------------------------------------
// LVGL objects, only touched from the LVGL task.
// ---------------------------------------------------------------------------
static lv_obj_t *s_main_scr;
static lv_obj_t *s_lbl_title;
static lv_obj_t *s_lbl_net;     // Wi-Fi network status (main screen).
static lv_obj_t *s_lbl_link;    // Radio CI-V link status (main screen).
static lv_obj_t *s_lbl_freq;
static lv_obj_t *s_lbl_meta;
static lv_obj_t *s_lbl_tx;
static lv_obj_t *s_lbl_tx_time;
static lv_obj_t *s_bar_s;
static lv_obj_t *s_lbl_s;
static lv_obj_t *s_bar_pwr;
static lv_obj_t *s_lbl_pwr;
static lv_obj_t *s_bar_swr;
static lv_obj_t *s_lbl_swr;
static lv_obj_t *s_bar_vd;
static lv_obj_t *s_lbl_vd;
static lv_obj_t *s_bar_id;
static lv_obj_t *s_lbl_id;
static lv_obj_t *s_canvas;
static lv_obj_t *s_lbl_keys;
static lv_obj_t *s_lbl_foot;
// Battery icon in the top bar: outline + 4 fill segments + percentage label.
static lv_obj_t *s_batt_box;
static lv_obj_t *s_batt_seg[4];
static lv_obj_t *s_lbl_batt;

static lv_obj_t *s_settings_scr;
static lv_obj_t *s_lbl_setting_title;
static lv_obj_t *s_lbl_setting_value;
static lv_obj_t *s_lbl_setting_hint;
static lv_obj_t *s_lbl_setting_help;

// 网络收音机主页（与控制台主页互斥，同一时刻只显示一个程序的界面）
static lv_obj_t *s_receiver_scr;
static lv_obj_t *s_lbl_rx_title;
static lv_obj_t *s_lbl_rx_index;
static lv_obj_t *s_lbl_rx_name;
static lv_obj_t *s_lbl_rx_group;
static lv_obj_t *s_lbl_rx_state;
static lv_obj_t *s_lbl_rx_info;
static lv_obj_t *s_bar_rx_vol;
static lv_obj_t *s_lbl_rx_vol;
static lv_obj_t *s_lbl_rx_keys;
static lv_obj_t *s_lbl_rx_foot;

static lv_obj_t *s_network_scr;
static lv_obj_t *s_lbl_net_status;   // Wi-Fi network status (network screen).
static lv_obj_t *s_lbl_rig_status;   // Radio CI-V link status (network screen).
static lv_obj_t *s_lbl_net_ip;
static lv_obj_t *s_lbl_net_ssid;
static lv_obj_t *s_lbl_net_wpass;
static lv_obj_t *s_lbl_net_host;
static lv_obj_t *s_lbl_net_port;
static lv_obj_t *s_lbl_net_addr;
static lv_obj_t *s_lbl_net_baud;
static lv_obj_t *s_lbl_net_foot;

static lv_color_t s_canvas_buf[SPEC_W * SPEC_H];
static lv_color_t s_heat[256];

// ---------------------------------------------------------------------------
// Mode / step / power tables (CI-V codes from OrbitLink icom_lan.py).
// ---------------------------------------------------------------------------
typedef struct {
    uint8_t code;
    const char *name;
} mode_entry_t;

static const mode_entry_t MODES[] = {
    {0x00, "LSB"}, {0x01, "USB"}, {0x02, "AM"}, {0x03, "CW"},
    {0x04, "RTTY"}, {0x05, "FM"}, {0x06, "WFM"}, {0x07, "CW-R"},
    {0x08, "RTTY-R"}, {0x17, "DV"},
};
#define MODE_COUNT (sizeof(MODES) / sizeof(MODES[0]))

static const uint32_t STEPS[] = {100U, 1000U, 5000U, 10000U, 100000U};
static const uint8_t POWERS[] = {10U, 25U, 50U, 75U, 100U};

enum {
    SET_MODE = 0,
    SET_STEP,
    SET_POWER,
    SET_NR,
    SET_VM_MODE,
    SET_MEM_BANK,
    SET_VOLUME,
    SET_SIDE_UP,
    SET_SIDE_OK,
    SET_NETWORK,
    SET_PROVISION,      // 11/12：配网热点开关
    SET_APP_MODE,       // 12/12：上键切换 IC-7100 控制台 / 网络收音机
    SET_COUNT,
};

static const char *setting_name(uint8_t index)
{
    switch (index) {
        case SET_MODE:     return "工作模式";
        case SET_STEP:     return "调谐步进";
        case SET_POWER:    return "发射功率";
        case SET_NR:       return "降噪 NR";
        case SET_VM_MODE:  return "V/M 模式";
        case SET_MEM_BANK: return "M 记忆组";
        case SET_VOLUME:   return "接收音量";
        case SET_SIDE_UP:  return "上键功能";
        case SET_SIDE_OK:  return "中键功能";
        case SET_NETWORK:  return "网络与配网";
        case SET_PROVISION: return "配网热点";   // 11/12
        case SET_APP_MODE: return "切换程序";   // 12/12
        default:           return "设置";
    }
}

static const char *side_name(uint8_t action)
{
    return app_side_action_name((app_side_action_t)action);
}

static void setting_value(uint8_t index, char *out, size_t len)
{
    switch (index) {
        case SET_MODE: {
            size_t i = 0;
            const uint8_t current = s_channel_b ? s_cfg.ch_b_mode : s_cfg.ch_a_mode;
            for (; i < MODE_COUNT; ++i) {
                if (MODES[i].code == current) break;
            }
            snprintf(out, len, "%s", i < MODE_COUNT ? MODES[i].name : "自定义");
            break;
        }
        case SET_STEP:
            snprintf(out, len, "%u Hz", (unsigned)s_cfg.step_hz);
            break;
        case SET_POWER:
            snprintf(out, len, "%u %%", (unsigned)s_cfg.tx_power);
            break;
        case SET_NR:
            snprintf(out, len, "%s", s_cfg.nr_on ? "开" : "关");
            break;
        case SET_VM_MODE:
            snprintf(out, len, "%s", s_mem_mode ? "M 记忆模式" : "V 频率模式");
            break;
        case SET_MEM_BANK:
            snprintf(out, len, "%c 组", (char)('A' + (s_mem_bank - 1U)));
            break;
        case SET_VOLUME:
            snprintf(out, len, "%u %%", (unsigned)s_cfg.volume);
            break;
        case SET_SIDE_UP:
            snprintf(out, len, "%s", side_name(s_cfg.side_up));
            break;
        case SET_SIDE_OK:
            snprintf(out, len, "%s", side_name(s_cfg.side_ok));
            break;
        case SET_NETWORK:
            // 10/12 直接显示本机当前 IP，一眼能看到设备在网络里的地址。
            if (s_has_status && s_status.ip[0] != '\0') {
                snprintf(out, len, "IP %s", s_status.ip);
            } else {
                snprintf(out, len, "IP 未获取");
            }
            break;
        case SET_PROVISION:
            // 热点开启时显示热点名称，密码与配网地址在下方提示区。
            snprintf(out, len, "%s",
                     app_provision_active() ? APP_PROVISION_AP_SSID : "未开启");
            break;
        case SET_APP_MODE:
            snprintf(out, len, "%s", radio_app_is_receiver() ? "网络收音机" : "IC-7100 控制台");
            break;
        default:
            snprintf(out, len, "-");
            break;
    }
}

static uint8_t index_of_u32(const uint32_t *table, size_t count, uint32_t value)
{
    for (size_t i = 0; i < count; ++i) {
        if (table[i] == value) return (uint8_t)i;
    }
    return 0;
}

// Save the currently displayed frequency + mode into the active A/B channel.
// Uses the live radio read-back so "save channel" captures what is on screen.
// Called from the input task; NVS writes are synchronous but short.
// Only the middle key (BSP_BTN_DOWN) may transmit, and only on the main page.
// This is called on every middle-key release and whenever a page changes so a
// press held across a page transition can never leave the rig transmitting.
static volatile bool s_ptt_release_pending;
// 挂起的"松手停发"时刻。中键松开时若有另一颗键仍被按住，释放动作会一直
// 挂着等那颗键也松手；万一它长期被压住，发射就永远停不下来。这里记时间，
// 由 LVGL 定时器超时兜底。
static volatile int64_t s_ptt_release_us;

static void clear_ptt(void)
{
    s_ptt_release_pending = false;
    s_ptt_release_us = 0;
    icom_net_set_ptt(false);
}

// Three keys share one ADC. Releasing the middle key while another key is
// still physically held can bounce its voltage through the middle-key window.
// Stop transmit only when the ADC confirms every key is really released.
static void maybe_finish_ptt_release(void)
{
    if (!s_ptt_release_pending) return;
    const int mv = bsp_button_read_mv();
    if (mv < 0) {
        // A failed read cannot prove the key is still down; stop for safety.
        clear_ptt();
        return;
    }
    if (mv < BSP_BTN_MV_RELEASED_MIN) return;
    clear_ptt();
}

static void toggle_vm_mode(void)
{
    s_mem_mode = !s_mem_mode;
    icom_net_set_vm_mode(s_mem_mode);
}

static void adjust_mem_ch(int8_t direction)
{
    int ch = (int)s_mem_ch + direction;
    if (ch < 1) ch = 99;
    if (ch > 99) ch = 1;
    s_mem_ch = (uint8_t)ch;
    icom_net_set_mem_ch(s_mem_ch);
}

// Switch the native memory bank (A -> B -> C -> D -> E -> A).
static void adjust_mem_group(void)
{
    int b = (int)s_mem_bank + 1;
    if (b > 5) b = 1;
    s_mem_bank = (uint8_t)b;
    icom_net_set_mem_bank(s_mem_bank);
}

// One channel step on the main page. V mode tunes the VFO by one step; M mode
// steps the memory channel. Used by the middle key (short press = step down).
static void step_channel(int8_t direction)
{
    if (s_mem_mode) {
        adjust_mem_ch(direction);
    } else {
        icom_net_tune((int32_t)s_cfg.step_hz * direction);
    }
}

// Cycle a setting by +1 / -1. Called from the input task; config writes and
// network commands are all non-blocking, so this is safe outside LVGL.
static void setting_adjust(int8_t direction)
{
    app_config_t *cfg = &s_cfg;
    switch (s_setting_index) {
        case SET_PROVISION: {
            // 上/下键切换配网热点。配网期间自动重连已暂停，不会被覆盖。
            if (app_provision_active()) {
                icom_net_stop_provisioning();
            } else {
                icom_net_start_provisioning();
            }
            break;
        }
        case SET_APP_MODE: {
            // 只有两个程序，上键任意方向都切到另一个程序（取反最直观）。
            // 切换会启停对方的全部任务，保证同一时刻只运行一个程序。
            (void)direction;
            const radio_app_mode_t target = radio_app_is_receiver()
                ? RADIO_APP_MODE_CONSOLE : RADIO_APP_MODE_RECEIVER;
            (void)radio_app_set_mode(target);
            s_settings_open = false;   // 切换后回到对应程序的主页
            clear_ptt();
            return;
        }
        case SET_MODE: {
            uint8_t i = 0;
            const char name = s_channel_b ? 'B' : 'A';
            const uint8_t current = s_channel_b ? cfg->ch_b_mode : cfg->ch_a_mode;
            for (; i < MODE_COUNT; ++i) {
                if (MODES[i].code == current) break;
            }
            if (i >= MODE_COUNT) i = 0;
            i = (uint8_t)((i + direction + (int)MODE_COUNT) % MODE_COUNT);
            if (s_channel_b) {
                cfg->ch_b_mode = MODES[i].code;
                (void)app_config_save_channel('B', cfg->ch_b_hz, cfg->ch_b_mode);
            } else {
                cfg->ch_a_mode = MODES[i].code;
                (void)app_config_save_channel('A', cfg->ch_a_hz, cfg->ch_a_mode);
            }
            icom_net_set_mode(MODES[i].code);
            break;
        }
        case SET_STEP: {
            uint8_t i = index_of_u32(STEPS, sizeof(STEPS) / sizeof(STEPS[0]), cfg->step_hz);
            i = (uint8_t)((i + direction + (int)(sizeof(STEPS) / sizeof(STEPS[0])))
                          % (sizeof(STEPS) / sizeof(STEPS[0])));
            cfg->step_hz = STEPS[i];
            (void)app_config_save_step(cfg->step_hz);
            break;
        }
        case SET_POWER: {
            uint8_t i = 0;
            for (; i < sizeof(POWERS); ++i) {
                if (POWERS[i] == cfg->tx_power) break;
            }
            if (i >= sizeof(POWERS)) i = 0;
            i = (uint8_t)((i + direction + (int)sizeof(POWERS)) % sizeof(POWERS));
            cfg->tx_power = POWERS[i];
            (void)app_config_save_power(cfg->tx_power);
            icom_net_set_power(cfg->tx_power);
            break;
        }
        case SET_NR:
            cfg->nr_on = !cfg->nr_on;
            (void)app_config_save_nr(cfg->nr_on);
            icom_net_set_nr(cfg->nr_on);
            break;
        case SET_VM_MODE:
            toggle_vm_mode();
            break;
        case SET_MEM_BANK: {
            int b = (int)s_mem_bank + direction;
            if (b < 1) b = 5;
            if (b > 5) b = 1;
            s_mem_bank = (uint8_t)b;
            icom_net_set_mem_bank(s_mem_bank);
            break;
        }
        case SET_VOLUME: {
            int v = (int)cfg->volume + direction * 5;
            if (v < 0) v = 0;
            if (v > 100) v = 100;
            cfg->volume = (uint8_t)v;
            (void)app_config_save_volume(cfg->volume);
            app_audio_set_volume(cfg->volume);
            // 两套程序共享音量：同步收音机播放音量，切模式时继承。
            (void)radio_app_set_volume(cfg->volume);
            break;
        }
        case SET_SIDE_UP: {
            int v = (int)cfg->side_up + direction;
            if (v < 0) v = APP_SIDE_COUNT - 1;
            if (v >= APP_SIDE_COUNT) v = 0;
            cfg->side_up = (uint8_t)v;
            (void)app_config_save_side_keys((app_side_action_t)cfg->side_up,
                                            (app_side_action_t)cfg->side_ok);
            break;
        }
        case SET_SIDE_OK: {
            int v = (int)cfg->side_ok + direction;
            if (v < 0) v = APP_SIDE_COUNT - 1;
            if (v >= APP_SIDE_COUNT) v = 0;
            cfg->side_ok = (uint8_t)v;
            (void)app_config_save_side_keys((app_side_action_t)cfg->side_up,
                                            (app_side_action_t)cfg->side_ok);
            break;
        }
        case SET_NETWORK:
            // OK on the network item opens the dedicated info/provisioning page.
            app_config_get(&s_cfg);
            s_network_open = true;
            break;
        default:
            break;
    }
}

static void run_side_action(uint8_t action)
{
    switch ((app_side_action_t)action) {
        case APP_SIDE_MODE: {
            uint8_t i = 0;
            const char name = s_channel_b ? 'B' : 'A';
            const uint8_t current = s_channel_b ? s_cfg.ch_b_mode : s_cfg.ch_a_mode;
            for (; i < MODE_COUNT; ++i) {
                if (MODES[i].code == current) break;
            }
            if (i >= MODE_COUNT) i = 0;
            i = (uint8_t)((i + 1) % MODE_COUNT);
            if (s_channel_b) {
                s_cfg.ch_b_mode = MODES[i].code;
                (void)app_config_save_channel('B', s_cfg.ch_b_hz, s_cfg.ch_b_mode);
            } else {
                s_cfg.ch_a_mode = MODES[i].code;
                (void)app_config_save_channel('A', s_cfg.ch_a_hz, s_cfg.ch_a_mode);
            }
            icom_net_set_mode(MODES[i].code);
            break;
        }
        case APP_SIDE_STEP: {
            uint8_t i = index_of_u32(STEPS, sizeof(STEPS) / sizeof(STEPS[0]), s_cfg.step_hz);
            i = (uint8_t)((i + 1) % (sizeof(STEPS) / sizeof(STEPS[0])));
            s_cfg.step_hz = STEPS[i];
            (void)app_config_save_step(s_cfg.step_hz);
            char msg[24];
            snprintf(msg, sizeof(msg), "步进 %u Hz", (unsigned)s_cfg.step_hz);
            app_ui_toast(msg);
            break;
        }
        case APP_SIDE_RECONNECT:
            icom_net_request_reconnect();
            break;
        case APP_SIDE_MUTE: {
            s_muted = !s_muted;
            app_audio_set_muted(s_muted);
            app_ui_toast(s_muted ? "接收已静音" : "接收静音已关闭");
            break;
        }
        case APP_SIDE_NONE:
            break;
        default:
            break;
    }
}

// Final key layout (user-confirmed):
//   上键(UP):   短按 频道+ (调频+ / M频道+1); 双击 M模式=切换M组(+10)
//   中键(DOWN): 短按 频道− (调频− / M频道−1); 长按(~0.5s) 发射; 抬起停发
//   下键(OK):   短按 V/M切换; 双击 M模式=M频道−; 长按 设置菜单
// PTT is unique to the middle key. Any RELEASE always stops transmit, even if
// a page changed while the key was held, so transmit can never get stuck.
void app_ui_key(bsp_btn_t btn, bsp_btn_ev_t ev)
{
    // Any key release is a chance to finish a deferred middle-key release.
    if (ev == BSP_BTN_RELEASE) maybe_finish_ptt_release();

    if (btn == BSP_BTN_DOWN) {
        // 收音机模式下中键不做 PTT：短按上一台，长按减小音量。
        if (radio_app_is_receiver() && !s_settings_open && !s_network_open) {
            if (ev == BSP_BTN_CLICK) {
                (void)radio_app_play_next(-1);
            } else if (ev == BSP_BTN_LONG) {
                const uint8_t v = radio_app_get_volume();
                (void)radio_app_set_volume(v > 5 ? (uint8_t)(v - 5) : 0);
            }
            return;
        }
        // A long press keys the radio. The matching release may bounce through
        // this button's ADC window while another key is held; defer stopping
        // until all keys are physically up (or a page change forces clear_ptt).
        if (ev == BSP_BTN_RELEASE) {
            s_ptt_release_pending = true;
            s_ptt_release_us = esp_timer_get_time();
            maybe_finish_ptt_release();
            return;
        }
        // No transmit or stepping at all while a menu is open.
        if (s_settings_open || s_network_open) return;
        if (ev == BSP_BTN_LONG) {
            icom_net_set_ptt(true);      // hold ~0.5s to transmit (anti-mistouch)
        } else if (ev == BSP_BTN_CLICK) {
            step_channel(-1);            // short press = channel/frequency down
        }
        // PRESS / DOUBLE are intentionally ignored on the middle key.
        return;
    }

    // Dedicated network info / provisioning page.
    if (s_network_open) {
        if (btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) {
            clear_ptt();
            icom_net_start_provisioning();
            app_ui_toast("配网热点 AI-Passport-ICOM 已开启");
        } else if (btn == BSP_BTN_OK && ev == BSP_BTN_LONG) {
            clear_ptt();
            s_network_open = false;
            app_config_get(&s_cfg);
        }
        return;
    }

    if (s_settings_open) {
        // 上键改值 (click +1, double/long -1); OK 切项目/返回.
        if (btn == BSP_BTN_UP) {
            if (ev == BSP_BTN_CLICK) setting_adjust(1);
            else if (ev == BSP_BTN_DOUBLE || ev == BSP_BTN_LONG) setting_adjust(-1);
        } else if (btn == BSP_BTN_OK) {
            if (ev == BSP_BTN_CLICK) {
                s_setting_index = (uint8_t)((s_setting_index + 1) % SET_COUNT);
            } else if (ev == BSP_BTN_DOUBLE) {
                s_setting_index = (uint8_t)((s_setting_index + SET_COUNT - 1) % SET_COUNT);
            } else if (ev == BSP_BTN_LONG) {
                s_settings_open = false;
                app_config_get(&s_cfg);
            }
        }
        return;
    }

    // 网络收音机主页：按键独立映射，不触碰 CI-V / PTT。
    // 上/中键短按切台，长按增减音量；OK 短按播放/暂停，长按返回控制台。
    if (radio_app_is_receiver()) {
        if (btn == BSP_BTN_UP) {
            if (ev == BSP_BTN_CLICK) {
                (void)radio_app_play_next(+1);       // 下一台
            } else if (ev == BSP_BTN_LONG) {
                const uint8_t v = radio_app_get_volume();
                (void)radio_app_set_volume(v > 95 ? 100 : (uint8_t)(v + 5));
            }
        } else if (btn == BSP_BTN_DOWN) {
            if (ev == BSP_BTN_CLICK) {
                (void)radio_app_play_next(-1);       // 上一台
            } else if (ev == BSP_BTN_LONG) {
                const uint8_t v = radio_app_get_volume();
                (void)radio_app_set_volume(v < 5 ? 0 : (uint8_t)(v - 5));
            }
        } else if (btn == BSP_BTN_OK) {
            if (ev == BSP_BTN_CLICK) {
                (void)radio_app_toggle_play_pause(); // 播放/暂停
            } else if (ev == BSP_BTN_DOUBLE) {
                // 双击进入设置 12/12（切换程序），可直接切回控制台。
                app_config_get(&s_cfg);
                s_settings_open = true;
                s_setting_index = SET_APP_MODE;
            } else if (ev == BSP_BTN_LONG) {
                // 长按 OK 直接回到 IC-7100 控制页面。
                clear_ptt();
                (void)radio_app_set_mode(RADIO_APP_MODE_CONSOLE);
                app_config_get(&s_cfg);
                s_settings_open = false;
                s_network_open = false;
            }
        }
        return;
    }

    // Main page (IC-7100 console).
    if (btn == BSP_BTN_UP) {
        if (ev == BSP_BTN_CLICK) {
            step_channel(1);             // channel/frequency up
        } else if (ev == BSP_BTN_DOUBLE) {
            if (s_mem_mode) adjust_mem_group();   // switch native memory bank A-E
            else icom_net_tune(-(int32_t)s_cfg.step_hz);
        } else if (ev == BSP_BTN_LONG) {
            toggle_vm_mode();
        }
    } else if (btn == BSP_BTN_OK) {
        if (ev == BSP_BTN_CLICK) {
            toggle_vm_mode();            // short press = V/M toggle
        } else if (ev == BSP_BTN_DOUBLE) {
            if (s_mem_mode) adjust_mem_ch(-1);    // M channel down
            else run_side_action(s_cfg.side_ok);
        } else if (ev == BSP_BTN_LONG) {
            clear_ptt();
            app_config_get(&s_cfg);
            s_settings_open = true;
            s_setting_index = 0;
        }
    }
}

// ---------------------------------------------------------------------------
// UI helpers, LVGL task only.
// ---------------------------------------------------------------------------
static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font,
                            uint32_t color, int x, int y, int w)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_pos(label, x, y);
    if (w > 0) lv_obj_set_width(label, w);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
    return label;
}

static lv_obj_t *make_bar(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *bar = lv_bar_create(parent);
    lv_obj_set_pos(bar, x, y);
    lv_obj_set_size(bar, w, h);
    lv_obj_set_style_radius(bar, 2, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(C_GRID), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(C_CYAN), LV_PART_INDICATOR);
    lv_obj_set_style_radius(bar, 2, LV_PART_INDICATOR);
    lv_bar_set_range(bar, 0, 100);
    lv_bar_set_value(bar, 0, LV_ANIM_OFF);
    return bar;
}

static lv_color_t rgb565(int r, int g, int b)
{
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return lv_color_make((uint8_t)r, (uint8_t)g, (uint8_t)b);
}

static void build_heat_table(void)
{
    for (int i = 0; i < 256; ++i) {
        int v = i;
        int r, g, b;
        if (v < 64) {
            r = 6; g = 12 + v / 4; b = 34 + v / 2;
        } else if (v < 128) {
            v -= 64; r = 6 + v / 4; g = 28 + v; b = 66 - v / 2;
        } else if (v < 192) {
            v -= 128; r = 22 + v; g = 92 + v / 2; b = 34 - v / 4;
        } else {
            v -= 192; r = 86 + v; g = 140 - v / 2; b = 18;
        }
        s_heat[i] = rgb565(r, g, b);
    }
}

static void build_main_screen(void)
{
    s_main_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_main_scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_pad_all(s_main_scr, 0, 0);
    lv_obj_set_style_border_width(s_main_scr, 0, 0);

    lv_obj_t *top = lv_obj_create(s_main_scr);
    lv_obj_set_pos(top, 6, 4);
    lv_obj_set_size(top, 228, 22);
    lv_obj_set_style_bg_color(top, lv_color_hex(C_PANEL2), 0);
    lv_obj_set_style_border_width(top, 0, 0);
    lv_obj_set_style_radius(top, 4, 0);
    lv_obj_set_style_pad_all(top, 0, 0);
    s_lbl_title = make_label(top, &s_ui_font, C_TEXT, 6, 2, 34);
    lv_label_set_text(s_lbl_title, "7100");
    // Two independent indicators: Wi-Fi network and radio CI-V link.
    s_lbl_net = make_label(top, &s_ui_font, C_DIM, 42, 2, 60);
    lv_obj_set_style_text_align(s_lbl_net, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text(s_lbl_net, "网络--");
    s_lbl_link = make_label(top, &s_ui_font, C_DIM, 104, 2, 60);
    lv_obj_set_style_text_align(s_lbl_link, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text(s_lbl_link, "电台--");

    // Battery icon at the far right of the top bar: a bordered body with a
    // terminal cap, four fill segments and a small percentage/charging label.
    s_batt_box = lv_obj_create(top);
    lv_obj_set_pos(s_batt_box, 166, 5);
    lv_obj_set_size(s_batt_box, 22, 12);
    lv_obj_set_style_bg_color(s_batt_box, lv_color_hex(C_BG), 0);
    lv_obj_set_style_border_color(s_batt_box, lv_color_hex(C_DIM), 0);
    lv_obj_set_style_border_width(s_batt_box, 1, 0);
    lv_obj_set_style_radius(s_batt_box, 2, 0);
    lv_obj_set_style_pad_all(s_batt_box, 0, 0);
    for (int i = 0; i < 4; ++i) {
        s_batt_seg[i] = lv_obj_create(s_batt_box);
        lv_obj_set_pos(s_batt_seg[i], 2 + i * 5, 2);
        lv_obj_set_size(s_batt_seg[i], 3, 6);
        lv_obj_set_style_bg_color(s_batt_seg[i], lv_color_hex(C_AMBER), 0);
        lv_obj_set_style_border_width(s_batt_seg[i], 0, 0);
        lv_obj_set_style_radius(s_batt_seg[i], 0, 0);
        lv_obj_add_flag(s_batt_seg[i], LV_OBJ_FLAG_HIDDEN);
    }
    s_lbl_batt = make_label(top, &s_ui_font, C_DIM, 191, 2, 36);
    lv_label_set_text(s_lbl_batt, "--");
    // Hidden until the first valid gauge reading arrives.
    lv_obj_add_flag(s_batt_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_lbl_batt, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *freq_panel = lv_obj_create(s_main_scr);
    lv_obj_set_pos(freq_panel, 6, 30);
    lv_obj_set_size(freq_panel, 228, 68);
    lv_obj_set_style_bg_color(freq_panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_border_width(freq_panel, 0, 0);
    lv_obj_set_style_radius(freq_panel, 6, 0);
    lv_obj_set_style_pad_all(freq_panel, 0, 0);
    s_lbl_freq = make_label(freq_panel, &lv_font_montserrat_20, C_CYAN, 10, 6, 210);
    lv_label_set_text(s_lbl_freq, "-----.---");
    s_lbl_meta = make_label(freq_panel, &s_ui_font, C_DIM, 10, 42, 210);
    lv_label_set_text(s_lbl_meta, "模式 --  A 频道  步进 --");

    lv_obj_t *tx_panel = lv_obj_create(s_main_scr);
    lv_obj_set_pos(tx_panel, 6, 102);
    lv_obj_set_size(tx_panel, 228, 30);
    lv_obj_set_style_bg_color(tx_panel, lv_color_hex(C_PANEL2), 0);
    lv_obj_set_style_border_width(tx_panel, 0, 0);
    lv_obj_set_style_radius(tx_panel, 4, 0);
    lv_obj_set_style_pad_all(tx_panel, 0, 0);
    s_lbl_tx = make_label(tx_panel, &s_ui_font, C_GREEN, 8, 6, 110);
    lv_label_set_text(s_lbl_tx, "● 接收中");
    s_lbl_tx_time = make_label(tx_panel, &lv_font_montserrat_14, C_DIM, 120, 7, 100);
    lv_obj_set_style_text_align(s_lbl_tx_time, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text(s_lbl_tx_time, "00:00");

    // Five instrument rows: S / power / SWR / Vd / Id. The IC-7100 has no
    // spectrum output, so this area shows real CI-V meter readings instead.
    static const uint32_t meter_colors[5] = {C_GREEN, C_AMBER, C_CYAN, C_CYAN, C_AMBER};
    static const char *meter_names[5] = {"信号 S", "功率", "驻波", "电压", "电流"};
    lv_obj_t *rows[5];
    lv_obj_t **bars[5] = {&s_bar_s, &s_bar_pwr, &s_bar_swr, &s_bar_vd, &s_bar_id};
    lv_obj_t **labs[5] = {&s_lbl_s, &s_lbl_pwr, &s_lbl_swr, &s_lbl_vd, &s_lbl_id};
    for (int i = 0; i < 5; ++i) {
        rows[i] = lv_obj_create(s_main_scr);
        lv_obj_set_pos(rows[i], 6, 136 + i * 26);
        lv_obj_set_size(rows[i], 228, 24);
        lv_obj_set_style_bg_color(rows[i], lv_color_hex(C_PANEL), 0);
        lv_obj_set_style_border_width(rows[i], 0, 0);
        lv_obj_set_style_radius(rows[i], 3, 0);
        lv_obj_set_style_pad_all(rows[i], 0, 0);
        lv_obj_t *name = make_label(rows[i], &s_ui_font, C_DIM, 8, 4, 56);
        lv_label_set_text(name, meter_names[i]);
        *bars[i] = make_bar(rows[i], 66, 9, 106, 7);
        lv_obj_set_style_bg_color(*bars[i], lv_color_hex(meter_colors[i]), LV_PART_INDICATOR);
        *labs[i] = make_label(rows[i], &lv_font_montserrat_14, C_TEXT, 178, 5, 44);
        lv_obj_set_style_text_align(*labs[i], LV_TEXT_ALIGN_RIGHT, 0);
    }

    s_lbl_keys = make_label(s_main_scr, &s_ui_font, C_DIM, 8, 268, 224);
    lv_label_set_text(s_lbl_keys, "上键+:频道+  中键:频道-  下键:V/M");
    s_lbl_foot = make_label(s_main_scr, &s_ui_font, C_CYAN, 8, 290, 224);
    lv_label_set_text(s_lbl_foot, "长按中键发射  长按下键设置");

    lv_screen_load(s_main_scr);
}

// 网络收音机主页：与控制台主页互斥，显示当前电台与播放状态。
static void build_receiver_screen(void)
{
    s_receiver_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_receiver_scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_pad_all(s_receiver_scr, 0, 0);
    lv_obj_set_style_border_width(s_receiver_scr, 0, 0);

    lv_obj_t *top = lv_obj_create(s_receiver_scr);
    lv_obj_set_pos(top, 6, 4);
    lv_obj_set_size(top, 228, 22);
    lv_obj_set_style_bg_color(top, lv_color_hex(C_PANEL2), 0);
    lv_obj_set_style_border_width(top, 0, 0);
    lv_obj_set_style_radius(top, 4, 0);
    lv_obj_set_style_pad_all(top, 0, 0);
    s_lbl_rx_title = make_label(top, &s_ui_font, C_AMBER, 6, 2, 216);
    lv_label_set_text(s_lbl_rx_title, "网络收音机");

    lv_obj_t *idx_panel = lv_obj_create(s_receiver_scr);
    lv_obj_set_pos(idx_panel, 6, 32);
    lv_obj_set_size(idx_panel, 228, 40);
    lv_obj_set_style_bg_color(idx_panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_border_width(idx_panel, 0, 0);
    lv_obj_set_style_radius(idx_panel, 6, 0);
    lv_obj_set_style_pad_all(idx_panel, 0, 0);
    // 该行文本含中文"台"字，必须用带中文字形的字库字体，
    // 否则 montserrat 无对应字形会渲染成"口"。
    s_lbl_rx_index = make_label(idx_panel, &s_ui_font, C_CYAN, 12, 8, 200);
    lv_label_set_text(s_lbl_rx_index, "-- / -- 台");

    lv_obj_t *name_panel = lv_obj_create(s_receiver_scr);
    lv_obj_set_pos(name_panel, 6, 78);
    lv_obj_set_size(name_panel, 228, 76);
    lv_obj_set_style_bg_color(name_panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_border_width(name_panel, 0, 0);
    lv_obj_set_style_radius(name_panel, 6, 0);
    lv_obj_set_style_pad_all(name_panel, 0, 0);
    s_lbl_rx_group = make_label(name_panel, &s_ui_font, C_DIM, 10, 6, 208);
    lv_label_set_text(s_lbl_rx_group, "分组 --");
    s_lbl_rx_name = make_label(name_panel, &s_ui_font, C_TEXT, 10, 30, 208);
    lv_label_set_text(s_lbl_rx_name, "未播放");
    s_lbl_rx_state = make_label(name_panel, &s_ui_font, C_GREEN, 10, 54, 208);
    lv_label_set_text(s_lbl_rx_state, "待机");

    lv_obj_t *info_panel = lv_obj_create(s_receiver_scr);
    lv_obj_set_pos(info_panel, 6, 160);
    lv_obj_set_size(info_panel, 228, 30);
    lv_obj_set_style_bg_color(info_panel, lv_color_hex(C_PANEL2), 0);
    lv_obj_set_style_border_width(info_panel, 0, 0);
    lv_obj_set_style_radius(info_panel, 4, 0);
    lv_obj_set_style_pad_all(info_panel, 0, 0);
    s_lbl_rx_info = make_label(info_panel, &s_ui_font, C_DIM, 8, 7, 212);
    lv_label_set_text(s_lbl_rx_info, "-- Hz  -- ch  -- kbps");

    lv_obj_t *vol_row = lv_obj_create(s_receiver_scr);
    lv_obj_set_pos(vol_row, 6, 196);
    lv_obj_set_size(vol_row, 228, 24);
    lv_obj_set_style_bg_color(vol_row, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_border_width(vol_row, 0, 0);
    lv_obj_set_style_radius(vol_row, 3, 0);
    lv_obj_set_style_pad_all(vol_row, 0, 0);
    lv_obj_t *vol_name = make_label(vol_row, &s_ui_font, C_DIM, 8, 4, 56);
    lv_label_set_text(vol_name, "音量");
    s_bar_rx_vol = make_bar(vol_row, 66, 9, 106, 7);
    lv_obj_set_style_bg_color(s_bar_rx_vol, lv_color_hex(C_AMBER), LV_PART_INDICATOR);
    s_lbl_rx_vol = make_label(vol_row, &lv_font_montserrat_14, C_TEXT, 178, 5, 44);
    lv_obj_set_style_text_align(s_lbl_rx_vol, LV_TEXT_ALIGN_RIGHT, 0);

    s_lbl_rx_keys = make_label(s_receiver_scr, &s_ui_font, C_DIM, 8, 268, 224);
    lv_label_set_text(s_lbl_rx_keys, "上/中短按:频道±  长按:音量±");
    s_lbl_rx_foot = make_label(s_receiver_scr, &s_ui_font, C_CYAN, 8, 290, 224);
    lv_label_set_text(s_lbl_rx_foot, "OK短按:播放/暂停  长按:返回控制台");
}

static void refresh_receiver(void)
{
    radio_status_t st;
    radio_app_get_status(&st);
    char buf[96];

    snprintf(buf, sizeof(buf), "%u / %u 台",
             (unsigned)(st.index + 1), (unsigned)radio_app_station_count());
    lv_label_set_text(s_lbl_rx_index, buf);

    lv_label_set_text(s_lbl_rx_group, st.group[0] ? st.group : "分组 --");
    lv_label_set_text(s_lbl_rx_name, st.name[0] ? st.name : "未播放");

    const char *state_text = "待机";
    uint32_t color = C_DIM;
    if (st.paused) {
        state_text = "已暂停";
        color = C_AMBER;
    } else {
        switch (st.state) {
            case RADIO_PLAY_CONNECTING: state_text = "连接中…"; color = C_AMBER; break;
            case RADIO_PLAYING:         state_text = "● 播放中";  color = C_GREEN; break;
            case RADIO_PLAY_ERROR:      state_text = "播放失败";  color = C_RED;   break;
            default: break;
        }
    }
    lv_obj_set_style_text_color(s_lbl_rx_state, lv_color_hex(color), 0);
    lv_label_set_text(s_lbl_rx_state, state_text);

    if (st.sample_rate > 0) {
        snprintf(buf, sizeof(buf), "%u Hz  %u ch  %u kbps",
                 (unsigned)st.sample_rate, (unsigned)st.channels,
                 (unsigned)st.bitrate_kbps);
    } else {
        snprintf(buf, sizeof(buf), "-- Hz  -- ch  -- kbps");
    }
    lv_label_set_text(s_lbl_rx_info, buf);

    const uint8_t vol = radio_app_get_volume();
    lv_bar_set_value(s_bar_rx_vol, vol, LV_ANIM_OFF);
    snprintf(buf, sizeof(buf), "%u %%", (unsigned)vol);
    lv_label_set_text(s_lbl_rx_vol, buf);
}

static void build_settings_screen(void)
{
    s_settings_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_settings_scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_pad_all(s_settings_scr, 0, 0);
    lv_obj_set_style_border_width(s_settings_scr, 0, 0);

    lv_obj_t *panel = lv_obj_create(s_settings_scr);
    lv_obj_set_pos(panel, 12, 46);
    lv_obj_set_size(panel, 216, 190);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_radius(panel, 6, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);

    s_lbl_setting_title = make_label(panel, &s_ui_font, C_CYAN, 14, 14, 190);
    lv_label_set_text(s_lbl_setting_title, "设置 1/12");
    s_lbl_setting_value = make_label(panel, &lv_font_montserrat_20, C_TEXT, 14, 54, 190);
    lv_label_set_text(s_lbl_setting_value, "-");
    s_lbl_setting_hint = make_label(panel, &s_ui_font, C_DIM, 14, 110, 190);
    lv_label_set_text(s_lbl_setting_hint, "");
    s_lbl_setting_help = make_label(s_settings_scr, &s_ui_font, C_DIM, 12, 252, 216);
    lv_label_set_text(s_lbl_setting_help,
                      "上键: 数值加减\n下键短按: 下一项\n下键双击: 上一项\n下键长按: 返回");
}

// A value label with circular scrolling for long text (SSID/password/host).
static lv_obj_t *make_scroll_value(lv_obj_t *parent, uint32_t color, int y, int w)
{
    lv_obj_t *label = make_label(parent, &s_ui_font, color, 66, y, w);
    lv_label_set_long_mode(label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(label, w);
    return label;
}

static void build_network_screen(void)
{
    s_network_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_network_scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_pad_all(s_network_scr, 0, 0);
    lv_obj_set_style_border_width(s_network_scr, 0, 0);

    make_label(s_network_scr, &s_ui_font, C_CYAN, 12, 12, 216);
    lv_label_set_text(lv_obj_get_child(s_network_scr, 0), "网络信息与配网");

    lv_obj_t *panel = lv_obj_create(s_network_scr);
    lv_obj_set_pos(panel, 10, 44);
    lv_obj_set_size(panel, 220, 236);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_radius(panel, 6, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);

    const char *names[] = {"网络", "电台", "本机IP", "Wi-Fi", "密码", "电台IP", "端口", "地址码", "波特率"};
    for (int i = 0; i < 9; ++i) {
        make_label(panel, &s_ui_font, C_DIM, 8, 6 + i * 25, 54);
        lv_label_set_text(lv_obj_get_child(panel, i), names[i]);
    }
    s_lbl_net_status = make_label(panel, &s_ui_font, C_GREEN, 66, 6, 146);
    s_lbl_rig_status = make_label(panel, &s_ui_font, C_GREEN, 66, 31, 146);
    s_lbl_net_ip     = make_label(panel, &s_ui_font, C_CYAN, 66, 56, 146);
    s_lbl_net_ssid   = make_scroll_value(panel, C_TEXT, 81, 146);
    s_lbl_net_wpass  = make_scroll_value(panel, C_AMBER, 106, 146);
    s_lbl_net_host   = make_scroll_value(panel, C_TEXT, 131, 146);
    s_lbl_net_port   = make_label(panel, &lv_font_montserrat_14, C_TEXT, 66, 156, 146);
    s_lbl_net_addr   = make_label(panel, &lv_font_montserrat_14, C_TEXT, 66, 181, 146);
    s_lbl_net_baud   = make_label(panel, &lv_font_montserrat_14, C_TEXT, 66, 206, 146);

    s_lbl_net_foot = make_label(s_network_scr, &s_ui_font, C_CYAN, 12, 292, 216);
    lv_label_set_text(s_lbl_net_foot, "下键短按: 重新开启配网热点  长按: 返回");
}

static void draw_canvas(void)
{
    const lv_color_t grid = lv_color_hex(C_GRID);
    // Top strip: live 64-bin spectrum stretched to SPEC_W columns.
    for (int x = 0; x < SPEC_W; ++x) {
        const int bin = x * APP_WF_BINS / SPEC_W;
        const int value = s_bins[bin];
        const int height = value * SPEC_HISTORY_TOP / 256;
        for (int y = 0; y < SPEC_HISTORY_TOP; ++y) {
            const int row = SPEC_HISTORY_TOP - 1 - y;
            s_canvas_buf[row * SPEC_W + x] = y < height ? s_heat[value] : grid;
        }
    }
    // Bottom strip: scrolling waterfall, newest line at the top. age 0 is the
    // newest row in the ring buffer, so age grows as we move down the screen.
    for (int row = 0; row < APP_WF_ROWS && row < SPEC_H - SPEC_HISTORY_TOP; ++row) {
        const uint8_t *hist = app_waterfall_row(&s_waterfall, (uint16_t)row);
        if (hist == NULL) break;
        for (int x = 0; x < SPEC_W; ++x) {
            const int bin = x * APP_WF_BINS / SPEC_W;
            s_canvas_buf[(SPEC_HISTORY_TOP + row) * SPEC_W + x] = s_heat[hist[bin]];
        }
    }
    lv_obj_invalidate(s_canvas);
}

static const char *mode_name(uint8_t code)
{
    for (size_t i = 0; i < MODE_COUNT; ++i) {
        if (MODES[i].code == code) return MODES[i].name;
    }
    return "自定义";
}

static void refresh_battery(void)
{
    const bool present = s_batt_present;
    const int soc = batt_soc_percent(s_batt_soc);
    const int bars = batt_soc_bars(s_batt_soc);
    const bool charging = s_batt_charging;
    // Amber backlight like a classic shortwave radio dial; charging uses cyan
    // and a low cell switches to red so the state reads at a glance.
    const uint32_t fill_color = !present ? C_GRID
                              : charging ? C_CYAN
                              : (bars <= 1 ? C_RED : C_AMBER);

    // Hide the whole icon when the gauge is absent, so no false 0% is shown.
    if (lv_obj_has_flag(s_batt_box, LV_OBJ_FLAG_HIDDEN) && !present) return;
    lv_obj_clear_flag(s_batt_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_border_color(s_batt_box,
                                  lv_color_hex(present ? C_DIM : C_GRID), 0);
    for (int i = 0; i < 4; ++i) {
        if (i < bars) {
            lv_obj_clear_flag(s_batt_seg[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_color(s_batt_seg[i], lv_color_hex(fill_color), 0);
        } else {
            lv_obj_add_flag(s_batt_seg[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (!present) {
        lv_obj_add_flag(s_lbl_batt, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_clear_flag(s_lbl_batt, LV_OBJ_FLAG_HIDDEN);
    if (charging) {
        lv_obj_set_style_text_color(s_lbl_batt, lv_color_hex(C_CYAN), 0);
        lv_label_set_text(s_lbl_batt, "充电");
    } else {
        lv_obj_set_style_text_color(s_lbl_batt,
                                    lv_color_hex(bars <= 1 ? C_RED : C_AMBER), 0);
        char pct[8];
        snprintf(pct, sizeof(pct), "%u%%", (unsigned)soc);
        lv_label_set_text(s_lbl_batt, pct);
    }
}

static void refresh_main(void)
{
    const app_status_t st = s_status;
    char buf[80];

    refresh_battery();

    if (s_has_status) {
        snprintf(buf, sizeof(buf), "%u.%03u.%02u",
                 (unsigned)(st.freq_hz / 1000000U),
                 (unsigned)((st.freq_hz / 1000U) % 1000U),
                 (unsigned)((st.freq_hz / 10U) % 100U));
        lv_label_set_text(s_lbl_freq, buf);

        if (s_mem_mode) {
            snprintf(buf, sizeof(buf), "M-%c-%02u  %s",
                     (char)('A' + (s_mem_bank - 1U)), (unsigned)s_mem_ch,
                     mode_name(st.mode_code));
        } else {
            snprintf(buf, sizeof(buf), "模式 %s  %c 频道  步进 %u Hz",
                     mode_name(st.mode_code), s_channel_b ? 'B' : 'A',
                     (unsigned)s_cfg.step_hz);
        }
        lv_label_set_text(s_lbl_meta, buf);

        // Wi-Fi network indicator.
        switch (st.net) {
            case APP_NET_CONNECTED:
                lv_obj_set_style_text_color(s_lbl_net, lv_color_hex(C_GREEN), 0);
                lv_label_set_text(s_lbl_net, "网络已连");
                break;
            case APP_NET_PROVISIONING:
                lv_obj_set_style_text_color(s_lbl_net, lv_color_hex(C_AMBER), 0);
                lv_label_set_text(s_lbl_net, "网络配网");
                break;
            case APP_NET_CONNECTING:
                lv_obj_set_style_text_color(s_lbl_net, lv_color_hex(C_AMBER), 0);
                lv_label_set_text(s_lbl_net, "网络连接");
                break;
            case APP_NET_ERROR:
                lv_obj_set_style_text_color(s_lbl_net, lv_color_hex(C_RED), 0);
                lv_label_set_text(s_lbl_net, "网络异常");
                break;
            default:
                lv_obj_set_style_text_color(s_lbl_net, lv_color_hex(C_DIM), 0);
                lv_label_set_text(s_lbl_net, "网络未连");
                break;
        }

        // Radio CI-V link indicator, independent of Wi-Fi.
        switch (st.link) {
            case APP_LINK_READY:
                lv_obj_set_style_text_color(s_lbl_link, lv_color_hex(C_GREEN), 0);
                lv_label_set_text(s_lbl_link, "电台已连");
                break;
            case APP_LINK_CONNECTING:
                lv_obj_set_style_text_color(s_lbl_link, lv_color_hex(C_AMBER), 0);
                lv_label_set_text(s_lbl_link, "电台连接");
                break;
            case APP_LINK_ERROR:
                lv_obj_set_style_text_color(s_lbl_link, lv_color_hex(C_RED), 0);
                lv_label_set_text(s_lbl_link, "电台异常");
                break;
            default:
                lv_obj_set_style_text_color(s_lbl_link, lv_color_hex(C_DIM), 0);
                lv_label_set_text(s_lbl_link, "电台未连");
                break;
        }

        if (st.ptt) {
            lv_obj_set_style_text_color(s_lbl_tx, lv_color_hex(C_RED), 0);
            lv_label_set_text(s_lbl_tx, "● 正在发射");
            const uint32_t sec = st.tx_ms / 1000U;
            snprintf(buf, sizeof(buf), "%02u:%02u",
                     (unsigned)(sec / 60U), (unsigned)(sec % 60U));
            lv_label_set_text(s_lbl_tx_time, buf);
        } else {
            lv_obj_set_style_text_color(s_lbl_tx, lv_color_hex(C_GREEN), 0);
            lv_label_set_text(s_lbl_tx, "● 接收中");
            snprintf(buf, sizeof(buf), "%02u:%02u",
                     (unsigned)(st.tx_ms / 60000U), (unsigned)((st.tx_ms / 1000U) % 60U));
            lv_label_set_text(s_lbl_tx_time, buf);
        }

        if (st.s_value < 0) {
            lv_bar_set_value(s_bar_s, 0, LV_ANIM_OFF);
            lv_label_set_text(s_lbl_s, "--");
        } else {
            // S0..S9 = 0..90 on the bar; S9+60 = 100.
            const int s_bar = st.s_value <= 9 ? st.s_value * 10
                                              : 90 + (st.s_value - 9) * 2;
            lv_bar_set_value(s_bar_s, s_bar, LV_ANIM_OFF);
            if (st.s_value <= 9) {
                snprintf(buf, sizeof(buf), "S%u", (unsigned)st.s_value);
            } else {
                snprintf(buf, sizeof(buf), "S9+%u",
                         (unsigned)((st.s_value - 9) * 10));
            }
            lv_label_set_text(s_lbl_s, buf);
        }

        lv_bar_set_value(s_bar_pwr, st.power_percent < 0 ? 0 : st.power_percent, LV_ANIM_OFF);
        if (st.power_percent < 0) snprintf(buf, sizeof(buf), "--");
        else snprintf(buf, sizeof(buf), "%u%%", (unsigned)st.power_percent);
        lv_label_set_text(s_lbl_pwr, buf);

        const int swr = st.swr_x10;
        lv_bar_set_value(s_bar_swr, swr < 0 ? 0 : (swr > 100 ? 100 : swr), LV_ANIM_OFF);
        if (swr < 0) snprintf(buf, sizeof(buf), "--");
        else snprintf(buf, sizeof(buf), "%u.%u", (unsigned)(swr / 10), (unsigned)(swr % 10));
        lv_label_set_text(s_lbl_swr, buf);

        // Supply voltage: 0..16 V mapped to 0..100 on the bar.
        if (st.vd_x10 < 0) {
            lv_bar_set_value(s_bar_vd, 0, LV_ANIM_OFF);
            lv_label_set_text(s_lbl_vd, "--");
        } else {
            lv_bar_set_value(s_bar_vd, (int)(st.vd_x10 * 100 / 160), LV_ANIM_OFF);
            snprintf(buf, sizeof(buf), "%u.%uV", (unsigned)(st.vd_x10 / 10),
                     (unsigned)(st.vd_x10 % 10));
            lv_label_set_text(s_lbl_vd, buf);
        }
        // Drain current: 0..3 A mapped to 0..100 on the bar.
        if (st.id_x10 < 0) {
            lv_bar_set_value(s_bar_id, 0, LV_ANIM_OFF);
            lv_label_set_text(s_lbl_id, "--");
        } else {
            lv_bar_set_value(s_bar_id, (int)(st.id_x10 * 100 / 30), LV_ANIM_OFF);
            snprintf(buf, sizeof(buf), "%u.%uA", (unsigned)(st.id_x10 / 10),
                     (unsigned)(st.id_x10 % 10));
            lv_label_set_text(s_lbl_id, buf);
        }

        if (s_muted) lv_label_set_text(s_lbl_keys, "接收已静音 · 长按中键发射");
        else if (s_mem_mode) lv_label_set_text(s_lbl_keys, "上键:频+ 双击:组  中键:频-  下键:V/M");
        else lv_label_set_text(s_lbl_keys, "上键+:频道+  中键:频道-  下键:V/M");
    }

    if (s_provisioning && s_has_status && st.net == APP_NET_PROVISIONING) {
        char ap[64];
        snprintf(ap, sizeof(ap), "连接热点 %s 配网", (const char *)s_provision_ssid);
        lv_label_set_text(s_lbl_foot, ap);
    } else if (s_toast_until_us > 0 && esp_timer_get_time() < s_toast_until_us) {
        lv_label_set_text(s_lbl_foot, (const char *)s_toast);
    } else {
        lv_label_set_text(s_lbl_foot, "长按中键发射  长按下键设置");
    }
}

static void refresh_settings(void)
{
    char buf[160];
    // 标题必须带项目名：之前只显示"设置 3/12"，用户只能靠值去猜这一项是什么，
    // setting_name() 定义了却从未被调用。
    snprintf(buf, sizeof(buf), "设置 %u/%u  %s",
             (unsigned)s_setting_index + 1, (unsigned)SET_COUNT,
             setting_name(s_setting_index));
    lv_label_set_text(s_lbl_setting_title, buf);
    setting_value(s_setting_index, buf, sizeof(buf));
    // Values can contain Chinese (on/off, channel, side-key actions, network),
    // so always use the CJK-capable font; it also covers the ASCII glyphs.
    lv_obj_set_style_text_font(s_lbl_setting_value, &s_ui_font, 0);
    lv_label_set_text(s_lbl_setting_value, buf);
    const char *hint = "";
    switch (s_setting_index) {
        case SET_APP_MODE:
            // 12/12 是"切换到另一个程序"，方向随当前所在程序变化。
            // 收音机里还写"进入收音机"会让人以为没生效。
            hint = radio_app_is_receiver()
                 ? "上键:切回 IC-7100 控制台\n两程序严格互斥"
                 : "上键:进入网络收音机\n两程序严格互斥";
            break;
        case SET_PROVISION:
            if (app_provision_active()) {
                // 热点开着就必须把名称、密码、配网地址都摆在屏幕上，
                // 否则用户只能靠记忆去连热点。
                snprintf(buf, sizeof(buf),
                         "热点 %s\n密码 %s\n浏览器开 %s\n上键:关闭热点",
                         APP_PROVISION_AP_SSID, APP_PROVISION_AP_PASS,
                         APP_PROVISION_AP_URL);
                lv_label_set_text(s_lbl_setting_hint, buf);
                return;
            }
            hint = "上键:开启配网热点\n开启后显示名称与密码";
            break;
        case SET_MODE:
            hint = "CI-V 模式字节，双击回退";
            break;
        case SET_STEP:
            hint = "主界面上键加减的调谐步进";
            break;
        case SET_POWER:
            hint = "发射功率百分比";
            break;
        case SET_NR:
            hint = "电台降噪开关";
            break;
        case SET_VM_MODE:
            hint = "下键短按切换 V 频率 / M 记忆模式";
            break;
        case SET_MEM_BANK:
            hint = "电台原生记忆组 A-E，双击上键切换";
            break;
        case SET_VOLUME:
            hint = "耳机/扬声器音量";
            break;
        case SET_SIDE_UP:
            hint = "当前未使用";
            break;
        case SET_SIDE_OK:
            hint = "V模式主界面下键双击执行此功能";
            break;
        case SET_NETWORK: {
            const char *net = "未连接";
            const char *link = "未连接";
            if (s_has_status) {
                switch (s_status.net) {
                    case APP_NET_CONNECTED: net = "网络已连"; break;
                    case APP_NET_PROVISIONING: net = "配网中"; break;
                    case APP_NET_CONNECTING: net = "连接中"; break;
                    case APP_NET_ERROR: net = "网络异常"; break;
                    default: break;
                }
                switch (s_status.link) {
                    case APP_LINK_READY: link = "电台已连"; break;
                    case APP_LINK_CONNECTING: link = "连接中"; break;
                    case APP_LINK_ERROR: link = "电台异常"; break;
                    default: break;
                }
            }
            snprintf(buf, sizeof(buf), "%s · %s\nIP %s\nWi-Fi %s\n电台 %s:%u",
                     net, link,
                     (s_has_status && s_status.ip[0]) ? s_status.ip : "未获取",
                     s_cfg.wifi_ssid[0] ? s_cfg.wifi_ssid : "未配网",
                     s_cfg.radio_host[0] ? s_cfg.radio_host : "未设置",
                     (unsigned)s_cfg.radio_port);
            lv_label_set_text(s_lbl_setting_hint, buf);
            return; // buf already holds the hint.
        }
        default:
            break;
    }
    lv_label_set_text(s_lbl_setting_hint, hint);
}

static void refresh_network(void)
{
    const char *net = "未连接";
    lv_color_t net_color = lv_color_hex(C_DIM);
    const char *link = "未连接";
    lv_color_t link_color = lv_color_hex(C_DIM);
    if (s_has_status) {
        switch (s_status.net) {
            case APP_NET_CONNECTED:
                net = "已连接"; net_color = lv_color_hex(C_GREEN); break;
            case APP_NET_PROVISIONING:
                net = "配网中"; net_color = lv_color_hex(C_AMBER); break;
            case APP_NET_CONNECTING:
                net = "连接中"; net_color = lv_color_hex(C_AMBER); break;
            case APP_NET_ERROR:
                net = "连接异常"; net_color = lv_color_hex(C_RED); break;
            default: break;
        }
        switch (s_status.link) {
            case APP_LINK_READY:
                link = "已连接"; link_color = lv_color_hex(C_GREEN); break;
            case APP_LINK_CONNECTING:
                link = "连接中"; link_color = lv_color_hex(C_AMBER); break;
            case APP_LINK_ERROR:
                link = "连接异常"; link_color = lv_color_hex(C_RED); break;
            default: break;
        }
    }
    lv_obj_set_style_text_color(s_lbl_net_status, net_color, 0);
    lv_label_set_text(s_lbl_net_status, net);
    lv_obj_set_style_text_color(s_lbl_rig_status, link_color, 0);
    lv_label_set_text(s_lbl_rig_status, link);

    lv_label_set_text(s_lbl_net_ip,
                      (s_has_status && s_status.ip[0]) ? s_status.ip : "(未获取)");

    // Scrolling labels: empty values get a short placeholder so the scroll
    // engine has stable content; long values scroll automatically.
    lv_label_set_text(s_lbl_net_ssid,
                      s_cfg.wifi_ssid[0] ? s_cfg.wifi_ssid : "(未设置)");
    lv_label_set_text(s_lbl_net_wpass,
                      s_cfg.wifi_pass[0] ? s_cfg.wifi_pass : "(空)");
    lv_label_set_text(s_lbl_net_host,
                      s_cfg.radio_host[0] ? s_cfg.radio_host : "(未设置)");

    char buf[32];
    snprintf(buf, sizeof(buf), "%u", (unsigned)s_cfg.radio_port);
    lv_label_set_text(s_lbl_net_port, buf);
    snprintf(buf, sizeof(buf), "0x%02X", (unsigned)s_cfg.civ_addr);
    lv_label_set_text(s_lbl_net_addr, buf);
    snprintf(buf, sizeof(buf), "%u", (unsigned)s_cfg.radio_baud);
    lv_label_set_text(s_lbl_net_baud, buf);
}

// Read the fuel gauge at a modest rate. I2C reads are cheap but this keeps the
// LVGL tick light and avoids flicker from a gauge mid-recalculation.
static void ui_poll_battery(void)
{
    const int mv = bsp_battery_mv();
    if (mv < 0) {
        // A transient read failure keeps the last known SOC/charging state.
        return;
    }
    s_batt_present = true;
    s_batt_mv = mv;
    const int soc = bsp_battery_soc();
    if (soc >= 0) s_batt_soc = soc;
    // Voltage-based approximation; failure (-1) would already have returned.
    s_batt_charging = batt_charging_update(mv, s_batt_charging);
}

static void ui_tick_cb(lv_timer_t *timer)
{
    (void)timer;
    ++s_ui_ticks;
    // 松手停发被另一颗键"挂住"超过 2s：不再等 ADC 确认，强制停发。
    // 单键抖动的判定时间远小于这个值，不会误伤正常发射。
    if (s_ptt_release_pending && s_ptt_release_us > 0 &&
        esp_timer_get_time() - s_ptt_release_us > 2000000LL) {
        clear_ptt();
    }
    // Periodic battery read: the gauge updates slowly, so sample every 2 s.
    if ((s_ui_ticks % 20U) == 1U) ui_poll_battery();

    // 收音机模式有独立主页；设置/网络页在两种模式下都能打开。
    lv_obj_t *home = radio_app_is_receiver() ? s_receiver_scr : s_main_scr;
    lv_obj_t *target = home;
    if (s_network_open) target = s_network_scr;
    else if (s_settings_open) target = s_settings_scr;
    if (lv_screen_active() != target) lv_screen_load(target);

    // 页面切换与按键反馈每 tick 检查；仪表/文本 200ms 刷新一次即可。
    // 100ms 全量重绘叠加 MP3 解码与收流，会把单核 IDLE 挤到饿死（真机 TWDT 刷屏）。
    if (s_network_open) refresh_network();
    else if (s_settings_open) refresh_settings();
    else if ((s_ui_ticks & 1U) == 0U) {
        if (radio_app_is_receiver()) refresh_receiver();
        else refresh_main();
    }
}

esp_err_t app_ui_init(void)
{
    // Writable wrapper: use the full-coverage subset first, fall back to
    // Montserrat for any glyph outside it (e.g. future symbols).
    s_ui_font = app_font_cjk_16;
    s_ui_font.fallback = &lv_font_montserrat_14;

    app_config_get(&s_cfg);
    // Restore the last memory bank/channel so the display matches the rig
    // state before any CI-V reply arrives (CI-V cannot read it back).
    app_config_get_mem_selection((uint8_t *)&s_mem_bank, (uint8_t *)&s_mem_ch);
    app_waterfall_init(&s_waterfall);
    build_heat_table();
    // Sample the gauge once so the battery icon is populated on first frame.
    ui_poll_battery();

    if (!bsp_lvgl_lock(2000)) return ESP_ERR_TIMEOUT;
    build_main_screen();
    build_receiver_screen();
    build_settings_screen();
    build_network_screen();
    lv_timer_create(ui_tick_cb, 100, NULL);
    bsp_lvgl_unlock();

    ESP_LOGI(TAG, "IC-7100 控制台界面已初始化");
    return ESP_OK;
}

void app_ui_set_status(const app_status_t *status)
{
    if (status == NULL) return;
    s_status = *status;
    s_has_status = true;
    if (status->net == APP_NET_PROVISIONING) {
        // Ensure the AP hint is shown even when provisioning was entered from
        // the settings page rather than at boot.
        snprintf((char *)s_provision_ssid, sizeof(s_provision_ssid), "%s", APP_PROVISION_AP_SSID);
        s_provisioning = true;
    }
}

void app_ui_set_spectrum(const uint8_t bins[APP_WF_BINS])
{
    if (bins == NULL) return;
    memcpy((void *)s_bins, bins, APP_WF_BINS);
    s_has_spectrum = true;
}

void app_ui_set_provisioning(const char *ssid)
{
    if (ssid == NULL) ssid = APP_PROVISION_AP_SSID;
    snprintf((char *)s_provision_ssid, sizeof(s_provision_ssid), "%s", ssid);
    s_provisioning = true;
}

void app_ui_toast(const char *message)
{
    if (message == NULL) return;
    snprintf((char *)s_toast, sizeof(s_toast), "%s", message);
    s_toast_until_us = esp_timer_get_time() + 2500000;
}

void app_ui_refresh_config(void)
{
    app_config_get(&s_cfg);
}
