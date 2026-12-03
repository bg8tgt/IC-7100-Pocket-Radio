// icom_net.h - Wi-Fi, Icom LAN login, CI-V control and UDP audio transport.
#pragma once

#include "app_state.h"
#include "esp_err.h"
#include "icom_protocol.h"
#include <stdbool.h>
#include <stdint.h>

esp_err_t icom_net_start(void);
// 只初始化并连接 Wi-Fi STA，不启动 CI-V/音频控制台任务。
// 收音机模式用它在没有 icom_net 任务的情况下联网播放。
esp_err_t icom_net_wifi_ensure_connected(void);
void icom_net_stop(void);
void icom_net_request_reconnect(void);
void icom_net_cancel_reconnect(void);
void icom_net_start_provisioning(void);
void icom_net_stop_provisioning(void);

void icom_net_set_ptt(bool on);
void icom_net_set_frequency(uint32_t hz);
void icom_net_set_mode(uint8_t mode_code);
void icom_net_set_nr(bool on);
void icom_net_set_power(uint8_t percent);
void icom_net_recall_channel(char name);
void icom_net_tune(int32_t step_delta);
void icom_net_set_vm_mode(bool memory_mode);
void icom_net_set_mem_ch(uint8_t channel);
void icom_net_set_mem_bank(uint8_t bank); // 1=A .. 5=E
void icom_net_mem_write(void);
void icom_net_poll_now(void);

// Buffer ownership for the microphone capture task.
uint8_t *icom_net_tx_alloc(uint32_t timeout_ms);
void icom_net_tx_submit(uint8_t *buffer);
void icom_net_tx_release(uint8_t *buffer);
