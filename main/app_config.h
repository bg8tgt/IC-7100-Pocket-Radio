// app_config.h - NVS-backed configuration for the IC-7100 console.
#pragma once

#include "app_state.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#define APP_CONFIG_WIFI_SSID_MAX 32
#define APP_CONFIG_WIFI_PASS_MAX 64
#define APP_CONFIG_HOST_MAX 64
#define APP_CONFIG_USER_MAX 32
#define APP_CONFIG_RADIO_PASS_MAX 32
// Cached memory channels use a flat index: (bank-1)*99 + (ch-1), 0..494.
#define APP_MEM_BANK_COUNT 5
#define APP_MEM_CH_PER_BANK 99
#define APP_MEM_CACHE_COUNT (APP_MEM_BANK_COUNT * APP_MEM_CH_PER_BANK)

// One cached memory channel. freq_hz==0 means "not cached yet".
typedef struct {
    uint32_t freq_hz;
    uint8_t mode;       // CI-V mode byte (0x00..0x17)
} app_mem_cache_entry_t;

typedef struct {
    char wifi_ssid[APP_CONFIG_WIFI_SSID_MAX];
    char wifi_pass[APP_CONFIG_WIFI_PASS_MAX];
    char radio_host[APP_CONFIG_HOST_MAX];
    char radio_user[APP_CONFIG_USER_MAX];
    char radio_pass[APP_CONFIG_RADIO_PASS_MAX];
    uint16_t radio_port;      // TCP passthrough port (default 4001)
    uint8_t civ_addr;         // Icom CI-V radio address (IC-7100 = 0x88)
    uint16_t radio_baud;      // Serial-server baud hint (IC-7100 = 19200)
    uint32_t ch_a_hz;
    uint32_t ch_b_hz;
    uint8_t ch_a_mode;
    uint8_t ch_b_mode;
    uint32_t step_hz;
    uint8_t tx_power;
    uint8_t side_up;
    uint8_t side_ok;
    uint8_t volume;
    bool nr_on;
} app_config_t;

esp_err_t app_config_init(void);
void app_config_get(app_config_t *cfg);
bool app_config_wifi_ready(void);
bool app_config_radio_ready(void);

esp_err_t app_config_save_wifi(const char *ssid, const char *pass);
esp_err_t app_config_save_radio(const char *host, const char *user,
                                const char *pass, uint16_t port);
esp_err_t app_config_save_transport(uint16_t port, uint8_t civ_addr, uint16_t baud);
esp_err_t app_config_save_channel(char name, uint32_t hz, uint8_t mode);
esp_err_t app_config_save_step(uint32_t step_hz);
esp_err_t app_config_save_power(uint8_t percent);
esp_err_t app_config_save_side_keys(app_side_action_t up, app_side_action_t ok);
esp_err_t app_config_save_volume(uint8_t percent);
esp_err_t app_config_save_nr(bool on);
esp_err_t app_config_clear(void);

// Memory-channel cache (frequency + mode), persisted in NVS so switching back
// to a previously visited channel shows its frequency instantly. The rig then
// confirms/corrects it over CI-V. Returns false when the slot is not cached.
bool app_config_mem_cache_get(uint8_t bank, uint8_t ch,
                              app_mem_cache_entry_t *out);
esp_err_t app_config_mem_cache_set(uint8_t bank, uint8_t ch,
                                   uint32_t freq_hz, uint8_t mode);
// Update one field of a cached channel, preserving the other. Frequency and
// mode arrive in separate CI-V replies, so they are recorded independently.
void app_config_mem_cache_record_freq(uint8_t bank, uint8_t ch, uint32_t freq_hz);
void app_config_mem_cache_record_mode(uint8_t bank, uint8_t ch, uint8_t mode);

// Currently selected memory bank/channel. CI-V has no command to read the
// active bank/channel back from the rig, so the selection is persisted here
// and re-applied to the radio on every connect / V->M transition. This keeps
// the displayed group in sync with the actual rig state.
void app_config_get_mem_selection(uint8_t *bank, uint8_t *ch);
esp_err_t app_config_save_mem_selection(uint8_t bank, uint8_t ch);
