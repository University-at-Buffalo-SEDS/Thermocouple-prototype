#pragma once
/* Hardware-independent parts of the hardware test firmware (no HAL), unit
 * tested on the host by tests/test_hwtest.py. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- memory faults */
typedef struct {
    uint32_t errors;
    uint32_t bad_bits; /* OR of expected ^ got over every bad word */
    uint32_t first_addr, first_expected, first_got;
} hwt_fault_t;

/* Distinct for every word address (a bijection), so an address line that is
 * stuck, shorted or missing shows up as a mismatch. */
uint32_t hwt_pattern(uint32_t addr);
void hwt_fault_note(hwt_fault_t *f, uint32_t addr, uint32_t expected, uint32_t got);

/* ---- results */
typedef enum {
    HWT_NOT_RUN = 0,
    HWT_RUNNING,
    HWT_PASS,
    HWT_FAIL,
    HWT_SKIP,
    HWT_HUNG, /* the watchdog reset the board during this test; counts as failed */
} hwt_result_t;
const char *hwt_result_name(uint8_t result);
/* FAIL if anything failed or hung, else INCOMPLETE if anything was skipped
 * or not run, else PASS. */
const char *hwt_verdict(const uint8_t *results, size_t count);

static inline bool hwt_within(int32_t value, int32_t target, int32_t tolerance)
{
    return value >= target - tolerance && value <= target + tolerance;
}
