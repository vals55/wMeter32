// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#include "status_led.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static gpio_num_t s_pin = GPIO_NUM_NC;
static int s_on;
static int s_flash_ms = 40;
static volatile bool s_portal;
static esp_timer_handle_t s_tm;

static void led_set(bool on) {
    if (s_pin != GPIO_NUM_NC) {
        gpio_set_level(s_pin, on ? s_on : !s_on);
    }
}

static void off_cb(void *arg) {
    (void)arg;
    led_set(s_portal);          /* в режиме портала после вспышки остаёмся включёнными */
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
    led_set(true);                       /* самопроверка при старте */
    vTaskDelay(pdMS_TO_TICKS(300));
    led_set(false);
    return ESP_OK;
}

void status_led_portal(bool on) {
    s_portal = on;
    led_set(on);
}

void status_led_flash(void) {
    if (s_pin == GPIO_NUM_NC || s_portal || !s_tm) {
        return;
    }
    esp_timer_stop(s_tm);               /* повторная вспышка продлевается */
    led_set(true);
    esp_timer_start_once(s_tm, (uint64_t)s_flash_ms * 1000ULL);
}
