#include "measure.h"

#include "sensor_math.h"

#include <math.h>
#include <string.h>

#define AIN_CJ_N 0u
#define AIN_CJ_P 1u
#define AIN_IN_N 2u
#define AIN_IN_P 3u

#define BIAS_LOAD_S 1.5e-6  /* 1M and 2M from IN_P to AC ground */
#define RETURN_OHMS 160.0   /* IN_N to GND: RN1 and the ADC's output driver */
#define BIAS_TC_A 0.825e-6  /* bias through a connected thermocouple, IN_P to IN_N */
#define BOCS_A 10.0e-6
#define OPEN_LOOP_OHMS 10000.0
#define LOOP_CHECK_CYCLES 8u
#define BOARD_RTD_R0 100.0

/* A cycle walks these steps in order; next_step() leaves out what the sensor
 * type does not need. */
enum { STEP_INIT, STEP_LOOP_ON, STEP_LOOP_OFF, STEP_TC, STEP_R_ON, STEP_R_OFF, STEP_DIE, STEP_CJ_RTD, STEP_SUPPLY, STEP_DONE };
enum { PHASE_CONFIGURE, PHASE_SETTLE, PHASE_CONVERT };

/* Full scale includes the bias current on top of the excitation. */
static const struct {
    ads_idac_t idac;
    ads_gain_t gain;
    double amps, max_ohms;
    uint8_t settle_ms;
} s_ranges[] = {
    {ADS_IDAC_100U, ADS_GAIN_10, 100e-6, 1100.0, 4u},
    {ADS_IDAC_100U, ADS_GAIN_2, 100e-6, 5500.0, 4u},
    {ADS_IDAC_10U, ADS_GAIN_1, 10e-6, 90000.0, 20u},
    {ADS_IDAC_1U, ADS_GAIN_0P5, 1e-6, 2.0e6, 100u},
};
#define RANGE_COUNT (sizeof(s_ranges) / sizeof(s_ranges[0]))

static uint8_t pos_input(const measure_t *m) { return m->cfg.backup_inputs ? 4u : 5u; }
static uint8_t neg_input(const measure_t *m) { return m->cfg.backup_inputs ? 6u : 7u; }

static uint8_t setup_for(const measure_t *m, ads_setup_t *s)
{
    memset(s, 0, sizeof(*s));
    s->rate = ADS_RATE_FAST;
    switch (m->step) {
    case STEP_LOOP_ON:
        s->bocs = ADS_BOCS_10U;
        /* fall through */
    case STEP_LOOP_OFF:
        s->ainp = AIN_IN_P;
        s->ainn = AIN_IN_N;
        s->gain = ADS_GAIN_1;
        return 10u;
    case STEP_TC:
        s->ainp = pos_input(m);
        s->ainn = neg_input(m);
        s->gain = ADS_GAIN_20;
        s->rate = ADS_RATE_20SPS; /* rejects 50 and 60 Hz */
        s->chop = true;
        return 5u;
    case STEP_R_ON:
        s->idac = s_ranges[m->range].idac;
        s->idac_ain = pos_input(m);
        /* fall through */
    case STEP_R_OFF:
        s->ainp = AIN_IN_P; /* before RN1, so its 100 ohm are not measured */
        s->ainn = AIN_IN_N;
        s->low_ain = neg_input(m);
        s->gain = s_ranges[m->range].gain;
        s->rate = ADS_RATE_20SPS;
        return s_ranges[m->range].settle_ms;
    case STEP_DIE:
        s->monitor = ADS_MON_TEMP;
        s->gain = ADS_GAIN_4;
        s->chop = true; /* its offset alone would be up to 0.4 degC */
        return 0u;
    case STEP_CJ_RTD:
        s->idac = ADS_IDAC_100U;
        s->idac_ain = AIN_CJ_P;
        s->ainp = AIN_CJ_P;
        s->ainn = AIN_CJ_N;
        s->gain = ADS_GAIN_10;
        s->rate = ADS_RATE_20SPS;
        s->chop = true;
        return 4u;
    default: /* STEP_SUPPLY */
        s->monitor = m->monitor_dvdd ? ADS_MON_DVDD : ADS_MON_AVDD;
        s->gain = ADS_GAIN_1;
        return 0u;
    }
}

static uint8_t next_step(const measure_t *m, uint8_t step)
{
    const bool tc = m->cfg.sensor == SENSOR_THERMOCOUPLE;
    for (;;) {
        ++step;
        switch (step) {
        case STEP_LOOP_ON:
        case STEP_LOOP_OFF:
            if (tc && m->check_loop) return step;
            break;
        case STEP_TC:
            if (tc) return step;
            break;
        case STEP_R_ON:
        case STEP_R_OFF:
            if (!tc) return step;
            break;
        case STEP_CJ_RTD:
            if (tc && m->cfg.cj_source == CJ_BOARD_RTD) return step;
            break;
        default:
            return step;
        }
    }
}

/* Sensor resistance from the voltage change `dv` that the excitation current
 * makes; the part of the current that the bias resistors take is left out. */
static double sensor_ohms(double dv, double amps)
{
    const double through = amps - (dv + amps * RETURN_OHMS) * BIAS_LOAD_S;
    return dv <= 0.0 ? 0.0 : through > 0.0 ? dv / through : INFINITY;
}

static void begin_cycle(measure_t *m)
{
    m->step = next_step(m, STEP_INIT);
    m->phase = PHASE_CONFIGURE;
}

void measure_configure(measure_t *m, const tc_config_t *cfg, uint32_t now_ms)
{
    m->cfg = *cfg;
    m->averaged = 0u;
    m->range = cfg->sensor == SENSOR_RTD ? 0u : 2u;
    m->check_loop = true;
    m->loop_ohms = 0.0;
    m->sample.sensor = cfg->sensor;
    m->sample.tc_type = cfg->tc_type;
    if (m->step != STEP_INIT) begin_cycle(m);
    m->due_ms = now_ms;
}

void measure_init(measure_t *m, const ads_port_t *port, const tc_config_t *cfg, uint32_t now_ms)
{
    memset(m, 0, sizeof(*m));
    m->port = *port;
    m->sample.temp_c = m->sample.microvolts = m->sample.ohms = m->sample.cj_c = NAN;
    m->sample.adc_die_c = m->sample.avdd = m->sample.dvdd = NAN;
    m->step = STEP_INIT;
    measure_configure(m, cfg, now_ms);
    m->due_ms = now_ms + 10u; /* ADC power-up */
}

static bool publish(measure_t *m, uint32_t now_ms, double temp_c, uint32_t faults)
{
    measure_sample_t *s = &m->sample;
    s->seq++;
    s->t_ms = now_ms;
    s->faults = faults;
    if ((faults & FAULT_NO_VALUE) != 0u) {
        s->temp_c = NAN;
        m->averaged = 0u;
        return true;
    }
    /* Mean of the first readings, then an exponential average of that length. */
    if (m->averaged < m->cfg.average) m->averaged++;
    m->average = m->averaged <= 1u ? temp_c : m->average + (temp_c - m->average) / (double)m->averaged;
    s->temp_c = (float)(m->average + (double)m->cfg.offset_c);
    return true;
}

static bool adc_failed(measure_t *m, uint32_t now_ms, ads_status_t st)
{
    m->last_error = st;
    m->step = STEP_INIT;
    m->due_ms = now_ms + 500u;
    measure_sample_t *s = &m->sample;
    s->microvolts = s->ohms = s->cj_c = s->adc_die_c = s->avdd = s->dvdd = NAN;
    s->raw = 0;
    return publish(m, now_ms, 0.0, FAULT_ADC);
}

static bool finish_cycle(measure_t *m, uint32_t now_ms)
{
    measure_sample_t *s = &m->sample;
    uint32_t faults = m->pending_faults;
    m->pending_faults = 0u;
    m->cycle++;
    if (s->avdd < 3.0f || s->avdd > 3.6f || s->dvdd < 3.0f || s->dvdd > 3.6f) faults |= FAULT_SUPPLY;

    double t = 0.0;
    bool valid = true;
    if (m->cfg.sensor == SENSOR_THERMOCOUPLE) {
        s->range = 0u;
        if (m->cfg.cj_source == CJ_FIXED) {
            s->cj_source = CJ_FIXED;
            s->cj_c = m->cfg.cj_fixed_c;
        } else if (m->cfg.cj_source != CJ_BOARD_RTD || (faults & FAULT_CJ) != 0u) {
            s->cj_source = CJ_ADC_DIE;
            s->cj_c = s->adc_die_c + m->cfg.cj_offset_c;
        }
        const bool open = m->loop_ohms > OPEN_LOOP_OHMS;
        s->ohms = open ? NAN : (float)m->loop_ohms;
        const double v = m->v_sensor - BIAS_TC_A * (open ? 0.0 : m->loop_ohms);
        s->microvolts = (float)(v * 1e6);
        /* Look for a broken wire at once when the reading is off scale. */
        const bool rescan = m->sat_sensor && !m->check_loop;
        if (open) faults |= FAULT_OPEN;
        else if (m->sat_sensor) faults |= FAULT_RANGE;
        else valid = tc_temperature((tc_type_t)m->cfg.tc_type, v * 1e3 + (double)m->cfg.tc_offset_uv * 1e-3,
                                    (double)s->cj_c, &t);
        m->check_loop = rescan || m->cycle % LOOP_CHECK_CYCLES == 0u || open;
    } else {
        s->cj_source = m->cfg.cj_source;
        s->cj_c = NAN;
        s->range = m->range;
        const double ohms =
            sensor_ohms(m->v_on - m->v_sensor, s_ranges[m->range].amps * (double)m->cfg.idac_trim);
        s->microvolts = (float)((m->v_on - m->v_sensor) * 1e6);
        s->ohms = isfinite(ohms) ? (float)ohms : NAN;
        if (m->sat_on || m->sat_sensor || ohms > s_ranges[m->range].max_ohms) {
            if (m->range + 1u < RANGE_COUNT) {
                m->range++;
                begin_cycle(m);
                return false; /* measure again before reporting */
            }
            faults |= FAULT_OPEN;
            s->ohms = NAN;
        } else if (ohms < 1.0) {
            faults |= FAULT_SHORT;
        } else if (m->cfg.sensor == SENSOR_RTD) {
            valid = rtd_temperature(ohms, (double)m->cfg.rtd_r0, &t);
        } else {
            const ntc_t n = {m->cfg.ntc_r0, m->cfg.ntc_beta, m->cfg.ntc_t0_c, m->cfg.sh_a, m->cfg.sh_b, m->cfg.sh_c};
            valid = ntc_temperature(&n, ohms, &t);
        }
        while (m->range > 0u && ohms < 0.8 * s_ranges[m->range - 1u].max_ohms) m->range--;
    }
    if (!valid) faults |= FAULT_RANGE;
    begin_cycle(m);
    return publish(m, now_ms, t, faults);
}

/* Store the finished conversion of the current step. */
static void take(measure_t *m, int32_t raw, ads_gain_t gain)
{
    measure_sample_t *s = &m->sample;
    const double v = ads_volts(raw, gain);
    const bool sat = ads_saturated(raw);
    switch (m->step) {
    case STEP_LOOP_ON:
    case STEP_R_ON:
        m->v_on = v;
        m->sat_on = sat;
        s->raw = raw;
        break;
    case STEP_LOOP_OFF:
        m->loop_ohms = m->sat_on || sat ? INFINITY : fmax((m->v_on - v) / BOCS_A, 0.0);
        break;
    case STEP_TC:
        s->raw = raw;
        /* fall through */
    case STEP_R_OFF:
        m->v_sensor = v;
        m->sat_sensor = sat;
        break;
    case STEP_DIE:
        s->adc_die_c = (float)(25.0 + (v - 0.1195) / 405e-6);
        break;
    case STEP_CJ_RTD: {
        double t;
        const double ohms = v / (100e-6 * (double)m->cfg.idac_trim);
        if (sat || !rtd_temperature(ohms, BOARD_RTD_R0, &t) || t < -55.0 || t > 150.0) {
            m->pending_faults |= FAULT_CJ;
        } else {
            s->cj_source = CJ_BOARD_RTD;
            s->cj_c = (float)t + m->cfg.cj_offset_c;
        }
        break;
    }
    case STEP_SUPPLY:
        if (m->monitor_dvdd) s->dvdd = (float)(v * 8.0);
        else s->avdd = (float)(v * 8.0);
        m->monitor_dvdd = !m->monitor_dvdd;
        break;
    default:
        break;
    }
}

bool measure_poll(measure_t *m, uint32_t now_ms)
{
    if ((int32_t)(now_ms - m->due_ms) < 0) return false;
    ads_status_t st;
    ads_setup_t setup;
    if (m->step == STEP_INIT) {
        st = ads_init(&m->adc, &m->port);
        if (st != ADS_OK) return adc_failed(m, now_ms, st);
        m->last_error = ADS_OK;
        begin_cycle(m);
        return false;
    }
    const uint8_t settle = setup_for(m, &setup);
    switch (m->phase) {
    case PHASE_CONFIGURE:
        st = ads_configure(&m->adc, &setup);
        if (st != ADS_OK) return adc_failed(m, now_ms, st);
        m->due_ms = now_ms + settle;
        m->phase = PHASE_SETTLE;
        return false;
    case PHASE_SETTLE:
        st = ads_start(&m->adc);
        if (st != ADS_OK) return adc_failed(m, now_ms, st);
        m->deadline_ms = now_ms + 300u;
        m->due_ms = now_ms + 2u;
        m->phase = PHASE_CONVERT;
        return false;
    default:
        break;
    }
    ads_reading_t r;
    st = ads_poll(&m->adc, &r);
    if (st != ADS_OK) return adc_failed(m, now_ms, st);
    if ((r.status_msb & ADS_ST_RESETN) == 0u) {
        /* Brown-out or ESD: every setting is gone. */
        m->pending_faults |= FAULT_ADC_RESET;
        m->step = STEP_INIT;
        return false;
    }
    if (!r.ready) {
        m->due_ms = now_ms + 2u;
        if ((int32_t)(now_ms - m->deadline_ms) >= 0) return adc_failed(m, now_ms, ADS_ERR_READBACK);
        return false;
    }
    take(m, r.raw, setup.gain);
    m->phase = PHASE_CONFIGURE;
    m->step = next_step(m, m->step);
    /* Both supplies before the first result. */
    if (m->step == STEP_DONE && m->cycle == 0u && m->monitor_dvdd) m->step = STEP_SUPPLY;
    return m->step == STEP_DONE ? finish_cycle(m, now_ms) : false;
}

float measure_trim_for(const measure_t *m, float ohms)
{
    const measure_sample_t *s = &m->sample;
    if (m->cfg.sensor == SENSOR_THERMOCOUPLE || (s->faults & (FAULT_ADC | FAULT_OPEN | FAULT_SHORT)) != 0u) return 0.0f;
    if (!isfinite(s->ohms) || !(ohms > 0.0f)) return 0.0f;
    /* The same voltage with the wanted resistance: solve sensor_ohms() for the
     * current, whose share into the bias resistors does not depend on it. */
    const double amps = s_ranges[s->range].amps;
    const double dv = (double)s->microvolts * 1e-6;
    const double trim = dv * (1.0 / (double)ohms + BIAS_LOAD_S) / (amps * (1.0 - RETURN_OHMS * BIAS_LOAD_S));
    return trim >= 0.9 && trim <= 1.1 ? (float)trim : 0.0f;
}
