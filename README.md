# EMPTY-32 for Cardputer ADV

![EMPTY-32 on the Cardputer ADV, playing Doom's E1M1 from the SD card](docs/cardputer.jpg)

A port of the amazing **[EMPTY-32](https://github.com/msaarna/empty32)** by Mike Saarna, a clean-room Roland MT-32 and GM/GS (SC-55) sound module made for the M-VAVE FM-1, to the **[M5Stack Cardputer ADV](https://docs.m5stack.com/en/core/Cardputer-Adv)**. It runs EMPTY-32's own engine and sound bank on the Cardputer's two cores and plays through its headphone jack and speaker: a pocket MIDI module and MIDI file player for DOS games and retro computers.

- **MT-32 and GM/GS**, with the FM-1's **AUTO** mode: it starts in GM/GS and switches to MT-32 by itself when a song or game sends MT-32 SysEx. MT-32 timbre uploads, the 20-character MT-32 and 32-character SC-55 displays.
- **USB-MIDI**: as a USB-MIDI device ("EMPTY-32") for a PC, a MiSTer or any USB host; or, in adapter mode, as a USB host for a class-compliant USB-MIDI cable or keyboard.
- **MIDI file player** from the microSD card, with a folder browser.
- **MIDI out**: in adapter mode, the player and the keyboard can play a real MIDI module through a USB to MIDI cable.
- **EMPTY-32's interface**: the three Roland-LCD themes, the SysEx display, the 10-segment meters with peak hold while playing, the big patch cards when idle, the logo at start, laid out again for the 240 x 135 screen.
- The keyboard as a two-octave piano, on any MIDI channel.

> **Experimental and AI.** This project was made with the help of AI. The code was written together with Claude. It's an unofficial port of EMPTY-32, not affiliated with Mike Saarna, M5Stack, M-VAVE or Roland. Use at your own risk.

## Thanks

This project exists only because EMPTY-32 is an incredible piece of work: an MT-32 and a GS module written from scratch, with its own sound bank, small and fast enough for a microcontroller. Thanks to Mike Saarna, all the credit for the sound goes to him.

## Install

Download `EMPTY32-Cardputer-<version>.bin` from the releases, then either:

- **M5 Launcher**: copy it to the SD card and install it from there;
- **esptool** (or [esptool-js](https://espressif.github.io/esptool-js/) in Chrome / Edge): write it at `0x0`.

For the MIDI file player, put `.mid` files on the microSD card (FAT32), in a `MIDI` folder if you like: the browser starts there. Subfolders are fine.

## Keys

| Keys | |
| --- | --- |
| `Z S X D C V G B H N J M ,` / `Q 2 W 3 E R 5 T 6 Y 7 U I` | two octaves (tracker layout), on the keyboard channel (2 at start) |
| `Tab` | mode: AUTO → MT-32 → GM/GS (kept across restarts) |
| `;` `.` (up / down) | volume (on the codec: 80 % is 0 dB, 2 dB a step, up to +8 dB) |
| `[` `]` | program − / + (on channel 10 in GM: the SC-55 drum sets) |
| `9` `0` | channel − / + (EMPTY-32's knob 4): the one the keyboard plays, and whose instrument is shown, also while a song plays |
| `-` `=` | octave − / + |
| `Esc` | full MIDI panic & reset (EMPTY-32's HOME): the engine back as at start, the mode kept |
| `Del` | all notes off |
| `Enter` | MIDI files on the SD card |
| `Space` | play / pause |
| `Fn` + `,` / `/` (left / right) | previous / next song |
| `Fn` + `R` | in order → repeat folder (`F`) → repeat song (`1`) → shuffle (`S`) |
| `L` | latency: 64 ms (playback, the default) / 12 ms (live playing) |
| `K` | in adapter mode, sound: internal / external (MIDI out) / both |
| `A` twice | USB: PC mode / adapter mode (restarts; kept across restarts) |
| `Fn` + `O` | info line: CPU load, output gaps, free memory |
| `Fn` + `P` | one / two cores (diagnostics) |
| `/` | help: all the keys, on three pages |

**File browser**: `;` `.` move, `Enter` opens a folder or plays a song, `Del` goes up a folder, `Esc` closes. The folder plays on, song after song, to its end, or as chosen with `Fn` + `R`. Every song starts on a freshly reset module (in AUTO, from GM/GS). While a song plays the bottom line shows its time and name; otherwise it shows the battery.

## USB

**PC mode** (the default): the Cardputer is a USB-MIDI device called "EMPTY-32", with no driver needed on Windows, macOS and Linux. Choose it as the MIDI output in DOSBox, ScummVM, a sequencer... It also works as the USB MIDI device of a **MiSTer FPGA** with MidiLink (tested). MIDI coming in is played with the internal sound only.

**Adapter mode** (`A` `A`): the Cardputer is the USB host, for a class-compliant USB-MIDI device plugged into its USB-C port through an OTG adapter: a USB to DIN MIDI cable (tested with a CME U2MIDI) or a USB keyboard. Its MIDI IN plays the internal sound; with `K` set to external or both (*EXT* or *I+E* in the top right corner), the file player and the keyboard also go out of its MIDI OUT. With external sound the internal engine keeps playing, muted, so the display, the meters and AUTO follow the real module.

## Notes

- The output is at the engine's own 32 kHz, with no resampling. Playback runs 64 ms ahead (an audio buffer that absorbs the CPU peaks of heavy songs, as EMPTY-32 does on the FM-1); `L` gives 12 ms for live playing.
- Only the USB mode and the mode (AUTO / MT-32 / GM) are kept: everything else starts afresh at every start.

## Build

ESP-IDF 5.4.1:

```
idf.py set-target esp32s3
idf.py build
cd build && python -m esptool --chip esp32s3 merge_bin -o EMPTY32-Cardputer.bin @flash_args
```

or `idf.py -p PORT flash` with the Cardputer on USB. The GitHub Actions build the same merged image.

`tools/host_render.c` renders a MIDI file to a WAV on a PC with the same engine, bank and buffer sizes (build line in the file).

## Credits and licences

- The port (`main/`, `tools/`): GPL-2.0-or-later. The firmware as a whole: GPL-2.0-only (`LICENSE`), as EMPTY-32.
- `components/empty32`: [EMPTY-32](https://github.com/msaarna/empty32)'s engine, sound bank and the SC-55 and GM program names, GPL-2.0-only, Copyright (C) 2026 Mike Saarna; see `components/empty32/LICENSING.md` and `CHANGES.md`. Some of the bank's waves are derived from GeneralUser GS by S. Christian Collins. The interface (`main/ui.c`, `main/ui_font.h`) follows EMPTY-32's FM-1 interface (`firmware/fm1/fm1_ui.h`), GPL-2.0-only.
- `components/esp_tinyusb`: [esp-usb](https://github.com/espressif/esp-usb) (Espressif, Apache-2.0) with [TinyUSB](https://github.com/hathach/tinyusb) (MIT).

Roland, MT-32, Sound Canvas, SC-55 and GS are trademarks of Roland Corporation. M-VAVE and FM-1 are trademarks of their respective owners. No Roland ROM data is included or needed.
