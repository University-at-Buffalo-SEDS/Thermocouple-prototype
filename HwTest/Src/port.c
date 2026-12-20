/* SparkCore port of the Thermocouple Prototype (STM32U535CEU6, Cortex-M33).
 *
 * Core/Src/main.c sets up the clock (8 MHz crystal, PLL, 48 MHz) and every
 * peripheral, then calls fw_run(), which hands the board to spk_run(). The
 * report block sits at BOARD_RAM_HWTEST (0x20000200) and the SWD link at
 * BOARD_RAM_SWD_LINK (0x20000400, board.json swd_link_base), as in
 * Bootloader/board_config.h; both survive a reset.
 *
 * A test that stalls is caught by the 4 s IWDG (board_watchdog_start()), fed
 * while tests make progress. A CPU fault goes to the board's own handler,
 * which saves the crash record and resets; that counts as a stall too, and
 * the fault is printed before the run goes on with the next test. */
#include "hwtest.h"

#include "board_config.h"
#include "hash.h"
#include "sparkcore/swd_link.h"

#include <string.h>

_Static_assert(SPARKCORE_SWD_LINK_BASE == BOARD_RAM_SWD_LINK, "board.json swd_link_base");

extern uint32_t __spk_free_ram, _estack; /* hwtest.ld */

__attribute__((section(".spk_report"))) static volatile spk_report_t s_report;
_Static_assert(sizeof(spk_report_t) <= 512u, "hwtest.ld REPORT");

/* ------------------------------------------------------------------ text link */

static void write_text(const char *s, size_t n)
{
    /* Wait for an attached probe to make room, so nothing is lost; give up
     * after half a second (the host went away). */
    const uint32_t start = HAL_GetTick();
    for (size_t sent = 0; sent < n && HAL_GetTick() - start < 500u;) {
        sent += spk_swd_write((const uint8_t *)s + sent, n - sent, HAL_GetTick());
        board_watchdog_feed();
    }
}

static int read_key(void)
{
    uint8_t key = 0u;
    return spk_swd_read(&key) ? key : -1;
}

static void system_reset(void)
{
    spk_swd_close();
    HAL_Delay(50u);
    NVIC_SystemReset();
}

/* ------------------------------------------------------------------ time, watchdog */

static uint32_t millis(void)
{
    return HAL_GetTick();
}

static uint32_t cycles(void)
{
    return DWT->CYCCNT;
}

static uint32_t cpu_hz(void)
{
    return SystemCoreClock;
}

static void alive(uint32_t now_ms)
{
    (void)now_ms;
    board_watchdog_feed();
}

static bool reset_by_watchdog(void)
{
    return (g_board.reset_flags & RCC_CSR_IWDGRSTF) != 0u ||
           ((g_board.reset_flags & RCC_CSR_SFTRSTF) != 0u && board_crash_valid());
}

static void before_tests(bool resumed)
{
    if (resumed && board_crash_valid()) {
        const crash_record_t *c = board_crash();
        spk_info("CPU fault: PC 0x%08lX, LR 0x%08lX, CFSR 0x%08lX, BFAR 0x%08lX", (unsigned long)c->pc,
                 (unsigned long)c->lr, (unsigned long)c->cfsr, (unsigned long)c->bfar);
    }
    board_crash_clear();
    if (!g_board.hse_ok) spk_printf("WARNING: the 8 MHz crystal Y2 did not start; the internal clock is used\r\n");
}

/* The instruction cache: the only cache on this part. */
static void caches(bool on)
{
    if (on) {
        ICACHE->CR |= ICACHE_CR_EN;
    } else {
        ICACHE->CR &= ~ICACHE_CR_EN;
        while ((ICACHE->SR & ICACHE_SR_BUSYF) != 0u) {
        }
    }
}

/* ------------------------------------------------------------------ memory regions */

static bool sram_prepare(void);
static bool sram4_prepare(void)
{
    __HAL_RCC_SRAM4_CLK_ENABLE();
    return true;
}

/* SRAM1/2 (the free part, set by sram_prepare), SRAM4 and the test image's
 * own flash (read and run in place only). */
static spk_mem_region_t s_regions[] = {
    {"SRAM1/2", 0x20003000u, 0u, SPK_MEM_READ | SPK_MEM_WRITE | SPK_MEM_EXEC, NULL, sram_prepare, NULL, NULL},
    {"SRAM4", SRAM4_BASE, SRAM4_SIZE, SPK_MEM_READ | SPK_MEM_WRITE | SPK_MEM_EXEC, NULL, sram4_prepare, NULL, NULL},
    {"internal flash", 0x08000000u, 64u * 1024u, SPK_MEM_READ | SPK_MEM_EXEC, NULL, NULL, NULL, NULL},
};

uintptr_t tc_free_ram(uint32_t *bytes)
{
    const uint32_t base = ((uint32_t)(uintptr_t)&__spk_free_ram + 31u) & ~31u;
    const uint32_t top = (uint32_t)(uintptr_t)&_estack - 16u * 1024u; /* hwtest.ld _Min_Stack_Size */
    *bytes = top > base ? (top - base) & ~31u : 0u;
    return base;
}

static bool sram_prepare(void)
{
    uint32_t bytes = 0;
    const uintptr_t base = tc_free_ram(&bytes);
    if (bytes < 4096u) return false;
    s_regions[0].base = base;
    s_regions[0].size = bytes > 64u * 1024u ? 64u * 1024u : bytes;
    return true;
}

/* ------------------------------------------------------------------ benchmark hooks */

#if SPARKCORE_BENCH_IRQ
#include "sparkcore/bench.h"
/* FMAC is not used on this board. */
void FMAC_IRQHandler(void)
{
    spk_bench_irq_handler();
}
#endif

/* The HASH unit takes at most 64 KiB - 1 per call through the HAL. */
static bool sha256_hw(const uint8_t *data, size_t len, uint8_t digest[32])
{
    if (len > 0xFFFFu) return false;
    return HAL_HASHEx_SHA256_Start(&hhash, data, (uint32_t)len, digest, 100u) == HAL_OK;
}

static const spk_bench_port_t s_bench_port = {
    .sha256_hw = sha256_hw,
    .irq_number = (int)FMAC_IRQn,
    .irq_priority_bits = __NVIC_PRIO_BITS,
};

/* ------------------------------------------------------------------ start */

static const spk_port_ops_t s_ops = {
    .write = write_text,
    .read_key = read_key,
    .millis = millis,
    .cycles = cycles,
    .cpu_hz = cpu_hz,
    .alive = alive,
    .reset_by_watchdog = reset_by_watchdog,
    .link_init = spk_swd_init,
    .watchdog_start = board_watchdog_start,
    .before_tests = before_tests,
    .system_reset = system_reset,
    .caches = caches,
};

void fw_run(void)
{
    const spk_board_t board = {
        .name = SPARKCORE_BOARD_NAME,
        .firmware = SPARKCORE_FIRMWARE_ID,
        .tests = g_spk_tests,
        .test_count = g_spk_test_count,
        .benches = g_spk_benches,
        .bench_count = g_spk_bench_count,
        .regions = s_regions,
        .region_count = sizeof(s_regions) / sizeof(s_regions[0]),
        .ops = &s_ops,
        .bench_port = &s_bench_port,
        .report = &s_report,
    };
    spk_run(&board);
}
