/*
 * app_drivers.h - LEDC PWM light, buzzer (software-timer pattern), LDR ADC
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

/* Room light (LEDC PWM) */
esp_err_t led_pwm_init(void);
void      led_pwm_set_pct(int pct);
int       led_pwm_get_pct(void);

/* Active buzzer - non-blocking beep pattern via FreeRTOS software timer */
esp_err_t buzzer_init(void);
void      buzzer_pattern_start(void);
void      buzzer_pattern_stop(void);
bool      buzzer_is_active(void);
void      buzzer_test_timer_start(void);   /* posts CMD_TEST_DONE after BUZZER_TEST_MS */
void      buzzer_test_timer_stop(void);

/* LDR (ADC1 oneshot + curve-fitting calibration) */
esp_err_t ldr_adc_init(void);
float     ldr_read_pct(void);
