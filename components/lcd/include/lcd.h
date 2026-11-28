// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* Драйвер TFT ST7789 (GMT147SPI, 172x320) на SPI и простая графика поверх кадрового буфера RGB565.
   Кадровый буфер лежит в PSRAM (если включена), иначе во внутренней памяти. Рисуем кадр целиком и отправляем lcd_flush(). */

/* Цвет RGB565 с переставленными байтами (как нужно для SPI) */
#define LCD_RGB565_(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define LCD_RGB(r, g, b) ((uint16_t)((LCD_RGB565_(r, g, b) >> 8) | (LCD_RGB565_(r, g, b) << 8)))

#define COL_BLACK   LCD_RGB(0, 0, 0)
#define COL_WHITE   LCD_RGB(255, 255, 255)
#define COL_RED     LCD_RGB(210, 30, 30)
#define COL_GREEN   LCD_RGB(40, 190, 70)
#define COL_YELLOW  LCD_RGB(250, 200, 0)
#define COL_GRAY    LCD_RGB(110, 120, 130)
#define COL_DGRAY   LCD_RGB(40, 46, 54)
#define COL_LGRAY   LCD_RGB(200, 210, 220)   /* подписи и мелкий текст: хорошо читается на чёрном */
#define COL_LGREEN  LCD_RGB(90, 255, 130)    /* яркий зелёный для текста */
#define COL_BLUE    LCD_RGB(20, 110, 255)
#define COL_CYAN    LCD_RGB(60, 210, 230)

esp_err_t lcd_init(void);
void lcd_backlight(bool on);
/* Яркость подсветки 0..100 % (ШИМ). 0 - выключена. */
void lcd_backlight_level(int percent);
void lcd_clear(uint16_t color);
void lcd_fill_rect(int x, int y, int w, int h, uint16_t color);
void lcd_fill_circle(int cx, int cy, int r, uint16_t color);
/* Текст шрифтом 5x7: знакоместо 6*scale x 8*scale. Фон прозрачный. */
void lcd_text(int x, int y, const char *s, int scale, uint16_t color);
int  lcd_text_width(const char *s, int scale);
esp_err_t lcd_flush(void);
