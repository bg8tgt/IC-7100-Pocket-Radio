// app_config.c - bounded NVS storage; passwords are never logged.
#include "app_config.h"

#include "icom_protocol.h"
#include "nvs.h"
#include <stdio.h>
#include <string.h>

#define NVS_NAMESPACE "icom7100"

static const char *TAG = "app_config";
static app_config_t s_cfg;
static bool s_loaded;

static void copy_in(char *dst, size_t dst_len, const char *src)
{
    if (dst_len == 0) return;
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    snprintf(dst, dst_len, "%s", src);
}

static void set_defaults(void)
{
    memset(&s_cfg, 0, sizeof(s_cfg));
    // Wi-Fi credentials are not bundled: set them on the provisioning page.
    // Saved NVS values override these empty defaults on every boot.
    s_cfg.wifi_ssid[0] = '\0';
    s_cfg.wifi_pass[0] = '\0';
    // Address of the IC-7100 serial server on your LAN; set on the provisioning page.
    snprintf(s_cfg.radio_host, sizeof(s_cfg.radio_host), "%s", "192.168.1.100");
    s_cfg.radio_port = ICOM_PASSTHROUGH_PORT;
    s_cfg.civ_addr = ICOM_CIV_ADDR_7100;
    s_cfg.radio_baud = 19200U;
    s_cfg.ch_a_hz = 438560000U;
    s_cfg.ch_b_hz = 145500000U;
    s_cfg.ch_a_mode = 0x05; // FM
    s_cfg.ch_b_mode = 0x05;
    s_cfg.step_hz = 10000U;
    s_cfg.tx_power = 50U;
    s_cfg.side_up = APP_SIDE_MODE;
    s_cfg.side_ok = APP_SIDE_STEP;
    s_cfg.volume = 60U;
    s_cfg.nr_on = false;
}

static esp_err_t get_str(nvs_handle_t h, const char *key, char *dst, size_t len)
{
    size_t actual = len;
    esp_err_t err = nvs_get_str(h, key, dst, &actual);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        // Keep the factory preset in dst when the key is absent. Clearing it
        // here would erase preset Wi-Fi/radio credentials on a fresh device.
        return ESP_OK;
    }
    return err;
}

static uint32_t get_u32_or(nvs_handle_t h, const char *key, uint32_t fallback)
{
    uint32_t v = fallback;
    if (nvs_get_u32(h, key, &v) != ESP_OK) return fallback;
    return v;
}

static uint8_t get_u8_or(nvs_handle_t h, const char *key, uint8_t fallback)
{
    uint8_t v = fallback;
    if (nvs_get_u8(h, key, &v) != ESP_OK) return fallback;
    return v;
}

esp_err_t app_config_init(void)
{
    if (s_loaded) return ESP_OK;
    set_defaults();

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        s_loaded = true;
        return ESP_OK;
    }
    if (err != ESP_OK) return err;

    get_str(h, "wifi_ssid", s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid));
    get_str(h, "wifi_pass", s_cfg.wifi_pass, sizeof(s_cfg.wifi_pass));
    get_str(h, "radio_host", s_cfg.radio_host, sizeof(s_cfg.radio_host));
    get_str(h, "radio_user", s_cfg.radio_user, sizeof(s_cfg.radio_user));
    get_str(h, "radio_pass", s_cfg.radio_pass, sizeof(s_cfg.radio_pass));
    s_cfg.radio_port = (uint16_t)get_u32_or(h, "radio_port", s_cfg.radio_port);
    s_cfg.civ_addr = (uint8_t)get_u32_or(h, "civ_addr", s_cfg.civ_addr);
    s_cfg.radio_baud = (uint16_t)get_u32_or(h, "radio_baud", s_cfg.radio_baud);
    s_cfg.ch_a_hz = get_u32_or(h, "ch_a_hz", s_cfg.ch_a_hz);
    s_cfg.ch_b_hz = get_u32_or(h, "ch_b_hz", s_cfg.ch_b_hz);
    s_cfg.ch_a_mode = get_u8_or(h, "ch_a_mode", s_cfg.ch_a_mode);
    s_cfg.ch_b_mode = get_u8_or(h, "ch_b_mode", s_cfg.ch_b_mode);
    s_cfg.step_hz = get_u32_or(h, "step_hz", s_cfg.step_hz);
    s_cfg.tx_power = get_u8_or(h, "tx_power", s_cfg.tx_power);
    s_cfg.side_up = get_u8_or(h, "side_up", s_cfg.side_up);
    s_cfg.side_ok = get_u8_or(h, "side_ok", s_cfg.side_ok);
    s_cfg.volume = get_u8_or(h, "volume", s_cfg.volume);
    s_cfg.nr_on = get_u8_or(h, "nr_on", 0) != 0;
    nvs_close(h);

    s_loaded = true;
    return ESP_OK;
}

void app_config_get(app_config_t *cfg)
{
    if (cfg == NULL) return;
    if (!s_loaded) set_defaults();
    *cfg = s_cfg;
}

bool app_config_wifi_ready(void)
{
    return s_cfg.wifi_ssid[0] != '\0';
}

bool app_config_radio_ready(void)
{
    // CI-V TCP passthrough needs only an IP address; no login credentials.
    return s_cfg.radio_host[0] != '\0';
}

static esp_err_t open_rw(nvs_handle_t *h)
{
    if (!s_loaded) return ESP_ERR_INVALID_STATE;
    return nvs_open(NVS_NAMESPACE, NVS_READWRITE, h);
}

esp_err_t app_config_save_wifi(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    esp_err_t err = open_rw(&h);
    if (err != ESP_OK) return err;
    copy_in(s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid), ssid);
    copy_in(s_cfg.wifi_pass, sizeof(s_cfg.wifi_pass), pass);
    err = nvs_set_str(h, "wifi_ssid", s_cfg.wifi_ssid);
    if (err == ESP_OK) err = nvs_set_str(h, "wifi_pass", s_cfg.wifi_pass);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t app_config_save_radio(const char *host, const char *user,
                                const char *pass, uint16_t port)
{
    nvs_handle_t h;
    esp_err_t err = open_rw(&h);
    if (err != ESP_OK) return err;
    copy_in(s_cfg.radio_host, sizeof(s_cfg.radio_host), host);
    copy_in(s_cfg.radio_user, sizeof(s_cfg.radio_user), user);
    copy_in(s_cfg.radio_pass, sizeof(s_cfg.radio_pass), pass);
    s_cfg.radio_port = port ? port : ICOM_PASSTHROUGH_PORT;
    err = nvs_set_str(h, "radio_host", s_cfg.radio_host);
    if (err == ESP_OK) err = nvs_set_str(h, "radio_user", s_cfg.radio_user);
    if (err == ESP_OK) err = nvs_set_str(h, "radio_pass", s_cfg.radio_pass);
    if (err == ESP_OK) err = nvs_set_u32(h, "radio_port", s_cfg.radio_port);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t app_config_save_transport(uint16_t port, uint8_t civ_addr, uint16_t baud)
{
    nvs_handle_t h;
    esp_err_t err = open_rw(&h);
    if (err != ESP_OK) return err;
    s_cfg.radio_port = port ? port : ICOM_PASSTHROUGH_PORT;
    s_cfg.civ_addr = civ_addr ? civ_addr : ICOM_CIV_ADDR_7100;
    s_cfg.radio_baud = baud ? baud : 19200U;
    err = nvs_set_u32(h, "radio_port", s_cfg.radio_port);
    if (err == ESP_OK) err = nvs_set_u32(h, "civ_addr", s_cfg.civ_addr);
    if (err == ESP_OK) err = nvs_set_u32(h, "radio_baud", s_cfg.radio_baud);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t app_config_save_channel(char name, uint32_t hz, uint8_t mode)
{
    nvs_handle_t h;
    esp_err_t err = open_rw(&h);
    if (err != ESP_OK) return err;
    const char *hz_key = (name == 'B') ? "ch_b_hz" : "ch_a_hz";
    const char *mode_key = (name == 'B') ? "ch_b_mode" : "ch_a_mode";
    if (name == 'B') {
        s_cfg.ch_b_hz = hz;
        s_cfg.ch_b_mode = mode;
    } else {
        s_cfg.ch_a_hz = hz;
        s_cfg.ch_a_mode = mode;
    }
    err = nvs_set_u32(h, hz_key, hz);
    if (err == ESP_OK) err = nvs_set_u8(h, mode_key, mode);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t app_config_save_step(uint32_t step_hz)
{
    s_cfg.step_hz = step_hz;
    nvs_handle_t h;
    esp_err_t err = open_rw(&h);
    if (err != ESP_OK) return err;
    err = nvs_set_u32(h, "step_hz", step_hz);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t app_config_save_power(uint8_t percent)
{
    if (percent > 100) percent = 100;
    s_cfg.tx_power = percent;
    nvs_handle_t h;
    esp_err_t err = open_rw(&h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, "tx_power", percent);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t app_config_save_side_keys(app_side_action_t up, app_side_action_t ok)
{
    s_cfg.side_up = (uint8_t)up;
    s_cfg.side_ok = (uint8_t)ok;
    nvs_handle_t h;
    esp_err_t err = open_rw(&h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, "side_up", s_cfg.side_up);
    if (err == ESP_OK) err = nvs_set_u8(h, "side_ok", s_cfg.side_ok);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t app_config_save_volume(uint8_t percent)
{
    if (percent > 100) percent = 100;
    s_cfg.volume = percent;
    nvs_handle_t h;
    esp_err_t err = open_rw(&h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, "volume", percent);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t app_config_save_nr(bool on)
{
    s_cfg.nr_on = on;
    nvs_handle_t h;
    esp_err_t err = open_rw(&h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, "nr_on", on ? 1 : 0);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t app_config_clear(void)
{
    nvs_handle_t h;
    esp_err_t err = open_rw(&h);
    if (err != ESP_OK) return err;
    err = nvs_erase_all(h);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    set_defaults();
    return err;
}

// ---- Current memory selection --------------------------------------------
void app_config_get_mem_selection(uint8_t *bank, uint8_t *ch)
{
    uint8_t b = 1, c = 1;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        b = get_u8_or(h, "mem_bank", 1);
        c = get_u8_or(h, "mem_ch", 1);
        nvs_close(h);
    }
    if (b < 1 || b > APP_MEM_BANK_COUNT) b = 1;
    if (c < 1 || c > APP_MEM_CH_PER_BANK) c = 1;
    if (bank != NULL) *bank = b;
    if (ch != NULL) *ch = c;
}

esp_err_t app_config_save_mem_selection(uint8_t bank, uint8_t ch)
{
    if (bank < 1 || bank > APP_MEM_BANK_COUNT ||
        ch < 1 || ch > APP_MEM_CH_PER_BANK) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = open_rw(&h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, "mem_bank", bank);
    if (err == ESP_OK) err = nvs_set_u8(h, "mem_ch", ch);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

// ---- Memory-channel cache -------------------------------------------------
// Stored as one 5-byte blob per channel under keys "mc000".."mc494" so a
// channel lookup touches a single NVS entry (no big blob serialization).
typedef struct {
    uint32_t freq_hz;
    uint8_t mode;
} mem_cache_record_t;

static void mem_cache_key(uint8_t bank, uint8_t ch, char key[6])
{
    unsigned idx = 0;
    if (bank >= 1 && bank <= APP_MEM_BANK_COUNT &&
        ch >= 1 && ch <= APP_MEM_CH_PER_BANK) {
        idx = ((unsigned)bank - 1U) * APP_MEM_CH_PER_BANK + ((unsigned)ch - 1U);
    }
    snprintf(key, 6, "mc%03u", idx);
}

bool app_config_mem_cache_get(uint8_t bank, uint8_t ch,
                              app_mem_cache_entry_t *out)
{
    if (out == NULL) return false;
    char key[6];
    mem_cache_key(bank, ch, key);
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return false;
    mem_cache_record_t rec;
    size_t len = sizeof(rec);
    esp_err_t err = nvs_get_blob(h, key, &rec, &len);
    nvs_close(h);
    if (err != ESP_OK || len != sizeof(rec) || rec.freq_hz == 0) return false;
    out->freq_hz = rec.freq_hz;
    out->mode = rec.mode;
    return true;
}

static esp_err_t mem_cache_write_raw(uint8_t bank, uint8_t ch,
                                     uint32_t freq_hz, uint8_t mode)
{
    char key[6];
    mem_cache_key(bank, ch, key);
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    const mem_cache_record_t rec = {.freq_hz = freq_hz, .mode = mode};
    err = nvs_set_blob(h, key, &rec, sizeof(rec));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t app_config_mem_cache_set(uint8_t bank, uint8_t ch,
                                   uint32_t freq_hz, uint8_t mode)
{
    if (freq_hz == 0) return ESP_ERR_INVALID_ARG;
    return mem_cache_write_raw(bank, ch, freq_hz, mode);
}

void app_config_mem_cache_record_freq(uint8_t bank, uint8_t ch, uint32_t freq_hz)
{
    char key[6];
    mem_cache_key(bank, ch, key);
    uint8_t mode = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        mem_cache_record_t rec;
        size_t len = sizeof(rec);
        if (nvs_get_blob(h, key, &rec, &len) == ESP_OK && len == sizeof(rec)) {
            mode = rec.mode;
        }
        nvs_close(h);
    }
    (void)mem_cache_write_raw(bank, ch, freq_hz, mode);
}

void app_config_mem_cache_record_mode(uint8_t bank, uint8_t ch, uint8_t mode)
{
    char key[6];
    mem_cache_key(bank, ch, key);
    uint32_t freq = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        mem_cache_record_t rec;
        size_t len = sizeof(rec);
        if (nvs_get_blob(h, key, &rec, &len) == ESP_OK && len == sizeof(rec)) {
            freq = rec.freq_hz;
        }
        nvs_close(h);
    }
    (void)mem_cache_write_raw(bank, ch, freq, mode);
}
