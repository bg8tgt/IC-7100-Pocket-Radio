// radio_stations.h - editable station list shared by the panel and the web UI.
#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#define RADIO_ST_NAME_MAX  40
#define RADIO_ST_URL_MAX   160
#define RADIO_ST_GROUP_MAX 16

// key: 0..(builtin count-1) = factory station, 0x8000+n = custom station n.
typedef struct {
    char name[RADIO_ST_NAME_MAX];
    char url[RADIO_ST_URL_MAX];
    char group[RADIO_ST_GROUP_MAX];
    uint8_t tier;
    uint16_t key;
    bool builtin;
    bool hidden;   // only set for entries returned by radio_stations_get_hidden()
} radio_station_view_t;

void radio_stations_init(void);
uint16_t radio_stations_count(void);      // playable stations (hidden excluded)
uint16_t radio_stations_hidden_count(void);
bool radio_stations_get(uint16_t index, radio_station_view_t *out);
bool radio_stations_get_hidden(uint16_t index, radio_station_view_t *out);
bool radio_stations_find_key(uint16_t key, uint16_t *index);

esp_err_t radio_stations_add(const char *name, const char *url,
                             const char *group, uint8_t tier);
esp_err_t radio_stations_update(uint16_t key, const char *name, const char *url,
                                const char *group, uint8_t tier);
esp_err_t radio_stations_remove(uint16_t key);
esp_err_t radio_stations_restore(uint16_t key);
