// app_provision.h - SoftAP web configuration for Wi-Fi and radio credentials.
#pragma once

#include "esp_err.h"
#include <stdbool.h>

esp_err_t app_provision_start(void);
void app_provision_stop(void);
bool app_provision_active(void);
