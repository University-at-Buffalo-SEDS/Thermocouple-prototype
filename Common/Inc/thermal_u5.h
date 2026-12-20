#pragma once
/*
 * STM32U535 thermal pieces, shared by the bootloader (LaunchCore's
 * platform_thermal_* hooks) and the application (LaunchCore docs/thermal.md).
 *
 * Sensor: the ADC1 temperature sensor channel with the factory calibration
 * (DS14217 table 16: TS_CAL1 at 30 C, TS_CAL2 at 130 C, VREFINT_CAL, all 14-bit
 * raw values taken at VDDA = VREF+ = 3.0 V). VREF+ is tied to VDDA on this
 * board, so the real reference comes from the VREFINT reading. VREFBUF is never
 * touched.
 *
 * Power down: a marker in TAMP backup register 31 ("THOT"), the independent
 * watchdog at about 4 s, then Standby. The watchdog keeps running in Standby
 * while the IWDG_STDBY option bit is at its reset value (never changed here), so
 * the chip starts again every 4 s; the bootloader checks the temperature and
 * goes back to Standby while the chip is still hot.
 */
#include <stdbool.h>
#include <stdint.h>

#define THERMAL_U5_MARKER 0x54484F54u /* "THOT" */
#define THERMAL_U5_UNREADABLE INT16_MIN

/* Tenths of a degree C from 14-bit raw readings of VREFINT and the sensor and
 * the three factory values; THERMAL_U5_UNREADABLE for readings or calibration
 * values that cannot be right. Integer only: the bootloader has no float. */
int16_t thermal_u5_dc(uint32_t vref_raw, uint32_t ts_raw, uint16_t vrefint_cal, uint16_t ts_cal1,
                      uint16_t ts_cal2);
/* The factory values, read from system flash. */
void thermal_u5_calibration(uint16_t *vrefint_cal, uint16_t *ts_cal1, uint16_t *ts_cal2);

/* Read and clear the marker. */
bool thermal_u5_take_marker(void);
/* Set the marker, arm the watchdog at about 4 s and enter Standby. Does not
 * return. */
void thermal_u5_power_down(void) __attribute__((noreturn));
