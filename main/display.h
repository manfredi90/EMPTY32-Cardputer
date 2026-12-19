/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The ST7789 LCD, 240 x 135 landscape, drawn in rectangles through a small strip buffer (ui.c). */
#pragma once
#include <stdint.h>

#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

void display_init(void);
/* Raw drawing in pixel rectangles, for the UI: take the strip buffer (waits for the previous transfer), fill w x h
 * pixels in it (big-endian RGB565, row after row, w * h <= *pixels), send it to (x, y). */
uint16_t *display_strip_take(uint32_t *pixels);
void display_strip_send(int x, int y, int w, int h);
