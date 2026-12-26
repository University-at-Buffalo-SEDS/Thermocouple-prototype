/* LaunchCore platform layer. The bootloader runs on the reset clock (MSI
 * 4 MHz), so it depends on neither the crystal nor the PLL. It is one of two
 * copies that the first stage loads to RAM and starts there
 * (linker_bootloader_ram.ld). Thermal protection (thermal_board.c) runs from
 * platform_feed_watchdog(), which the storage driver and HAL_GetTick() call
 * through long erase and write work; that also feeds the watchdog the first
 * stage starts for a trial. */
#include "board_config.h"
#include "launchcore/bootloader_copies.h"
#include "launchcore/thermal.h"
#include "thermal_board.h"
#include "launchcore/drivers/cortex_m_dwt.h"
#include "launchcore/platform.h"
#include "launchcore/storage.h"
#include "stm32u5xx_hal.h"

extern const launchcore_storage_driver_t launchcore_board_storage_driver;
extern const uint32_t g_pfnVectors[];

_Static_assert(LAUNCHCORE_BOOTLOADER_RAM_BASE == BOARD_RAM_BOOTLOADER, "board_config.h and the LaunchCore config disagree");
_Static_assert(LAUNCHCORE_FIRST_STAGE_HANDOFF == BOARD_RAM_HANDOFF, "board_config.h and the LaunchCore config disagree");

/* No NMI_Handler here: LaunchCore 4.1's bootloader main.c has its own
 * (docs/flash_ecc.md there). A double ECC error in user flash during one of
 * its guarded storage reads is cleared and counted and the read comes back
 * zeroed; any other NMI resets instead of looping. The startup file's
 * NMI_Handler entry is weak, so that one is linked. */

void platform_early_init(void)
{
    /* SystemInit() pointed VTOR at 0x08000000, the first stage: our own
     * table, in RAM where the first stage put it. */
    SCB->VTOR = (uint32_t)(uintptr_t)g_pfnVectors;
    __DSB();
    __ISB();
    platform_feed_watchdog();
    launchcore_dwt_init();
    launchcore_storage_set_driver(&launchcore_board_storage_driver);
}

void platform_clock_init(void) {}
void platform_external_ram_init(void) {}
void platform_external_flash_init(void) {}
void platform_deinit_before_jump(void)
{
    platform_feed_watchdog();
#if LAUNCHCORE_THERMAL
    thermal_board_stop(); /* ADC1 as after reset, for the application's own setup */
#endif
}
bool platform_recovery_requested(void) { return false; }
void platform_recovery_idle(void) { platform_feed_watchdog(); }
uint32_t platform_get_reset_reason(void) { return RCC->CSR; }
void platform_feed_watchdog(void)
{
    IWDG->KR = 0xAAAAu;
#if LAUNCHCORE_THERMAL
    launchcore_thermal_boot_poll(); /* does nothing before the first reading or when re-entered */
#endif
}

void platform_system_reset(void)
{
    NVIC_SystemReset();
}

/* Nothing to rewrite: the new bootloader is in the other copy already, checked
 * (CRC-32, SHA-256, and the signature in signing builds). Start it once on
 * trial; the first stage comes back to this copy unless the application
 * confirms it. */
bool platform_flash_bootloader_image(uint32_t source_addr, uint32_t image_size)
{
    if (!launchcore_bootloader_copy_request_trial(source_addr, image_size)) return false;
    NVIC_SystemReset();
    return true;
}

static bool in_slot(uint32_t vector, uint32_t reset, uint32_t table, uint32_t base, uint32_t size)
{
    return vector == table && reset >= table && reset < base + size;
}

bool platform_validate_app_vector(uint32_t vector, uint32_t sp, uint32_t reset)
{
    return sp > BOARD_RAM_FREE && sp <= LAUNCHCORE_INTERNAL_SRAM_BASE + LAUNCHCORE_INTERNAL_SRAM_SIZE &&
           (sp & 7u) == 0u && (reset & 1u) != 0u &&
           (in_slot(vector, reset, BOARD_VECTOR_TABLE, BOARD_SLOT_A_BASE, BOARD_SLOT_A_SIZE) ||
            in_slot(vector, reset, BOARD_SLOT_B_VECTOR_TABLE, BOARD_SLOT_B_BASE, BOARD_SLOT_B_SIZE));
}

/* HAL flash, ICACHE and HASH timeouts are milliseconds: a real clock. Feeding
 * the watchdog here keeps long flash waits safe. */
uint32_t HAL_GetTick(void)
{
    platform_feed_watchdog();
    return launchcore_dwt_millis(SystemCoreClock);
}
