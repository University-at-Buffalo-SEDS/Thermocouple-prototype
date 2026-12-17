#pragma once
/* Settings: defaults, limits and the fixed wire/flash layout
 * (docs/protocol.md, "CONFIG"). Pure C, host tested. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TC_CONFIG_VERSION 1u
#define TC_CONFIG_WIRE_SIZE 64u

typedef enum { SENSOR_THERMOCOUPLE, SENSOR_RTD, SENSOR_THERMISTOR, SENSOR_COUNT } sensor_kind_t;
typedef enum { CJ_ADC_DIE, CJ_BOARD_RTD, CJ_FIXED, CJ_SOURCE_COUNT } cj_source_t;

typedef struct {
    uint8_t sensor;        /* sensor_kind_t */
    uint8_t tc_type;       /* tc_type_t: B E J K N R S T */
    uint8_t cj_source;     /* cj_source_t */
    uint8_t backup_inputs; /* 1: AIN4/AIN6 instead of AIN5/AIN7 */
    uint8_t average;       /* 1..64 readings */
    uint16_t report_ms;    /* 50..10000: SAMPLE period; 0 = every reading */
    float rtd_r0;          /* ohm at 0 degC */
    float ntc_r0, ntc_beta, ntc_t0_c;
    float sh_a, sh_b, sh_c; /* Steinhart-Hart; sh_a = 0 uses Beta */
    float cj_offset_c;     /* added to the cold-junction temperature */
    float cj_fixed_c;
    float tc_offset_uv;    /* added to the thermocouple voltage */
    float idac_trim;       /* real excitation current / nominal */
    float offset_c;        /* added to the result */
} tc_config_t;

typedef enum {
    TC_CONFIG_OK = 0, TC_CONFIG_BAD_SIZE, TC_CONFIG_BAD_VERSION, TC_CONFIG_BAD_CRC, TC_CONFIG_BAD_VALUE
} tc_config_status_t;

void tc_config_defaults(tc_config_t *c);
tc_config_status_t tc_config_validate(const tc_config_t *c);
void tc_config_encode(const tc_config_t *c, uint8_t out[TC_CONFIG_WIRE_SIZE]);
tc_config_status_t tc_config_decode(const uint8_t *in, size_t len, tc_config_t *c);
