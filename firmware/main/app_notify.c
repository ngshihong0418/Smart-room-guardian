/*
 * app_notify.c - Task 3: Push Notification Task
 *
 * Event-driven: blocks on g_alert_events (set by control/sensor tasks).
 * For every alert type it checks, in order:
 *   1. relevant?   alarm armed (alarm types) / condition still true (stale check)
 *   2. cooldown?   60 s per alarm type, 10 min for sensor fault
 *   3. online?     RainMaker MQTT connected, else hold as pending
 *   4. budget?     MQTT publish budget left, else hold as pending (no "Out of MQTT Budget" spam)
 * Pending alerts are re-checked every 5 s while offline, so an alert raised
 * during an outage is delivered on reconnect - unless it cleared meanwhile.
 */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <esp_rmaker_core.h>
#include <esp_rmaker_mqtt.h>

#include "app_config.h"
#include "app_state.h"
#include "app_notify.h"

static const char *TAG = "push_notify";

typedef enum { N_TEMP = 0, N_HUM, N_CLEAR, N_FAULT, N_COUNT } notif_t;

typedef enum {
    DEC_SEND = 0,
    DEC_DISARMED,       /* alarm off -> drop */
    DEC_STALE,          /* condition no longer true -> drop */
    DEC_COOLDOWN,       /* sent recently -> suppress */
    DEC_OFFLINE,        /* cloud down -> defer */
    DEC_NO_BUDGET,      /* MQTT budget exhausted -> defer */
} decision_t;

static const EventBits_t k_bit[N_COUNT]  = { ALERT_TEMP_BIT, ALERT_HUM_BIT, ALERT_CLEAR_BIT, ALERT_FAULT_BIT };
static const char       *k_name[N_COUNT] = { "temperature", "humidity", "alarm-cleared", "sensor-fault" };
static const int64_t     k_cool_us[N_COUNT] = {
    (int64_t)ALERT_COOLDOWN_MS * 1000,
    (int64_t)ALERT_COOLDOWN_MS * 1000,
    (int64_t)ALERT_COOLDOWN_MS * 1000,
    (int64_t)FAULT_COOLDOWN_MS * 1000,
};
static const char *k_dec[] = { "SEND", "DROP (disarmed)", "DROP (cleared)", "SUPPRESS (cooldown)",
                               "DEFER (offline)", "DEFER (MQTT budget)" };

static int64_t        s_last_us[N_COUNT];
static bool           s_ever_sent[N_COUNT];
static notify_stats_t s_stats;
static portMUX_TYPE   s_stats_mux = portMUX_INITIALIZER_UNLOCKED;
static EventBits_t    s_held;          /* alerts currently held (offline / no budget / failed) */
static EventBits_t    s_cool_logged;   /* cooldown already announced for this episode */

/* ---------------- decision ---------------- */
static decision_t should_send(notif_t n, const app_state_t *s, bool online, int64_t now)
{
    switch (n) {
    case N_TEMP:
        if (!s->alarm_armed)   return DEC_DISARMED;
        if (!s->temp_high)     return DEC_STALE;
        break;
    case N_HUM:
        if (!s->alarm_armed)   return DEC_DISARMED;
        if (!s->hum_high)      return DEC_STALE;
        break;
    case N_CLEAR:
        if (!s->alarm_armed)   return DEC_DISARMED;
        if (s->alarm_triggered) return DEC_STALE;      /* re-triggered before delivery */
        break;
    case N_FAULT:
        if (s->dht_ok)         return DEC_STALE;       /* sensor recovered */
        break;
    default:
        return DEC_STALE;
    }
    if (s_ever_sent[n] && (now - s_last_us[n]) < k_cool_us[n]) {
        return DEC_COOLDOWN;
    }
    if (!online) {
        return DEC_OFFLINE;
    }
    if (!esp_rmaker_mqtt_is_budget_available()) {
        return DEC_NO_BUDGET;
    }
    return DEC_SEND;
}

static void build_message(notif_t n, const app_state_t *s, char *msg, size_t len)
{
    switch (n) {
    case N_TEMP:
        snprintf(msg, len, "Thermal Alarm: temperature %.1f\xC2\xB0" "C is above %.1f\xC2\xB0" "C. Buzzer %s.",
                 s->temp_c, TEMP_ALARM_C, s->buzzer_silenced ? "silenced" : "sounding");
        break;
    case N_HUM:
        snprintf(msg, len, "Thermal Alarm: humidity %.1f%% is above %.1f%%. Buzzer %s.",
                 s->hum_pct, HUM_ALARM_PCT, s->buzzer_silenced ? "silenced" : "sounding");
        break;
    case N_CLEAR:
        snprintf(msg, len, "Thermal Alarm cleared: %.1f\xC2\xB0" "C, %.1f%% RH. Room back to normal.",
                 s->temp_c, s->hum_pct);
        break;
    case N_FAULT:
        snprintf(msg, len, "Sensor fault: DHT11 not responding (%d reads in a row). Check wiring on D2.",
                 DHT_FAULT_COUNT);
        break;
    default:
        msg[0] = '\0';
        break;
    }
}

static void count(uint32_t *field)
{
    portENTER_CRITICAL(&s_stats_mux);
    (*field)++;
    portEXIT_CRITICAL(&s_stats_mux);
}

void app_notify_get_stats(notify_stats_t *out)
{
    portENTER_CRITICAL(&s_stats_mux);
    *out = s_stats;
    portEXIT_CRITICAL(&s_stats_mux);
}

/* ---------------- task ---------------- */
void push_notification_task(void *arg)
{
    (void)arg;
    EventBits_t pending = 0;
    char msg[128];

    ESP_LOGI(TAG, "started (cooldown %d s, fault cooldown %d s)",
             ALERT_COOLDOWN_MS / 1000, FAULT_COOLDOWN_MS / 1000);

    for (;;) {
        /* Block forever when idle; poll every 5 s only while alerts are held offline */
        const TickType_t wait = pending ? pdMS_TO_TICKS(NOTIFY_RETRY_MS) : portMAX_DELAY;
        EventBits_t bits = xEventGroupWaitBits(g_alert_events, ALERT_ALL_BITS, pdTRUE, pdFALSE, wait);
        bits |= pending;
        pending = 0;
        if (!bits) {
            continue;
        }

        app_state_t s;
        if (!app_state_snapshot(&s, pdMS_TO_TICKS(100))) {
            pending = bits;                 /* try again next round */
            continue;
        }
        const bool    online = (xEventGroupGetBits(g_sys_events) & SYS_RMAKER_CONNECTED_BIT) != 0;
        const int64_t now    = esp_timer_get_time();

        for (int i = 0; i < N_COUNT; i++) {
            if (!(bits & k_bit[i])) {
                continue;
            }
            decision_t d = should_send((notif_t)i, &s, online, now);

            switch (d) {
            case DEC_SEND:
                build_message((notif_t)i, &s, msg, sizeof(msg));
                if (esp_rmaker_raise_alert(msg) == ESP_OK) {
                    s_last_us[i]   = now;
                    s_ever_sent[i] = true;
                    count(&s_stats.sent);
                    s_cool_logged &= ~k_bit[i];
                    ESP_LOGW(TAG, "[%s] SENT: %s", k_name[i], msg);
                } else {
                    if (!(s_held & k_bit[i])) {
                        count(&s_stats.deferred);
                        ESP_LOGW(TAG, "[%s] raise_alert failed, retry every %d s", k_name[i], NOTIFY_RETRY_MS / 1000);
                    }
                    pending |= k_bit[i];
                }
                break;
            case DEC_OFFLINE:
            case DEC_NO_BUDGET:
                if (!(s_held & k_bit[i])) {          /* log + count once per hold */
                    count(&s_stats.deferred);
                    ESP_LOGW(TAG, "[%s] %s", k_name[i], k_dec[d]);
                }
                pending |= k_bit[i];
                break;
            case DEC_COOLDOWN:
                count(&s_stats.suppressed);
                if (!(s_cool_logged & k_bit[i])) {   /* announce once, then stay quiet */
                    ESP_LOGI(TAG, "[%s] %s, next push possible in %lld s", k_name[i], k_dec[d],
                             (long long)((k_cool_us[i] - (now - s_last_us[i])) / 1000000));
                    s_cool_logged |= k_bit[i];
                }
                break;
            default:
                count(&s_stats.dropped);
                s_cool_logged &= ~k_bit[i];
                ESP_LOGI(TAG, "[%s] %s", k_name[i], k_dec[d]);
                break;
            }
        }

        s_held = pending;

        if (bits & ~ALERT_TEMP_BIT & ~ALERT_HUM_BIT) {
            notify_stats_t st;
            app_notify_get_stats(&st);
            ESP_LOGI(TAG, "stats: sent=%lu suppressed=%lu deferred=%lu dropped=%lu",
                     (unsigned long)st.sent, (unsigned long)st.suppressed,
                     (unsigned long)st.deferred, (unsigned long)st.dropped);
        }
    }
}