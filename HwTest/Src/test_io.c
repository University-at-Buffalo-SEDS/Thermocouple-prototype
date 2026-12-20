#include "hwtest.h"

#include "usb_cdc.h"

static void pin_mode(GPIO_TypeDef *port, uint32_t pin, uint32_t mode, uint32_t pull)
{
    GPIO_InitTypeDef g = {.Pin = pin, .Mode = mode, .Pull = pull, .Speed = GPIO_SPEED_FREQ_HIGH};
    HAL_GPIO_Init(port, &g);
}

static bool level(GPIO_TypeDef *port, uint32_t pin)
{
    return HAL_GPIO_ReadPin(port, (uint16_t)pin) == GPIO_PIN_SET;
}

static void can_drive(bool high)
{
    HAL_GPIO_WritePin(CAN_RX_GPIO_Port, CAN_RX_Pin, high ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

static bool can_sense(void)
{
    return level(CAN_TX_GPIO_Port, CAN_TX_Pin);
}

/* U1 pin 1 (TXD, an input) is on PB8 and pin 4 (RXD, an output) on PB9: the
 * reverse of what FDCAN1 needs (docs/hardware-notes.md). PB9 is never driven. */
void test_can_run(void)
{
    pin_mode(CAN_TX_GPIO_Port, CAN_TX_Pin, GPIO_MODE_INPUT, GPIO_NOPULL);
    HAL_GPIO_WritePin(CAN_RX_GPIO_Port, CAN_RX_Pin, GPIO_PIN_SET);
    pin_mode(CAN_RX_GPIO_Port, CAN_RX_Pin, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL);
    spk_doing("sending 200 short pulses through U1");
    /* 2 us dominant: too short to disturb a bus for long. */
    const spk_echo_t echo = {.drive = can_drive, .sense = can_sense, .pulses = 200u, .low_us = 2u, .gap_us = 20u};
    const spk_echo_result_t r = spk_echo(&echo);
    pin_mode(CAN_RX_GPIO_Port, CAN_RX_Pin, GPIO_MODE_INPUT, GPIO_PULLUP);
    pin_mode(CAN_TX_GPIO_Port, CAN_TX_Pin, GPIO_MODE_INPUT, GPIO_PULLUP);
    const unsigned bad_high = 200u - r.recessive_ok, bad_low = 200u - r.dominant_ok;
    if (spk_check(bad_high == 0u && bad_low == 0u, "U1 echoes 200 pulses: %u recessive and %u dominant errors", bad_high,
                  bad_low)) {
        spk_warn("the transceiver works, but TXD and RXD are crossed on this board: FDCAN1 cannot use it");
    } else if (bad_low == 200u && bad_high == 0u) {
        spk_info("no echo: CANH shorted to CANL, no 3V3 at U1, or a board with the crossing corrected");
    } else if (bad_high != 0u) {
        spk_info("RXD stays low: bus held dominant, or a solder bridge at U1");
    }
}

void test_gpio_run(void)
{
    spk_doing("pulling each pin up and down, then driving one");
    static const struct { uint32_t pin; const char *name; } pins[] = {
        {GPIO_1_Pin, "GPIO_1 (PA9)"}, {GPIO_2_Pin, "GPIO_2 (PA8)"}};
    for (unsigned i = 0; i < 2u; ++i) {
        pin_mode(GPIOA, pins[i].pin, GPIO_MODE_INPUT, GPIO_PULLUP);
        spk_delay_ms(1u);
        spk_check(level(GPIOA, pins[i].pin), "%s is not shorted to GND", pins[i].name);
        pin_mode(GPIOA, pins[i].pin, GPIO_MODE_INPUT, GPIO_PULLDOWN);
        spk_delay_ms(1u);
        spk_check(!level(GPIOA, pins[i].pin), "%s is not shorted to 3V3", pins[i].name);
    }
    /* One driven high, the other with its pull-down. */
    HAL_GPIO_WritePin(GPIOA, GPIO_1_Pin, GPIO_PIN_SET);
    pin_mode(GPIOA, GPIO_1_Pin, GPIO_MODE_OUTPUT_PP, GPIO_NOPULL);
    spk_delay_ms(1u);
    spk_check(!level(GPIOA, GPIO_2_Pin), "the two pins are not shorted together");
    pin_mode(GPIOA, GPIO_1_Pin, GPIO_MODE_INPUT, GPIO_PULLDOWN);
}

void test_usb_run(void)
{
    if (!spk_check(usb_cdc_start("Thermocouple Prototype HwTest"), "USB peripheral starts")) return;
    spk_doing("waiting up to 10 s for a computer");
    const uint32_t start = HAL_GetTick();
    while (!usb_cdc_configured() && HAL_GetTick() - start < 10000u) spk_delay_ms(10u);
    const usb_cdc_stats_t s = usb_cdc_stats();
    if (spk_check(usb_cdc_configured(), "a computer enumerated the board (%lu bus resets, %lu requests)",
                  (unsigned long)s.resets, (unsigned long)s.setups))
        return;
    if (s.resets == 0u)
        spk_info("no host seen: no cable, a charge-only cable, or D+ (PA12) or the CC resistors open");
    else if (s.setups == 0u)
        spk_info("bus resets but no requests: D- (PA11) open, or D+ and D- swapped or shorted");
    else if (!s.address_set)
        spk_info("requests arrive but the replies do not: weak joint on D+ or D-, or the ESD part");
    else
        spk_info("enumeration stopped halfway: try another cable and port");
}
