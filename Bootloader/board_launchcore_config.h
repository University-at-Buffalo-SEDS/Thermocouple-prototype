#pragma once
/* LaunchCore settings, included first by launchcore/config.h in the bootloader
 * and in the application, so both agree. LAUNCHCORE_SIGNING and
 * LAUNCHCORE_BOOTLOADER_VERSION come from CMake. */
#define LAUNCHCORE_BOOT_INFO_ENABLE 1
#define LAUNCHCORE_BOOT_INFO_ADDR 0x20000000u
