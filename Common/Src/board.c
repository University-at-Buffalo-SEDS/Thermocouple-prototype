#include "board.h"

#include "adc.h"
#include "board_config.h"
#include "iwdg.h"
#include "main.h"
#include "spi.h"
#include "stm32u5xx_ll_adc.h"

#include <string.h>

board_start_t g_board;
static bool s_watchdog;

/* ------------------------------------------------------------------ faults */

#define VECTOR_COUNT (16u + 126u)
extern const uint32_t g_pfnVectors[];
/* A copy of the vector table with the fault entries replaced. The generated
 * handlers in stm32u5xx_it.c loop for ever and cannot see the stacked
 * registers; patching here keeps CubeMX free to regenerate them. */
static uint32_t s_vectors[VECTOR_COUNT] __attribute__((aligned(1024)));
#define CRASH ((crash_record_t *)BOARD_RAM_CRASH)

__attribute__((used, noreturn)) void board_fault_c(const uint32_t *frame)
{
    const bool known = CRASH->magic == CRASH_MAGIC;
    const uint32_t count = known ? CRASH->count + 1u : 1u;
    const bool stack_ok = (uint32_t)(uintptr_t)frame >= BOARD_RAM_FREE &&
        (uint32_t)(uintptr_t)frame <= LAUNCHCORE_INTERNAL_SRAM_BASE + LAUNCHCORE_INTERNAL_SRAM_SIZE - 32u;
    crash_record_t r = {.magic = CRASH_MAGIC, .count = count};
    if (stack_ok) {
        r.r0 = frame[0]; r.r1 = frame[1]; r.r2 = frame[2]; r.r3 = frame[3];
        r.r12 = frame[4]; r.lr = frame[5]; r.pc = frame[6]; r.psr = frame[7];
    }
    r.cfsr = SCB->CFSR;
    r.hfsr = SCB->HFSR;
    r.mmfar = SCB->MMFAR;
    r.bfar = SCB->BFAR;
    r.sp = (uint32_t)(uintptr_t)frame;
    r.uptime_ms = HAL_GetTick();
    *CRASH = r;
    __DSB();
    NVIC_SystemReset();
}

__attribute__((naked)) static void fault_entry(void)
{
    __asm volatile("tst lr, #4\n ite eq\n mrseq r0, msp\n mrsne r0, psp\n b board_fault_c\n");
}

bool board_crash_valid(void) { return CRASH->magic == CRASH_MAGIC; }
const crash_record_t *board_crash(void) { return CRASH; }
void board_crash_clear(void) { memset(CRASH, 0, sizeof(*CRASH)); }

/* ------------------------------------------------------------------ start-up */

void board_early_init(void)
{
    /* SystemInit() pointed VTOR at 0x08000000: the bootloader. */
    memcpy(s_vectors, g_pfnVectors, sizeof(s_vectors));
    for (unsigned i = 3u; i <= 6u; ++i) s_vectors[i] = (uint32_t)(uintptr_t)fault_entry;
    SCB->VTOR = (uint32_t)(uintptr_t)s_vectors;
    __DSB();
    __ISB();
    SCB->SHCSR |= SCB_SHCSR_MEMFAULTENA_Msk | SCB_SHCSR_BUSFAULTENA_Msk | SCB_SHCSR_USGFAULTENA_Msk;
    g_board.reset_flags = RCC->CSR;
    RCC->CSR |= RCC_CSR_RMVF;
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0u;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

void board_error_handler(void)
{
    g_board.mx_errors++;
}

/* SystemClock_Config() stops at the first failure, so a dead crystal (Y2)
 * would leave the board on 4 MHz without HSI48 (USB). Run the same 48 MHz from
 * the internal 16 MHz oscillator instead. */
void board_clock_check(void)
{
    g_board.hse_ok = __HAL_RCC_GET_FLAG(RCC_FLAG_HSERDY) != 0u;
    if (__HAL_RCC_GET_SYSCLK_SOURCE() != RCC_SYSCLKSOURCE_STATUS_PLLCLK) {
        RCC_OscInitTypeDef o = {0};
        RCC_ClkInitTypeDef c = {0};
        o.OscillatorType = RCC_OSCILLATORTYPE_HSI | RCC_OSCILLATORTYPE_HSI48 | RCC_OSCILLATORTYPE_LSI;
        o.HSIState = RCC_HSI_ON;
        o.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
        o.HSI48State = RCC_HSI48_ON;
        o.LSIState = RCC_LSI_ON;
        o.LSIDiv = RCC_LSI_DIV1;
        o.PLL.PLLState = RCC_PLL_ON;
        o.PLL.PLLSource = RCC_PLLSOURCE_HSI;
        o.PLL.PLLMBOOST = RCC_PLLMBOOST_DIV1;
        o.PLL.PLLM = 2u; /* 16 / 2 * 24 / 4 = 48 MHz */
        o.PLL.PLLN = 24u;
        o.PLL.PLLP = 4u;
        o.PLL.PLLQ = 4u;
        o.PLL.PLLR = 4u;
        o.PLL.PLLRGE = RCC_PLLVCIRANGE_1;
        c.ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2 |
                      RCC_CLOCKTYPE_PCLK3;
        c.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
        c.AHBCLKDivider = RCC_SYSCLK_DIV1;
        c.APB1CLKDivider = RCC_HCLK_DIV1;
        c.APB2CLKDivider = RCC_HCLK_DIV1;
        c.APB3CLKDivider = RCC_HCLK_DIV1;
        if (HAL_RCC_OscConfig(&o) == HAL_OK) (void)HAL_RCC_ClockConfig(&c, FLASH_LATENCY_1);
    }
    g_board.clock_ok = __HAL_RCC_GET_SYSCLK_SOURCE() == RCC_SYSCLKSOURCE_STATUS_PLLCLK;
}

/* ------------------------------------------------------------------ services */

void board_watchdog_start(void)
{
    DBGMCU->APB1FZR1 |= DBGMCU_APB1FZR1_DBG_IWDG_STOP;
    MX_IWDG_Init();
    s_watchdog = true;
}

/* Always: the first stage starts the watchdog (about 32 s) for a new
 * bootloader's trial start, whether or not this firmware started it. A
 * refresh of a watchdog that is not running does nothing. */
void board_watchdog_feed(void)
{
    IWDG->KR = 0xAAAAu;
}

bool board_watchdog_running(void)
{
    return s_watchdog;
}

void board_delay_us(uint32_t us)
{
    const uint32_t start = DWT->CYCCNT;
    const uint32_t cycles = us * (SystemCoreClock / 1000000u);
    while (DWT->CYCCNT - start < cycles) {
    }
}

uint32_t board_uid(unsigned word)
{
    return ((const volatile uint32_t *)UID_BASE)[word % 3u];
}

static bool mcu_adc_read(uint32_t channel, uint32_t *raw)
{
    ADC_ChannelConfTypeDef c = {
        .Channel = channel, .Rank = ADC_REGULAR_RANK_1, .SamplingTime = ADC_SAMPLETIME_814CYCLES,
        .SingleDiff = ADC_SINGLE_ENDED, .OffsetNumber = ADC_OFFSET_NONE,
    };
    if (HAL_ADC_ConfigChannel(&hadc1, &c) != HAL_OK) return false;
    uint32_t sum = 0u;
    for (unsigned i = 0; i < 8u; ++i) {
        const bool ok = HAL_ADC_Start(&hadc1) == HAL_OK && HAL_ADC_PollForConversion(&hadc1, 5u) == HAL_OK;
        sum += HAL_ADC_GetValue(&hadc1);
        (void)HAL_ADC_Stop(&hadc1);
        if (!ok) return false;
    }
    *raw = sum / 8u;
    return true;
}

bool board_mcu_supply(float *volts, float *temp_c)
{
    static bool calibrated;
    uint32_t vref, temp;
    if (!calibrated) {
        if (HAL_ADCEx_Calibration_Start(&hadc1, ADC_CALIB_OFFSET, ADC_SINGLE_ENDED) != HAL_OK) return false;
        calibrated = true;
    }
    if (!mcu_adc_read(ADC_CHANNEL_VREFINT, &vref) || !mcu_adc_read(ADC_CHANNEL_TEMPSENSOR, &temp) || vref == 0u)
        return false;
    const uint32_t mv = __LL_ADC_CALC_VREFANALOG_VOLTAGE(ADC1, vref, LL_ADC_RESOLUTION_14B);
    *volts = (float)mv / 1000.0f;
    /* Calibration values are 14 bit at 3.0 V. */
    uint16_t c1, c2;
    memcpy(&c1, (const void *)TEMPSENSOR_CAL1_ADDR, 2u);
    memcpy(&c2, (const void *)TEMPSENSOR_CAL2_ADDR, 2u);
    if (c2 == c1) return false;
    const float at_3v0 = (float)temp * (float)mv / 3000.0f;
    *temp_c = 30.0f + (at_3v0 - (float)c1) * 100.0f / ((float)c2 - (float)c1);
    return true;
}

/* ------------------------------------------------------------------ ADS122S14 on SPI1 */

static bool ads_transfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len)
{
    (void)ctx;
    HAL_GPIO_WritePin(ADC_CS_GPIO_Port, ADC_CS_Pin, GPIO_PIN_RESET);
    __DSB();
    const HAL_StatusTypeDef st = HAL_SPI_TransmitReceive(&hspi1, tx, rx, (uint16_t)len, 5u);
    HAL_GPIO_WritePin(ADC_CS_GPIO_Port, ADC_CS_Pin, GPIO_PIN_SET);
    board_delay_us(1u);
    return st == HAL_OK;
}

static void ads_delay(void *ctx, uint32_t us)
{
    (void)ctx;
    board_delay_us(us);
}

const ads_port_t g_board_ads_port = {.transfer = ads_transfer, .delay_us = ads_delay};
