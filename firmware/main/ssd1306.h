/*
 * ssd1306.h - Minimal SSD1306 128x32 (0.91") driver on ESP-IDF i2c_master API
 * Text grid: 21 columns x 4 rows (6x8 px cells)
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "driver/gpio.h"

#define SSD1306_WIDTH   128
#define SSD1306_HEIGHT  32
#define SSD1306_ROWS    4
#define SSD1306_COLS    21

esp_err_t ssd1306_init(gpio_num_t sda, gpio_num_t scl, uint8_t addr, uint32_t scl_hz);
bool      ssd1306_ready(void);
void      ssd1306_clear(void);
void      ssd1306_fill_row(int row, bool on);
void      ssd1306_draw_text(int col, int row, const char *text, bool invert);
esp_err_t ssd1306_flush(void);