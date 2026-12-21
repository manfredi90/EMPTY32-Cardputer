/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The player's order through a folder: in order, repeat the folder, repeat one song, shuffle. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum play_order { ORDER_NORMAL = 0, ORDER_FOLDER, ORDER_ONE, ORDER_SHUFFLE, ORDER_MODES };

#define ORDER_MAX 192                   /* items in a folder (files.c's limit) */

typedef bool (*order_is_song)(unsigned i);

void order_init(uint32_t (*rnd)(void));
void order_set(enum play_order o);
enum play_order order_get(void);

/* A song was picked by hand (the browser): the shuffle goes on from it, and keeps what was heard before. */
void order_picked(int idx, unsigned count, order_is_song is_song, bool same_folder);

/* The item to play after (dir 1) or before (dir -1) cur; -1: none (the end of the folder, or its start).
 * Repeating one song is the caller's business: it only matters when a song ends by itself. */
int order_step(int cur, int dir, unsigned count, order_is_song is_song);
