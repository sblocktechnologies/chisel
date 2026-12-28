/* Proves vt_scan_ascii (scan.S) equals vt_scan_ascii_c. Buffers end right
 * before an unreadable page, so any overread crashes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "vt.h"

static unsigned long long checks;

static void check(const uint8_t *p, size_t n)
{
    checks++;
    size_t a = vt_scan_ascii(p, n), b = vt_scan_ascii_c(p, n);
    if (a == b) return;
    fprintf(stderr, "scan mismatch: n %zu, address %% 64 = %zu, asm %zu, C %zu\n", n, (size_t)p % 64, a, b);
    exit(1);
}

int main(void)
{
    size_t page = (size_t)getpagesize();
    uint8_t *map = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (map == MAP_FAILED || mprotect(map + page, page, PROT_NONE)) return 2;
    static const uint8_t EDGES[] = {0x00, 0x1F, 0x20, 0x7E, 0x7F, 0x80, 0xA0, 0xFF, 0x1B, '\n'};

    /* Every length 0..200 at every alignment (the end is fixed for one set, the
     * start for the other), each edge value at each position. */
    for (size_t n = 0; n <= 200; n++) {
        for (size_t shift = 0; shift < 16; shift++) {
            uint8_t *p = map + page - n - shift;
            memset(p, 'a', n + shift);
            check(p, n);
            for (size_t at = 0; at < n; at++) {
                for (size_t e = 0; e < sizeof EDGES; e++) {
                    p[at] = EDGES[e];
                    check(p, n);
                }
                p[at] = 'a';
            }
        }
    }
    /* Every byte value at every offset of a 64-byte block. */
    for (int v = 0; v < 256; v++) {
        for (size_t at = 0; at < 64; at++) {
            memset(map, '~', 64);
            map[at] = (uint8_t)v;
            check(map, 64);
        }
    }
    /* Random buffers: mostly printable, so runs have interesting lengths. */
    uint32_t r = 12345;
    for (int i = 0; i < 2000000; i++) {
        r = r * 1664525u + 1013904223u;
        size_t n = (r >> 8) % 201, shift = (r >> 20) % 64;
        uint8_t *p = map + page - n - shift;
        for (size_t k = 0; k < n; k++) {
            r = r * 1664525u + 1013904223u;
            p[k] = r >> 26 ? (uint8_t)(0x20 + (r >> 16) % 95) : (uint8_t)(r >> 16);
        }
        check(p, n);
    }
    printf("scan.S: %llu buffers agree with C\n", checks);
    return 0;
}
