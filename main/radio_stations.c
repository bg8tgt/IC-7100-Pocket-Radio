// radio_stations.c - NVS-backed editable overlay on top of the factory list.
//
// Factory stations stay in Flash. The web UI can rename/regroup/relink them,
// hide a factory entry, and add its own stations. All edits live in NVS so
// they survive power cycles and are visible to the panel immediately.
#include "radio_stations.h"

#include "radio_app.h"
#include "stations_table.h"
#include "esp_err.h"
#include "esp_log.h"
#include "nvs.h"
#include <stdio.h>
#include <string.h>

#define NVS_NS             "radio_stations"
#define RADIO_ST_BUILTIN_MAX 160   // >= the 130 factory entries
#define RADIO_ST_CUSTOM_MAX  16
#define RADIO_ST_TOTAL_MAX   (RADIO_ST_BUILTIN_MAX + RADIO_ST_CUSTOM_MAX)
#define RADIO_ST_CUSTOM_FLAG 0x8000U

static const char *TAG = "radio_stations";
static uint16_t s_keys[RADIO_ST_TOTAL_MAX];
static uint16_t s_hidden[RADIO_ST_BUILTIN_MAX];
static uint16_t s_count;
static uint16_t s_hidden_count;

static void key_name(char *dst, size_t cap, char prefix, uint16_t key, char suffix)
{
    if (key & RADIO_ST_CUSTOM_FLAG) {
        snprintf(dst, cap, "c%u%c", (unsigned)(key & ~RADIO_ST_CUSTOM_FLAG), prefix);
    } else {
        snprintf(dst, cap, "o%u%c", (unsigned)key, prefix);
    }
    (void)suffix;
}

static void get_str(nvs_handle_t h, const char *key, char *dst, size_t len)
{
    size_t actual = len;
    dst[0] = '\0';
    if (nvs_get_str(h, key, dst, &actual) != ESP_OK) dst[0] = '\0';
}

static void put_str(nvs_handle_t h, const char *key, const char *value)
{
    if (value == NULL || value[0] == '\0') {
        (void)nvs_erase_key(h, key);
    } else {
        (void)nvs_set_str(h, key, value);
    }
}

static void rebuild(nvs_handle_t h)
{
    s_count = 0;
    s_hidden_count = 0;
    for (uint16_t i = 0; i < (uint16_t)STATION_COUNT && i < RADIO_ST_BUILTIN_MAX; ++i) {
        char key[16];
        snprintf(key, sizeof(key), "h%u", (unsigned)i);
        uint8_t hidden = 0;
        if (nvs_get_u8(h, key, &hidden) == ESP_OK && hidden != 0) {
            if (s_hidden_count < RADIO_ST_BUILTIN_MAX) s_hidden[s_hidden_count++] = i;
            continue;
        }
        if (s_count < RADIO_ST_TOTAL_MAX) s_keys[s_count++] = i;
    }
    for (uint16_t i = 0; i < RADIO_ST_CUSTOM_MAX; ++i) {
        char key[16];
        snprintf(key, sizeof(key), "c%un", (unsigned)i);
        char tmp[RADIO_ST_NAME_MAX];
        get_str(h, key, tmp, sizeof(tmp));
        if (tmp[0] != '\0' && s_count < RADIO_ST_TOTAL_MAX) {
            s_keys[s_count++] = (uint16_t)(RADIO_ST_CUSTOM_FLAG | i);
        }
    }
}

void radio_stations_init(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        rebuild((nvs_handle_t)0);
        return;
    }
    rebuild(h);
    nvs_close(h);
    ESP_LOGI(TAG, "电台列表: %u 可播放, %u 已隐藏", (unsigned)s_count,
             (unsigned)s_hidden_count);
}

uint16_t radio_stations_count(void) { return s_count; }
uint16_t radio_stations_hidden_count(void) { return s_hidden_count; }

bool radio_stations_get(uint16_t index, radio_station_view_t *out)
{
    if (out == NULL || index >= s_count) return false;
    const uint16_t key = s_keys[index];
    memset(out, 0, sizeof(*out));
    out->key = key;
    out->builtin = (key & RADIO_ST_CUSTOM_FLAG) == 0;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) h = (nvs_handle_t)0;

    if (out->builtin) {
        const RadioStation *src = &STATIONS[key];
        snprintf(out->name, sizeof(out->name), "%s", src->name);
        snprintf(out->url, sizeof(out->url), "%s", src->url);
        snprintf(out->group, sizeof(out->group), "%s", src->group);
        out->tier = src->tier;
        if (h != (nvs_handle_t)0) {
            char k[16];
            char nbuf[RADIO_ST_NAME_MAX];
            char ubuf[RADIO_ST_URL_MAX];
            char gbuf[RADIO_ST_GROUP_MAX];
            snprintf(k, sizeof(k), "o%un", (unsigned)key);
            get_str(h, k, nbuf, sizeof(nbuf));
            if (nbuf[0]) snprintf(out->name, sizeof(out->name), "%s", nbuf);
            snprintf(k, sizeof(k), "o%uu", (unsigned)key);
            get_str(h, k, ubuf, sizeof(ubuf));
            if (ubuf[0]) snprintf(out->url, sizeof(out->url), "%s", ubuf);
            snprintf(k, sizeof(k), "o%ug", (unsigned)key);
            get_str(h, k, gbuf, sizeof(gbuf));
            if (gbuf[0]) snprintf(out->group, sizeof(out->group), "%s", gbuf);
        }
    } else {
        const unsigned id = (unsigned)(key & ~RADIO_ST_CUSTOM_FLAG);
        char k[16];
        snprintf(k, sizeof(k), "c%un", id);
        if (h == (nvs_handle_t)0) { out->builtin = false; return false; }
        get_str(h, k, out->name, sizeof(out->name));
        snprintf(k, sizeof(k), "c%uu", id);
        get_str(h, k, out->url, sizeof(out->url));
        snprintf(k, sizeof(k), "c%ug", id);
        get_str(h, k, out->group, sizeof(out->group));
        snprintf(k, sizeof(k), "c%ut", id);
        uint32_t tier = 4;
        if (nvs_get_u32(h, k, &tier) != ESP_OK) tier = 4;
        out->tier = (uint8_t)(tier > 4 ? 4 : tier);
    }
    if (h != (nvs_handle_t)0) nvs_close(h);
    out->hidden = false;
    return true;
}

bool radio_stations_get_hidden(uint16_t index, radio_station_view_t *out)
{
    if (out == NULL || index >= s_hidden_count) return false;
    const uint16_t key = s_hidden[index];
    memset(out, 0, sizeof(*out));
    out->key = key;
    out->builtin = true;
    out->hidden = true;
    const RadioStation *src = &STATIONS[key];
    snprintf(out->name, sizeof(out->name), "%s", src->name);
    snprintf(out->url, sizeof(out->url), "%s", src->url);
    snprintf(out->group, sizeof(out->group), "%s", src->group);
    out->tier = src->tier;
    return true;
}

bool radio_stations_find_key(uint16_t key, uint16_t *index)
{
    if (index == NULL) return false;
    for (uint16_t i = 0; i < s_count; ++i) {
        if (s_keys[i] == key) { *index = i; return true; }
    }
    return false;
}

static void notify_changed(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        rebuild(h);
        nvs_close(h);
    }
    radio_app_on_stations_changed();
}

esp_err_t radio_stations_add(const char *name, const char *url,
                             const char *group, uint8_t tier)
{
    if (name == NULL || name[0] == '\0' || url == NULL || url[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    uint16_t slot = RADIO_ST_CUSTOM_MAX;
    for (uint16_t i = 0; i < RADIO_ST_CUSTOM_MAX; ++i) {
        char k[16];
        snprintf(k, sizeof(k), "c%un", (unsigned)i);
        char tmp[RADIO_ST_NAME_MAX];
        get_str(h, k, tmp, sizeof(tmp));
        if (tmp[0] == '\0') { slot = i; break; }
    }
    if (slot == RADIO_ST_CUSTOM_MAX) {
        nvs_close(h);
        return ESP_ERR_NO_MEM;
    }
    char k[16];
    snprintf(k, sizeof(k), "c%un", (unsigned)slot);
    put_str(h, k, name);
    snprintf(k, sizeof(k), "c%uu", (unsigned)slot);
    put_str(h, k, url);
    snprintf(k, sizeof(k), "c%ug", (unsigned)slot);
    put_str(h, k, group);
    snprintf(k, sizeof(k), "c%ut", (unsigned)slot);
    (void)nvs_set_u32(h, k, tier > 4 ? 4 : tier);
    err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) notify_changed();
    return err;
}

esp_err_t radio_stations_update(uint16_t key, const char *name, const char *url,
                                const char *group, uint8_t tier)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    char k[16];
    if (key & RADIO_ST_CUSTOM_FLAG) {
        const unsigned id = (unsigned)(key & ~RADIO_ST_CUSTOM_FLAG);
        if (name[0])  { snprintf(k, sizeof(k), "c%un", id); put_str(h, k, name); }
        if (url[0])   { snprintf(k, sizeof(k), "c%uu", id); put_str(h, k, url); }
        if (group[0]) { snprintf(k, sizeof(k), "c%ug", id); put_str(h, k, group); }
        snprintf(k, sizeof(k), "c%ut", id);
        (void)nvs_set_u32(h, k, tier > 4 ? 4 : tier);
    } else {
        if (name[0])  { key_name(k, sizeof(k), 'n', key, 0); put_str(h, k, name); }
        if (url[0])   { key_name(k, sizeof(k), 'u', key, 0); put_str(h, k, url); }
        if (group[0]) { key_name(k, sizeof(k), 'g', key, 0); put_str(h, k, group); }
    }
    err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) notify_changed();
    return err;
}

esp_err_t radio_stations_remove(uint16_t key)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    char k[16];
    if (key & RADIO_ST_CUSTOM_FLAG) {
        const unsigned id = (unsigned)(key & ~RADIO_ST_CUSTOM_FLAG);
        const char suffixes[] = {'n', 'u', 'g', 't'};
        for (size_t i = 0; i < sizeof(suffixes); ++i) {
            snprintf(k, sizeof(k), "c%u%c", id, suffixes[i]);
            (void)nvs_erase_key(h, k);
        }
    } else {
        snprintf(k, sizeof(k), "h%u", (unsigned)key);
        (void)nvs_set_u8(h, k, 1);
    }
    err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) notify_changed();
    return err;
}

esp_err_t radio_stations_restore(uint16_t key)
{
    if (key & RADIO_ST_CUSTOM_FLAG) return ESP_ERR_INVALID_ARG;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    char k[16];
    snprintf(k, sizeof(k), "h%u", (unsigned)key);
    (void)nvs_erase_key(h, k);
    const char suffixes[] = {'n', 'u', 'g'};
    for (size_t i = 0; i < sizeof(suffixes); ++i) {
        key_name(k, sizeof(k), suffixes[i], key, 0);
        (void)nvs_erase_key(h, k);
    }
    err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) notify_changed();
    return err;
}
