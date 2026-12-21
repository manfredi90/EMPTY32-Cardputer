/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The battery's charge, from its voltage (half of it on GPIO 10). */
#pragma once
void battery_init(void);
int battery_percent(void);              /* 0..100; -1: not known. Call it every second or so. */
