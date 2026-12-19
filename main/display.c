/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "display.h"
#include "board.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include <string.h>

/* The panel is 135 x 240 portrait; landscape is swapped and mirrored, with the panel's offset in its 240 x 320 memory. */
#define LCD_W 240
#define LCD_H 135
#ifndef LCD_GAP_X
#define LCD_GAP_X 40
#endif
#ifndef LCD_GAP_Y
#define LCD_GAP_Y 53
#endif
#ifndef LCD_MIRROR_X
#define LCD_MIRROR_X 1
#endif
#ifndef LCD_MIRROR_Y
#define LCD_MIRROR_Y 0
#endif

static esp_lcd_panel_handle_t panel;
static uint16_t *strip;                     /* 240 x 8 pixels, from the heap (static RAM is for the engine), sent as it is drawn */
#define STRIP_BYTES (LCD_W * 8 * sizeof(uint16_t))
static SemaphoreHandle_t strip_free;        /* the SPI transfer of the strip is asynchronous: wait for it before drawing again */

static bool IRAM_ATTR sent(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *data, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(strip_free, &woken);
    return woken == pdTRUE;
}

void display_init(void)
{
    const spi_bus_config_t bus = {
        .sclk_io_num = BOARD_LCD_SCLK, .mosi_io_num = BOARD_LCD_MOSI, .miso_io_num = -1,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = STRIP_BYTES,
    };
    strip = heap_caps_malloc(STRIP_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO));
    esp_lcd_panel_io_handle_t io;
    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = BOARD_LCD_DC, .cs_gpio_num = BOARD_LCD_CS, .pclk_hz = 40 * 1000 * 1000,
        .lcd_cmd_bits = 8, .lcd_param_bits = 8, .spi_mode = 0, .trans_queue_depth = 4,
        .on_color_trans_done = sent,
    };
    strip_free = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI3_HOST, &io_cfg, &io));
    const esp_lcd_panel_dev_config_t dev = { .reset_gpio_num = BOARD_LCD_RST, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB, .bits_per_pixel = 16 };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io, &dev, &panel));
    esp_lcd_panel_reset(panel);
    esp_lcd_panel_init(panel);
    esp_lcd_panel_invert_color(panel, true);
    esp_lcd_panel_swap_xy(panel, true);
    esp_lcd_panel_mirror(panel, LCD_MIRROR_X, LCD_MIRROR_Y);
    esp_lcd_panel_set_gap(panel, LCD_GAP_X, LCD_GAP_Y);
    /* clear the whole screen */
    memset(strip, 0, STRIP_BYTES);
    for (int y = 0; y < LCD_H; y += 8) {
        esp_lcd_panel_draw_bitmap(panel, 0, y, LCD_W, y + 8 > LCD_H ? LCD_H : y + 8, strip);
        xSemaphoreTake(strip_free, portMAX_DELAY);
    }
    xSemaphoreGive(strip_free);
    esp_lcd_panel_disp_on_off(panel, true);
    gpio_set_direction(BOARD_LCD_BL, GPIO_MODE_OUTPUT);
    gpio_set_level(BOARD_LCD_BL, 1);
}

uint16_t *display_strip_take(uint32_t *pixels)
{
    xSemaphoreTake(strip_free, portMAX_DELAY);         /* the previous transfer has left the strip */
    *pixels = STRIP_BYTES / sizeof(uint16_t);
    return strip;
}

void display_strip_send(int x, int y, int w, int h)
{
    esp_lcd_panel_draw_bitmap(panel, x, y, x + w, y + h, strip);   /* the callback gives strip_free back */
}
