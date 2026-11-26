// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "driver/gpio.h"

/* Обычный светодиод на GPIO (на плате у разъёма USB, подпись G48).
 *   - обычный режим: погашен, при отправке данных брокеру коротко вспыхивает (status_led_flash);
 *   - режим портала: горит постоянно (status_led_portal(true)), вспышки подавляются.
 * При старте один раз вспыхивает на 300 мс: так видно, что вывод и полярность выбраны верно. */
esp_err_t status_led_init(gpio_num_t pin, int on_level, int flash_ms);
void status_led_portal(bool on);
/* Короткая вспышка; можно вызывать из любой задачи (повторный вызов продлевает вспышку) */
void status_led_flash(void);
