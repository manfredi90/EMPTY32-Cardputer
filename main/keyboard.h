/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Cardputer ADV keyboard: a TCA8418 scanning the matrix, read over the shared I2C bus. */
#pragma once
#include <stdbool.h>
#include "driver/i2c_master.h"

/* KEY_* for the keys that are not characters; the others are their unshifted character ('a', '1', ',', ' ', ...). */
enum {
    KEY_NONE = 0, KEY_FN = 0x80, KEY_SHIFT, KEY_CTRL, KEY_OPT, KEY_ALT, KEY_TAB, KEY_ENTER, KEY_BACKSPACE,
};

struct key_event {
    int key;          /* a character or KEY_* */
    bool pressed;     /* false: released */
};

bool keyboard_init(i2c_master_bus_handle_t bus);
/* The next key event, if any (call it often: every call reads the controller's event count over I2C). */
bool keyboard_poll(struct key_event *ev);
