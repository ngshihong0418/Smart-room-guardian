/*
 * app_wifi.c - Wi-Fi STA, BLE provisioning, event-driven reconnect
 *
 * Auto-recovery: WIFI_EVENT_STA_DISCONNECTED -> one-shot software timer
 * with exponential backoff (2 s .. 30 s) -> esp_wifi_connect().
 * No task ever blocks waiting for Wi-Fi.
 */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_check.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"
#include <network_provisioning/manager.h>
#include <network_provisioning/scheme_ble.h>
#include "qrcode.h"

#include "app_config.h"
#include "app_state.h"
#include "app_wifi.h"

static const char *TAG = "app_wifi";

#define PROV_QR_VERSION   "v1"
#define PROV_TRANSPORT    "ble"
#define QRCODE_BASE_URL   "https://rainmaker.espressif.com/qrcode.html"

static TimerHandle_t s_reconnect_timer;
static uint32_t      s_retry_ms = WIFI_RETRY_MIN_MS;
static uint32_t      s_retry_count;
static char          s_service_name[16];
static char          s_pop[12];

/* ---------------- reconnect ---------------- */
static void schedule_reconnect(void)
{
    ESP_LOGW(TAG, "reconnect in %lu ms", (unsigned long)s_retry_ms);
    xTimerChangePeriod(s_reconnect_timer, pdMS_TO_TICKS(s_retry_ms), 0);  /* also starts it */
    s_retry_ms = (s_retry_ms * 2 > WIFI_RETRY_MAX_MS) ? WIFI_RETRY_MAX_MS : s_retry_ms * 2;
}

static void reconnect_timer_cb(TimerHandle_t t)
{
    (void)t;
    EventBits_t b = xEventGroupGetBits(g_sys_events);
    if (b & (SYS_PROV_ACTIVE_BIT | SYS_WIFI_CONNECTED_BIT)) {
        return;
    }
    ESP_LOGI(TAG, "reconnect attempt #%lu", (unsigned long)++s_retry_count);
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK && err != ESP_ERR_WIFI_CONN) {
        ESP_LOGW(TAG, "esp_wifi_connect: %s", esp_err_to_name(err));
        schedule_reconnect();
    }
}

/* ---------------- events ---------------- */
static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START:
            esp_wifi_connect();
            break;
        case WIFI_EVENT_STA_DISCONNECTED: {
            wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data;
            xEventGroupClearBits(g_sys_events, SYS_WIFI_CONNECTED_BIT);
            ESP_LOGW(TAG, "disconnected (reason %d)", d ? d->reason : -1);
            if (!(xEventGroupGetBits(g_sys_events) & SYS_PROV_ACTIVE_BIT)) {
                schedule_reconnect();     /* provisioning manager handles retries itself */
            }
            break;
        }
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "got IP " IPSTR, IP2STR(&e->ip_info.ip));
        xTimerStop(s_reconnect_timer, 0);
        s_retry_ms    = WIFI_RETRY_MIN_MS;
        s_retry_count = 0;
        xEventGroupSetBits(g_sys_events, SYS_WIFI_CONNECTED_BIT);
        app_set_banner("WIFI CONNECTED", 3000);
    } else if (base == NETWORK_PROV_EVENT) {
        switch (id) {
        case NETWORK_PROV_START:
            ESP_LOGI(TAG, "BLE provisioning started: %s  PoP: %s", s_service_name, s_pop);
            xEventGroupSetBits(g_sys_events, SYS_PROV_ACTIVE_BIT);
            break;
        case NETWORK_PROV_WIFI_CRED_RECV: {
            wifi_sta_config_t *c = (wifi_sta_config_t *)data;
            ESP_LOGI(TAG, "credentials received, SSID: %s", c ? (const char *)c->ssid : "?");
            app_set_banner("CREDS RECEIVED", 3000);
            break;
        }
        case NETWORK_PROV_WIFI_CRED_FAIL:
            ESP_LOGE(TAG, "provisioning failed - check SSID/password, retry from app");
            app_set_banner("PROV FAILED", 5000);
            break;
        case NETWORK_PROV_WIFI_CRED_SUCCESS:
            ESP_LOGI(TAG, "provisioning successful");
            app_set_banner("PROV OK", 3000);
            break;
        case NETWORK_PROV_END:
            network_prov_mgr_deinit();   /* frees BLE stack memory */
            xEventGroupClearBits(g_sys_events, SYS_PROV_ACTIVE_BIT);
            break;
        default:
            break;
        }
    }
}

/* ---------------- QR ---------------- */
static void print_prov_qr(void)
{
    char payload[150];
    snprintf(payload, sizeof(payload),
             "{\"ver\":\"%s\",\"name\":\"%s\",\"pop\":\"%s\",\"transport\":\"%s\"}",
             PROV_QR_VERSION, s_service_name, s_pop, PROV_TRANSPORT);

    ESP_LOGI(TAG, "Scan this QR code from the ESP RainMaker app:");
    esp_qrcode_config_t cfg = ESP_QRCODE_CONFIG_DEFAULT();
    esp_qrcode_generate(&cfg, payload);
    ESP_LOGI(TAG, "If QR is not visible, open in browser:\n%s?data=%s", QRCODE_BASE_URL, payload);
    ESP_LOGI(TAG, "Manual: device %s  PoP %s", s_service_name, s_pop);
}

/* ---------------- public ---------------- */
esp_err_t app_wifi_init(void)
{
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif");
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "wifi init");

    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL), TAG, "reg");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL), TAG, "reg");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(NETWORK_PROV_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL), TAG, "reg");

    s_reconnect_timer = xTimerCreate("wifi_rc", pdMS_TO_TICKS(WIFI_RETRY_MIN_MS), pdFALSE, NULL, reconnect_timer_cb);
    ESP_RETURN_ON_FALSE(s_reconnect_timer, ESP_ERR_NO_MEM, TAG, "timer");

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_service_name, sizeof(s_service_name), "PROV_%02X%02X%02X", mac[3], mac[4], mac[5]);
    snprintf(s_pop, sizeof(s_pop), "%02x%02x%02x%02x",
             mac[2] ^ 0xA5, mac[3] ^ 0x5A, mac[4] ^ 0xC3, mac[5] ^ 0x3C);
    return ESP_OK;
}

esp_err_t app_wifi_start(void)
{
    network_prov_mgr_config_t cfg = {
        .scheme               = network_prov_scheme_ble,
        .scheme_event_handler = NETWORK_PROV_SCHEME_BLE_EVENT_HANDLER_FREE_BTDM,
    };
    ESP_RETURN_ON_ERROR(network_prov_mgr_init(cfg), TAG, "prov init");

    bool provisioned = false;
    ESP_RETURN_ON_ERROR(network_prov_mgr_is_wifi_provisioned(&provisioned), TAG, "prov check");

    if (!provisioned) {
        xEventGroupSetBits(g_sys_events, SYS_PROV_ACTIVE_BIT);
        ESP_RETURN_ON_ERROR(network_prov_mgr_start_provisioning(NETWORK_PROV_SECURITY_1,
                                                                (const void *)s_pop,
                                                                s_service_name, NULL),
                            TAG, "start prov");
        print_prov_qr();
    } else {
        ESP_LOGI(TAG, "already provisioned, starting STA");
        network_prov_mgr_deinit();
        ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode");
        ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start");
    }
    return ESP_OK;
}
