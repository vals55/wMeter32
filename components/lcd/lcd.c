// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#include "lcd.h"
#include <string.h>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "board_config.h"
#include "font5x7.h"

static const char *TAG = "lcd";

#define CHUNK_BYTES 8192

static spi_device_handle_t s_spi;
static uint16_t *s_fb;
static uint8_t *s_bounce;
static bool s_ready;
static bool s_bl_ready;

#define BL_DUTY_MAX 1023   /* 10 бит */

static void IRAM_ATTR pre_cb(spi_transaction_t *t) {
    gpio_set_level(PIN_LCD_DC, (int)(intptr_t)t->user);
}

static esp_err_t tx(const void *data, size_t bytes, bool is_data, bool keep_cs) {
    spi_transaction_t t = {
        .length = bytes * 8,
        .tx_buffer = data,
        .user = (void *)(intptr_t)(is_data ? 1 : 0),
        .flags = keep_cs ? SPI_TRANS_CS_KEEP_ACTIVE : 0,
    };
    return spi_device_transmit(s_spi, &t);
}

static esp_err_t cmd(uint8_t c, const uint8_t *args, size_t n) {
    uint8_t buf[16];                       /* копия в RAM: источник DMA не должен лежать во flash */
    if (n > sizeof(buf)) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t e = tx(&c, 1, false, false);
    if (e == ESP_OK && n) {
        memcpy(buf, args, n);
        e = tx(buf, n, true, false);
    }
    return e;
}

static esp_err_t set_window(int x0, int y0, int x1, int y1) {
    x0 += LCD_X_OFFSET;
    x1 += LCD_X_OFFSET;
    y0 += LCD_Y_OFFSET;
    y1 += LCD_Y_OFFSET;
    uint8_t ca[4] = { (uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1 };
    uint8_t ra[4] = { (uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1 };
    esp_err_t e = cmd(0x2A, ca, 4);
    if (e == ESP_OK) {
        e = cmd(0x2B, ra, 4);
    }
    return e;
}

esp_err_t lcd_init(void) {
    s_fb = heap_caps_malloc(LCD_W * LCD_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_fb) {
        s_fb = heap_caps_malloc(LCD_W * LCD_H * 2, MALLOC_CAP_8BIT);
    }
    s_bounce = heap_caps_malloc(CHUNK_BYTES, MALLOC_CAP_DMA);
    if (!s_fb || !s_bounce) {
        ESP_LOGE(TAG, "no memory for framebuffer");
        return ESP_ERR_NO_MEM;
    }
    memset(s_fb, 0, LCD_W * LCD_H * 2);

    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_LCD_DC) | (1ULL << PIN_LCD_RST),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);

    /* подсветка: ШИМ (LEDC) 5 кГц; при LCD_BL_ON_LEVEL == 0 выход инвертируется, поэтому
     * скважность 0 - всегда выключено, 100% - полная яркость. Включится после первой отрисовки. */
    ledc_timer_config_t lt = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_channel_config_t lc = {
        .gpio_num = PIN_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
        .flags.output_invert = (LCD_BL_ON_LEVEL == 0) ? 1 : 0,
    };
    esp_err_t be = ledc_timer_config(&lt);
    if (be == ESP_OK) {
        be = ledc_channel_config(&lc);
    }
    if (be != ESP_OK) {
        ESP_LOGE(TAG, "backlight PWM: %s", esp_err_to_name(be));
    }
    s_bl_ready = (be == ESP_OK);

    spi_bus_config_t bc = {
        .mosi_io_num = PIN_LCD_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = PIN_LCD_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = CHUNK_BYTES,
    };
    esp_err_t e = spi_bus_initialize(LCD_SPI_HOST, &bc, SPI_DMA_CH_AUTO);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize: %s", esp_err_to_name(e));
        return e;
    }
    spi_device_interface_config_t dc = {
        .clock_speed_hz = LCD_SPI_MHZ * 1000 * 1000,
        .mode = 0,
        .spics_io_num = PIN_LCD_CS,
        .queue_size = 4,
        .pre_cb = pre_cb,
    };
    e = spi_bus_add_device(LCD_SPI_HOST, &dc, &s_spi);
    if (e != ESP_OK) {
        return e;
    }

    gpio_set_level(PIN_LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PIN_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    cmd(0x01, NULL, 0);                         /* SWRESET */
    vTaskDelay(pdMS_TO_TICKS(150));
    cmd(0x11, NULL, 0);                         /* SLPOUT */
    vTaskDelay(pdMS_TO_TICKS(120));
    uint8_t v;
    v = 0x55; cmd(0x3A, &v, 1);                 /* COLMOD: RGB565 */
    v = LCD_MADCTL; cmd(0x36, &v, 1);           /* MADCTL: ориентация */
    const uint8_t porch[] = { 0x0C, 0x0C, 0x00, 0x33, 0x33 };
    cmd(0xB2, porch, sizeof(porch));
    v = 0x35; cmd(0xB7, &v, 1);
    v = 0x19; cmd(0xBB, &v, 1);
    v = 0x2C; cmd(0xC0, &v, 1);
    v = 0x01; cmd(0xC2, &v, 1);
    v = 0x12; cmd(0xC3, &v, 1);
    v = 0x20; cmd(0xC4, &v, 1);
    v = 0x0F; cmd(0xC6, &v, 1);
    const uint8_t pw[] = { 0xA4, 0xA1 };
    cmd(0xD0, pw, sizeof(pw));
    const uint8_t gp[] = { 0xD0, 0x04, 0x0D, 0x11, 0x13, 0x2B, 0x3F, 0x54, 0x4C, 0x18, 0x0D, 0x0B, 0x1F, 0x23 };
    const uint8_t gn[] = { 0xD0, 0x04, 0x0C, 0x11, 0x13, 0x2C, 0x3F, 0x44, 0x51, 0x2F, 0x1F, 0x1F, 0x20, 0x23 };
    cmd(0xE0, gp, sizeof(gp));
    cmd(0xE1, gn, sizeof(gn));
    cmd(LCD_INVERT ? 0x21 : 0x20, NULL, 0);     /* INVON / INVOFF */
    cmd(0x13, NULL, 0);                         /* NORON */
    vTaskDelay(pdMS_TO_TICKS(10));
    cmd(0x29, NULL, 0);                         /* DISPON */
    vTaskDelay(pdMS_TO_TICKS(20));

    s_ready = true;
    lcd_clear(COL_BLACK);
    e = lcd_flush();
    lcd_backlight(true);
    ESP_LOGI(TAG, "ST7789 %dx%d ready, framebuffer in %s", LCD_W, LCD_H,
             esp_ptr_external_ram(s_fb) ? "PSRAM" : "internal RAM");
    return e;
}

void lcd_backlight_level(int percent) {
    if (!s_bl_ready) {
        return;
    }
    if (percent < 0) {
        percent = 0;
    }
    if (percent > 100) {
        percent = 100;
    }
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, (uint32_t)percent * BL_DUTY_MAX / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void lcd_backlight(bool on) {
    lcd_backlight_level(on ? 100 : 0);
}

/* SPI_TRANS_CS_KEEP_ACTIVE допустим только при захваченной шине (spi_device_acquire_bus),
 * иначе драйвер возвращает ESP_ERR_INVALID_ARG. */
static esp_err_t flush_locked(void) {
    esp_err_t e = set_window(0, 0, LCD_W - 1, LCD_H - 1);
    if (e != ESP_OK) {
        return e;
    }
    uint8_t ramwr = 0x2C;
    e = tx(&ramwr, 1, false, true);
    if (e != ESP_OK) {
        return e;
    }
    const uint8_t *p = (const uint8_t *)s_fb;
    size_t left = (size_t)LCD_W * LCD_H * 2;
    while (left > 0) {
        size_t n = left > CHUNK_BYTES ? CHUNK_BYTES : left;
        memcpy(s_bounce, p, n);
        left -= n;
        p += n;
        e = tx(s_bounce, n, true, left > 0);
        if (e != ESP_OK) {
            return e;
        }
    }
    return ESP_OK;
}

esp_err_t lcd_flush(void) {
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t e = spi_device_acquire_bus(s_spi, portMAX_DELAY);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "acquire bus: %s", esp_err_to_name(e));
        return e;
    }
    e = flush_locked();
    spi_device_release_bus(s_spi);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "flush: %s", esp_err_to_name(e));
    }
    return e;
}

void lcd_clear(uint16_t color) {
    lcd_fill_rect(0, 0, LCD_W, LCD_H, color);
}

void lcd_fill_rect(int x, int y, int w, int h, uint16_t color) {
    if (!s_fb) {
        return;
    }
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x + w > LCD_W) {
        w = LCD_W - x;
    }
    if (y + h > LCD_H) {
        h = LCD_H - y;
    }
    if (w <= 0 || h <= 0) {
        return;
    }
    for (int j = 0; j < h; j++) {
        uint16_t *row = s_fb + (size_t)(y + j) * LCD_W + x;
        for (int i = 0; i < w; i++) {
            row[i] = color;
        }
    }
}

void lcd_fill_circle(int cx, int cy, int r, uint16_t color) {
    for (int dy = -r; dy <= r; dy++) {
        int dx2 = r * r - dy * dy;
        int dx = 0;
        while ((dx + 1) * (dx + 1) <= dx2) {
            dx++;
        }
        lcd_fill_rect(cx - dx, cy + dy, 2 * dx + 1, 1, color);
    }
}

int lcd_text_width(const char *s, int scale) {
    return (int)strlen(s) * 6 * scale;
}

void lcd_text(int x, int y, const char *s, int scale, uint16_t color) {
    for (; *s; s++, x += 6 * scale) {
        unsigned char ch = (unsigned char)*s;
        if (ch < 32 || ch > 126) {
            ch = '?';
        }
        const uint8_t *g = FONT5X7[ch - 32];
        for (int col = 0; col < 5; col++) {
            for (int row = 0; row < 7; row++) {
                if (g[col] & (1 << row)) {
                    lcd_fill_rect(x + col * scale, y + row * scale, scale, scale, color);
                }
            }
        }
    }
}
