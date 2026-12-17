/* Firmware side of the SWD link. Commands on stdin:
 *   init | log <text> | fill <n> <char> | poll <ms> | beat <n> | attached
 *   up <n>  (frame of n bytes: ok?) | down <text> (host writes; what is read?) | snap */
#include "swd_link.h"

#include <stdio.h>
#include <string.h>

extern swd_link_t g_swd_link_test;

int main(void)
{
    static char line[8192], text[8000];
    unsigned n;
    char c;
    while (fgets(line, sizeof(line), stdin)) {
        if (!strncmp(line, "init", 4)) swd_link_init();
        else if (sscanf(line, "log %7999[^\n]", text) == 1) { strcat(text, "\r\n"); swd_log_write(text, strlen(text)); }
        else if (sscanf(line, "fill %u %c", &n, &c) == 2) { memset(text, c, n); swd_log_write(text, n); }
        else if (sscanf(line, "poll %u", &n) == 1) swd_link_poll(n);
        else if (sscanf(line, "beat %u", &n) == 1) g_swd_link_test.host_beat = n;
        else if (!strncmp(line, "attached", 8)) printf("%d\n", swd_link_attached());
        else if (sscanf(line, "up %u", &n) == 1) printf("%d\n", swd_link_write((const uint8_t *)text, n));
        else if (sscanf(line, "down %7999[^\n]", text) == 1) {
            swd_ring_t *r = &g_swd_link_test.down[1];
            for (char *p = text; *p; ++p) {
                g_swd_link_test.link_down[r->wr] = (uint8_t)*p;
                r->wr = (r->wr + 1u) % SWD_LINK_DOWN_SIZE;
            }
            uint8_t got[2000];
            printf("%.*s\n", (int)swd_link_read(got, sizeof(got)), (char *)got);
        } else if (!strncmp(line, "snap", 4)) {
            const uint8_t *b = (const uint8_t *)&g_swd_link_test;
            for (size_t i = 0; i < offsetof(swd_link_t, link_up); ++i) printf("%02x", b[i]);
            printf("\n");
        }
    }
    return 0;
}
