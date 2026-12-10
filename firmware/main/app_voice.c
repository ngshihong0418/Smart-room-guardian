/*
 * app_voice.c - Task 4: Voice Assistant Control
 *
 * Google Assistant and Alexa reach the node through the RainMaker cloud as
 * ordinary parameter writes (source ESP_RMAKER_REQ_SRC_CLOUD, same as the app).
 * One spoken command often arrives as several writes ("set the light to 30 %"
 * -> Brightness, sometimes followed by Power). This task:
 *   1. blocks on a voice command queue (fed by the write callback)
 *   2. coalesces writes arriving within VOICE_COALESCE_MS into one command
 *   3. normalises it:
 *        brightness 0 %                -> light OFF
 *        "turn on" while brightness <10 -> brightness 100 %
 *        explicit Auto Mode ON          -> overrides manual values in same batch
 *        brightness clamped to 0..100
 *   4. forwards clean commands to control_logic_task (command queue)
 *   5. shows the result on the OLED and logs latency
 */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include <esp_rmaker_core.h>

#include "app_config.h"
#include "app_state.h"
#include "app_voice.h"

static const char *TAG = "voice";

typedef struct {
    voice_param_t param;
    int           value;
    int           src;
    int64_t       t_us;
} voice_req_t;

typedef struct {
    bool    has_pow, pow;
    bool    has_bri;
    int     bri;
    bool    has_auto, auto_mode;
    bool    has_arm, arm;
    bool    has_test, test;
    int     src;
    int     writes;
    int64_t first_us;
} voice_batch_t;

static QueueHandle_t s_voice_q;
static uint32_t      s_cmd_count;

esp_err_t app_voice_init(void)
{
    s_voice_q = xQueueCreate(VOICE_QUEUE_LEN, sizeof(voice_req_t));
    return s_voice_q ? ESP_OK : ESP_ERR_NO_MEM;
}

bool app_voice_submit(voice_param_t param, int value, int src)
{
    if (!s_voice_q) {
        return false;
    }
    voice_req_t r = { .param = param, .value = value, .src = src, .t_us = esp_timer_get_time() };
    if (xQueueSend(s_voice_q, &r, 0) != pdTRUE) {
        ESP_LOGW(TAG, "voice queue full, write dropped");
        return false;
    }
    return true;
}

static void merge(voice_batch_t *b, const voice_req_t *r)
{
    b->writes++;
    switch (r->param) {               /* last write in the window wins */
    case VP_LIGHT_POWER:      b->has_pow  = true; b->pow       = r->value != 0; break;
    case VP_LIGHT_BRIGHTNESS: b->has_bri  = true; b->bri       = r->value;      break;
    case VP_LIGHT_AUTO:       b->has_auto = true; b->auto_mode = r->value != 0; break;
    case VP_ALARM_ARM:        b->has_arm  = true; b->arm       = r->value != 0; break;
    case VP_ALARM_TEST:       b->has_test = true; b->test      = r->value != 0; break;
    }
}

static const char *src_str(int src)
{
    if (src < 0) {
        return "unknown";
    }
    return esp_rmaker_device_cb_src_to_str((esp_rmaker_req_src_t)src);
}

static void process(voice_batch_t *b)
{
    app_state_t s;
    int cur_bri = 50;
    if (app_state_snapshot(&s, pdMS_TO_TICKS(50))) {
        cur_bri = s.light_brightness;
    }

    /* ---------- normalise ---------- */
    if (b->has_bri) {
        if (b->bri < 0)   b->bri = 0;
        if (b->bri > 100) b->bri = 100;
        if (b->bri == 0) {                       /* "set light to 0 %" == off */
            b->has_bri = false;
            b->has_pow = true;
            b->pow     = false;
        }
    }
    if (b->has_pow && b->pow && !b->has_bri && cur_bri < 10) {
        b->has_bri = true;                       /* "turn on" must actually light the room */
        b->bri     = 100;
    }
    if (b->has_auto && b->auto_mode) {           /* explicit Auto Mode wins in same batch */
        b->has_pow = false;
        b->has_bri = false;
    }

    /* ---------- forward to control_logic_task ---------- */
    char banner[22] = "";
    if (b->has_pow) {
        app_post_cmd(CMD_LIGHT_POWER, b->pow, false);
        snprintf(banner, sizeof(banner), "CLOUD: LIGHT %s", b->pow ? "ON" : "OFF");
    }
    if (b->has_bri) {
        app_post_cmd(CMD_LIGHT_BRIGHTNESS, b->bri, false);
        snprintf(banner, sizeof(banner), "CLOUD: LIGHT %d%%", b->bri);
    }
    if (b->has_auto) {
        app_post_cmd(CMD_LIGHT_AUTO, b->auto_mode, false);
        snprintf(banner, sizeof(banner), "CLOUD: AUTO %s", b->auto_mode ? "ON" : "OFF");
    }
    if (b->has_arm) {
        app_post_cmd(CMD_ALARM_ARM, b->arm, false);
        snprintf(banner, sizeof(banner), "CLOUD: ALARM %s", b->arm ? "ARMED" : "OFF");
    }
    if (b->has_test) {
        app_post_cmd(CMD_TEST_BUZZER, b->test, false);
        snprintf(banner, sizeof(banner), "CLOUD: BUZZER TEST");
    }
    if (banner[0]) {
        app_set_banner(banner, 3000);
    }

    s_cmd_count++;
    ESP_LOGI(TAG, "cmd #%lu from %s: %d write(s) -> pow=%s bri=%s auto=%s arm=%s test=%s, %lld ms",
             (unsigned long)s_cmd_count, src_str(b->src), b->writes,
             b->has_pow ? (b->pow ? "on" : "off") : "-",
             b->has_bri ? "set" : "-",
             b->has_auto ? (b->auto_mode ? "on" : "off") : "-",
             b->has_arm ? (b->arm ? "on" : "off") : "-",
             b->has_test ? (b->test ? "on" : "off") : "-",
             (long long)((esp_timer_get_time() - b->first_us) / 1000));
    if (b->has_bri) {
        ESP_LOGI(TAG, "  brightness -> %d %%", b->bri);
    }
}

void voice_assistant_task(void *arg)
{
    (void)arg;
    voice_req_t   r;
    voice_batch_t b;
    const TickType_t window = pdMS_TO_TICKS(VOICE_COALESCE_MS);

    ESP_LOGI(TAG, "started (coalesce window %d ms)", VOICE_COALESCE_MS);

    for (;;) {
        if (xQueueReceive(s_voice_q, &r, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        memset(&b, 0, sizeof(b));
        b.src      = r.src;
        b.first_us = r.t_us;
        merge(&b, &r);

        /* collect the rest of the same spoken command */
        const TickType_t start = xTaskGetTickCount();
        for (;;) {
            TickType_t elapsed = xTaskGetTickCount() - start;
            if (elapsed >= window) {
                break;
            }
            if (xQueueReceive(s_voice_q, &r, window - elapsed) != pdTRUE) {
                break;
            }
            merge(&b, &r);
        }
        process(&b);
    }
}