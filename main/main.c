/* SPDX-License-Identifier: GPL-2.0-or-later */
/* EMPTY-32 for the M5Stack Cardputer ADV: Mike Saarna's clean-room MT-32 and GM/GS sound module
 * (https://github.com/msaarna/empty32), on the ESP32-S3.
 * The engine and its bank, AUTO / MT-32 / GM modes, USB-MIDI (PC or adapter), a MIDI file player from the SD card,
 * the keyboard as a piano, and EMPTY-32's own LCD interface (ui.c). */
#include "board.h"
#include "synth.h"
#include "e32bank.h"
#include "keyboard.h"
#include "display.h"
#include "ui.h"
#include "smf.h"
#include "files.h"
#include "order.h"
#include "battery.h"
#include "usbmidi.h"
#include "la.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "main";

#define KBD_CH 1                       /* MIDI channel 2: MT-32 part 1, and a GM channel (the start) */

/* The keyboard's channel (EMPTY-32's knob 4). What it plays is the engine's: whatever the song, the computer or the
 * [ ] keys last set there. */
static unsigned kb_chan = KBD_CH, octave = 4;
static int16_t held[128];                  /* note | channel << 8 each pressed key started (-1: none) */
static bool fn_held;

/* The song: its folder and its place in that folder's list (for previous / next / the next one at the end). */
static char *song_dir;                     /* [192], heap */
static char *song_name;                    /* [64], heap: for the footer */
static int song_idx = -1;
static bool song_ended;                    /* it played to its end: the next one waits for the last notes to fade */
static uint32_t quiet_ms, ended_ms;

static ui_state_t *ui;                     /* from the heap: static RAM is the engine's */
static bool info;                          /* the footer shows CPU / buffer / heap */

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ui->toast, sizeof ui->toast, fmt, ap);
    va_end(ap);
    ui->toast_until_ms = now_ms() + 1500;
}

static int semitone(int key)
{
    static const char lower[] = "zsxdcvgbhnjm,", upper[] = "q2w3er5t6y7ui";
    const char *p;
    if (key > 0 && key < 128 && (p = strchr(lower, key)) && *p) return (int)(p - lower);
    if (key > 0 && key < 128 && (p = strchr(upper, key)) && *p) return 12 + (int)(p - upper);
    return -1;
}

/* The two settings kept in NVS (all the rest starts afresh): the USB port's role (a change takes a restart: the
 * port's driver is chosen at start) and the mode (AUTO / MT-32 / GM). */
static uint8_t setting_get(const char *key, uint8_t dflt)
{
    nvs_handle_t h;
    uint8_t v = dflt;
    if (nvs_open("empty32", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, key, &v); nvs_close(h); }
    return v;
}

static void setting_set(const char *key, uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open("empty32", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, key, v);
        nvs_commit(h);
        nvs_close(h);
    }
}

static bool usb_host_setting(void) { return setting_get("usb_host", 0) != 0; }

static void usb_switch_and_restart(bool host)
{
    setting_set("usb_host", host);
    synth_panic();
    vTaskDelay(pdMS_TO_TICKS(600));                    /* the toast shows, the sound fades */
    esp_restart();
}

static void step_program(int d)
{
    la_channel_info_t c;
    if (la_channel_info((uint8_t)kb_chan, &c))
        synth_midi((uint8_t)(0xC0 | kb_chan), (uint8_t)((c.program + 128 + d) % 128), 0);
}

static void set_channel(unsigned ch)
{
    kb_chan = ch & 15u;
    la_channel_info_t c;
    bool part = la_channel_info((uint8_t)kb_chan, &c);
    toast(part && c.rhythm ? "CHANNEL %u (DRUMS)" : part ? "CHANNEL %u" : "CHANNEL %u: NO PART", kb_chan + 1);
}

/* ---- the MIDI file player ---- */

static bool is_song(unsigned i) { return !files_is_dir(i); }

/* The loaded song from its start, on a module as at start: nothing of the song before is left (its volumes, pitch
 * bends, timbres, and AUTO's MT-32 mode: a GM file without a reset of its own would play on the MT-32). */
static void start_song(void)
{
    song_ended = false;
    smf_stop();
    synth_reset_for_song();
    for (int i = 0; i < 128; ++i) held[i] = -1;
    smf_play();
    ui->toast_until_ms = 0;                            /* the footer shows the song */
}

static bool play_item(unsigned i)
{
    char *path = heap_caps_malloc(256, MALLOC_CAP_INTERNAL);
    if (!path) return false;
    bool ok = files_path(i, path, 256);
    if (ok) {
        song_ended = false;
        toast("LOADING...");
        ui_update(ui, now_ms());                       /* (a big file takes a moment to measure) */
        ok = smf_load_file(path);
    }
    free(path);
    if (!ok) { toast("NOT A MIDI FILE"); return false; }
    strncpy(song_dir, files_cwd_full(), 191);
    song_dir[191] = 0;
    strncpy(song_name, files_name(i), 63);
    song_name[63] = 0;
    char *dot = strrchr(song_name, '.');
    if (dot && dot != song_name) *dot = 0;
    song_idx = (int)i;
    start_song();
    return true;
}

/* A song picked in the browser, which closes. */
static void play_picked(unsigned i)
{
    ui->browse = 0;
    order_picked((int)i, files_count(), is_song, song_idx >= 0 && !strcmp(files_cwd_full(), song_dir));
    play_item(i);
}

/* The previous or next song (dir: -1 / +1) in its folder, in the player's order. False if there is none. The browser,
 * if it is open, stays where it is. */
static bool play_step(int dir)
{
    if (song_idx < 0 || !files_mounted()) return false;
    char *back = ui->browse ? heap_caps_malloc(192, MALLOC_CAP_INTERNAL) : NULL;
    if (back) strcpy(back, files_cwd_full());
    files_set_cwd(song_dir);
    bool ok = false;
    int i = song_idx;
    for (unsigned tries = files_count(); tries && !ok; --tries) {      /* (past files that do not play) */
        i = order_step(i, dir, files_count(), is_song);
        if (i < 0) break;
        ok = play_item((unsigned)i);
    }
    if (back) { files_set_cwd(back); free(back); ++ui->browse_version; }
    return ok;
}

static void next_order(void)
{
    static const char *const names[ORDER_MODES] = { "PLAY IN ORDER", "REPEAT FOLDER", "REPEAT SONG", "SHUFFLE" };
    order_set((enum play_order)((order_get() + 1) % ORDER_MODES));
    ui->order = (uint8_t)order_get();
    ++ui->browse_version;
    toast("%s", names[order_get()]);
}

static void open_browser(void)
{
    if (!files_mounted() && files_mount()) files_list();
    else if (files_mounted()) files_list();
    ui->sel = 0;
    if (song_idx >= 0 && !strcmp(files_cwd_full(), song_dir) && song_idx < (int)files_count()) ui->sel = (uint16_t)song_idx;
    ui->browse = 1;
    ++ui->browse_version;
}

/* Keys while the browser is open: ; . (up / down arrows) move, ENT opens, DEL goes up, ESC closes. */
static void browser_key(int k)
{
    unsigned n = files_count();
    switch (k) {
    case ';': if (ui->sel > 0) --ui->sel; else if (n) ui->sel = (uint16_t)(n - 1); break;
    case '.': if (ui->sel + 1u < n) ++ui->sel; else ui->sel = 0; break;
    case ',': ui->sel = ui->sel >= 6 ? (uint16_t)(ui->sel - 6) : 0; break;              /* left: a page up */
    case KEY_ENTER:
        if (!files_mounted()) { if (files_mount()) files_list(); ui->sel = 0; break; }
        if (ui->sel < n && files_is_dir(ui->sel)) { files_enter(ui->sel); ui->sel = 0; break; }
        if (ui->sel < n) play_picked(ui->sel);
        break;
    case KEY_BACKSPACE:
        if (n && !strcmp(files_name(0), "..")) { files_enter(0); ui->sel = 0; }
        break;
    case '`': ui->browse = 0; break;
    default: return;
    }
    ++ui->browse_version;
}

static void key_event(const struct key_event *ev)
{
    int k = ev->key, s = semitone(k);
    if (k == KEY_FN) { fn_held = ev->pressed; return; }
    if (ui->help && ev->pressed) {                     /* the help pages: / turns them, any other key closes */
        ui->help = k == '/' ? (uint8_t)((ui->help + 1) % (UI_HELP_PAGES + 1)) : 0;
        return;
    }
    if (ev->pressed && fn_held && (k == ',' || k == '/')) {          /* fn + left / right: previous / next song */
        if (!play_step(k == ',' ? -1 : 1)) toast(k == ',' ? "FIRST SONG" : "LAST SONG");
        return;
    }
    if (ev->pressed && fn_held && k == 'r') { next_order(); return; }   /* fn + R: in order, repeat, shuffle */
    if (ev->pressed && k == ' ') {                                   /* space: play / pause */
        if (smf_playing()) { smf_pause(!smf_paused()); }
        else if (smf_loaded()) start_song();
        else open_browser();
        return;
    }
    if (ui->browse) {
        if (ev->pressed) browser_key(k);
        return;
    }
    if (s >= 0 && (fn_held || !ev->pressed) && held[k] < 0) return;  /* (fn + a note key: nothing) */
    if (s >= 0) {
        if (ev->pressed) {
            int ch = (int)kb_chan;
            int note = ui->drums ? 36 + s : (int)octave * 12 + s;   /* the kit from its bass drum */
            if (note > 127) return;
            held[k] = (int16_t)(note | ch << 8);
            synth_midi((uint8_t)(0x90 | ch), (uint8_t)note, 100);
        } else if (held[k] >= 0) {
            synth_midi((uint8_t)(0x80 | held[k] >> 8), (uint8_t)(held[k] & 0x7F), 0);
            held[k] = -1;
        }
        return;
    }
    if (!ev->pressed) return;
    switch (k) {
    case '[': step_program(-1); break;
    case ']': step_program(1);  break;
    case '9': set_channel(kb_chan + 15); break;                          /* channel - / + */
    case '0': set_channel(kb_chan + 1); break;
    case '-': if (octave > 1) --octave; toast("OCTAVE %+d", (int)octave - 4); break;
    case '=': if (octave < 8) ++octave; toast("OCTAVE %+d", (int)octave - 4); break;
    case ';': synth_set_volume(synth_volume() + 5); toast("VOLUME %u%%", synth_volume()); break;          /* up */
    case '.': synth_set_volume(synth_volume() >= 5 ? synth_volume() - 5 : 0); toast("VOLUME %u%%", synth_volume()); break;
    case '`':                                                            /* esc: full MIDI panic & reset */
        song_ended = false;
        smf_stop();
        synth_reset_all();
        for (int i = 0; i < 128; ++i) held[i] = -1;
        toast("MIDI RESET!");
        break;
    case KEY_TAB: {                                                      /* AUTO -> MT-32 -> GM -> AUTO */
        enum synth_mode m = (enum synth_mode)((synth_mode_setting() + 1) % 3);
        synth_set_mode(m);
        setting_set("mode", (uint8_t)m);                              /* (the mode at the next start too) */
        toast(m == SYNTH_AUTO ? "MODE: AUTO" : m == SYNTH_MT32 ? "MODE: MT-32" : "MODE: GM/GS");
        break;
    }
    case KEY_ENTER: open_browser(); break;
    case KEY_BACKSPACE: song_ended = false; smf_stop(); synth_panic(); toast("ALL NOTES OFF"); break;
    case 'l': synth_set_low_latency(!synth_low_latency()); toast(synth_low_latency() ? "LATENCY 12ms (LIVE)" : "LATENCY 64ms (PLAY)"); break;
    case '/': ui->help = 1; break;
    case 'a': {                                                          /* USB role: press twice */
        static uint32_t armed_ms;
        bool to_host = !usbmidi_host();
        if (armed_ms && now_ms() - armed_ms < 3000) {
            toast(to_host ? "USB ADAPTER MODE..." : "USB PC MODE...");
            ui_update(ui, now_ms());
            usb_switch_and_restart(to_host);
        }
        armed_ms = now_ms();
        toast(to_host ? "A AGAIN: USB ADAPTER" : "A AGAIN: USB PC");
        break;
    }
    case 'k': {                                                          /* sound: internal / external / both */
        if (!usbmidi_host()) { toast("K: IN ADAPTER MODE"); break; }   /* (PC mode has no MIDI out) */
        enum synth_route r = (enum synth_route)((synth_route() + 1) % 3);
        synth_set_route(r);
        if (r != SYNTH_ROUTE_INT && !usbmidi_can_send())
            toast("NO MIDI OUT YET");
        else
            toast(r == SYNTH_ROUTE_INT ? "SOUND: INTERNAL" : r == SYNTH_ROUTE_EXT ? "SOUND: EXTERNAL" : "SOUND: INT + EXT");
        break;
    }
    case 'o': if (!fn_held) break;                                       /* fn + O: the info line */
        info = !info; if (!info) toast("INFO OFF"); break;
    case 'p': {                                                          /* fn + P: one / two cores (diagnostics) */
        if (!fn_held) break;
        struct synth_stats st; synth_stats(&st);
        synth_set_dual_core(!st.dual_core);
        toast(st.dual_core ? "ONE CORE" : "TWO CORES");
        break;
    }
    default: break;
    }
}

/* The UI's state, every 40 ms (50 ms while the logo scrolls), as EMPTY-32's FM-1 main loop does it. */
static void refresh(void)
{
    static uint32_t boot_t0, last_note_ms, last_msgs;
    static bool note_seen, boot_scroll = true, usb_was;
    uint32_t now = now_ms();
    if (!boot_t0) boot_t0 = now;

    enum synth_mode set = synth_mode_setting();
    struct synth_stats st;
    synth_stats(&st);
    ui->ui_mode = set == SYNTH_AUTO ? UI_MODE_AUTO : set == SYNTH_MT32 ? UI_MODE_MT : UI_MODE_GM;
    ui->mode = synth_is_mt32() ? LA_MODE_MT32 : LA_MODE_GM;
    ui->low_latency = synth_low_latency();
    const uint8_t *sys = la_mem_system();
    ui->rev_mode  = sys[LA_SYS_REVERB_MODE] & 3u;
    ui->rev_time  = sys[LA_SYS_REVERB_TIME] & 7u;
    ui->rev_level = sys[LA_SYS_REVERB_LEVEL] & 7u;
    ui->kb_chan = (uint8_t)kb_chan;
    ui->kb_oct = (int8_t)((int)octave - 4);
    la_channel_info_t c;
    ui->no_part = !la_channel_info((uint8_t)kb_chan, &c);
    ui->prog = c.program;
    ui->bank = c.bank;
    ui->drums = c.rhythm;
    memcpy(ui->patch, c.name, sizeof ui->patch);
    static uint32_t bat_ms;
    if (!bat_ms || now - bat_ms >= 2000u) { bat_ms = now | 1u; ui->battery = (int8_t)battery_percent(); }
    ui->vol_pct = (uint8_t)synth_volume();
    ui->cpu1_on = st.dual_core;
    ui->route = (uint8_t)synth_route();
    ui->partials = (uint16_t)st.partials;
    ui->max_partials = (uint16_t)(ui->mode == LA_MODE_GM && st.partial_limit ? st.partial_limit : 32u);

    bool usb = usbmidi_connected();
    if (usb != usb_was) {
        if (usbmidi_host()) toast(usb ? "MIDI ADAPTER READY" : "MIDI ADAPTER REMOVED");
        else                toast(usb ? "USB MIDI CONNECTED" : "USB MIDI OFF");
    }
    usb_was = usb;
    uint32_t msgs = usbmidi_messages();
    ui->usb_on = usb;

    la_part_levels(ui->part_lvl);
    bool any = st.partials > 0 || msgs != last_msgs;
    last_msgs = msgs;
    for (unsigned p = 0; p < LA_PARTS && !any; ++p)
        if (ui->part_lvl[p] >= 8u) any = true;
    if (any) { note_seen = true; last_note_ms = now; }
    ui->playing = note_seen && now - last_note_ms < 3500u;
    if (ui->playing) boot_scroll = false;
    if (boot_scroll) {
        const uint32_t lead = 4u, steps = 53u + 15u, tail = 24u;
        uint32_t step = (now - boot_t0) / 50u;
        if (step >= lead + steps + tail)  boot_scroll = false;
        else if (step < lead)             ui->boot_pos = -16;
        else if (step < lead + steps)     ui->boot_pos = (int16_t)(-15 + (int32_t)(step - lead));
        else                              ui->boot_pos = 53;
    }
    ui->boot_scroll = boot_scroll;

    const char *lcd = la_display_text();
    strncpy(ui->lcd, lcd ? lcd : "", LA_DISPLAY_LEN);
    ui->lcd[LA_DISPLAY_LEN] = '\0';

    /* the footer: a fresh toast first, then the info line, then the song's clock and name */
    if ((int32_t)(ui->toast_until_ms - now) <= 0) {
        if (info) {
            if ((now / 2000) & 1)                      /* two info lines, 2 s each */
                snprintf(ui->toast, sizeof ui->toast, "C1 %u%% C0 %u%% W %u%%%s", st.cpu_avg, st.core0, st.wait,
                         e32bank_states_in_ram() ? " R" : "");      /* R: the loop states had to go in RAM */
            else
                snprintf(ui->toast, sizeof ui->toast, "CPU %u/%u%% B%u H%uk", st.cpu_avg, st.cpu_peak,
                         (unsigned)st.underruns, (unsigned)(esp_get_minimum_free_heap_size() / 1024));
            ui->toast_until_ms = now + 300;
        } else if (smf_playing()) {                    /* the clock, then as much of the name as fits */
            uint32_t p = smf_position_ms() / 1000;
            static const char *const marks[ORDER_MODES] = { "", "F ", "1 ", "S " };
            snprintf(ui->toast, sizeof ui->toast, "%s%s%u:%02u %s", marks[order_get()], smf_paused() ? "II " : "",
                     (unsigned)(p / 60), (unsigned)(p % 60), song_name);
            ui->toast_until_ms = now + 300;
        }
    }
    /* the end of a song: the next one starts a second after its last note has faded (5 s at most) */
    if (smf_take_finished()) { song_ended = true; ended_ms = quiet_ms = now; }
    if (song_ended) {
        if (st.partials) quiet_ms = now;
        if (now - quiet_ms >= 1000u || now - ended_ms >= 5000u) {
            song_ended = false;
            if (order_get() == ORDER_ONE) start_song();
            else if (!play_step(1)) toast("END OF FOLDER");
        }
    }
    ui->now_playing = (int16_t)(smf_playing() && song_idx >= 0 && !strcmp(files_cwd_full(), song_dir) ? song_idx : -1);
    ui_update(ui, now);
}

void app_main(void)
{
    for (int i = 0; i < 128; ++i) held[i] = -1;

    i2c_master_bus_handle_t bus;
    const i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_0, .sda_io_num = BOARD_I2C_SDA, .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bc, &bus));

    esp_err_t nv = nvs_flash_init();
    if (nv == ESP_ERR_NVS_NO_FREE_PAGES || nv == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    bool usb_host = usb_host_setting();
    ui = heap_caps_calloc(1, sizeof *ui, MALLOC_CAP_INTERNAL);
    song_dir = heap_caps_calloc(1, 192, MALLOC_CAP_INTERNAL);
    song_name = heap_caps_calloc(1, 64, MALLOC_CAP_INTERNAL);
    display_init();
    ui_init(UI_MODE_AUTO);

    la_init();
    if (!e32bank_attach()) {
        ESP_LOGE(TAG, "bank not valid");
        snprintf(ui->toast, sizeof ui->toast, "NO VALID BANK!");
        ui->toast_until_ms = now_ms() + 600000;
    }
    synth_start(bus);
    unsigned saved_mode = setting_get("mode", SYNTH_AUTO);
    if (saved_mode <= SYNTH_GM && saved_mode != SYNTH_AUTO) synth_set_mode((enum synth_mode)saved_mode);
    if (!keyboard_init(bus))
        ESP_LOGE(TAG, "keyboard not found");
    battery_init();
    order_init(esp_random);
    smf_init();
    usbmidi_start(usb_host);
    if (files_mount()) files_list();                   /* (again when the browser opens, if no card now) */
    esp_reset_reason_t rr = esp_reset_reason();        /* a crash says so: what it was is the first clue */
    if (rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT || rr == ESP_RST_TASK_WDT || rr == ESP_RST_WDT ||
        rr == ESP_RST_BROWNOUT) {
        snprintf(ui->toast, sizeof ui->toast, "RESTARTED: %s", rr == ESP_RST_PANIC ? "CRASH" :
                 rr == ESP_RST_BROWNOUT ? "POWER" : "WATCHDOG");
        ui->toast_until_ms = now_ms() + 6000;
    } else if (usb_host) {                             /* (until the first key or event toast) */
        snprintf(ui->toast, sizeof ui->toast, "USB: ADAPTER MODE");
        ui->toast_until_ms = now_ms() + 4000;
    }

    TickType_t last = 0;
    for (;;) {
        struct key_event ev;
        while (keyboard_poll(&ev))
            key_event(&ev);
        if (xTaskGetTickCount() - last >= pdMS_TO_TICKS(ui->boot_scroll ? 50 : 40)) {
            last = xTaskGetTickCount();
            refresh();
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}
