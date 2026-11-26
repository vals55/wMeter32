// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#include "water_counter.h"
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "water";

#define SAMPLE_PERIOD_US   5000      /* опрос геркона раз в 5 мс */
#define NOTIFY_PERIOD_MS   1000
#define FLOW_MIN_HOLD_US   (30LL * 1000000LL)   /* расход держится не меньше 30 с после импульса */

static reed_fsm_t s_fsm;
static gpio_num_t s_gpio;
static bool s_closed_level;
static uint32_t s_lpp;
static uint32_t s_session_l;
static uint32_t s_base_l;
static bool s_restored;
static bool s_dirty;
static bool s_started;
static uint32_t s_last_total = UINT32_MAX;
static int32_t s_last_flow_x10 = -1;
static SemaphoreHandle_t s_lock;
static water_counter_cb_t s_cb;
static void *s_cb_arg;
static esp_timer_handle_t s_tm;

static double flow_now_locked(int64_t now) {
    if (s_fsm.last_pulse_us == 0 || s_fsm.interval_us <= 0) {
        return 0.0;
    }
    int64_t since = now - s_fsm.last_pulse_us;
    int64_t hold = s_fsm.interval_us * 2;
    if (hold < FLOW_MIN_HOLD_US) {
        hold = FLOW_MIN_HOLD_US;
    }
    if (since > hold) {
        return 0.0;
    }
    return (double)s_lpp * 60.0e6 / (double)s_fsm.interval_us;
}

static void sample_cb(void *arg) {
    (void)arg;
    bool closed = gpio_get_level(s_gpio) == (int)s_closed_level;
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (reed_fsm_step(&s_fsm, closed, now)) {
        uint64_t t = (uint64_t)s_session_l + s_lpp;
        s_session_l = t > UINT32_MAX ? UINT32_MAX : (uint32_t)t;
    }
    xSemaphoreGive(s_lock);
}

esp_err_t water_counter_get(water_counter_data_t *out) {
    if (!s_started || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    out->session_l = s_session_l;
    out->base_l = s_base_l;
    out->pulses = s_fsm.pulses;
    out->restored = s_restored;
    out->contact_closed = s_fsm.stable;
    out->armed = s_fsm.armed;
    out->flow_lpm = flow_now_locked(now);
    xSemaphoreGive(s_lock);
    uint64_t total = (uint64_t)out->base_l + out->session_l;
    if (total > UINT32_MAX) {
        total = UINT32_MAX;
    }
    out->total_l = (uint32_t)total;
    out->m3 = (double)out->total_l / 1000.0;
    return ESP_OK;
}

esp_err_t water_counter_restore(uint32_t liters) {
    if (!s_started) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t e = ESP_OK;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_restored) {
        e = ESP_ERR_INVALID_STATE;
    } else if ((uint64_t)liters + s_session_l > UINT32_MAX) {
        e = ESP_ERR_INVALID_ARG;
    } else {
        s_base_l = liters;
        s_restored = true;
        s_dirty = true;
    }
    xSemaphoreGive(s_lock);
    if (e == ESP_OK) {
        ESP_LOGI(TAG, "restored: base=%lu L", (unsigned long)liters);
    }
    return e;
}

esp_err_t water_counter_set_total_l(uint32_t liters) {
    if (!s_started) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_base_l = liters;
    s_session_l = 0;
    s_restored = true;
    s_dirty = true;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "corrected: total=%lu L", (unsigned long)liters);
    return ESP_OK;
}

esp_err_t water_counter_set_m3(double m3) {
    if (!isfinite(m3) || m3 < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    double l = round(m3 * 1000.0);
    if (l > (double)WATER_TOTAL_MAX_L) {
        return ESP_ERR_INVALID_ARG;
    }
    return water_counter_set_total_l((uint32_t)l);
}

esp_err_t water_counter_set_lpp(uint32_t lpp) {
    if (!s_started || lpp < WATER_LPP_MIN || lpp > WATER_LPP_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_lpp = lpp;
    s_dirty = true;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "liters per pulse = %lu", (unsigned long)lpp);
    return ESP_OK;
}

esp_err_t water_counter_set_timing(uint32_t debounce_ms, uint32_t rearm_ms) {
    if (!s_started || debounce_ms < WATER_DEBOUNCE_MIN || debounce_ms > WATER_DEBOUNCE_MAX ||
        rearm_ms < WATER_REARM_MIN || rearm_ms > WATER_REARM_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    reed_fsm_set_timing(&s_fsm, debounce_ms, rearm_ms);
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "debounce=%lu ms rearm=%lu ms", (unsigned long)debounce_ms, (unsigned long)rearm_ms);
    return ESP_OK;
}

uint32_t water_counter_lpp(void) {
    return s_lpp;
}

void water_counter_set_callback(water_counter_cb_t cb, void *arg) {
    s_cb_arg = arg;
    s_cb = cb;
}

static void notify_task(void *arg) {
    (void)arg;
    for (;;) {
        water_counter_data_t d;
        if (water_counter_get(&d) == ESP_OK) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            bool dirty = s_dirty;
            s_dirty = false;
            xSemaphoreGive(s_lock);
            int32_t fx = (int32_t)lround(d.flow_lpm * 10.0);
            if (d.total_l != s_last_total || fx != s_last_flow_x10 || dirty) {
                s_last_total = d.total_l;
                s_last_flow_x10 = fx;
                ESP_LOGI(TAG, "total=%lu L (%.3f m3) session=%lu base=%lu flow=%.1f L/min contact=%s",
                         (unsigned long)d.total_l, d.m3, (unsigned long)d.session_l,
                         (unsigned long)d.base_l, d.flow_lpm, d.contact_closed ? "closed" : "open");
                water_counter_cb_t cb = s_cb;
                if (cb) {
                    cb(&d, s_cb_arg);
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(NOTIFY_PERIOD_MS));
    }
}

esp_err_t water_counter_start(const water_counter_cfg_t *cfg) {
    if (s_started || !cfg || cfg->liters_per_pulse < WATER_LPP_MIN || cfg->liters_per_pulse > WATER_LPP_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        return ESP_ERR_NO_MEM;
    }
    s_gpio = cfg->gpio;
    s_closed_level = cfg->closed_level;
    s_lpp = cfg->liters_per_pulse;

    gpio_config_t gc = {
        .pin_bit_mask = 1ULL << cfg->gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = cfg->pull_up ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t e = gpio_config(&gc);
    if (e != ESP_OK) {
        return e;
    }
    vTaskDelay(pdMS_TO_TICKS(20));      /* дать подтяжке и RC-цепи установиться */

    bool closed = gpio_get_level(s_gpio) == (int)s_closed_level;
    reed_fsm_init(&s_fsm, closed, esp_timer_get_time(), cfg->debounce_ms, cfg->rearm_ms);
    ESP_LOGI(TAG, "reed on GPIO%d, %lu L/pulse, debounce %lu ms, rearm %lu ms, start state: %s",
             (int)cfg->gpio, (unsigned long)s_lpp, (unsigned long)cfg->debounce_ms,
             (unsigned long)cfg->rearm_ms, closed ? "CLOSED (no pulse counted)" : "open");
    s_started = true;

    const esp_timer_create_args_t ta = { .callback = sample_cb, .name = "reed" };
    e = esp_timer_create(&ta, &s_tm);
    if (e != ESP_OK) {
        return e;
    }
    e = esp_timer_start_periodic(s_tm, SAMPLE_PERIOD_US);
    if (e != ESP_OK) {
        return e;
    }
    return xTaskCreate(notify_task, "water", 3072, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
