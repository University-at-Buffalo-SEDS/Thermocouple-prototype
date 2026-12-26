#pragma once
/* LaunchCore settings, included first by launchcore/config.h in the bootloader
 * and in the application, so both agree. LAUNCHCORE_SIGNING and
 * LAUNCHCORE_BOOTLOADER_VERSION come from CMake. */
#define LAUNCHCORE_BOOT_INFO_ENABLE 1
#define LAUNCHCORE_BOOT_INFO_ADDR 0x20000000u

/* Two bootloader copies behind a first stage (LaunchCore 4,
 * docs/two_bootloader_copies.md; board_config.h has the map). The hand-off
 * lies behind the boot-info block; the bootloader runs from RAM
 * (linker_bootloader_ram.ld). cmake/launchcore_tc.cmake gives the first stage
 * the same numbers. FROZEN: the first stage is never updated. The application
 * must never set RCC_BDCR.LSIPREDIV (the trial watchdog would take 70 min
 * instead of 32 s), and the option bits SRAM_RST / SRAM2_RST stay at their
 * factory value, so the hand-off survives a reset. */
#define LAUNCHCORE_BOOTLOADER_COPIES 1
#define LAUNCHCORE_FIRST_STAGE_HANDOFF 0x20000080u
#define LAUNCHCORE_BOOTLOADER_RAM_BASE 0x20004000u
/* A flash word torn by a power loss is a double ECC error: an NMI, and the
 * read may even give the stored data (RM0456 7.3.2). FLASH_ECCR, its ECCD and
 * ECCC flags, and ICACHE_CR (the application turns the ICACHE on). In the
 * bootloader, LaunchCore 4.1's main.c guards every storage read and brings
 * its own NMI_Handler (a torn word reads as zeros: the other metadata page or
 * slot is used); in the application, Core/Src/stm32u5xx_it.c's NMI_Handler
 * calls launchcore_flash_ecc_nmi(). */
#define LAUNCHCORE_FLASH_ECCR 0x40022030u
#define LAUNCHCORE_FLASH_ECC_FLAGS 0xC0000000u
#define LAUNCHCORE_FLASH_ICACHE_CR 0x40030400u
/* FLASH_ECCR SYSF_ECC (bit 22, RM0456 7.9; FLASH_ECCR_SYSF_ECC_Msk in
 * stm32u535xx.h): the double error was in system flash, which a guarded read
 * never touches. Then it is not the read's damage: the guard resets instead
 * of taking the other copy. (LaunchCore's U5 auto-select has the same value;
 * this board sets FLASH_ECCR itself, so it must give this too.) */
#define LAUNCHCORE_FLASH_ECC_FOREIGN (1u << 22)

/* Thermal protection (LaunchCore docs/thermal.md, Bootloader/thermal_board.c,
 * Common/Inc/thermal_u5.h). The STM32U535CEU6 is the suffix 6 part: junction
 * temperature at most 105 C (DS14217 Rev 5, general operating conditions),
 * 20 C below the 125 C of the STM32H735 that LaunchCore's defaults are for, so
 * every threshold sits 20 C lower with the same margins. The ADC sensor is good
 * to a few degrees after the two-point factory calibration. */
#define LAUNCHCORE_THERMAL 1
#define LAUNCHCORE_THERMAL_HOT_DC 700      /* slow down from 70 C */
#define LAUNCHCORE_THERMAL_LIMIT_DC 800    /* at every reading from 80 C */
#define LAUNCHCORE_THERMAL_COOL_DC 650     /* speed up again at or below 65 C */
#define LAUNCHCORE_THERMAL_CRITICAL_DC 950 /* power down at 95 C */
#define LAUNCHCORE_THERMAL_RESTART_DC 850  /* after that, stay down while at or above 85 C */
/* The bootloader already runs on the slowest clock: it slows by pausing only. */
#define LAUNCHCORE_THERMAL_CLOCK_STEPS 1u
/* A test board: power down at the critical temperature, and the watchdog wakes
 * the chip every 4 s to check again (no option bytes are changed). */
#define LAUNCHCORE_THERMAL_POWER_DOWN 1
