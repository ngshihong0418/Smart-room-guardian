/*
 * app_wifi.h - Wi-Fi STA + BLE provisioning (network_provisioning) + auto-recovery
 */
#pragma once

#include "esp_err.h"

/* netif, default event loop, Wi-Fi driver, event handlers, reconnect timer */
esp_err_t app_wifi_init(void);
/* Call AFTER esp_rmaker_start(): connects, or starts BLE provisioning + prints QR */
esp_err_t app_wifi_start(void);
