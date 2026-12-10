/*
 * app_button.h - Push button: GPIO ISR + debounce software timer
 *   < 1 s   : silence buzzer / toggle Room Light
 *   3 - 5 s : Wi-Fi reset -> BLE provisioning
 *   >= 8 s  : factory reset
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

esp_err_t app_button_init(void);
uint32_t  app_button_hold_ms(void);   /* 0 when released (for OLED feedback) */
