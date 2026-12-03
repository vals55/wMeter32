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
#define FLOW_GAP_S         10                    /* налив: следующий импульс не позже чем через 10 с, иначе расход 0 */
#define FLOW_GAP_US        (FLOW_GAP_S * 1000000LL)

static reed_fsm_t s_fsm;
static gpio_num_t s_gpio;
static bool s_closed_level;
static uint32_t s_lpp;
static uint32_t s_session_l;
static uint32_t s_base_l;
static bool s_restored;
static bool s_provisional;          /* base из запасных показаний, не подтвержден */
static bool s_dirty;
static bool s_started;
static uint32_t s_last_total = UINT32_MAX;
static int32_t s_last_flow_x1000 = -1;
static bool s_sess_active;          /* идёт налив: два импульса подряд ближе FLOW_GAP_S */
static int64_t s_sess_start_us;     /* момент первого импульса налива (его литры в расход не входят) */
static uint32_t s_sess_l;           /* литры налива, считая со второго импульса */
static SemaphoreHandle_t s_lock;
static water_counter_cb_t s_cb;
static void *s_cb_arg;
static esp_timer_handle_t s_tm;

/* Вызывать под s_lock сразу после засчитанного импульса (s_fsm.interval_us - интервал до предыдущего) */
static void flow_on_pulse_locked(void) {
    int64_t dt = s_fsm.interval_us;
    if (dt > 0 && dt <= FLOW_GAP_US) {
        if (!s_sess_active) {
            s_sess_active = true;
            s_sess_start_us = s_fsm.last_pulse_us - dt;
            s_sess_l = 0;
        }
        s_sess_l += s_lpp;
    } else {
        s_sess_active = false;
    }
}

/* Расход, л/мин: литры налива / время от первого до последнего импульса налива. Вызывать под s_lock */
static double flow_now_locked(int64_t now) {
    if (!s_sess_active) {
        return 0.0;
    }
    if (now - s_fsm.last_pulse_us > FLOW_GAP_US) {
        s_sess_active = false;
        return 0.0;
    }
    int64_t dur = s_fsm.last_pulse_us - s_sess_start_us;
    if (dur <= 0) {
        return 0.0;
    }
    return (double)s_sess_l * 60.0e6 / (double)dur;
}

static void sample_cb(void *arg) {
    (void)arg;
    bool closed = gpio_get_level(s_gpio) == (int)s_closed_level;
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (reed_fsm_step(&s_fsm, closed, now)) {
        uint64_t t = (uint64_t)s_session_l + s_lpp;
        s_session_l = t > UINT32_MAX ? UINT32_MAX : (uint32_t)t;
        flow_on_pulse_locked();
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
    out->provisional = s_provisional;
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
    bool replaced = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_restored && !s_provisional) {
        e = ESP_ERR_INVALID_STATE;
    } else if ((uint64_t)liters + s_session_l > UINT32_MAX) {
        e = ESP_ERR_INVALID_ARG;
    } else {
        replaced = s_restored;              /* заменяем предварительное значение */
        s_base_l = liters;
        s_restored = true;
        s_provisional = false;
        s_dirty = true;
    }
    xSemaphoreGive(s_lock);
    if (e == ESP_OK) {
        ESP_LOGI(TAG, "restored%s: base=%lu L", replaced ? " (replaced fallback)" : "", (unsigned long)liters);
    }
    return e;
}

esp_err_t water_counter_restore_fallback(uint32_t liters) {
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
        s_provisional = true;
        s_dirty = true;
    }
    xSemaphoreGive(s_lock);
    if (e == ESP_OK) {
        ESP_LOGW(TAG, "fallback base=%lu L (provisional)", (unsigned long)liters);
    }
    return e;
}

esp_err_t water_counter_confirm(void) {
    if (!s_started) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t e = ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_restored && s_provisional) {
        s_provisional = false;
        s_dirty = true;                     /* уведомить и опубликовать */
        e = ESP_OK;
    }
    xSemaphoreGive(s_lock);
    if (e == ESP_OK) {
        ESP_LOGW(TAG, "fallback base confirmed");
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
    s_provisional = false;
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
            int32_t fx = (int32_t)lround(d.flow_lpm * 1000.0);
            if (d.total_l != s_last_total || fx != s_last_flow_x1000 || dirty) {
                s_last_total = d.total_l;
                s_last_flow_x1000 = fx;
                ESP_LOGI(TAG, "total=%lu L (%.3f m3) session=%lu base=%lu flow=%.3f L/min contact=%s",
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
    return xTaskCreate(notify_task, "water", 4096, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
