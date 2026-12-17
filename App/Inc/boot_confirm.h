#pragma once
/*
 * When the running image confirms itself to LaunchCore (ends its trial).
 * Pure C, host tested (tests/test_boot_confirm.py).
 *
 * A freshly installed image boots as a trial. Until it confirms, the
 * bootloader counts its boots (three unconfirmed boots roll back) and updates
 * are refused, because the other slot holds the confirmed fallback. The image
 * confirms on the first of:
 *   requested  a host sent the confirm command.
 *   link up    a host sent a valid frame (USB or SWD) and is still there, and
 *              uptime >= BOOT_CONFIRM_LINK_MIN_MS, longer than the watchdog
 *              period (4 s), so start-up crashes and hangs reset the board
 *              before it can confirm.
 *   fallback   uptime >= BOOT_CONFIRM_FALLBACK_MS: healthy without a host.
 * A dead ADC does not block this: rolling back would not repair it.
 */
#include <stdbool.h>
#include <stdint.h>

#define BOOT_CONFIRM_FALLBACK_MS 10000u
#define BOOT_CONFIRM_LINK_MIN_MS 5000u
/* After a failed confirm (metadata write error), wait this long before retrying. */
#define BOOT_CONFIRM_RETRY_MS 1000u

typedef enum {
    BOOT_CONFIRM_WAIT = 0,
    BOOT_CONFIRM_REQUESTED = 1,
    BOOT_CONFIRM_LINK_UP = 2,
    BOOT_CONFIRM_FALLBACK = 3,
} boot_confirm_reason_t;

typedef struct {
    uint32_t uptime_ms;
    uint32_t host_frames; /* valid frames from a host since boot */
    bool host_connected;  /* USB port open or SWD host attached */
    bool requested;
} boot_confirm_inputs_t;

boot_confirm_reason_t boot_confirm_decide(const boot_confirm_inputs_t *in);
const char *boot_confirm_reason_name(boot_confirm_reason_t reason);
