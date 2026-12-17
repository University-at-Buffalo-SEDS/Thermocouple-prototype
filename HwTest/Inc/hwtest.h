#pragma once
/* Hardware test firmware (docs/hardware-tests.md): no bootloader, no USB
 * needed. The report goes to the SWD log, read through J5. Clock and pin
 * set-up come from the CubeMX-generated code the application uses. */
#include "board.h"
#include "hwt_pure.h"
#include "main.h"

typedef struct {
    const char *name;
    const char *what;
    void (*run)(void);
    void (*live)(void); /* optional: polled for ever after all tests ran */
} hwt_test_t;

/* A test fails if any hwt_check() was false; it is skipped if it called
 * hwt_skip() and nothing failed. */
void hwt_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
bool hwt_check(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void hwt_info(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void hwt_skip(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void hwt_delay(uint32_t ms); /* feeds the watchdog */

/* "1.234" from a value in thousandths (newlib-nano prints no floats). */
#define HWT_M_FMT "%s%ld.%03ld"
#define HWT_M(m) ((m) < 0 ? "-" : ""), (long)(((m) < 0 ? -(m) : (m)) / 1000), (long)(((m) < 0 ? -(m) : (m)) % 1000)

void test_mcu_run(void);
void test_lse_run(void);
void test_adc_run(void);
void test_supply_run(void);
void test_input_run(void);
void test_input_live(void);
void test_cj_run(void);
void test_can_run(void);
void test_gpio_run(void);
void test_usb_run(void);
