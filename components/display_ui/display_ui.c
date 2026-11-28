// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#include "display_ui.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "board_config.h"
#include "lcd.h"
#include "wifi_mgr.h"
#include "mqtt_mgr.h"
#include "water_counter.h"
#include "ntp_sync.h"
#include "settings.h"

static const char *TAG = "display";

#define REFRESH_MS   500

/* Подсветка: полная яркость при активности, затемнение через LCD_DIM_TIMEOUT_S секунд без касаний */
static volatile uint32_t s_wake_ms;
static volatile bool s_dimmed;

static uint32_t now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void backlight_apply(bool dim) {
    s_dimmed = dim;
    lcd_backlight_level(dim ? LCD_BL_DIM_PCT : LCD_BL_FULL_PCT);
}

void display_ui_wake(void) {
    s_wake_ms = now_ms();
    if (s_dimmed) {
        backlight_apply(false);
    }
}
#define UI_W         320

/* барабан: 5 цифр м3 (чёрное на белом) + 3 цифры литров (белое на красном), как на настоящем счётчике */
#define DRUM_SCALE   5
#define DRUM_DIGITS  8
#define DRUM_INT     5
#define BOX_W        36
#define BOX_H        54
#define BOX_GAP      2
#define DRUM_X       ((UI_W - (DRUM_DIGITS * BOX_W + (DRUM_DIGITS - 1) * BOX_GAP)) / 2)
#define DRUM_Y       36

/* Сила сигнала: 5 столбиков шириной 4 px с шагом 6 px, высота растёт от 5 до 21 px */
#define BARS_COUNT   5
#define BAR_W        4
#define BAR_STEP     6
#define BAR_H0       5
#define BAR_DH       4
#define BARS_WIDTH   (BARS_COUNT * BAR_STEP - (BAR_STEP - BAR_W))

static int rssi_level(int rssi) {
    if (rssi == 0) {
        return 0;
    }
    return rssi > -55 ? 5 : rssi > -63 ? 4 : rssi > -71 ? 3 : rssi > -79 ? 2 : rssi > -88 ? 1 : 0;
}

static void draw_bars(int x, int y, int level) {
    for (int i = 0; i < BARS_COUNT; i++) {
        int h = BAR_H0 + BAR_DH * i;
        lcd_fill_rect(x + i * BAR_STEP, y + (BAR_H0 + BAR_DH * (BARS_COUNT - 1)) - h, BAR_W, h,
                      i < level ? COL_GREEN : COL_DGRAY);
    }
}

static void draw_top(void) {
    char a[40], b[40];
    const settings_t *c = settings_get();
    int bars_x = UI_W - 6 - BARS_WIDTH;
    switch (wifi_mgr_state()) {
    case WIFI_MGR_CONNECTED:
        /* верхняя строка (масштаб 2): IP и уровень сигнала, слово WiFi убрано ради места;
         * вторая строка (масштаб 1): имя сети */
        char ip[20];
        if (wifi_mgr_ip(ip, sizeof(ip)) != ESP_OK) {
            strcpy(ip, "no IP");
        }
        snprintf(a, sizeof(a), "%s %ddBm", ip, wifi_mgr_rssi());
        snprintf(b, sizeof(b), "%.24s", c->wifi_ssid);
        draw_bars(bars_x, 4, rssi_level(wifi_mgr_rssi()));
        break;
    case WIFI_MGR_CONNECTING:
        strcpy(a, "WiFi connecting...");
        snprintf(b, sizeof(b), "%.24s", c->wifi_ssid);
        draw_bars(bars_x, 4, 0);
        break;
    case WIFI_MGR_RETRY_WAIT:
        strcpy(a, "WiFi retry wait");
        snprintf(b, sizeof(b), "%.24s", c->wifi_ssid);
        draw_bars(bars_x, 4, 0);
        break;
    default:
        snprintf(a, sizeof(a), "SETUP %.20s", c->hostname);
        strcpy(b, "http://192.168.4.1");
        break;
    }
    lcd_text(6, 3, a, 2, COL_WHITE);
    lcd_text(6, 20, b, 1, COL_LGRAY);
    if (c->mqtt_host[0]) {
        bool ok = mqtt_mgr_is_connected();
        lcd_text(bars_x - 8 - lcd_text_width("MQTT", 1), 22, "MQTT", 1, ok ? COL_LGREEN : COL_RED);
    }
    lcd_fill_rect(0, 31, UI_W, 1, COL_DGRAY);
}

static void draw_drum(const water_counter_data_t *d) {
    char digits[DRUM_DIGITS + 1];
    if (d->restored) {
        uint32_t m3 = (d->total_l / 1000u) % 100000u;
        uint32_t l = d->total_l % 1000u;
        snprintf(digits, sizeof(digits), "%05lu%03lu", (unsigned long)m3, (unsigned long)l);
    } else {
        strcpy(digits, "--------");
    }
    int x = DRUM_X;
    for (int i = 0; i < DRUM_DIGITS; i++) {
        bool frac = i >= DRUM_INT;
        uint16_t bg = !d->restored ? COL_DGRAY : (frac ? COL_RED : COL_WHITE);
        uint16_t fg = !d->restored ? COL_GRAY : (frac ? COL_WHITE : COL_BLACK);
        lcd_fill_rect(x, DRUM_Y, BOX_W, BOX_H, bg);
        char s[2] = { digits[i], 0 };
        lcd_text(x + (BOX_W - 5 * DRUM_SCALE) / 2, DRUM_Y + (BOX_H - 7 * DRUM_SCALE) / 2, s, DRUM_SCALE, fg);
        x += BOX_W + BOX_GAP;
    }
    lcd_text(DRUM_X + DRUM_DIGITS * (BOX_W + BOX_GAP) - 2 * 6 * 2 - 4, DRUM_Y + BOX_H + 3, "m3", 2, COL_LGRAY);
}

static void draw_flow(const water_counter_data_t *d) {
    char s[32];
    lcd_text(10, 106, "Flow", 1, COL_LGRAY);
    snprintf(s, sizeof(s), "%.1f", d->flow_lpm);
    lcd_text(10, 118, s, 4, d->flow_lpm > 0 ? COL_CYAN : COL_LGRAY);
    lcd_text(10 + lcd_text_width(s, 4) + 6, 134, "L/min", 2, COL_LGRAY);

    /* геркон: зелёный - замкнут, серый - разомкнут; синее кольцо - автомат взведён */
    int cx = 262;
    int cy = 124;
    lcd_fill_circle(cx, cy, 19, d->armed ? COL_BLUE : COL_DGRAY);
    lcd_fill_circle(cx, cy, 15, d->contact_closed ? COL_GREEN : COL_GRAY);
    lcd_text(cx - 19 - 6 - lcd_text_width("REED", 1), cy - 3, "REED", 1, COL_LGRAY);
}

static void draw_bottom(const water_counter_data_t *d) {
    char s[48];
    lcd_fill_rect(0, 151, UI_W, 1, COL_DGRAY);
    time_t now = time(NULL);
    if (ntp_sync_is_synced()) {
        struct tm tm;
        localtime_r(&now, &tm);
        snprintf(s, sizeof(s), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
        lcd_text(6, 155, s, 2, COL_WHITE);
    } else {
        lcd_text(6, 155, "--:--:--", 2, COL_LGRAY);
    }
    snprintf(s, sizeof(s), "1 imp=%luL  n=%lu", (unsigned long)water_counter_lpp(), (unsigned long)d->pulses);
    lcd_text(UI_W - 6 - lcd_text_width(s, 1), 160, s, 1, COL_LGRAY);
}

static void ui_task(void *arg) {
    (void)arg;
    for (;;) {
        water_counter_data_t d = { 0 };
        water_counter_get(&d);
        lcd_clear(COL_BLACK);
        draw_top();
        draw_drum(&d);
        draw_flow(&d);
        draw_bottom(&d);
        if (lcd_flush() != ESP_OK) {
            ESP_LOGW(TAG, "flush failed");
        }
        if (!s_dimmed && (uint32_t)(now_ms() - s_wake_ms) > (uint32_t)LCD_DIM_TIMEOUT_S * 1000u) {
            backlight_apply(true);
        }
        vTaskDelay(pdMS_TO_TICKS(REFRESH_MS));
    }
}

esp_err_t display_ui_start(void) {
    esp_err_t e = lcd_init();
    if (e != ESP_OK) {
        return e;
    }
    lcd_clear(COL_BLACK);
    lcd_text(10, 70, "wMeter32", 4, COL_WHITE);
    lcd_flush();
    s_wake_ms = now_ms();
    backlight_apply(false);
    return xTaskCreate(ui_task, "display", 4096, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
