/*
 * app_insights.c - Espressif Insights using RainMaker MQTT as transport
 * Custom metrics: temp (C), hum (%), light (%)
 * Plus heap / Wi-Fi metrics, network variables, error logs, core dumps (sdkconfig).
 */
#include "sdkconfig.h"
#include "esp_log.h"
#include "app_insights.h"

static const char *TAG = "app_insights";

#ifdef CONFIG_ESP_INSIGHTS_ENABLED

#include <string.h>
#include "esp_event.h"
#include <esp_insights.h>
#include <esp_diagnostics.h>
#include <esp_diagnostics_metrics.h>
#include <esp_rmaker_core.h>
#include <esp_rmaker_mqtt.h>
#include <esp_rmaker_common_events.h>

#define INSIGHTS_TOPIC_SUFFIX   "diagnostics/from-node"
#define INSIGHTS_TOPIC_RULE     "insights_message_delivery"
#define INSIGHTS_LOG_TYPE       (ESP_DIAG_LOG_TYPE_ERROR | ESP_DIAG_LOG_TYPE_WARNING | ESP_DIAG_LOG_TYPE_EVENT)

#define METRIC_TAG    "room"
#define METRIC_PATH   "room.climate"

static bool s_enabled;

static int insights_data_send(void *data, size_t len)
{
    char topic[128];
    int msg_id = -1;
    if (data == NULL) {
        return 0;
    }
    if (esp_rmaker_get_node_id() == NULL) {
        return -1;
    }
    if (!esp_rmaker_mqtt_is_budget_available()) {
        return ESP_FAIL;   /* silent; Insights retries later */
    }
    esp_rmaker_create_mqtt_topic(topic, sizeof(topic), INSIGHTS_TOPIC_SUFFIX, INSIGHTS_TOPIC_RULE);
    esp_rmaker_mqtt_publish(topic, data, len, RMAKER_MQTT_QOS1, &msg_id);
    return msg_id;
}

static void rmaker_common_event_handler(void *arg, esp_event_base_t base, int32_t id, void *event_data)
{
    (void)arg;
    if (base != RMAKER_COMMON_EVENT || event_data == NULL) {
        return;
    }
    esp_insights_transport_event_data_t data;
    switch (id) {
    case RMAKER_MQTT_EVENT_PUBLISHED:
        memset(&data, 0, sizeof(data));
        data.msg_id = *(int *)event_data;
        esp_event_post(INSIGHTS_EVENT, INSIGHTS_EVENT_TRANSPORT_SEND_SUCCESS, &data, sizeof(data), portMAX_DELAY);
        break;
#ifdef CONFIG_MQTT_REPORT_DELETED_MESSAGES
    case RMAKER_MQTT_EVENT_MSG_DELETED:
        memset(&data, 0, sizeof(data));
        data.msg_id = *(int *)event_data;
        esp_event_post(INSIGHTS_EVENT, INSIGHTS_EVENT_TRANSPORT_SEND_FAILED, &data, sizeof(data), portMAX_DELAY);
        break;
#endif
    default:
        break;
    }
}

esp_err_t app_insights_init(void)
{
    esp_insights_config_t cfg = {
        .log_type      = INSIGHTS_LOG_TYPE,
        .node_id       = esp_rmaker_get_node_id(),
        .alloc_ext_ram = false,          /* XIAO ESP32C3: no PSRAM */
    };
    esp_insights_transport_config_t transport = {
        .callbacks.data_send = insights_data_send,
    };

    esp_insights_transport_register(&transport);
    esp_event_handler_register(RMAKER_COMMON_EVENT, ESP_EVENT_ANY_ID, rmaker_common_event_handler, NULL);

    esp_err_t err = esp_insights_enable(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_insights_enable failed: %s", esp_err_to_name(err));
        return err;
    }

#ifdef CONFIG_DIAG_ENABLE_METRICS
    esp_diag_metrics_register(METRIC_TAG, "temp",  "Temperature (C)",   METRIC_PATH, ESP_DIAG_DATA_TYPE_FLOAT);
    esp_diag_metrics_register(METRIC_TAG, "hum",   "Humidity (%)",      METRIC_PATH, ESP_DIAG_DATA_TYPE_FLOAT);
    esp_diag_metrics_register(METRIC_TAG, "light", "Ambient Light (%)", METRIC_PATH, ESP_DIAG_DATA_TYPE_FLOAT);
#endif

    s_enabled = true;
    ESP_LOGI(TAG, "Insights enabled (node %s)", cfg.node_id ? cfg.node_id : "?");
    return ESP_OK;
}

void app_insights_record(float temp_c, float hum_pct, float light_pct, bool climate_valid)
{
    if (!s_enabled) {
        return;
    }
#ifdef CONFIG_DIAG_ENABLE_METRICS
    if (climate_valid) {
        esp_diag_metrics_add_float("temp", temp_c);
        esp_diag_metrics_add_float("hum", hum_pct);
    }
    esp_diag_metrics_add_float("light", light_pct);
#else
    (void)temp_c; (void)hum_pct; (void)light_pct; (void)climate_valid;
#endif
}

#else /* !CONFIG_ESP_INSIGHTS_ENABLED */

esp_err_t app_insights_init(void)
{
    ESP_LOGW(TAG, "Insights disabled in sdkconfig");
    return ESP_OK;
}

void app_insights_record(float temp_c, float hum_pct, float light_pct, bool climate_valid)
{
    (void)temp_c; (void)hum_pct; (void)light_pct; (void)climate_valid;
}

#endif
