// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#include "stats_push.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "settings.h"
#include "wifi_mgr.h"
#include "water_counter.h"
#include "ntp_sync.h"

static const char *TAG = "stats";

#define STATS_TIMEOUT_MS  10000
#define STATS_RETRY_MS    15000
#define STATS_FIRST_MS    10000

static char s_body[640];

static int build_json(char *out, size_t n) {
    const settings_t *c = settings_get();
    water_counter_data_t d = { 0 };
    bool ok = water_counter_get(&d) == ESP_OK && d.restored && !d.provisional;
    time_t ts = ntp_sync_is_synced() ? time(NULL) : 0;

    int o = snprintf(out, n,
        "{\"device\":\"%s\",\"fw\":\"%s\",\"ts\":%lld,\"uptime_s\":%lld,\"rssi\":%d,",
        c->hostname, FIRMWARE_VERSION, (long long)ts,
        (long long)(esp_timer_get_time() / 1000000), wifi_mgr_rssi());
    if (o < 0 || o >= (int)n) {
        return -1;      /* иначе n - o ниже станет огромным */
    }
    if (ok) {
        o += snprintf(out + o, n - o,
            "\"total_m3\":%lu.%03lu,\"liters\":%lu,\"flow_lpm\":%.1f,\"pulses\":%lu,\"liters_per_pulse\":%lu}",
            (unsigned long)(d.total_l / 1000u), (unsigned long)(d.total_l % 1000u), (unsigned long)d.total_l,
            d.flow_lpm, (unsigned long)d.pulses, (unsigned long)water_counter_lpp());
    } else {
        o += snprintf(out + o, n - o, "\"total_m3\":null,\"pulses\":%lu}", (unsigned long)d.pulses);
    }
    return o >= (int)n ? -1 : o;
}

static esp_err_t stats_send_once(void) {
    const settings_t *c = settings_get();
    if (c->stats_uri[0] == '\0') return ESP_ERR_INVALID_STATE;

    int len = build_json(s_body, sizeof(s_body));
    if (len < 0) return ESP_ERR_NO_MEM;

    esp_http_client_config_t cfg = {
        .url = c->stats_uri,
        .method = HTTP_METHOD_POST,
        .timeout_ms = STATS_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,   /* нужен только для https:// */
    };
    esp_http_client_handle_t h = esp_http_client_init(&cfg);
    if (!h) return ESP_ERR_NO_MEM;
    esp_http_client_set_header(h, "Content-Type", "application/json");
    esp_http_client_set_post_field(h, s_body, len);

    esp_err_t e = esp_http_client_perform(h);
    if (e == ESP_OK) {
        int code = esp_http_client_get_status_code(h);
        if (code < 200 || code >= 300) {
            ESP_LOGW(TAG, "server answered HTTP %d", code);
            e = ESP_FAIL;
        } else {
            ESP_LOGI(TAG, "sent %d bytes, HTTP %d", len, code);
        }
    } else {
        ESP_LOGW(TAG, "post failed: %s", esp_err_to_name(e));
    }
    esp_http_client_cleanup(h);
    return e;
}

static void stats_task(void *arg) {
    vTaskDelay(pdMS_TO_TICKS(STATS_FIRST_MS));
    for (;;) {
        uint32_t wait_ms;
        if (!wifi_mgr_is_connected()) {
            wait_ms = STATS_RETRY_MS;
        } else {
            wait_ms = stats_send_once() == ESP_OK ? settings_get()->stats_period_s * 1000UL
                                                  : STATS_RETRY_MS;
        }
        vTaskDelay(pdMS_TO_TICKS(wait_ms));
    }
}

esp_err_t stats_push_start(void) {
    const settings_t *c = settings_get();
    if (c->stats_uri[0] == '\0') {
        ESP_LOGI(TAG, "stats_uri is empty, statistics push disabled");
        return ESP_OK;
    }
    ESP_LOGI(TAG, "push to %s every %lu s", c->stats_uri, (unsigned long)c->stats_period_s);
    return xTaskCreate(stats_task, "stats", 6144, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
 
 
