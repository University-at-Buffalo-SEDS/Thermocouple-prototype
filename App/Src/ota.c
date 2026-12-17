/* Writes a LaunchCore image linked for the inactive slot. The bootloader
 * checks it again (hash, and signature in signing builds), runs it as a trial
 * and rolls back unless it confirms (boot_confirm.h). */
#include "ota.h"

#include "app.h"
#include "board_config.h"
#include "launchcore/image.h"
#include "launchcore/metadata.h"
#include "launchcore/update.h"
#include "main.h"
#include "wire.h"

enum { OP_BEGIN = 1, OP_CHUNK = 2, OP_FINISH = 3, OP_ABORT = 4, OP_STATUS = 5 };
enum {
    ST_OK = 0, ST_BAD_MESSAGE = 1, ST_BAD_STATE = 2, ST_BAD_OFFSET = 3, ST_NO_SPACE = 4, ST_STORAGE = 5,
    ST_BAD_IMAGE = 6, ST_INTERNAL = 7, ST_WRONG_SLOT = 8,
};
#define STALL_MS 30000u

static bool s_open;    /* BEGIN accepted */
static bool s_writing; /* launchcore_update_begin() succeeded */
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
    if (s_writing) (void)launchcore_update_abort();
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
    if (n != 5u) return ST_BAD_MESSAGE;
    abort_transfer();
    const uint32_t total = rd_u32(p + 1);
    if (total < sizeof(launchcore_image_header_t)) return ST_BAD_MESSAGE;
    if (total > BOARD_SLOT_A_SIZE) return ST_NO_SPACE;
    s_target = safe_target();
    if (s_target == LAUNCHCORE_SLOT_NONE) return ST_BAD_STATE;
    s_open = true;
    s_total = total;
    app_log("update: %lu bytes for slot %c", (unsigned long)total, s_target == LAUNCHCORE_SLOT_B ? 'B' : 'A');
    return ST_OK;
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
        launchcore_image_header_t h;
        if (len < sizeof(h)) return ST_BAD_MESSAGE;
        memcpy(&h, data, sizeof(h));
        if (launchcore_image_validate_header(&h) != LAUNCHCORE_IMAGE_OK) return ST_BAD_IMAGE;
        if (h.slot_base_addr != slot_base(s_target)) return ST_WRONG_SLOT;
        launchcore_update_info_t info = {
            .image_size = s_total, .version_major = h.version_major, .version_minor = h.version_minor,
            .version_patch = h.version_patch, .version_build = h.version_build,
        };
        const launchcore_status_t st = launchcore_update_begin(&info);
        if (st != LAUNCHCORE_OK) return lc_status(st);
        s_writing = true;
    }
    const launchcore_status_t st = launchcore_update_write(data, len);
    if (st != LAUNCHCORE_OK) return lc_status(st);
    s_expected += len;
    return ST_OK;
}

static uint8_t finish(uint32_t now_ms)
{
    if (!s_writing) return ST_BAD_STATE;
    if (s_expected != s_total) return ST_BAD_OFFSET;
    const launchcore_status_t st = launchcore_update_finish();
    if (st != LAUNCHCORE_OK) {
        app_log("update: rejected (%d)", (int)st);
        abort_transfer();
        return lc_status(st);
    }
    app_log("update: installed, rebooting");
    s_open = s_writing = false;
    s_reset_at_ms = (now_ms + 500u) | 1u;
    return ST_OK;
}

void ota_request(const uint8_t *body, size_t len, uint32_t now_ms, uint8_t r[OTA_RESPONSE_SIZE])
{
    uint8_t st = ST_BAD_MESSAGE;
    const uint8_t op = len != 0u ? body[0] : 0u;
    s_last_ms = now_ms;
    switch (op) {
    case OP_BEGIN: st = begin(body, len); break;
    case OP_CHUNK: st = chunk(body, len); break;
    case OP_FINISH: st = len == 1u ? finish(now_ms) : ST_BAD_MESSAGE; break;
    case OP_ABORT: abort_transfer(); st = ST_OK; break;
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
    if (s_open && now_ms - s_last_ms > STALL_MS) {
        app_log("update: no data for 30 s, dropped");
        abort_transfer();
    }
}

bool ota_busy(void)
{
    return s_open || s_reset_at_ms != 0u;
}
