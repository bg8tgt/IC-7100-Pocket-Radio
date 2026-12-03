// Host tests for the pure battery presentation helpers.
#include "battery_status.h"

#include <stdio.h>
#include <stdlib.h>

static int s_failures;

#define CHECK(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++s_failures; \
    } \
} while (0)

static void test_soc_percent(void)
{
    CHECK(batt_soc_percent(-1) == -1);
    CHECK(batt_soc_percent(0) == 0);
    CHECK(batt_soc_percent(55) == 55);
    CHECK(batt_soc_percent(100) == 100);
    CHECK(batt_soc_percent(140) == 100);   // gauge glitch clamped
}

static void test_soc_bars(void)
{
    CHECK(batt_soc_bars(-1) == -1);
    CHECK(batt_soc_bars(0) == 0);
    CHECK(batt_soc_bars(1) == 1);
    CHECK(batt_soc_bars(24) == 1);
    CHECK(batt_soc_bars(25) == 2);
    CHECK(batt_soc_bars(49) == 2);
    CHECK(batt_soc_bars(50) == 3);
    CHECK(batt_soc_bars(74) == 3);
    CHECK(batt_soc_bars(75) == 4);
    CHECK(batt_soc_bars(100) == 4);
}

static void test_charge_hysteresis(void)
{
    // Rising into the charge band latches ON; falling below the lower
    // threshold clears it; the gap holds the previous value both ways.
    CHECK(batt_charging_update(4200, false) == true);
    CHECK(batt_charging_update(4100, true) == true);   // inside band: hold ON
    CHECK(batt_charging_update(4040, true) == false);
    CHECK(batt_charging_update(3950, true) == false);
    CHECK(batt_charging_update(4100, false) == false); // inside band: hold OFF
    CHECK(batt_charging_update(4150, false) == true);  // enter threshold
    CHECK(batt_charging_update(4050, true) == false);  // exit threshold
    // Failed reads keep state.
    CHECK(batt_charging_update(-1, true) == true);
    CHECK(batt_charging_update(-1, false) == false);
}

int main(void)
{
    test_soc_percent();
    test_soc_bars();
    test_charge_hysteresis();
    if (s_failures != 0) {
        printf("battery_status tests: %d failure(s)\n", s_failures);
        return EXIT_FAILURE;
    }
    printf("battery_status tests: PASS\n");
    return EXIT_SUCCESS;
}
