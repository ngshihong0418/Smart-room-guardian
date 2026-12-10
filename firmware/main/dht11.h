/*
 * dht11.h - Bit-banged DHT11 driver (critical section only during ~4 ms data window)
 */
#pragma once

#include "esp_err.h"
#include "driver/gpio.h"

esp_err_t dht11_init(gpio_num_t pin);
/* Blocks ~25 ms total (20 ms start pulse via vTaskDelay + ~4.2 ms timed read) */
esp_err_t dht11_read(float *temp_c, float *hum_pct);
