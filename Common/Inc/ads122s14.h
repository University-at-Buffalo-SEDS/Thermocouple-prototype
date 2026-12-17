#pragma once
/* ADS122S14 24-bit ADC, 4-wire SPI mode 1 (TI SBASAI9). Pure C over two port
 * functions, so the host tests run it against a simulated device. Every frame
 * carries STATUS and CRC-8 in both directions once ads_init() has run. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    ADS_DEVICE_ID = 0x00,
    ADS_REVISION_ID = 0x01,
    ADS_STATUS_MSB = 0x02,
    ADS_STATUS_LSB = 0x03,
    ADS_CONVERSION_CTRL = 0x04,
    ADS_DEVICE_CFG = 0x05,
    ADS_DATA_RATE_CFG = 0x06,
    ADS_MUX_CFG = 0x07,
    ADS_GAIN_CFG = 0x08,
    ADS_REFERENCE_CFG = 0x09,
    ADS_DIGITAL_CFG = 0x0A,
    ADS_GPIO_CFG = 0x0B,
    ADS_GPIO_DATA_OUTPUT = 0x0C,
    ADS_IDAC_MAG_CFG = 0x0D,
    ADS_IDAC_MUX_CFG = 0x0E,
    ADS_REG_MAP_CRC = 0x0F,
    ADS_REG_COUNT = 0x10,
};

/* STATUS_MSB. All but RDY are active low. */
#define ADS_ST_RESETN 0x80u
#define ADS_ST_AVDD_UVN 0x40u
#define ADS_ST_REF_UVN 0x20u
#define ADS_ST_SPI_CRCN 0x10u
#define ADS_ST_REG_CRCN 0x08u
#define ADS_ST_MEMN 0x04u
#define ADS_ST_REG_WRN 0x02u
#define ADS_ST_DRDY 0x01u

typedef enum {
    ADS_GAIN_0P5, ADS_GAIN_1, ADS_GAIN_2, ADS_GAIN_4, ADS_GAIN_5, ADS_GAIN_8, ADS_GAIN_10, ADS_GAIN_16,
    ADS_GAIN_20, ADS_GAIN_32, ADS_GAIN_50, ADS_GAIN_64, ADS_GAIN_100, ADS_GAIN_128, ADS_GAIN_200, ADS_GAIN_256,
} ads_gain_t;
typedef enum {
    ADS_MON_NONE, ADS_MON_SHORT, ADS_MON_TEMP, ADS_MON_EXT_REF, ADS_MON_AVDD, ADS_MON_DVDD,
} ads_monitor_t;
typedef enum { ADS_BOCS_OFF, ADS_BOCS_0U2, ADS_BOCS_1U, ADS_BOCS_10U } ads_bocs_t;
typedef enum { ADS_IDAC_OFF, ADS_IDAC_1U, ADS_IDAC_10U, ADS_IDAC_100U } ads_idac_t;
typedef enum { ADS_RATE_25SPS = 6, ADS_RATE_20SPS = 7, ADS_RATE_FAST = 4 /* OSR 512: 62.5 SPS at 32 kHz */ } ads_rate_t;

#define ADS_VREF 1.25

/* One conversion, with everything that has to be set up for it. */
typedef struct {
    uint8_t ainp, ainn; /* 0..7 */
    ads_gain_t gain;
    ads_monitor_t monitor;
    ads_bocs_t bocs;
    ads_rate_t rate;
    bool chop;             /* global chop: no offset, twice the time; not with bocs */
    ads_idac_t idac;
    uint8_t idac_ain;      /* the input the IDAC drives */
    uint8_t low_ain;       /* 4..7: this input's GPIO driven to GND (current return); 0 none */
} ads_setup_t;

typedef struct {
    /* One frame with CS low. False on a bus error. */
    bool (*transfer)(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len);
    void (*delay_us)(void *ctx, uint32_t us);
    void *ctx;
} ads_port_t;

typedef struct {
    ads_port_t port;
    bool framed; /* STATUS and CRC are enabled in the device */
    bool unread; /* a result arrived during a register access */
    uint32_t frames, crc_errors, bus_errors, resets;
    uint8_t status_msb, status_lsb;
    uint8_t device_id, revision;
} ads_t;

typedef enum {
    ADS_OK = 0,
    ADS_ERR_BUS,     /* SPI peripheral error */
    ADS_ERR_ID,      /* nothing, or another part, answers */
    ADS_ERR_CRC,     /* reply damaged */
    ADS_ERR_READBACK /* a register did not take its value */
} ads_status_t;

typedef struct {
    bool ready;
    int32_t raw;
    uint8_t status_msb, status_lsb;
} ads_reading_t;

uint8_t ads_crc8(const uint8_t *data, size_t len);
const char *ads_status_name(ads_status_t s);
double ads_gain_value(ads_gain_t g);
/* Input voltage of a conversion; the supply monitors divide by 8 outside. */
double ads_volts(int32_t raw, ads_gain_t g);
bool ads_saturated(int32_t raw);

/* Reset, check the ID, enable STATUS and CRC, read the settings back. */
ads_status_t ads_init(ads_t *a, const ads_port_t *port);
ads_status_t ads_read_reg(ads_t *a, uint8_t reg, uint8_t *value);
ads_status_t ads_write_reg(ads_t *a, uint8_t reg, uint8_t value);
/* Program the setup and check it by reading it back. The currents flow from
 * here on, so let the inputs settle before ads_start(). */
ads_status_t ads_configure(ads_t *a, const ads_setup_t *s);
/* Start one conversion. */
ads_status_t ads_start(ads_t *a);
/* Poll: reads the conversion frame; ready when it holds the new result. */
ads_status_t ads_poll(ads_t *a, ads_reading_t *r);
