/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A Standard MIDI File player (format 0 and 1), streaming from a file, that sends the messages to the synth on time. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

void smf_init(void);                /* at start */
/* Open a song (stops the one playing) and measure its length. False if it is not a MIDI file it can play. */
bool smf_load_file(const char *path);
void smf_play(void);                /* the loaded song from the start, on its own task */
void smf_pause(bool on);            /* (all notes off while paused) */
bool smf_paused(void);
void smf_stop(void);                /* and all notes off */
bool smf_playing(void);             /* true while paused too */
bool smf_loaded(void);
bool smf_take_finished(void);       /* true once after a song played to its end */
uint32_t smf_position_ms(void);
uint32_t smf_length_ms(void);
