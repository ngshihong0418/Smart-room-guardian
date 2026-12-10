/*
 * ssd1306.c - Minimal SSD1306 128x32 (0.91") driver (ESP-IDF v6 i2c_master)
 * Diagnostics: power-up delay, full I2C bus scan, auto address 0x3C/0x3D, init retries.
 */
#include <string.h>
#include "esp_log.h"
#include "esp_check.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ssd1306.h"
#include "font5x7.h"

static const char *TAG = "ssd1306";

#define FB_SIZE (SSD1306_WIDTH * SSD1306_ROWS)

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static uint8_t s_fb[FB_SIZE];
static uint8_t s_tx[FB_SIZE + 1];
static bool    s_ready;

static esp_err_t send_cmds(const uint8_t *cmds, size_t n)
{
    uint8_t buf[32];
    if (n > sizeof(buf) - 1) {
        return ESP_ERR_INVALID_SIZE;
    }
    buf[0] = 0x00;                       /* Co=0, D/C=0 -> command stream */
    memcpy(&buf[1], cmds, n);
    return i2c_master_transmit(s_dev, buf, n + 1, 100);
}

/* Logs every ACKing address on the bus */
static int i2c_scan(void)
{
    int found = 0;
    ESP_LOGI(TAG, "I2C scan (SDA/SCL as configured)...");
    for (uint8_t a = 0x08; a < 0x78; a++) {
        if (i2c_master_probe(s_bus, a, 50) == ESP_OK) {
            ESP_LOGI(TAG, "  device ACK at 0x%02X", a);
            found++;
        }
    }
    if (!found) {
        ESP_LOGE(TAG, "  no I2C devices found -> check VCC/GND, SDA=D4(GPIO6), SCL=D8(GPIO8), swapped lines");
    }
    return found;
}

esp_err_t ssd1306_init(gpio_num_t sda, gpio_num_t scl, uint8_t addr, uint32_t scl_hz)
{
    /* OLED charge pump / internal reset needs time after power-up */
    vTaskDelay(pdMS_TO_TICKS(100));

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port          = -1,                 /* auto-select */
        .sda_io_num        = sda,
        .scl_io_num        = scl,
        .clk_source        = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_bus), TAG, "bus init");
    ESP_LOGI(TAG, "I2C bus SDA=GPIO%d SCL=GPIO%d", sda, scl);

    i2c_scan();

    /* Try configured address, then the other common SSD1306 address */
    uint8_t candidates[2] = { addr, (uint8_t)(addr == 0x3C ? 0x3D : 0x3C) };
    uint8_t use = 0;
    for (int i = 0; i < 2 && !use; i++) {
        for (int attempt = 0; attempt < 3; attempt++) {
            if (i2c_master_probe(s_bus, candidates[i], 100) == ESP_OK) {
                use = candidates[i];
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    if (!use) {
        ESP_LOGE(TAG, "no OLED ACK at 0x3C or 0x3D");
        return ESP_ERR_NOT_FOUND;
    }
    if (use != addr) {
        ESP_LOGW(TAG, "OLED found at 0x%02X (configured 0x%02X) - using 0x%02X", use, addr, use);
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = use,
        .scl_speed_hz    = scl_hz,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev), TAG, "add dev");

    static const uint8_t init_seq[] = {
        0xAE,             /* display off */
        0xD5, 0x80,       /* clock div */
        0xA8, 0x1F,       /* multiplex 32 */
        0xD3, 0x00,       /* offset 0 */
        0x40,             /* start line 0 */
        0x8D, 0x14,       /* charge pump on */
        0x20, 0x00,       /* horizontal addressing */
        0xA1,             /* segment remap */
        0xC8,             /* COM scan dec */
        0xDA, 0x02,       /* COM pins (128x32) */
        0x81, 0x8F,       /* contrast */
        0xD9, 0xF1,       /* pre-charge */
        0xDB, 0x40,       /* VCOMH */
        0xA4,             /* resume RAM */
        0xA6,             /* normal (not inverted) */
        0x2E,             /* scroll off */
        0xAF,             /* display on */
    };

    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 3 && err != ESP_OK; attempt++) {
        err = send_cmds(init_seq, sizeof(init_seq));
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "init seq attempt %d failed: %s", attempt + 1, esp_err_to_name(err));
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    ESP_RETURN_ON_ERROR(err, TAG, "init seq");

    s_ready = true;
    ssd1306_clear();
    err = ssd1306_flush();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "first flush failed: %s", esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "OLED 128x32 ready @0x%02X", use);
    return ESP_OK;
}

bool ssd1306_ready(void)
{
    return s_ready;
}

void ssd1306_clear(void)
{
    memset(s_fb, 0, sizeof(s_fb));
}

void ssd1306_fill_row(int row, bool on)
{
    if (row < 0 || row >= SSD1306_ROWS) {
        return;
    }
    memset(&s_fb[row * SSD1306_WIDTH], on ? 0xFF : 0x00, SSD1306_WIDTH);
}

static void draw_char(int x, int row, char c, bool invert)
{
    if (x < 0 || x + 6 > SSD1306_WIDTH || row < 0 || row >= SSD1306_ROWS) {
        return;
    }
    uint8_t uc = (uint8_t)c;
    if (uc < 0x20 || uc > 0x7F) {
        uc = '?';
    }
    const uint8_t *glyph = font5x7[uc - 0x20];
    uint8_t *dst = &s_fb[row * SSD1306_WIDTH + x];
    for (int i = 0; i < 5; i++) {
        dst[i] = invert ? (uint8_t)~glyph[i] : glyph[i];
    }
    dst[5] = invert ? 0xFF : 0x00;
}

void ssd1306_draw_text(int col, int row, const char *text, bool invert)
{
    int x = col * 6;
    while (text && *text && x + 6 <= SSD1306_WIDTH) {
        draw_char(x, row, *text++, invert);
        x += 6;
    }
}

esp_err_t ssd1306_flush(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    static const uint8_t window[] = { 0x21, 0x00, SSD1306_WIDTH - 1, 0x22, 0x00, SSD1306_ROWS - 1 };
    ESP_RETURN_ON_ERROR(send_cmds(window, sizeof(window)), TAG, "window");
    s_tx[0] = 0x40;                       /* data stream */
    memcpy(&s_tx[1], s_fb, FB_SIZE);
    return i2c_master_transmit(s_dev, s_tx, sizeof(s_tx), 200);
}