/*
 * app_config.h - Pin map, thresholds, timing
 * Board: Seeed Studio XIAO ESP32C3
 */
#pragma once

#include "driver/gpio.h"
#include "hal/adc_types.h"

/* ---------------- Pin map (XIAO label -> GPIO) ---------------- */
#define PIN_LDR_GPIO            GPIO_NUM_3      /* D1  - ADC1_CH3 */
#define LDR_ADC_UNIT            ADC_UNIT_1
#define LDR_ADC_CHANNEL         ADC_CHANNEL_3
#define PIN_DHT11               GPIO_NUM_4      /* D2 */
#define PIN_BUTTON              GPIO_NUM_5      /* D3  - to GND, internal pull-up */
#define PIN_I2C_SDA             GPIO_NUM_6      /* D4 */
#define PIN_I2C_SCL             GPIO_NUM_8      /* D8  - moved from D5/GPIO7 (faulty); strapping pin, I2C pull-up keeps it high */
#define PIN_LED_PWM             GPIO_NUM_21     /* D6  - LEDC PWM (U0TXD, console moved to USB) */
#define PIN_BUZZER              GPIO_NUM_10     /* D10 - active buzzer (via NPN) */

/* ---------------- OLED ---------------- */
#define OLED_I2C_ADDR           0x3C
#define OLED_I2C_HZ             400000

/* ---------------- LDR scaling ----------------
 * ESP32-C3 ADC @ 12 dB attenuation is linear up to ~2500 mV.
 * LDR on top (3.3 V side) -> brighter = higher voltage. */
#define LDR_FULL_SCALE_MV       2500
#define LDR_SAMPLES             8

/* ---------------- Task periods ---------------- */
#define SENSOR_PERIOD_MS        2500
#define TELEMETRY_PERIOD_MS     5000
#define OLED_PERIOD_MS          500
#define ALERT_COOLDOWN_MS       60000   /* per alarm notification type */
#define FAULT_COOLDOWN_MS       600000  /* sensor-fault notification */
#define NOTIFY_RETRY_MS         5000    /* re-check deferred notifications while offline */
#define DHT_FAULT_COUNT         5       /* consecutive DHT11 failures -> fault notification */

/* ---------------- Cloud telemetry rate control (MQTT budget) ----------------
 * RainMaker allows a limited number of MQTT publishes (budget refills slowly).
 * Report climate only on real change or as a periodic heartbeat. */
#define TELE_DEADBAND_TEMP_C    0.3f    /* report temperature when it moves >= 0.3 C */
#define TELE_DEADBAND_HUM_PCT   1.0f    /* report humidity when it moves >= 1 % */
#define TELE_DEADBAND_LIGHT_PCT 3       /* report ambient light when it moves >= 3 % */
#define TELE_HEARTBEAT_MS       60000   /* force a climate report at least once a minute */

/* ---------------- Thermal alarm thresholds (with hysteresis) ---------------- */
#define TEMP_ALARM_C            35.0f
#define TEMP_CLEAR_C            34.0f
#define HUM_ALARM_PCT           80.0f
#define HUM_CLEAR_PCT           78.0f

/* ---------------- Auto lighting ---------------- */
#define AUTO_LIGHT_ON_PCT       45.0f   /* LED on when ambient < 45 % */
#define AUTO_LIGHT_OFF_PCT      50.0f   /* LED off when ambient > 50 % (hysteresis) */
#define AUTO_MIN_BRIGHTNESS     20      /* brightness at 45 % ambient */

/* ---------------- Button timing ---------------- */
#define BTN_DEBOUNCE_MS         30
#define BTN_SHORT_MAX_MS        1000
#define BTN_WIFI_MIN_MS         3000
#define BTN_WIFI_MAX_MS         5000
#define BTN_FACTORY_MIN_MS      8000

/* ---------------- Buzzer ---------------- */
#define BUZZER_TOGGLE_MS        250
#define BUZZER_TEST_MS          3000

/* ---------------- Wi-Fi auto-recovery backoff ---------------- */
#define WIFI_RETRY_MIN_MS       2000
#define WIFI_RETRY_MAX_MS       30000

/* ---------------- Voice assistant (Task 4) ---------------- */
#define VOICE_QUEUE_LEN         8
#define VOICE_COALESCE_MS       300     /* writes of one spoken command arrive within this window */

/* ---------------- OTA (Task 5) ---------------- */
#define OTA_MAX_WAIT_MS         900000  /* 15 min upper bound for one update */
#define OTA_MIN_RSSI_DBM        (-80)   /* below this: warn about slow download */

/* ---------------- Task config (single core RISC-V) ---------------- */
#define PRIO_SENSOR_TASK        6
#define PRIO_CONTROL_TASK       5
#define PRIO_NOTIFY_TASK        4
#define PRIO_TELEMETRY_TASK     3
#define PRIO_OLED_TASK          2
#define PRIO_VOICE_TASK         4
#define PRIO_OTA_TASK           2       /* below sensing/control: download never delays them */

#define STACK_SENSOR_TASK       3072
#define STACK_CONTROL_TASK      4096
#define STACK_NOTIFY_TASK       4096
#define STACK_TELEMETRY_TASK    5120
#define STACK_OLED_TASK         3072
#define STACK_VOICE_TASK        3072
#define STACK_OTA_TASK          8192    /* HTTPS + TLS handshake */