/*
 * dht11.c - Bit-banged DHT11 driver
 *
 * Protocol:
 *   host pulls LOW >= 18 ms  -> releases
 *   sensor: LOW 80 us, HIGH 80 us
 *   40 bits: LOW 50 us + HIGH 26-28 us (0) / 70 us (1)
 *   data = RH_int, RH_dec, T_int, T_dec, checksum
 *
 * Interrupts disabled ONLY for the timed ~4.2 ms window.
 */
#include "dht11.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "dht11";

static gpio_num_t   s_pin = GPIO_NUM_NC;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

/* Wait while line == level. Returns elapsed us, or -1 on timeout. */
static inline int wait_while_level(int level, int timeout_us)
{
    const int64_t start = esp_timer_get_time();
    int64_t elapsed = 0;
    while (gpio_get_level(s_pin) == level) {
        elapsed = esp_timer_get_time() - start;
        if (elapsed > timeout_us) {
            return -1;
        }
    }
    return (int)(esp_timer_get_time() - start);
}

esp_err_t dht11_init(gpio_num_t pin)
{
    s_pin = pin;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << pin,
        .mode         = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err == ESP_OK) {
        gpio_set_level(pin, 1);   /* release bus (idle high) */
    }
    return err;
}

esp_err_t dht11_read(float *temp_c, float *hum_pct)
{
    if (s_pin == GPIO_NUM_NC || !temp_c || !hum_pct) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t data[5] = {0};
    int fail_stage = 0;

    /* 1. Start signal: >=18 ms LOW (non-busy, scheduler keeps running) */
    gpio_set_level(s_pin, 0);
    vTaskDelay(pdMS_TO_TICKS(20));

    /* 2. Timed section - critical (~4.2 ms) */
    portENTER_CRITICAL(&s_mux);
    gpio_set_level(s_pin, 1);
    esp_rom_delay_us(30);

    if (wait_while_level(1, 100) < 0) { fail_stage = 1; goto out; }   /* sensor pulls LOW   */
    if (wait_while_level(0, 120) < 0) { fail_stage = 2; goto out; }   /* 80 us LOW response */
    if (wait_while_level(1, 120) < 0) { fail_stage = 3; goto out; }   /* 80 us HIGH         */

    for (int i = 0; i < 40; i++) {
        if (wait_while_level(0, 90) < 0) { fail_stage = 4; goto out; } /* 50 us LOW lead */
        int high_us = wait_while_level(1, 110);
        if (high_us < 0) { fail_stage = 5; goto out; }
        data[i / 8] <<= 1;
        if (high_us > 40) {
            data[i / 8] |= 1;
        }
    }

out:
    portEXIT_CRITICAL(&s_mux);
    gpio_set_level(s_pin, 1);

    if (fail_stage) {
        ESP_LOGW(TAG, "timeout at stage %d", fail_stage);
        return ESP_ERR_TIMEOUT;
    }

    uint8_t sum = (uint8_t)(data[0] + data[1] + data[2] + data[3]);
    if (sum != data[4]) {
        ESP_LOGW(TAG, "checksum fail %02x %02x %02x %02x %02x",
                 data[0], data[1], data[2], data[3], data[4]);
        return ESP_ERR_INVALID_CRC;
    }

    float h = data[0] + data[1] * 0.1f;
    float t = data[2] + (data[3] & 0x7F) * 0.1f;
    if (data[3] & 0x80) {
        t = -t;
    }
    if (h > 100.0f || t < -20.0f || t > 80.0f) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    *hum_pct = h;
    *temp_c  = t;
    return ESP_OK;
}
