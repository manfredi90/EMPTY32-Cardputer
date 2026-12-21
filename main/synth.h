/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The sound module: EMPTY-32's engine on its own audio task (core 1), its voice split on a worker task (core 0),
 * fed by MIDI bytes from any task. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "driver/i2c_master.h"

void synth_start(i2c_master_bus_handle_t bus);

/* MIDI into the engine, from any task. Each call is one whole message; the audio task parses them in order with
 * la_midi_byte() before each 1 ms block. False if the buffer had no room (the message is dropped whole). */
bool synth_midi(uint8_t status, uint8_t d1, uint8_t d2);
bool synth_sysex(const uint8_t *msg, size_t len);       /* F0 ... F7 */
bool synth_sysex_body(const uint8_t *body, size_t len); /* the same without its F0 (as a MIDI file stores it) */
void synth_panic(void);                                 /* all notes and sounds off, every channel */
/* EMPTY-32's "Full MIDI Panic & Reset" (the FM-1's HOME): the pending MIDI dropped, the engine reset as at start
 * (sounds, controllers, custom timbres and drum edits, LCD), the mode kept. Returns once done. With external
 * sound the module on the MIDI out is reset too. */
void synth_reset_all(void);
/* The same before a song: as at start, so AUTO is back in GM/GS too (nothing of the last song is left). */
void synth_reset_for_song(void);

/* Operating mode: AUTO follows SysEx (GM/GS reset -> GM, MT-32 data -> MT-32), the others are locked. */
enum synth_mode { SYNTH_AUTO = 0, SYNTH_MT32, SYNTH_GM };
void synth_set_mode(enum synth_mode m);
enum synth_mode synth_mode_setting(void);
bool synth_is_mt32(void);                               /* the mode the engine is in now */

/* The engine's voice split on the second core (on by default); off: one core, a lower GM CPU budget. */
void synth_set_dual_core(bool on);
/* Output buffering: 64 ms (playback, the default: absorbs note-on bursts) or ~12 ms (playing live). */
void synth_set_low_latency(bool on);
bool synth_low_latency(void);

void synth_set_volume(unsigned percent);                /* 0..100, the codec DAC: 80 = 0 dB, 2 dB a 5 % step, 0 = mute */
unsigned synth_volume(void);

/* Where the player's and the keyboard's MIDI sound: the engine (INT), a USB-MIDI device in adapter mode (EXT: the
 * engine still runs, muted), or both. MIDI coming in by USB is never sent out again. */
enum synth_route { SYNTH_ROUTE_INT = 0, SYNTH_ROUTE_EXT, SYNTH_ROUTE_BOTH };
void synth_set_route(enum synth_route r);
enum synth_route synth_route(void);

struct synth_stats {
    unsigned partials, voices;
    unsigned cpu_avg, cpu_peak;                         /* % of real time on the audio core, peak since last call */
    unsigned partial_limit;                             /* the guard's GM cap (0: none) */
    bool dual_core;
    unsigned core0, wait;                               /* % of real time: the worker's share on core 0, the audio core's
                                                         * wait for it (within cpu_avg) */
    uint32_t late_blocks;                               /* 1 ms blocks that took longer than 1 ms to render */
    uint32_t underruns;                                 /* times the output ran dry (audible gaps) */
};
void synth_stats(struct synth_stats *s);
