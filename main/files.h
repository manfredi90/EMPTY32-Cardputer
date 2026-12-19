/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The microSD card and the folder being browsed: subfolders ("..": up), then .mid / .midi / .smf / .kar files. */
#pragma once
#include <stdbool.h>
#include <stddef.h>

bool files_mount(void);             /* (again after a failure: a card put in later) */
bool files_mounted(void);
unsigned files_list(void);          /* read the current folder again; the number of items */
unsigned files_count(void);
const char *files_name(unsigned i);
bool files_is_dir(unsigned i);
const char *files_cwd(void);        /* "/" or "/MIDI/..." */
bool files_enter(unsigned i);       /* a folder (or ".."): it becomes the current one, listed */
bool files_path(unsigned i, char *out, size_t cap);   /* the full path of a file */
const char *files_cwd_full(void);   /* with the mount point: for files_set_cwd() */
void files_set_cwd(const char *full);
