/*
 * app_state.h - Shared state + RTOS objects
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_bit_defs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"

#define CMD_QUEUE_LEN 16

/* Sensor sample (size-1 overwrite queue) */
typedef struct {
    float    temp_c;
    float    hum_pct;
    float    light_pct;
    bool     dht_ok;
    uint32_t seq;
} sensor_sample_t;

/* Commands into control_logic_task (cloud, button, timers) */
typedef enum {
    CMD_LIGHT_POWER = 0,
    CMD_LIGHT_BRIGHTNESS,
    CMD_LIGHT_AUTO,
    CMD_ALARM_ARM,
    CMD_TEST_BUZZER,
    CMD_TEST_DONE,
    CMD_BTN_SHORT,
    CMD_BTN_IGNORED,
    CMD_WIFI_RESET,
    CMD_FACTORY_RESET,
} app_cmd_type_t;

typedef struct {
    app_cmd_type_t type;
    int            value;
    bool           from_init;   /* restored from NVS at boot -> never disables Auto Mode */
} app_cmd_t;

/* Global application state (guarded by g_state_mutex) */
typedef struct {
    /* climate */
    float   temp_c;
    float   hum_pct;
    float   light_pct;
    bool    sensor_valid;       /* at least one good DHT11 read */
    bool    light_valid;        /* at least one LDR read */
    bool    dht_ok;             /* last DHT11 read ok */
    bool    temp_high;
    bool    hum_high;

    /* room light */
    bool    light_power;
    int     light_brightness;
    bool    auto_mode;

    /* thermal alarm */
    bool    alarm_armed;
    bool    alarm_triggered;
    bool    buzzer_silenced;
    bool    test_active;

    /* OLED banner (line 8) */
    char    banner[22];
    int64_t banner_until_us;
} app_state_t;

/* System event bits */
#define SYS_WIFI_CONNECTED_BIT      BIT0
#define SYS_PROV_ACTIVE_BIT         BIT1
#define SYS_RMAKER_CONNECTED_BIT    BIT2
#define SYS_OTA_ACTIVE_BIT          BIT3    /* firmware download in progress */

/* Alert event bits (consumed by push_notification_task) */
#define ALERT_TEMP_BIT              BIT0    /* set every hot sample while armed  */
#define ALERT_HUM_BIT               BIT1    /* set every humid sample while armed */
#define ALERT_CLEAR_BIT             BIT2    /* set once when a triggered alarm clears */
#define ALERT_FAULT_BIT             BIT3    /* set once after N consecutive DHT11 failures */
#define ALERT_ALL_BITS              (ALERT_TEMP_BIT | ALERT_HUM_BIT | ALERT_CLEAR_BIT | ALERT_FAULT_BIT)

extern QueueHandle_t      g_sensor_queue;
extern QueueHandle_t      g_cmd_queue;
extern QueueSetHandle_t   g_ctrl_set;
extern SemaphoreHandle_t  g_state_mutex;
extern EventGroupHandle_t g_sys_events;
extern EventGroupHandle_t g_alert_events;
extern app_state_t        g_state;

void app_state_init(void);
bool app_state_lock(TickType_t wait);
void app_state_unlock(void);
bool app_state_snapshot(app_state_t *out, TickType_t wait);

/* Lock must NOT be held by caller */
void app_set_banner(const char *msg, uint32_t duration_ms);
/* Lock MUST be held by caller */
void app_set_banner_locked(const char *msg, uint32_t duration_ms);

/* Non-blocking (safe from timer callbacks / event handlers) */
bool app_post_cmd(app_cmd_type_t type, int value, bool from_init);

const char *app_alarm_state_str(const app_state_t *s);