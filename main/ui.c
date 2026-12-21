/* SPDX-License-Identifier: GPL-2.0-only */
/* EMPTY-32's TFT interface on the Cardputer ADV's 240 x 135 LCD.
 *
 * Derived from firmware/fm1/fm1_ui.h of EMPTY-32 by Mike Saarna (GPL-2.0-only): the three Roland-LCD themes
 * (MT-32 emerald/yellow, SC-55 orange/black, AUTO cobalt/ice), the proportional 5x7 font, the SysEx display window,
 * the two automatic views (IDLE: big patch cards after 3.5 s without notes; PLAYING: 10-segment bar graph with
 * floating peak hold, 9 parts in MT-32, 16 channels in GM/GS), the EMPTY 32 logo marquee at boot, toasts.
 * Laid out again for 135 rows: the FM-1's 240 x 240 has 105 more. Same zero-framebuffer approach: every element
 * is streamed as one window from the display's small strip buffer, and only what changed is redrawn.
 *
 *   y   0..17   header: EMPTY-32 <mode> title pad, right badge (MT/GM in AUTO, 2C/1C locked)
 *   y  19..39   SysEx LCD window (MT-32 20 chars / SC-55 32 chars)
 *   y  42..117  PLAYING: bars 42..90, rule 92, labels 93..101, patch / partials / channel 103..117
 *               IDLE:    patch card 42..79, latency / reverb 82..98, volume / octave 101..117
 *   y 119       footer rule
 *   y 120..134  key legend (the main keys) or a toast
 * The help pages (key /) take the whole screen.
 */
#include "ui.h"
#include "ui_font.h"
#include "display.h"
#include "files.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include <string.h>
#include <stdio.h>
#include <stdbool.h>

#define UI_W 240u
#define UI_H 135u

/* RGB565 byte-swapped for the big-endian ST7789 SPI stream */
#define UI_C(x) ((uint16_t)((((x) >> 8) | ((x) << 8)) & 0xFFFFu))

typedef struct { uint16_t bg, pad, fg, lbl, line; } ui_theme_t;

static const ui_theme_t ui_themes[3] = {
    /* UI_MODE_MT: emerald (#358D02) / olive-lime solid pad (#6BA806) / bright yellow (#EDFE0D) */
    { UI_C(0x3460), UI_C(0x6D40), UI_C(0xEFE1), UI_C(0xC741), UI_C(0x1AA0) },
    /* UI_MODE_GM: SC-55 orange (#FF6100) / burnt-orange pad (#CE4900) / black */
    { UI_C(0xFB00), UI_C(0xCA40), UI_C(0x0000), UI_C(0x2040), UI_C(0x9180) },
    /* UI_MODE_AUTO: cobalt (#0E4FA8) / cerulean solid pad (#2979DE) / ice-white (#E6F9FF) */
    { UI_C(0x0A75), UI_C(0x2BDB), UI_C(0xEFDF), UI_C(0x9EDF), UI_C(0x018D) }
};

#define UI_BAR_SEGS    10u   /* 10 chunky segments: 4 px block + 1 px gap = 49 px (the FM-1: 6 + 1) */
#define UI_SEG_H       4u
#define UI_BAR_Y       42u
#define UI_BAR_H       (UI_BAR_SEGS * (UI_SEG_H + 1u) - 1u)
#define UI_BOOT_LOGO_W 53u   /* "EMPTY 32" 53 x 6 bitmap (bit 5 = top, bit 0 = bottom) */

static const uint8_t ui_boot_logo[UI_BOOT_LOGO_W] = {
    0x3Fu, 0x3Fu, 0x29u, 0x29u, 0x29u, 0x21u, 0x00u, 0x3Fu, 0x3Fu, 0x18u, 0x0Cu, 0x18u,
    0x3Fu, 0x3Fu, 0x00u, 0x3Fu, 0x3Fu, 0x24u, 0x24u, 0x3Cu, 0x18u, 0x00u, 0x20u, 0x20u,
    0x3Fu, 0x3Fu, 0x20u, 0x20u, 0x00u, 0x30u, 0x38u, 0x0Fu, 0x0Fu, 0x38u, 0x30u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x22u, 0x23u, 0x29u, 0x3Du, 0x37u, 0x22u, 0x00u, 0x11u,
    0x33u, 0x27u, 0x2Du, 0x39u, 0x11u
};

/* The footer's legend: the main keys only (the FM-1 has one fixed line too); the rest is on the help pages. */
static const char ui_legend[] = "ENT:FILES  /:HELP";

/* The help pages: every key, bold 2x, key | what it does. */
static const char *const ui_help[UI_HELP_PAGES][2 * 7] = {
    { "TAB",  "MODE AUTO/MT/GM",
      "; .",  "VOLUME UP/DOWN",
      "[ ]",  "PROGRAM -/+",
      "9 0",  "CHANNEL -/+",
      "- =",  "OCTAVE -/+",
      "ESC",  "MIDI RESET",
      "DEL",  "ALL NOTES OFF" },
    { "ENT",  "MIDI FILES (SD)",
      "SPC",  "PLAY / PAUSE",
      "FN ,", "PREVIOUS SONG",
      "FN /", "NEXT SONG",
      "FN R", "REPEAT/SHUFFLE",
      "Z..,", "NOTES (Q..I UP)",
      "L",    "LATENCY 64/12ms" },
    { "A A",  "USB: PC/ADAPTER",
      "K",    "ADAPTER: INT/EXT",
      "FN O", "INFO: CPU, HEAP",
      "FN P", "1 OR 2 CORES",
      "/",    "NEXT PAGE, EXIT",
      "",     "", "", "" },
};

/* All the drawing state lives on the heap: the static RAM is the engine's. */
typedef struct {
    ui_state_t prev;
    uint16_t   bar_mask[LA_PARTS];
    uint8_t    bar_peak[LA_PARTS];
    uint32_t   bar_hold_ms[LA_PARTS];
    uint8_t    prev_show_bars, prev_bar_mode, theme;
    uint8_t    help_shown, browsing;
    uint32_t   browse_shown;
} ui_ctx_t;
static ui_ctx_t *g;

static const ui_theme_t *ui_theme_active(void) { return &ui_themes[g->theme < 3u ? g->theme : 0u]; }

/* ---- primitives: each one fills the strip buffer chunk by chunk and sends it as a window ---- */

static void ui_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint16_t col)
{
    if (!w || !h || x >= UI_W || y >= UI_H) return;
    if (x + w > UI_W) w = UI_W - x;
    if (y + h > UI_H) h = UI_H - y;
    while (h) {
        uint32_t cap;
        uint16_t *px = display_strip_take(&cap);
        uint32_t rows = cap / w;
        if (rows > h) rows = h;
        for (uint32_t i = 0; i < rows * w; i++) px[i] = col;
        display_strip_send((int)x, (int)y, (int)w, (int)rows);
        y += rows;
        h -= rows;
    }
}

/* Trimmed column range [lo..hi] for proportional kerning (space returns 0). */
static uint32_t ui_glyph_span(uint8_t ch, uint32_t *lo, uint32_t *hi)
{
    if (ch <= 0x20u || ch > 0x7Eu) { *lo = 0; *hi = 0; return 0; }
    const uint8_t *gl = ui_font5x7[ch - 0x20u];
    uint32_t a = 0, b = 4;
    while (a < 5u && gl[a] == 0) a++;
    if (a == 5u) { *lo = 0; *hi = 0; return 0; }
    while (b > a && gl[b] == 0) b--;
    *lo = a; *hi = b;
    return (b - a) + 1u;
}

static uint32_t ui_measure_text(const char *s, uint32_t sx)
{
    uint32_t w = 0;
    for (uint32_t i = 0; s[i]; i++) {
        uint32_t lo, hi;
        uint32_t cw = ui_glyph_span((uint8_t)s[i], &lo, &hi);
        if (i) w += sx;
        w += (cw ? cw : 3u) * sx;
    }
    return w;
}

/* Proportional text inside a filled pad. align: 0 left (4 px inset), 1 centred, 2 right (4 px), 3 right (1 px),
 * 4 left (1 px). The whole pad is one window: no flicker. */
static void ui_pad_text(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        const char *s, uint32_t sx, uint32_t sy, uint32_t align,
                        uint16_t fg, uint16_t bg)
{
    if (!w || !h || x >= UI_W || y >= UI_H) return;
    if (x + w > UI_W) w = UI_W - x;
    if (y + h > UI_H) h = UI_H - y;
    uint32_t tw = ui_measure_text(s, sx);
    uint32_t th = 7u * sy;
    uint32_t ox = 4u;
    if (align == 1u) ox = (w > tw) ? ((w - tw) / 2u) : 0u;
    else if (align == 2u) ox = (w > tw + 4u) ? (w - tw - 4u) : 0u;
    else if (align == 3u) ox = (w > tw + 1u) ? (w - tw - 1u) : 0u;
    else if (align == 4u) ox = 1u;
    uint32_t oy = (h > th) ? ((h - th) / 2u) : 0u;

    uint32_t py = 0;
    while (py < h) {
        uint32_t cap;
        uint16_t *px = display_strip_take(&cap);
        uint32_t rows = cap / w;
        if (rows > h - py) rows = h - py;
        for (uint32_t r = 0; r < rows; r++, py++) {
            uint16_t *row = px + r * w;
            for (uint32_t i = 0; i < w; i++) row[i] = bg;
            if (py < oy || py >= oy + th) continue;
            uint32_t gr = (py - oy) / sy;
            uint32_t cx = ox;
            for (uint32_t i = 0; s[i] && cx < w; i++) {
                uint8_t ch = (uint8_t)s[i];
                uint32_t lo, hi;
                uint32_t cw = ui_glyph_span(ch, &lo, &hi);
                if (!cw) {
                    cx += 3u * sx;
                } else {
                    const uint8_t *gl = ui_font5x7[ch - 0x20u];
                    for (uint32_t c = lo; c <= hi && cx < w; c++) {
                        uint16_t col = ((gl[c] >> gr) & 1u) ? fg : bg;
                        for (uint32_t k = 0; k < sx && cx < w; k++) row[cx++] = col;
                    }
                }
                cx += sx;
            }
        }
        display_strip_send((int)x, (int)(y + py - rows), (int)w, (int)rows);
    }
}

static void ui_u32_str(char *dst, uint32_t v, uint32_t width)
{
    for (uint32_t i = width; i > 0; i--) {
        dst[i - 1u] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    dst[width] = '\0';
}

/* Truncate to max_px, with ".." when it was cut. */
static void ui_truncate_text(char *dst, const char *src, uint32_t cap, uint32_t sx, uint32_t max_px)
{
    uint32_t n = 0;
    while (src[n] && n + 1u < cap) { dst[n] = src[n]; n++; }
    dst[n] = '\0';
    if (ui_measure_text(dst, sx) <= max_px) return;
    while (n > 0u) {
        n--;
        dst[n] = '\0';
        if (n + 3u <= cap) {
            dst[n] = '.'; dst[n + 1] = '.'; dst[n + 2] = '\0';
            if (ui_measure_text(dst, sx) <= max_px) return;
            dst[n] = '\0';
        }
    }
}

/* Bold 2x when it fits, else 1x (still 2 rows tall); bold: always 2x, cut with "..". */
static void ui_fit_text_b(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const char *s, uint32_t align,
                          uint16_t fg, uint16_t bg, bool bold);
static void ui_fit_text(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const char *s, uint32_t align,
                        uint16_t fg, uint16_t bg)
{
    ui_fit_text_b(x, y, w, h, s, align, fg, bg, false);
}
static void ui_fit_text_b(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const char *s, uint32_t align,
                          uint16_t fg, uint16_t bg, bool bold)
{
    char t[64];
    uint32_t room = w > 8u ? w - 8u : w;
    uint32_t sx = bold || ui_measure_text(s, 2u) <= room ? 2u : 1u;
    ui_truncate_text(t, s, sizeof t, sx, room);
    ui_pad_text(x, y, w, h, t, sx, 2u, align, fg, bg);
}

static void ui_trim_lcd(char *dst, const char *src, uint32_t max_len)
{
    uint32_t len = 0;
    while (len < max_len && src[len]) len++;
    uint32_t a = 0;
    while (a < len && src[a] == ' ') a++;
    uint32_t b = len;
    while (b > a && src[b - 1u] == ' ') b--;
    uint32_t n = b - a;
    for (uint32_t i = 0; i < n; i++) dst[i] = src[a + i];
    dst[n] = '\0';
}

static void ui_fmt_reverb(char *dst, uint8_t mode, uint8_t tim, uint8_t lvl)
{
    static const char *const rnames[4] = { "ROOM", "HALL", "PLAT", "DLY" };
    const char *rn = rnames[mode & 3u];
    uint32_t k = 0;
    while (rn[k]) { dst[k] = rn[k]; k++; }
    dst[k++] = ' ';
    dst[k++] = 'T'; dst[k++] = (char)('0' + (tim & 7u));
    dst[k++] = 'L'; dst[k++] = (char)('0' + (lvl & 7u));
    dst[k] = '\0';
}

/* Channel 10: the MT-32's rhythm part, or the SC-55's drum sets (GS program numbers). */
static const char *ui_kit_name(uint8_t mode, uint8_t prog)
{
    if (mode != LA_MODE_GM) return "RHYTHM";
    switch (prog) {
    case 0:   return "STANDARD SET";
    case 8:   return "ROOM SET";
    case 16:  return "POWER SET";
    case 24:  return "ELECTRONIC SET";
    case 25:  return "TR-808 SET";
    case 32:  return "JAZZ SET";
    case 40:  return "BRUSH SET";
    case 48:  return "ORCHESTRA SET";
    case 56:  return "SFX SET";
    case 127: return "CM-64/32L SET";
    default:  return "DRUM SET";
    }
}

/* ---- the views ---- */

/* One segmented meter column from a 10-bit mask (bit 9 = top segment), in a single window. */
static void ui_draw_bar_mask(uint32_t col_idx, uint32_t n_cols, uint16_t mask, const ui_theme_t *th)
{
    uint32_t col_w = (n_cols <= 9u) ? 22u : 12u;
    uint32_t pitch = (n_cols <= 9u) ? 25u : 14u;
    uint32_t x0 = 9u + col_idx * pitch;
    uint32_t cap;
    uint16_t *px = display_strip_take(&cap);           /* 22 x 49 fits in the strip */
    uint16_t *p = px;
    for (uint32_t s = 0; s < UI_BAR_SEGS; s++) {
        uint32_t seg = (UI_BAR_SEGS - 1u) - s;
        uint16_t c = ((mask >> seg) & 1u) ? th->fg : th->pad;
        for (uint32_t r = 0; r < UI_SEG_H; r++)
            for (uint32_t i = 0; i < col_w; i++) *p++ = c;
        if (s + 1u < UI_BAR_SEGS)
            for (uint32_t i = 0; i < col_w; i++) *p++ = th->bg;
    }
    display_strip_send((int)x0, (int)UI_BAR_Y, (int)col_w, (int)UI_BAR_H);
}

static void ui_paint_playing_zone(uint8_t engine_mode, const ui_theme_t *th)
{
    uint32_t n_cols = (engine_mode == LA_MODE_GM) ? 16u : 9u;
    ui_rect(0, 41, UI_W, 78, th->bg);
    for (uint32_t i = 0; i < n_cols; i++)
        ui_draw_bar_mask(i, n_cols, 0u, th);
    ui_rect(6, 92, 228, 1, th->line);
    uint32_t col_w = (n_cols <= 9u) ? 22u : 12u;
    uint32_t pitch = (n_cols <= 9u) ? 25u : 14u;
    for (uint32_t i = 0; i < n_cols; i++) {
        char lb[4];
        if (n_cols == 9u && i == 8u) {
            lb[0] = 'R'; lb[1] = '\0';
        } else if (i + 1u < 10u) {
            lb[0] = (char)('1' + i); lb[1] = '\0';
        } else {
            lb[0] = '1'; lb[1] = (char)('0' + (i + 1u - 10u)); lb[2] = '\0';
        }
        ui_pad_text(9u + i * pitch, 93u, col_w, 9u, lb, 1, 1, 1, th->lbl, th->bg);
    }
    memset(g->bar_mask, 0, sizeof g->bar_mask);
    memset(g->bar_peak, 0, sizeof g->bar_peak);
    memset(g->bar_hold_ms, 0, sizeof g->bar_hold_ms);
}

static void ui_paint_idle_zone(const ui_theme_t *th)
{
    ui_rect(0, 41, UI_W, 78, th->bg);
    ui_rect(6, 42, 228, 38, th->line);                /* hero patch card bezel */
    ui_rect(7, 43, 226, 36, th->pad);
}

static void ui_paint_chrome(uint8_t ui_mode, uint8_t engine_mode, uint8_t playing)
{
    g->theme = ui_mode < 3u ? ui_mode : 0u;
    const ui_theme_t *th = ui_theme_active();
    ui_rect(0, 0, UI_W, UI_H, th->bg);
    ui_rect(6, 17, 228, 1, th->line);
    ui_rect(6, 19, 228, 21, th->line);                /* SysEx LCD window bezel */
    ui_rect(7, 20, 226, 19, th->pad);
    if (playing)
        ui_paint_playing_zone(engine_mode, th);
    else
        ui_paint_idle_zone(th);
    ui_rect(6, 119, 228, 1, th->line);
}

static void ui_paint_help(uint8_t page)
{
    const ui_theme_t *th = ui_theme_active();
    char title[16] = "KEYS  1/3";
    title[6] = (char)('0' + page);
    title[8] = (char)('0' + UI_HELP_PAGES);
    ui_rect(0, 0, UI_W, UI_H, th->bg);
    ui_pad_text(6, 1, 228, 15, title, 2, 2, 1, th->fg, th->pad);
    for (uint32_t i = 0; i < 7u && ui_help[page - 1u][2u * i][0]; i++) {
        uint32_t y = 18u + i * 17u;
        ui_pad_text(4, y, 44, 15, ui_help[page - 1u][2u * i], 2, 2, 1, th->fg, th->pad);
        ui_fit_text(52, y, 186, 15, ui_help[page - 1u][2u * i + 1u], 0, th->fg, th->bg);
    }
}

/* The SD browser: the folder on top, 6 items, the keys at the bottom. Redrawn whole on each change (a key press). */
#define UI_ROWS 6u
static void ui_paint_browser(const ui_state_t *cur)
{
    const ui_theme_t *th = ui_theme_active();
    ui_rect(0, 0, UI_W, UI_H, th->bg);
    char t[48];
    snprintf(t, sizeof t, "SD %s", files_cwd());
    ui_fit_text_b(4, 1, 232, 15, t, 0, th->fg, th->pad, true);
    unsigned n = files_count();
    if (!files_mounted() || !n) {
        ui_pad_text(4, 44, 232, 15, files_mounted() ? "NO MIDI FILES HERE" : "NO SD CARD", 2, 2, 1, th->fg, th->bg);
        ui_pad_text(4, 64, 232, 15, files_mounted() ? "" : "INSERT IT, THEN ENT", 2, 2, 1, th->lbl, th->bg);
    } else {
        unsigned top = cur->sel >= UI_ROWS ? cur->sel - (UI_ROWS - 1u) : 0u;
        for (unsigned r = 0; r < UI_ROWS && top + r < n; r++) {
            unsigned i = top + r;
            bool on = i == cur->sel;
            char row[64];
            snprintf(row, sizeof row, "%s%s%s", (int)i == cur->now_playing ? "> " : "", files_name(i),
                     files_is_dir(i) ? "/" : "");
            char *dot = files_is_dir(i) ? NULL : strrchr(row, '.');
            if (dot && dot != row) *dot = 0;                /* (the extension: room for the name) */
            ui_fit_text_b(4, 18u + r * 17u, 232, 15, row, 0, on ? th->bg : th->fg, on ? th->fg : th->bg, true);
        }
    }
    ui_rect(6, 119, 228, 1, th->line);
    static const char *const foot[4] = { "ENT:OPEN  ESC:BACK", "FN R: REPEAT FOLDER", "FN R: REPEAT SONG", "FN R: SHUFFLE" };
    ui_fit_text(2, 120, 236, 15, foot[cur->order & 3u], 1, th->lbl, th->bg);
}

static void ui_reset_prev(void)
{
    memset(&g->prev, 0xFF, sizeof g->prev);
    g->prev.lcd[0]   = 1;                             /* sentinel: forces the LCD window */
    g->prev.toast[0] = 1;                             /* and the footer */
}

void ui_init(uint8_t ui_mode)
{
    g = heap_caps_calloc(1, sizeof *g, MALLOC_CAP_INTERNAL);
    ui_paint_chrome(ui_mode, LA_MODE_GM, 1u);
    ui_reset_prev();
    g->prev.ui_mode    = ui_mode;
    g->prev_show_bars  = 1u;
    g->prev_bar_mode   = LA_MODE_GM;
}

void ui_update(const ui_state_t *cur, uint32_t now_ms)
{
    if (!g) return;
    if (cur->browse && !cur->help) {
        uint8_t theme = cur->ui_mode < 3u ? cur->ui_mode : 0u;
        if (cur->browse_version != g->browse_shown || theme != g->theme || !g->browsing) {
            g->theme = theme;
            ui_paint_browser(cur);
            g->browse_shown = cur->browse_version;
            g->browsing = 1;
            g->help_shown = 0;
            g->prev.ui_mode = 0xFF;                   /* the whole screen comes back after */
        }
        return;
    }
    g->browsing = 0;
    if (cur->help) {
        uint8_t theme = cur->ui_mode < 3u ? cur->ui_mode : 0u;
        if (cur->help != g->help_shown || theme != g->theme) {   /* (once per page: not every frame) */
            g->theme = theme;
            ui_paint_help(cur->help);
            g->help_shown = cur->help;
            g->prev.ui_mode = 0xFF;                   /* the whole screen comes back after */
        }
        return;
    }
    g->help_shown = 0;
    uint8_t show_bars = (uint8_t)(cur->playing || cur->boot_scroll);
    uint8_t bar_mode  = cur->boot_scroll ? LA_MODE_GM : cur->mode;
    int theme_changed    = (cur->ui_mode != g->prev.ui_mode);
    int engine_changed   = (cur->mode != g->prev.mode);
    int view_changed     = (show_bars != g->prev_show_bars);
    int bar_mode_changed = (bar_mode != g->prev_bar_mode);

    if (theme_changed) {
        ui_paint_chrome(cur->ui_mode, bar_mode, show_bars);
        ui_reset_prev();
        g->prev_show_bars = show_bars;
        g->prev_bar_mode  = bar_mode;
    } else if (view_changed) {
        if (show_bars) ui_paint_playing_zone(bar_mode, ui_theme_active());
        else           ui_paint_idle_zone(ui_theme_active());
        g->prev_show_bars = show_bars;
        g->prev_bar_mode  = bar_mode;
    } else if (bar_mode_changed && show_bars) {
        ui_paint_playing_zone(bar_mode, ui_theme_active());
        g->prev_bar_mode = bar_mode;
    }
    const ui_theme_t *th = ui_theme_active();
    int zone_dirty = theme_changed || view_changed || (bar_mode_changed && show_bars);
    ui_state_t *pv = &g->prev;

    /* 1. header */
    if (theme_changed || engine_changed || cur->cpu1_on != pv->cpu1_on || cur->route != pv->route) {
        const char *title = (cur->ui_mode == UI_MODE_GM)   ? "EMPTY-32 GM/GS"
                          : (cur->ui_mode == UI_MODE_AUTO) ? "EMPTY-32 AUTO"
                                                           : "EMPTY-32 MT";
        ui_pad_text(6, 1, 172, 15, title, 2, 2, 0, th->fg, th->pad);
        const char *badge;
        if (cur->route == 1u)                  badge = "EXT";              /* the sound goes to the MIDI out */
        else if (cur->route == 2u)             badge = "I+E";
        else if (cur->ui_mode == UI_MODE_AUTO) badge = (cur->mode == LA_MODE_GM) ? "GM" : "MT";
        else                                   badge = cur->cpu1_on ? "2C" : "1C";
        ui_pad_text(182, 1, 52, 15, badge, 2, 2, 1, th->fg, th->pad);
        pv->ui_mode = cur->ui_mode;
        pv->mode    = cur->mode;
        pv->cpu1_on = cur->cpu1_on;
        pv->route   = cur->route;
    }

    /* 2. the SysEx display window */
    if (theme_changed || engine_changed || cur->boot_scroll != pv->boot_scroll ||
        strncmp(cur->lcd, pv->lcd, LA_DISPLAY_LEN) != 0) {
        char trimmed[LA_DISPLAY_LEN + 1];
        ui_trim_lcd(trimmed, cur->lcd, LA_DISPLAY_LEN);
        char ver[48];
        snprintf(ver, sizeof ver, "CARDPUTER ADV %s", esp_app_get_description()->version);
        const char *shown = trimmed[0] ? trimmed
                          : (cur->boot_scroll ? ver
                          : (cur->mode == LA_MODE_GM ? "* GM/GS READY *" : "*  MT READY  *"));
        uint32_t sx = (ui_measure_text(shown, 2u) <= 218u) ? 2u : 1u;
        ui_pad_text(7, 20, 226, 19, shown, sx, 2u, 1u, th->fg, th->pad);
        memcpy(pv->lcd, cur->lcd, LA_DISPLAY_LEN + 1u);
        pv->boot_scroll = cur->boot_scroll;
    }

    uint32_t disp_prog = (cur->prog & 127u) + 1u;
    const char *patch_name = cur->no_part ? "NO PART" : cur->drums ? ui_kit_name(cur->mode, cur->prog) : cur->patch;
    int patch_changed = engine_changed || cur->kb_chan != pv->kb_chan || cur->prog != pv->prog ||
                        cur->bank != pv->bank || cur->drums != pv->drums || cur->no_part != pv->no_part ||
                        memcmp(cur->patch, pv->patch, sizeof cur->patch) != 0;
    int has_number = !cur->no_part && !(cur->drums && cur->mode != LA_MODE_GM);

    if (show_bars) {
        /* ---- PLAYING / boot logo: bar graph ---- */
        if (cur->boot_scroll) {
            for (uint32_t c = 0; c < 16u; c++) {
                int32_t lx = (int32_t)cur->boot_pos + (int32_t)c;
                uint16_t mask = (lx >= 0 && lx < (int32_t)UI_BOOT_LOGO_W)
                                ? (uint16_t)((uint16_t)ui_boot_logo[lx] << 2) : 0u;
                if (mask != g->bar_mask[c]) {
                    ui_draw_bar_mask(c, 16u, mask, th);
                    g->bar_mask[c] = mask;
                }
            }
        } else {
            uint32_t n_cols = (cur->mode == LA_MODE_GM) ? 16u : 9u;
            for (uint32_t c = 0; c < n_cols; c++) {
                uint8_t lv = cur->part_lvl[c];
                uint8_t lit = (lv >= 8u) ? (uint8_t)(((uint32_t)lv * UI_BAR_SEGS + 240u) / 255u) : 0u;
                if (lit > UI_BAR_SEGS) lit = UI_BAR_SEGS;
                uint8_t pk = g->bar_peak[c];
                if (lit >= pk) {
                    pk = lit;
                    g->bar_hold_ms[c] = now_ms + 360u;
                } else if (pk > 0u && (int32_t)(now_ms - g->bar_hold_ms[c]) >= 0) {
                    pk--;
                    g->bar_hold_ms[c] = now_ms + 70u;
                }
                g->bar_peak[c] = pk;
                uint16_t mask = (lit >= UI_BAR_SEGS) ? 0x3FFu : (uint16_t)((1u << lit) - 1u);
                if (pk > 0u && pk <= UI_BAR_SEGS) mask |= (uint16_t)(1u << (pk - 1u));
                if (mask != g->bar_mask[c]) {
                    ui_draw_bar_mask(c, n_cols, mask, th);
                    g->bar_mask[c] = mask;
                }
            }
        }

        /* bottom row: patch | partials/max | channel */
        if (zone_dirty || patch_changed) {
            char raw[24];
            uint32_t k = 0;
            if (has_number) { ui_u32_str(raw, disp_prog, 3u); raw[3] = ' '; k = 4u; }
            for (uint32_t i = 0; i < 18u && patch_name && patch_name[i]; i++) raw[k++] = patch_name[i];
            raw[k] = '\0';
            ui_fit_text(6, 103, 140, 15, raw, 0, th->fg, th->pad);
            char chs[8] = "CH00";
            ui_u32_str(chs + 2, cur->kb_chan + 1u, 2u);
            ui_pad_text(192, 103, 42, 15, chs, 1, 2, 1, th->fg, th->pad);
            pv->kb_chan = cur->kb_chan;
            pv->prog    = cur->prog;
            pv->bank    = cur->bank;
            pv->drums   = cur->drums;
            pv->no_part = cur->no_part;
            memcpy(pv->patch, cur->patch, sizeof pv->patch);
        }
        if (zone_dirty || cur->partials != pv->partials || cur->max_partials != pv->max_partials) {
            char vb[8];
            uint32_t p = cur->partials > 99u ? 99u : cur->partials;
            uint32_t mp = cur->max_partials ? cur->max_partials : 32u;
            uint32_t k = 0;
            ui_u32_str(vb, p, p >= 10u ? 2u : 1u);
            while (vb[k]) k++;
            vb[k++] = '/';
            ui_u32_str(vb + k, mp > 99u ? 99u : mp, 2u);
            ui_pad_text(150, 103, 38, 15, vb, 1, 2, 1, th->fg, th->pad);
            pv->partials     = cur->partials;
            pv->max_partials = cur->max_partials;
        }
    } else {
        /* ---- IDLE / browse: big cards ---- */
        if (zone_dirty || patch_changed) {
            char hdr[32];
            int n = snprintf(hdr, sizeof hdr, "CH %02u", (unsigned)(cur->kb_chan & 15u) + 1u);
            if (has_number) n += snprintf(hdr + n, sizeof hdr - (size_t)n, "   PATCH %03u", (unsigned)disp_prog);
            if (has_number && cur->bank) snprintf(hdr + n, sizeof hdr - (size_t)n, ":%u", (unsigned)cur->bank);
            ui_pad_text(7, 43, 226, 15, hdr, 2, 2, 1, th->fg, th->pad);
            const char *pn = patch_name ? patch_name : "---";
            uint32_t sx = (ui_measure_text(pn, 2u) <= 218u) ? 2u : 1u;
            ui_pad_text(7, 58, 226, 21, pn, sx, 3u, 1u, th->fg, th->pad);
            pv->kb_chan = cur->kb_chan;
            pv->prog    = cur->prog;
            pv->bank    = cur->bank;
            pv->drums   = cur->drums;
            pv->no_part = cur->no_part;
            memcpy(pv->patch, cur->patch, sizeof pv->patch);
        }
        if (zone_dirty || cur->low_latency != pv->low_latency) {
            ui_pad_text(6, 82, 112, 17, cur->low_latency ? "LOW 12ms" : "PLAY 64ms", 2, 2, 1, th->fg, th->pad);
            pv->low_latency = cur->low_latency;
        }
        if (zone_dirty || cur->rev_mode != pv->rev_mode ||
            cur->rev_time != pv->rev_time || cur->rev_level != pv->rev_level) {
            char rl[16];
            ui_fmt_reverb(rl, cur->rev_mode, cur->rev_time, cur->rev_level);
            uint32_t sx = (ui_measure_text(rl, 2u) <= 106u) ? 2u : 1u;
            ui_pad_text(122, 82, 112, 17, rl, sx, 2, 1, th->fg, th->pad);
            pv->rev_mode  = cur->rev_mode;
            pv->rev_time  = cur->rev_time;
            pv->rev_level = cur->rev_level;
        }
        if (zone_dirty || cur->vol_pct != pv->vol_pct) {
            char vl[12] = "VOL 100%";
            if (cur->vol_pct < 100u) {
                uint32_t k = 4u;
                if (cur->vol_pct >= 10u) { ui_u32_str(vl + 4, cur->vol_pct, 2u); k = 6u; }
                else                     { ui_u32_str(vl + 4, cur->vol_pct, 1u); k = 5u; }
                vl[k] = '%'; vl[k + 1u] = '\0';
            }
            ui_pad_text(6, 101, 112, 17, vl, 2, 2, 1, th->fg, th->pad);
            pv->vol_pct = cur->vol_pct;
        }
        if (zone_dirty || cur->kb_oct != pv->kb_oct) {
            char dl[8] = "OCT +0";
            dl[4] = (cur->kb_oct >= 0) ? '+' : '-';
            dl[5] = (char)('0' + (cur->kb_oct >= 0 ? cur->kb_oct : -cur->kb_oct));
            ui_pad_text(122, 101, 112, 17, dl, 2, 2, 1, th->fg, th->pad);
            pv->kb_oct = cur->kb_oct;
        }
    }
    pv->playing = cur->playing;

    /* footer: a toast, or the key legend */
    const char *toast = ((int32_t)(cur->toast_until_ms - now_ms) > 0 && cur->toast[0]) ? cur->toast : "";
    if (theme_changed || strncmp(toast, pv->toast, sizeof pv->toast - 1u) != 0 ||
        (!toast[0] && cur->battery != pv->battery)) {
        pv->battery = cur->battery;
        if (toast[0]) {
            ui_fit_text_b(2, 120, 236, 15, toast, 1, th->fg, th->pad, true);
        } else if (cur->battery < 0) {
            ui_fit_text(2, 120, 236, 15, ui_legend, 1, th->lbl, th->bg);
        } else {                                      /* ... and the battery on the right */
            char pct[8];
            snprintf(pct, sizeof pct, "%u%%", (unsigned)cur->battery);
            ui_pad_text(2, 120, 186, 15, ui_legend, 2, 2, 0, th->lbl, th->bg);
            ui_pad_text(188, 120, 50, 15, pct, 2, 2, 2, th->lbl, th->bg);
        }
        strncpy(pv->toast, toast, sizeof pv->toast - 1u);
        pv->toast[sizeof pv->toast - 1u] = '\0';
    }
}
