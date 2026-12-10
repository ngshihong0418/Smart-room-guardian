/*
 * app_tasks.c - FreeRTOS tasks
 *
 *  T1 sensor_acq_task      prio 6  xTaskDelayUntil 2.5 s, DHT11 + LDR -> xQueueOverwrite
 *  T2 control_logic_task   prio 5  queue set {sensor queue, cmd queue}; LEDC, buzzer, alarm, alert bits
 *  T3 cloud_telemetry_task prio 3  every 5 s when online: RainMaker params + Insights metrics
 *  T4 push_notification_task prio 4  (app_notify.c, rubric Task 3) event group -> send/defer/suppress/drop
 *  T5 oled_display_task    prio 2  every 500 ms SSD1306 128x32 refresh
 *  T6 voice_assistant_task prio 4  (app_voice.c, rubric Task 4) coalesce + normalise cloud/voice writes
 *  T7 ota_update_task      prio 2  (app_ota.c, rubric Task 5) pre-checks + HTTPS OTA via RainMaker
 */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <esp_rmaker_core.h>
#include <esp_rmaker_utils.h>

#include "app_config.h"
#include "app_state.h"
#include "app_drivers.h"
#include "app_button.h"
#include "app_rmaker.h"
#include "app_insights.h"
#include "app_notify.h"
#include "app_voice.h"
#include "app_ota.h"
#include "dht11.h"
#include "ssd1306.h"
#include "app_tasks.h"

static const char *TAG = "tasks";

/* =====================================================================
 * T1 - sensor acquisition
 * ===================================================================== */
static void sensor_acq_task(void *arg)
{
    (void)arg;
    TickType_t last_wake = xTaskGetTickCount();
    uint32_t seq = 0;
    float last_t = 0.0f, last_h = 0.0f;
    uint32_t dht_fail = 0;

    for (;;) {
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(SENSOR_PERIOD_MS));

        sensor_sample_t s = { 0 };
        float t = 0.0f, h = 0.0f;
        if (dht11_read(&t, &h) == ESP_OK) {
            s.dht_ok = true;
            last_t = t;
            last_h = h;
            dht_fail = 0;
        } else {
            dht_fail++;
            ESP_LOGW(TAG, "DHT11 read failed (%lu in a row)", (unsigned long)dht_fail);
            if (dht_fail == DHT_FAULT_COUNT) {
                xEventGroupSetBits(g_alert_events, ALERT_FAULT_BIT);   /* once per fault episode */
            }
        }
        s.temp_c    = last_t;
        s.hum_pct   = last_h;
        s.light_pct = ldr_read_pct();
        s.seq       = ++seq;

        xQueueOverwrite(g_sensor_queue, &s);   /* size-1 mailbox: newest wins */
        ESP_LOGD(TAG, "#%lu T=%.1f H=%.1f L=%.0f ok=%d",
                 (unsigned long)s.seq, s.temp_c, s.hum_pct, s.light_pct, s.dht_ok);
    }
}

/* =====================================================================
 * T2 - control logic
 * ===================================================================== */
static bool buzzer_wanted(const app_state_t *s)
{
    return (s->alarm_triggered && !s->buzzer_silenced) || s->test_active;
}

/* Auto lighting: ON below 45 %, OFF above 50 %, brightness inverse to ambient */
static void compute_auto_light(app_state_t *s)
{
    if (!s->light_valid) {
        return;
    }
    const float l = s->light_pct;
    bool on = s->light_power;
    if (l < AUTO_LIGHT_ON_PCT) {
        on = true;
    } else if (l > AUTO_LIGHT_OFF_PCT) {
        on = false;
    }
    s->light_power = on;

    if (on) {
        float lc  = (l > AUTO_LIGHT_ON_PCT) ? AUTO_LIGHT_ON_PCT : l;
        int   bri = AUTO_MIN_BRIGHTNESS +
                    (int)((AUTO_LIGHT_ON_PCT - lc) * (100 - AUTO_MIN_BRIGHTNESS) / AUTO_LIGHT_ON_PCT + 0.5f);
        bri = ((bri + 2) / 5) * 5;                 /* 5 % steps -> fewer cloud reports */
        if (bri < AUTO_MIN_BRIGHTNESS) bri = AUTO_MIN_BRIGHTNESS;
        if (bri > 100) bri = 100;
        s->light_brightness = bri;
    }
}

static void evaluate_alarm(app_state_t *s)
{
    static bool warned_disarmed;            /* control task only -> no lock needed */
    const bool cond = s->temp_high || s->hum_high;
    if (!s->alarm_armed) {
        s->alarm_triggered = false;
        s->buzzer_silenced = false;
        if (cond && !warned_disarmed) {
            ESP_LOGW(TAG, "%s high (T=%.1f H=%.1f) but alarm DISARMED -> no buzzer, no push. "
                     "Arm it: app > Thermal Alarm > Power ON",
                     s->temp_high ? "temperature" : "humidity", s->temp_c, s->hum_pct);
            warned_disarmed = true;
        } else if (!cond) {
            warned_disarmed = false;
        }
        return;
    }
    warned_disarmed = false;
    if (cond && !s->alarm_triggered) {
        s->alarm_triggered = true;
        s->buzzer_silenced = false;
        app_set_banner_locked("!! THERMAL ALARM !!", 5000);
        ESP_LOGW(TAG, "ALARM TRIGGERED T=%.1f H=%.1f", s->temp_c, s->hum_pct);
    } else if (!cond && s->alarm_triggered) {
        s->alarm_triggered = false;
        s->buzzer_silenced = false;
        app_set_banner_locked("ALARM CLEARED", 3000);
        ESP_LOGI(TAG, "alarm cleared");
        xEventGroupSetBits(g_alert_events, ALERT_CLEAR_BIT);
    }
}

/* Returns alert bits to raise */
static EventBits_t handle_sample(app_state_t *s, const sensor_sample_t *smp)
{
    s->light_pct   = smp->light_pct;
    s->light_valid = true;
    s->dht_ok      = smp->dht_ok;

    if (smp->dht_ok) {
        s->temp_c       = smp->temp_c;
        s->hum_pct      = smp->hum_pct;
        s->sensor_valid = true;
        /* hysteresis */
        s->temp_high = s->temp_high ? (s->temp_c > TEMP_CLEAR_C)  : (s->temp_c > TEMP_ALARM_C);
        s->hum_high  = s->hum_high  ? (s->hum_pct > HUM_CLEAR_PCT) : (s->hum_pct > HUM_ALARM_PCT);
    }

    if (s->auto_mode) {
        compute_auto_light(s);
    }
    evaluate_alarm(s);

    EventBits_t bits = 0;
    if (s->alarm_armed && s->temp_high) bits |= ALERT_TEMP_BIT;
    if (s->alarm_armed && s->hum_high)  bits |= ALERT_HUM_BIT;
    return bits;
}

static void disable_auto(app_state_t *s, bool from_init, bool *report_light)
{
    if (!from_init && s->auto_mode) {
        s->auto_mode = false;
        *report_light = true;
        ESP_LOGI(TAG, "manual override -> Auto Mode OFF");
    }
}

/* *reset: 0 none, 1 Wi-Fi reset, 2 factory reset (executed after mutex release) */
static void handle_cmd(app_state_t *s, const app_cmd_t *c, bool *report_light, int *reset)
{
    switch (c->type) {
    case CMD_LIGHT_POWER:
        s->light_power = c->value != 0;
        disable_auto(s, c->from_init, report_light);
        if (!c->from_init) {
            *report_light = true;            /* echo normalised values (e.g. voice "0 %" -> OFF) */
        }
        break;

    case CMD_LIGHT_BRIGHTNESS:
        s->light_brightness = c->value;
        if (!c->from_init && c->value > 0 && !s->light_power) {
            s->light_power = true;           /* "set brightness 60%" implies ON */
        }
        disable_auto(s, c->from_init, report_light);
        if (!c->from_init) {
            *report_light = true;
        }
        break;

    case CMD_LIGHT_AUTO:
        s->auto_mode = c->value != 0;
        if (s->auto_mode) {
            compute_auto_light(s);           /* apply immediately with last LDR value */
            app_set_banner_locked("LIGHT: AUTO", 2000);
        } else {
            app_set_banner_locked("LIGHT: MANUAL", 2000);
        }
        *report_light = true;
        break;

    case CMD_ALARM_ARM:
        s->alarm_armed = c->value != 0;
        ESP_LOGI(TAG, "alarm %s", s->alarm_armed ? "ARMED" : "DISARMED");
        evaluate_alarm(s);                   /* re-arming while still hot/humid triggers at once */
        if (!c->from_init) {
            app_set_banner_locked(s->alarm_armed ? "ALARM ARMED" : "ALARM DISARMED", 2000);
        }
        break;

    case CMD_TEST_BUZZER:
        s->test_active = c->value != 0;
        if (s->test_active) {
            buzzer_test_timer_start();
            app_set_banner_locked("BUZZER TEST", BUZZER_TEST_MS);
        } else {
            buzzer_test_timer_stop();
        }
        break;

    case CMD_TEST_DONE:
        s->test_active = false;
        break;

    case CMD_BTN_SHORT:
        if (buzzer_wanted(s)) {
            /* buzzer sounding -> silence locally */
            if (s->alarm_triggered) {
                s->buzzer_silenced = true;
            }
            if (s->test_active) {
                s->test_active = false;
                buzzer_test_timer_stop();
            }
            app_set_banner_locked("BUZZER SILENCED", 3000);
            ESP_LOGI(TAG, "button: buzzer silenced");
        } else {
            s->light_power = !s->light_power;
            if (s->light_power && s->light_brightness < 10) {
                s->light_brightness = 100;
            }
            s->auto_mode = false;
            *report_light = true;
            app_set_banner_locked(s->light_power ? "LIGHT ON (MAN)" : "LIGHT OFF (MAN)", 2000);
            ESP_LOGI(TAG, "button: light %s, auto off", s->light_power ? "ON" : "OFF");
        }
        break;

    case CMD_BTN_IGNORED:
        app_set_banner_locked("HOLD IGNORED", 2000);
        break;

    case CMD_WIFI_RESET:
        app_set_banner_locked("WIFI RESET -> PROV", 10000);
        *reset = 1;
        break;

    case CMD_FACTORY_RESET:
        app_set_banner_locked("FACTORY RESET!", 10000);
        *reset = 2;
        break;
    }
}

static void control_logic_task(void *arg)
{
    (void)arg;
    app_state_t snap;

    /* Apply restored state once */
    if (app_state_snapshot(&snap, portMAX_DELAY)) {
        led_pwm_set_pct(snap.light_power ? snap.light_brightness : 0);
    }

    for (;;) {
        QueueSetMemberHandle_t member = xQueueSelectFromSet(g_ctrl_set, portMAX_DELAY);

        EventBits_t alert_bits   = 0;
        bool        report_light = false;
        int         reset_action = 0;

        if (!app_state_lock(portMAX_DELAY)) {
            continue;
        }

        if (member == g_sensor_queue) {
            sensor_sample_t smp;
            if (xQueueReceive(g_sensor_queue, &smp, 0) == pdTRUE) {
                alert_bits = handle_sample(&g_state, &smp);
            }
        } else if (member == g_cmd_queue) {
            app_cmd_t cmd;
            if (xQueueReceive(g_cmd_queue, &cmd, 0) == pdTRUE) {
                handle_cmd(&g_state, &cmd, &report_light, &reset_action);
            }
        }
        memcpy(&snap, &g_state, sizeof(snap));
        app_state_unlock();

        /* ---- actuators (outside lock) ---- */
        led_pwm_set_pct(snap.light_power ? snap.light_brightness : 0);
        if (buzzer_wanted(&snap)) {
            buzzer_pattern_start();
        } else {
            buzzer_pattern_stop();
        }

        /* ---- alerts -> push_notification_task ---- */
        if (alert_bits) {
            xEventGroupSetBits(g_alert_events, alert_bits);
        }

        /* ---- immediate cloud feedback ---- */
        if (report_light) {
            app_rmaker_report_light(snap.light_power, snap.light_brightness, snap.auto_mode);
        }
        /* change-detected inside: only ARMED/TRIGGERED/DISARMED or test transitions go out */
        app_rmaker_report_alarm(snap.alarm_armed, app_alarm_state_str(&snap), snap.test_active);

        /* ---- reset actions ---- */
        if (reset_action == 1) {
            ESP_LOGW(TAG, "Wi-Fi reset requested by button");
            buzzer_pattern_stop();
            esp_rmaker_wifi_reset(0, 2);
        } else if (reset_action == 2) {
            ESP_LOGW(TAG, "Factory reset requested by button");
            buzzer_pattern_stop();
            esp_rmaker_factory_reset(0, 2);
        }
    }
}

/* =====================================================================
 * T3 - cloud telemetry (5 s)
 * ===================================================================== */
static void cloud_telemetry_task(void *arg)
{
    (void)arg;
    TickType_t last_wake = xTaskGetTickCount();

    for (;;) {
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(TELEMETRY_PERIOD_MS));

        const EventBits_t sys = xEventGroupGetBits(g_sys_events);
        if (!(sys & SYS_WIFI_CONNECTED_BIT) || (sys & SYS_OTA_ACTIVE_BIT)) {
            continue;                        /* offline, or OTA owns the bandwidth */
        }
        app_state_t s;
        if (!app_state_snapshot(&s, pdMS_TO_TICKS(100)) || !s.light_valid) {
            continue;
        }

        app_rmaker_report_climate(s.temp_c, s.hum_pct, s.light_pct, s.sensor_valid);
        app_rmaker_report_light(s.light_power, s.light_brightness, s.auto_mode);   /* auto-mode drift */
        app_insights_record(s.temp_c, s.hum_pct, s.light_pct, s.sensor_valid);

        ESP_LOGI(TAG, "telemetry T=%.1fC H=%.1f%% L=%.0f%% LED=%s %d%% %s | %s",
                 s.temp_c, s.hum_pct, s.light_pct,
                 s.light_power ? "ON" : "OFF", s.light_brightness,
                 s.auto_mode ? "AUTO" : "MAN", app_alarm_state_str(&s));
    }
}

/* =====================================================================
 * T5 - OLED (500 ms)
 * ===================================================================== */
static const char *wifi_text(EventBits_t b)
{
    if (b & SYS_OTA_ACTIVE_BIT)        return "OTA UPDATING";
    if (b & SYS_PROV_ACTIVE_BIT)       return "PROVISIONING";
    if ((b & SYS_WIFI_CONNECTED_BIT) && (b & SYS_RMAKER_CONNECTED_BIT)) return "ONLINE";
    if (b & SYS_WIFI_CONNECTED_BIT)    return "CONNECTED";
    return "CONNECTING..";
}

static void hold_text(uint32_t ms, char *out, size_t n)
{
    unsigned sec10 = (unsigned)(ms / 100);
    const char *act;
    if (ms < BTN_SHORT_MAX_MS)        act = "TAP";
    else if (ms < BTN_WIFI_MIN_MS)    act = "...";
    else if (ms <= BTN_WIFI_MAX_MS)   act = "WIFI RST";
    else if (ms < BTN_FACTORY_MIN_MS) act = "...";
    else                              act = "FACTORY!";
    snprintf(out, n, "HOLD %u.%us %s", sec10 / 10, sec10 % 10, act);
}

static void oled_display_task(void *arg)
{
    (void)arg;
    TickType_t last_wake = xTaskGetTickCount();
    bool blink = false;
    char line[SSD1306_COLS + 8];

    /* 128x32 layout (4 rows x 21 chars):
     *   0  WiFi:ONLINE                (inverted header)
     *   1  T 28.5'C  H 65.0%
     *   2  L 42% [AUTO] LED 80%
     *   3  hold timer > banner > Alarm:ARMED (blinks when TRIGGERED!) */
    for (;;) {
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(OLED_PERIOD_MS));
        if (!ssd1306_ready()) {
            continue;
        }
        app_state_t s;
        if (!app_state_snapshot(&s, pdMS_TO_TICKS(50))) {
            continue;
        }
        blink = !blink;
        const EventBits_t sys = xEventGroupGetBits(g_sys_events);

        ssd1306_clear();

        /* Row 0: Wi-Fi status */
        ssd1306_fill_row(0, true);
        snprintf(line, sizeof(line), "WiFi:%s", wifi_text(sys));
        ssd1306_draw_text(0, 0, line, true);

        /* Row 1: temperature + humidity */
        if (s.sensor_valid) {
            snprintf(line, sizeof(line), "T %4.1f\x7f" "C  H %4.1f%%%s",
                     s.temp_c, s.hum_pct, s.dht_ok ? "" : "?");
        } else {
            snprintf(line, sizeof(line), "T --.-\x7f" "C  H --.-%%");
        }
        ssd1306_draw_text(0, 1, line, false);

        /* Row 2: ambient light + mode + LED output */
        if (s.light_power) {
            snprintf(line, sizeof(line), "L%3d%% %s %3d%%", (int)(s.light_pct + 0.5f),
                     s.auto_mode ? "[AUTO]" : "[MAN]", s.light_brightness);
        } else {
            snprintf(line, sizeof(line), "L%3d%% %s OFF", (int)(s.light_pct + 0.5f),
                     s.auto_mode ? "[AUTO]" : "[MAN]");
        }
        ssd1306_draw_text(0, 2, line, false);

        /* Row 3: button hold > banner > alarm state */
        uint32_t hold = app_button_hold_ms();
        if (hold > 0) {
            hold_text(hold, line, sizeof(line));
            ssd1306_fill_row(3, true);
            ssd1306_draw_text(0, 3, line, true);
        } else if (s.banner[0] && esp_timer_get_time() < s.banner_until_us && !s.alarm_triggered) {
            ssd1306_draw_text(0, 3, s.banner, false);
        } else {
            const char *bz = s.test_active ? " TEST" :
                             (s.alarm_triggered && s.buzzer_silenced) ? " MUTE" : "";
            snprintf(line, sizeof(line), "Alarm:%s%s", app_alarm_state_str(&s), bz);
            if (s.alarm_triggered && blink) {
                ssd1306_fill_row(3, true);
                ssd1306_draw_text(0, 3, line, true);
            } else {
                ssd1306_draw_text(0, 3, line, false);
            }
        }

        if (ssd1306_flush() != ESP_OK) {
            ESP_LOGW(TAG, "OLED flush failed");
        }
    }
}

/* =====================================================================
 * start
 * ===================================================================== */
void app_tasks_start(void)
{
    BaseType_t ok = pdPASS;
    ok &= xTaskCreate(sensor_acq_task,      "sensor_acq",  STACK_SENSOR_TASK,    NULL, PRIO_SENSOR_TASK,    NULL);
    ok &= xTaskCreate(control_logic_task,   "control",     STACK_CONTROL_TASK,   NULL, PRIO_CONTROL_TASK,   NULL);
    ok &= xTaskCreate(push_notification_task, "push_notify", STACK_NOTIFY_TASK,  NULL, PRIO_NOTIFY_TASK,    NULL);
    ok &= xTaskCreate(cloud_telemetry_task, "telemetry",   STACK_TELEMETRY_TASK, NULL, PRIO_TELEMETRY_TASK, NULL);
    ok &= xTaskCreate(oled_display_task,    "oled",        STACK_OLED_TASK,      NULL, PRIO_OLED_TASK,      NULL);
    ok &= xTaskCreate(voice_assistant_task, "voice",       STACK_VOICE_TASK,     NULL, PRIO_VOICE_TASK,     NULL);
    ok &= xTaskCreate(ota_update_task,      "ota",         STACK_OTA_TASK,       NULL, PRIO_OTA_TASK,       NULL);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "task creation failed - check heap");
        abort();
    }
    ESP_LOGI(TAG, "7 application tasks running");
}