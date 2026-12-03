// battery_status.h - pure battery presentation helpers (no ESP-IDF/LVGL).
#pragma once

#include <stdbool.h>

// Clamp a raw gauge SOC (0..100, -1 unavailable) to 0..100; -1 stays -1.
int batt_soc_percent(int soc);

// Number of filled battery bars for a 4-segment icon: 0..4, or -1 unknown.
int batt_soc_bars(int soc);

// Update the approximate charging indication from a cell voltage in mV.
// -1 mV (failed read) keeps the previous state. Uses hysteresis so the icon
// does not flicker near the threshold. This is an approximation, not a
// measured charge current.
bool batt_charging_update(int mv, bool previous);
