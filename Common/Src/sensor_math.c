#include "sensor_math.h"

#include <math.h>

double tc_t_min(tc_type_t type)
{
    return g_tc_curves[type].seg[0].t_min;
}

double tc_t_max(tc_type_t type)
{
    const tc_curve_t *c = &g_tc_curves[type];
    return c->seg[c->count - 1u].t_max;
}

double tc_emf_mv(tc_type_t type, double t_c)
{
    const tc_curve_t *curve = &g_tc_curves[type];
    unsigned i = 0;
    while (i + 1u < curve->count && t_c > curve->seg[i].t_max) ++i;
    const tc_segment_t *s = &curve->seg[i];
    double e = 0.0;
    for (unsigned k = s->terms; k-- != 0u;) e = e * t_c + s->c[k];
    if (type == TC_TYPE_K && t_c > 0.0) {
        const double d = t_c - 126.9686;
        e += 0.1185976 * exp(-1.183432e-4 * d * d);
    }
    return e;
}

/* Root of an increasing function by bisection: 44 halvings of 2000 degC are
 * below 1e-9 degC. */
static double bisect(double lo, double hi, double target, double (*f)(int, double), int arg)
{
    for (unsigned i = 0; i < 44u; ++i) {
        const double mid = 0.5 * (lo + hi);
        if (f(arg, mid) < target) lo = mid;
        else hi = mid;
    }
    return 0.5 * (lo + hi);
}

static double emf_of(int type, double t)
{
    return tc_emf_mv((tc_type_t)type, t);
}

static double ratio_of(int unused, double t)
{
    (void)unused;
    return rtd_ratio(t);
}

bool tc_temperature(tc_type_t type, double measured_mv, double cj_c, double *t_c)
{
    const double e = measured_mv + tc_emf_mv(type, cj_c);
    double lo = tc_t_min(type);
    const double hi = tc_t_max(type);
    /* Type B has its minimum near 21 degC, so below about 43 degC one voltage
     * has two temperatures: only the rising part is usable. */
    if (type == TC_TYPE_B) lo = 43.0;
    if (!(e >= emf_of((int)type, lo))) {
        *t_c = lo;
        return false;
    }
    if (e > emf_of((int)type, hi)) {
        *t_c = hi;
        return false;
    }
    *t_c = bisect(lo, hi, e, emf_of, (int)type);
    return true;
}

double rtd_ratio(double t)
{
    const double a = 3.9083e-3, b = -5.775e-7, c = -4.183e-12;
    double r = 1.0 + t * (a + t * b);
    if (t < 0.0) r += c * (t - 100.0) * t * t * t;
    return r;
}

bool rtd_temperature(double ohms, double r0, double *t_c)
{
    const double ratio = ohms / r0;
    if (!(ratio >= rtd_ratio(-200.0))) {
        *t_c = -200.0;
        return false;
    }
    if (ratio > rtd_ratio(850.0)) {
        *t_c = 850.0;
        return false;
    }
    *t_c = bisect(-200.0, 850.0, ratio, ratio_of, 0);
    return true;
}

bool ntc_temperature(const ntc_t *n, double ohms, double *t_c)
{
    const double lo = -100.0, hi = 350.0;
    if (!(ohms > 0.0)) {
        *t_c = hi;
        return false;
    }
    double inverse;
    if (n->a != 0.0) {
        const double l = log(ohms);
        inverse = n->a + l * (n->b + n->c * l * l);
    } else {
        inverse = 1.0 / (n->t0_c + 273.15) + log(ohms / n->r0) / n->beta;
    }
    /* At or below zero: hotter than any temperature. */
    const double t = inverse > 0.0 ? 1.0 / inverse - 273.15 : hi + 1.0;
    *t_c = t < lo ? lo : t > hi ? hi : t;
    return t >= lo && t <= hi;
}
