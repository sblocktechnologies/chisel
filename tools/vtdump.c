/* vtdump: run terminal output through the parser and print the final screen.
 *
 *   vtdump [-c] [-a] [cols rows] < bytes
 *     -c  also print the cursor        -a  also print attribute runs
 *
 *   vtdump --serve     for tools/difftest: a loop of requests on stdin,
 *     "cols rows check length\n" then `length` bytes. Each answer is
 *     "row col pending reason\n", then one line per row of cells separated by
 *     spaces: "text-in-hex:fg:bg:attrs". With check = 1, reason names the first
 *     token tmux is known to treat differently ("-" for none).
 */
#include <stdlib.h>
#include <string.h>

#include "common.h"

static void feed_checked(VT *vt, const uint8_t *p, size_t n, const char **reason)
{
    while (n > 0) {
        size_t len = next_token(p, n);
        if (!*reason) *reason = tmux_differs(vt, p, len);
        vt_feed(vt, p, len);
        p += len;
        n -= len;
    }
}

static void serve(void)
{
    char line[128], text[VT_CELL_TEXT_MAX];
    while (fgets(line, sizeof line, stdin)) {
        int cols, rows, check;
        size_t n;
        if (sscanf(line, "%d %d %d %zu", &cols, &rows, &check, &n) != 4) exit(2);
        uint8_t *buf = malloc(n + 1);
        if (!buf || fread(buf, 1, n, stdin) != n) exit(2);
        VT *vt = vt_new(cols, rows, 100, NULL);
        const char *reason = NULL;
        if (check) feed_checked(vt, buf, n, &reason);
        else vt_feed(vt, buf, n);
        VTCursor c = vt_cursor(vt);
        printf("%d %d %d %s\n", c.row, c.col, c.pending_wrap, reason ? reason : "-");
        for (int r = 0; r < rows; r++) {
            const VTCell *cells = vt_row(vt, vt_scrollback(vt) + r);
            for (int x = 0; x < cols; x++) {
                int len = vt_cell_text(vt, &cells[x], text);
                for (int i = 0; i < len; i++) printf("%02x", (uint8_t)text[i]);
                printf(":%x:%x:%x ", cells[x].fg, cells[x].bg, cells[x].attrs & ~VT_WRAP_PAD);
            }
            putchar('\n');
        }
        fflush(stdout);
        vt_free(vt);
        free(buf);
    }
}

int main(int argc, char **argv)
{
    int cursor = 0, attrs = 0, size[2] = {80, 24}, sizes = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--serve") == 0) {
            serve();
            return 0;
        }
        if (strcmp(argv[i], "-c") == 0) cursor = 1;
        else if (strcmp(argv[i], "-a") == 0) attrs = 1;
        else if (sizes < 2 && atoi(argv[i]) > 0) size[sizes++] = atoi(argv[i]);
        else {
            fprintf(stderr, "usage: vtdump [-c] [-a] [cols rows] < bytes\n");
            return 2;
        }
    }
    size_t n;
    uint8_t *data = read_all(stdin, &n);
    VT *vt = vt_new(size[0], size[1], 10000, NULL);
    vt_feed(vt, data, n);
    print_screen(vt, stdout);
    if (cursor) print_cursor(vt, stdout);
    if (attrs) print_attrs(vt, stdout);
    vt_free(vt);
    free(data);
    return 0;
}
