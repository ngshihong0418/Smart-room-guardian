/*
 * app_ota.c - Task 5: OTA Update Task
 *
 * Flow:
 *   RainMaker dashboard OTA job -> MQTT -> app_ota_cb() (RainMaker context)
 *     -> request queue -> ota_update_task (this file, own 8 KB stack, low priority)
 *     -> pre-checks -> esp_rmaker_ota_default_cb() (HTTPS download, version check,
 *        status reports, reboot) -> result notified back to app_ota_cb()
 *
 * Pre-checks (reported to the dashboard):
 *   - image fits the passive OTA slot          else REJECTED
 *   - thermal alarm not TRIGGERED              else REJECTED (retry when cleared)
 *   - Wi-Fi RSSI and free heap logged; weak link warned
 * While downloading: SYS_OTA_ACTIVE_BIT pauses telemetry, OLED shows "OTA UPDATING".
 * Sensing, auto-light, local alarm and buzzer keep running (higher priority tasks).
 * Rollback: CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y; RainMaker marks the new image
 * valid after it reconnects to the cloud, otherwise the bootloader rolls back.
 */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include <esp_rmaker_ota.h>

#include "app_config.h"
#include "app_state.h"
#include "app_ota.h"

static const char *TAG = "ota";

typedef struct {
    esp_rmaker_ota_handle_t handle;
    esp_rmaker_ota_data_t  *data;
    TaskHandle_t            caller;
} ota_req_t;

static QueueHandle_t      s_req_q;
static volatile esp_err_t s_result = ESP_FAIL;

/* ---------- runs in RainMaker's OTA context: hand over and wait ---------- */
static esp_err_t app_ota_cb(esp_rmaker_ota_handle_t handle, esp_rmaker_ota_data_t *data)
{
    ota_req_t req = { .handle = handle, .data = data, .caller = xTaskGetCurrentTaskHandle() };
    if (xQueueSend(s_req_q, &req, 0) != pdTRUE) {
        esp_rmaker_ota_report_status(handle, OTA_STATUS_REJECTED, "Another OTA is already running");
        return ESP_FAIL;
    }
    if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(OTA_MAX_WAIT_MS)) == 0) {
        ESP_LOGE(TAG, "OTA task did not finish in %d s", OTA_MAX_WAIT_MS / 1000);
        return ESP_ERR_TIMEOUT;
    }
    return s_result;
}

esp_err_t app_ota_enable(void)
{
    s_req_q = xQueueCreate(1, sizeof(ota_req_t));
    if (!s_req_q) {
        return ESP_ERR_NO_MEM;
    }
    esp_rmaker_ota_config_t cfg = {
        .server_cert = ESP_RMAKER_OTA_DEFAULT_SERVER_CERT,
        .ota_cb      = app_ota_cb,
    };
    return esp_rmaker_ota_enable(&cfg, OTA_USING_TOPICS);
}

/* ---------- boot report ---------- */
static void log_running_image(void)
{
    const esp_app_desc_t   *app     = esp_app_get_description();
    const esp_partition_t  *running = esp_ota_get_running_partition();
    esp_ota_img_states_t    state;

    ESP_LOGI(TAG, "running %s v%s from %s @0x%06lx (built %s %s)",
             app->project_name, app->version, running->label,
             (unsigned long)running->address, app->date, app->time);

    if (esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGW(TAG, "new image PENDING_VERIFY - becomes valid after cloud reconnect, else rollback");
        app_set_banner("NEW FW VERIFYING", 8000);
    }
}

/* ---------- pre-checks + download ---------- */
static esp_err_t handle_request(const ota_req_t *r)
{
    const int64_t t0 = esp_timer_get_time();
    ESP_LOGW(TAG, "OTA request: %lu bytes", (unsigned long)r->data->filesize);

    /* 1. fits the passive slot */
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (!next) {
        esp_rmaker_ota_report_status(r->handle, OTA_STATUS_FAILED, "No OTA partition");
        return ESP_FAIL;
    }
    if (r->data->filesize > next->size) {
        char info[64];
        snprintf(info, sizeof(info), "Image %lu B > slot %lu B",
                 (unsigned long)r->data->filesize, (unsigned long)next->size);
        esp_rmaker_ota_report_status(r->handle, OTA_STATUS_REJECTED, info);
        ESP_LOGE(TAG, "%s", info);
        return ESP_FAIL;
    }

    /* 2. safety: never reboot the guardian during an active thermal alarm */
    app_state_t s;
    if (app_state_snapshot(&s, pdMS_TO_TICKS(100)) && s.alarm_triggered) {
        esp_rmaker_ota_report_status(r->handle, OTA_STATUS_REJECTED,
                                     "Thermal alarm active - retry after it clears");
        app_set_banner("OTA BLOCKED: ALARM", 5000);
        ESP_LOGW(TAG, "rejected: thermal alarm TRIGGERED");
        return ESP_FAIL;
    }

    /* 3. link + memory health (informational) */
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        ESP_LOGI(TAG, "Wi-Fi RSSI %d dBm%s", ap.rssi, ap.rssi < OTA_MIN_RSSI_DBM ? " (weak, may be slow)" : "");
    }
    ESP_LOGI(TAG, "free heap %lu B, target slot %s @0x%06lx",
             (unsigned long)esp_get_free_heap_size(), next->label, (unsigned long)next->address);

    /* 4. download + flash + verify (RainMaker default handler) */
    xEventGroupSetBits(g_sys_events, SYS_OTA_ACTIVE_BIT);
    app_set_banner("OTA DOWNLOADING", OTA_MAX_WAIT_MS);

    esp_err_t err = esp_rmaker_ota_default_cb(r->handle, r->data);

    xEventGroupClearBits(g_sys_events, SYS_OTA_ACTIVE_BIT);
    const long long secs = (long long)((esp_timer_get_time() - t0) / 1000000);

    if (err == ESP_OK) {
        ESP_LOGW(TAG, "OTA success in %lld s - rebooting into %s", secs, next->label);
        app_set_banner("OTA OK, REBOOTING", 10000);
    } else {
        ESP_LOGE(TAG, "OTA failed after %lld s: %s", secs, esp_err_to_name(err));
        app_set_banner("OTA FAILED", 5000);
    }
    return err;
}

void ota_update_task(void *arg)
{
    (void)arg;
    log_running_image();

    for (;;) {
        ota_req_t req;
        if (xQueueReceive(s_req_q, &req, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        s_result = handle_request(&req);
        xTaskNotifyGive(req.caller);
    }
}