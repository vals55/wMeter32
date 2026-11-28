// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#include "status_led.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define KEEP_PERIOD_US 250000      /* состояние подтверждается каждые 250 мс */

static gpio_num_t s_pin = GPIO_NUM_NC;
static int s_on;
static int s_flash_ms = 40;
static volatile bool s_portal;
static volatile bool s_flashing;
static esp_timer_handle_t s_tm;
static esp_timer_handle_t s_keep;

static void led_set(bool on) {
    if (s_pin != GPIO_NUM_NC) {
        gpio_set_level(s_pin, on ? s_on : !s_on);
    }
}

static void off_cb(void *arg) {
    (void)arg;
    s_flashing = false;
    led_set(s_portal);          /* в режиме портала после вспышки остаёмся включёнными */
}

/* Периодически возвращаем светодиод в нужное состояние: если вывод кто-то перенастроил, портал не "погаснет" */
static void keep_cb(void *arg) {
    (void)arg;
    if (!s_flashing) {
        led_set(s_portal);
    }
}

esp_err_t status_led_init(gpio_num_t pin, int on_level, int flash_ms) {
    s_pin = pin;
    s_on = on_level ? 1 : 0;
    s_flash_ms = flash_ms > 0 ? flash_ms : 40;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t e = gpio_config(&io);
    if (e != ESP_OK) {
        s_pin = GPIO_NUM_NC;
        return e;
    }
    const esp_timer_create_args_t ta = { .callback = off_cb, .name = "status_led" };
    e = esp_timer_create(&ta, &s_tm);
    if (e != ESP_OK) {
        return e;
    }
    const esp_timer_create_args_t tk = { .callback = keep_cb, .name = "status_keep" };
    e = esp_timer_create(&tk, &s_keep);
    if (e != ESP_OK) {
        return e;
    }
    led_set(true);                       /* самопроверка при старте */
    vTaskDelay(pdMS_TO_TICKS(300));
    led_set(false);
    return esp_timer_start_periodic(s_keep, KEEP_PERIOD_US);
}

/* Без логов: вызывается из задачи кнопки и других задач с небольшим стеком */
void status_led_portal(bool on) {
    s_portal = on;
    s_flashing = false;
    led_set(on);
}

void status_led_flash(void) {
    if (s_pin == GPIO_NUM_NC || s_portal || !s_tm) {
        return;
    }
    esp_timer_stop(s_tm);               /* повторная вспышка продлевается */
    s_flashing = true;
    led_set(true);
    esp_timer_start_once(s_tm, (uint64_t)s_flash_ms * 1000ULL);
}
