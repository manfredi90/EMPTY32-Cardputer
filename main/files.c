/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The microSD card (SPI, FAT) and the list of one folder: its subfolders, then its MIDI files, each sorted by name. */
#include "files.h"
#include "board.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static const char *TAG = "files";

#define MOUNT      "/sd"
#define MAX_ITEMS  192
#define POOL_BYTES 4096

static sdmmc_card_t *card;
static bool bus_ready;
static char *pool;                 /* the names, one after another, NUL-terminated (heap) */
static uint16_t *items;            /* offsets into pool; bit 15: a folder */
static unsigned count, used;
static char cwd[192];

bool files_mount(void)
{
    if (card) return true;
    if (!bus_ready) {
        const spi_bus_config_t bus = {
            .mosi_io_num = BOARD_SD_MOSI, .miso_io_num = BOARD_SD_MISO, .sclk_io_num = BOARD_SD_SCLK,
            .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = 4096,
        };
        if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return false;
        bus_ready = true;
    }
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    host.max_freq_khz = 20000;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = BOARD_SD_CS;
    slot.host_id = SPI2_HOST;
    const esp_vfs_fat_mount_config_t mc = { .format_if_mount_failed = false, .max_files = 2, .allocation_unit_size = 0 };
    if (esp_vfs_fat_sdspi_mount(MOUNT, &host, &slot, &mc, &card) != ESP_OK) {
        card = NULL;
        ESP_LOGW(TAG, "no SD card");
        return false;
    }
    if (!pool) {
        pool = heap_caps_malloc(POOL_BYTES, MALLOC_CAP_INTERNAL);
        items = heap_caps_malloc(MAX_ITEMS * sizeof *items, MALLOC_CAP_INTERNAL);
    }
    /* start in /MIDI if the card has one */
    struct stat st;
    strcpy(cwd, stat(MOUNT "/MIDI", &st) == 0 && S_ISDIR(st.st_mode) ? MOUNT "/MIDI" : MOUNT);
    return pool && items;
}

bool files_mounted(void) { return card != NULL; }

static bool is_midi(const char *n)
{
    const char *dot = strrchr(n, '.');
    return dot && (!strcasecmp(dot, ".mid") || !strcasecmp(dot, ".midi") || !strcasecmp(dot, ".smf") ||
                   !strcasecmp(dot, ".kar"));
}

static int cmp(const void *a, const void *b)
{
    uint16_t x = *(const uint16_t *)a, y = *(const uint16_t *)b;
    if ((x ^ y) & 0x8000) return (x & 0x8000) ? -1 : 1;           /* folders first */
    return strcasecmp(pool + (x & 0x7FFF), pool + (y & 0x7FFF));
}

static void add(const char *name, bool dir)
{
    size_t n = strlen(name) + 1;
    if (count >= MAX_ITEMS || used + n > POOL_BYTES || used > 0x7FFF) return;
    memcpy(pool + used, name, n);
    items[count++] = (uint16_t)(used | (dir ? 0x8000 : 0));
    used += n;
}

unsigned files_list(void)
{
    count = 0; used = 0;
    if (!card) return 0;
    if (strcmp(cwd, MOUNT)) add("..", true);
    DIR *d = opendir(cwd);
    if (!d) return count;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;                          /* hidden (and macOS ._ files) */
        if (e->d_type == DT_DIR) add(e->d_name, true);
        else if (is_midi(e->d_name)) add(e->d_name, false);
    }
    closedir(d);
    unsigned first = strcmp(cwd, MOUNT) ? 1 : 0;                   /* ".." stays on top */
    if (count > first) qsort(items + first, count - first, sizeof *items, cmp);
    return count;
}

unsigned files_count(void) { return count; }
const char *files_name(unsigned i) { return i < count ? pool + (items[i] & 0x7FFF) : ""; }
bool files_is_dir(unsigned i) { return i < count && (items[i] & 0x8000); }
const char *files_cwd(void) { return strlen(cwd) > strlen(MOUNT) ? cwd + strlen(MOUNT) : "/"; }

bool files_enter(unsigned i)
{
    if (!files_is_dir(i)) return false;
    const char *n = files_name(i);
    if (!strcmp(n, "..")) {
        char *s = strrchr(cwd, '/');
        if (s && s > cwd + strlen(MOUNT) - 1 && strcmp(cwd, MOUNT)) *s = 0;
        if (strlen(cwd) < strlen(MOUNT)) strcpy(cwd, MOUNT);
    } else {
        if (strlen(cwd) + 1 + strlen(n) + 1 > sizeof cwd) return false;
        strcat(cwd, "/");
        strcat(cwd, n);
    }
    files_list();
    return true;
}

bool files_path(unsigned i, char *out, size_t cap)
{
    if (i >= count || files_is_dir(i)) return false;
    return (size_t)snprintf(out, cap, "%s/%s", cwd, files_name(i)) < cap;
}

const char *files_cwd_full(void) { return cwd; }

void files_set_cwd(const char *full)
{
    if (strcmp(cwd, full) && strlen(full) < sizeof cwd) {
        strcpy(cwd, full);
        files_list();
    }
}
