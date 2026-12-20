#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Log line to the SWD log and, as a text frame, to USB. */
void app_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* 0 = slot A, 1 = slot B: where this image is linked and runs. */
uint8_t app_slot(void);
/* The bootloader that started this image; 0 if it left no boot info. */
uint32_t app_bootloader_version(void);
/* From NMI_Handler: a double ECC error in flash (LaunchCore read_guard.h). */
void board_nmi(void);
