#pragma once
/* Thermocouple and RTD conversions. Pure C, host tested
 * (tests/test_sensor_math.py). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    TC_TYPE_B, TC_TYPE_E, TC_TYPE_J, TC_TYPE_K, TC_TYPE_N, TC_TYPE_R, TC_TYPE_S, TC_TYPE_T, TC_TYPE_COUNT
} tc_type_t;

typedef struct {
    double t_min, t_max;
    const double *c;
    uint8_t terms;
} tc_segment_t;

typedef struct {
    char name;
    uint8_t count;
    tc_segment_t seg[3];
} tc_curve_t;

extern const tc_curve_t g_tc_curves[TC_TYPE_COUNT];

double tc_t_min(tc_type_t type);
double tc_t_max(tc_type_t type);
/* Thermocouple voltage (mV) at t_c with the reference junction at 0 degC.
 * Outside the type's range the nearest segment is extrapolated. */
double tc_emf_mv(tc_type_t type, double t_c);
/* Temperature for a voltage measured with the reference junction at cj_c.
 * False when the result is outside the type's range; *t_c is then the limit. */
bool tc_temperature(tc_type_t type, double measured_mv, double cj_c, double *t_c);

/* Platinum RTD, IEC 60751 (3850 ppm/K). False outside -200..850 degC, and
 * *t_c is then the limit. */
double rtd_ratio(double t_c);
bool rtd_temperature(double ohms, double r0, double *t_c);

/* NTC thermistor. With a != 0 the Steinhart-Hart equation
 * 1/T = a + b ln R + c (ln R)^3, else the Beta equation from r0 at t0_c.
 * False outside -100..350 degC, and *t_c is then the limit. */
typedef struct {
    double r0, beta, t0_c;
    double a, b, c;
} ntc_t;
bool ntc_temperature(const ntc_t *n, double ohms, double *t_c);
