#include "hwt_pure.h"

#include <string.h>

uint32_t hwt_pattern(uint32_t addr)
{
    uint32_t x = addr * 0x9E3779B1u; /* odd multiplier and xorshift: both invertible */
    x ^= x >> 15;
    return x * 0x85EBCA77u;
}

void hwt_fault_note(hwt_fault_t *f, uint32_t addr, uint32_t expected, uint32_t got)
{
    if (f->errors == 0u) {
        f->first_addr = addr;
        f->first_expected = expected;
        f->first_got = got;
    }
    if (f->errors != UINT32_MAX) f->errors++;
    f->bad_bits |= expected ^ got;
}

const char *hwt_result_name(uint8_t result)
{
    switch (result) {
    case HWT_PASS: return "PASS";
    case HWT_FAIL: return "FAIL";
    case HWT_SKIP: return "SKIP";
    case HWT_HUNG: return "FAIL (hung, watchdog reset)";
    case HWT_RUNNING: return "RUNNING";
    default: return "NOT RUN";
    }
}

const char *hwt_verdict(const uint8_t *results, size_t count)
{
    bool incomplete = count == 0u;
    for (size_t i = 0; i < count; ++i) {
        if (results[i] == HWT_FAIL || results[i] == HWT_HUNG) return "FAIL";
        if (results[i] != HWT_PASS) incomplete = true;
    }
    return incomplete ? "INCOMPLETE" : "PASS";
}
