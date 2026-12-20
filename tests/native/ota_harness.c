/* App/Src/ota.c on the real LaunchCore sources and a simulated flash, with the
 * STM32U5's rules (erase by page, write 16 bytes once) and the board's two
 * bootloader copies. Commands on stdin:
 *   init            slot A runs and is confirmed; bootloader copy A runs, confirmed
 *   trial           the same, but slot B runs, not confirmed yet
 *   fresh           like init, but copy A has no CONFIRMED mark yet
 *   single          like init, but no first stage started the bootloader
 *   start <c> <t>   after a reset: the first stage started copy c (0 A, 1 B),
 *                   on trial if t is 1
 *   req <ms> <hex>  one request; prints the reply
 *   poll <ms>       prints 1 when the board restarts
 *   state           prints: bootloader pending, pending slot (255 none), busy
 *   result          prints: update kind, result, reason of the last update
 *   marks           prints the TRIED and CONFIRMED marks of copies A and B
 *   confirm         the application confirms itself; prints the status
 *   save|load <file>
 *   boot            what the bootloader does with the staged bundle; prints
 *                   whether main() may go on, or "reset <c>" when it asked
 *                   the first stage to try copy c and reset
 *   refuse          the same, when the signature is wrong
 * The storage driver aborts on any erase or write the real one refuses. */
#include "app.h"
#include "board_config.h"
#include "launchcore/boot_info.h"
#include "launchcore/bootloader_copies.h"
#include "launchcore/bundle.h"
#include "launchcore/first_stage.h"
#include "launchcore/metadata.h"
#include "launchcore/platform.h"
#include "launchcore/storage.h"
#include "launchcore/update.h"
#include "main.h"
#include "ota.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BASE LAUNCHCORE_INTERNAL_FLASH_BASE
#define COPY(c) ((c) == 0 ? BOARD_BOOTLOADER_COPY_A_BASE : BOARD_BOOTLOADER_COPY_B_BASE)
static uint8_t s_flash[LAUNCHCORE_INTERNAL_FLASH_SIZE];
static uint8_t s_slot;
static int s_copy;    /* the running bootloader copy, -1: no first stage */
static bool s_trial;  /* it is on its trial start */
static bool s_reset;
static bool s_refuse; /* the bootloader finds no valid signature */
static launchcore_storage_layout_t s_layout;
static jmp_buf s_bootloader_reset;
launchcore_first_stage_handoff_t tc_handoff; /* LAUNCHCORE_FIRST_STAGE_HANDOFF_HOST */

void app_log(const char *fmt, ...) { (void)fmt; }
uint8_t app_slot(void) { return s_slot; }
uint32_t app_bootloader_version(void) { return RUNNING_BOOTLOADER; }
launchcore_boot_info_status_t launchcore_boot_info_read(launchcore_boot_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->bootloader_version = RUNNING_BOOTLOADER;
    if (s_copy >= 0) out->boot_flags |= LAUNCHCORE_BOOT_INFO_FLAG_TWO_COPIES;
    if (s_copy == 1) out->boot_flags |= LAUNCHCORE_BOOT_INFO_FLAG_COPY_B;
    if (s_trial) out->boot_flags |= LAUNCHCORE_BOOT_INFO_FLAG_COPY_TRIAL;
    return LAUNCHCORE_BOOT_INFO_OK;
}
void NVIC_SystemReset(void) { s_reset = true; }
void platform_system_reset(void) { s_reset = true; }
void platform_feed_watchdog(void) {}
/* Bootloader/platform.c: the reset ends the bootloader's work right here. */
bool platform_flash_bootloader_image(uint32_t from, uint32_t size)
{
    if (!launchcore_bootloader_copy_request_trial(from, size)) return false;
    longjmp(s_bootloader_reset, 1);
}
bool launchcore_bootloader_authenticate(const uint8_t *h, uint32_t v, uint32_t n, const uint8_t *s, uint32_t sn);
bool launchcore_bootloader_authenticate(const uint8_t *h, uint32_t v, uint32_t n, const uint8_t *s, uint32_t sn)
{
    (void)h; (void)v; (void)n; (void)s; (void)sn;
    return !s_refuse;
}

static bool within(uint32_t a, uint32_t n, uint32_t base, uint32_t size)
{
    return n <= size && a >= base && a - base <= size - n;
}

/* Bootloader/storage_internal_flash.c's rule: the slot that does not run, the
 * staging copy, the boot records and settings; the running copy's CONFIRMED
 * mark only for writes. Never the first stage. */
static bool allowed(uint32_t a, uint32_t n, bool erase)
{
    const uint32_t other = s_slot ? BOARD_SLOT_A_BASE : BOARD_SLOT_B_BASE;
    return within(a, n, other, BOARD_SLOT_A_SIZE) ||
           (s_layout.bootloader_staging_size != 0u &&
            within(a, n, s_layout.bootloader_staging_base, s_layout.bootloader_staging_size)) ||
           (!erase && s_copy >= 0 &&
            within(a, n, COPY(s_copy) + LAUNCHCORE_COPY_CONFIRMED_AT(BOARD_BOOTLOADER_COPY_SIZE),
                   LAUNCHCORE_COPY_MARK_BYTES)) ||
           within(a, n, BOARD_METADATA0_BASE, BOARD_PERSIST_BASE + BOARD_PERSIST_SIZE - BOARD_METADATA0_BASE);
}

static launchcore_storage_status_t init(void) { return LAUNCHCORE_STORAGE_OK; }
static launchcore_storage_status_t erase(uint32_t a, uint32_t n)
{
    if (a % 0x2000u || n % 0x2000u || !allowed(a, n, true)) abort();
    memset(s_flash + (a - BASE), 0xFF, n);
    return LAUNCHCORE_STORAGE_OK;
}
static launchcore_storage_status_t write_data(uint32_t a, const void *d, uint32_t n)
{
    if (a % 16u || !allowed(a, n, false)) abort();
    for (uint32_t i = 0; i < n; ++i)
        if (s_flash[a - BASE + i] != 0xFFu) abort();
    memcpy(s_flash + (a - BASE), d, n);
    return LAUNCHCORE_STORAGE_OK;
}
static launchcore_storage_status_t read_data(uint32_t a, void *d, uint32_t n)
{
    if (a < BASE || a + n > BASE + sizeof(s_flash)) abort();
    memcpy(d, s_flash + (a - BASE), n);
    return LAUNCHCORE_STORAGE_OK;
}
static bool executable(uint32_t a) { (void)a; return true; }
static const launchcore_storage_layout_t *layout(void) { return &s_layout; }
static const launchcore_storage_driver_t s_driver = {init, erase, write_data, read_data, init, executable, layout};

/* After a reset: which copy runs, as the first stage leaves it. */
static void started(int copy, bool trial)
{
    s_copy = copy;
    s_trial = trial;
    memset(&tc_handoff, 0, sizeof(tc_handoff));
    if (copy >= 0) {
        tc_handoff = (launchcore_first_stage_handoff_t){LAUNCHCORE_FIRST_STAGE_STARTED, (uint32_t)copy,
                                                        ~(uint32_t)copy, trial ? 1u : 0u};
    }
    s_layout = (launchcore_storage_layout_t){
        .slot_a_base = BOARD_SLOT_A_BASE, .slot_a_size = BOARD_SLOT_A_SIZE,
        .slot_b_base = BOARD_SLOT_B_BASE, .slot_b_size = BOARD_SLOT_B_SIZE,
        .metadata0_base = BOARD_METADATA0_BASE, .metadata1_base = BOARD_METADATA1_BASE,
        .metadata_size = LAUNCHCORE_FLASH_ERASE_SIZE,
        .bootloader_base = BASE, .bootloader_size = LAUNCHCORE_BOOTLOADER_SIZE,
        .persistent_data_base = BOARD_PERSIST_BASE, .persistent_data_size = BOARD_PERSIST_SIZE,
        .persistent_data_erase_size = LAUNCHCORE_FLASH_ERASE_SIZE, .persistent_data_write_size = 16u,
        .slot_erase_size = LAUNCHCORE_FLASH_ERASE_SIZE, .supports_xip = true,
    };
    launchcore_bootloader_copies_layout(&s_layout, BOARD_BOOTLOADER_COPY_A_BASE, BOARD_BOOTLOADER_COPY_B_BASE,
                                        BOARD_BOOTLOADER_COPY_SIZE, copy);
}

static void mark(uint32_t copy_base, uint32_t at, uint32_t value)
{
    for (uint32_t i = 0; i < LAUNCHCORE_COPY_MARK_BYTES; i += 4u)
        memcpy(s_flash + (copy_base - BASE) + at + i, &value, 4u);
}

static bool marked(uint32_t copy_base, uint32_t at, uint32_t value)
{
    for (uint32_t i = 0; i < LAUNCHCORE_COPY_MARK_BYTES; i += 4u) {
        uint32_t word;
        memcpy(&word, s_flash + (copy_base - BASE) + at + i, 4u);
        if (word != value) return false;
    }
    return true;
}

static void start(bool slot_trial, bool copy_confirmed, int copy)
{
    launchcore_metadata_t md;
    memset(s_flash, 0xFF, sizeof(s_flash));
    if (copy_confirmed)
        mark(BOARD_BOOTLOADER_COPY_A_BASE, LAUNCHCORE_COPY_CONFIRMED_AT(BOARD_BOOTLOADER_COPY_SIZE),
             LAUNCHCORE_COPY_CONFIRMED);
    started(copy, false);
    launchcore_metadata_init_default(&md);
    md.active_slot = md.confirmed_slot = LAUNCHCORE_SLOT_A;
    launchcore_metadata_set_slot_state(&md, LAUNCHCORE_SLOT_A, LAUNCHCORE_SLOT_CONFIRMED);
    if (slot_trial) {
        md.pending_slot = LAUNCHCORE_SLOT_B;
        md.boot_attempts = 1u;
        launchcore_metadata_set_slot_state(&md, LAUNCHCORE_SLOT_B, LAUNCHCORE_SLOT_PENDING);
    }
    s_slot = slot_trial;
    if (launchcore_metadata_commit(&md) != LAUNCHCORE_METADATA_OK) abort();
}

static void file(const char *path, bool save)
{
    FILE *f = fopen(path, save ? "wb" : "rb");
    if (!f || (save ? fwrite(s_flash, sizeof(s_flash), 1, f) : fread(s_flash, sizeof(s_flash), 1, f)) != 1u) abort();
    fclose(f);
}

int main(void)
{
    static char line[4096], text[4000];
    unsigned ms, copy, trial;
    launchcore_storage_set_driver(&s_driver);
    started(0, false);
    while (fgets(line, sizeof(line), stdin)) {
        launchcore_metadata_t md;
        if (!strncmp(line, "init", 4)) start(false, true, 0);
        else if (!strncmp(line, "trial", 5)) start(true, true, 0);
        else if (!strncmp(line, "fresh", 5)) start(false, false, 0);
        else if (!strncmp(line, "single", 6)) start(false, true, -1);
        else if (sscanf(line, "start %u %u", &copy, &trial) == 2) started((int)copy, trial != 0u);
        else if (sscanf(line, "req %u %3999s", &ms, text) == 2) {
            uint8_t body[1024], reply[OTA_RESPONSE_SIZE];
            const size_t n = strlen(text) / 2u;
            for (size_t i = 0; i < n; ++i) { unsigned v; sscanf(text + 2u * i, "%2x", &v); body[i] = (uint8_t)v; }
            ota_request(body, n, ms, reply);
            for (size_t i = 0; i < sizeof(reply); ++i) printf("%02x", reply[i]);
            printf("\n");
        } else if (sscanf(line, "poll %u", &ms) == 1) {
            s_reset = false;
            ota_poll(ms);
            printf("%d\n", s_reset);
        } else if (!strncmp(line, "state", 5)) {
            if (launchcore_metadata_read_latest(&md) != LAUNCHCORE_METADATA_OK) abort();
            printf("%d %u %d\n", (md.flags & LAUNCHCORE_METADATA_FLAG_BOOTLOADER_UPDATE_PENDING) != 0u, md.pending_slot,
                   ota_busy());
        } else if (!strncmp(line, "result", 6)) {
            if (launchcore_metadata_read_latest(&md) != LAUNCHCORE_METADATA_OK) abort();
            printf("%u %u %u\n", md.update_kind, md.update_result, md.update_reason);
        } else if (!strncmp(line, "marks", 5)) {
            const uint32_t s = BOARD_BOOTLOADER_COPY_SIZE;
            for (int c = 0; c < 2; ++c)
                printf("%s%d %d", c ? " " : "", marked(COPY(c), LAUNCHCORE_COPY_TRIED_AT(s), LAUNCHCORE_COPY_TRIED),
                       marked(COPY(c), LAUNCHCORE_COPY_CONFIRMED_AT(s), LAUNCHCORE_COPY_CONFIRMED));
            printf("\n");
        } else if (!strncmp(line, "confirm", 7)) {
            printf("%d\n", (int)launchcore_confirm_boot());
        } else if (sscanf(line, "save %3999s", text) == 1) file(text, true);
        else if (sscanf(line, "load %3999s", text) == 1) file(text, false);
        else if (!strncmp(line, "boot", 4) || !strncmp(line, "refuse", 6)) {
            s_refuse = line[0] == 'r';
            if (launchcore_metadata_read_latest(&md) != LAUNCHCORE_METADATA_OK) abort();
            if (setjmp(s_bootloader_reset) == 0) {
                printf("%d\n", launchcore_process_staged_bundle(&md));
            } else {
                if (tc_handoff.magic != LAUNCHCORE_FIRST_STAGE_REQUEST || tc_handoff.copy_inverted != ~tc_handoff.copy)
                    abort();
                printf("reset %u\n", tc_handoff.copy);
            }
        }
    }
    return 0;
}
