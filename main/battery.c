/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "battery.h"
#include "board.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"

static adc_oneshot_unit_handle_t adc;
static adc_cali_handle_t cali;
static int avg_mv, shown = -1;

void battery_init(void)
{
    const adc_oneshot_unit_init_cfg_t u = { .unit_id = ADC_UNIT_1 };
    if (adc_oneshot_new_unit(&u, &adc) != ESP_OK) { adc = NULL; return; }
    const adc_oneshot_chan_cfg_t c = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    adc_oneshot_config_channel(adc, BOARD_BAT_ADC_CH, &c);
    const adc_cali_curve_fitting_config_t cc = {
        .unit_id = ADC_UNIT_1, .chan = BOARD_BAT_ADC_CH, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_curve_fitting(&cc, &cali) != ESP_OK) cali = NULL;
}

/* The scale of M5Stack's own library (M5Unified), which M5 Launcher and most Cardputer firmware use too: the same
 * battery reads the same everywhere. Linear, 3.3 V: 0 %, 4.1 V: 100 %. */
static int charge(int mv)
{
    int p = (mv - 3300) * 100 / 800;
    return p < 0 ? 0 : p > 100 ? 100 : p;
}

int battery_percent(void)
{
    if (!adc || !cali) return -1;
    int sum = 0, got = 0;
    for (int i = 0; i < 8; ++i) {
        int raw, mv;
        if (adc_oneshot_read(adc, BOARD_BAT_ADC_CH, &raw) == ESP_OK && adc_cali_raw_to_voltage(cali, raw, &mv) == ESP_OK) {
            sum += mv;
            ++got;
        }
    }
    if (!got) return shown;
    int mv = 2 * sum / got;                             /* (the divider halves it) */
    avg_mv = avg_mv ? (avg_mv * 7 + mv) / 8 : mv;
    int p = charge(avg_mv);
    if (shown < 0 || p >= shown + 2 || p <= shown - 2)  /* (without flicker between two figures) */
        shown = p;
    return shown;
}
