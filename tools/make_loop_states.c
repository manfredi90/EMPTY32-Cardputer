/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Builds assets/bank_loops.bin: the loop-start decoder states of the bank's looped QOAX waves, made with the
 * engine's own decoder (la_qx_snapshot), laid out as la_qx_state_t is on the ESP32-S3 (32-bit), with each state's
 * code pointer replaced by its stream's offset from the bank code (the firmware sets la_qx_set_snap_base()).
 * They go into the firmware's bank image (tools/make_bank_image.py): no RAM, nothing to compute at start.
 *
 * Build and run on the computer (again only if the bank or the engine's QOAX decoder changes):
 *   cc -O2 -Icomponents/empty32/engine -Icomponents/empty32/tables -DLA_QX_PLAYBACK=0 tools/make_loop_states.c \
 *      components/empty32/engine/la_qoax.c -o /tmp/make_loop_states
 *   /tmp/make_loop_states assets/bank_qx.bin assets/bank_loops.bin
 *
 * File: "E32L", u32 version (1), u32 n_waves, u32 loops, u16 index[n_waves] (wave -> state, 0xFFFF: none,
 * padded to 4 bytes), then loops states of 116 bytes. */
#include "la_qoax.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CODEC_QOAX 4
#define STATE_BYTES 116

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

/* la_qx_state_t on the ESP32-S3 (main/e32bank.c checks these offsets with offsetof) */
static void serialize(uint8_t *o, const la_qx_state_t *s, uint32_t code_offset)
{
    memset(o, 0, STATE_BYTES);
    put32(o + 0, code_offset);
    put32(o + 4, s->bit); put32(o + 8, s->i); put32(o + 12, s->n); put32(o + 16, s->ls);
    put16(o + 20, s->att_start); put16(o + 22, s->att_len); put16(o + 24, s->P);
    o[26] = s->base; o[27] = s->inject; o[28] = s->use3; o[29] = s->g; o[30] = s->sl_left; o[31] = s->nb;
    for (int k = 0; k < 3; ++k) o[32 + k] = (uint8_t)s->tq[k];
    for (int k = 0; k < 16; ++k) put16(o + 36 + 2 * k, (uint16_t)s->dq[k]);
    for (int k = 0; k < 4; ++k) {
        put32(o + 68 + 4 * k, (uint32_t)s->h[k]);
        put32(o + 84 + 4 * k, (uint32_t)s->w[k]);
        put32(o + 100 + 4 * k, (uint32_t)s->iw[k]);
    }
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: %s bank_qx.bin bank_loops.bin\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)sz);
    if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { perror(argv[1]); return 1; }
    fclose(f);
    if (memcmp(b, "LA32BANK", 8) || le32(b + 8) != 2) { fprintf(stderr, "not a v2 LA32BANK\n"); return 1; }
    uint32_t nw = le32(b + 12), code_off = le32(b + 24), code_bytes = le32(b + 28);
    uint8_t *code = calloc(1, code_bytes + 16);                 /* + the 16 zero bytes the readers look past */
    memcpy(code, b + code_off, code_bytes);

    uint32_t loops = 0;
    for (uint32_t i = 0; i < nw; ++i) {
        const uint8_t *w = b + 32 + 32 * i;
        if (w[24] == CODEC_QOAX && le32(w + 12)) ++loops;
    }
    uint32_t idx_bytes = (nw * 2 + 3) & ~3u;
    size_t total = 16 + idx_bytes + (size_t)loops * STATE_BYTES;
    uint8_t *out = calloc(1, total);
    memcpy(out, "E32L", 4);
    put32(out + 4, 1); put32(out + 8, nw); put32(out + 12, loops);
    la_qx_dec_t *scratch = calloc(1, sizeof *scratch);
    uint32_t k = 0;
    for (uint32_t i = 0; i < nw; ++i) {
        const uint8_t *w = b + 32 + 32 * i;
        uint32_t offset = le32(w), length = le32(w + 4), loop_start = le32(w + 8), loop_len = le32(w + 12);
        if (w[24] == CODEC_QOAX && loop_len) {
            la_qx_state_t s;
            la_qx_snapshot(&s, scratch, code + offset, length, loop_start);
            serialize(out + 16 + idx_bytes + (size_t)k * STATE_BYTES, &s, offset);
            put16(out + 16 + 2 * i, k++);
        } else {
            put16(out + 16 + 2 * i, 0xFFFF);
        }
    }
    f = fopen(argv[2], "wb");
    if (!f || fwrite(out, 1, total, f) != total) { perror(argv[2]); return 1; }
    fclose(f);
    printf("%s: %u waves, %u loop states, %zu bytes\n", argv[2], nw, loops, total);
    return 0;
}
