/* ADS122S14 and everything around it. Inputs (schematic sheet Thermocouple):
 *   AIN0/AIN1  R6 (cold-junction RTD)
 *   AIN2/AIN3  IN_N/IN_P at the screw terminal; IN_P: 1M to 3V3, 2M to GND;
 *              IN_N: 2M to GND
 *   AIN4+AIN5  TS_P, behind RN1 (100 ohm) from IN_P
 *   AIN6+AIN7  TS_N, behind RN1 (100 ohm) from IN_N */
#include "hwtest.h"

#define GND_INPUT 8u

static ads_t s_adc;
static bool s_ready;

static bool adc_ready(void)
{
    if (s_ready) return true;
    const ads_status_t st = ads_init(&s_adc, &g_board_ads_port);
    s_ready = hwt_check(st == ADS_OK, "ADS122S14 on SPI1: %s (ID 0x%02X)", ads_status_name(st), s_adc.device_id);
    if (!s_ready)
        hwt_info("check IC1 and PA5 SCLK, PA6 MISO, PA7 MOSI, PB0 CS; ID 0xFF or 0x00 means MISO never moves");
    return s_ready;
}

/* One conversion in microvolts. Off scale reads as full scale. */
static bool convert(const ads_setup_t *s, uint32_t settle_ms, int32_t *uv)
{
    ads_reading_t r = {0};
    ads_status_t st = ads_configure(&s_adc, s);
    if (st == ADS_OK) {
        hwt_delay(settle_ms);
        st = ads_start(&s_adc);
    }
    const uint32_t start = HAL_GetTick();
    while (st == ADS_OK && !r.ready && HAL_GetTick() - start < 400u) {
        hwt_delay(1u);
        st = ads_poll(&s_adc, &r);
    }
    if (st != ADS_OK || !r.ready) {
        s_ready = false;
        return hwt_check(false, "conversion: %s", st != ADS_OK ? ads_status_name(st) : "never finishes");
    }
    *uv = (int32_t)(ads_volts(r.raw, s->gain) * 1e6);
    return true;
}

/* Voltage of one input to ground, up to 2.5 V, with a current into `drive`
 * (-1: none) and input `low` (0: none) driven to ground. */
static bool probe(uint8_t ain, int drive, ads_idac_t idac, uint8_t low, int32_t *mv)
{
    const ads_setup_t s = {
        .ainp = ain, .ainn = GND_INPUT, .gain = ADS_GAIN_0P5, .rate = ADS_RATE_FAST,
        .idac = drive >= 0 ? idac : ADS_IDAC_OFF, .idac_ain = (uint8_t)(drive >= 0 ? drive : 0), .low_ain = low,
    };
    int32_t uv;
    if (!convert(&s, 60u, &uv)) return false;
    *mv = uv / 1000;
    return true;
}

void test_adc_run(void)
{
    if (!adc_ready()) return;
    hwt_info("device ID 0x%02X, revision 0x%02X", s_adc.device_id, s_adc.revision);

    /* Every bit of a register both ways, with CRC on each frame. */
    unsigned bad = 0u;
    for (unsigned i = 0; i < 512u; ++i) {
        uint8_t back = 0u;
        const uint8_t value = (uint8_t)(i ^ (i >> 1));
        if (ads_write_reg(&s_adc, ADS_MUX_CFG, value) != ADS_OK ||
            ads_read_reg(&s_adc, ADS_MUX_CFG, &back) != ADS_OK || back != value)
            bad++;
    }
    hwt_check(bad == 0u && s_adc.crc_errors == 0u, "SPI: 512 register write/read pairs, %u bad, %lu CRC errors", bad,
              (unsigned long)s_adc.crc_errors);

    int32_t uv, lowest = INT32_MAX, highest = INT32_MIN;
    const ads_setup_t shorted = {.monitor = ADS_MON_SHORT, .gain = ADS_GAIN_20, .rate = ADS_RATE_20SPS};
    for (unsigned i = 0; i < 8u; ++i) {
        if (!convert(&shorted, 0u, &uv)) return;
        if (uv < lowest) lowest = uv;
        if (uv > highest) highest = uv;
    }
    hwt_check(lowest > -60 && highest < 60, "inputs shorted inside: %ld to %ld uV (limit 60)", (long)lowest,
              (long)highest);
    hwt_check(highest - lowest < 10, "noise %ld uV peak to peak (limit 10)", (long)(highest - lowest));

    const ads_setup_t die = {.monitor = ADS_MON_TEMP, .gain = ADS_GAIN_4, .rate = ADS_RATE_20SPS};
    if (!convert(&die, 0u, &uv)) return;
    const int32_t mc = 25000 + (int32_t)((int64_t)(uv - 119500) * 1000 / 405);
    hwt_check(mc > 5000 && mc < 60000, "ADC die temperature " HWT_M_FMT " degC", HWT_M(mc));
}

void test_supply_run(void)
{
    if (!adc_ready()) return;
    int32_t uv;
    ads_setup_t s = {.monitor = ADS_MON_AVDD, .gain = ADS_GAIN_1, .rate = ADS_RATE_20SPS};
    if (!convert(&s, 0u, &uv)) return;
    const int32_t avdd = uv / 125; /* /8 monitor, uV to mV */
    hwt_check(hwt_within(avdd, 3300, 100), "3V3A at the ADC (U2): " HWT_M_FMT " V (3.2 to 3.4)", HWT_M(avdd));
    s.monitor = ADS_MON_DVDD;
    if (!convert(&s, 0u, &uv)) return;
    const int32_t dvdd = uv / 125;
    hwt_check(hwt_within(dvdd, avdd, 60), "ADC DVDD: " HWT_M_FMT " V (same rail)", HWT_M(dvdd));
    float volts, temp;
    if (!hwt_check(board_mcu_supply(&volts, &temp), "MCU ADC")) return;
    const int32_t vdd = (int32_t)(volts * 1000.0f);
    hwt_check(hwt_within(vdd, 3300, 100), "3V3 at the MCU (U3): " HWT_M_FMT " V (3.2 to 3.4)", HWT_M(vdd));
}

void test_input_run(void)
{
    if (!adc_ready()) return;
    int32_t p, n, v;
    if (!probe(3u, -1, ADS_IDAC_OFF, 0u, &p) || !probe(2u, -1, ADS_IDAC_OFF, 0u, &n)) return;
    if (p - n < 100) {
        hwt_info("a sensor is connected");
        hwt_check(hwt_within(p, 1650, 250), "bias with a sensor: " HWT_M_FMT " V (1.4 to 1.9)", HWT_M(p));
    } else {
        hwt_info("terminals open");
        hwt_check(hwt_within(p, 2200, 250), "IN_P bias, R1 and R2: " HWT_M_FMT " V (1.95 to 2.45)", HWT_M(p));
        hwt_check(hwt_within(n, 0, 60), "IN_N bias, R5: " HWT_M_FMT " V (0)", HWT_M(n));
    }

    /* 100 uA into one ADC pin and out of its neighbour on the same net. */
    if (!probe(5u, 5, ADS_IDAC_100U, 4u, &v)) return;
    hwt_check(v > -5 && v < 100, "ADC pins 5 and 6 both reach TS_P (%ld mV, limit 100)", (long)v);
    if (!probe(7u, 7, ADS_IDAC_100U, 6u, &v)) return;
    hwt_check(v > -5 && v < 100, "ADC pins 7 and 8 both reach TS_N (%ld mV, limit 100)", (long)v);

    /* TS_P pulled low must take IN_P along. */
    if (!probe(3u, -1, ADS_IDAC_OFF, 4u, &v)) return;
    hwt_check(v > -5 && v < 30, "RN1 connects IN_P to TS_P (%ld mV, limit 30)", (long)v);
    /* 10 uA into TS_N must lift IN_N against R5. */
    if (!probe(2u, 7, ADS_IDAC_10U, 0u, &v)) return;
    hwt_check(v > 1500, "RN1 connects IN_N to TS_N (" HWT_M_FMT " V, at least 1.5)", HWT_M(v));
}

void test_input_live(void)
{
    static uint32_t last;
    if (!s_ready || HAL_GetTick() - last < 1000u) return;
    last = HAL_GetTick();
    const ads_setup_t s = {.ainp = 3u, .ainn = 2u, .gain = ADS_GAIN_0P5, .rate = ADS_RATE_20SPS};
    int32_t uv;
    if (convert(&s, 0u, &uv)) hwt_printf("terminals: %ld uV\r\n", (long)uv);
}

void test_cj_run(void)
{
    if (!adc_ready()) return;
    int32_t p, n, uv;
    if (!probe(1u, 1, ADS_IDAC_100U, 0u, &p) || !probe(0u, 1, ADS_IDAC_100U, 0u, &n)) return;
    if (p > 2000) {
        /* As drawn: R6 ends at AIN0, which cannot sink the current. */
        hwt_check(p - n < 50, "R6 connects ADC pins 1 and 2 (" HWT_M_FMT " V and " HWT_M_FMT " V)", HWT_M(p), HWT_M(n));
        hwt_info("no return path for R6, as designed: the cold junction uses the ADC's own sensor");
        hwt_info("to use R6, wire its ADC pin 1 side to GND (docs/hardware-notes.md)");
        return;
    }
    hwt_info("R6 has a return path to GND (reworked)");
    const ads_setup_t s = {.ainp = 1u, .ainn = 0u, .gain = ADS_GAIN_10, .rate = ADS_RATE_20SPS,
                           .idac = ADS_IDAC_100U, .idac_ain = 1u};
    if (!convert(&s, 5u, &uv)) return;
    const int32_t mohm = uv * 10; /* 100 uA */
    hwt_check(mohm > 95000 && mohm < 130000, "R6: " HWT_M_FMT " ohm (95 to 130)", HWT_M(mohm));
}
