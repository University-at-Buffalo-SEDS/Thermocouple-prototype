#pragma once
/*
 * Data link over the SWD pins (J5). A debug probe reads and writes these rings
 * in RAM while the CPU runs, so it works without USB and without halting.
 *
 * The control block has the SEGGER RTT layout and sits at a fixed address
 * (BOARD_RAM_SWD_LINK), so probe-rs, OpenOCD, J-Link and tc-ui can all use it.
 *   up 0    "log"   plain text. Without a host the oldest text is dropped, so
 *                   the last 4 KiB can be read after something went wrong.
 *   up 1    "link"  the framed protocol (docs/protocol.md). Frames are dropped
 *                   while no host is attached.
 *   down 0  keys (the hardware test accepts 'r')
 *   down 1  the framed protocol
 *
 * A host that uses channel 1 changes host_beat at least once a second.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SWD_LOG_SIZE 4096u
#define SWD_LINK_UP_SIZE 4096u
#define SWD_LINK_DOWN_SIZE 1024u
#define SWD_KEYS_SIZE 16u
#define SWD_HOST_TIMEOUT_MS 2000u

typedef struct {
    uint32_t name, buffer, size; /* addresses: always 32 bits, also in host tests */
    volatile uint32_t wr, rd;
    uint32_t flags;
} swd_ring_t;

typedef struct {
    char id[16]; /* "SEGGER RTT", written last */
    int32_t up_count, down_count;
    swd_ring_t up[2], down[2];
    volatile uint32_t host_beat; /* offset 120 */
    volatile uint32_t log_total; /* offset 124: log bytes since start; up[0].wr is this modulo its size */
    uint8_t log[SWD_LOG_SIZE];
    uint8_t link_up[SWD_LINK_UP_SIZE];
    uint8_t link_down[SWD_LINK_DOWN_SIZE];
    uint8_t keys[SWD_KEYS_SIZE];
} swd_link_t;
_Static_assert(sizeof(swd_ring_t) == 24u && offsetof(swd_link_t, up) == 24u &&
               offsetof(swd_link_t, host_beat) == 120u, "RTT control block layout");

void swd_link_init(void);
/* Call often: tracks whether a host is attached. */
void swd_link_poll(uint32_t now_ms);
bool swd_link_attached(void);
void swd_log_write(const char *text, size_t len);
/* All of the frame or nothing. */
bool swd_link_write(const uint8_t *data, size_t len);
size_t swd_link_read(uint8_t *data, size_t max);
int swd_key_read(void); /* -1: none */
