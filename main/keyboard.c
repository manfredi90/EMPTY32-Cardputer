/* SPDX-License-Identifier: GPL-2.0-or-later */
/* TCA8418 set up as M5Cardputer does (7 x 8 matrix), and its events remapped to the printed 4 x 14 layout. */
#include "keyboard.h"
#include "board.h"
#include "driver/gpio.h"
#include "esp_log.h"

static const char *TAG = "keyboard";
static i2c_master_dev_handle_t dev;

enum { REG_CFG = 0x01, REG_INT_STAT = 0x02, REG_KEY_LCK_EC = 0x03, REG_KEY_EVENT_A = 0x04,
       REG_KP_GPIO_1 = 0x1D, REG_KP_GPIO_2 = 0x1E, REG_KP_GPIO_3 = 0x1F };

/* The printed layout, unshifted (M5Cardputer's Keyboard.h, first layer): [row][column] */
static const int layout[4][14] = {
    { '`', '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', KEY_BACKSPACE },
    { KEY_TAB, 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\\' },
    { KEY_FN, KEY_SHIFT, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', KEY_ENTER },
    { KEY_CTRL, KEY_OPT, KEY_ALT, 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', ' ' },
};

static esp_err_t wr(uint8_t reg, uint8_t value)
{
    uint8_t b[2] = { reg, value };
    return i2c_master_transmit(dev, b, 2, 20);
}
static int rd(uint8_t reg)
{
    uint8_t v;
    return i2c_master_transmit_receive(dev, &reg, 1, &v, 1, 20) == ESP_OK ? v : -1;
}

bool keyboard_init(i2c_master_bus_handle_t bus)
{
    const i2c_device_config_t cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = BOARD_TCA8418_ADDR, .scl_speed_hz = 400000 };
    if (i2c_master_bus_add_device(bus, &cfg, &dev) != ESP_OK)
        return false;
    if (wr(REG_KP_GPIO_1, 0x7F) != ESP_OK) {          /* rows 0..6 */
        ESP_LOGE(TAG, "no TCA8418");
        return false;
    }
    wr(REG_KP_GPIO_2, 0xFF);                           /* columns 0..7 */
    wr(REG_KP_GPIO_3, 0x00);
    while (rd(REG_KEY_EVENT_A) > 0) { }                /* flush */
    wr(REG_INT_STAT, 0x03);
    int cfgv = rd(REG_CFG);
    wr(REG_CFG, (uint8_t)((cfgv < 0 ? 0 : cfgv) | 0x01));   /* key event interrupt on */
    const gpio_config_t io = { .pin_bit_mask = 1ULL << BOARD_TCA8418_INT, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&io);
    return true;
}

bool keyboard_poll(struct key_event *ev)
{
    /* The FIFO's event count, every call (the INT line alone can miss an event that comes while it is being cleared). */
    int count = rd(REG_KEY_LCK_EC);
    if (count <= 0 || !(count & 0x0F)) {
        if (!gpio_get_level(BOARD_TCA8418_INT))
            wr(REG_INT_STAT, 0x01);                    /* nothing queued: clear the interrupt */
        return false;
    }
    int raw = rd(REG_KEY_EVENT_A);
    if (raw <= 0)
        return false;
    unsigned code = (unsigned)(raw & 0x7F) - 1U, row = code / 10, col = code % 10;
    /* M5Cardputer's remap: the controller's (row, column) to the printed layout */
    unsigned x = row * 2 + (col > 3 ? 1 : 0), y = col % 4;
    if (x >= 14 || y >= 4)
        return false;
    ev->key = layout[y][x];
    ev->pressed = (raw & 0x80) != 0;
    return true;
}
