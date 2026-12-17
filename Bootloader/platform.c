/* LaunchCore platform layer. The bootloader runs on the reset clock (MSI
 * 4 MHz), so it depends on neither the crystal nor the PLL. */
#include "board_config.h"
#include "launchcore/drivers/cortex_m_dwt.h"
#include "launchcore/platform.h"
#include "launchcore/storage.h"
#include "stm32u5xx_hal.h"

extern const launchcore_storage_driver_t launchcore_board_storage_driver;

void platform_early_init(void)
{
    platform_feed_watchdog();
    launchcore_dwt_init();
    launchcore_storage_set_driver(&launchcore_board_storage_driver);
}

void platform_clock_init(void) {}
void platform_external_ram_init(void) {}
void platform_external_flash_init(void) {}
void platform_deinit_before_jump(void) { platform_feed_watchdog(); }
bool platform_recovery_requested(void) { return false; }
void platform_recovery_idle(void) { platform_feed_watchdog(); }
uint32_t platform_get_reset_reason(void) { return RCC->CSR; }
void platform_feed_watchdog(void) { IWDG->KR = 0xAAAAu; }

void platform_system_reset(void)
{
    NVIC_SystemReset();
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
