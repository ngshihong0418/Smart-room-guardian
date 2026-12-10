/*
 * app_rmaker.c - ESP RainMaker node with 3 virtual devices
 *
 *  Room Climate  (esp.device.temperature-sensor): Temperature, Humidity, Ambient Light
 *  Room Light    (esp.device.lightbulb)         : Power, Brightness, Auto Mode
 *  Thermal Alarm (esp.device.switch)            : Power (arm), Test Buzzer, Status
 *
 * Write callbacks only post commands: boot-restored values go straight to
 * control_logic_task, live writes (voice/app) go through voice_assistant_task.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_check.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include <esp_rmaker_core.h>
#include <esp_rmaker_standard_types.h>
#include <esp_rmaker_standard_params.h>
#include <esp_rmaker_standard_devices.h>
#include <esp_rmaker_ota.h>
#include <esp_rmaker_schedule.h>
#include <esp_rmaker_common_events.h>
#include <esp_rmaker_mqtt.h>
#include "esp_timer.h"
#include "app_config.h"

#include "app_state.h"
#include "app_rmaker.h"
#include "app_voice.h"
#include "app_ota.h"

static const char *TAG = "app_rmaker";

static esp_rmaker_device_t *s_climate_dev;
static esp_rmaker_device_t *s_light_dev;
static esp_rmaker_device_t *s_alarm_dev;

static esp_rmaker_param_t *p_temp;
static esp_rmaker_param_t *p_hum;
static esp_rmaker_param_t *p_ambient;
static esp_rmaker_param_t *p_light_power;
static esp_rmaker_param_t *p_light_bri;
static esp_rmaker_param_t *p_light_auto;
static esp_rmaker_param_t *p_alarm_power;
static esp_rmaker_param_t *p_alarm_test;
static esp_rmaker_param_t *p_alarm_status;

static SemaphoreHandle_t s_rm_mutex;

/* ======================= write callback ======================= */
static esp_err_t write_cb(const esp_rmaker_device_t *device, const esp_rmaker_param_t *param,
                          const esp_rmaker_param_val_t val, void *priv_data,
                          esp_rmaker_write_ctx_t *ctx)
{
    (void)priv_data;
    const bool from_init = (ctx && ctx->src == ESP_RMAKER_REQ_SRC_INIT);

    ESP_LOGI(TAG, "write %s.%s (src: %s)",
             esp_rmaker_device_get_name(device), esp_rmaker_param_get_name(param),
             ctx ? esp_rmaker_device_cb_src_to_str(ctx->src) : "?");

    /* Map parameter */
    voice_param_t vp;
    if (param == p_light_power)       vp = VP_LIGHT_POWER;
    else if (param == p_light_bri)    vp = VP_LIGHT_BRIGHTNESS;
    else if (param == p_light_auto)   vp = VP_LIGHT_AUTO;
    else if (param == p_alarm_power)  vp = VP_ALARM_ARM;
    else if (param == p_alarm_test)   vp = VP_ALARM_TEST;
    else return ESP_OK;

    const int v = (vp == VP_LIGHT_BRIGHTNESS) ? val.val.i : (int)val.val.b;

    if (from_init) {
        /* Values restored from NVS at boot: apply directly, never disable Auto Mode */
        switch (vp) {
        case VP_LIGHT_POWER:      app_post_cmd(CMD_LIGHT_POWER, v, true);      break;
        case VP_LIGHT_BRIGHTNESS: app_post_cmd(CMD_LIGHT_BRIGHTNESS, v, true); break;
        case VP_LIGHT_AUTO:       app_post_cmd(CMD_LIGHT_AUTO, v, true);       break;
        case VP_ALARM_ARM:        app_post_cmd(CMD_ALARM_ARM, v, true);        break;
        case VP_ALARM_TEST:       return ESP_OK;                               /* never at boot */
        }
    } else {
        /* Google Assistant / Alexa / app / schedules -> Task 4 (coalesce + normalise) */
        app_voice_submit(vp, v, ctx ? (int)ctx->src : -1);
    }
    esp_rmaker_param_update(param, val);
    return ESP_OK;
}

/* ======================= events ======================= */
static void rmaker_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)data;

    if (base == RMAKER_COMMON_EVENT) {
        switch (id) {
        case RMAKER_MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "RainMaker MQTT connected");
            xEventGroupSetBits(g_sys_events, SYS_RMAKER_CONNECTED_BIT);
            app_set_banner("CLOUD ONLINE", 3000);
            break;
        case RMAKER_MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "RainMaker MQTT disconnected");
            xEventGroupClearBits(g_sys_events, SYS_RMAKER_CONNECTED_BIT);
            break;
        case RMAKER_EVENT_REBOOT:
            app_set_banner("REBOOTING...", 10000);
            break;
        case RMAKER_EVENT_WIFI_RESET:
            app_set_banner("WIFI RESET...", 10000);
            break;
        case RMAKER_EVENT_FACTORY_RESET:
            app_set_banner("FACTORY RESET...", 10000);
            break;
        default:
            break;
        }
    } else if (base == RMAKER_EVENT) {
        switch (id) {
        case RMAKER_EVENT_INIT_DONE:
            ESP_LOGI(TAG, "RainMaker init done");
            break;
        case RMAKER_EVENT_CLAIM_STARTED:
            app_set_banner("CLAIMING...", 10000);
            break;
        case RMAKER_EVENT_CLAIM_SUCCESSFUL:
            app_set_banner("CLAIM OK", 3000);
            break;
        case RMAKER_EVENT_CLAIM_FAILED:
            app_set_banner("CLAIM FAILED", 5000);
            break;
        default:
            break;
        }
    } else if (base == RMAKER_OTA_EVENT) {
        switch (id) {
        case RMAKER_OTA_EVENT_STARTING:
            app_set_banner("OTA STARTING", 10000);
            break;
        case RMAKER_OTA_EVENT_SUCCESSFUL:
            app_set_banner("OTA OK, REBOOT", 10000);
            break;
        case RMAKER_OTA_EVENT_FAILED:
            app_set_banner("OTA FAILED", 5000);
            break;
        default:
            break;
        }
    }
}

/* ======================= reporters ======================= */
static inline bool cloud_up(void)
{
    return (xEventGroupGetBits(g_sys_events) & SYS_RMAKER_CONNECTED_BIT) != 0;
}

static void push(esp_rmaker_param_t *p, esp_rmaker_param_val_t v)
{
    if (!cloud_up()) {
        esp_rmaker_param_update(p, v);           /* offline: full state is published on reconnect */
    } else if (esp_rmaker_mqtt_is_budget_available()) {
        esp_rmaker_param_update_and_report(p, v);
    }
    /* online but MQTT budget empty: skip, keep budget for alerts. The value still
     * differs from the stored one, so the next telemetry cycle retries it. */
}

static void put_float(esp_rmaker_param_t *p, float v, float eps)
{
    esp_rmaker_param_val_t *cur = esp_rmaker_param_get_val(p);
    if (cur && fabsf(cur->val.f - v) < eps) {
        return;
    }
    push(p, esp_rmaker_float(v));
}

static void put_int(esp_rmaker_param_t *p, int v)
{
    esp_rmaker_param_val_t *cur = esp_rmaker_param_get_val(p);
    if (cur && cur->val.i == v) {
        return;
    }
    push(p, esp_rmaker_int(v));
}

static void put_bool(esp_rmaker_param_t *p, bool v)
{
    esp_rmaker_param_val_t *cur = esp_rmaker_param_get_val(p);
    if (cur && cur->val.b == v) {
        return;
    }
    push(p, esp_rmaker_bool(v));
}

static void put_str(esp_rmaker_param_t *p, const char *v)
{
    esp_rmaker_param_val_t *cur = esp_rmaker_param_get_val(p);
    if (cur && cur->val.s && strcmp(cur->val.s, v) == 0) {
        return;
    }
    push(p, esp_rmaker_str(v));
}

void app_rmaker_report_climate(float temp_c, float hum_pct, float light_pct, bool climate_valid)
{
    static int64_t last_beat_us;
    if (!s_rm_mutex || xSemaphoreTake(s_rm_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return;
    }
    /* Deadband per value; heartbeat forces a full report once a minute */
    const int64_t now   = esp_timer_get_time();
    const bool    beat  = (now - last_beat_us) >= (int64_t)TELE_HEARTBEAT_MS * 1000;
    const float   t_eps = beat ? 0.05f : TELE_DEADBAND_TEMP_C;
    const float   h_eps = beat ? 0.05f : TELE_DEADBAND_HUM_PCT;

    if (climate_valid) {
        put_float(p_temp, roundf(temp_c * 10.0f) / 10.0f, t_eps);
        put_float(p_hum,  roundf(hum_pct * 10.0f) / 10.0f, h_eps);
    }
    const int light = (int)lroundf(light_pct);
    esp_rmaker_param_val_t *cur = esp_rmaker_param_get_val(p_ambient);
    if (beat || !cur || abs(cur->val.i - light) >= TELE_DEADBAND_LIGHT_PCT) {
        put_int(p_ambient, light);
    }
    if (beat) {
        last_beat_us = now;
    }
    xSemaphoreGive(s_rm_mutex);
}

void app_rmaker_report_light(bool power, int brightness, bool auto_mode)
{
    if (!s_rm_mutex || xSemaphoreTake(s_rm_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return;
    }
    put_bool(p_light_power, power);
    put_int(p_light_bri, brightness);
    put_bool(p_light_auto, auto_mode);
    xSemaphoreGive(s_rm_mutex);
}

void app_rmaker_report_alarm(bool armed, const char *status, bool test_buzzer)
{
    if (!s_rm_mutex || xSemaphoreTake(s_rm_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return;
    }
    put_bool(p_alarm_power, armed);
    put_str(p_alarm_status, status);
    put_bool(p_alarm_test, test_buzzer);
    xSemaphoreGive(s_rm_mutex);
}

/* ======================= init ======================= */
esp_err_t app_rmaker_init(void)
{
    s_rm_mutex = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_rm_mutex, ESP_ERR_NO_MEM, TAG, "mutex");

    ESP_RETURN_ON_ERROR(esp_event_handler_register(RMAKER_COMMON_EVENT, ESP_EVENT_ANY_ID, rmaker_event_handler, NULL), TAG, "ev");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(RMAKER_EVENT, ESP_EVENT_ANY_ID, rmaker_event_handler, NULL), TAG, "ev");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(RMAKER_OTA_EVENT, ESP_EVENT_ANY_ID, rmaker_event_handler, NULL), TAG, "ev");

    esp_rmaker_config_t rm_cfg = { .enable_time_sync = false };
    esp_rmaker_node_t *node = esp_rmaker_node_init(&rm_cfg, "Smart Room Guardian", "Climate & Lighting Guardian");
    ESP_RETURN_ON_FALSE(node, ESP_FAIL, TAG, "node init");

    /* ---------- Room Climate ---------- */
    s_climate_dev = esp_rmaker_temp_sensor_device_create("Room Climate", NULL, 0.0f);
    p_temp = esp_rmaker_device_get_param_by_type(s_climate_dev, ESP_RMAKER_PARAM_TEMPERATURE);

    p_hum = esp_rmaker_param_create("Humidity", "esp.param.humidity", esp_rmaker_float(0.0f), PROP_FLAG_READ);
    esp_rmaker_param_add_ui_type(p_hum, ESP_RMAKER_UI_TEXT);
    esp_rmaker_device_add_param(s_climate_dev, p_hum);

    p_ambient = esp_rmaker_param_create("Ambient Light", "custom.param.ambient-light", esp_rmaker_int(0), PROP_FLAG_READ);
    esp_rmaker_param_add_ui_type(p_ambient, ESP_RMAKER_UI_TEXT);
    esp_rmaker_device_add_param(s_climate_dev, p_ambient);
    esp_rmaker_node_add_device(node, s_climate_dev);

    /* ---------- Room Light ---------- */
    s_light_dev = esp_rmaker_lightbulb_device_create("Room Light", NULL, false);
    esp_rmaker_device_add_cb(s_light_dev, write_cb, NULL);
    p_light_power = esp_rmaker_device_get_param_by_type(s_light_dev, ESP_RMAKER_PARAM_POWER);

    p_light_bri = esp_rmaker_brightness_param_create(ESP_RMAKER_DEF_BRIGHTNESS_NAME, 50);
    esp_rmaker_device_add_param(s_light_dev, p_light_bri);

    p_light_auto = esp_rmaker_param_create("Auto Mode", ESP_RMAKER_PARAM_TOGGLE, esp_rmaker_bool(true),
                                           PROP_FLAG_READ | PROP_FLAG_WRITE | PROP_FLAG_PERSIST);
    esp_rmaker_param_add_ui_type(p_light_auto, ESP_RMAKER_UI_TOGGLE);
    esp_rmaker_device_add_param(s_light_dev, p_light_auto);
    esp_rmaker_node_add_device(node, s_light_dev);

    /* ---------- Thermal Alarm ---------- */
    s_alarm_dev = esp_rmaker_switch_device_create("Thermal Alarm", NULL, true);
    esp_rmaker_device_add_cb(s_alarm_dev, write_cb, NULL);
    p_alarm_power = esp_rmaker_device_get_param_by_type(s_alarm_dev, ESP_RMAKER_PARAM_POWER);

    p_alarm_test = esp_rmaker_param_create("Test Buzzer", ESP_RMAKER_PARAM_TOGGLE, esp_rmaker_bool(false),
                                           PROP_FLAG_READ | PROP_FLAG_WRITE);
    esp_rmaker_param_add_ui_type(p_alarm_test, ESP_RMAKER_UI_TOGGLE);
    esp_rmaker_device_add_param(s_alarm_dev, p_alarm_test);

    p_alarm_status = esp_rmaker_param_create("Status", "custom.param.alarm-status", esp_rmaker_str("ARMED"),
                                             PROP_FLAG_READ);
    esp_rmaker_param_add_ui_type(p_alarm_status, ESP_RMAKER_UI_TEXT);
    esp_rmaker_device_add_param(s_alarm_dev, p_alarm_status);
    esp_rmaker_node_add_device(node, s_alarm_dev);

    ESP_RETURN_ON_FALSE(p_temp && p_light_power && p_alarm_power, ESP_FAIL, TAG, "std params missing");

    /* ---------- Sync g_state from persisted (NVS) param values ---------- */
    if (app_state_lock(portMAX_DELAY)) {
        esp_rmaker_param_val_t *v;
        if ((v = esp_rmaker_param_get_val(p_light_power)))  g_state.light_power      = v->val.b;
        if ((v = esp_rmaker_param_get_val(p_light_bri)))    g_state.light_brightness = v->val.i;
        if ((v = esp_rmaker_param_get_val(p_light_auto)))   g_state.auto_mode        = v->val.b;
        if ((v = esp_rmaker_param_get_val(p_alarm_power)))  g_state.alarm_armed      = v->val.b;
        ESP_LOGI(TAG, "restored: light=%d bri=%d auto=%d armed=%d",
                 g_state.light_power, g_state.light_brightness, g_state.auto_mode, g_state.alarm_armed);
        app_state_unlock();
    }

    /* ---------- Services: OTA (custom task), timezone, schedules ---------- */
    if (app_ota_enable() != ESP_OK) {          /* Task 5: custom OTA callback */
        ESP_LOGE(TAG, "OTA enable failed");
    }
    esp_rmaker_timezone_service_enable();
    esp_rmaker_schedule_enable();

    ESP_LOGI(TAG, "RainMaker node ready (3 devices)");
    return ESP_OK;
}