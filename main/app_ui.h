// app_ui.h - redesigned Chinese UI for the IC-7100 console.
#pragma once

#include "app_state.h"
#include "bsp_button.h"
#include "esp_err.h"
#include "waterfall.h"
#include <stdbool.h>
#include <stdint.h>

esp_err_t app_ui_init(void);
void app_ui_set_status(const app_status_t *status);
void app_ui_set_spectrum(const uint8_t bins[APP_WF_BINS]);
void app_ui_set_provisioning(const char *ssid);
void app_ui_toast(const char *message);
void app_ui_key(bsp_btn_t btn, bsp_btn_ev_t ev);
void app_ui_refresh_config(void);
