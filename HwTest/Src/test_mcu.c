#include "hwtest.h"

#include "board_config.h"
#include "hash.h"

#include <string.h>

/* SparkCore's march (every bit written and read as 0 and 1) in 16 KiB
 * pieces, each short enough for the 4 s watchdog. */
static void ram_area(const char *name, uint32_t base, uint32_t size)
{
    spk_fault_t f = {0};
    spk_doing("%s: %lu KiB, march", name, (unsigned long)(size / 1024u));
    for (uint32_t at = 0; at < size; at += 16u * 1024u) {
        spk_mem_march(&f, base + at, size - at < 16u * 1024u ? size - at : 16u * 1024u);
        spk_alive();
    }
    spk_check_faults(&f, false, name);
}

void test_mcu_run(void)
{
    const uint32_t id = DBGMCU->IDCODE;
    spk_check((id & 0xFFFu) == 0x455u, "device ID 0x%03lX (STM32U535 is 0x455), revision 0x%04lX",
              (unsigned long)(id & 0xFFFu), (unsigned long)(id >> 16));
    const uint32_t kib = *(const volatile uint16_t *)FLASHSIZE_BASE;
    spk_check(kib == 512u, "flash size %lu KiB", (unsigned long)kib);
    spk_info("UID %08lX %08lX %08lX", (unsigned long)board_uid(2), (unsigned long)board_uid(1),
             (unsigned long)board_uid(0));
    spk_check(g_board.hse_ok, "8 MHz crystal Y2 %s", g_board.hse_ok ? "runs" : "does not start (internal clock used)");
    spk_check(g_board.clock_ok && SystemCoreClock == 48000000u, "system clock %lu Hz", (unsigned long)SystemCoreClock);
    spk_check(g_board.mx_errors == (g_board.hse_ok ? 0u : 2u), "peripheral set-up: %lu errors",
              (unsigned long)g_board.mx_errors);

    const uint32_t o = FLASH->OPTR;
    spk_check((o & FLASH_OPTR_DUALBANK) != 0u && (o & FLASH_OPTR_SWAP_BANK) == 0u,
              "option bytes: dual bank, not swapped (0x%08lX); the update slots need this", (unsigned long)o);
    spk_check((o & FLASH_OPTR_RDP) == 0xAAu, "flash readout protection is off");
    if ((o & FLASH_OPTR_nSWBOOT0) == 0u) spk_info("BOOT0 comes from an option bit: the J6 jumper has no effect");

    uint32_t free_bytes = 0u;
    const uint32_t start = (uint32_t)tc_free_ram(&free_bytes);
    ram_area("SRAM1/2", start, free_bytes);
    __HAL_RCC_SRAM4_CLK_ENABLE();
    ram_area("SRAM4", SRAM4_BASE, SRAM4_SIZE);

    spk_doing("SHA-256 unit, then the MCU's own supply and temperature");
    static const uint8_t abc[] = "abc";
    static const uint8_t want[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
    uint8_t digest[32] = {0};
    const bool hashed = HAL_HASHEx_SHA256_Start(&hhash, abc, 3u, digest, 100u) == HAL_OK;
    spk_check(hashed && memcmp(digest, want, 32u) == 0, "HASH unit: SHA-256 of \"abc\"");

    float volts, temp;
    if (spk_check(board_mcu_supply(&volts, &temp), "MCU ADC")) {
        const long mv = (long)(volts * 1000.0f), mc = (long)(temp * 1000.0f);
        spk_check(mv > 3135 && mv < 3465, "3V3 at the MCU: " TC_M_FMT " V (3.135 to 3.465)", TC_M(mv));
        spk_check(mc > 0 && mc < 70000, "MCU temperature " TC_M_FMT " degC", TC_M(mc));
    }
}

static uint32_t lptim_count(void)
{
    uint32_t a = LPTIM1->CNT, b;
    /* Asynchronous clock: valid when two reads agree. */
    while ((b = LPTIM1->CNT) != a) a = b;
    return a;
}

void test_lse_run(void)
{
    __HAL_RCC_PWR_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();
    spk_doing("waiting for the oscillator (up to 2 s)"); /* LSE_STARTUP_TIMEOUT in CMakeLists.txt */
    RCC_OscInitTypeDef osc = {.OscillatorType = RCC_OSCILLATORTYPE_LSE, .LSEState = RCC_LSE_BYPASS};
    osc.PLL.PLLState = RCC_PLL_NONE;
    if (!spk_check(HAL_RCC_OscConfig(&osc) == HAL_OK, "32.768 kHz clock from Y1 on PC14")) {
        spk_info("check Y1, its supply and the solder of MCU pin 3 (PC14)");
        return;
    }
    if (!g_board.hse_ok) {
        spk_skip("frequency: needs the 8 MHz crystal as reference");
        return;
    }
    MODIFY_REG(RCC->CCIPR3, RCC_CCIPR3_LPTIM1SEL, RCC_CCIPR3_LPTIM1SEL); /* 3: LSE */
    __HAL_RCC_LPTIM1_CLK_ENABLE();
    LPTIM1->CFGR = 0u;
    LPTIM1->CR = LPTIM_CR_ENABLE;
    LPTIM1->ARR = 0xFFFFu;
    LPTIM1->CR |= LPTIM_CR_CNTSTRT;
    spk_delay_ms(5u);
    spk_doing("timing half a second of Y1 with Y2");
    /* Edge to edge: half a second is 16384 ticks; resolution below 1 ppm. */
    uint32_t from = lptim_count(), t;
    while ((t = lptim_count()) == from) {}
    const uint32_t c0 = DWT->CYCCNT;
    from = t;
    while (((lptim_count() - from) & 0xFFFFu) < 16384u) board_watchdog_feed();
    const uint32_t cycles = DWT->CYCCNT - c0;
    LPTIM1->CR = 0u;
    __HAL_RCC_LPTIM1_CLK_DISABLE();
    const int32_t ppm = ((int32_t)cycles - 24000000) / 24;
    spk_check(ppm > -250 && ppm < 250, "Y1 against Y2: %ld ppm apart (limit 250)", (long)ppm);
}
