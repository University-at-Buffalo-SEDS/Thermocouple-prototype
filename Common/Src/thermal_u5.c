/* STM32U535 thermal pieces: see thermal_u5.h. */
#include "thermal_u5.h"

int16_t thermal_u5_dc(uint32_t vref_raw, uint32_t ts_raw, uint16_t vrefint_cal, uint16_t ts_cal1,
                      uint16_t ts_cal2)
{
    if (vref_raw == 0u || vref_raw > 0x3FFFu || ts_raw > 0x3FFFu || vrefint_cal == 0u || ts_cal2 <= ts_cal1)
        return THERMAL_U5_UNREADABLE;
    /* VDDA = 3.0 V * vrefint_cal / vref_raw must be within 1.62 to 3.6 V. */
    if (vref_raw * 5u < (uint32_t)vrefint_cal * 4u || vref_raw * 162u > (uint32_t)vrefint_cal * 300u)
        return THERMAL_U5_UNREADABLE;
    /* The sensor reading as it would be at 3.0 V is ts_raw * vrefint_cal /
     * vref_raw; 30 C at ts_cal1, 130 C at ts_cal2. */
    const int64_t num = (int64_t)ts_raw * vrefint_cal - (int64_t)ts_cal1 * vref_raw;
    const int64_t den = (int64_t)(ts_cal2 - ts_cal1) * vref_raw;
    const int64_t half = num >= 0 ? den / 2 : -den / 2;
    const int64_t dc = 300 + (num * 1000 + half) / den;
    if (dc <= -1000 || dc >= 2500) return THERMAL_U5_UNREADABLE; /* not a chip temperature */
    return (int16_t)dc;
}

#ifndef THERMAL_U5_HOST_TEST
#include "stm32u5xx.h"

#define WAIT_LOOPS 100000u
#define TS_CAL1 0x0BFA0710u
#define TS_CAL2 0x0BFA0742u
#define VREFINT_CAL 0x0BFA07A5u /* odd: read by bytes */

static uint16_t u16_at(uint32_t addr)
{
    const volatile uint8_t *p = (const volatile uint8_t *)addr;
    return (uint16_t)(p[0] | (p[1] << 8));
}

void thermal_u5_calibration(uint16_t *vrefint_cal, uint16_t *ts_cal1, uint16_t *ts_cal2)
{
    *vrefint_cal = u16_at(VREFINT_CAL);
    *ts_cal1 = u16_at(TS_CAL1);
    *ts_cal2 = u16_at(TS_CAL2);
}

bool thermal_u5_take_marker(void)
{
    const uint32_t apb3 = RCC->APB3ENR;
    RCC->APB3ENR = apb3 | RCC_APB3ENR_RTCAPBEN;
    (void)RCC->APB3ENR;
    const bool set = TAMP->BKP31R == THERMAL_U5_MARKER;
    if (set) {
        const uint32_t ahb3 = RCC->AHB3ENR;
        RCC->AHB3ENR = ahb3 | RCC_AHB3ENR_PWREN;
        (void)RCC->AHB3ENR;
        const uint32_t dbpr = PWR->DBPR;
        PWR->DBPR = PWR_DBPR_DBP;
        for (uint32_t i = 0u; i < WAIT_LOOPS && (PWR->DBPR & PWR_DBPR_DBP) == 0u; ++i) {
        }
        TAMP->BKP31R = 0u;
        PWR->DBPR = dbpr;
        RCC->AHB3ENR = ahb3;
    }
    RCC->APB3ENR = apb3; /* as found, for the application's own setup */
    return set;
}

void thermal_u5_power_down(void)
{
    __disable_irq();
    RCC->AHB3ENR |= RCC_AHB3ENR_PWREN;
    RCC->APB3ENR |= RCC_APB3ENR_RTCAPBEN;
    (void)RCC->APB3ENR;
    PWR->DBPR = PWR_DBPR_DBP;
    for (uint32_t i = 0u; i < WAIT_LOOPS && (PWR->DBPR & PWR_DBPR_DBP) == 0u; ++i) {
    }
    TAMP->BKP31R = THERMAL_U5_MARKER;
    /* The watchdog starts the chip again. Start it if nothing did (a start
     * command does nothing to a running one) and give it about 4 s either way:
     * LSI 32 kHz / 64 = 2 ms a count, 2000 counts, no window (the
     * application's own setting). Writing WINR also reloads the counter. */
    IWDG->KR = 0xCCCCu;
    IWDG->KR = 0x5555u;
    IWDG->PR = 4u;
    IWDG->RLR = 2000u;
    for (uint32_t i = 0u; i < WAIT_LOOPS && (IWDG->SR & (IWDG_SR_PVU | IWDG_SR_RVU)) != 0u; ++i) {
    }
    IWDG->WINR = 0x0FFFu;
    for (uint32_t i = 0u; i < WAIT_LOOPS && (IWDG->SR & IWDG_SR_WVU) != 0u; ++i) {
    }
    IWDG->KR = 0xAAAAu;
    /* Standby: nothing may be pending, or WFI returns at once. */
    SysTick->CTRL = 0u;
    for (uint32_t i = 0u; i < sizeof(NVIC->ICER) / sizeof(NVIC->ICER[0]); ++i) {
        NVIC->ICER[i] = 0xFFFFFFFFu;
        NVIC->ICPR[i] = 0xFFFFFFFFu;
    }
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;
    PWR->WUSCR = PWR_WUSCR_CWUF;
    PWR->SR = PWR_SR_CSSF;
    PWR->CR1 = (PWR->CR1 & ~PWR_CR1_LPMS) | (4u << PWR_CR1_LPMS_Pos); /* 100: Standby */
    SCB->SCR |= SCB_SCR_SLEEPDEEP_Msk;
    for (;;) {
        __DSB();
        __ISB();
        __WFI();
    }
}
#endif /* THERMAL_U5_HOST_TEST */
