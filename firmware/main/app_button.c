/*
 * app_button.c - Event-driven button (ISR -> debounce timer -> command queue)
 */
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"

#include "app_config.h"
#include "app_state.h"
#include "app_button.h"

static const char *TAG = "button";

static TimerHandle_t    s_debounce_timer;
static volatile bool    s_pressed;
static volatile int64_t s_press_us;

static void button_isr(void *arg)
{
    (void)arg;
    BaseType_t hp_woken = pdFALSE;
    xTimerResetFromISR(s_debounce_timer, &hp_woken);
    if (hp_woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static void debounce_cb(TimerHandle_t t)
{
    (void)t;
    const int     level = gpio_get_level(PIN_BUTTON);
    const int64_t now   = esp_timer_get_time();

    if (level == 0 && !s_pressed) {
        s_press_us = now;
        s_pressed  = true;
        return;
    }
    if (level == 1 && s_pressed) {
        s_pressed = false;
        uint32_t ms = (uint32_t)((now - s_press_us) / 1000);
        ESP_LOGI(TAG, "released after %lu ms", (unsigned long)ms);

        if (ms < BTN_SHORT_MAX_MS) {
            app_post_cmd(CMD_BTN_SHORT, 0, false);
        } else if (ms >= BTN_WIFI_MIN_MS && ms <= BTN_WIFI_MAX_MS) {
            app_post_cmd(CMD_WIFI_RESET, 0, false);
        } else if (ms >= BTN_FACTORY_MIN_MS) {
            app_post_cmd(CMD_FACTORY_RESET, 0, false);
        } else {
            app_post_cmd(CMD_BTN_IGNORED, (int)ms, false);
        }
    }
}

esp_err_t app_button_init(void)
{
    s_debounce_timer = xTimerCreate("btn_db", pdMS_TO_TICKS(BTN_DEBOUNCE_MS), pdFALSE, NULL, debounce_cb);
    ESP_RETURN_ON_FALSE(s_debounce_timer, ESP_ERR_NO_MEM, TAG, "timer");

    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_BUTTON,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_ANYEDGE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "gpio");

    esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(PIN_BUTTON, button_isr, NULL), TAG, "isr add");
    ESP_LOGI(TAG, "button on GPIO%d ready", PIN_BUTTON);
    return ESP_OK;
}

uint32_t app_button_hold_ms(void)
{
    if (!s_pressed) {
        return 0;
    }
    return (uint32_t)((esp_timer_get_time() - s_press_us) / 1000);
}
