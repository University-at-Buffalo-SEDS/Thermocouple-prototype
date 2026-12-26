#pragma once
/* Hardware test firmware on SEDS SparkCore (docs/hardware-tests.md): no
 * bootloader, no USB needed. The report goes over the SWD link (J5), read by
 * SparkCore's host tool through ./build.py hwtest. Clock and pin set-up come
 * from the CubeMX-generated code the application uses; Src/port.c fills in
 * SparkCore's port. The tests are listed in board.json, which also generates
 * their table; each is a test_<name>_run() in Src/test_*.c. */
#include "board.h"
#include "main.h"
#include "sparkcore/modules.h"
#include "sparkcore/sparkcore.h"

/* "1.234" from a value in thousandths (newlib-nano prints no floats). */
#define TC_M_FMT "%s%ld.%03ld"
#define TC_M(m) ((m) < 0 ? "-" : ""), (long)(((m) < 0 ? -(m) : (m)) / 1000), (long)(((m) < 0 ? -(m) : (m)) % 1000)

static inline bool tc_within(int32_t value, int32_t target, int32_t tolerance)
{
    return value >= target - tolerance && value <= target + tolerance;
}

/* Src/port.c: the part of SRAM1/2 this image does not use (above the heap,
 * below the stack). */
uintptr_t tc_free_ram(uint32_t *bytes);

/* Src/bench_port.c: the hooks of SparkCore's benchmarks (HASH, CRC, GPDMA,
 * ADC1, link framing, FMAC's interrupt line). */
extern const spk_bench_port_t g_tc_bench_port;
