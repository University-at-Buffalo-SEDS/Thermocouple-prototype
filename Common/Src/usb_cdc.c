#include "usb_cdc.h"

#include "board.h"
#include "usb_drd_fs.h"

#include <stdio.h>
#include <string.h>

#define EP0_SIZE 64u
#define BULK_SIZE 64u
#define EP_OUT 0x01u
#define EP_IN 0x81u
#define EP_NOTIFY 0x82u
#define TX_SIZE 4096u
#define RX_SIZE 2048u
#define TX_CHUNK 512u

#define W(x) (uint8_t)(x), (uint8_t)((x) >> 8)

static const uint8_t s_device[] = {
    18, 1, W(0x0200), 0x02, 0, 0, EP0_SIZE, W(0x0483), W(0x5740), W(0x0100), 1, 2, 3, 1,
};
static const uint8_t s_config[] = {
    9, 2, W(67), 2, 1, 0, 0x80, 50,                  /* bus powered, 100 mA */
    9, 4, 0, 0, 1, 0x02, 0x02, 0x01, 0,              /* CDC control, ACM, AT commands */
    5, 0x24, 0x00, W(0x0110),                        /* header */
    5, 0x24, 0x01, 0x00, 1,                          /* call management */
    4, 0x24, 0x02, 0x02,                             /* ACM: line coding and state */
    5, 0x24, 0x06, 0, 1,                             /* union */
    7, 5, EP_NOTIFY, 0x03, W(8), 16,
    9, 4, 1, 0, 2, 0x0A, 0, 0, 0,                    /* CDC data */
    7, 5, EP_OUT, 0x02, W(BULK_SIZE), 0,
    7, 5, EP_IN, 0x02, W(BULK_SIZE), 0,
};
_Static_assert(sizeof(s_config) == 67u, "configuration descriptor length");

static const char *s_product = "";
static bool s_started;
static volatile bool s_configured, s_dtr, s_suspended;
static usb_cdc_stats_t s_stats;
static uint8_t s_line_coding[7] = {0x00, 0xC2, 0x01, 0x00, 0, 0, 8}; /* 115200 8N1; ignored */

/* Control transfers */
static uint8_t s_ctl[EP0_SIZE * 2u];
static const uint8_t *s_ctl_tx;
static uint32_t s_ctl_left;
static bool s_ctl_zlp;
static enum { CTL_IDLE, CTL_DATA_IN, CTL_LINE_CODING } s_ctl_state;

/* Data: main loop and interrupt each own one end of a ring. */
static uint8_t s_tx[TX_SIZE], s_rx[RX_SIZE], s_out[BULK_SIZE];
static volatile uint32_t s_tx_wr, s_tx_rd, s_rx_wr, s_rx_rd;
static volatile uint32_t s_tx_active; /* bytes in flight */
static volatile bool s_tx_busy, s_tx_zlp, s_rx_paused;

static void ctl_send(PCD_HandleTypeDef *h, const uint8_t *data, uint32_t len, uint32_t wanted)
{
    if (len > wanted) len = wanted;
    s_ctl_zlp = len < wanted && len != 0u && len % EP0_SIZE == 0u;
    s_ctl_tx = data;
    s_ctl_left = len;
    s_ctl_state = CTL_DATA_IN;
    const uint32_t n = len < EP0_SIZE ? len : EP0_SIZE;
    (void)HAL_PCD_EP_Transmit(h, 0x00u, (uint8_t *)(uintptr_t)s_ctl_tx, n);
    s_ctl_tx += n;
    s_ctl_left -= n;
}

static void ctl_ack(PCD_HandleTypeDef *h)
{
    s_ctl_state = CTL_IDLE;
    (void)HAL_PCD_EP_Transmit(h, 0x00u, NULL, 0u);
}

static void ctl_stall(PCD_HandleTypeDef *h)
{
    s_ctl_state = CTL_IDLE;
    (void)HAL_PCD_EP_SetStall(h, 0x80u);
    (void)HAL_PCD_EP_SetStall(h, 0x00u);
}

static void send_string(PCD_HandleTypeDef *h, uint8_t index, uint32_t wanted)
{
    char text[48];
    switch (index) {
    case 0:
        s_ctl[0] = 4u; s_ctl[1] = 3u; s_ctl[2] = 0x09u; s_ctl[3] = 0x04u;
        ctl_send(h, s_ctl, 4u, wanted);
        return;
    case 1: (void)snprintf(text, sizeof(text), "UB SEDS"); break;
    case 2: (void)snprintf(text, sizeof(text), "%s", s_product); break;
    case 3:
        (void)snprintf(text, sizeof(text), "%08lX%08lX%08lX", (unsigned long)board_uid(2), (unsigned long)board_uid(1),
                       (unsigned long)board_uid(0));
        break;
    default: ctl_stall(h); return;
    }
    uint32_t n = 2u;
    for (const char *c = text; *c != '\0' && n + 2u <= sizeof(s_ctl); ++c) {
        s_ctl[n++] = (uint8_t)*c;
        s_ctl[n++] = 0u;
    }
    s_ctl[0] = (uint8_t)n;
    s_ctl[1] = 3u;
    ctl_send(h, s_ctl, n, wanted);
}

static void arm_out(PCD_HandleTypeDef *h)
{
    (void)HAL_PCD_EP_Receive(h, EP_OUT, s_out, BULK_SIZE);
}

static void set_configuration(PCD_HandleTypeDef *h, uint8_t value)
{
    (void)HAL_PCD_EP_Close(h, EP_OUT);
    (void)HAL_PCD_EP_Close(h, EP_IN);
    (void)HAL_PCD_EP_Close(h, EP_NOTIFY);
    s_configured = value == 1u;
    s_dtr = false;
    s_tx_rd = s_tx_wr;
    s_tx_busy = s_tx_zlp = s_rx_paused = false;
    if (!s_configured) return;
    (void)HAL_PCD_EP_Open(h, EP_OUT, BULK_SIZE, EP_TYPE_BULK);
    (void)HAL_PCD_EP_Open(h, EP_IN, BULK_SIZE, EP_TYPE_BULK);
    (void)HAL_PCD_EP_Open(h, EP_NOTIFY, 8u, EP_TYPE_INTR);
    arm_out(h);
}

void HAL_PCD_ResetCallback(PCD_HandleTypeDef *h)
{
    s_stats.resets++;
    s_configured = s_dtr = s_suspended = false;
    s_ctl_state = CTL_IDLE;
    (void)HAL_PCD_EP_Open(h, 0x00u, EP0_SIZE, EP_TYPE_CTRL);
    (void)HAL_PCD_EP_Open(h, 0x80u, EP0_SIZE, EP_TYPE_CTRL);
}

static void standard_request(PCD_HandleTypeDef *h, uint8_t type, uint8_t req, uint16_t value, uint16_t index,
                             uint16_t length)
{
    static uint8_t reply[2];
    const uint8_t recipient = type & 0x1Fu;
    switch (req) {
    case 0x00: /* GET_STATUS */
        reply[0] = reply[1] = 0u;
        if (recipient == 2u) {
            const PCD_EPTypeDef *ep = (index & 0x80u) ? &h->IN_ep[index & 7u] : &h->OUT_ep[index & 7u];
            reply[0] = ep->is_stall != 0u;
        }
        ctl_send(h, reply, 2u, length);
        return;
    case 0x01: /* CLEAR_FEATURE */
    case 0x03: /* SET_FEATURE */
        if (recipient == 2u && value == 0u && (index & 0x7Fu) != 0u) {
            if (req == 1u) (void)HAL_PCD_EP_ClrStall(h, (uint8_t)index);
            else (void)HAL_PCD_EP_SetStall(h, (uint8_t)index);
        }
        ctl_ack(h);
        return;
    case 0x05: /* SET_ADDRESS: the HAL applies it after the status stage */
        s_stats.address_set = true;
        (void)HAL_PCD_SetAddress(h, (uint8_t)(value & 0x7Fu));
        ctl_ack(h);
        return;
    case 0x06: /* GET_DESCRIPTOR */
        if (value >> 8 == 1u) ctl_send(h, s_device, sizeof(s_device), length);
        else if (value >> 8 == 2u) ctl_send(h, s_config, sizeof(s_config), length);
        else if (value >> 8 == 3u) send_string(h, (uint8_t)value, length);
        else ctl_stall(h);
        return;
    case 0x08: /* GET_CONFIGURATION */
        reply[0] = s_configured ? 1u : 0u;
        ctl_send(h, reply, 1u, length);
        return;
    case 0x09: /* SET_CONFIGURATION */
        if (value > 1u) {
            ctl_stall(h);
            return;
        }
        set_configuration(h, (uint8_t)value);
        ctl_ack(h);
        return;
    case 0x0A: /* GET_INTERFACE */
        reply[0] = 0u;
        ctl_send(h, reply, 1u, length);
        return;
    case 0x0B: /* SET_INTERFACE */
        if (value == 0u) ctl_ack(h);
        else ctl_stall(h);
        return;
    default:
        ctl_stall(h);
        return;
    }
}

void HAL_PCD_SetupStageCallback(PCD_HandleTypeDef *h)
{
    uint8_t s[8];
    memcpy(s, h->Setup, sizeof(s));
    const uint16_t value = (uint16_t)(s[2] | (s[3] << 8)), index = (uint16_t)(s[4] | (s[5] << 8));
    const uint16_t length = (uint16_t)(s[6] | (s[7] << 8));
    s_stats.setups++;
    if ((s[0] & 0x60u) == 0u) {
        standard_request(h, s[0], s[1], value, index, length);
    } else if ((s[0] & 0x60u) == 0x20u && s[1] == 0x20u && length == sizeof(s_line_coding)) {
        s_ctl_state = CTL_LINE_CODING;
        (void)HAL_PCD_EP_Receive(h, 0x00u, s_ctl, length);
    } else if ((s[0] & 0x60u) == 0x20u && s[1] == 0x21u) {
        ctl_send(h, s_line_coding, sizeof(s_line_coding), length);
    } else if ((s[0] & 0x60u) == 0x20u && s[1] == 0x22u) {
        s_dtr = (value & 1u) != 0u;
        if (!s_dtr) s_tx_rd = s_tx_busy ? s_tx_rd : s_tx_wr;
        ctl_ack(h);
    } else if ((s[0] & 0x60u) == 0x20u && s[1] == 0x23u) { /* SEND_BREAK */
        ctl_ack(h);
    } else {
        ctl_stall(h);
    }
}

void HAL_PCD_DataOutStageCallback(PCD_HandleTypeDef *h, uint8_t epnum)
{
    if (epnum == 0u) {
        if (s_ctl_state == CTL_LINE_CODING) {
            memcpy(s_line_coding, s_ctl, sizeof(s_line_coding));
            ctl_ack(h);
        }
        return;
    }
    const uint32_t n = HAL_PCD_EP_GetRxCount(h, EP_OUT);
    uint32_t wr = s_rx_wr;
    for (uint32_t i = 0; i < n; ++i) {
        s_rx[wr] = s_out[i];
        wr = (wr + 1u) % RX_SIZE;
    }
    s_rx_wr = wr;
    /* Without room for a full packet the host is NAKed until the main loop reads. */
    if ((s_rx_rd + RX_SIZE - 1u - wr) % RX_SIZE >= BULK_SIZE) arm_out(h);
    else s_rx_paused = true;
}

static void tx_next(PCD_HandleTypeDef *h)
{
    const uint32_t rd = s_tx_rd, wr = s_tx_wr;
    uint32_t n = (wr >= rd ? wr : TX_SIZE) - rd;
    if (n > TX_CHUNK) n = TX_CHUNK;
    if (n == 0u && !s_tx_zlp) {
        s_tx_busy = false;
        return;
    }
    s_tx_busy = true;
    s_tx_active = n;
    s_tx_zlp = n != 0u && n % BULK_SIZE == 0u; /* ends a transfer made of full packets */
    (void)HAL_PCD_EP_Transmit(h, EP_IN, &s_tx[rd], n);
}

void HAL_PCD_DataInStageCallback(PCD_HandleTypeDef *h, uint8_t epnum)
{
    if (epnum == 0u) {
        if (s_ctl_state != CTL_DATA_IN) return;
        if (s_ctl_left != 0u || s_ctl_zlp) {
            const uint32_t n = s_ctl_left < EP0_SIZE ? s_ctl_left : EP0_SIZE;
            if (n == 0u) s_ctl_zlp = false;
            (void)HAL_PCD_EP_Transmit(h, 0x00u, (uint8_t *)(uintptr_t)s_ctl_tx, n);
            s_ctl_tx += n;
            s_ctl_left -= n;
        } else {
            s_ctl_state = CTL_IDLE;
            (void)HAL_PCD_EP_Receive(h, 0x00u, NULL, 0u); /* status stage */
        }
    } else if (epnum == (EP_IN & 0x7Fu)) {
        s_tx_rd = (s_tx_rd + s_tx_active) % TX_SIZE;
        tx_next(h);
    }
}

void HAL_PCD_SuspendCallback(PCD_HandleTypeDef *h)
{
    (void)h;
    s_suspended = true; /* cable pulled or host asleep: stop queueing data */
}

void HAL_PCD_ResumeCallback(PCD_HandleTypeDef *h)
{
    (void)h;
    s_suspended = false;
}

bool usb_cdc_start(const char *product)
{
    s_product = product;
    const uint32_t errors = g_board.mx_errors;
    MX_USB_DRD_FS_PCD_Init();
    if (g_board.mx_errors != errors) return false;
    /* Packet memory: 64 bytes of buffer descriptors, then one buffer each. */
    PCD_HandleTypeDef *h = &hpcd_USB_DRD_FS;
    (void)HAL_PCDEx_PMAConfig(h, 0x00u, PCD_SNG_BUF, 0x40u);
    (void)HAL_PCDEx_PMAConfig(h, 0x80u, PCD_SNG_BUF, 0x80u);
    (void)HAL_PCDEx_PMAConfig(h, EP_IN, PCD_SNG_BUF, 0xC0u);
    (void)HAL_PCDEx_PMAConfig(h, EP_OUT, PCD_SNG_BUF, 0x100u);
    (void)HAL_PCDEx_PMAConfig(h, EP_NOTIFY, PCD_SNG_BUF, 0x140u);
    s_started = HAL_PCD_Start(h) == HAL_OK;
    return s_started;
}

void usb_cdc_poll(void)
{
    if (!s_started || !s_configured) return;
    HAL_NVIC_DisableIRQ(USB_IRQn);
    if (!s_tx_busy && s_tx_rd != s_tx_wr) tx_next(&hpcd_USB_DRD_FS);
    if (s_rx_paused && (s_rx_rd + RX_SIZE - 1u - s_rx_wr) % RX_SIZE >= BULK_SIZE) {
        s_rx_paused = false;
        arm_out(&hpcd_USB_DRD_FS);
    }
    HAL_NVIC_EnableIRQ(USB_IRQn);
}

bool usb_cdc_configured(void) { return s_configured; }
bool usb_cdc_open(void) { return s_configured && s_dtr && !s_suspended; }
usb_cdc_stats_t usb_cdc_stats(void) { return s_stats; }

bool usb_cdc_write(const uint8_t *data, size_t len)
{
    if (!usb_cdc_open()) return false;
    uint32_t wr = s_tx_wr;
    if (len > (s_tx_rd + TX_SIZE - 1u - wr) % TX_SIZE) return false;
    for (size_t i = 0; i < len; ++i) {
        s_tx[wr] = data[i];
        wr = (wr + 1u) % TX_SIZE;
    }
    s_tx_wr = wr;
    usb_cdc_poll();
    return true;
}

size_t usb_cdc_read(uint8_t *data, size_t max)
{
    size_t n = 0;
    uint32_t rd = s_rx_rd;
    while (n < max && rd != s_rx_wr) {
        data[n++] = s_rx[rd];
        rd = (rd + 1u) % RX_SIZE;
    }
    s_rx_rd = rd;
    return n;
}
