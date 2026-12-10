/*
 * app_drivers.c - LEDC PWM light, buzzer, LDR ADC
 */
#include <stdatomic.h>
#include "esp_log.h"
#include "esp_check.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"

#include "app_config.h"
#include "app_state.h"
#include "app_drivers.h"

static const char *TAG = "drivers";

/* =========================== LEDC PWM =========================== */
#define LED_MODE     LEDC_LOW_SPEED_MODE
#define LED_TIMER    LEDC_TIMER_0
#define LED_CHANNEL  LEDC_CHANNEL_0
#define LED_RES      LEDC_TIMER_10_BIT
#define LED_MAX_DUTY ((1 << 10) - 1)
#define LED_FREQ_HZ  5000

static int s_led_pct = -1;

esp_err_t led_pwm_init(void)
{
    ledc_timer_config_t tcfg = {
        .speed_mode      = LED_MODE,
        .duty_resolution = LED_RES,
        .timer_num       = LED_TIMER,
        .freq_hz         = LED_FREQ_HZ,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&tcfg), TAG, "ledc timer");

    ledc_channel_config_t ccfg = {
        .gpio_num   = PIN_LED_PWM,
        .speed_mode = LED_MODE,
        .channel    = LED_CHANNEL,
        .timer_sel  = LED_TIMER,
        .duty       = 0,
        .hpoint     = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ccfg), TAG, "ledc channel");
    led_pwm_set_pct(0);
    return ESP_OK;
}

void led_pwm_set_pct(int pct)
{
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    if (pct == s_led_pct) {
        return;
    }
    uint32_t duty = (uint32_t)pct * LED_MAX_DUTY / 100;
    ledc_set_duty(LED_MODE, LED_CHANNEL, duty);
    ledc_update_duty(LED_MODE, LED_CHANNEL);
    s_led_pct = pct;
}

int led_pwm_get_pct(void)
{
    return s_led_pct < 0 ? 0 : s_led_pct;
}

/* =========================== Buzzer =========================== */
static TimerHandle_t s_buzz_timer;
static TimerHandle_t s_test_timer;
static atomic_bool   s_buzz_enabled;
static int           s_buzz_level;

static void buzz_timer_cb(TimerHandle_t t)
{
    (void)t;
    if (!atomic_load(&s_buzz_enabled)) {   /* guards late expiry after stop */
        s_buzz_level = 0;
        gpio_set_level(PIN_BUZZER, 0);
        return;
    }
    s_buzz_level = !s_buzz_level;
    gpio_set_level(PIN_BUZZER, s_buzz_level);
}

static void test_timer_cb(TimerHandle_t t)
{
    (void)t;
    app_post_cmd(CMD_TEST_DONE, 0, false);
}

esp_err_t buzzer_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_BUZZER,
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "buzzer gpio");
    gpio_set_drive_capability(PIN_BUZZER, GPIO_DRIVE_CAP_3);
    gpio_set_level(PIN_BUZZER, 0);

    s_buzz_timer = xTimerCreate("buzz", pdMS_TO_TICKS(BUZZER_TOGGLE_MS), pdTRUE, NULL, buzz_timer_cb);
    s_test_timer = xTimerCreate("buzz_test", pdMS_TO_TICKS(BUZZER_TEST_MS), pdFALSE, NULL, test_timer_cb);
    ESP_RETURN_ON_FALSE(s_buzz_timer && s_test_timer, ESP_ERR_NO_MEM, TAG, "timers");
    atomic_store(&s_buzz_enabled, false);
    return ESP_OK;
}

void buzzer_pattern_start(void)
{
    if (atomic_load(&s_buzz_enabled)) {
        return;
    }
    atomic_store(&s_buzz_enabled, true);
    s_buzz_level = 1;
    gpio_set_level(PIN_BUZZER, 1);
    xTimerStart(s_buzz_timer, 0);
}

void buzzer_pattern_stop(void)
{
    if (!atomic_load(&s_buzz_enabled)) {
        return;
    }
    atomic_store(&s_buzz_enabled, false);
    xTimerStop(s_buzz_timer, 0);
    s_buzz_level = 0;
    gpio_set_level(PIN_BUZZER, 0);
}

bool buzzer_is_active(void)
{
    return atomic_load(&s_buzz_enabled);
}

void buzzer_test_timer_start(void)
{
    xTimerReset(s_test_timer, 0);   /* (re)starts one-shot */
}

void buzzer_test_timer_stop(void)
{
    xTimerStop(s_test_timer, 0);
}

/* =========================== LDR ADC =========================== */
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t         s_cali;
static bool                      s_cali_ok;

esp_err_t ldr_adc_init(void)
{
    adc_oneshot_unit_init_cfg_t ucfg = {
        .unit_id  = LDR_ADC_UNIT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&ucfg, &s_adc), TAG, "adc unit");

    adc_oneshot_chan_cfg_t ccfg = {
        .atten    = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_adc, LDR_ADC_CHANNEL, &ccfg), TAG, "adc chan");

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cal = {
        .unit_id  = LDR_ADC_UNIT,
        .chan     = LDR_ADC_CHANNEL,
        .atten    = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    s_cali_ok = (adc_cali_create_scheme_curve_fitting(&cal, &s_cali) == ESP_OK);
#endif
    ESP_LOGI(TAG, "LDR ADC ready (calibration %s)", s_cali_ok ? "ON" : "OFF");
    return ESP_OK;
}

float ldr_read_pct(void)
{
    int sum_mv = 0, n = 0;
    for (int i = 0; i < LDR_SAMPLES; i++) {
        int raw = 0, mv = 0;
        if (adc_oneshot_read(s_adc, LDR_ADC_CHANNEL, &raw) != ESP_OK) {
            continue;
        }
        if (s_cali_ok) {
            adc_cali_raw_to_voltage(s_cali, raw, &mv);
        } else {
            mv = raw * LDR_FULL_SCALE_MV / 4095;
        }
        sum_mv += mv;
        n++;
    }
    if (n == 0) {
        return 0.0f;
    }
    float pct = (float)(sum_mv / n) * 100.0f / (float)LDR_FULL_SCALE_MV;
    if (pct < 0.0f)   pct = 0.0f;
    if (pct > 100.0f) pct = 100.0f;
    return pct;
}
