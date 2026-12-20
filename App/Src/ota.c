/* Application: writes a LaunchCore image linked for the inactive slot. The
 * bootloader checks it again (hash, and signature in signing builds), runs it
 * as a trial and rolls back unless it confirms (boot_confirm.h).
 * Bootloader: stages a LaunchCore bundle in the bootloader copy that does not
 * run. At the restart the running bootloader checks it the same way and has
 * the first stage start it once on trial; the application's confirmation
 * keeps it (LaunchCore docs/two_bootloader_copies.md).
 * Both: the application first, told to wait, then the bootloader; one restart. */
#include "ota.h"

#include "app.h"
#include "board_config.h"
#include "launchcore/bootloader_copies.h"
#include "launchcore/bundle.h"
#include "launchcore/first_stage.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/update.h"
#include "main.h"
#include "wire.h"

enum { OP_BEGIN = 1, OP_CHUNK = 2, OP_FINISH = 3, OP_ABORT = 4, OP_STATUS = 5 };
enum {
    ST_OK = 0, ST_BAD_MESSAGE = 1, ST_BAD_STATE = 2, ST_BAD_OFFSET = 3, ST_NO_SPACE = 4, ST_STORAGE = 5,
    ST_BAD_IMAGE = 6, ST_INTERNAL = 7, ST_WRONG_SLOT = 8, ST_NOT_NEWER = 9,
};
enum { KIND_APPLICATION = 0, KIND_BOOTLOADER = 1 };
#define STALL_MS 30000u

static bool s_open;    /* BEGIN accepted */
static bool s_bootloader; /* this transfer is one */
static bool s_writing; /* the target is erased and being written */
static bool s_waiting; /* an application is installed; a bootloader should follow */
static uint32_t s_total, s_expected, s_last_ms, s_reset_at_ms;
static launchcore_slot_id_t s_target;

static uint32_t slot_base(launchcore_slot_id_t s)
{
    return s == LAUNCHCORE_SLOT_B ? BOARD_SLOT_B_BASE : BOARD_SLOT_A_BASE;
}

/* Never the running slot, and none while this image is an unconfirmed trial
 * (the other slot is then its fallback). */
static launchcore_slot_id_t safe_target(void)
{
    launchcore_metadata_t md;
    if (launchcore_metadata_read_latest(&md) != LAUNCHCORE_METADATA_OK) return LAUNCHCORE_SLOT_NONE;
    const launchcore_slot_id_t t = launchcore_metadata_update_target(&md);
    const launchcore_slot_id_t running = app_slot() ? LAUNCHCORE_SLOT_B : LAUNCHCORE_SLOT_A;
    return t == running ? LAUNCHCORE_SLOT_NONE : t;
}

static void abort_transfer(void)
{
    if (s_writing) (void)(s_bootloader ? launchcore_bundle_update_abort() : launchcore_update_abort());
    s_open = s_writing = false;
    s_total = s_expected = 0u;
}

static uint8_t lc_status(launchcore_status_t st)
{
    switch (st) {
    case LAUNCHCORE_OK: return ST_OK;
    case LAUNCHCORE_ERR_NO_SPACE: return ST_NO_SPACE;
    case LAUNCHCORE_ERR_BAD_STATE: return ST_BAD_STATE;
    case LAUNCHCORE_ERR_BAD_IMAGE:
    case LAUNCHCORE_ERR_VERIFY: return ST_BAD_IMAGE;
    case LAUNCHCORE_ERR_FLASH:
    case LAUNCHCORE_ERR_METADATA: return ST_STORAGE;
    default: return ST_INTERNAL;
    }
}

static uint8_t begin(const uint8_t *p, size_t n)
{
    if (n != 6u || p[5] > KIND_BOOTLOADER) return ST_BAD_MESSAGE;
    abort_transfer();
    const uint32_t total = rd_u32(p + 1);
    s_bootloader = p[5] == KIND_BOOTLOADER;
    if (total < (s_bootloader ? sizeof(launchcore_bundle_header_t) : sizeof(launchcore_image_header_t)))
        return ST_BAD_MESSAGE;
    if (total > (s_bootloader ? LAUNCHCORE_COPY_IMAGE_OFFSET + LAUNCHCORE_COPY_IMAGE_MAX(BOARD_BOOTLOADER_COPY_SIZE)
                              : BOARD_SLOT_A_SIZE))
        return ST_NO_SPACE;
    /* A bootloader only on one that a first stage started and that is
     * confirmed itself: the other copy is otherwise the way back. */
    if (s_bootloader && !launchcore_bootloader_may_update()) return ST_BAD_STATE;
    /* A bootloader too only while this image is confirmed, not on trial. */
    s_target = safe_target();
    if (s_target == LAUNCHCORE_SLOT_NONE) return ST_BAD_STATE;
    s_open = true;
    s_total = total;
    if (s_bootloader) app_log("update: bootloader, %lu bytes", (unsigned long)total);
    else app_log("update: %lu bytes for slot %c", (unsigned long)total, s_target == LAUNCHCORE_SLOT_B ? 'B' : 'A');
    return ST_OK;
}

static uint8_t start_application(const uint8_t *data, uint32_t len)
{
    launchcore_image_header_t h;
    if (len < sizeof(h)) return ST_BAD_MESSAGE;
    memcpy(&h, data, sizeof(h));
    if (launchcore_image_validate_header(&h) != LAUNCHCORE_IMAGE_OK) return ST_BAD_IMAGE;
    if (h.slot_base_addr != slot_base(s_target)) return ST_WRONG_SLOT;
    const launchcore_update_info_t info = {
        .image_size = s_total, .version_major = h.version_major, .version_minor = h.version_minor,
        .version_patch = h.version_patch, .version_build = h.version_build,
    };
    return lc_status(launchcore_update_begin(&info));
}

static uint8_t start_bootloader(const uint8_t *data, uint32_t len)
{
    launchcore_bundle_header_t h;
    if (len < sizeof(h)) return ST_BAD_MESSAGE;
    memcpy(&h, data, sizeof(h));
    if (!launchcore_bundle_header_is_valid(&h, s_total) || h.bootloader_size == 0u || h.app_size != 0u)
        return ST_BAD_IMAGE;
    const uint32_t running = app_bootloader_version();
    if (running == 0u) return ST_BAD_STATE;
    if (h.bootloader_version <= running) return ST_NOT_NEWER; /* it would ignore it */
    return lc_status(launchcore_bundle_update_begin(s_total));
}

static uint8_t chunk(const uint8_t *p, size_t n)
{
    if (!s_open) return ST_BAD_STATE;
    if (n < 6u || n - 5u > OTA_MAX_CHUNK) return ST_BAD_MESSAGE;
    const uint32_t offset = rd_u32(p + 1), len = (uint32_t)(n - 5u);
    const uint8_t *data = p + 5;
    /* The reply to the previous chunk was lost: it is already written. */
    if (s_writing && offset + len == s_expected) return ST_OK;
    if (offset != s_expected || len > s_total - offset) return ST_BAD_OFFSET;
    if (len % BOARD_FLASH_WRITE_ALIGNMENT != 0u && offset + len != s_total) return ST_BAD_OFFSET;
    if (!s_writing) {
        const uint8_t st = s_bootloader ? start_bootloader(data, len) : start_application(data, len);
        if (st != ST_OK) return st;
        s_writing = true;
    }
    const launchcore_status_t st = s_bootloader ? launchcore_bundle_update_write(data, len) : launchcore_update_write(data, len);
    if (st != LAUNCHCORE_OK) return lc_status(st);
    s_expected += len;
    return ST_OK;
}

static void restart_soon(uint32_t now_ms)
{
    s_waiting = false;
    s_reset_at_ms = (now_ms + 500u) | 1u;
}

static uint8_t finish(bool more_follows, uint32_t now_ms)
{
    if (!s_writing) return ST_BAD_STATE;
    if (s_expected != s_total) return ST_BAD_OFFSET;
    const uint8_t st = lc_status(s_bootloader ? launchcore_bundle_update_finish() : launchcore_update_finish());
    if (st != ST_OK) {
        app_log("update: rejected (%u)", st);
        abort_transfer();
        return st;
    }
    s_open = s_writing = false;
    if (more_follows && !s_bootloader) {
        app_log("update: installed, waiting for the bootloader");
        s_waiting = true;
        return ST_OK;
    }
    app_log(s_bootloader ? "update: bootloader staged, rebooting" : "update: installed, rebooting");
    restart_soon(now_ms);
    return ST_OK;
}

static void abandon(uint32_t now_ms)
{
    abort_transfer();
    /* The application that came first is complete: start it. */
    if (s_waiting) restart_soon(now_ms);
}

void ota_request(const uint8_t *body, size_t len, uint32_t now_ms, uint8_t r[OTA_RESPONSE_SIZE])
{
    uint8_t st = ST_BAD_MESSAGE;
    const uint8_t op = len != 0u ? body[0] : 0u;
    s_last_ms = now_ms;
    switch (op) {
    case OP_BEGIN: st = begin(body, len); break;
    case OP_CHUNK: st = chunk(body, len); break;
    case OP_FINISH: st = len == 2u ? finish(body[1] != 0u, now_ms) : ST_BAD_MESSAGE; break;
    case OP_ABORT: abandon(now_ms); st = ST_OK; break;
    case OP_STATUS: st = ST_OK; break;
    default: break;
    }
    const launchcore_slot_id_t t = s_open ? s_target : safe_target();
    memset(r, 0, OTA_RESPONSE_SIZE);
    r[0] = op;
    r[1] = st;
    r[2] = app_slot();
    r[3] = t == LAUNCHCORE_SLOT_A ? 0u : t == LAUNCHCORE_SLOT_B ? 1u : 0xFFu;
    wr_u32(r + 4, s_expected);
    wr_u32(r + 8, OTA_MAX_CHUNK);
    wr_u32(r + 12, t == LAUNCHCORE_SLOT_NONE ? 0u : slot_base(t));
}

void ota_poll(uint32_t now_ms)
{
    if (s_reset_at_ms != 0u && (int32_t)(now_ms - s_reset_at_ms) >= 0) NVIC_SystemReset();
    if ((s_open || s_waiting) && now_ms - s_last_ms > STALL_MS) {
        app_log("update: no data for 30 s, dropped");
        abandon(now_ms);
    }
}

bool ota_busy(void)
{
    return s_open || s_waiting || s_reset_at_ms != 0u;
}

void ota_slot_versions(uint32_t out[2])
{
    launchcore_metadata_t md;
    const bool known = launchcore_metadata_read_latest(&md) == LAUNCHCORE_METADATA_OK;
    out[0] = known && launchcore_metadata_slot_bootable(&md, LAUNCHCORE_SLOT_A) ? md.slot_a_version : UINT32_MAX;
    out[1] = known && launchcore_metadata_slot_bootable(&md, LAUNCHCORE_SLOT_B) ? md.slot_b_version : UINT32_MAX;
}
