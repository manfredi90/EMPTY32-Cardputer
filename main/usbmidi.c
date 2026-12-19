/* SPDX-License-Identifier: GPL-2.0-or-later */
/* USB-MIDI in on the ESP32-S3's USB-OTG port, in one of two roles chosen at start:
 *  - device (TinyUSB, esp_tinyusb): the Cardputer is "EMPTY-32", a MIDI port for a computer;
 *  - host (ESP-IDF's USB Host Library): the Cardputer reads a class-compliant USB-MIDI device plugged into it,
 *    such as a USB to DIN MIDI adapter (the device needs its 5 V from the port).
 *
 * The bytes from USB are framed into whole messages here (running status expanded, SysEx gathered) before they go to
 * the synth, so that they cannot interleave with the messages the keyboard and the MIDI file player send. */
#include "usbmidi.h"
#include "synth.h"
#include "tinyusb.h"
#include "tusb.h"
#include "usb/usb_host.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "freertos/semphr.h"
#include <string.h>

static const char *TAG = "usbmidi";

/* ---- descriptors ---- */

enum { ITF_MIDI = 0, ITF_MIDI_STREAMING, ITF_COUNT };
enum { EP_MIDI = 1 };
#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_MIDI_DESC_LEN)

static const char *strings[] = {
    (const char[]){ 0x09, 0x04 },   /* 0: English (0x0409) */
    "EMPTY-32",                      /* 1: manufacturer */
    "EMPTY-32 Cardputer",            /* 2: product */
    "000001",                        /* 3: serial */
    "EMPTY-32",                      /* 4: the MIDI port */
};

static const uint8_t config_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, CONFIG_TOTAL_LEN, 0, 100),
    TUD_MIDI_DESCRIPTOR(ITF_MIDI, 4, EP_MIDI, 0x80 | EP_MIDI, 64),
};

/* ---- framing ---- */

#define MSG_MAX 512                 /* the longest message gathered (the engine's LA_SYSEX_MAX) */
static uint8_t *msg;                /* from the heap: static RAM is the engine's */
static size_t len, need;            /* bytes in msg; bytes a channel / common message needs (0: SysEx or none) */
static bool in_sysex;
static volatile uint32_t received;

static unsigned data_bytes(uint8_t status)
{
    if (status < 0xF0) return (status & 0xE0) == 0xC0 ? 1 : 2;    /* Cx, Dx: 1; the others 2 */
    switch (status) {
    case 0xF1: case 0xF3: return 1;
    case 0xF2: return 2;
    default: return 0;
    }
}

static void deliver(void)
{
    while (!synth_sysex(msg, len))  /* synth_sysex() takes any whole message, F0 or not */
        vTaskDelay(1);
    ++received;
}

static void frame(uint8_t b)
{
    if (b >= 0xF8) return;                          /* real time (clock, active sensing...): not used by the engine */
    if (b == 0xF0) { in_sysex = true; msg[0] = b; len = 1; need = 0; return; }
    if (b == 0xF7) {
        if (in_sysex && len < MSG_MAX) { msg[len++] = b; deliver(); }
        in_sysex = false; len = 0;
        return;
    }
    if (b & 0x80) {                                 /* a status byte ends a SysEx that had no F7 */
        in_sysex = false;
        msg[0] = b; len = 1; need = data_bytes(b);
        if (!need && b >= 0xF0) { deliver(); len = 0; }    /* F6 and the like */
        return;
    }
    if (in_sysex) {
        if (len < MSG_MAX) msg[len++] = b; else in_sysex = false;   /* too long: dropped */
        return;
    }
    if (!len || !need) return;                      /* data with no status before it */
    msg[len++] = b;
    if (len == need + 1) {
        deliver();
        if (msg[0] < 0xF0) len = 1;                 /* running status: keep the status for the next message */
        else len = 0;
    }
}

/* ---- device: TinyUSB ---- */

static void reader(void *arg)
{
    (void)arg;
    uint8_t buf[64];
    for (;;) {
        uint32_t n;
        bool any = false;
        while (tud_midi_available() && (n = tud_midi_stream_read(buf, sizeof buf)) > 0) {
            for (uint32_t i = 0; i < n; ++i) frame(buf[i]);
            any = true;
        }
        if (!any) vTaskDelay(1);                    /* 1 ms: the engine reads MIDI once a block anyway */
    }
}

static void device_start(void)
{
    const tinyusb_config_t cfg = {
        .port = TINYUSB_PORT_FULL_SPEED_0,
        .phy = { .skip_setup = false, .self_powered = false },
        .task = { .size = 4096, .priority = 5, .xCoreID = 0 },
        .descriptor = {
            .device = NULL,                         /* esp_tinyusb's: Espressif VID, the PID for MIDI */
            .string = strings, .string_count = sizeof strings / sizeof strings[0],
            .full_speed_config = config_desc,
        },
    };
    if (tinyusb_driver_install(&cfg) != ESP_OK) {
        ESP_LOGE(TAG, "TinyUSB did not start");
        return;
    }
    xTaskCreatePinnedToCore(reader, "usbmidi", 3072, NULL, 6, NULL, 0);
}

/* ---- host: a USB-MIDI device plugged in ---- */

static usb_host_client_handle_t client;
static usb_device_handle_t dev;
static usb_transfer_t *xfer, *oxfer;              /* IN; OUT (to the device's MIDI out, if it has one) */
static volatile bool oinflight;
static StreamBufferHandle_t out_q;                  /* USB-MIDI packets waiting to go out (4 bytes each) */
static SemaphoreHandle_t out_lock;
static int new_addr = -1;                           /* a device to look at (from the client callback) */
static volatile bool gone, inflight, host_ok;
static int itf = -1;

/* USB-MIDI 1.0 event packets: 4 bytes, the cable number and Code Index Number, then up to 3 MIDI bytes. */
static void packets(const uint8_t *p, int n)
{
    static const uint8_t cin_len[16] = { 0, 0, 2, 3, 3, 1, 2, 3, 3, 3, 3, 3, 2, 2, 3, 1 };
    for (int i = 0; i + 3 < n; i += 4) {
        uint8_t l = cin_len[p[i] & 0x0F];
        for (uint8_t k = 0; k < l; ++k) frame(p[i + 1 + k]);
    }
}

static void in_done(usb_transfer_t *t)
{
    inflight = false;
    if (t->status == USB_TRANSFER_STATUS_COMPLETED) packets(t->data_buffer, t->actual_num_bytes);
    if (gone || !host_ok) return;
    if (t->status == USB_TRANSFER_STATUS_COMPLETED || t->status == USB_TRANSFER_STATUS_TIMED_OUT) {
        t->num_bytes = (int)t->data_buffer_size;
        if (usb_host_transfer_submit(t) == ESP_OK) inflight = true;
    }
}

static void out_done(usb_transfer_t *t) { (void)t; oinflight = false; }

/* Packets queued by usbmidi_send(): as many as one transfer holds, when the last one is done. */
static void pump_out(void)
{
    if (!host_ok || !oxfer || oinflight || gone) return;
    size_t room = oxfer->data_buffer_size & ~(size_t)3;
    size_t n = xStreamBufferReceive(out_q, oxfer->data_buffer, room, 0);
    if (!n) return;
    oxfer->num_bytes = (int)n;
    if (usb_host_transfer_submit(oxfer) == ESP_OK) oinflight = true;
}

static void client_event(const usb_host_client_event_msg_t *m, void *arg)
{
    (void)arg;
    if (m->event == USB_HOST_CLIENT_EVENT_NEW_DEV) new_addr = m->new_dev.address;
    else if (m->event == USB_HOST_CLIENT_EVENT_DEV_GONE && m->dev_gone.dev_hdl == dev) gone = true;
}

/* Find a MIDI streaming interface (class 1, subclass 3) and its IN endpoint (bulk, or interrupt on some devices). */
static void open_device(uint8_t addr)
{
    if (dev) return;                                /* one at a time */
    usb_device_handle_t d;
    if (usb_host_device_open(client, addr, &d) != ESP_OK) return;
    const usb_config_desc_t *cfg;
    if (usb_host_get_active_config_descriptor(d, &cfg) != ESP_OK) { usb_host_device_close(client, d); return; }
    const uint8_t *p = (const uint8_t *)cfg, *end = p + cfg->wTotalLength;
    int cur_itf = -1, cur_alt = 0, found_itf = -1, found_alt = 0, ep = -1, mps = 0, oep = -1, omps = 0;
    bool midi = false;
    while (p + 2 <= end && p[0] >= 2) {
        if (p[1] == USB_B_DESCRIPTOR_TYPE_INTERFACE && p[0] >= 9) {
            if (ep >= 0) break;                         /* (the first MIDI interface with an IN endpoint) */
            cur_itf = p[2]; cur_alt = p[3];
            midi = p[5] == 0x01 && p[6] == 0x03;
            oep = -1;
        } else if (p[1] == USB_B_DESCRIPTOR_TYPE_ENDPOINT && p[0] >= 7 && midi) {
            uint8_t a = p[2], type = p[3] & 0x03;
            if (type == 2 || type == 3) {
                if ((a & 0x80) && ep < 0) { ep = a; mps = p[4] | (p[5] << 8); found_itf = cur_itf; found_alt = cur_alt; }
                else if (!(a & 0x80) && oep < 0) { oep = a; omps = p[4] | (p[5] << 8); }
            }
        }
        p += p[0];
    }
    if (ep < 0 || usb_host_interface_claim(client, d, (uint8_t)found_itf, (uint8_t)found_alt) != ESP_OK) {
        ESP_LOGW(TAG, "device %u: no USB-MIDI input", addr);
        usb_host_device_close(client, d);
        return;
    }
    if (mps <= 0 || mps > 512) mps = 64;
    if (usb_host_transfer_alloc((size_t)mps, 0, &xfer) != ESP_OK) {
        usb_host_interface_release(client, d, (uint8_t)found_itf);
        usb_host_device_close(client, d);
        return;
    }
    if (oep >= 0) {
        if (omps <= 0 || omps > 512) omps = 64;
        if (usb_host_transfer_alloc((size_t)omps, 0, &oxfer) == ESP_OK) {
            oxfer->device_handle = d;
            oxfer->bEndpointAddress = (uint8_t)oep;
            oxfer->callback = out_done;
        }
    }
    dev = d; itf = found_itf; gone = false;
    xfer->device_handle = d;
    xfer->bEndpointAddress = (uint8_t)ep;
    xfer->callback = in_done;
    xfer->num_bytes = mps;
    host_ok = true;
    if (usb_host_transfer_submit(xfer) == ESP_OK) inflight = true;
    ESP_LOGI(TAG, "USB-MIDI device %u: interface %d, endpoints in %02x out %02x", addr, itf, ep, oep);
}

static void close_device(void)
{
    host_ok = false;
    if (inflight) {
        usb_host_endpoint_halt(dev, xfer->bEndpointAddress);
        usb_host_endpoint_flush(dev, xfer->bEndpointAddress);
    }
    if (oxfer && oinflight) {
        usb_host_endpoint_halt(dev, oxfer->bEndpointAddress);
        usb_host_endpoint_flush(dev, oxfer->bEndpointAddress);
    }
    for (int i = 0; i < 50 && (inflight || oinflight); ++i) {   /* the flush completes them (as canceled) */
        usb_host_client_handle_events(client, pdMS_TO_TICKS(10));
    }
    if (oxfer) { usb_host_transfer_free(oxfer); oxfer = NULL; }
    oinflight = false;
    xStreamBufferReset(out_q);
    usb_host_interface_release(client, dev, (uint8_t)itf);
    usb_host_transfer_free(xfer);
    xfer = NULL;
    usb_host_device_close(client, dev);
    dev = NULL; itf = -1; gone = false;
}

static void host_lib_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t flags;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
    }
}

static void host_client_task(void *arg)
{
    (void)arg;
    const usb_host_client_config_t cc = {
        .is_synchronous = false, .max_num_event_msg = 5,
        .async = { .client_event_callback = client_event, .callback_arg = NULL },
    };
    if (usb_host_client_register(&cc, &client) != ESP_OK) { vTaskDelete(NULL); return; }
    for (;;) {
        usb_host_client_handle_events(client, 1);      /* (1 ms: the MIDI out queue is looked at as often) */
        pump_out();
        if (gone && dev) close_device();
        if (new_addr >= 0) { uint8_t a = (uint8_t)new_addr; new_addr = -1; open_device(a); }
    }
}

static void host_start(void)
{
    const usb_host_config_t hc = { .skip_phy_setup = false, .intr_flags = ESP_INTR_FLAG_LEVEL1 };
    if (usb_host_install(&hc) != ESP_OK) {
        ESP_LOGE(TAG, "USB host did not start");
        return;
    }
    out_q = xStreamBufferCreate(512, 4);
    out_lock = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(host_lib_task, "usb_lib", 3072, NULL, 5, NULL, 0);
    xTaskCreatePinnedToCore(host_client_task, "usb_midi_h", 3072, NULL, 6, NULL, 0);
}

static bool host_mode;

void usbmidi_start(bool host)
{
    msg = heap_caps_malloc(MSG_MAX, MALLOC_CAP_INTERNAL);
    host_mode = host;
    if (host) host_start(); else device_start();
}

bool usbmidi_connected(void) { return host_mode ? host_ok : tud_mounted(); }
bool usbmidi_host(void) { return host_mode; }
bool usbmidi_can_send(void) { return host_mode && host_ok && oxfer; }

/* Whole messages as USB-MIDI packets, all of a message or none (if the queue stays full for 20 ms). */
static void queue(const uint8_t *pk, size_t n)
{
    if (!out_q) return;
    xSemaphoreTake(out_lock, portMAX_DELAY);
    for (int i = 0; i < 20 && xStreamBufferSpacesAvailable(out_q) < n; ++i) vTaskDelay(1);
    if (xStreamBufferSpacesAvailable(out_q) >= n) xStreamBufferSend(out_q, pk, n, 0);
    xSemaphoreGive(out_lock);
}

void usbmidi_send(const uint8_t *m, size_t len)
{
    if (!usbmidi_can_send() || !len || m[0] < 0x80 || m[0] == 0xF0) return;
    uint8_t pk[4] = { (uint8_t)(m[0] < 0xF0 ? m[0] >> 4 : (len == 1 ? 0x5 : len == 2 ? 0x2 : 0x3)), m[0],
                      len > 1 ? m[1] : 0, len > 2 ? m[2] : 0 };
    queue(pk, 4);
}

void usbmidi_send_sysex_body(const uint8_t *body, size_t len)
{
    if (!usbmidi_can_send()) return;
    uint8_t pk[4 * 16];
    size_t n = 0, total = len + 1, done = 0;                       /* F0 + body (it ends with F7) */
    xSemaphoreTake(out_lock, portMAX_DELAY);                      /* (one SysEx: no other message inside it) */
    while (done < total) {
        size_t k = total - done < 3 ? total - done : 3;
        bool last = done + k >= total;
        pk[n] = last ? (uint8_t)(0x4 + k) : 0x4;                  /* CIN 4: start/continue; 5, 6, 7: end with 1, 2, 3 */
        for (size_t j = 0; j < 3; ++j) {
            size_t i = done + j;
            pk[n + 1 + j] = j < k ? (i == 0 ? 0xF0 : body[i - 1]) : 0;
        }
        n += 4; done += k;
        if (n == sizeof pk || last) {
            for (int i = 0; i < 50 && xStreamBufferSpacesAvailable(out_q) < n; ++i) vTaskDelay(1);
            xStreamBufferSend(out_q, pk, n, 0);
            n = 0;
        }
    }
    xSemaphoreGive(out_lock);
}
uint32_t usbmidi_messages(void) { return received; }
