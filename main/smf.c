/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A Standard MIDI File player that plays straight from the file on the SD card: the tracks are merged as they are
 * read, each through its own small window of the file, so a song of any size needs only a few hundred bytes of RAM
 * (the engine has the rest). SysEx messages are sent as they are. */
#include "smf.h"
#include "synth.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "smf";

#define MAX_TRACKS 64
#define TBUF       64             /* each track's window of the file */
#define SYSEX_MAX  512            /* the engine's longest SysEx (longer ones are skipped) */

struct track {
    uint32_t pos, end;            /* file offsets: the next byte, the end of the track */
    uint32_t next_tick;           /* absolute tick of the event at pos */
    uint32_t bstart;              /* the window: file offset and length */
    uint16_t blen;
    uint8_t run;                  /* running status */
    bool done;
    uint8_t buf[TBUF];
};

static FILE *fp;
static uint32_t file_bytes;
static uint32_t track_off[MAX_TRACKS];
static unsigned ntracks, division;
static uint32_t length_ms;
static uint8_t *sx;               /* SysEx body buffer (heap) */
static volatile bool playing, paused, stop_request, pause_request, finished;
static volatile int64_t started, pause_t0;
static TaskHandle_t task;

static bool read_at(uint32_t off, void *dst, size_t n)
{
    return fseek(fp, (long)off, SEEK_SET) == 0 && fread(dst, 1, n, fp) == n;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static int getb(struct track *t)
{
    if (t->pos >= t->end) return -1;
    uint32_t i = t->pos - t->bstart;
    if (t->pos < t->bstart || i >= t->blen) {
        uint32_t n = t->end - t->pos < TBUF ? t->end - t->pos : TBUF;
        if (!read_at(t->pos, t->buf, n)) { t->end = t->pos; return -1; }
        t->bstart = t->pos;
        t->blen = (uint16_t)n;
        i = 0;
    }
    ++t->pos;
    return t->buf[i];
}

static uint32_t vlq(struct track *t)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        int b = getb(t);
        if (b < 0) break;
        v = v << 7 | (b & 0x7F);
        if (!(b & 0x80)) break;
    }
    return v;
}

static void tracks_start(struct track *t)
{
    for (unsigned i = 0; i < ntracks; ++i) {
        uint8_t h[8];
        t[i] = (struct track){ .done = true };
        if (!read_at(track_off[i], h, 8)) continue;
        uint32_t s = track_off[i] + 8, e = s + be32(h + 4);
        if (e > file_bytes) e = file_bytes;
        t[i].pos = s; t[i].end = e; t[i].bstart = s; t[i].blen = 0;
        t[i].done = s >= e;
        if (!t[i].done) t[i].next_tick = vlq(&t[i]);
    }
}

static void all_notes_off(void)
{
    for (uint8_t ch = 0; ch < 16; ++ch) {
        synth_midi(0xB0 | ch, 64, 0);       /* pedal up */
        synth_midi(0xB0 | ch, 123, 0);      /* all notes off */
    }
}

/* Wait for an event's time (us from the start), in short steps so a stop or a pause is quick. */
static void wait_until(uint64_t due)
{
    for (;;) {
        if (stop_request) return;
        if (pause_request) {
            pause_t0 = esp_timer_get_time();
            paused = true;
            all_notes_off();
            while (pause_request && !stop_request) vTaskDelay(pdMS_TO_TICKS(10));
            started += esp_timer_get_time() - pause_t0;    /* the song's clock stood still */
            paused = false;
            continue;
        }
        int64_t wait = started + (int64_t)due - esp_timer_get_time();
        if (wait <= 1500) return;
        vTaskDelay(pdMS_TO_TICKS(wait > 20000 ? 20 : (uint32_t)(wait / 1000)));
    }
}

/* Walk the song in time order. send: false for the dry run that measures the length. Returns the length in us. */
static uint64_t walk(bool send)
{
    struct track *t = heap_caps_malloc(ntracks * sizeof *t, MALLOC_CAP_INTERNAL);
    if (!t) return 0;
    tracks_start(t);
    uint32_t tempo = 500000, cur_tick = 0;     /* us per quarter note, 120 bpm until a tempo event */
    uint64_t cur_us = 0;
    for (;;) {
        if (send && stop_request) break;
        int k = -1;
        for (unsigned i = 0; i < ntracks; ++i)   /* the earliest event; ties go to the lower track, as in the file */
            if (!t[i].done && (k < 0 || t[i].next_tick < t[k].next_tick)) k = (int)i;
        if (k < 0) break;
        struct track *tr = &t[k];
        cur_us += (uint64_t)(tr->next_tick - cur_tick) * tempo / division;
        cur_tick = tr->next_tick;
        if (send) wait_until(cur_us);
        if (send && stop_request) break;

        int s = getb(tr);
        if (s < 0) { tr->done = true; continue; }
        if (s == 0xFF) {                          /* meta: tempo, end of track; the rest is skipped */
            int type = getb(tr);
            uint32_t len = vlq(tr);
            if (type == 0x51 && len == 3) {
                int a = getb(tr), b = getb(tr), c = getb(tr);
                if (c >= 0) tempo = (uint32_t)a << 16 | (uint32_t)b << 8 | (uint32_t)c;
            } else {
                tr->pos += len;
            }
            if (type == 0x2F || type < 0) tr->done = true;
        } else if (s == 0xF0 || s == 0xF7) {      /* SysEx: F0 <len> <data ... F7>; F7 <len> <data> (escapes) skipped */
            uint32_t len = vlq(tr);
            if (send && s == 0xF0 && len <= SYSEX_MAX && sx) {
                uint32_t n = 0;
                while (n < len) { int b = getb(tr); if (b < 0) break; sx[n++] = (uint8_t)b; }
                while (!stop_request && !synth_sysex_body(sx, n))
                    vTaskDelay(1);
            } else {
                tr->pos += len;
            }
        } else {
            uint8_t d1;
            if (s & 0x80) { tr->run = (uint8_t)s; int b = getb(tr); if (b < 0) { tr->done = true; continue; } d1 = (uint8_t)b; }
            else d1 = (uint8_t)s;
            if (!tr->run) { tr->done = true; continue; }
            unsigned type = tr->run & 0xF0;
            uint8_t d2 = 0;
            if (type != 0xC0 && type != 0xD0) { int b = getb(tr); d2 = b < 0 ? 0 : (uint8_t)b; }
            if (send)
                while (!stop_request && !synth_midi(tr->run, d1, d2))
                    vTaskDelay(1);                /* the synth's buffer is full: let the audio task catch up */
        }
        if (tr->pos >= tr->end) tr->done = true;
        if (!tr->done) tr->next_tick += vlq(tr);
    }
    free(t);
    return cur_us;
}

bool smf_load_file(const char *path)
{
    smf_stop();
    if (fp) { fclose(fp); fp = NULL; }
    ntracks = 0;
    length_ms = 0;
    fp = fopen(path, "rb");
    if (!fp) return false;
    setvbuf(fp, NULL, _IONBF, 0);                /* (the tracks have their own windows) */
    fseek(fp, 0, SEEK_END);
    file_bytes = (uint32_t)ftell(fp);
    uint8_t h[14];
    if (file_bytes < 14 || !read_at(0, h, 14) || memcmp(h, "MThd", 4)) goto bad;
    unsigned div = h[12] << 8 | h[13];
    if (!div || (div & 0x8000)) { ESP_LOGE(TAG, "SMPTE time division is not supported"); goto bad; }
    division = div;
    unsigned declared = h[10] << 8 | h[11];
    uint32_t off = 8 + be32(h + 4);
    while (ntracks < MAX_TRACKS && ntracks < declared && off + 8 <= file_bytes) {
        uint8_t c[8];
        if (!read_at(off, c, 8)) break;
        if (!memcmp(c, "MTrk", 4)) track_off[ntracks++] = off;    /* (other chunk types are skipped) */
        off += 8 + be32(c + 4);
    }
    if (!ntracks) goto bad;
    if (!sx) sx = heap_caps_malloc(SYSEX_MAX, MALLOC_CAP_INTERNAL);
    length_ms = (uint32_t)(walk(false) / 1000);
    ESP_LOGI(TAG, "%s: %u tracks, %u s", path, ntracks, (unsigned)(length_ms / 1000));
    return true;
bad:
    fclose(fp);
    fp = NULL;
    ntracks = 0;
    return false;
}

static void player(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (!fp || !ntracks) continue;
        finished = false;
        stop_request = false;
        pause_request = false;
        playing = true;
        started = esp_timer_get_time();
        walk(true);
        all_notes_off();
        finished = !stop_request;
        playing = false;
    }
}

/* The player's task and buffer, at start: later the heap may not have a whole stack free in one piece. */
void smf_init(void)
{
    if (!sx) sx = heap_caps_malloc(SYSEX_MAX, MALLOC_CAP_INTERNAL);
    if (!task) xTaskCreatePinnedToCore(player, "smf", 3072, NULL, 10, &task, 0);
}

void smf_play(void)
{
    if (!task) return;
    if (playing) smf_stop();
    xTaskNotifyGive(task);
    for (int i = 0; i < 20 && !playing; ++i) vTaskDelay(1);   /* (so that smf_playing() is true on return) */
}

void smf_pause(bool on) { if (playing) pause_request = on; }
bool smf_paused(void) { return playing && pause_request; }

void smf_stop(void)
{
    if (!playing) return;
    stop_request = true;
    while (playing) vTaskDelay(1);
    finished = false;
}

bool smf_playing(void) { return playing; }
bool smf_loaded(void) { return fp && ntracks; }
bool smf_take_finished(void) { bool f = finished; finished = false; return f; }
uint32_t smf_position_ms(void)
{
    if (!playing) return 0;
    int64_t now = paused ? pause_t0 : esp_timer_get_time();
    return (uint32_t)((now - started) / 1000);
}
uint32_t smf_length_ms(void) { return length_ms; }
