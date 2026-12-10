/*
 * app_rmaker.h - RainMaker node: Room Climate, Room Light, Thermal Alarm
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

/* Creates node + 3 devices, OTA, timezone, schedules. Syncs g_state from persisted params. */
esp_err_t app_rmaker_init(void);

/* Thread-safe, change-detecting reporters (report only when cloud connected) */
void app_rmaker_report_climate(float temp_c, float hum_pct, float light_pct, bool climate_valid);
void app_rmaker_report_light(bool power, int brightness, bool auto_mode);
void app_rmaker_report_alarm(bool armed, const char *status, bool test_buzzer);
