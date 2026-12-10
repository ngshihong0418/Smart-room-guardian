/*
 * app_notify.h - Task 3: Push Notification Task
 * Decides whether each alert becomes a RainMaker push notification.
 */
#pragma once

#include <stdint.h>

typedef struct {
    uint32_t sent;          /* delivered via esp_rmaker_raise_alert() */
    uint32_t suppressed;    /* blocked by cooldown */
    uint32_t deferred;      /* held while cloud offline */
    uint32_t dropped;       /* disarmed or condition no longer true */
} notify_stats_t;

/* FreeRTOS task entry (created by app_tasks_start) */
void push_notification_task(void *arg);

/* Thread-safe copy of counters */
void app_notify_get_stats(notify_stats_t *out);