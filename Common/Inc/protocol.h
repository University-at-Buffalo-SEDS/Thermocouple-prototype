#pragma once
/* Message layouts of the host link (docs/protocol.md). The same frames run
 * over USB and over the SWD link. Payload: type, sequence, body, CRC32. */
#include "measure.h"
#include "tc_config.h"

#define PROTO_VERSION 1u

enum { /* board to host */
    MSG_STATUS = 0x01, MSG_SAMPLE = 0x02, MSG_CONFIG = 0x03, MSG_ACK = 0x04, MSG_REGS = 0x05,
    MSG_OTA = 0x06, MSG_CRASH = 0x07,
};
enum { /* host to board */
    MSG_GET = 0x81,        /* body: the message type wanted */
    MSG_SET_CONFIG = 0x82, /* body: CONFIG */
    MSG_COMMAND = 0x83,    /* body: command, argument */
    MSG_OTA_REQ = 0x86,
};
enum {
    CMD_REBOOT = 1, CMD_CONFIRM = 2, CMD_DEFAULTS = 3,
    CMD_TRIM_CURRENT = 4, /* f32 ohm: the resistor now connected */
    CMD_ZERO_TC = 5,      /* terminals shorted: the reading becomes the offset */
    CMD_CLEAR_CRASH = 6,
};
enum { /* ACK status */
    ACK_OK = 0, ACK_BAD_MESSAGE = 1, ACK_BAD_VALUE = 2, ACK_BAD_STATE = 3, ACK_STORAGE = 4,
};

enum { /* STATUS flags */
    STATUS_HSE_OK = 1u << 0, STATUS_CLOCK_OK = 1u << 1, STATUS_BOOT_INFO = 1u << 2, STATUS_USB_CONFIGURED = 1u << 3,
    STATUS_USB_OPEN = 1u << 4, STATUS_SWD_ATTACHED = 1u << 5, STATUS_CRASH = 1u << 6, STATUS_WATCHDOG = 1u << 7,
    STATUS_CONFIG_STORED = 1u << 8, STATUS_STORAGE_OK = 1u << 9, STATUS_USB_STARTED = 1u << 10,
    STATUS_CONFIRMED = 1u << 11, STATUS_SIGNING = 1u << 12,
    /* Thermal protection (LaunchCore docs/thermal.md): the chip is at or above
     * the hot threshold; this start follows a thermal power-down; the
     * bootloader slowed down for heat on this start; the chip is at the
     * critical temperature and the board is about to power down. */
    STATUS_HOT = 1u << 13, STATUS_AFTER_THERMAL_SHUTDOWN = 1u << 14, STATUS_BOOT_SLOWED = 1u << 15,
    STATUS_CRITICAL = 1u << 16,
    /* Two bootloader copies (LaunchCore 4): a first stage started the
     * bootloader; it is copy B (else A); it is on its trial start. */
    STATUS_TWO_COPIES = 1u << 17, STATUS_COPY_B = 1u << 18, STATUS_COPY_TRIAL = 1u << 19,
};

typedef struct {
    uint32_t uptime_ms, app_version, bootloader_version, reset_flags, flags, sysclk_hz;
    uint8_t slot, boot_attempts, adc_id, adc_revision, adc_error, mx_errors;
    float mcu_temp_c, vdd;
    uint32_t adc_frames, adc_crc_errors, adc_inits, samples;
    uint32_t uid[3];          /* at 56 */
    uint32_t slot_version[2]; /* at 68; PROTO_NO_VERSION: nothing that starts */
} proto_status_t;

#define PROTO_NO_VERSION 0xFFFFFFFFu
#define PROTO_STATUS_SIZE 76u
#define PROTO_SAMPLE_SIZE 48u
#define PROTO_MAX_BODY 600u

void proto_encode_status(const proto_status_t *s, uint8_t out[PROTO_STATUS_SIZE]);
void proto_encode_sample(const measure_sample_t *s, uint8_t out[PROTO_SAMPLE_SIZE]);
/* A complete frame; returns its length. out needs body_len + 10 bytes. */
size_t proto_frame(uint8_t *out, uint8_t type, uint8_t seq, const uint8_t *body, size_t body_len);
