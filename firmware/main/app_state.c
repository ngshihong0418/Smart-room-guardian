/*
 * app_state.c - Shared state + RTOS objects
 */
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "app_state.h"

static const char *TAG = "app_state";

QueueHandle_t      g_sensor_queue;
QueueHandle_t      g_cmd_queue;
QueueSetHandle_t   g_ctrl_set;
SemaphoreHandle_t  g_state_mutex;
EventGroupHandle_t g_sys_events;
EventGroupHandle_t g_alert_events;
app_state_t        g_state;

void app_state_init(void)
{
    memset(&g_state, 0, sizeof(g_state));
    g_state.auto_mode        = true;
    g_state.light_brightness = 50;
    g_state.alarm_armed      = true;

    g_sensor_queue = xQueueCreate(1, sizeof(sensor_sample_t));
    g_cmd_queue    = xQueueCreate(CMD_QUEUE_LEN, sizeof(app_cmd_t));
    g_state_mutex  = xSemaphoreCreateMutex();
    g_sys_events   = xEventGroupCreate();
    g_alert_events = xEventGroupCreate();
    configASSERT(g_sensor_queue && g_cmd_queue && g_state_mutex && g_sys_events && g_alert_events);

    /* Queue set: control task blocks on sensor queue + command queue.
     * Members must be empty when added -> do it before anything can post. */
    g_ctrl_set = xQueueCreateSet(1 + CMD_QUEUE_LEN);
    configASSERT(g_ctrl_set);
    configASSERT(xQueueAddToSet(g_sensor_queue, g_ctrl_set) == pdPASS);
    configASSERT(xQueueAddToSet(g_cmd_queue, g_ctrl_set) == pdPASS);

    ESP_LOGI(TAG, "RTOS objects ready");
}

bool app_state_lock(TickType_t wait)
{
    return xSemaphoreTake(g_state_mutex, wait) == pdTRUE;
}

void app_state_unlock(void)
{
    xSemaphoreGive(g_state_mutex);
}

bool app_state_snapshot(app_state_t *out, TickType_t wait)
{
    if (!app_state_lock(wait)) {
        return false;
    }
    memcpy(out, &g_state, sizeof(*out));
    app_state_unlock();
    return true;
}

void app_set_banner_locked(const char *msg, uint32_t duration_ms)
{
    strlcpy(g_state.banner, msg, sizeof(g_state.banner));
    g_state.banner_until_us = esp_timer_get_time() + (int64_t)duration_ms * 1000;
}

void app_set_banner(const char *msg, uint32_t duration_ms)
{
    if (app_state_lock(pdMS_TO_TICKS(10))) {
        app_set_banner_locked(msg, duration_ms);
        app_state_unlock();
    }
}

bool app_post_cmd(app_cmd_type_t type, int value, bool from_init)
{
    app_cmd_t c = { .type = type, .value = value, .from_init = from_init };
    if (xQueueSend(g_cmd_queue, &c, 0) != pdTRUE) {
        ESP_LOGW(TAG, "cmd queue full, dropped cmd %d", (int)type);
        return false;
    }
    return true;
}

const char *app_alarm_state_str(const app_state_t *s)
{
    if (!s->alarm_armed) {
        return "DISARMED";
    }
    return s->alarm_triggered ? "TRIGGERED!" : "ARMED";
}
