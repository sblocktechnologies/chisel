/* vtbench: megabytes per second through vt_feed, in 64 KB reads like a PTY. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common.h"

#define SIZE (32u << 20)

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* Fill a buffer by repeating numbered lines of a format with one %d. */
static char *make(const char *format)
{
    char *buf = malloc(SIZE + 1024);
    size_t n = 0;
    for (int i = 0; n < SIZE; i++) n += (size_t)snprintf(buf + n, 1024, format, i, i % 8, i % 200);
    return buf;
}

int main(int argc, char **argv)
{
    static const struct { const char *name, *format; } STREAMS[] = {
        {"plain ASCII", "%d: the quick brown fox jumps over the lazy dog and keeps running through line %d of %d\r\n"},
        {"colored ls", "-rw-r--r--  1 user staff %8d Jan  1 12:00 \033[1;3%dmfile-name-%d.txt\033[0m\r\n"},
        {"dense escapes", "\033[%d;5H\033[3%d;48;5;%dmab\033[0m\033[K\033[2C\033[1mx\033[22m"},
        {"UTF-8 text", "%d 漢字 kana かな → ünïcödé %d — “quotes” %d\r\n"},
    };
    for (size_t s = 0; s < sizeof STREAMS / sizeof *STREAMS; s++) {
        char *data = make(STREAMS[s].format);
        double best = 1e9;
        for (int run = 0; run < 7; run++) {
            VT *vt = vt_new(120, 40, 10000, NULL);
            double start = now();
            for (size_t at = 0; at < SIZE; at += 65536) vt_feed(vt, data + at, 65536);
            double took = now() - start;
            if (took < best) best = took;
            vt_free(vt);
        }
        printf("%-4s %-14s %7.0f MB/s\n", argc > 1 ? argv[1] : "", STREAMS[s].name, SIZE / 1e6 / best);
        free(data);
    }
    return 0;
}
