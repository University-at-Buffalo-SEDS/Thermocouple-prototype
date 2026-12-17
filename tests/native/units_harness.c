/* Small pure functions; exits with the failing line. */
#include "boot_confirm.h"
#include "hwt_pure.h"
#include "sensor_math.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static int thermocouples(void)
{
    /* NIST ITS-90 tables, mV at the reference junction 0 degC. */
    static const struct { tc_type_t type; double t, mv; } ref[] = {
        {TC_TYPE_B, 1000, 4.834}, {TC_TYPE_B, 1800, 13.591}, {TC_TYPE_E, -100, -5.237}, {TC_TYPE_E, 500, 37.005},
        {TC_TYPE_J, -100, -4.633}, {TC_TYPE_J, 500, 27.393}, {TC_TYPE_K, -100, -3.554}, {TC_TYPE_K, 100, 4.096},
        {TC_TYPE_K, 1000, 41.276}, {TC_TYPE_N, -100, -2.407}, {TC_TYPE_N, 1000, 36.256}, {TC_TYPE_R, 1000, 10.506},
        {TC_TYPE_S, 1000, 9.587}, {TC_TYPE_T, -100, -3.379}, {TC_TYPE_T, 300, 14.862},
    };
    for (unsigned i = 0; i < sizeof(ref) / sizeof(ref[0]); ++i)
        CHECK(fabs(tc_emf_mv(ref[i].type, ref[i].t) - ref[i].mv) < 0.0011);
    double t;
    for (int type = 0; type < TC_TYPE_COUNT; ++type) {
        /* Type B is ambiguous below about 50 degC. */
        for (double want = type == TC_TYPE_B ? 250 : -150 + (type == TC_TYPE_R || type == TC_TYPE_S ? 110 : 0);
             want < tc_t_max((tc_type_t)type); want += 7.3) {
            const double cj = 23.4;
            const double mv = tc_emf_mv((tc_type_t)type, want) - tc_emf_mv((tc_type_t)type, cj);
            CHECK(tc_temperature((tc_type_t)type, mv, cj, &t) && fabs(t - want) < 0.001);
        }
        CHECK(!tc_temperature((tc_type_t)type, 200.0, 25.0, &t));
        CHECK(!tc_temperature((tc_type_t)type, -200.0, 25.0, &t));
    }
    return 0;
}

static int resistors(void)
{
    /* IEC 60751 table for Pt100. */
    static const double rtd[][2] = {{-200, 18.52}, {-100, 60.26}, {0, 100.0}, {100, 138.51}, {400, 247.09}, {850, 390.48}};
    double t;
    for (unsigned i = 0; i < 6; ++i) {
        CHECK(fabs(100.0 * rtd_ratio(rtd[i][0]) - rtd[i][1]) < 0.006);
        if (i > 0 && i < 5) CHECK(rtd_temperature(rtd[i][1], 100.0, &t) && fabs(t - rtd[i][0]) < 0.02);
    }
    CHECK(!rtd_temperature(10.0, 100.0, &t) && !rtd_temperature(500.0, 100.0, &t));
    const ntc_t beta = {.r0 = 10000, .beta = 3950, .t0_c = 25};
    CHECK(ntc_temperature(&beta, 10000.0, &t) && fabs(t - 25.0) < 1e-6);
    /* 1/T = 1/298.15 + ln(0.1)/3950 */
    CHECK(ntc_temperature(&beta, 1000.0, &t) && fabs(t - (1.0 / (1.0 / 298.15 + log(0.1) / 3950.0) - 273.15)) < 1e-6);
    const ntc_t sh = {.a = 1.129241e-3, .b = 2.341077e-4, .c = 8.775468e-8}; /* common 10k NTC */
    CHECK(ntc_temperature(&sh, 10000.0, &t) && fabs(t - 25.0) < 0.1);
    CHECK(!ntc_temperature(&beta, 1e9, &t) && !ntc_temperature(&beta, 0.001, &t));
    return 0;
}

static int confirm(void)
{
    boot_confirm_inputs_t in = {.uptime_ms = 100, .host_frames = 5, .host_connected = true};
    CHECK(boot_confirm_decide(&in) == BOOT_CONFIRM_WAIT);
    in.uptime_ms = BOOT_CONFIRM_LINK_MIN_MS;
    CHECK(boot_confirm_decide(&in) == BOOT_CONFIRM_LINK_UP);
    in.host_connected = false;
    in.host_frames = 0;
    CHECK(boot_confirm_decide(&in) == BOOT_CONFIRM_WAIT);
    in.uptime_ms = BOOT_CONFIRM_FALLBACK_MS;
    CHECK(boot_confirm_decide(&in) == BOOT_CONFIRM_FALLBACK);
    in.uptime_ms = 1;
    in.requested = true;
    CHECK(boot_confirm_decide(&in) == BOOT_CONFIRM_REQUESTED);
    return 0;
}

static int hwtest(void)
{
    uint8_t r[3] = {HWT_PASS, HWT_PASS, HWT_PASS};
    CHECK(strcmp(hwt_verdict(r, 3), "PASS") == 0);
    r[1] = HWT_SKIP;
    CHECK(strcmp(hwt_verdict(r, 3), "INCOMPLETE") == 0);
    r[2] = HWT_HUNG;
    CHECK(strcmp(hwt_verdict(r, 3), "FAIL") == 0);
    CHECK(strcmp(hwt_verdict(r, 0), "INCOMPLETE") == 0);
    /* A stuck address line: two addresses share a cell, the patterns differ. */
    for (unsigned bit = 2; bit < 18; ++bit)
        for (uint32_t a = 0x20000000u; a < 0x20000000u + 4096u; a += 4u)
            CHECK(hwt_pattern(a) != hwt_pattern(a ^ (1u << bit)));
    hwt_fault_t f = {0};
    hwt_fault_note(&f, 4u, 0xFFu, 0xFEu);
    hwt_fault_note(&f, 8u, 0u, 0x80000000u);
    CHECK(f.errors == 2u && f.first_addr == 4u && f.bad_bits == 0x80000001u);
    return 0;
}

int main(void) { return thermocouples() || resistors() || confirm() || hwtest(); }
