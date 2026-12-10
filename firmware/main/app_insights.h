/*
 * app_insights.h - Espressif Insights over RainMaker MQTT + custom metrics
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

/* Call after esp_rmaker_node_init(), before esp_rmaker_start() */
esp_err_t app_insights_init(void);
/* Records custom time-series metrics: temp, hum, light */
void app_insights_record(float temp_c, float hum_pct, float light_pct, bool climate_valid);
