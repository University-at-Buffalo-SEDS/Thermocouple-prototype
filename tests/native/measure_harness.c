/* Runs Common/Src/measure.c and ads122s14.c against a simulated ADS122S14
 * (registers, framing, CRC, conversion timing) on a model of the board's
 * input network. Script on stdin, results on stdout (tests/test_measure.py). */
#include "measure.h"
#include "sensor_math.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---- board */
static double sensor_ohms = INFINITY, sensor_emf, r6_ohms = 110.0, idac_error = 1.0, avdd = 3.3, die_c = 25.0;
static int r6_return;
/* ---- device */
static uint8_t reg[16], reply[3];
static int reply_is_reg, dead, corrupt, converting, new_data;
static double now_us, done_us;
static int32_t data;

static void device_reset(void)
{
    memset(reg, 0, sizeof(reg));
    reg[ADS_DEVICE_ID] = 0x0B; reg[ADS_REVISION_ID] = 1; reg[ADS_STATUS_MSB] = 0x3E; reg[ADS_STATUS_LSB] = 0xF0;
    reg[ADS_MUX_CFG] = 1; reg[ADS_GAIN_CFG] = 1; reg[ADS_IDAC_MUX_CFG] = 0x10;
    converting = reply_is_reg = 0;
}

static double idac_amps(void)
{
    static const double mult[] = {0, 1, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 0, 0, 0, 0};
    return mult[reg[ADS_IDAC_MAG_CFG] & 15] * (reg[ADS_IDAC_MUX_CFG] & 0x80 ? 10e-6 : 1e-6) * idac_error;
}

/* Nodes: 0 IN_P, 1 IN_N, 2 TS_P (AIN4,5), 3 TS_N (AIN6,7), 4 AIN1, 5 AIN0. */
static int node_of(int ain)
{
    static const int map[8] = {5, 4, 1, 0, 2, 2, 3, 3};
    return ain < 8 ? map[ain] : -1;
}

static void solve(double v[6])
{
    double g[6][7] = {{0}};
#define R(a, b, ohms) do { const double c_ = 1.0 / (ohms); g[a][a] += c_; g[b][b] += c_; g[a][b] -= c_; g[b][a] -= c_; } while (0)
#define RG(a, ohms, volts) do { g[a][a] += 1.0 / (ohms); g[a][6] += (volts) / (ohms); } while (0)
    RG(0, 1e6, 3.3); RG(0, 2e6, 0.0); RG(1, 2e6, 0.0);
    R(0, 2, 100.0); R(1, 3, 100.0);
    if (isfinite(sensor_ohms)) {
        R(0, 1, sensor_ohms);
        g[0][6] += sensor_emf / sensor_ohms;
        g[1][6] -= sensor_emf / sensor_ohms;
    }
    if (isfinite(r6_ohms)) R(4, 5, r6_ohms);
    RG(4, 1e9, 0.0);
    if (r6_return) RG(5, 1.0, 0.0);
    else RG(5, 1e9, 0.0);
    for (int i = 0; i < 4; ++i)
        if (((reg[ADS_GPIO_CFG] >> (2 * i)) & 3) == 2)
            RG(i < 2 ? 2 : 3, 60.0, (reg[ADS_GPIO_DATA_OUTPUT] >> i) & 1 ? avdd : 0.0);
    g[node_of(reg[ADS_IDAC_MUX_CFG] & 7)][6] += idac_amps();
    static const double bocs[] = {0, 0.2e-6, 1e-6, 10e-6};
    const double b = bocs[(reg[ADS_DEVICE_CFG] >> 4) & 3];
    if (b > 0.0 && (reg[ADS_GAIN_CFG] >> 4) == 0) {
        g[node_of(reg[ADS_MUX_CFG] >> 4)][6] += b;
        g[node_of(reg[ADS_MUX_CFG] & 15)][6] -= b;
    }
    for (int i = 0; i < 6; ++i) {
        for (int r = 0; r < 6; ++r) {
            if (r == i) continue;
            const double f = g[r][i] / g[i][i];
            for (int c = i; c < 7; ++c) g[r][c] -= f * g[i][c];
        }
    }
    for (int i = 0; i < 6; ++i) v[i] = fmin(fmax(g[i][6] / g[i][i], 0.0), avdd); /* current sources run out */
}

static void convert(void)
{
    const double gain = ads_gain_value(reg[ADS_GAIN_CFG] & 15);
    double volts, v[6];
    solve(v);
    switch (reg[ADS_GAIN_CFG] >> 4) {
    case 1: volts = 0.0; break;
    case 2: volts = 0.1195 + (die_c - 25.0) * 405e-6; break;
    case 4: case 5: volts = avdd / 8.0; break;
    default: {
        const int p = node_of(reg[ADS_MUX_CFG] >> 4), n = node_of(reg[ADS_MUX_CFG] & 15);
        volts = (p < 0 ? 0.0 : v[p]) - (n < 0 ? 0.0 : v[n]);
        break;
    }
    }
    if (!(reg[ADS_DATA_RATE_CFG] & 8)) volts += 30e-6; /* offset that only global chop removes */
    double code = round(volts * gain / 1.25 * 8388608.0);
    if (code > 8388607.0) code = 8388607.0;
    if (code < -8388608.0) code = -8388608.0;
    data = (int32_t)code;
}

static bool transfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len)
{
    (void)ctx;
    memset(rx, dead ? 0xFF : 0, len);
    if (dead) return true;
    now_us += 10.0;
    if (converting && now_us >= done_us) {
        converting = 0;
        convert();
        new_data = 1;
        reg[ADS_STATUS_LSB] = (uint8_t)(reg[ADS_STATUS_LSB] + 0x10);
    }
    const int crc = reg[ADS_DIGITAL_CFG] & 0x20, status = reg[ADS_DIGITAL_CFG] & 0x10;
    uint8_t out[8];
    size_t n = 0;
    if (status) {
        out[n++] = (uint8_t)(reg[ADS_STATUS_MSB] | (new_data ? 1 : 0));
        out[n++] = reg[ADS_STATUS_LSB];
    }
    new_data = 0;
    if (reply_is_reg) { memcpy(out + n, reply, 3); }
    else { out[n] = (uint8_t)(data >> 16); out[n + 1] = (uint8_t)(data >> 8); out[n + 2] = (uint8_t)data; }
    n += 3;
    if (crc) { out[n] = ads_crc8(out, n); n++; }
    memcpy(rx, out, n < len ? n : len);
    if (corrupt) { corrupt--; rx[2] ^= 0x40; }

    reply_is_reg = 0;
    if (len < (crc ? 3u : 2u)) return true;
    const uint8_t *c = tx + len - (crc ? 3 : 2);
    if (crc && ads_crc8(c, 2) != c[2]) { reg[ADS_STATUS_MSB] &= (uint8_t)~0x10; return true; }
    const uint8_t a = c[0] & 0x3F;
    if ((c[0] & 0xC0) == 0x40) {
        reply_is_reg = 1;
        reply[0] = a < 16 ? reg[a] : 0; reply[1] = a < 16 ? a : 0xFF; reply[2] = 0;
    } else if ((c[0] & 0xC0) == 0x80) {
        if (a == ADS_CONVERSION_CTRL) {
            if ((c[1] >> 2) == 0x16) { device_reset(); return true; }
            if (c[1] & 2) {
                const int rate = reg[ADS_DATA_RATE_CFG] & 7;
                const double ms = rate == 7 ? 50.6 : rate == 6 ? 40.6 : 16.5;
                converting = 1;
                done_us = now_us + ms * 1000.0 * (reg[ADS_DATA_RATE_CFG] & 8 ? 2.0 : 1.0);
            }
        } else if (a == ADS_STATUS_MSB) reg[a] |= c[1] & 0xE8;
        else if (a >= ADS_DEVICE_CFG && a <= ADS_IDAC_MUX_CFG) reg[a] = c[1];
    }
    return true;
}

static void delay_us(void *ctx, uint32_t us) { (void)ctx; now_us += us; }

static void print_sample(const measure_sample_t *s)
{
    printf("{\"seq\":%u,\"t_ms\":%u,\"faults\":%u,\"cj_source\":%u,\"range\":%u", s->seq, s->t_ms, s->faults, s->cj_source, s->range);
    const struct { const char *n; double v; } f[] = {{"temp", s->temp_c}, {"uv", s->microvolts}, {"ohms", s->ohms},
        {"cj", s->cj_c}, {"die", s->adc_die_c}, {"avdd", s->avdd}, {"dvdd", s->dvdd}};
    for (unsigned i = 0; i < 7; ++i) {
        if (isfinite(f[i].v)) printf(",\"%s\":%.6f", f[i].n, f[i].v);
        else printf(",\"%s\":null", f[i].n);
    }
    printf("}\n");
}

int main(void)
{
    static measure_t m;
    tc_config_t cfg;
    tc_config_defaults(&cfg);
    const ads_port_t port = {transfer, delay_us, NULL};
    device_reset();
    measure_init(&m, &port, &cfg, 0);
    char key[32];
    double v;
    while (scanf("%31s %lf", key, &v) == 2) {
#define SET(name, target) if (!strcmp(key, name)) { target = v; continue; }
        SET("ohms", sensor_ohms) SET("die", die_c) SET("avdd", avdd) SET("idac_error", idac_error)
        SET("r6", r6_ohms) SET("r6_return", r6_return) SET("dead", dead) SET("corrupt", corrupt)
        SET("sensor", cfg.sensor) SET("tc_type", cfg.tc_type) SET("cj_source", cfg.cj_source) SET("backup", cfg.backup_inputs)
        SET("average", cfg.average) SET("rtd_r0", cfg.rtd_r0) SET("cj_fixed", cfg.cj_fixed_c) SET("trim", cfg.idac_trim)
        if (!strcmp(key, "adc_reset")) { device_reset(); continue; }
        if (!strcmp(key, "tc_at")) { /* a thermocouple of the configured type; its cold end is at die_c */
            sensor_emf = (tc_emf_mv((tc_type_t)cfg.tc_type, v) - tc_emf_mv((tc_type_t)cfg.tc_type, die_c)) * 1e-3;
            continue;
        }
        if (!strcmp(key, "apply")) { measure_configure(&m, &cfg, (uint32_t)(now_us / 1000)); continue; }
        if (!strcmp(key, "trim_for")) { printf("{\"trim\":%.6f}\n", (double)measure_trim_for(&m, (float)v)); continue; }
        if (!strcmp(key, "run")) { /* v samples */
            for (int left = (int)v, spins = 0; left > 0 && spins < 2000000; ++spins) {
                now_us += 200.0;
                if (measure_poll(&m, (uint32_t)(now_us / 1000))) { print_sample(&m.sample); left--; }
            }
            continue;
        }
        fprintf(stderr, "unknown %s\n", key);
        return 2;
    }
    return 0;
}
