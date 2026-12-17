#include "swd_link.h"

#include <string.h>

#ifdef SWD_LINK_HOST_TEST
swd_link_t g_swd_link_test;
#define L (&g_swd_link_test)
#define BARRIER() __sync_synchronize()
#define ADDRESS(p) ((void)(p), 0u)
#else
#include "board_config.h"
#include "stm32u5xx.h"
#define L ((swd_link_t *)BOARD_RAM_SWD_LINK)
#define BARRIER() __DMB()
#define ADDRESS(p) ((uint32_t)(uintptr_t)(p))
_Static_assert(BOARD_RAM_SWD_LINK + sizeof(swd_link_t) <= BOARD_RAM_FREE, "SWD link area");
#endif

static uint32_t s_beat, s_beat_ms;
static bool s_attached;

void swd_link_init(void)
{
    static const char log_name[] = "log", link_name[] = "link";
    memset(L, 0, offsetof(swd_link_t, log));
    BARRIER();
    L->up_count = 2;
    L->down_count = 2;
    L->up[0] = (swd_ring_t){ADDRESS(log_name), ADDRESS(L->log), SWD_LOG_SIZE, 0u, 0u, 0u};
    L->up[1] = (swd_ring_t){ADDRESS(link_name), ADDRESS(L->link_up), SWD_LINK_UP_SIZE, 0u, 0u, 0u};
    L->down[0] = (swd_ring_t){ADDRESS(log_name), ADDRESS(L->keys), SWD_KEYS_SIZE, 0u, 0u, 0u};
    L->down[1] = (swd_ring_t){ADDRESS(link_name), ADDRESS(L->link_down), SWD_LINK_DOWN_SIZE, 0u, 0u, 0u};
    s_attached = false;
    s_beat = 0u;
    BARRIER();
    /* Stored flipped, so a probe scanning memory finds no second "SEGGER RTT".
     * Written backwards: the identifier is complete only with its first byte. */
    static const char flipped[] = "RDFFDS!SUU";
    for (unsigned i = sizeof(flipped) - 1u; i-- != 0u;) ((volatile char *)L->id)[i] = (char)(flipped[i] ^ 1);
    BARRIER();
}

void swd_link_poll(uint32_t now_ms)
{
    const uint32_t beat = L->host_beat;
    if (beat != s_beat) {
        s_beat = beat;
        s_beat_ms = now_ms;
        s_attached = true;
    } else if (s_attached && now_ms - s_beat_ms > SWD_HOST_TIMEOUT_MS) {
        s_attached = false;
        L->up[1].rd = L->up[1].wr; /* nothing stale for the next host */
    }
}

bool swd_link_attached(void)
{
    return s_attached;
}

static uint32_t ring_used(const swd_ring_t *r, uint32_t size)
{
    const uint32_t rd = r->rd;
    /* A host writes rd: never trust it to be in range. */
    return rd < size ? (r->wr + size - rd) % size : size;
}

static void ring_put(swd_ring_t *r, uint8_t *buffer, uint32_t size, const uint8_t *data, size_t len)
{
    uint32_t wr = r->wr;
    for (size_t i = 0; i < len; ++i) {
        buffer[wr] = data[i];
        wr = wr + 1u == size ? 0u : wr + 1u;
    }
    BARRIER();
    r->wr = wr;
}

static size_t ring_get(swd_ring_t *r, const uint8_t *buffer, uint32_t size, uint8_t *data, size_t max)
{
    const uint32_t wr = r->wr;
    uint32_t rd = r->rd;
    if (wr >= size) return 0u;
    BARRIER();
    size_t n = 0;
    while (rd != wr && n < max) {
        data[n++] = buffer[rd];
        rd = rd + 1u == size ? 0u : rd + 1u;
    }
    BARRIER();
    r->rd = rd;
    return n;
}

void swd_log_write(const char *text, size_t len)
{
    swd_ring_t *r = &L->up[0];
    if (len > SWD_LOG_SIZE / 2u) len = SWD_LOG_SIZE / 2u;
    if (s_attached) {
        /* The host moves rd: drop what does not fit. */
        const uint32_t used = ring_used(r, SWD_LOG_SIZE);
        const uint32_t room = used < SWD_LOG_SIZE ? SWD_LOG_SIZE - 1u - used : 0u;
        if (len > room) len = room;
    } else {
        uint32_t used = ring_used(r, SWD_LOG_SIZE);
        if (used >= SWD_LOG_SIZE) {
            r->rd = r->wr;
            used = 0u;
        }
        const uint32_t room = SWD_LOG_SIZE - 1u - used;
        if (len > room) r->rd = (r->rd + (uint32_t)len - room) % SWD_LOG_SIZE;
    }
    ring_put(r, L->log, SWD_LOG_SIZE, (const uint8_t *)text, len);
    L->log_total += (uint32_t)len;
}

bool swd_link_write(const uint8_t *data, size_t len)
{
    swd_ring_t *r = &L->up[1];
    const uint32_t used = ring_used(r, SWD_LINK_UP_SIZE);
    if (!s_attached || used >= SWD_LINK_UP_SIZE || len > SWD_LINK_UP_SIZE - 1u - used) return false;
    ring_put(r, L->link_up, SWD_LINK_UP_SIZE, data, len);
    return true;
}

size_t swd_link_read(uint8_t *data, size_t max)
{
    return ring_get(&L->down[1], L->link_down, SWD_LINK_DOWN_SIZE, data, max);
}

int swd_key_read(void)
{
    uint8_t c;
    return ring_get(&L->down[0], L->keys, SWD_KEYS_SIZE, &c, 1u) == 1u ? c : -1;
}
