#pragma once
/* USB CDC-ACM device (virtual serial port) directly on the HAL PCD driver. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Starts USB. False when the peripheral does not start; the rest of the
 * firmware runs without it. `product` is the USB product string. */
bool usb_cdc_start(const char *product);
void usb_cdc_poll(void);
bool usb_cdc_configured(void);       /* a host enumerated the board */
bool usb_cdc_open(void);             /* and opened the port (DTR) */
/* All of the data or nothing. */
bool usb_cdc_write(const uint8_t *data, size_t len);
size_t usb_cdc_read(uint8_t *data, size_t max);
typedef struct { uint32_t resets, setups; bool address_set; } usb_cdc_stats_t;
usb_cdc_stats_t usb_cdc_stats(void); /* how far enumeration got */
