#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Log line to the SWD log and, as a text frame, to USB. */
void app_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* 0 = slot A, 1 = slot B: where this image is linked and runs. */
uint8_t app_slot(void);
