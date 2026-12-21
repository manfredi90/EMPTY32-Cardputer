# Changes to EMPTY-32 in this copy

This folder is EMPTY-32's engine (`src/engine`, `src/mt32`, `src/gs`, `tables`) from
[msaarna/empty32](https://github.com/msaarna/empty32), commit `f44b55d` (2026-12-15), GPL-2.0-only.
The Cardputer port changes these files (all marked "Cardputer port" in the code):

| File | Change | Sound |
| --- | --- | --- |
| `engine/la_config.h` | `#ifndef` around `LA_STR_RINGS`, so the build can set it (smaller buffers) | the same |
| `engine/la_sc_fx.c`, `engine/la_sc_fx.h` | the SC-55 reverb/chorus skips its work while its delay RAM and state are all zero and nothing comes in | bit-exact |
| `engine/la_reverb.c`, `engine/la_reverb.h` | the MT-32 reverb does the same while its lines are all zero | bit-exact |
| `engine/la_qoax.c`, `engine/la_qoax.h` | `la_qx_set_snap_base()`: loop-start states built offline hold their stream as an offset from the bank's code | bit-exact |
| `engine/la_synth.c`, `engine/la.h` | `la_channel_info()`: the program and timbre name a channel plays now, for the display (read-only) | the same |

"Bit-exact": checked on a PC (`tools/host_render.c`) against the unchanged engine, on MT-32 and GM songs.
