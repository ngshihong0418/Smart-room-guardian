/*
 * Smart Adaptive Room Climate & Lighting Guardian
 * EGB 4143 Real-Time Embedded Systems - IoT Project 2
 * ESP-IDF v6.1 | Seeed Studio XIAO ESP32C3 | ESP RainMaker + Espressif Insights
 *
 * Boot order (matters):
 *   NVS -> RTOS objects -> drivers -> Wi-Fi init -> voice queue -> RainMaker node/devices
 *   -> Insights -> esp_rmaker_start() -> Wi-Fi start / BLE provisioning -> tasks
 */
#include "esp_log.h"
#include "nvs_flash.h"
#include <esp_rmaker_core.h>

#include "app_config.h"
#include "app_state.h"
#include "app_drivers.h"
#include "app_button.h"
#include "dht11.h"
#include "ssd1306.h"
#include "app_wifi.h"
#include "app_rmaker.h"
#include "app_insights.h"
#include "app_tasks.h"
#include "app_voice.h"

static const char *TAG = "app_main";

static void splash(void)
{
    if (!ssd1306_ready()) {
        return;
    }
    ssd1306_clear();
    ssd1306_fill_row(0, true);
    ssd1306_draw_text(1, 0, "SMART ROOM GUARDIAN", true);
    ssd1306_draw_text(0, 1, "EGB4143 RTES IoT P2", false);
    ssd1306_draw_text(0, 2, "XIAO ESP32C3", false);
    ssd1306_draw_text(0, 3, "Booting...", false);
    ssd1306_flush();
}

void app_main(void)
{
    ESP_LOGI(TAG, "=== Smart Room Guardian boot ===");

    /* 1. NVS */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* 2. Queues / mutex / event groups */
    app_state_init();

    /* 3. Hardware */
    ESP_ERROR_CHECK(led_pwm_init());
    ESP_ERROR_CHECK(buzzer_init());
    ESP_ERROR_CHECK(ldr_adc_init());
    ESP_ERROR_CHECK(dht11_init(PIN_DHT11));
    if (ssd1306_init(PIN_I2C_SDA, PIN_I2C_SCL, OLED_I2C_ADDR, OLED_I2C_HZ) != ESP_OK) {
        ESP_LOGW(TAG, "OLED not found - continuing without display");
    }
    splash();
    ESP_ERROR_CHECK(app_button_init());

    /* 4. Network stack (event loop needed by RainMaker) */
    ESP_ERROR_CHECK(app_wifi_init());

    /* 5. Voice command queue (must exist before RainMaker write callbacks) */
    ESP_ERROR_CHECK(app_voice_init());

    /* 6. RainMaker node + 3 devices + OTA/timezone/schedules */
    ESP_ERROR_CHECK(app_rmaker_init());

    /* 7. Insights (needs node id) */
    app_insights_init();

    /* 8. RainMaker core */
    ESP_ERROR_CHECK(esp_rmaker_start());

    /* 9. Connect or provision */
    err = app_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi start failed: %s - hold button 3-5 s to re-provision",
                 esp_err_to_name(err));
    }

    /* 10. Application tasks */
    app_tasks_start();
}