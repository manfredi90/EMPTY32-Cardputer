/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "e32bank.h"
#include "la_qoax.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <stddef.h>
#include <string.h>

static const char *TAG = "e32bank";

/* bank.e32 (tools/make_bank_image.py), linked in by bank_blob.S, 16-aligned */
extern const uint8_t e32_bank_image[];
extern const uint8_t e32_bank_image_end[];

typedef struct {
    char     magic[4];
    uint32_t version, n_waves, waves_off, code_off, code_bytes, hyb_n, hyb_t_off, hyb_on_off, hyb_att_off, total;
    uint32_t loops_off, loops_bytes;
} e32_header_t;

typedef struct {
    char     magic[4];                /* "E32L" (tools/make_loop_states.c) */
    uint32_t version, n_waves, loops;
} loops_header_t;

_Static_assert(sizeof(la_wave_t) == 28, "la_wave_t layout differs from tools/make_bank_image.py");
/* la_qx_state_t as tools/make_loop_states.c writes it */
_Static_assert(sizeof(la_qx_state_t) == 116, "la_qx_state_t layout differs from tools/make_loop_states.c");
_Static_assert(offsetof(la_qx_state_t, bit) == 4 && offsetof(la_qx_state_t, att_start) == 20 &&
               offsetof(la_qx_state_t, base) == 26 && offsetof(la_qx_state_t, tq) == 32 &&
               offsetof(la_qx_state_t, dq) == 36 && offsetof(la_qx_state_t, h) == 68 &&
               offsetof(la_qx_state_t, w) == 84 && offsetof(la_qx_state_t, iw) == 100,
               "la_qx_state_t layout differs from tools/make_loop_states.c");

static la_bank_t bank;
static bool in_ram;

/* A few of the built-in states against the engine's own decoder, here, now: if the decoder changed without the
 * states being made again, the firmware notices and makes them in RAM instead (and says so). */
static bool builtin_states_match(const la_wave_t *waves, uint32_t nw, const uint8_t *code,
                                 const la_qx_state_t *snap, const uint16_t *idx)
{
    la_qx_dec_t *scratch = heap_caps_malloc(sizeof *scratch, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!scratch) return true;                          /* (cannot check: trust them) */
    bool ok = true;
    uint32_t checked = 0;
    for (uint32_t i = 0; i < nw && ok; i += 97) {       /* ~10 waves across the bank */
        for (uint32_t j = i; j < nw && j < i + 97; ++j) {
            if (idx[j] == 0xFFFFu) continue;
            const la_wave_t *w = &waves[j];
            la_qx_state_t s;
            la_qx_snapshot(&s, scratch, code + w->offset, w->length, w->loop_start);
            la_qx_state_t b = snap[idx[j]];
            b.code = code + (uintptr_t)b.code;          /* (an offset in the built-in table) */
            ok = !memcmp(&s, &b, sizeof s);
            ++checked;
            break;
        }
    }
    heap_caps_free(scratch);
    if (!ok) ESP_LOGE(TAG, "built-in loop states do not match the decoder: make them again (tools/make_loop_states.c)");
    else ESP_LOGI(TAG, "built-in loop states: %u checked", (unsigned)checked);
    return ok;
}

/* If the built-in ones cannot be used: in RAM (~26 KB), as the engine's own firmware does. */
static bool loop_states_ram(const e32_header_t *h, const la_wave_t *waves, const uint8_t *code,
                            const la_qx_state_t **snap_out, const uint16_t **idx_out)
{
    uint32_t loops = 0;
    for (uint32_t i = 0; i < h->n_waves; ++i)
        if (waves[i].codec == LA_CODEC_QOAX && waves[i].loop_len)
            ++loops;
    la_qx_state_t *snap = heap_caps_malloc(loops * sizeof *snap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint16_t *idx = heap_caps_malloc(h->n_waves * sizeof *idx, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    la_qx_dec_t *scratch = heap_caps_malloc(sizeof *scratch, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!snap || !idx || !scratch) {
        ESP_LOGE(TAG, "no RAM for %u loop states", (unsigned)loops);
        heap_caps_free(snap); heap_caps_free(idx); heap_caps_free(scratch);
        return false;
    }
    uint32_t k = 0;
    for (uint32_t i = 0; i < h->n_waves; ++i) {
        const la_wave_t *w = &waves[i];
        if (w->codec == LA_CODEC_QOAX && w->loop_len) {
            la_qx_snapshot(&snap[k], scratch, code + w->offset, w->length, w->loop_start);
            idx[i] = (uint16_t)k++;
        } else {
            idx[i] = 0xFFFFu;
        }
    }
    heap_caps_free(scratch);
    *snap_out = snap;
    *idx_out = idx;
    in_ram = true;
    return true;
}

bool e32bank_attach(void)
{
    const uint8_t *img = e32_bank_image;
    const e32_header_t *h = (const e32_header_t *)img;
    if (memcmp(h->magic, "E32B", 4) || h->version != 2 || h->total != (uint32_t)(e32_bank_image_end - img)) {
        ESP_LOGE(TAG, "bad bank image");
        return false;
    }
    const la_wave_t *waves = (const la_wave_t *)(img + h->waves_off);
    const uint8_t *code = img + h->code_off;

    /* the loop-start states: built into the image (no RAM), code fields as offsets from the bank's code */
    const loops_header_t *lh = (const loops_header_t *)(img + h->loops_off);
    const uint16_t *idx = (const uint16_t *)(img + h->loops_off + sizeof *lh);
    const la_qx_state_t *snap = (const la_qx_state_t *)((const uint8_t *)idx + ((h->n_waves * 2u + 3u) & ~3u));
    bool builtin = !memcmp(lh->magic, "E32L", 4) && lh->version == 1 && lh->n_waves == h->n_waves &&
                   builtin_states_match(waves, h->n_waves, code, snap, idx);
    if (builtin) {
        la_qx_set_snap_base(code);
    } else {
        la_qx_set_snap_base(NULL);
        if (!loop_states_ram(h, waves, code, &snap, &idx)) return false;
    }

    bank.n_waves = h->n_waves;
    bank.waves = waves;
    bank.pcm = NULL;
    bank.code = code;
    bank.qx_loop = snap;
    bank.qx_loop_idx = idx;
    la_set_bank(&bank);
    la_set_gm_hybrid_n(img + h->hyb_t_off, img + h->hyb_on_off, (const int16_t *)(img + h->hyb_att_off), (int)h->hyb_n);
    ESP_LOGI(TAG, "%u waves, loop states %s, %u GM hybrid records", (unsigned)h->n_waves,
             in_ram ? "in RAM" : "built in", (unsigned)h->hyb_n);
    return true;
}

bool e32bank_states_in_ram(void) { return in_ram; }
