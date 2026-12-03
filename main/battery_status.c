// battery_status.c - ESP-IDF/LVGL-independent battery presentation logic.
//
// The CW2017 gauge exposes SOC and cell voltage but has no charge-status
// register (see its datasheet register map), and this board defines no VBUS
// sense pin. Charging is therefore an APPROXIMATION from the cell voltage:
// an active charger lifts the cell toward its 4.2 V termination voltage.
// Hysteresis keeps the icon from flickering around the threshold. This is an
// indication, not a certified charge measurement.
#include "battery_status.h"

// A Li-ion cell tops out at ~4.20 V. The charger holds it near that level,
// while a resting full cell settles a little lower. Enter above 4.15 V and
// only leave below 4.05 V so small load/temperature changes do not flip it.
#define BATT_CHARGE_ENTER_MV 4150
#define BATT_CHARGE_EXIT_MV  4050

int batt_soc_percent(int soc)
{
    if (soc < 0) return -1;
    if (soc > 100) return 100;
    return soc;
}

int batt_soc_bars(int soc)
{
    if (soc < 0) return -1;              // unavailable (gauge not answering)
    if (soc <= 0) return 0;
    if (soc < 25) return 1;
    if (soc < 50) return 2;
    if (soc < 75) return 3;
    return 4;                            // 75..100
}

bool batt_charging_update(int mv, bool previous)
{
    // A failed voltage read must not erase the last known state.
    if (mv < 0) return previous;
    if (mv >= BATT_CHARGE_ENTER_MV) return true;
    if (mv <= BATT_CHARGE_EXIT_MV) return false;
    return previous;                     // inside the hysteresis band: hold
}
