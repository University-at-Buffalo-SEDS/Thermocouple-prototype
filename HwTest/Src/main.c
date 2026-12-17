/* Runner: report, watchdog, the list of compiled-in tests and the final loop.
 * Which tests exist in an image is chosen at build time (TC_HWTEST in
 * HwTest/CMakeLists.txt, ./build.py hwtest -h). */
#include "hwtest.h"

#include "board_config.h"
#include "swd_link.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const hwt_test_t s_tests[] = {
#if HWTEST_MCU
    {"mcu", "MCU, crystal, RAM, CRC/HASH, supply, option bytes", test_mcu_run, NULL},
#endif
#if HWTEST_LSE
    {"lse", "32.768 kHz oscillator against the 8 MHz crystal", test_lse_run, NULL},
#endif
#if HWTEST_ADC
    {"adc", "ADS122S14: SPI, registers, conversions", test_adc_run, NULL},
#endif
#if HWTEST_SUPPLY
    {"supply", "3V3 and 3V3A rails", test_supply_run, NULL},
#endif
#if HWTEST_INPUT
    {"input", "sensor terminals: bias, filter resistors, ADC pins", test_input_run, test_input_live},
#endif
#if HWTEST_CJ
    {"cj", "cold-junction RTD R6", test_cj_run, NULL},
#endif
#if HWTEST_CAN
    {"can", "CAN transceiver echo", test_can_run, NULL},
#endif
#if HWTEST_GPIO
    {"gpio", "J7 header: shorts", test_gpio_run, NULL},
#endif
#if HWTEST_USB
    {"usb", "USB-C enumeration by a computer", test_usb_run, NULL},
#endif
};
#define TEST_COUNT (sizeof(s_tests) / sizeof(s_tests[0]))
#define MAX_TESTS 16u
_Static_assert(TEST_COUNT >= 1u && TEST_COUNT <= MAX_TESTS, "select 1..16 tests");

/* At a fixed address and kept over a watchdog reset, so a test that hangs is
 * reported and the remaining tests still run. */
typedef struct {
    uint32_t magic, count, current, done;
    uint8_t results[MAX_TESTS];
} hwt_report_t;
#define REPORT_MAGIC (0x54435431u ^ (uint32_t)TEST_COUNT)
#define REPORT ((volatile hwt_report_t *)BOARD_RAM_HWTEST)

static bool s_failed, s_skipped;

static void write_text(const char *s, size_t n)
{
    /* Wait for an attached probe to make room, so nothing is lost. */
    for (size_t done = 0; done < n; done += 64u) {
        const size_t part = n - done < 64u ? n - done : 64u;
        swd_log_write(s + done, part);
        if (swd_link_attached()) HAL_Delay(2u);
    }
    board_watchdog_feed();
    swd_link_poll(HAL_GetTick());
}

static void vprint(const char *prefix, const char *fmt, va_list ap)
{
    char line[220];
    int n = snprintf(line, sizeof(line), "%s", prefix);
    n += vsnprintf(line + n, sizeof(line) - 2u - (size_t)n, fmt, ap);
    if (n > (int)sizeof(line) - 3) n = (int)sizeof(line) - 3;
    if (prefix[0] != '\0') {
        line[n++] = '\r';
        line[n++] = '\n';
    }
    write_text(line, (size_t)n);
}

void hwt_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprint("", fmt, ap);
    va_end(ap);
}

bool hwt_check(bool ok, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprint(ok ? "  ok    " : "  FAIL  ", fmt, ap);
    va_end(ap);
    if (!ok) s_failed = true;
    return ok;
}

void hwt_info(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprint("  --    ", fmt, ap);
    va_end(ap);
}

void hwt_skip(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprint("  skip  ", fmt, ap);
    va_end(ap);
    s_skipped = true;
}

void hwt_delay(uint32_t ms)
{
    const uint32_t start = HAL_GetTick();
    while (HAL_GetTick() - start < ms) board_watchdog_feed();
}

static const char *verdict(void)
{
    return hwt_verdict((const uint8_t *)REPORT->results, TEST_COUNT);
}

static void print_result(void)
{
    unsigned pass = 0, fail = 0, skip = 0;
    for (unsigned i = 0; i < TEST_COUNT; ++i) {
        const uint8_t r = REPORT->results[i];
        if (r == HWT_PASS) pass++;
        else if (r == HWT_SKIP) skip++;
        else fail++;
    }
    hwt_printf("HWTEST RESULT: %s (%u passed, %u failed, %u skipped)\r\n", verdict(), pass, fail, skip);
}

void fw_run(void)
{
    const bool resumed = (g_board.reset_flags & (RCC_CSR_IWDGRSTF | RCC_CSR_SFTRSTF)) != 0u &&
                         REPORT->magic == REPORT_MAGIC && REPORT->count == TEST_COUNT && REPORT->done == 0u &&
                         REPORT->current < TEST_COUNT;
    unsigned first = 0u;
    swd_link_init();
    board_watchdog_start();
    if (resumed) {
        first = REPORT->current + 1u;
        REPORT->results[first - 1u] = HWT_HUNG;
        hwt_printf("\r\nHWTEST RESUME: test '%s' hung or crashed and the board reset\r\n", s_tests[first - 1u].name);
        if (board_crash_valid())
            hwt_printf("  CPU fault: PC 0x%08lX, CFSR 0x%08lX, BFAR 0x%08lX\r\n", (unsigned long)board_crash()->pc,
                       (unsigned long)board_crash()->cfsr, (unsigned long)board_crash()->bfar);
    } else {
        board_crash_clear();
        memset((void *)REPORT, 0, sizeof(*REPORT));
        REPORT->magic = REPORT_MAGIC;
        REPORT->count = TEST_COUNT;
        hwt_printf("\r\n\r\nHWTEST START: Thermocouple Prototype hardware test, %u test(s):", (unsigned)TEST_COUNT);
        for (unsigned i = 0; i < TEST_COUNT; ++i) hwt_printf(" %s", s_tests[i].name);
        hwt_printf("\r\n");
    }

    for (unsigned i = first; i < TEST_COUNT; ++i) {
        REPORT->current = i;
        REPORT->results[i] = HWT_RUNNING;
        __DSB();
        s_failed = s_skipped = false;
        hwt_printf("\r\n[%s] %s\r\n", s_tests[i].name, s_tests[i].what);
        const uint32_t start = HAL_GetTick();
        s_tests[i].run();
        const uint8_t result = s_failed ? HWT_FAIL : s_skipped ? HWT_SKIP : HWT_PASS;
        REPORT->results[i] = result;
        hwt_printf("[%s] %s (%lu ms)\r\n", s_tests[i].name, hwt_result_name(result),
                   (unsigned long)(HAL_GetTick() - start));
    }
    REPORT->current = TEST_COUNT;
    REPORT->done = 1u;

    hwt_printf("\r\n");
    for (unsigned i = 0; i < TEST_COUNT; ++i)
        hwt_printf("  %-8s %s\r\n", s_tests[i].name, hwt_result_name(REPORT->results[i]));
    print_result();

    uint32_t last = HAL_GetTick();
    for (;;) {
        hwt_delay(20u);
        swd_link_poll(HAL_GetTick());
        for (unsigned i = 0; i < TEST_COUNT; ++i)
            if (s_tests[i].live != NULL && REPORT->results[i] != HWT_HUNG) s_tests[i].live();
        if (HAL_GetTick() - last >= 10000u) {
            last += 10000u;
            print_result();
        }
        const int key = swd_key_read();
        if (key == 'r' || key == 'R') NVIC_SystemReset(); /* done is set: starts over */
    }
}
