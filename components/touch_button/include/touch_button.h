// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#pragma once
#include "esp_err.h"
#include "driver/gpio.h"

/* Ёмкостная кнопка на пине ESP32-S3 с аппаратным touch-датчиком (GPIO1..14).
   cb вызывается из задачи (не из прерывания) один раз при каждом касании. */
typedef void (*touch_button_cb_t)(void);

esp_err_t touch_button_start(gpio_num_t pin, touch_button_cb_t cb);
