#include "tc_config.h"

#include "link_framing.h"
#include "sensor_math.h"
#include "wire.h"

#include <math.h>

void tc_config_defaults(tc_config_t *c)
{
    *c = (tc_config_t){
        .sensor = SENSOR_THERMOCOUPLE, .tc_type = TC_TYPE_K, .cj_source = CJ_ADC_DIE, .average = 1u, .report_ms = 0u,
        .rtd_r0 = 100.0f, .ntc_r0 = 10000.0f, .ntc_beta = 3950.0f, .ntc_t0_c = 25.0f,
        .cj_fixed_c = 25.0f, .idac_trim = 1.0f,
    };
}

static bool in(float v, float lo, float hi)
{
    return isfinite(v) && v >= lo && v <= hi;
}

tc_config_status_t tc_config_validate(const tc_config_t *c)
{
    const bool ok = c->sensor < SENSOR_COUNT && c->tc_type < TC_TYPE_COUNT && c->cj_source < CJ_SOURCE_COUNT &&
        c->backup_inputs <= 1u && c->average >= 1u && c->average <= 64u &&
        (c->report_ms == 0u || (c->report_ms >= 50u && c->report_ms <= 10000u)) &&
        in(c->rtd_r0, 10.0f, 2000.0f) && in(c->ntc_r0, 10.0f, 1.0e6f) && in(c->ntc_beta, 500.0f, 10000.0f) &&
        in(c->ntc_t0_c, -50.0f, 200.0f) && in(c->sh_a, -1.0f, 1.0f) && in(c->sh_b, -1.0f, 1.0f) &&
        in(c->sh_c, -1.0f, 1.0f) && in(c->cj_offset_c, -50.0f, 50.0f) && in(c->cj_fixed_c, -55.0f, 150.0f) &&
        in(c->tc_offset_uv, -5000.0f, 5000.0f) && in(c->idac_trim, 0.9f, 1.1f) && in(c->offset_c, -50.0f, 50.0f);
    return ok ? TC_CONFIG_OK : TC_CONFIG_BAD_VALUE;
}

void tc_config_encode(const tc_config_t *c, uint8_t out[TC_CONFIG_WIRE_SIZE])
{
    out[0] = TC_CONFIG_VERSION;
    out[1] = c->sensor;
    out[2] = c->tc_type;
    out[3] = c->cj_source;
    out[4] = c->backup_inputs;
    out[5] = c->average;
    wr_u16(out + 6, c->report_ms);
    const float f[] = {c->rtd_r0, c->ntc_r0, c->ntc_beta, c->ntc_t0_c, c->sh_a, c->sh_b, c->sh_c,
                       c->cj_offset_c, c->cj_fixed_c, c->tc_offset_uv, c->idac_trim, c->offset_c};
    for (unsigned i = 0; i < 12u; ++i) wr_f32(out + 8u + 4u * i, f[i]);
    wr_u32(out + 56, 0u);
    wr_u32(out + 60, link_crc32(out, 60u));
}

tc_config_status_t tc_config_decode(const uint8_t *in_, size_t len, tc_config_t *c)
{
    if (len != TC_CONFIG_WIRE_SIZE) return TC_CONFIG_BAD_SIZE;
    if (link_crc32(in_, 60u) != rd_u32(in_ + 60)) return TC_CONFIG_BAD_CRC;
    if (in_[0] != TC_CONFIG_VERSION) return TC_CONFIG_BAD_VERSION;
    tc_config_t t = {
        .sensor = in_[1], .tc_type = in_[2], .cj_source = in_[3], .backup_inputs = in_[4], .average = in_[5],
        .report_ms = rd_u16(in_ + 6),
    };
    float *const f[] = {&t.rtd_r0, &t.ntc_r0, &t.ntc_beta, &t.ntc_t0_c, &t.sh_a, &t.sh_b, &t.sh_c,
                        &t.cj_offset_c, &t.cj_fixed_c, &t.tc_offset_uv, &t.idac_trim, &t.offset_c};
    for (unsigned i = 0; i < 12u; ++i) *f[i] = rd_f32(in_ + 8u + 4u * i);
    const tc_config_status_t st = tc_config_validate(&t);
    if (st == TC_CONFIG_OK) *c = t;
    return st;
}
