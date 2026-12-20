/* thermal_u5_dc(): the U535 sensor conversion the bootloader and application share. */
#include "thermal_u5.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

/* Typical factory values: VREFINT 1.212 V, sensor 752 mV at 30 C and
 * 2.5 mV/C, all 14 bit at 3.0 V. */
#define VREFINT_CAL 6619u
#define TS_CAL1 4107u
#define TS_CAL2 5472u

static int16_t at(double vdda, double sensor_mv)
{
    const uint32_t vref = (uint32_t)(1212.0 / (vdda * 1000.0) * 16383.0 + 0.5);
    const uint32_t ts = (uint32_t)(sensor_mv / (vdda * 1000.0) * 16383.0 + 0.5);
    return thermal_u5_dc(vref, ts, VREFINT_CAL, TS_CAL1, TS_CAL2);
}

static void near(int16_t got, int expect)
{
    if (abs(got - expect) > 3) {
        fprintf(stderr, "got %d, expected %d\n", got, expect);
        abort();
    }
}

int main(void)
{
    assert(thermal_u5_dc(VREFINT_CAL, TS_CAL1, VREFINT_CAL, TS_CAL1, TS_CAL2) == 300);
    assert(thermal_u5_dc(VREFINT_CAL, TS_CAL2, VREFINT_CAL, TS_CAL1, TS_CAL2) == 1300);
    /* The same temperatures at any supply: the reference comes from VREFINT. */
    for (double vdda = 1.8; vdda <= 3.6; vdda += 0.3) {
        near(at(vdda, 752.0), 300);
        near(at(vdda, 752.0 + 2.5 * 50.0), 800);
        near(at(vdda, 752.0 + 2.5 * 65.0), 950);
        near(at(vdda, 752.0 - 2.5 * 50.0), -200);
    }
    /* Readings or calibration that cannot be right. */
    assert(thermal_u5_dc(0u, TS_CAL1, VREFINT_CAL, TS_CAL1, TS_CAL2) == THERMAL_U5_UNREADABLE);
    assert(thermal_u5_dc(0x4000u, TS_CAL1, VREFINT_CAL, TS_CAL1, TS_CAL2) == THERMAL_U5_UNREADABLE);
    assert(thermal_u5_dc(VREFINT_CAL, 0x4000u, VREFINT_CAL, TS_CAL1, TS_CAL2) == THERMAL_U5_UNREADABLE);
    assert(thermal_u5_dc(VREFINT_CAL, TS_CAL1, 0u, TS_CAL1, TS_CAL2) == THERMAL_U5_UNREADABLE);
    assert(thermal_u5_dc(VREFINT_CAL, TS_CAL1, VREFINT_CAL, TS_CAL2, TS_CAL1) == THERMAL_U5_UNREADABLE);
    assert(thermal_u5_dc(VREFINT_CAL, TS_CAL1, VREFINT_CAL, 0xFFFFu, 0xFFFFu) == THERMAL_U5_UNREADABLE);
    assert(thermal_u5_dc(VREFINT_CAL / 2u, TS_CAL1, VREFINT_CAL, TS_CAL1, TS_CAL2) == THERMAL_U5_UNREADABLE); /* 6 V */
    assert(thermal_u5_dc(VREFINT_CAL * 2u, TS_CAL1, VREFINT_CAL, TS_CAL1, TS_CAL2) == THERMAL_U5_UNREADABLE); /* 1.5 V */
    assert(thermal_u5_dc(VREFINT_CAL, 16383u, VREFINT_CAL, TS_CAL1, TS_CAL2) == THERMAL_U5_UNREADABLE); /* 9xx C */
    puts("ok");
    return 0;
}
