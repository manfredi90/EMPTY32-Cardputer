/* SPDX-License-Identifier: GPL-2.0-or-later */
/* EMPTY-32's sound bank and GM hybrid tables, played in place from the firmware image in flash. */
#pragma once
#include <stdbool.h>
#include "la.h"

/* Point the engine at the built-in bank: waves, coded streams and the loop-start decoder states (one per looped
 * wave, made offline by tools/make_loop_states.c) are all played in place from flash. Call after la_init(). */
bool e32bank_attach(void);
bool e32bank_states_in_ram(void);   /* the built-in loop states did not match the decoder: made in RAM (26 KB) */
