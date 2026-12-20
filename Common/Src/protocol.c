#include "protocol.h"

#include "link_framing.h"
#include "wire.h"

void proto_encode_status(const proto_status_t *s, uint8_t o[PROTO_STATUS_SIZE])
{
    wr_u32(o, s->uptime_ms);
    wr_u32(o + 4, s->app_version);
    wr_u32(o + 8, s->bootloader_version);
    wr_u32(o + 12, s->reset_flags);
    wr_u32(o + 16, s->flags);
    wr_u32(o + 20, s->sysclk_hz);
    o[24] = PROTO_VERSION;
    o[25] = s->slot;
    o[26] = s->boot_attempts;
    o[27] = s->adc_id;
    o[28] = s->adc_revision;
    o[29] = s->adc_error;
    o[30] = s->mx_errors;
    o[31] = 0u;
    wr_f32(o + 32, s->mcu_temp_c);
    wr_f32(o + 36, s->vdd);
    wr_u32(o + 40, s->adc_frames);
    wr_u32(o + 44, s->adc_crc_errors);
    wr_u32(o + 48, s->adc_inits);
    wr_u32(o + 52, s->samples);
    for (unsigned i = 0; i < 3u; ++i) wr_u32(o + 56u + 4u * i, s->uid[i]);
    for (unsigned i = 0; i < 2u; ++i) wr_u32(o + 68u + 4u * i, s->slot_version[i]);
}

void proto_encode_sample(const measure_sample_t *s, uint8_t o[PROTO_SAMPLE_SIZE])
{
    wr_u32(o, s->seq);
    wr_u32(o + 4, s->t_ms);
    wr_u32(o + 8, s->faults);
    o[12] = s->sensor;
    o[13] = s->tc_type;
    o[14] = s->cj_source;
    o[15] = s->range;
    const float f[] = {s->temp_c, s->microvolts, s->ohms, s->cj_c, s->adc_die_c, s->avdd, s->dvdd};
    for (unsigned i = 0; i < 7u; ++i) wr_f32(o + 16u + 4u * i, f[i]);
    wr_u32(o + 44, (uint32_t)s->raw);
}

size_t proto_frame(uint8_t *out, uint8_t type, uint8_t seq, const uint8_t *body, size_t body_len)
{
    link_header(out, LINK_FRAME_DATA, (uint16_t)(body_len + 6u));
    out[4] = type;
    out[5] = seq;
    if (body_len != 0u) memcpy(out + 6, body, body_len);
    wr_u32(out + 6u + body_len, link_crc32(out + 4, body_len + 2u));
    return body_len + 10u;
}
