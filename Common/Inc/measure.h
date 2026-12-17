#pragma once
/* Measurement cycle: drives the ADS122S14 and turns readings into a
 * temperature. Non-blocking, pure C (tests/test_measure.py runs it against a
 * simulated ADC and board).
 *
 * The sensor terminals carry bias resistors: IN_P 1M to 3V3 and 2M to GND,
 * IN_N 2M to GND. They push current through the sensor, so:
 *  - resistance (RTD, thermistor) is measured with the excitation current on
 *    and off; the difference holds neither bias current nor ADC offset.
 *  - the thermocouple loop resistance is measured the same way with the
 *    burn-out currents, and the voltage the bias drops in it is removed. */
#include "ads122s14.h"
#include "tc_config.h"

enum {
    FAULT_ADC = 1u << 0,        /* the ADC does not answer or answers wrongly */
    FAULT_OPEN = 1u << 1,       /* nothing, or a broken wire, at the terminals */
    FAULT_SHORT = 1u << 2,      /* RTD/thermistor below 1 ohm */
    FAULT_RANGE = 1u << 3,      /* outside what the sensor type can give */
    FAULT_CJ = 1u << 4,         /* board RTD unusable: the ADC die sensor is used instead */
    FAULT_SUPPLY = 1u << 5,     /* ADC supply outside 3.0..3.6 V */
    FAULT_ADC_RESET = 1u << 6,  /* the ADC reset itself; it was set up again */
};
/* The temperature is not valid with any of these. */
#define FAULT_NO_VALUE (FAULT_ADC | FAULT_OPEN | FAULT_SHORT | FAULT_RANGE)

typedef struct {
    uint32_t seq;
    uint32_t t_ms;
    uint32_t faults;
    uint8_t sensor, tc_type, cj_source; /* what was really used */
    uint8_t range;                      /* resistance range 0..3 */
    float temp_c;        /* NAN without a valid value */
    float microvolts;    /* at the sensor, without corrections from the settings */
    float ohms;          /* the sensor; for a thermocouple its loop resistance */
    float cj_c;
    float adc_die_c;
    float avdd, dvdd;
    int32_t raw;
} measure_sample_t;

typedef struct {
    ads_t adc;
    ads_port_t port;
    tc_config_t cfg;
    uint8_t step;        /* measure.c */
    uint8_t phase;
    uint32_t due_ms;
    uint32_t deadline_ms;
    uint32_t cycle;
    uint8_t range;
    bool check_loop;
    bool monitor_dvdd;
    double v_on, v_sensor, loop_ohms;
    bool sat_on, sat_sensor;
    double average;
    uint32_t averaged;
    uint32_t pending_faults;
    ads_status_t last_error;
    measure_sample_t sample;
} measure_t;

void measure_init(measure_t *m, const ads_port_t *port, const tc_config_t *cfg, uint32_t now_ms);
void measure_configure(measure_t *m, const tc_config_t *cfg, uint32_t now_ms);
/* Call often. True when m->sample holds a new reading. */
bool measure_poll(measure_t *m, uint32_t now_ms);
/* idac_trim that makes the last resistance reading equal `ohms`; 0 when there
 * is no valid reading or the result is not plausible. */
float measure_trim_for(const measure_t *m, float ohms);
