/*
 * app_voice.h - Task 4: Voice Assistant Control
 * Google Assistant / Alexa / RainMaker app writes -> coalesce -> normalise -> control commands
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    VP_LIGHT_POWER = 0,
    VP_LIGHT_BRIGHTNESS,
    VP_LIGHT_AUTO,
    VP_ALARM_ARM,
    VP_ALARM_TEST,
} voice_param_t;

/* Create the voice command queue. Call before app_rmaker_init(). */
esp_err_t app_voice_init(void);

/* Called from the RainMaker write callback. Non-blocking. src = esp_rmaker_req_src_t */
bool app_voice_submit(voice_param_t param, int value, int src);

/* FreeRTOS task entry (created by app_tasks_start) */
void voice_assistant_task(void *arg);