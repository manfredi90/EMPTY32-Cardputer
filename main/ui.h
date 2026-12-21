/* SPDX-License-Identifier: GPL-2.0-only */
/* EMPTY-32's TFT interface (firmware/fm1/fm1_ui.h, by Mike Saarna), laid out again for the Cardputer's 240 x 135 LCD. */
#pragma once
#include <stdint.h>
#include "la.h"
#include "mt32_sysex.h"

enum { UI_MODE_MT = 0, UI_MODE_GM = 1, UI_MODE_AUTO = 2 };
#define UI_HELP_PAGES 3             /* (keep in step with ui_help) */

typedef struct {
    uint8_t  ui_mode;            /* UI_MODE_*: the theme */
    uint8_t  mode;               /* the engine's: LA_MODE_MT32 / LA_MODE_GM */
    uint8_t  playing;            /* 1: the bar graph view, 0: the big-card idle view */
    uint8_t  boot_scroll;        /* 1: the EMPTY 32 logo scrolls across the bars */
    int16_t  boot_pos;           /* logo column at bar 0 (-16..53) */
    uint8_t  low_latency;        /* 1: 12 ms, 0: 64 ms */
    uint8_t  rev_mode, rev_time, rev_level;
    uint8_t  kb_chan;            /* 0..15 */
    int8_t   kb_oct;             /* -3..+4 */
    uint8_t  prog, bank;         /* what that channel plays now: program 0..127, GS bank (0: the main tones) */
    char     patch[13];          /* ... its name */
    uint8_t  drums;              /* ... it is the rhythm part */
    uint8_t  no_part;            /* ... no part listens to it (MT-32: channels 1 and 11..16) */
    int8_t   battery;            /* 0..100 %, -1: not known */
    uint8_t  order;              /* the player's order (order.h) */
    uint8_t  help;               /* 0: the normal screen, 1..UI_HELP_PAGES: the key help page shown */
    uint8_t  browse;             /* the SD file browser is open (files.c's current folder) */
    uint16_t sel;                /* its selected item */
    int16_t  now_playing;        /* the item playing in that folder (-1: none there) */
    uint32_t browse_version;     /* bumped by the caller on any change: the list is redrawn */
    uint8_t  vol_pct;            /* 0..100 */
    uint8_t  usb_on, cpu1_on;
    uint8_t  route;              /* 0: internal sound, 1: external (MIDI out), 2: both */
    uint16_t partials, max_partials;
    uint8_t  part_lvl[LA_PARTS];
    char     lcd[LA_DISPLAY_LEN + 1];
    char     toast[32];
    uint32_t toast_until_ms;
} ui_state_t;

/* Paint the whole screen once (after display_init). */
void ui_init(uint8_t ui_mode);
/* Redraw what changed since the last call. */
void ui_update(const ui_state_t *cur, uint32_t now_ms);
