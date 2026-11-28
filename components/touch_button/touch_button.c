// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#include "touch_button.h"
#include <stdbool.h>
#include "driver/touch_sens.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "board_config.h"

static const char *TAG = "touch";

#define POLL_MS 50

static volatile bool s_active;
static touch_button_cb_t s_cb;
static touch_sensor_handle_t s_sens;
static touch_channel_handle_t s_chan;

static bool IRAM_ATTR on_active(touch_sensor_handle_t sens, const touch_active_event_data_t *event, void *ctx) {
    s_active = true;
    return false;
}

static bool IRAM_ATTR on_inactive(touch_sensor_handle_t sens, const touch_inactive_event_data_t *event, void *ctx) {
    s_active = false;
    return false;
}

static void touch_task(void *arg) {
    bool was = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        bool now = s_active;
        if (now && !was) {
            ESP_LOGI(TAG, "touch");
            if (s_cb) {
                s_cb();
            }
        }
        was = now;
    }
}

esp_err_t touch_button_start(gpio_num_t pin, touch_button_cb_t cb) {
    if (pin < GPIO_NUM_1 || pin > GPIO_NUM_14) {
        return ESP_ERR_INVALID_ARG;               /* у ESP32-S3 touch-каналы только на GPIO1..14 */
    }
    s_cb = cb;
    int ch = (int)pin;                            /* номер канала = номер GPIO */

    touch_sensor_sample_config_t sample_cfg[TOUCH_SAMPLE_CFG_NUM] = {
        TOUCH_SENSOR_V2_DEFAULT_SAMPLE_CONFIG(500, TOUCH_VOLT_LIM_L_0V5, TOUCH_VOLT_LIM_H_2V2)
    };
    touch_sensor_config_t sens_cfg = TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(TOUCH_SAMPLE_CFG_NUM, sample_cfg);
    esp_err_t e = touch_sensor_new_controller(&sens_cfg, &s_sens);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "new_controller: %s", esp_err_to_name(e));
        return e;
    }
    touch_channel_config_t chan_cfg = {
        .active_thresh = { 2000 },
        .charge_speed = TOUCH_CHARGE_SPEED_7,
        .init_charge_volt = TOUCH_INIT_CHARGE_VOLT_DEFAULT,
    };
    e = touch_sensor_new_channel(s_sens, ch, &chan_cfg, &s_chan);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "new_channel: %s", esp_err_to_name(e));
        return e;
    }
    touch_sensor_filter_config_t filter_cfg = TOUCH_SENSOR_DEFAULT_FILTER_CONFIG();
    e = touch_sensor_config_filter(s_sens, &filter_cfg);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "config_filter: %s", esp_err_to_name(e));
        return e;
    }

    /* калибровка: несколько замеров без касания, порог = доля от значения покоя */
    e = touch_sensor_enable(s_sens);
    for (int i = 0; e == ESP_OK && i < 3; i++) {
        e = touch_sensor_trigger_oneshot_scanning(s_sens, 2000);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "calibration scan: %s", esp_err_to_name(e));
        return e;
    }
    touch_sensor_disable(s_sens);
    uint32_t bench = 0;
    touch_channel_read_data(s_chan, TOUCH_CHAN_DATA_TYPE_BENCHMARK, &bench);
    uint32_t thr = (uint32_t)(((uint64_t)bench * TOUCH_THRESH_PERMILLE) / 1000);
    if (bench == 0 || bench >= 0x3FFFFF || thr == 0) {
        ESP_LOGW(TAG, "benchmark %lu looks wrong, using default threshold 2000", (unsigned long)bench);
        thr = 2000;
    }
    chan_cfg.active_thresh[0] = thr;
    e = touch_sensor_reconfig_channel(s_chan, &chan_cfg);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "reconfig_channel: %s", esp_err_to_name(e));
        return e;
    }
    ESP_LOGI(TAG, "GPIO%d: benchmark=%lu, threshold=%lu", (int)pin, (unsigned long)bench, (unsigned long)thr);

    touch_event_callbacks_t cbs = {
        .on_active = on_active,
        .on_inactive = on_inactive,
    };
    e = touch_sensor_register_callbacks(s_sens, &cbs, NULL);
    if (e == ESP_OK) {
        e = touch_sensor_enable(s_sens);
    }
    if (e == ESP_OK) {
        e = touch_sensor_start_continuous_scanning(s_sens);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "start: %s", esp_err_to_name(e));
        return e;
    }
    return xTaskCreate(touch_task, "touch", 3072, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
