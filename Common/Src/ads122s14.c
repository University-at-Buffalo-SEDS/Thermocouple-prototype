#include "ads122s14.h"

#include <string.h>

#define CMD_READ 0x40u
#define CMD_WRITE 0x80u
#define CTRL_RESET 0x58u
#define CTRL_START 0x02u
#define DIGITAL_FRAMED 0x30u /* SPI_CRC_EN | STATUS_EN */
#define ID_24BIT 0x0Bu

uint8_t ads_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0xFFu;
    while (len-- != 0u) {
        crc ^= *data++;
        for (unsigned b = 0; b < 8u; ++b) crc = (uint8_t)((crc & 0x80u) ? ((unsigned)crc << 1) ^ 0x07u : (unsigned)crc << 1);
    }
    return crc;
}

const char *ads_status_name(ads_status_t s)
{
    static const char *const names[] = {"ok", "SPI error", "no ADS122S14 answers", "CRC error", "register readback"};
    return (unsigned)s < sizeof(names) / sizeof(names[0]) ? names[s] : "?";
}

double ads_gain_value(ads_gain_t g)
{
    static const double v[16] = {0.5, 1, 2, 4, 5, 8, 10, 16, 20, 32, 50, 64, 100, 128, 200, 256};
    return v[(unsigned)g & 15u];
}

double ads_volts(int32_t raw, ads_gain_t g)
{
    return (double)raw * ADS_VREF / ads_gain_value(g) / 8388608.0;
}

bool ads_saturated(int32_t raw)
{
    return raw >= 0x7FFFFF || raw <= -0x800000;
}

/* One frame. Unframed (after reset): 24 bits, reply starts at rx[0].
 * Framed: STATUS(2) data(3) CRC(1) back; 3 pad bytes, command(2), CRC out. */
static ads_status_t frame(ads_t *a, uint8_t c0, uint8_t c1, uint8_t data[3])
{
    uint8_t tx[6] = {0}, rx[6] = {0};
    a->frames++;
    if (!a->framed) {
        /* The command is the last two bytes before CS rises. */
        tx[1] = c0;
        tx[2] = c1;
        if (!a->port.transfer(a->port.ctx, tx, rx, 3u)) {
            a->bus_errors++;
            return ADS_ERR_BUS;
        }
        if (data) memcpy(data, rx, 3u);
        return ADS_OK;
    }
    tx[3] = c0;
    tx[4] = c1;
    tx[5] = ads_crc8(&tx[3], 2u);
    if (!a->port.transfer(a->port.ctx, tx, rx, 6u)) {
        a->bus_errors++;
        return ADS_ERR_BUS;
    }
    if (ads_crc8(rx, 5u) != rx[5]) {
        a->crc_errors++;
        return ADS_ERR_CRC;
    }
    a->status_msb = rx[0];
    a->status_lsb = rx[1];
    if ((rx[0] & ADS_ST_DRDY) != 0u) a->unread = true; /* shown in one frame only */
    if (data) memcpy(data, &rx[2], 3u);
    return ADS_OK;
}

ads_status_t ads_read_reg(ads_t *a, uint8_t reg, uint8_t *value)
{
    uint8_t d[3];
    ads_status_t st = frame(a, (uint8_t)(CMD_READ | reg), 0u, NULL);
    if (st == ADS_OK) st = frame(a, 0u, 0u, d);
    if (st != ADS_OK) return st;
    if (d[1] != reg) return ADS_ERR_ID; /* the address is echoed */
    *value = d[0];
    return ADS_OK;
}

ads_status_t ads_write_reg(ads_t *a, uint8_t reg, uint8_t value)
{
    return frame(a, (uint8_t)(CMD_WRITE | reg), value, NULL);
}

static ads_status_t write_checked(ads_t *a, uint8_t reg, uint8_t value)
{
    uint8_t back = 0u;
    ads_status_t st = ads_write_reg(a, reg, value);
    if (st == ADS_OK) st = ads_read_reg(a, reg, &back);
    if (st == ADS_OK && back != value) st = ADS_ERR_READBACK;
    return st;
}

ads_status_t ads_init(ads_t *a, const ads_port_t *port)
{
    const uint32_t frames = a->frames, crc = a->crc_errors, bus = a->bus_errors, resets = a->resets;
    memset(a, 0, sizeof(*a));
    a->port = *port;
    a->frames = frames;
    a->crc_errors = crc;
    a->bus_errors = bus;
    a->resets = resets + 1u;

    /* The device may be framed (MCU reset) or not (power-up). A reset command
     * in the other format is ignored, so send both. */
    a->framed = true;
    (void)ads_write_reg(a, ADS_CONVERSION_CTRL, CTRL_RESET);
    a->crc_errors = crc;
    a->port.delay_us(a->port.ctx, 600u);
    a->framed = false;
    ads_status_t st = ads_write_reg(a, ADS_CONVERSION_CTRL, CTRL_RESET);
    if (st != ADS_OK) return st;
    a->port.delay_us(a->port.ctx, 600u);

    st = ads_read_reg(a, ADS_DEVICE_ID, &a->device_id);
    if (st != ADS_OK) return st;
    if ((a->device_id & 0x0Fu) != ID_24BIT) return ADS_ERR_ID;
    st = ads_write_reg(a, ADS_DIGITAL_CFG, DIGITAL_FRAMED);
    if (st != ADS_OK) return st;
    a->framed = true;
    uint8_t v;
    st = ads_read_reg(a, ADS_DIGITAL_CFG, &v);
    if (st == ADS_OK && v != DIGITAL_FRAMED) st = ADS_ERR_READBACK;
    if (st == ADS_OK) st = ads_read_reg(a, ADS_REVISION_ID, &a->revision);
    /* Clear the power-up flags, so a later RESETn = 0 means an unexpected reset. */
    if (st == ADS_OK)
        st = ads_write_reg(a, ADS_STATUS_MSB, ADS_ST_RESETN | ADS_ST_AVDD_UVN | ADS_ST_REF_UVN | ADS_ST_REG_CRCN);
    return st;
}

ads_status_t ads_configure(ads_t *a, const ads_setup_t *s)
{
    /* IUNIT (bit 7 of IDAC_MUX) 1 or 10 uA, times I1MAG 1 (1x) or 2 (10x). */
    static const uint8_t mag[] = {0u, 1u, 1u, 2u};
    static const uint8_t unit[] = {0u, 0u, 0x80u, 0x80u};
    const bool idac = s->idac != ADS_IDAC_OFF;
    const struct { uint8_t reg, value; } cfg[] = {
        {ADS_DEVICE_CFG, (uint8_t)(((unsigned)s->bocs << 4) | 0x04u)}, /* 32 kHz modulator, single shot */
        {ADS_DATA_RATE_CFG, (uint8_t)((s->chop ? 0x08u : 0u) | (unsigned)s->rate)},
        {ADS_MUX_CFG, (uint8_t)((s->ainp << 4) | s->ainn)},
        {ADS_GAIN_CFG, (uint8_t)(((unsigned)s->monitor << 4) | (unsigned)s->gain)},
        {ADS_REFERENCE_CFG, 0u}, /* internal 1.25 V */
        {ADS_GPIO_DATA_OUTPUT, 0u},
        {ADS_GPIO_CFG, (uint8_t)(s->low_ain >= 4u ? 2u << (2u * (s->low_ain - 4u)) : 0u)},
        {ADS_IDAC_MAG_CFG, mag[s->idac]},
        {ADS_IDAC_MUX_CFG, (uint8_t)(unit[s->idac] | 0x10u | (idac ? s->idac_ain : 0u))},
    };
    for (unsigned i = 0; i < sizeof(cfg) / sizeof(cfg[0]); ++i) {
        const ads_status_t st = write_checked(a, cfg[i].reg, cfg[i].value);
        if (st != ADS_OK) return st;
    }
    return ADS_OK;
}

ads_status_t ads_start(ads_t *a)
{
    const ads_status_t st = ads_write_reg(a, ADS_CONVERSION_CTRL, CTRL_START);
    a->unread = false;
    return st;
}

ads_status_t ads_poll(ads_t *a, ads_reading_t *r)
{
    uint8_t d[3];
    const ads_status_t st = frame(a, 0u, 0u, d);
    if (st != ADS_OK) return st;
    r->status_msb = a->status_msb;
    r->status_lsb = a->status_lsb;
    r->ready = a->unread;
    a->unread = false;
    r->raw = (int32_t)((uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8) >> 8;
    return ADS_OK;
}
