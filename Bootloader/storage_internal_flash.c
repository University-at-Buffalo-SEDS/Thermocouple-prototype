/* LaunchCore storage driver for the STM32U535's internal flash, used by the
 * bootloader and the application. */
#include "board_config.h"
#include "launchcore/storage.h"
#include "stm32u5xx_hal.h"

#include <string.h>

static const launchcore_storage_layout_t s_layout = {
    .slot_a_base = BOARD_SLOT_A_BASE,
    .slot_a_size = BOARD_SLOT_A_SIZE,
    .slot_b_base = BOARD_SLOT_B_BASE,
    .slot_b_size = BOARD_SLOT_B_SIZE,
    .metadata0_base = BOARD_METADATA0_BASE,
    .metadata1_base = BOARD_METADATA1_BASE,
    .metadata_size = LAUNCHCORE_FLASH_ERASE_SIZE,
    .bootloader_base = LAUNCHCORE_INTERNAL_FLASH_BASE,
    .bootloader_size = LAUNCHCORE_BOOTLOADER_SIZE,
    .persistent_data_base = BOARD_PERSIST_BASE,
    .persistent_data_size = BOARD_PERSIST_SIZE,
    .persistent_data_erase_size = LAUNCHCORE_FLASH_ERASE_SIZE,
    .persistent_data_write_size = BOARD_FLASH_WRITE_ALIGNMENT,
    .slot_erase_size = LAUNCHCORE_FLASH_ERASE_SIZE,
    .slot_b_is_delta = false,
    .supports_xip = true,
};

static bool within(uint32_t addr, uint32_t len, uint32_t base, uint32_t size)
{
    return len <= size && addr >= base && addr - base <= size - len;
}

/* Everything but the bootloader. */
static bool writable(uint32_t addr, uint32_t len)
{
    return within(addr, len, BOARD_SLOT_A_BASE, BOARD_SLOT_A_SIZE) ||
           within(addr, len, BOARD_SLOT_B_BASE, BOARD_SLOT_B_SIZE) ||
           within(addr, len, BOARD_METADATA0_BASE, LAUNCHCORE_FLASH_ERASE_SIZE) ||
           within(addr, len, BOARD_METADATA1_BASE, LAUNCHCORE_FLASH_ERASE_SIZE) ||
           within(addr, len, BOARD_PERSIST_BASE, BOARD_PERSIST_SIZE);
}

/* Flash data reads go through ICACHE too: without this, good writes can read
 * back stale. */
static bool sync_reads(void)
{
    __DSB();
    const HAL_StatusTypeDef st = HAL_ICACHE_Invalidate();
    __DSB();
    __ISB();
    return st == HAL_OK;
}

static launchcore_storage_status_t init(void)
{
    return LAUNCHCORE_STORAGE_OK;
}

static launchcore_storage_status_t erase(uint32_t addr, uint32_t len)
{
    if (len == 0u || addr % FLASH_PAGE_SIZE != 0u || len % FLASH_PAGE_SIZE != 0u || !writable(addr, len))
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (HAL_FLASH_Unlock() != HAL_OK) return LAUNCHCORE_STORAGE_ERR_ERASE;
    launchcore_storage_status_t st = LAUNCHCORE_STORAGE_OK;
    const uint32_t bank_size = LAUNCHCORE_INTERNAL_FLASH_SIZE / 2u;
    for (uint32_t p = addr - LAUNCHCORE_INTERNAL_FLASH_BASE; len != 0u; p += FLASH_PAGE_SIZE, len -= FLASH_PAGE_SIZE) {
        FLASH_EraseInitTypeDef e = {
            .TypeErase = FLASH_TYPEERASE_PAGES,
            .Banks = p < bank_size ? FLASH_BANK_1 : FLASH_BANK_2,
            .Page = (p % bank_size) / FLASH_PAGE_SIZE,
            .NbPages = 1u,
        };
        uint32_t bad_page;
        if (HAL_FLASHEx_Erase(&e, &bad_page) != HAL_OK) {
            st = LAUNCHCORE_STORAGE_ERR_ERASE;
            break;
        }
    }
    (void)HAL_FLASH_Lock();
    if (!sync_reads() && st == LAUNCHCORE_STORAGE_OK) st = LAUNCHCORE_STORAGE_ERR_ERASE;
    return st;
}

static launchcore_storage_status_t write_data(uint32_t addr, const void *data, uint32_t len)
{
    if (data == NULL || len == 0u || addr % BOARD_FLASH_WRITE_ALIGNMENT != 0u || !writable(addr, len))
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    if (HAL_FLASH_Unlock() != HAL_OK) return LAUNCHCORE_STORAGE_ERR_WRITE;
    launchcore_storage_status_t st = LAUNCHCORE_STORAGE_OK;
    for (uint32_t o = 0; o < len; o += 16u) {
        uint32_t words[4] = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};
        memcpy(words, (const uint8_t *)data + o, len - o < 16u ? len - o : 16u);
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_QUADWORD, addr + o, (uint32_t)(uintptr_t)words) != HAL_OK) {
            st = LAUNCHCORE_STORAGE_ERR_WRITE;
            break;
        }
    }
    (void)HAL_FLASH_Lock();
    if (!sync_reads() && st == LAUNCHCORE_STORAGE_OK) st = LAUNCHCORE_STORAGE_ERR_VERIFY;
    if (st == LAUNCHCORE_STORAGE_OK && memcmp((const void *)(uintptr_t)addr, data, len) != 0)
        st = LAUNCHCORE_STORAGE_ERR_VERIFY;
    return st;
}

static launchcore_storage_status_t read_data(uint32_t addr, void *data, uint32_t len)
{
    if (data == NULL || !within(addr, len, LAUNCHCORE_INTERNAL_FLASH_BASE, LAUNCHCORE_INTERNAL_FLASH_SIZE))
        return LAUNCHCORE_STORAGE_ERR_RANGE;
    memcpy(data, (const void *)(uintptr_t)addr, len);
    return LAUNCHCORE_STORAGE_OK;
}

static bool executable(uint32_t addr)
{
    return (addr >= BOARD_VECTOR_TABLE && addr < BOARD_SLOT_A_BASE + BOARD_SLOT_A_SIZE) ||
           (addr >= BOARD_SLOT_B_VECTOR_TABLE && addr < BOARD_SLOT_B_BASE + BOARD_SLOT_B_SIZE);
}

static const launchcore_storage_layout_t *layout(void)
{
    return &s_layout;
}

const launchcore_storage_driver_t launchcore_board_storage_driver = {
    .init = init,
    .erase = erase,
    .write = write_data,
    .read = read_data,
    .enable_memory_mapped = init,
    .is_executable_addr = executable,
    .layout = layout,
};
