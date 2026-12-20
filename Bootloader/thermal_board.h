#pragma once
/* Bootloader side of the board's thermal hooks (thermal_board.c). */

/* ADC1 as after reset, before the jump; the next reading starts it again. */
void thermal_board_stop(void);
