// app_provision.h - SoftAP web configuration for Wi-Fi and radio credentials.
#pragma once

#include "esp_err.h"
#include <stdbool.h>

// SoftAP credentials. Single source of truth: the provisioning page and the
// on-device settings screen must show exactly what the AP broadcasts.
#define APP_PROVISION_AP_SSID "AI-Passport-ICOM"
#define APP_PROVISION_AP_PASS "7100pass"
#define APP_PROVISION_AP_URL  "192.168.4.1"

esp_err_t app_provision_start(void);
void app_provision_stop(void);
bool app_provision_active(void);
