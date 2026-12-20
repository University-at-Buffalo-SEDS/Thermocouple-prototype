/* Prints the frames the firmware would send for fixed contents (tests/golden). */
#include "link_framing.h"
#include "protocol.h"

#include <stdio.h>
#include <string.h>

static void show(const char *name, uint8_t type, const uint8_t *body, size_t len)
{
    uint8_t out[128];
    const size_t n = proto_frame(out, type, 7u, body, len);
    printf("%s ", name);
    for (size_t i = 0; i < n; ++i) printf("%02x", out[i]);
    printf("\n");
}

static unsigned frames;
static void on_frame(link_frame_kind_t kind, const uint8_t *p, size_t len, void *user)
{
    (void)user;
    frames += kind == LINK_FRAME_DATA && len == PROTO_SAMPLE_SIZE + 6u && p[0] == MSG_SAMPLE;
}

int main(void)
{
    const proto_status_t st = {
        .uptime_ms = 123456u, .app_version = 0x01020300u, .bootloader_version = 3u, .reset_flags = 1u << 27,
        .flags = STATUS_HSE_OK | STATUS_CONFIRMED, .sysclk_hz = 48000000u, .slot = 1u, .boot_attempts = 2u,
        .adc_id = 0x0Bu, .adc_revision = 1u, .adc_error = 3u, .mx_errors = 4u, .mcu_temp_c = 31.5f, .vdd = 3.25f,
        .adc_frames = 1000u, .adc_crc_errors = 5u, .adc_inits = 6u, .samples = 77u,
        .uid = {0x11111111u, 0x22222222u, 0x33333333u}, .slot_version = {0x01000000u, PROTO_NO_VERSION},
    };
    const measure_sample_t sa = {
        .seq = 42u, .t_ms = 9999u, .faults = FAULT_CJ, .sensor = 0u, .tc_type = 3u, .cj_source = 1u, .range = 2u,
        .temp_c = 99.5f, .microvolts = 4000.25f, .ohms = 12.25f, .cj_c = 21.5f, .adc_die_c = 22.5f,
        .avdd = 3.3125f, .dvdd = 3.25f, .raw = -1234,
    };
    uint8_t b[128];
    proto_encode_status(&st, b);
    show("status", MSG_STATUS, b, PROTO_STATUS_SIZE);
    proto_encode_sample(&sa, b);
    show("sample", MSG_SAMPLE, b, PROTO_SAMPLE_SIZE);
    tc_config_t c, back;
    tc_config_defaults(&c);
    tc_config_encode(&c, b);
    show("config_default", MSG_CONFIG, b, TC_CONFIG_WIRE_SIZE);

    /* Settings from the wire: every damaged byte and bad values are refused. */
    if (tc_config_decode(b, TC_CONFIG_WIRE_SIZE, &back) != TC_CONFIG_OK || back.ntc_beta != c.ntc_beta) return 2;
    for (unsigned i = 0; i < TC_CONFIG_WIRE_SIZE; ++i) {
        b[i] ^= 0x10u;
        if (tc_config_decode(b, TC_CONFIG_WIRE_SIZE, &back) == TC_CONFIG_OK) return 3;
        b[i] ^= 0x10u;
    }
    c.rtd_r0 = 0.0f / 0.0f;
    tc_config_encode(&c, b);
    if (tc_config_decode(b, TC_CONFIG_WIRE_SIZE, &back) != TC_CONFIG_BAD_VALUE) return 4;

    /* Deframing: noise before, in and after the frame, one byte at a time. */
    static link_deframer_t d;
    link_deframer_init(&d);
    uint8_t stream[256] = {0xA5, 0x5A, 0xFF, 0xA5, 0x5A, 0x10, 0x00, 1, 2, 3};
    proto_encode_sample(&sa, b);
    size_t n = 10u + proto_frame(stream + 10, MSG_SAMPLE, 1u, b, PROTO_SAMPLE_SIZE);
    n += proto_frame(stream + n, MSG_SAMPLE, 2u, b, PROTO_SAMPLE_SIZE);
    for (size_t i = 0; i < n; ++i) link_deframer_push(&d, stream + i, 1u, on_frame, NULL);
    return frames == 2u ? 0 : 5;
}
