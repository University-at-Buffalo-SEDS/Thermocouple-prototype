/* LaunchCore thermal hooks for the STM32U535 (LaunchCore docs/thermal.md).
 *
 * The bootloader runs on the 4 MHz reset clock, so there is no slower clock to
 * step down to: LAUNCHCORE_THERMAL_CLOCK_STEPS is 1 and the governor slows the
 * chip only by pausing it. The sensor is read through ADC1 with registers only
 * (no HAL ADC in the bootloader); ADC1 is reset before the jump, as after a
 * reset, for the application's own setup. */
#include "launchcore/config.h"
#include "launchcore/drivers/cortex_m_dwt.h"
#include "launchcore/platform.h"
#include "launchcore/thermal.h"
#include "stm32u5xx.h"
#include "thermal_u5.h"
#include "thermal_board.h"

#if LAUNCHCORE_THERMAL

#define WAIT_LOOPS 20000u /* bounded waits, a few ms at 4 MHz */
#define CH_VREFINT 0u
#define CH_TEMPSENSOR 19u
#define SMP_814 7u    /* 814 cycles: 203 us at 4 MHz; the sensor needs 13 us */
#define SAMPLES 4u

static bool s_adc_on;
static uint32_t s_slept_ms;

static bool wait_set(volatile uint32_t *reg, uint32_t bits)
{
    for (uint32_t i = 0u; i < WAIT_LOOPS; ++i) {
        if ((*reg & bits) == bits) return true;
    }
    return false;
}

static bool wait_clear(volatile uint32_t *reg, uint32_t bits)
{
    for (uint32_t i = 0u; i < WAIT_LOOPS; ++i) {
        if ((*reg & bits) == 0u) return true;
    }
    return false;
}

static void delay_us(uint32_t us)
{
    const uint32_t start = DWT->CYCCNT;
    const uint32_t cycles = us * (SystemCoreClock / 1000000u + 1u);
    while (DWT->CYCCNT - start < cycles) {
    }
}

static void adc_reset(void)
{
    RCC->AHB2RSTR1 |= RCC_AHB2RSTR1_ADC12RST;
    RCC->AHB2RSTR1 &= ~RCC_AHB2RSTR1_ADC12RST;
}

static bool adc_start(void)
{
    RCC->AHB3ENR |= RCC_AHB3ENR_PWREN;
    (void)RCC->AHB3ENR;
    PWR->SVMCR |= PWR_SVMCR_ASV; /* VDDA isolation off, as HAL_PWREx_EnableVddA() */
    RCC->AHB2ENR1 |= RCC_AHB2ENR1_ADC12EN;
    (void)RCC->AHB2ENR1;
    adc_reset();
    /* Kernel clock: HCLK (CCIPR3 reset value), 4 MHz. Out of deep power-down,
     * regulator on, offset calibration, then the internal channels. */
    ADC1->CR = ADC_CR_ADVREGEN;
    if (!wait_set(&ADC1->ISR, ADC_ISR_LDORDY)) return false;
    ADC1->CR = ADC_CR_ADVREGEN | ADC_CR_ADCAL;
    if (!wait_clear(&ADC1->CR, ADC_CR_ADCAL)) return false;
    ADC12_COMMON->CCR |= ADC_CCR_VSENSEEN | ADC_CCR_VREFEN;
    delay_us(20u); /* sensor buffer start-up 10 us, VREFINT ready */
    ADC1->SMPR1 = SMP_814 << ADC_SMPR1_SMP0_Pos;
    ADC1->SMPR2 = SMP_814 << ADC_SMPR2_SMP19_Pos;
    ADC1->PCSEL = (1u << CH_VREFINT) | (1u << CH_TEMPSENSOR);
    ADC1->ISR = ADC_ISR_ADRDY;
    ADC1->CR = ADC_CR_ADVREGEN | ADC_CR_ADEN;
    if (!wait_set(&ADC1->ISR, ADC_ISR_ADRDY)) return false;
    s_adc_on = true;
    return true;
}

static bool adc_read(uint32_t channel, uint32_t *raw)
{
    uint32_t sum = 0u;
    ADC1->SQR1 = channel << ADC_SQR1_SQ1_Pos; /* one conversion */
    for (uint32_t i = 0u; i < SAMPLES; ++i) {
        ADC1->ISR = ADC_ISR_EOC;
        ADC1->CR = ADC_CR_ADVREGEN | ADC_CR_ADEN | ADC_CR_ADSTART;
        if (!wait_set(&ADC1->ISR, ADC_ISR_EOC)) return false;
        sum += ADC1->DR;
    }
    *raw = sum / SAMPLES;
    return true;
}

int16_t platform_thermal_read_dc(void)
{
    if (!s_adc_on && !adc_start()) {
        adc_reset(); /* try again from the start at the next reading */
        return LAUNCHCORE_THERMAL_UNREADABLE;
    }
    uint32_t vref, ts;
    if (!adc_read(CH_VREFINT, &vref) || !adc_read(CH_TEMPSENSOR, &ts)) {
        thermal_board_stop();
        return LAUNCHCORE_THERMAL_UNREADABLE;
    }
    uint16_t vrefint_cal, ts_cal1, ts_cal2;
    thermal_u5_calibration(&vrefint_cal, &ts_cal1, &ts_cal2);
    return thermal_u5_dc(vref, ts, vrefint_cal, ts_cal1, ts_cal2);
}

void thermal_board_stop(void)
{
    if (!s_adc_on && (RCC->AHB2ENR1 & RCC_AHB2ENR1_ADC12EN) == 0u) return;
    adc_reset(); /* ADC1 and its common registers as after reset */
    RCC->AHB2ENR1 &= ~RCC_AHB2ENR1_ADC12EN;
    s_adc_on = false;
}

/* One clock step: the reset clock. */
void platform_thermal_set_clock_step(uint8_t clock_step)
{
    (void)clock_step;
}

/* WFI with interrupts masked; SysTick, which the bootloader does not use
 * otherwise, wakes the CPU every millisecond without running a handler. */
void platform_thermal_pause_ms(uint32_t ms)
{
    if (ms == 0u) return;
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    const uint32_t ctrl = SysTick->CTRL, load = SysTick->LOAD;
    SysTick->LOAD = SystemCoreClock / 1000u - 1u;
    SysTick->VAL = 0u;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_TICKINT_Msk | SysTick_CTRL_ENABLE_Msk;
    for (uint32_t i = 0u; i < ms; ++i) {
        while ((SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk) == 0u) __WFI();
        SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;
        IWDG->KR = 0xAAAAu;
    }
    SysTick->CTRL = ctrl & (SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_TICKINT_Msk | SysTick_CTRL_ENABLE_Msk);
    SysTick->LOAD = load;
    SysTick->VAL = 0u;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;
    __set_PRIMASK(primask);
    s_slept_ms += ms;
}

/* The DWT cycle counter stops while the CPU sleeps in WFI: add the time slept. */
uint32_t platform_thermal_millis(void)
{
    return launchcore_dwt_millis(SystemCoreClock) + s_slept_ms;
}

void platform_thermal_power_down(void)
{
    thermal_board_stop();
    thermal_u5_power_down();
}

bool platform_thermal_take_shutdown_marker(void)
{
    return thermal_u5_take_marker();
}

#endif /* LAUNCHCORE_THERMAL */
