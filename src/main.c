// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#include "esp_log.h"
#include "esp_system.h"
#include "board_config.h"
#include "settings.h"
#include "wifi_mgr.h"
#include "captive_portal.h"
#include "user_button.h"
#include "touch_button.h"
#include "display_ui.h"
#include "ntp_sync.h"
#include "stats_push.h"
#include "water_counter.h"
#include "status_led.h"
#include "mqtt_mgr.h"
#include "ha_discovery.h"
#include "ota_update.h"

static const char *TAG = "main";

static void on_wifi(wifi_mgr_state_t st, void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "wifi state = %d", st);
    switch (st) {
    case WIFI_MGR_CONNECTED:
        ota_update_mark_valid();        /* новая прошивка дошла до сети - откат не нужен */
        ntp_sync_on_wifi_connected();   /* сверка времени после подключения */
        mqtt_mgr_start();               /* идемпотентно; без mqtt_host ничего не делает */
        break;
    case WIFI_MGR_AP_REQUIRED:
        ota_update_mark_valid();        /* Wi-Fi работает, прошивка жива (устройство ещё не настроено) */
        ota_update_stop();              /* порт 80 нужен порталу */
        status_led_portal(true);        /* портал настроек: светодиод горит постоянно */
        captive_portal_start();
        break;
    default:
        break;
    }
}

static void water_start(void) {
    const settings_t *c = settings_get();
    water_counter_cfg_t wc = {
        .gpio = PIN_REED,
        .liters_per_pulse = c->liters_per_pulse,
        .debounce_ms = c->debounce_ms,
        .rearm_ms = c->rearm_ms,
        .closed_level = REED_CLOSED_LEVEL,
        .pull_up = REED_PULL_UP,
    };
    if (water_counter_start(&wc) != ESP_OK) {
        ESP_LOGW(TAG, "water counter start failed");
        return;
    }
    if (c->mqtt_host[0] == '\0') {
        /* MQTT выключен - восстанавливать не откуда, берём начальные показания из настроек */
        water_counter_restore(c->initial_liters);
    }
    /* MQTT включен: счёт идёт в RAM, base придёт с retained-значением. Запасной вариант
     * (начальные показания из настроек) включается в ha_discovery только после подключения к брокеру. */
}

static void on_touch(void) {
    display_ui_wake();    /* касание: полная яркость, таймер затемнения заново */
}

static void on_portal_button(void) {
    wifi_mgr_suspend();   /* остановить попытки подключения и перейти в AP_REQUIRED */
}

void app_main(void) {
    ESP_LOGW(TAG, "reset reason: %d", (int)esp_reset_reason());   /* 1=poweron 3=sw 4=panic 5=int_wdt 6=task_wdt 15=brownout */
    ESP_ERROR_CHECK(settings_init());
    ntp_sync_init();      /* часовой пояс из настроек, сеть не нужна */

    /* светодиод активности: самопроверка вспышкой 300 мс при старте */
    if (status_led_init(PIN_STATUS_LED, STATUS_LED_ON_LEVEL, STATUS_LED_FLASH_MS) != ESP_OK) {
        ESP_LOGW(TAG, "status led init failed");
    }

    /* счётчик раньше дисплея: задача экрана сразу читает water_counter_get() */
    water_start();
    esp_err_t de = display_ui_start();
    if (de != ESP_OK) {
        ESP_LOGW(TAG, "display not available (%s), continuing without it", esp_err_to_name(de));
    }
    if (touch_button_start(PIN_TOUCH_WAKE, on_touch) != ESP_OK) {
        ESP_LOGW(TAG, "touch button not available, display will just dim");
    }
    ota_update_init();
    ha_discovery_start();   /* до Wi-Fi: регистрирует обработчики MQTT и счётчика */
    ESP_ERROR_CHECK(wifi_mgr_start(on_wifi, NULL));
    if (stats_push_start() != ESP_OK) {
        ESP_LOGW(TAG, "stats push start failed");
    }
    ESP_ERROR_CHECK(user_button_start(PIN_PORTAL_BUTTON, PORTAL_BUTTON_HOLD_MS, on_portal_button));
}
