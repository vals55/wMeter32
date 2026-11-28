// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#pragma once
#include "driver/gpio.h"

/* Все назначения выводов в одном месте. Плата: ESP32-S3 N16R8 (16 МБ flash quad, 8 МБ PSRAM octal).
 * НЕ используйте: GPIO26..37 (flash/PSRAM), GPIO19/20 (USB), GPIO3/45/46 (strapping), GPIO43/44 (UART0 консоль). */

/* Геркон: между пином и GND (внутренняя подтяжка к питанию включена).
 * Рекомендуется RC-фильтр: 100 Ом последовательно + 100 нФ на GND у входа. */
#define PIN_REED               GPIO_NUM_4
#define REED_CLOSED_LEVEL      0     /* уровень на входе при замкнутом герконе */
#define REED_PULL_UP           1

/* Кнопка вызова портала настроек: встроенная BOOT (GPIO0) на DevKit, между пином и GND */
#define PIN_PORTAL_BUTTON      GPIO_NUM_0
#define PORTAL_BUTTON_HOLD_MS  3000

/* Светодиод активности (на плате у разъёма USB, подпись G48; тот же вывод выведен на гребёнку как 48).
 * Портал настроек: горит постоянно. Отправка данных брокеру: короткая вспышка.
 * Если при старте вместо вспышки на 300 мс светодиод на 300 мс гаснет (а в остальное время горит),
 * поменяйте STATUS_LED_ON_LEVEL на 0. */
#define PIN_STATUS_LED         GPIO_NUM_48
#define STATUS_LED_ON_LEVEL    0    //1
#define STATUS_LED_FLASH_MS    40

/* Дисплей GMT147SPI (ST7789, 172x320, SPI). Подписи на модуле: GND VCC SCL SDA RES DC CS BL */
#define LCD_SPI_HOST           SPI2_HOST
#define PIN_LCD_SCLK           GPIO_NUM_12   /* SCL */
#define PIN_LCD_MOSI           GPIO_NUM_11   /* SDA */
#define PIN_LCD_CS             GPIO_NUM_10
#define PIN_LCD_DC             GPIO_NUM_9
#define PIN_LCD_RST            GPIO_NUM_8    /* RES */
#define PIN_LCD_BL             GPIO_NUM_7    /* BL, подсветка */
#define LCD_BL_ON_LEVEL        1
#define LCD_BL_FULL_PCT        100   /* яркость подсветки при активности, % */
#define LCD_BL_DIM_PCT         1     /* яркость после затемнения, % (0 - гасить полностью) */
#define LCD_DIM_TIMEOUT_S      30    /* через сколько секунд без касаний затемнять */

/* Сенсорная кнопка пробуждения: голый провод или площадка на пине. Касание включает полную яркость.
 * У ESP32-S3 номер канала touch совпадает с номером GPIO (1..14). GPIO5 свободен;
 * GPIO7..12 заняты дисплеем, GPIO4 - герконом, GPIO0 - BOOT. */
#define PIN_TOUCH_WAKE         GPIO_NUM_14
#define TOUCH_THRESH_PERMILLE  20    /* порог касания, ‰ от значения без касания (20 = 2 %); увеличьте при ложных срабатываниях */
#define LCD_SPI_MHZ            40

/* Геометрия и ориентация. Рабочее поле 320x172 (альбомная). */
#define LCD_W                  320
#define LCD_H                  172
#define LCD_X_OFFSET           0     /* смещение окна по длинной оси */
#define LCD_Y_OFFSET           34    /* у панели 172 из 240 строк: сдвиг 34 */
#define LCD_MADCTL             0x60  /* 0x60 - альбомная; 0xA0 - повернуть на 180°; +0x08 - порядок BGR */
#define LCD_INVERT             1     /* большинство 1.47" модулей требуют инверсии */
