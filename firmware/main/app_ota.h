/*
 * app_ota.h - Task 5: OTA Update Task
 */
#pragma once

#include "esp_err.h"

/* Registers the RainMaker OTA service with a custom callback (replaces esp_rmaker_ota_enable_default) */
esp_err_t app_ota_enable(void);

/* FreeRTOS task entry (created by app_tasks_start) */
void ota_update_task(void *arg);