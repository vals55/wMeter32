// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#pragma once
#include "esp_err.h"

/* Инициализирует TFT и запускает задачу отрисовки (раз в 500 мс): барабан показаний, расход, геркон, Wi-Fi/MQTT, время. */
esp_err_t display_ui_start(void);

/* Включает полную яркость подсветки и перезапускает таймер затемнения (можно вызывать из любой задачи). */
void display_ui_wake(void);
