/* SPDX-License-Identifier: GPL-2.0-or-later */
/* ES8311 + I2S at 32 kHz (the engine's own rate: no resampling) and EMPTY-32's engine.
 *
 * Threading, as on the FM-1: one task owns the engine (audio, core 1). MIDI arrives as bytes in a stream buffer that
 * only the audio task reads, before each 1 ms block. The engine's dual-core hook (la_set_worker) hands half of the
 * voices of each block to a worker task on core 0, which runs it while the audio task renders the other half. */
#include "synth.h"
#include "usbmidi.h"
#include "board.h"
#include "la.h"
#include "driver/i2s_std.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include <string.h>

static const char *TAG = "synth";

#define FRAMES_PER_WRITE 128u                 /* one I2S DMA buffer = 4 engine blocks (4 ms) */
#define DMA_BUFFERS 16u                       /* 64 ms: EMPTY-32's playback latency, room for note-on bursts */
#define BLOCK_US (LA_BLOCK * 1000000u / LA_SAMPLE_RATE)   /* 1000 us */

/* GM CPU budgets (cycles/sample for active voices, the engine's own estimate). The FM-1 uses 20000 / 7000 at 360 MHz;
 * these are scaled to 240 MHz and are the first thing to tune on hardware. */
#define GM_BUDGET_2C 13000u
#define GM_BUDGET_1C 4600u

static i2s_chan_handle_t tx;
static i2c_master_dev_handle_t codec;
static StreamBufferHandle_t midi_in;
static SemaphoreHandle_t midi_lock;           /* whole messages: several tasks write */
static volatile unsigned volume = 80;                 /* % of the codec DAC scale: 80 = 0 dB */
static volatile enum synth_mode mode_setting = SYNTH_AUTO, mode_request = SYNTH_AUTO;
static volatile bool mode_dirty, reset_request, restart_auto;
static volatile bool dual_request = true;
static bool dual_on = true;
static volatile uint32_t late_blocks;
static volatile uint32_t load_acc, load_n, load_peak, load_avg_shown, load_peak_shown;
static volatile uint32_t played_frames, underruns;      /* from the I2S interrupt */
static volatile bool low_latency;
static uint32_t written_frames;

/* ---- codec (the same as CardputerSF2) ---- */

static void codec_write(uint8_t reg, uint8_t value)
{
    uint8_t buf[2] = { reg, value };
    if (i2c_master_transmit(codec, buf, sizeof buf, 50) != ESP_OK)
        ESP_LOGW(TAG, "ES8311 write %02x failed", reg);
}

static void codec_init(i2c_master_bus_handle_t bus)
{
    const i2c_device_config_t dev = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = BOARD_ES8311_ADDR, .scl_speed_hz = 400000 };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &dev, &codec));
    static const uint8_t regs[][2] = {
        { 0x00, 0x80 }, { 0x01, 0xB5 }, { 0x02, 0x18 }, { 0x0D, 0x01 },
        { 0x12, 0x00 }, { 0x13, 0x10 }, { 0x32, 0xBF /* synth_start sets the volume */ }, { 0x37, 0x08 },
    };
    for (unsigned i = 0; i < sizeof regs / sizeof regs[0]; ++i)
        codec_write(regs[i][0], regs[i][1]);
}

/* The DMA tells how far it has played: the audio task renders ahead of it by the latency it is set to. */
static bool IRAM_ATTR on_sent(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
    played_frames += FRAMES_PER_WRITE;
    return false;
}
static bool IRAM_ATTR on_underrun(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
    ++underruns;                                       /* nothing new to send: the DMA plays silence */
    return false;
}

static void i2s_init(void)
{
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.dma_desc_num = DMA_BUFFERS;
    chan.dma_frame_num = FRAMES_PER_WRITE;
    chan.auto_clear = true;
    ESP_ERROR_CHECK(i2s_new_channel(&chan, &tx, NULL));
    const i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(LA_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = I2S_GPIO_UNUSED, .bclk = BOARD_I2S_BCLK, .ws = BOARD_I2S_WS, .dout = BOARD_I2S_DOUT, .din = I2S_GPIO_UNUSED },
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx, &std));
    const i2s_event_callbacks_t cb = { .on_sent = on_sent, .on_send_q_ovf = on_underrun };
    ESP_ERROR_CHECK(i2s_channel_register_event_callback(tx, &cb, NULL));
    ESP_ERROR_CHECK(i2s_channel_enable(tx));
}

/* ---- the second core ---- */

static TaskHandle_t worker_task, audio_task_handle;
static volatile la_worker_fn job_fn;
static volatile uint32_t job_arg;
static volatile uint32_t job_done;
static volatile uint32_t work_acc, wait_acc;             /* us this quarter second: the worker's jobs, the audio core's waits */
static volatile uint32_t work_shown, wait_shown;

/* The worker (core 0) sleeps until a job comes; the audio core, which has nothing else to do, spins on the
 * result instead of sleeping: no task switch nor cross-core wake-up on the way back, every 1 ms block. */
static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        int64_t t0 = esp_timer_get_time();
        job_fn(job_arg);
        work_acc += (uint32_t)(esp_timer_get_time() - t0);
        job_done = 1;
    }
}

static int dispatch(la_worker_fn fn, uint32_t arg, void *ctx)
{
    (void)ctx;
    job_fn = fn;
    job_arg = arg;
    job_done = 0;
    xTaskNotifyGive(worker_task);
    return 1;
}

static int wait_worker(void *ctx)
{
    (void)ctx;
    int64_t t0 = esp_timer_get_time();
    while (!job_done) { }
    wait_acc += (uint32_t)(esp_timer_get_time() - t0);
    return 0;
}

/* ---- the GM partial guard (after EMPTY-32's adapt_guard_step on the FM-1, by render time only) ---- */

#define CAP_MAX 56u
#define CAP_MIN 16u
static uint32_t cap = CAP_MAX, rus_ema, cool;

static void guard_step(uint32_t rus)
{
    if (la_get_mode() != LA_MODE_GM) {
        if (cap != CAP_MAX) { cap = CAP_MAX; la_set_gm_partial_limit(0); }
        rus_ema = 0; cool = 0;
        return;
    }
    uint32_t c = rus > 4000u ? 4000u : rus;
    rus_ema = rus_ema - (rus_ema >> 3) + c;
    uint32_t avg = rus_ema >> 3;
    if (cool) --cool;
    if (avg >= 900u && !cool) {                        /* running out of time: fewer partials, shed the quietest voice */
        uint32_t act = la_active_partials(), base = act < cap ? act : cap;
        uint32_t next = base >= CAP_MIN + 2u ? base - 2u : CAP_MIN;
        if (next < cap) { cap = next; la_set_gm_partial_limit(cap); }
        (void)la_gm_trim_voice();
        cool = 8;
    } else if (avg < 760u && cap < CAP_MAX && !cool) {
        cap = cap + 2u <= CAP_MAX ? cap + 2u : CAP_MAX;
        la_set_gm_partial_limit(cap >= CAP_MAX ? 0 : cap);
        cool = 32;
    }
}

/* ---- the audio task ---- */

static void engine_reset(void)
{
    la_midi_byte(0xF6);                                /* the parser: no SysEx, no running status, no half message */
    la_reset_all();                                    /* voices, sustain, effects, controllers, custom timbres, LCD */
    la_set_analog_output(1);
    cap = CAP_MAX; rus_ema = 0; cool = 0;              /* the GM partial guard starts over */
    la_set_gm_partial_limit(0);
}

static void apply_mode(void)
{
    uint8_t was = la_get_mode();
    switch (mode_request) {
    case SYNTH_MT32: la_set_mode_lock(0); la_set_mode(LA_MODE_MT32); la_set_mode_lock(1); break;
    case SYNTH_GM:   la_set_mode_lock(0); la_set_mode(LA_MODE_GM);   la_set_mode_lock(1); break;
    default:         la_set_mode_lock(0); la_set_mode(LA_MODE_GM);   break;     /* AUTO starts in GM/GS, as EMPTY-32 */
    }
    mode_setting = mode_request;
    if (la_get_mode() != was) engine_reset();          /* the other module, from its clean state (as the engine's own
                                                        * switch on MT-32 SysEx does) */
}

static void audio_task(void *arg)
{
    (void)arg;
    int16_t *pcm = heap_caps_malloc(FRAMES_PER_WRITE * 2 * sizeof(int16_t), MALLOC_CAP_INTERNAL);   /* static RAM is the engine's */
    uint8_t bytes[64];
    for (;;) {
        if (mode_dirty) { mode_dirty = false; apply_mode(); }
        if (reset_request) {                           /* EMPTY-32's HOME: full MIDI panic and reset */
            xSemaphoreTake(midi_lock, portMAX_DELAY);
            xStreamBufferReset(midi_in);               /* the MIDI not read yet: dropped */
            xSemaphoreGive(midi_lock);
            if (restart_auto) { restart_auto = false; apply_mode(); }
            engine_reset();
            reset_request = false;
        }
        if (dual_request != dual_on) {                 /* between blocks: no split is in flight */
            dual_on = dual_request;
            if (!dual_on) la_set_fx_pipeline(0);
            la_set_worker(dual_on ? dispatch : NULL, dual_on ? wait_worker : NULL, NULL);
            if (dual_on) la_set_fx_pipeline(1);          /* the effects of block n-1 run while core 0 renders block n */
            la_set_gm_cpu_budget(dual_on ? GM_BUDGET_2C : GM_BUDGET_1C);
        }
        /* Playback: up to 64 ms ahead (the DMA buffers; the write below blocks when they are full).
         * Low latency, for playing live: about 12 ms ahead. */
        if (low_latency)
            while ((int32_t)(written_frames - played_frames) > (int32_t)(3 * FRAMES_PER_WRITE))
                vTaskDelay(1);
        for (unsigned b = 0; b < FRAMES_PER_WRITE / LA_BLOCK; ++b) {
            size_t n;
            while ((n = xStreamBufferReceive(midi_in, bytes, sizeof bytes, 0)) > 0)
                for (size_t i = 0; i < n; ++i)
                    la_midi_byte(bytes[i]);
            int64_t t0 = esp_timer_get_time();
            la_render(pcm + b * LA_BLOCK * 2, LA_BLOCK);
            uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
            if (us > BLOCK_US) ++late_blocks;
            guard_step(us);
            load_acc += us; ++load_n;
            if (us > load_peak) load_peak = us;
            if (load_n >= 250) {                       /* a quarter second */
                load_avg_shown = load_acc / load_n;
                work_shown = work_acc / load_n;
                wait_shown = wait_acc / load_n;
                work_acc = 0; wait_acc = 0;
                load_acc = 0; load_n = 0;
            }
        }
        size_t written;
        i2s_channel_write(tx, pcm, FRAMES_PER_WRITE * 2 * sizeof(int16_t), &written, portMAX_DELAY);
        written_frames += FRAMES_PER_WRITE;
    }
}

void synth_start(i2c_master_bus_handle_t bus)
{
    midi_in = xStreamBufferCreate(4096, 1);
    midi_lock = xSemaphoreCreateMutex();
    i2s_init();
    codec_init(bus);
    synth_set_volume(volume);
    apply_mode();
    la_set_analog_output(1);
    /* core 0: the worker, above the UI; core 1: the audio task, the engine's owner */
    xTaskCreatePinnedToCore(worker, "la_worker", 4096, NULL, configMAX_PRIORITIES - 2, &worker_task, 0);
    la_set_worker(dispatch, wait_worker, NULL);        /* before the audio task: from its first block */
    la_set_fx_pipeline(1);                             /* as the FM-1 with two cores (1 ms more latency) */
    la_set_gm_cpu_budget(GM_BUDGET_2C);
    xTaskCreatePinnedToCore(audio_task, "audio", 6144, NULL, configMAX_PRIORITIES - 2, &audio_task_handle, 1);
}

static bool put(const uint8_t *msg, size_t len)
{
    bool ok = false;
    xSemaphoreTake(midi_lock, portMAX_DELAY);
    if (xStreamBufferSpacesAvailable(midi_in) >= len)
        ok = xStreamBufferSend(midi_in, msg, len, 0) == len;
    xSemaphoreGive(midi_lock);
    return ok;
}

static volatile enum synth_route route = SYNTH_ROUTE_INT;

bool synth_midi(uint8_t status, uint8_t d1, uint8_t d2)
{
    uint8_t m[3] = { status, d1, d2 };
    unsigned type = status & 0xF0u;
    size_t len = type == 0xC0u || type == 0xD0u ? 2 : 3;
    bool ok = put(m, len);
    if (ok && route != SYNTH_ROUTE_INT) usbmidi_send(m, len);         /* (once: after the engine took it) */
    return ok;
}

bool synth_sysex(const uint8_t *msg, size_t len) { return put(msg, len); }

bool synth_sysex_body(const uint8_t *body, size_t len)
{
    static const uint8_t f0 = 0xF0;
    bool ok = false;
    xSemaphoreTake(midi_lock, portMAX_DELAY);
    if (xStreamBufferSpacesAvailable(midi_in) >= len + 1)
        ok = xStreamBufferSend(midi_in, &f0, 1, 0) == 1 && xStreamBufferSend(midi_in, body, len, 0) == len;
    xSemaphoreGive(midi_lock);
    if (ok && route != SYNTH_ROUTE_INT) usbmidi_send_sysex_body(body, len);
    return ok;
}

void synth_panic(void)
{
    for (uint8_t ch = 0; ch < 16; ++ch) {
        synth_midi(0xB0 | ch, 64, 0);
        synth_midi(0xB0 | ch, 120, 0);      /* all sound off */
        synth_midi(0xB0 | ch, 123, 0);      /* all notes off */
    }
}

/* The module on the MIDI out: silence, then the GS reset and the MT-32's "all parameters reset" (each module
 * ignores the other's), and the time they take. */
static void external_reset(void)
{
    static const uint8_t gs[] = { 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41, 0xF7 };
    static const uint8_t mt[] = { 0x41, 0x10, 0x16, 0x12, 0x7F, 0x00, 0x00, 0x01, 0x00, 0xF7 };
    if (route == SYNTH_ROUTE_INT || !usbmidi_can_send()) return;
    for (uint8_t ch = 0; ch < 16; ++ch) {
        const uint8_t pedal[3] = { (uint8_t)(0xB0 | ch), 64, 0 }, off[3] = { (uint8_t)(0xB0 | ch), 123, 0 };
        usbmidi_send(pedal, 3);
        usbmidi_send(off, 3);
    }
    usbmidi_send_sysex_body(gs, sizeof gs);
    usbmidi_send_sysex_body(mt, sizeof mt);
    vTaskDelay(pdMS_TO_TICKS(250));
}

void synth_reset_all(void)
{
    external_reset();
    reset_request = true;
    while (reset_request) vTaskDelay(1);
}

void synth_reset_for_song(void)
{
    restart_auto = true;
    synth_reset_all();
}

void synth_set_dual_core(bool on) { dual_request = on; }
void synth_set_low_latency(bool on) { low_latency = on; }
bool synth_low_latency(void) { return low_latency; }
void synth_set_mode(enum synth_mode m) { mode_request = m; mode_dirty = true; }
enum synth_mode synth_mode_setting(void) { return mode_setting; }
bool synth_is_mt32(void) { return la_get_mode() == LA_MODE_MT32; }
/* The ES8311's DAC volume (reg 0x32: 0 = mute, 0xBF = 0 dB, 0.5 dB a step): 5 % is 2 dB, 80 % is 0 dB,
 * 100 % +8 dB (headroom for quiet MT-32 songs), 5 % -30 dB. In the codec, after the engine: no digital clipping
 * of ours, no work on the audio core. */
void synth_set_volume(unsigned percent)
{
    if (percent > 100) percent = 100;
    volume = percent;
    int reg = percent == 0 || route == SYNTH_ROUTE_EXT ? 0 : 0xBF + ((int)percent - 80) / 5 * 4;
    codec_write(0x32, (uint8_t)reg);
}
unsigned synth_volume(void) { return volume; }

/* EXT: the engine still plays everything (the display, the meters and AUTO follow the song) but the codec is muted. */
void synth_set_route(enum synth_route r)
{
    if (r != SYNTH_ROUTE_INT && route == SYNTH_ROUTE_INT) {
        route = r;
        for (uint8_t ch = 0; ch < 16; ++ch) {          /* the external module starts from a clean state */
            uint8_t m[3] = { (uint8_t)(0xB0 | ch), 121, 0 };
            usbmidi_send(m, 3);
        }
    }
    route = r;
    synth_set_volume(volume);
}
enum synth_route synth_route(void) { return route; }

void synth_stats(struct synth_stats *s)
{
    s->partials = la_active_partials();
    s->voices = la_active_voices();
    s->cpu_avg = load_avg_shown * 100u / BLOCK_US;
    s->cpu_peak = load_peak * 100u / BLOCK_US;
    load_peak = 0;
    s->partial_limit = la_get_gm_partial_limit();
    s->dual_core = dual_on;
    s->late_blocks = late_blocks;
    s->core0 = work_shown * 100u / BLOCK_US;
    s->wait = wait_shown * 100u / BLOCK_US;
    s->underruns = underruns;
}
