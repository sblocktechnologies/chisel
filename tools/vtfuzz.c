/* vtfuzz: random input for the parser.
 *
 *   vtfuzz robust SECONDS SEED [corpus files...]
 *     Hostile input with random splits and resizes. Build with ASan and UBSan.
 *     Also checks grid invariants and that splitting input changes nothing.
 *   vtfuzz gen SEED COUNT COLS ROWS
 *     Well-defined sequences for `difftest --fuzz`: COUNT times "length\n" and
 *     that many bytes. Leaves out what tmux_differs (common.c) lists.
 */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common.h"

static uint64_t rng;

static uint32_t rnd(uint32_t n) /* 0..n-1 */
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 32) % n;
}

static void seed_rng(uint64_t seed)
{
    rng = seed * 0x9E3779B97F4A7C15u + 0x1234567;
    for (int i = 0; i < 8; i++) rnd(1);
}

static const char *pick(const char *const *list, uint32_t n) { return list[rnd(n)]; }
#define PICK(list) pick(list, sizeof list / sizeof *list)

/* ---- well-defined operations ------------------------------------------ */

static size_t sgr_op(char *out)
{
    static const char *const FIXED[] = {"0", "1", "2", "3", "4", "5", "7", "8", "9", "21", "22", "23", "24",
                                        "25", "27", "28", "29", "39", "49", "53", "55", "4:3", "4:0", "4:2", "1;4;33", ""};
    switch (rnd(6)) {
    case 0: return (size_t)sprintf(out, "\033[%d;5;%dm", rnd(2) ? 38 : 48, (int)rnd(256));
    case 1: return (size_t)sprintf(out, "\033[%d;2;%d;%d;%dm", rnd(2) ? 38 : 48, (int)rnd(256), (int)rnd(256), (int)rnd(256));
    case 2: return (size_t)sprintf(out, "\033[%d:2::%d:%d:%dm", rnd(2) ? 38 : 48, (int)rnd(256), (int)rnd(256), (int)rnd(256));
    case 3: return (size_t)sprintf(out, "\033[%d;%dm", 30 + (int)rnd(8), 40 + (int)rnd(8));
    case 4: return (size_t)sprintf(out, "\033[%dm", (rnd(2) ? 90 : 100) + (int)rnd(8));
    default: return (size_t)sprintf(out, "\033[%sm", PICK(FIXED));
    }
}

/* Each case sticks to one family, because tmux mixes these up:
 *  - it keeps the cursors of ESC 7 and of mode 1049 apart (xterm has one per
 *    screen), and its 1049 forgets charsets and ignores RIS;
 *  - it stores a tab as one wide cell, which shows once part of it is erased,
 *    shifted or overwritten. */
static enum { SAVES_AND_CHARSETS, ALT_SCREEN, TABS } family;

static size_t tab_op(char *out, int cols)
{
    static const char *const OPS[] = {"\t", "\t", "\t", "\r\n", "\r\n", "\033H", "\033[g", "\033[3g", "\033[Z", "\033[2Z", "\033[33m", "x", "yz"};
    if (!rnd(6)) return (size_t)sprintf(out, "\r\n\033[%dC\033H", 1 + (int)rnd((uint32_t)cols));
    return (size_t)sprintf(out, "%s", PICK(OPS));
}

static size_t good_op(char *out, int cols, int rows)
{
    static const char *const SAVES[] = {"\0337", "\0338", "\033[s", "\033[u",
                                        "\033(0", "\033(B", "\016", "\017", "\033)0", "\033c"};
    static const char *const SCREENS[] = {"\033[?1049h", "\033[?1049l"};
    static const char *const WIDE[] = {"中", "あ", "한", "😀", "ｆ", "é", "e\xcc\x81", "─", "ß", "→"};
    static const char *const RARE[] = {
        "\033[?6h", "\033[?6l", "\033[4h", "\033[4l", "\033[?7l", "\033[?7h",
        "\033[!p", "\033#8",
        "\033H", "\033[g", "\033[3g", "\033[?25l", "\033[?25h", "\033]0;title\007", "\033]2;t\033\\", "\033Pjunk\033\\",
        "\033[?2004h", "\033=", "\033>", "\033[r", "\033[?1000h", "\033[?1006h", "\033[2 q",
    };
    static const char *const FINALS = "ABCDEFG`ade@PXLMSTJKb";
    if (family == TABS) return tab_op(out, cols);
    switch (rnd(16)) {
    case 0: case 1: case 2: { /* a word */
        int n = 1 + (int)rnd(rnd(6) ? 8 : (uint32_t)cols + 8);
        for (int i = 0; i < n; i++) out[i] = (char)(rnd(8) ? 'a' + rnd(26) : ' ' + rnd(95));
        return (size_t)n;
    }
    case 3: return (size_t)sprintf(out, "%s", PICK(WIDE));
    case 4: return (size_t)sprintf(out, "\r\n");
    case 5: return (size_t)sprintf(out, "%c", "\r\n\b\013\n"[rnd(5)]);
    case 6: case 7: return (size_t)sprintf(out, "\033[%d;%dH", (int)rnd((uint32_t)rows + 2), (int)rnd((uint32_t)cols + 2));
    case 8: return sgr_op(out);
    case 9: return (size_t)sprintf(out, "\033%c", "DEM"[rnd(3)]);
    case 10: return (size_t)sprintf(out, "\033[%d;%dr", (int)rnd((uint32_t)rows), (int)rnd((uint32_t)rows + 2));
    case 11: return (size_t)sprintf(out, "\033[%d%c", (int)rnd(3), "JK"[rnd(2)]);
    case 12:
        if (rnd(4)) return (size_t)sprintf(out, "%s", PICK(RARE));
        return (size_t)sprintf(out, "%s", family == ALT_SCREEN ? PICK(SCREENS) : PICK(SAVES));
    default: {
        char final = FINALS[rnd((uint32_t)strlen(FINALS))];
        if (final == 'J' || final == 'K') return (size_t)sprintf(out, "\033[%d%c", (int)rnd(3), final);
        if (!rnd(4)) return (size_t)sprintf(out, "\033[%c", final);
        return (size_t)sprintf(out, "\033[%d%c", (int)rnd(rnd(5) ? 6 : 200), final);
    }
    }
}

static int generate(uint64_t seed, int count, int cols, int rows)
{
    seed_rng(seed);
    for (int c = 0; c < count; c++) {
        static char out[65536];
        char op[1024];
        size_t len = 0;
        VT *vt = vt_new(cols, rows, 100, NULL);
        int ops = 5 + (int)rnd(60);
        family = rnd(3);
        while (ops-- > 0) {
            size_t n = good_op(op, cols, rows);
            for (size_t i = 0, t; i < n; i += t) { /* keep the tokens tmux agrees on */
                t = next_token((uint8_t *)op + i, n - i);
                if (tmux_differs(vt, (uint8_t *)op + i, t)) continue;
                vt_feed(vt, op + i, t);
                memcpy(out + len, op + i, t);
                len += t;
            }
        }
        vt_free(vt);
        printf("%zu\n", len);
        fwrite(out, 1, len, stdout);
    }
    return 0;
}

/* ---- hostile input ---------------------------------------------------- */

typedef struct File { uint8_t *data; size_t n; } File;

static size_t wild_number(char *out)
{
    static const char *const BIG[] = {"65535", "65536", "2147483647", "4294967296", "99999999999999999999", "0", "-1", ""};
    return rnd(4) ? (size_t)sprintf(out, "%d", (int)rnd(300)) : (size_t)sprintf(out, "%s", PICK(BIG));
}

static size_t wild_op(char *out, const File *files, int file_count)
{
    size_t n = 0;
    switch (rnd(9)) {
    case 0: /* raw bytes */
        for (n = 0; n < 1 + rnd(64); n++) out[n] = (char)rnd(256);
        return n;
    case 1: { /* any CSI */
        n = (size_t)sprintf(out, "\033[");
        if (!rnd(3)) out[n++] = "?><="[rnd(4)];
        for (uint32_t i = rnd(rnd(10) ? 5 : 60); i > 0; i--) {
            n += wild_number(out + n);
            out[n++] = rnd(4) ? ';' : ':';
        }
        n += wild_number(out + n);
        if (!rnd(6)) out[n++] = (char)(0x20 + rnd(16));
        out[n++] = (char)(0x40 + rnd(63));
        return n;
    }
    case 2: { /* private modes */
        static const int MODES[] = {1, 3, 5, 6, 7, 9, 12, 25, 47, 66, 69, 1000, 1002, 1003, 1004, 1005, 1006, 1007, 1015, 1047, 1048, 1049, 2004, 2026};
        return (size_t)sprintf(out, "\033[?%d%s", MODES[rnd(sizeof MODES / sizeof *MODES)], rnd(5) ? rnd(2) ? "h" : "l" : "$p");
    }
    case 3: { /* strings */
        static const char *const HEADS[] = {"\033]0;", "\033]4;", "\033]7;file://h/%4", "\033]8;;", "\033]8;id=1;http://", "\033]10;", "\033]11;?", "\033]4;1;?;2;",
                                            "\033]52;c;", "\033]104;", "\033]133;", "\033]133;D;", "\033]133;A", "\033]133;B", "\033P$q", "\033P+q", "\033_G", "\033^", "\033X", "\033]"};
        static const char *const ENDS[] = {"\007", "\033\\", "\033", "\030", "", "\033[m"};
        n = (size_t)sprintf(out, "%s", PICK(HEADS));
        for (uint32_t i = rnd(rnd(20) ? 20 : 6000); i > 0; i--) out[n++] = (char)(rnd(10) ? "rgb:/#0123fF;?=AZaz%m "[rnd(22)] : (char)rnd(256));
        return n + (size_t)sprintf(out + n, "%s", PICK(ENDS));
    }
    case 4: { /* Unicode: marks, wide, invalid */
        static const char *const BITS[] = {"\xcc\x81", "\xe2\x80\x8d", "\xef\xb8\x8f", "👩", "中", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xc0\x80", "\xc2\x9b", "\xe4\xb8", "e", "\xf0\x9f"};
        for (uint32_t i = 1 + rnd(40); i > 0; i--) n += (size_t)sprintf(out + n, "%s", PICK(BITS));
        return n;
    }
    case 5: case 6: /* a mutated slice of a recording */
        if (file_count > 0) {
            const File *f = &files[rnd((uint32_t)file_count)];
            if (f->n == 0) return 0;
            size_t at = rnd((uint32_t)f->n);
            n = 1 + rnd(2000);
            if (n > f->n - at) n = f->n - at;
            memcpy(out, f->data + at, n);
            for (uint32_t i = rnd(8); i > 0; i--) out[rnd((uint32_t)n)] = (char)rnd(256);
            return n;
        } /* fall through */
    default: return good_op(out, 100, 40);
    }
}

static void use_reading_api(const VT *vt)
{
    char small[50], *text;
    int total = vt_total_rows(vt);
    VTPoint a = {(int)rnd((uint32_t)total + 2) - 1, (int)rnd((uint32_t)vt_cols(vt) + 3) - 1};
    VTPoint b = {(int)rnd((uint32_t)total + 2) - 1, (int)rnd((uint32_t)vt_cols(vt) + 3) - 1}, start, end;
    text = vt_text(vt, a, b);
    free(text);
    vt_word_at(vt, a, &start, &end);
    text = vt_text(vt, start, end);
    free(text);
    size_t n = vt_dump_screen(vt, small, sizeof small);
    if (n >= sizeof small || small[n]) abort();
    uint32_t fg, bg;
    vt_cell_colors(vt, &vt_row(vt, total - 1)[0], &fg, &bg);
}

static void ignore_write(void *user, const char *data, size_t n) { (void)user; (void)data; (void)n; }
static void ignore_bell(void *user) { (void)user; }
static void use_title(void *user, const char *s, int icon) { *(size_t *)user += strlen(s) + (size_t)icon; }
static void use_clipboard(void *user, const char *s, size_t n)
{
    if (s[n]) abort();
    *(size_t *)user += n;
}

static int robust(double seconds, uint64_t seed, char **paths, int path_count)
{
    File *files = calloc((size_t)path_count + 1, sizeof *files);
    for (int i = 0; i < path_count; i++) {
        FILE *f = fopen(paths[i], "rb");
        if (!f) return 2;
        files[i].data = read_all(f, &files[i].n);
        fclose(f);
    }
    static char op[70000];
    size_t sink = 0;
    VTCallbacks cb = {&sink, ignore_write, ignore_bell, use_title, use_clipboard};
    unsigned long long cases = 0, bytes = 0;
    clock_t start = clock();
    while ((double)(clock() - start) / CLOCKS_PER_SEC < seconds) {
        uint64_t case_seed = seed + cases++;
        seed_rng(case_seed);
        family = rnd(3);
        int cols = rnd(4) ? 1 + (int)rnd(100) : 1 + (int)rnd(4), rows = rnd(4) ? 1 + (int)rnd(40) : 1 + (int)rnd(3);
        int limit = rnd(3) ? (int)rnd(60) : 0;
        VT *vt = vt_new(cols, rows, limit, &cb);
        VT *split = rnd(4) ? NULL : vt_new(cols, rows, limit, &cb); /* same bytes, one at a time */
        for (int ops = 1 + (int)rnd(120); ops > 0; ops--) {
            if (!rnd(12)) {
                cols = rnd(40) ? 1 + (int)rnd(120) : 1 + (int)rnd(1000);
                rows = rnd(40) ? 1 + (int)rnd(50) : 1 + (int)rnd(500);
                vt_resize(vt, cols, rows);
                if (split) vt_resize(split, cols, rows);
                check_invariants(vt);
            }
            size_t n = wild_op(op, files, path_count);
            bytes += n;
            uint8_t *exact = malloc(n ? n : 1); /* so ASan sees any overread */
            memcpy(exact, op, n);
            vt_feed(vt, exact, n);
            for (size_t i = 0; split && i < n; i++) vt_feed(split, exact + i, 1);
            free(exact);
            if (!rnd(16)) use_reading_api(vt);
        }
        check_invariants(vt);
        if (split) {
            char *a = full_state(vt), *b = full_state(split);
            if (strcmp(a, b)) {
                fprintf(stderr, "vtfuzz: split input gave a different state, seed %llu\n", (unsigned long long)case_seed);
                abort();
            }
            free(a);
            free(b);
            vt_free(split);
        }
        vt_free(vt);
    }
    for (int i = 0; i < path_count; i++) free(files[i].data);
    free(files);
    printf("vtfuzz robust: %llu cases, %llu bytes, no findings, seed %llu\n", cases, bytes, (unsigned long long)seed);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 4 && strcmp(argv[1], "robust") == 0)
        return robust(atof(argv[2]), strtoull(argv[3], NULL, 10), argv + 4, argc - 4);
    if (argc == 6 && strcmp(argv[1], "gen") == 0)
        return generate(strtoull(argv[2], NULL, 10), atoi(argv[3]), atoi(argv[4]), atoi(argv[5]));
    fprintf(stderr, "usage: vtfuzz robust SECONDS SEED [files...] | gen SEED COUNT COLS ROWS\n");
    return 2;
}
