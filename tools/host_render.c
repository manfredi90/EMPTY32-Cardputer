/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host test of EMPTY-32's engine with the firmware's buffer sizes: loads bank_qx.bin and gm_hybrid.bin, plays a MIDI
 * file, writes a 32 kHz WAV. Needs EMPTY-32's host bank loader (src/platform/common/bankfile.c in its repository):
 *   E=path/to/empty32; gcc -O2 -DLA_QX_PLAYBACK=1 -DLA_QX_READERS=20u -DLA_QX_LC_SLOTS=3u -DLA_STR_RINGS=16u \
 *     -Icomponents/empty32/engine -Icomponents/empty32/mt32 -Icomponents/empty32/gs -Icomponents/empty32/tables \
 *     -I$E/src/platform/common tools/host_render.c components/empty32/[emg]*[a-z]/[a-z]*.c $E/src/platform/common/bankfile.c -lm
 *   ./a.out assets/bank_qx.bin assets/gm_hybrid.bin song.mid out.wav [seconds] [auto|mt32|gm] */
#include "la.h"
#include "bankfile.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct { uint32_t tick, order; uint8_t len, msg[3]; uint32_t tempo; int is_tempo; uint8_t *sx; uint32_t sxlen; } ev_t;
static ev_t *evs; static size_t nev, cap;
static void push(ev_t e) { if (nev == cap) { cap = cap ? cap * 2 : 4096; evs = realloc(evs, cap * sizeof *evs); } e.order = nev; evs[nev++] = e; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint32_t vlq(const uint8_t **p) { uint32_t v = 0; uint8_t b; do { b = *(*p)++; v = v << 7 | (b & 0x7f); } while (b & 0x80); return v; }
static int cmp(const void *a, const void *b) { const ev_t *x = a, *y = b; return x->tick != y->tick ? (x->tick < y->tick ? -1 : 1) : (x->order < y->order ? -1 : 1); }
static uint8_t *readall(const char *p, long *n) { FILE *f = fopen(p, "rb"); if (!f) return 0; fseek(f, 0, SEEK_END); *n = ftell(f); rewind(f); uint8_t *b = malloc(*n); if (fread(b, 1, *n, f) != (size_t)*n) return 0; fclose(f); return b; }

int main(int argc, char **argv)
{
    if (argc < 5) { fprintf(stderr, "usage: e32host bank_qx.bin gm_hybrid.bin song.mid out.wav [seconds] [mode: auto|mt32|gm]\n"); return 1; }
    double max_s = argc > 5 ? atof(argv[5]) : 120;
    const char *mode = argc > 6 ? argv[6] : "auto";
    static bankfile_t bf;
    if (bankfile_load(&bf, argv[1])) { fprintf(stderr, "bank load failed\n"); return 1; }
    long hn; uint8_t *hy = readall(argv[2], &hn);
    int rec = 3 + 246, k = (int)(hn / rec);
    uint8_t *on = malloc(k), *t = malloc(k * 246); int16_t *att = malloc(k * 2);
    for (int i = 0; i < k; i++) { on[i] = hy[rec * i]; memcpy(&att[i], hy + rec * i + 1, 2); memcpy(t + 246 * i, hy + rec * i + 3, 246); }
    la_init();
    la_set_bank(&bf.bank);
    la_set_gm_hybrid_n(t, on, att, k);
    if (!strcmp(mode, "mt32")) { la_set_mode(LA_MODE_MT32); la_set_mode_lock(1); }
    else if (!strcmp(mode, "gm")) { la_set_mode(LA_MODE_GM); la_set_mode_lock(1); }
    else la_set_mode(LA_MODE_GM);           /* AUTO: starts in GM/GS, switches on SysEx */

    long mn; uint8_t *m = readall(argv[3], &mn);
    unsigned ntrk = m[10] << 8 | m[11], div = m[12] << 8 | m[13];
    const uint8_t *p = m + 8 + be32(m + 4);
    for (unsigned tr = 0; tr < ntrk; ++tr) {
        uint32_t len = be32(p + 4); const uint8_t *q = p + 8, *end = q + len; p = end;
        uint32_t tick = 0; uint8_t run = 0;
        while (q < end) {
            tick += vlq(&q);
            uint8_t s = *q;
            if (s == 0xff) { uint8_t type = q[1]; q += 2; uint32_t l = vlq(&q);
                if (type == 0x51) push((ev_t){ .tick = tick, .is_tempo = 1, .tempo = q[0] << 16 | q[1] << 8 | q[2] });
                q += l; continue; }
            if (s == 0xf0) { ++q; uint32_t l = vlq(&q); ev_t e = { .tick = tick, .sxlen = l + 1 }; e.sx = malloc(l + 1); e.sx[0] = 0xF0; memcpy(e.sx + 1, q, l); push(e); q += l; continue; }
            if (s == 0xf7) { ++q; q += vlq(&q); continue; }
            if (s & 0x80) { run = s; ++q; }
            ev_t e = { .tick = tick, .msg = { run } };
            unsigned type = run & 0xf0;
            e.msg[1] = *q++; e.len = 2; if (type != 0xc0 && type != 0xd0) { e.msg[2] = *q++; e.len = 3; }
            push(e);
        }
    }
    qsort(evs, nev, sizeof *evs, cmp);
    size_t max_frames = (size_t)(max_s * LA_SAMPLE_RATE) / LA_BLOCK * LA_BLOCK;
    int16_t *pcm = malloc(max_frames * 4);
    double us_per_tick = 500000.0 / div, t_us = 0; uint32_t last = 0; size_t i = 0, frames = 0, tail = 0;
    double cpu = 0;
    while (frames + LA_BLOCK <= max_frames) {
        double now = 1e6 * frames / LA_SAMPLE_RATE;
        while (i < nev) {
            double at = t_us + (evs[i].tick - last) * us_per_tick;
            if (at > now) break;
            t_us = at; last = evs[i].tick;
            if (evs[i].is_tempo) us_per_tick = (double)evs[i].tempo / div;
            else if (evs[i].sx) la_midi_event(evs[i].sx, evs[i].sxlen);
            else la_midi_event(evs[i].msg, evs[i].len);
            ++i;
        }
        struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
        la_render(pcm + frames * 2, LA_BLOCK);
        clock_gettime(CLOCK_MONOTONIC, &b);
        cpu += (b.tv_sec - a.tv_sec) * 1e6 + (b.tv_nsec - a.tv_nsec) / 1e3;
        frames += LA_BLOCK;
        if (i >= nev && ++tail > 2000) break;          /* 2 s of tail */
    }
    FILE *f = fopen(argv[4], "wb");
    uint32_t data = frames * 4, riff = 36 + data, sr = LA_SAMPLE_RATE, br = sr * 4, sixteen = 16; uint16_t fmt[] = { 1, 2 }, ba[] = { 4, 16 };
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&sixteen, 4, 1, f);
    fwrite(fmt, 2, 2, f); fwrite(&sr, 4, 1, f); fwrite(&br, 4, 1, f); fwrite(ba, 2, 2, f); fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
    fwrite(pcm, 4, frames, f); fclose(f);
    uint32_t shed, stolen;
    la_gm_budget_stats(&shed, &stolen);
    printf("GM: %u partials shed, %u notes stolen\n", (unsigned)shed, (unsigned)stolen);
    printf("%zu events, %.1f s, mode at end %s, host CPU %.1f%% of real time, display \"%s\"\n", nev, frames / 32000.0,
           la_get_mode() == LA_MODE_MT32 ? "MT-32" : "GM/GS", 100 * cpu / (frames / 32000.0 * 1e6), la_display_text() ? la_display_text() : "");
    return 0;
}
