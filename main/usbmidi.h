/* SPDX-License-Identifier: GPL-2.0-or-later */
/* USB-MIDI in: as a device the Cardputer appears to a computer as "EMPTY-32", a MIDI output port for it to play
 * through; as a host it reads a USB-MIDI device plugged into it (a USB to DIN MIDI adapter, a keyboard...). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

void usbmidi_start(bool host);      /* the role, for this run (the USB port has one) */
bool usbmidi_connected(void);       /* device: the computer has configured us; host: a MIDI device is open */
bool usbmidi_host(void);
uint32_t usbmidi_messages(void);
/* MIDI out, in adapter mode, to the device's MIDI output (a USB to DIN cable's MIDI OUT): */
bool usbmidi_can_send(void);        /* an adapter with an output is open */
void usbmidi_send(const uint8_t *msg, size_t len);              /* one channel or common message */
void usbmidi_send_sysex_body(const uint8_t *body, size_t len);  /* a SysEx without its F0 (with its F7) */    /* messages received so far (for an activity indicator) */
