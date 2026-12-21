/* SPDX-License-Identifier: GPL-2.0-or-later */
/* M5Stack Cardputer ADV: the pins this firmware uses (from M5Unified, M5GFX and M5Cardputer). */
#pragma once

/* Internal I2C: ES8311 codec (0x18) and TCA8418 keyboard controller (0x34) */
#define BOARD_I2C_SDA        8
#define BOARD_I2C_SCL        9
#define BOARD_ES8311_ADDR    0x18
#define BOARD_TCA8418_ADDR   0x34
#define BOARD_TCA8418_INT    11

/* I2S to the ES8311 (no MCLK: the codec makes it from BCLK) */
#define BOARD_I2S_BCLK       41
#define BOARD_I2S_WS         43
#define BOARD_I2S_DOUT       42

/* ST7789V2 LCD, 135 x 240 portrait panel used in landscape */
#define BOARD_LCD_SCLK       36
#define BOARD_LCD_MOSI       35
#define BOARD_LCD_DC         34
#define BOARD_LCD_CS         37
#define BOARD_LCD_RST        33
#define BOARD_LCD_BL         38

/* microSD (SPI) */
#define BOARD_SD_SCLK        40
#define BOARD_SD_MOSI        14
#define BOARD_SD_MISO        39
#define BOARD_SD_CS          12

/* The battery, through a 1:2 divider: GPIO 10 */
#define BOARD_BAT_ADC_CH ADC_CHANNEL_9
