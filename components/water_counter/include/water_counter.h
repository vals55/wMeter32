// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/gpio.h"
#include "reed_fsm.h"

/*
 * Счётчик воды с герконом. Учёт ведётся в ЛИТРАХ (целое), поэтому смена веса импульса не искажает накопленное.
 *   total_l = base_l + session_l
 *   session_l - литры, насчитанные с запуска МК (или с последней коррекции);
 *   base_l    - значение, восстановленное с MQTT после старта (или заданное коррекцией).
 * Поздний приход retained-значения с брокера не портит счёт (как в eMeter32).
 */

#define WATER_LPP_MIN       1
#define WATER_LPP_MAX       1000
#define WATER_DEBOUNCE_MIN  5
#define WATER_DEBOUNCE_MAX  1000
#define WATER_REARM_MIN     10
#define WATER_REARM_MAX     5000
#define WATER_TOTAL_MAX_L   4000000000UL   /* ~4 млн м3 */

typedef struct {
    gpio_num_t gpio;
    uint32_t   liters_per_pulse;   /* вес импульса: 1 или 10 л (1..1000) */
    uint32_t   debounce_ms;        /* устойчивое замыкание */
    uint32_t   rearm_ms;           /* устойчивое размыкание для взвода */
    bool       closed_level;       /* уровень на входе при замкнутом герконе: 0 при подтяжке к питанию */
    bool       pull_up;
} water_counter_cfg_t;

typedef struct {
    uint32_t session_l;
    uint32_t base_l;
    uint32_t total_l;
    uint32_t pulses;        /* засчитано импульсов с запуска (диагностика) */
    double   m3;
    double   flow_lpm;      /* л/мин за текущий налив (со 2-го импульса), 0 - нет налива (интервал между импульсами > 10 с) */
    bool     restored;
    bool     provisional;   /* base взят из запасных начальных показаний и еще может быть заменен retained-значением */
    bool     contact_closed;/* отфильтрованное состояние геркона */
    bool     armed;
} water_counter_data_t;

/* Вызывается из служебной задачи при изменении показаний, расхода или коррекции (не чаще раза в секунду) */
typedef void (*water_counter_cb_t)(const water_counter_data_t *d, void *arg);

esp_err_t water_counter_start(const water_counter_cfg_t *cfg);
esp_err_t water_counter_get(water_counter_data_t *out);

/* Восстановление base после старта: только значение, сохранённое ПРЕДЫДУЩИМ запуском (retained).
   Применяется один раз за запуск, повтор вернёт ESP_ERR_INVALID_STATE. После коррекции игнорируется. */
esp_err_t water_counter_restore(uint32_t liters);
/* Исключение: если base задан water_counter_restore_fallback() и не подтвержден (provisional), первое retained-значение заменяет его. */

/* Предварительный base из запасных начальных показаний (retained не пришло). Канал считается восстановленным, но
   provisional=true: публиковать нельзя, пока не вызван water_counter_confirm(). ESP_ERR_INVALID_STATE, если уже восстановлен. */
esp_err_t water_counter_restore_fallback(uint32_t liters);
/* Подтверждает предварительный base (retained нет). ESP_ERR_INVALID_STATE, если подтверждать нечего. */
esp_err_t water_counter_confirm(void);
/* Подгонка под табло прибора: base = liters, session = 0. В любой момент. */
esp_err_t water_counter_set_total_l(uint32_t liters);
esp_err_t water_counter_set_m3(double m3);
esp_err_t water_counter_set_lpp(uint32_t lpp);
esp_err_t water_counter_set_timing(uint32_t debounce_ms, uint32_t rearm_ms);
uint32_t  water_counter_lpp(void);
void water_counter_set_callback(water_counter_cb_t cb, void *arg);
