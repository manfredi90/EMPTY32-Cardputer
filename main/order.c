/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "order.h"
#include <stdlib.h>
#include <string.h>

static enum play_order mode;
static uint32_t (*rnd32)(void);

/* The shuffle: the folder's songs in a random order, and the place of the one playing. */
static uint8_t *perm;                   /* [ORDER_MAX], from the heap */
static unsigned n, pos, listed;         /* songs in perm, the one playing, the folder's items when it was made */

void order_init(uint32_t (*rnd)(void))
{
    rnd32 = rnd;
    perm = calloc(ORDER_MAX, 1);
}

enum play_order order_get(void) { return mode; }

static void mix(unsigned from)
{
    for (unsigned i = n; i > from + 1; --i) {
        unsigned j = from + rnd32() % (i - from);
        uint8_t t = perm[i - 1];
        perm[i - 1] = perm[j];
        perm[j] = t;
    }
}

/* A new shuffle, with song first in front (-1: any). */
static void make(int first, unsigned count, order_is_song is_song)
{
    n = 0; pos = 0; listed = count;
    if (!perm) return;
    for (unsigned i = 0; i < count && n < ORDER_MAX; ++i)
        if (is_song(i)) perm[n++] = (uint8_t)i;
    unsigned fixed = 0;
    for (unsigned i = 0; i < n && !fixed; ++i)
        if (perm[i] == first) { perm[i] = perm[0]; perm[0] = (uint8_t)first; fixed = 1; }
    mix(fixed);
}

void order_set(enum play_order o)
{
    mode = o;
    n = 0;                                              /* (the shuffle is made when it is first needed) */
}

void order_picked(int idx, unsigned count, order_is_song is_song, bool same_folder)
{
    if (mode != ORDER_SHUFFLE) return;
    unsigned at = 0;
    while (at < n && perm[at] != idx) ++at;
    if (!same_folder || listed != count || at == n) { make(idx, count, is_song); return; }
    if (at == pos) return;
    /* move it right after the one that was playing */
    if (at > pos) {
        memmove(perm + pos + 2, perm + pos + 1, at - pos - 1);
        perm[++pos] = (uint8_t)idx;
    } else {
        memmove(perm + at, perm + at + 1, pos - at);
        perm[pos] = (uint8_t)idx;
    }
}

int order_step(int cur, int dir, unsigned count, order_is_song is_song)
{
    if (mode == ORDER_SHUFFLE) {
        if (!n || listed != count || perm[pos] != cur) make(cur, count, is_song);
        if (!n) return -1;
        if (dir < 0) return pos ? perm[--pos] : -1;
        if (pos + 1 < n) return perm[++pos];
        make(-1, count, is_song);                       /* all heard: shuffled again, not starting with the last one */
        if (n > 1 && perm[0] == cur) {
            unsigned j = 1 + rnd32() % (n - 1);
            perm[0] = perm[j];
            perm[j] = (uint8_t)cur;
        }
        return perm[0];
    }
    for (int i = cur + dir; i >= 0 && i < (int)count; i += dir)
        if (is_song((unsigned)i)) return i;
    if (mode != ORDER_FOLDER) return -1;
    for (int i = dir > 0 ? 0 : (int)count - 1; i >= 0 && i < (int)count; i += dir)     /* around */
        if (is_song((unsigned)i)) return i;
    return -1;
}
