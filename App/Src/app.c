/* Application: one superloop, no RTOS. The CPU never sleeps, so a debug probe
 * can read the SWD link at any time. */
#include "app.h"

#include "board.h"
#include "board_config.h"
#include "boot_confirm.h"
#include "launchcore/boot_info.h"
#include "launchcore/read_guard.h"
#include "launchcore/update.h"
#include "link_framing.h"
#include "main.h"
#include "measure.h"
#include "ota.h"
#include "protocol.h"
#include "settings.h"
#include "launchcore/thermal.h"
#include "thermal_u5.h"
#include "swd_link.h"
#include "usb_cdc.h"
#include "wire.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

typedef enum { LINK_USB = 0, LINK_SWD = 1, LINK_COUNT = 2 } link_t;

extern const uint32_t g_pfnVectors[];
static measure_t s_measure;
static tc_config_t s_cfg;
static link_deframer_t s_deframer[LINK_COUNT];
static launchcore_boot_info_t s_boot;
static bool s_boot_valid, s_usb_started, s_confirmed, s_confirm_requested, s_critical;
static uint32_t s_host_frames, s_confirm_retry_ms, s_reset_at_ms;
static float s_vdd = NAN, s_mcu_temp = NAN;
static uint8_t s_seq;

/* NMI (Core/Src/stm32u5xx_it.c): a double ECC error in flash, which a power
 * loss can leave in a bootloader copy's mark. Cleared and counted, so the
 * guarded read that met it sees it; nothing else here raises an NMI. */
void board_nmi(void)
{
    launchcore_flash_ecc_nmi();
}

uint8_t app_slot(void)
{
    return (uint32_t)(uintptr_t)g_pfnVectors >= BOARD_SLOT_B_BASE ? 1u : 0u;
}

uint32_t app_bootloader_version(void)
{
    return s_boot_valid ? s_boot.bootloader_version : 0u;
}

void app_log(const char *fmt, ...)
{
    char line[LINK_HEADER_SIZE + 160];
    char *text = line + LINK_HEADER_SIZE;
    const uint32_t ms = HAL_GetTick();
    int n = snprintf(text, 156u, "[%lu.%03lu] ", (unsigned long)(ms / 1000u), (unsigned long)(ms % 1000u));
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(text + n, 156u - (size_t)n, fmt, ap);
    va_end(ap);
    if (n > 155) n = 155;
    text[n++] = '\r';
    text[n++] = '\n';
    swd_log_write(text, (size_t)n);
    link_header((uint8_t *)line, LINK_FRAME_TEXT, (uint16_t)n);
    (void)usb_cdc_write((const uint8_t *)line, LINK_HEADER_SIZE + (size_t)n);
}

/* ------------------------------------------------------------------ sending */

static void send_on(link_t link, uint8_t type, uint8_t seq, const uint8_t *body, size_t len)
{
    uint8_t frame[256];
    if (len + 10u > sizeof(frame)) return;
    const size_t n = proto_frame(frame, type, seq, body, len);
    if (link == LINK_USB) (void)usb_cdc_write(frame, n);
    else (void)swd_link_write(frame, n);
}

static void broadcast(uint8_t type, const uint8_t *body, size_t len)
{
    ++s_seq;
    for (unsigned i = 0; i < LINK_COUNT; ++i) send_on((link_t)i, type, s_seq, body, len);
}

/* The bootloader's thermal flags (boot-info 1.1), 0 if it reported none. */
static uint8_t boot_thermal_flags(void)
{
    if (!s_boot_valid || !launchcore_boot_info_has_field(&s_boot, LAUNCHCORE_BOOT_INFO_SIZE_V1_1)) return 0u;
    return (s_boot.thermal_flags & LAUNCHCORE_THERMAL_FLAG_ACTIVE) != 0u ? s_boot.thermal_flags : 0u;
}

static void status_body(uint8_t out[PROTO_STATUS_SIZE])
{
    uint32_t flags = 0u;
    if (g_board.hse_ok) flags |= STATUS_HSE_OK;
    if (g_board.clock_ok) flags |= STATUS_CLOCK_OK;
    if (s_boot_valid) flags |= STATUS_BOOT_INFO;
    if (usb_cdc_configured()) flags |= STATUS_USB_CONFIGURED;
    if (usb_cdc_open()) flags |= STATUS_USB_OPEN;
    if (swd_link_attached()) flags |= STATUS_SWD_ATTACHED;
    if (board_crash_valid()) flags |= STATUS_CRASH;
    if (board_watchdog_running()) flags |= STATUS_WATCHDOG;
    if (settings_stored()) flags |= STATUS_CONFIG_STORED;
    if (settings_storage_ok()) flags |= STATUS_STORAGE_OK;
    if (s_usb_started) flags |= STATUS_USB_STARTED;
    if (s_confirmed) flags |= STATUS_CONFIRMED;
    if (LAUNCHCORE_SIGNING) flags |= STATUS_SIGNING;
    if (s_mcu_temp >= LAUNCHCORE_THERMAL_HOT_DC / 10.0f) flags |= STATUS_HOT;
    const uint8_t boot_thermal = boot_thermal_flags();
    if ((boot_thermal & LAUNCHCORE_THERMAL_FLAG_AFTER_SHUTDOWN) != 0u) flags |= STATUS_AFTER_THERMAL_SHUTDOWN;
    if ((boot_thermal & LAUNCHCORE_THERMAL_FLAG_SLOWED) != 0u) flags |= STATUS_BOOT_SLOWED;
    if (s_critical) flags |= STATUS_CRITICAL;
    if (s_boot_valid && (s_boot.boot_flags & LAUNCHCORE_BOOT_INFO_FLAG_TWO_COPIES) != 0u) {
        flags |= STATUS_TWO_COPIES;
        if ((s_boot.boot_flags & LAUNCHCORE_BOOT_INFO_FLAG_COPY_B) != 0u) flags |= STATUS_COPY_B;
        if ((s_boot.boot_flags & LAUNCHCORE_BOOT_INFO_FLAG_COPY_TRIAL) != 0u) flags |= STATUS_COPY_TRIAL;
    }
    uint32_t versions[2];
    ota_slot_versions(versions);
    const proto_status_t s = {
        .uptime_ms = HAL_GetTick(),
        .app_version = TC_APP_VERSION,
        .bootloader_version = app_bootloader_version(),
        /* The bootloader saw the flags first, but does not clear them. */
        .reset_flags = g_board.reset_flags,
        .flags = flags,
        .sysclk_hz = SystemCoreClock,
        .slot = app_slot(),
        .boot_attempts = s_boot_valid ? s_boot.boot_attempts : 0u,
        .adc_id = s_measure.adc.device_id,
        .adc_revision = s_measure.adc.revision,
        .adc_error = (uint8_t)s_measure.last_error,
        .mx_errors = (uint8_t)(g_board.mx_errors > 255u ? 255u : g_board.mx_errors),
        .mcu_temp_c = s_mcu_temp,
        .vdd = s_vdd,
        .adc_frames = s_measure.adc.frames,
        .adc_crc_errors = s_measure.adc.crc_errors,
        .adc_inits = s_measure.adc.resets,
        .samples = s_measure.sample.seq,
        .uid = {board_uid(0), board_uid(1), board_uid(2)},
        .slot_version = {versions[0], versions[1]},
    };
    proto_encode_status(&s, out);
}

/* ------------------------------------------------------------------ requests */

static void send_config(link_t link, uint8_t seq)
{
    uint8_t body[TC_CONFIG_WIRE_SIZE];
    tc_config_encode(&s_cfg, body);
    send_on(link, MSG_CONFIG, seq, body, sizeof(body));
}

static void handle_get(link_t link, uint8_t seq, uint8_t what)
{
    uint8_t body[PROTO_STATUS_SIZE];
    switch (what) {
    case MSG_STATUS:
        status_body(body);
        send_on(link, MSG_STATUS, seq, body, PROTO_STATUS_SIZE);
        break;
    case MSG_SAMPLE:
        proto_encode_sample(&s_measure.sample, body);
        send_on(link, MSG_SAMPLE, seq, body, PROTO_SAMPLE_SIZE);
        break;
    case MSG_CONFIG:
        send_config(link, seq);
        break;
    case MSG_REGS:
        for (uint8_t i = 0; i < ADS_REG_COUNT; ++i)
            if (ads_read_reg(&s_measure.adc, i, &body[i]) != ADS_OK) body[i] = 0xFFu;
        send_on(link, MSG_REGS, seq, body, ADS_REG_COUNT);
        break;
    case MSG_CRASH:
        if (!board_crash_valid()) send_on(link, MSG_CRASH, seq, NULL, 0u);
        else send_on(link, MSG_CRASH, seq, (const uint8_t *)board_crash(), sizeof(crash_record_t));
        break;
    default: {
        const uint8_t ack[] = {MSG_GET, ACK_BAD_VALUE};
        send_on(link, MSG_ACK, seq, ack, sizeof(ack));
        break;
    }
    }
}

static uint8_t apply_config(const tc_config_t *c)
{
    if (tc_config_validate(c) != TC_CONFIG_OK) return ACK_BAD_VALUE;
    s_cfg = *c;
    measure_configure(&s_measure, &s_cfg, HAL_GetTick());
    /* Used from now on even when the flash write fails; the host is told. */
    return settings_save(&s_cfg) ? ACK_OK : ACK_STORAGE;
}

static uint8_t handle_command(const uint8_t *p, size_t n)
{
    if (n == 0u) return ACK_BAD_MESSAGE;
    tc_config_t c = s_cfg;
    const measure_sample_t *s = &s_measure.sample;
    switch (p[0]) {
    case CMD_REBOOT:
        s_reset_at_ms = (HAL_GetTick() + 200u) | 1u;
        return ACK_OK;
    case CMD_CONFIRM:
        s_confirm_requested = true;
        return ACK_OK;
    case CMD_DEFAULTS:
        tc_config_defaults(&c);
        return apply_config(&c);
    case CMD_TRIM_CURRENT:
        if (n != 5u) return ACK_BAD_MESSAGE;
        c.idac_trim = measure_trim_for(&s_measure, rd_f32(p + 1));
        return c.idac_trim != 0.0f ? apply_config(&c) : ACK_BAD_STATE;
    case CMD_ZERO_TC:
        if (c.sensor != SENSOR_THERMOCOUPLE || (s->faults & (FAULT_ADC | FAULT_OPEN)) != 0u ||
            !isfinite(s->microvolts) || fabsf(s->microvolts) > 500.0f)
            return ACK_BAD_STATE;
        c.tc_offset_uv = -s->microvolts;
        return apply_config(&c);
    case CMD_CLEAR_CRASH:
        board_crash_clear();
        return ACK_OK;
    default:
        return ACK_BAD_VALUE;
    }
}

static void on_frame(link_frame_kind_t kind, const uint8_t *p, size_t len, void *user)
{
    const link_t link = *(const link_t *)user;
    if (kind != LINK_FRAME_DATA || len < 6u) return;
    const uint8_t type = p[0], seq = p[1];
    const uint8_t *body = p + 2;
    const size_t n = len - 6u;
    uint8_t ack[2] = {type, ACK_BAD_MESSAGE};
    s_host_frames++;
    switch (type) {
    case MSG_GET:
        if (n != 1u) break;
        handle_get(link, seq, body[0]);
        return;
    case MSG_SET_CONFIG: {
        tc_config_t c;
        const tc_config_status_t st = tc_config_decode(body, n, &c);
        ack[1] = st == TC_CONFIG_OK ? apply_config(&c) : st == TC_CONFIG_BAD_VALUE ? ACK_BAD_VALUE : ACK_BAD_MESSAGE;
        break;
    }
    case MSG_COMMAND:
        ack[1] = handle_command(body, n);
        break;
    case MSG_OTA_REQ: {
        uint8_t r[OTA_RESPONSE_SIZE];
        ota_request(body, n, HAL_GetTick(), r);
        send_on(link, MSG_OTA, seq, r, sizeof(r));
        return;
    }
    default:
        break;
    }
    send_on(link, MSG_ACK, seq, ack, sizeof(ack));
}

static void poll_links(uint32_t now)
{
    uint8_t buf[256];
    swd_link_poll(now);
    usb_cdc_poll();
    for (unsigned i = 0; i < LINK_COUNT; ++i) {
        link_t link = (link_t)i;
        const size_t n = link == LINK_USB ? usb_cdc_read(buf, sizeof(buf)) : swd_link_read(buf, sizeof(buf));
        if (n != 0u) link_deframer_push(&s_deframer[i], buf, n, on_frame, &link);
    }
}

/* ------------------------------------------------------------------ thermal */

static void log_boot_thermal(void)
{
    const uint8_t f = boot_thermal_flags();
    if (f == 0u) return;
    if ((f & LAUNCHCORE_THERMAL_FLAG_UNREADABLE) != 0u) {
        app_log("thermal: the bootloader could not read the chip temperature");
    } else if ((f & (LAUNCHCORE_THERMAL_FLAG_SLOWED | LAUNCHCORE_THERMAL_FLAG_HOT)) != 0u) {
        app_log("thermal: bootloader read %d.%d C (hottest %d.%d C), step %u of %u", s_boot.thermal_temp_dc / 10,
                abs(s_boot.thermal_temp_dc % 10), s_boot.thermal_max_dc / 10, abs(s_boot.thermal_max_dc % 10),
                s_boot.thermal_step, s_boot.thermal_steps ? s_boot.thermal_steps - 1u : 0u);
    }
    if ((f & LAUNCHCORE_THERMAL_FLAG_AFTER_SHUTDOWN) != 0u)
        app_log("thermal: this start follows a power-down for heat");
}

/* At the critical temperature on two readings in a row (one bad ADC reading
 * must not power the board down): say so on both links, give the host a moment
 * to read it, then power down. The watchdog wakes the chip every 4 s and the
 * bootloader keeps it down while it is at or above LAUNCHCORE_THERMAL_RESTART_DC
 * (Common/Inc/thermal_u5.h). */
static void check_critical(void)
{
    static unsigned s_hot_reads;
    if (!(s_mcu_temp >= LAUNCHCORE_THERMAL_CRITICAL_DC / 10.0f)) {
        s_hot_reads = 0u;
        return;
    }
    if (++s_hot_reads < 2u) return;
    s_critical = true;
    app_log("thermal: chip at %.1f C, critical (%d C): powering down", (double)s_mcu_temp,
            LAUNCHCORE_THERMAL_CRITICAL_DC / 10);
    uint8_t body[PROTO_STATUS_SIZE];
    status_body(body);
    broadcast(MSG_STATUS, body, sizeof(body));
    const uint32_t start = HAL_GetTick();
    while (HAL_GetTick() - start < 500u) {
        board_watchdog_feed();
        poll_links(HAL_GetTick());
    }
    thermal_u5_power_down();
}

/* ------------------------------------------------------------------ main loop */

static void poll_confirm(uint32_t now)
{
    if (s_confirmed || (int32_t)(now - s_confirm_retry_ms) < 0) return;
    const boot_confirm_inputs_t in = {
        .uptime_ms = now, .host_frames = s_host_frames,
        .host_connected = usb_cdc_open() || swd_link_attached(), .requested = s_confirm_requested,
    };
    const boot_confirm_reason_t why = boot_confirm_decide(&in);
    if (why == BOOT_CONFIRM_WAIT) return;
    if (launchcore_confirm_boot() == LAUNCHCORE_OK) {
        s_confirmed = true;
        app_log("boot: image confirmed (%s)", boot_confirm_reason_name(why));
    } else {
        s_confirm_retry_ms = now + BOOT_CONFIRM_RETRY_MS;
    }
}

void fw_run(void)
{
    swd_link_init();
    for (unsigned i = 0; i < LINK_COUNT; ++i) link_deframer_init(&s_deframer[i]);
#if BOARD_WATCHDOG_ENABLE
    board_watchdog_start();
#endif
    s_boot_valid = launchcore_boot_info_read(&s_boot) == LAUNCHCORE_BOOT_INFO_OK;
    settings_init(&s_cfg);
    s_usb_started = usb_cdc_start("Thermocouple Prototype");
    app_log("Thermocouple Prototype %s, slot %c, %s%s", TC_APP_VERSION_STRING, app_slot() ? 'B' : 'A',
            g_board.clock_ok ? "48 MHz" : "4 MHz (clock failed)", g_board.hse_ok ? "" : ", crystal Y2 is dead");
    if (board_crash_valid())
        app_log("last crash: pc 0x%08lX, cfsr 0x%08lX, %lu in total", (unsigned long)board_crash()->pc,
                (unsigned long)board_crash()->cfsr, (unsigned long)board_crash()->count);
    log_boot_thermal();
    measure_init(&s_measure, &g_board_ads_port, &s_cfg, HAL_GetTick());

    uint32_t status_ms = 0u, sample_ms = 0u, faults = 0u;
    for (;;) {
        const uint32_t now = HAL_GetTick();
        board_watchdog_feed();
        poll_links(now);
        ota_poll(now);
        poll_confirm(now);
        if (s_reset_at_ms != 0u && (int32_t)(now - s_reset_at_ms) >= 0) NVIC_SystemReset();
#if TC_TEST_CRASH_AFTER_MS
        if (now >= TC_TEST_CRASH_AFTER_MS) __asm volatile("udf #0");
#endif
        if (ota_busy()) continue; /* flash writes stall the ADC timing */
        if (measure_poll(&s_measure, now)) {
            const measure_sample_t *s = &s_measure.sample;
            if (s->faults != faults) {
                faults = s->faults;
                app_log("faults: 0x%02lX%s", (unsigned long)faults,
                        (faults & FAULT_ADC) != 0u ? " (ADC)" : (faults & FAULT_OPEN) != 0u ? " (sensor open)" : "");
            }
            if (s_cfg.report_ms == 0u || now - sample_ms >= s_cfg.report_ms) {
                uint8_t body[PROTO_SAMPLE_SIZE];
                sample_ms = now;
                proto_encode_sample(s, body);
                broadcast(MSG_SAMPLE, body, sizeof(body));
            }
        }
        if (now - status_ms >= 1000u) {
            uint8_t body[PROTO_STATUS_SIZE];
            status_ms = now;
            if (!board_mcu_supply(&s_vdd, &s_mcu_temp)) s_vdd = s_mcu_temp = NAN;
            check_critical();
            status_body(body);
            broadcast(MSG_STATUS, body, sizeof(body));
        }
    }
}
