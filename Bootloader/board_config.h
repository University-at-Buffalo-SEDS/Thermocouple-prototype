#pragma once
/*
 * Thermocouple Prototype memory map (STM32U535CEU6). Literal values only:
 * build.py, the packaging tools, the UI's tests and CMake parse them.
 *
 * Internal flash, 512 KiB in two 256 KiB banks, 8 KiB pages, 16-byte writes:
 *   0x08000000  bootloader        32 KiB  bank 1, pages 0-3
 *   0x08008000  application A    224 KiB  bank 1, pages 4-31
 *   0x08040000  application B    224 KiB  bank 2, pages 0-27
 *   0x08078000  boot metadata 0    8 KiB  bank 2, page 28
 *   0x0807A000  boot metadata 1    8 KiB  bank 2, page 29
 *   0x0807C000  settings          16 KiB  bank 2, pages 30-31
 *
 * RAM (SRAM1 + SRAM2, 256 KiB contiguous). The first 12 KiB are at fixed
 * addresses and outside .data/.bss, so a debug probe finds them without
 * symbols and they survive a reset:
 *   0x20000000  LaunchCore boot info (128 bytes)
 *   0x20000100  crash record (256 bytes)
 *   0x20000200  hardware test report (256 bytes)
 *   0x20000400  SWD link: RTT control block and buffers (Common/Inc/swd_link.h)
 *   0x20003000  everything else
 */
#define LAUNCHCORE_STM32_FAMILY "STM32U5"
#define LAUNCHCORE_INTERNAL_FLASH_BASE 0x08000000u
#define LAUNCHCORE_INTERNAL_FLASH_SIZE 0x00080000u
#define LAUNCHCORE_INTERNAL_SRAM_BASE 0x20000000u
#define LAUNCHCORE_INTERNAL_SRAM_SIZE 0x00040000u
#define LAUNCHCORE_BOOTLOADER_SIZE 0x00008000u
#define LAUNCHCORE_FLASH_ERASE_SIZE 0x00002000u

#define BOARD_FLASH_WRITE_ALIGNMENT 16u
#define BOARD_IMAGE_HEADER_BYTES 0x00000400u
#define BOARD_SLOT_A_BASE 0x08008000u
#define BOARD_SLOT_A_SIZE 0x00038000u
#define BOARD_VECTOR_TABLE 0x08008400u
#define BOARD_SLOT_B_BASE 0x08040000u
#define BOARD_SLOT_B_SIZE 0x00038000u
#define BOARD_SLOT_B_VECTOR_TABLE 0x08040400u
#define BOARD_METADATA0_BASE 0x08078000u
#define BOARD_METADATA1_BASE 0x0807A000u
#define BOARD_PERSIST_BASE 0x0807C000u
#define BOARD_PERSIST_SIZE 0x00004000u

#define BOARD_RAM_BOOT_INFO 0x20000000u
#define BOARD_RAM_CRASH 0x20000100u
#define BOARD_RAM_HWTEST 0x20000200u
#define BOARD_RAM_SWD_LINK 0x20000400u
#define BOARD_RAM_FREE 0x20003000u
