#pragma once
/* Board layer shared by the application (App/) and the hardware test firmware
 * (HwTest/). Both use the CubeMX-generated Core/Src/main.c, which calls the
 * fw_*() and board_*() hooks from its USER CODE blocks
 * (tools/apply_user_code.py), so a change in the .ioc reaches both. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ads122s14.h"

/* ---- hooks called by Core/Src/main.c */
void fw_run(void); /* after every MX_*_Init(); never returns */
void board_early_init(void);     /* before HAL_Init() */
void board_clock_check(void);    /* after SystemClock_Config() */
void board_error_handler(void);  /* Error_Handler(): counts and returns */

/* ---- results of the start-up */
typedef struct {
    uint32_t reset_flags; /* RCC_CSR at reset */
    bool hse_ok;          /* 8 MHz crystal runs the PLL */
    bool clock_ok;        /* 48 MHz, from the crystal or the internal oscillator */
    uint32_t mx_errors;   /* failed MX_*_Init() steps */
} board_start_t;
extern board_start_t g_board;

/* ---- crash record at BOARD_RAM_CRASH, kept over resets */
#define CRASH_MAGIC 0x31485343u /* "CSH1" */
typedef struct {
    uint32_t magic, count;
    uint32_t r0, r1, r2, r3, r12, lr, pc, psr;
    uint32_t cfsr, hfsr, mmfar, bfar;
    uint32_t sp, uptime_ms;
} crash_record_t;
_Static_assert(sizeof(crash_record_t) == 64u, "crash record layout");
bool board_crash_valid(void);
const crash_record_t *board_crash(void);
void board_crash_clear(void);

void board_watchdog_start(void); /* 4 s, stops while a debugger halts the CPU */
void board_watchdog_feed(void);
bool board_watchdog_running(void);
void board_delay_us(uint32_t us);
uint32_t board_uid(unsigned word); /* 0..2 */
/* MCU ADC: supply (V) from VREFINT and die temperature (degC). */
bool board_mcu_supply(float *volts, float *temp_c);
extern const ads_port_t g_board_ads_port;
