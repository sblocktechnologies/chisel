/* Unit tests for vt.c and input.c.
 *
 * The table: bytes in, expected screen, cursor and replies out. Each test also
 * runs byte by byte and cut in two at every position; the complete state must
 * be the same every time. Where xterm and tmux differ, xterm is expected.
 */
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "input.h"

static int tests, failures;

static void report(const char *name, const char *what, const char *want, const char *got)
{
    failures++;
    printf("FAIL %s: %s\n  want: ", name, what);
    for (; *want; want++) printf((uint8_t)*want < 32 || *want == 127 ? "\\x%02x" : "%c", *want);
    printf("\n  got:  ");
    for (; *got; got++) printf((uint8_t)*got < 32 || *got == 127 ? "\\x%02x" : "%c", *got);
    printf("\n");
}

static void expect_text(const char *name, const char *what, const char *want, const char *got)
{
    tests++;
    if (strcmp(want, got)) report(name, what, want, got);
}

static void expect_int(const char *name, const char *what, long want, long got)
{
    char a[32], b[32];
    snprintf(a, sizeof a, "%ld", want);
    snprintf(b, sizeof b, "%ld", got);
    expect_text(name, what, a, b);
}

/* ---- a VT that logs its callbacks ------------------------------------- */

typedef struct Term {
    VT *vt;
    char log[8192]; /* replies verbatim; other callbacks as <name:data> */
    size_t len;
} Term;

static void log_bytes(Term *t, const char *s, size_t n)
{
    if (t->len + n + 1 > sizeof t->log) n = 0;
    memcpy(t->log + t->len, s, n);
    t->len += n;
    t->log[t->len] = 0;
}

static void on_write(void *user, const char *data, size_t n) { log_bytes(user, data, n); }
static void on_bell(void *user) { log_bytes(user, "<bell>", 6); }

static void on_title(void *user, const char *s, int icon)
{
    log_bytes(user, icon ? "<icon:" : "<title:", icon ? 6 : 7);
    log_bytes(user, s, strlen(s));
    log_bytes(user, ">", 1);
}

static void on_clipboard(void *user, const char *s, size_t n)
{
    log_bytes(user, "<clip:", 6);
    log_bytes(user, s, n);
    log_bytes(user, ">", 1);
}

static Term *term(int cols, int rows, int history)
{
    Term *t = calloc(1, sizeof *t);
    VTCallbacks cb = {t, on_write, on_bell, on_title, on_clipboard};
    t->vt = vt_new(cols, rows, history, &cb);
    return t;
}

static void term_free(Term *t)
{
    vt_free(t->vt);
    free(t);
}

static void feed(Term *t, const char *s) { vt_feed(t->vt, s, strlen(s)); }

/* Screen rows joined with '|', trailing empty rows dropped. */
static const char *screen(const VT *vt)
{
    static char buf[65536];
    size_t n = vt_dump_screen(vt, buf, sizeof buf);
    while (n > 0 && buf[n - 1] == '\n') buf[--n] = 0;
    for (size_t i = 0; i < n; i++)
        if (buf[i] == '\n') buf[i] = '|';
    return buf;
}

static const char *cursor(const VT *vt)
{
    static char buf[64];
    VTCursor c = vt_cursor(vt);
    snprintf(buf, sizeof buf, "%d,%d%s", c.row, c.col, c.pending_wrap ? "*" : "");
    return buf;
}

static const char *attrs(const VT *vt)
{
    static char *buf;
    size_t n;
    free(buf);
    FILE *out = open_memstream(&buf, &n);
    print_attrs(vt, out);
    fclose(out);
    for (size_t i = 0; i < n; i++)
        if (buf[i] == '\n') buf[i] = '|';
    return buf;
}

/* ---- the table -------------------------------------------------------- */

typedef struct Test {
    const char *name;
    int cols, rows;
    const char *input;
    const char *screen; /* rows joined with '|' */
    const char *cursor; /* "row,col", '*' for a pending wrap; NULL: not checked */
    const char *log;    /* replies and callbacks; NULL: none expected */
    const char *attrs;  /* print_attrs lines joined with '|'; NULL: not checked */
} Test;

#define E "\033"
#define CSI "\033["
#define FILL "aaaaa\r\nbbbbb\r\nccccc\r\nddddd" /* on 5x4 */

static const Test TESTS[] = {
    /* printing, wrapping, C0 */
    {"text", 10, 3, "hello", "hello", "0,5", 0, 0},
    {"crlf", 10, 3, "ab\r\ncd", "ab|cd", "1,2", 0, 0},
    {"lf keeps column", 10, 3, "ab\ncd", "ab|  cd", "1,4", 0, 0},
    {"vt ff act as lf", 10, 4, "a\vb\fc", "a| b|  c", "2,3", 0, 0},
    {"bs", 10, 3, "abc\b\bX", "aXc", "0,2", 0, 0},
    {"bs stops at 0", 10, 3, "a\b\b\bX", "X", "0,1", 0, 0},
    {"nul and del ignored", 10, 3, "a\177b", "ab", "0,2", 0, 0},
    {"pending wrap", 5, 3, "abcde", "abcde", "0,4*", 0, 0},
    {"wrap", 5, 3, "abcdef", "abcde|f", "1,1", 0, 0},
    {"pending cleared by cr", 5, 3, "abcde\rX", "Xbcde", "0,1", 0, 0},
    {"pending cleared by bs", 5, 3, "abcde\bX", "abcXe", "0,4", 0, 0},
    {"pending cleared by lf", 5, 3, "abcde\nX", "abcde|    X", "1,4*", 0, 0},
    {"pending cleared by cup", 5, 3, "abcde" CSI "1;5HX", "abcdX", "0,4*", 0, 0},
    {"pending cleared by el", 5, 3, "abcde" CSI "KX", "abcdX", "0,4*", 0, 0},
    {"pending cleared by ich dch ech", 5, 3, "abcde" CSI "@X" CSI "PY" CSI "XZ", "abcdZ", "0,4*", 0, 0},
    {"pending survives tab", 5, 3, "abcde\tX", "abcde|X", "1,1", 0, 0},
    {"pending survives sgr", 5, 3, "abcde" CSI "1mX", "abcde|X", "1,1", 0, 0},
    {"pending cub", 5, 3, "abcde" CSI "DX", "abcXe", "0,4", 0, 0},
    {"wrap scrolls", 3, 2, "abcdefg", "def|g", "1,1", 0, 0},
    {"autowrap off", 5, 3, CSI "?7labcdefg", "abcdg", "0,4*", 0, 0},
    {"autowrap off then on", 5, 3, CSI "?7labcdefg" CSI "?7hX", "abcdg|X", "1,1", 0, 0},
    {"bell", 10, 2, "a\ab", "ab", "0,2", "<bell>", 0},
    {"newline mode", 10, 3, CSI "20hab\ncd" CSI "20l\ne", "ab|cd|  e", "2,3", 0, 0},
    {"1x1", 1, 1, "abc", "c", "0,0*", 0, 0},

    /* tabs */
    {"tab", 20, 2, "a\tb\tc", "a       b       c", "0,17", 0, 0},
    {"tab at the end", 10, 2, "a\t\t\tb", "a        b", "0,9*", 0, 0},
    {"hts tbc", 20, 3, CSI "3g" CSI "4G" E "H\r\tx\r\n" CSI "4G" CSI "g\r\ty", "   x|                   y", "1,19*", 0, 0},
    {"cht cbt", 30, 2, CSI "2Ia" CSI "Zb" CSI "2Zc", "        c       b", "0,9", 0, 0},

    /* cursor movement */
    {"cup hvp", 10, 5, CSI "2;3Ha" CSI "4;5fb" CSI "Hc", "c|  a||    b", "0,1", 0, 0},
    {"cup clamps", 5, 3, CSI "99;99HX", "||    X", "2,4*", 0, 0},
    {"cup zero is one", 5, 3, CSI "0;0HX", "X", "0,1", 0, 0},
    {"cuu cud cuf cub", 9, 5, CSI "3;3H" CSI "Aa" CSI "2Bb" CSI "2Cc" CSI "9Dd", "|  a||d  b  c", "3,1", 0, 0},
    {"cnl cpl", 9, 5, CSI "3;3H" CSI "Ea" CSI "2Fb", "|b||a", "1,1", 0, 0},
    {"cha hpa hpr", 9, 2, CSI "4Ga" CSI "2`b" CSI "3ac", " b a c", "0,6", 0, 0},
    {"vpa vpr", 9, 5, "a" CSI "3db" CSI "ec", "a|| b|  c", "3,3", 0, 0},
    {"cuu stops at margin", 5, 5, CSI "2;4r" CSI "3;1H" CSI "9AX", "|X", "1,1", 0, 0},
    {"cud stops at margin", 5, 5, CSI "2;4r" CSI "3;1H" CSI "9BX", "|||X", "3,1", 0, 0},
    {"cuu above margin", 5, 5, CSI "3;4r" CSI "2;1H" CSI "9AX", "X", "0,1", 0, 0},
    {"decsc decrc", 9, 3, CSI "2;3H" CSI "31m" E "7" CSI "H" CSI "0ma" E "8b", "a|  b", "1,3", 0, "1 2-2 fg=1|"},
    {"scosc scorc", 9, 3, CSI "2;3H" CSI "s" CSI "Ha" CSI "ub", "a|  b", "1,3", 0, 0},
    {"decrc without save homes", 9, 3, "ab\r\nc" E "8X", "Xb|c", "0,1", 0, 0},
    {"decsc keeps pending wrap", 5, 3, "abcde" E "7" CSI "H" E "8X", "abcde|X", "1,1", 0, 0},
    {"decsc keeps charset", 9, 2, E "(0" E "7" E "(B" E "8q", "─", "0,1", 0, 0},

    /* erasing */
    {"el 0", 5, 2, "abcde\r" CSI "2C" CSI "K", "ab", "0,2", 0, 0},
    {"el 1", 5, 2, "abcde\r" CSI "2C" CSI "1K", "   de", "0,2", 0, 0},
    {"el 2", 5, 2, "abcde\r" CSI "2C" CSI "2K", "", "0,2", 0, 0},
    {"ed 0", 5, 4, FILL CSI "2;3H" CSI "J", "aaaaa|bb", "1,2", 0, 0},
    {"ed 1", 5, 4, FILL CSI "2;3H" CSI "1J", "|   bb|ccccc|ddddd", "1,2", 0, 0},
    {"ed 2", 5, 4, FILL CSI "2;3H" CSI "2J", "", "1,2", 0, 0},
    {"ech", 5, 2, "abcde\r" CSI "C" CSI "2X", "a  de", "0,1", 0, 0},
    {"ech clamps", 5, 2, "abcde\r" CSI "C" CSI "99X", "a", "0,1", 0, 0},
    {"bce", 5, 3, CSI "44m" CSI "K" CSI "2;2H" CSI "J", "", "1,1", 0, "0 0-4 bg=4|1 1-4 bg=4|2 0-4 bg=4|"},
    {"bce on scroll", 3, 2, CSI "42m\n\n", "", "1,0", 0, "1 0-2 bg=2|"},
    {"bce keeps only the background", 3, 1, CSI "1;4;7;31;42m" CSI "K", "", "0,0", 0, "0 0-2 bg=2|"},

    /* inserting and deleting */
    {"ich", 5, 2, "abcde\r" CSI "C" CSI "2@", "a  bc", "0,1", 0, 0},
    {"dch", 5, 2, "abcde\r" CSI "C" CSI "2P", "ade", "0,1", 0, 0},
    {"ich dch clamp", 5, 2, "abcde\r" CSI "C" CSI "99@X\r\nabcde\r" CSI "99P", "aX", "1,0", 0, 0},
    {"dch fills with background", 5, 1, "abcde\r" CSI "41m" CSI "2P", "cde", "0,0", 0, "0 3-4 bg=1|"},
    {"il", 5, 4, FILL CSI "2;1H" CSI "2L", "aaaaa|||bbbbb", "1,0", 0, 0},
    {"dl", 5, 4, FILL CSI "2;1H" CSI "2M", "aaaaa|ddddd", "1,0", 0, 0},
    {"il in region", 5, 4, FILL CSI "2;3r" CSI "2;1H" CSI "L", "aaaaa||bbbbb|ddddd", "1,0", 0, 0},
    {"il outside region", 5, 4, FILL CSI "2;3r" CSI "4;1H" CSI "L", "aaaaa|bbbbb|ccccc|ddddd", "3,0", 0, 0},
    {"insert mode", 6, 2, "abcd\r" CSI "4hXY" CSI "4lZ", "XYZbcd", "0,3", 0, 0},

    /* scrolling */
    {"su", 5, 4, FILL CSI "2S", "ccccc|ddddd", "3,4*", 0, 0},
    {"sd", 5, 4, FILL CSI "T", "|aaaaa|bbbbb|ccccc", "3,4*", 0, 0},
    {"sd ^", 5, 4, FILL CSI "^", "|aaaaa|bbbbb|ccccc", "3,4*", 0, 0},
    {"su in region", 5, 4, FILL CSI "2;3r" CSI "S", "aaaaa|ccccc||ddddd", "0,0", 0, 0},
    {"ind at the bottom", 5, 2, "a\r\nb" E "Dc", "b| c", "1,2", 0, 0},
    {"ri at the top", 5, 3, "a\r\nb" CSI "H" E "Mc", "c|a|b", "0,1", 0, 0},
    {"nel", 5, 3, "ab" E "Ec", "ab|c", "1,1", 0, 0},
    {"decstbm", 5, 4, FILL CSI "2;3r" CSI "3;1H\nX", "aaaaa|ccccc|X|ddddd", "2,1", 0, 0},
    {"decstbm homes", 5, 4, "\n\nab" CSI "2;3rX", "X||ab", "0,1", 0, 0},
    {"decstbm invalid ignored", 5, 4, "ab" CSI "3;3rX" CSI "4;2rY", "abXY", "0,4", 0, 0},
    {"lf below region", 5, 4, FILL CSI "1;2r" CSI "4;1H\nX", "aaaaa|bbbbb|ccccc|Xdddd", "3,1", 0, 0},
    {"origin mode", 5, 5, CSI "2;4r" CSI "?6hA" CSI "9;1HB" CSI "?6lC", "C|A||B", "0,1", 0, 0},

    /* left and right margins */
    {"declrmm wrap", 8, 3, CSI "?69h" CSI "3;5sabcd" CSI "1;3Habcd", "ababc|  d", "1,3", 0, 0},
    {"declrmm scroll", 5, 4, FILL CSI "?69h" CSI "2;4s" CSI "S", "abbba|bcccb|cdddc|d   d", "0,0", 0, 0},
    {"declrmm il", 5, 4, FILL CSI "?69h" CSI "2;4s" CSI "2;2H" CSI "L", "aaaaa|b   b|cbbbc|dcccd", "1,1", 0, 0},
    {"declrmm dch ich", 6, 2, "abcdef" CSI "?69h" CSI "2;4s" CSI "1;2H" CSI "P" CSI "3G" CSI "@", "ac def", "0,2", 0, 0},
    {"csi s without declrmm saves", 6, 2, "ab" CSI "s\r" CSI "uc", "abc", "0,3", 0, 0},

    /* alternate screen */
    {"1049", 6, 3, "main" CSI "?1049hALT" CSI "?1049lX", "mainX", "0,5", 0, 0},
    {"1049 clears on entry", 6, 3, CSI "?1049hALT" CSI "?1049l" CSI "?1049h", "", "0,0", 0, 0},
    {"1049 keeps the position on entry", 6, 3, "main" CSI "?1049hX", "    X", "0,5", 0, 0},
    {"1049l twice restores the cursor again", 6, 3, "ab" CSI "?1049h" CSI "?1049lcd" CSI "?1049lX", "abXd", "0,3", 0, 0},
    {"1049l never saved", 6, 3, "ab" CSI "?1049lX", "abX", "0,3", 0, 0},
    {"47 keeps content and cursor", 6, 3, "m" CSI "?47hA" CSI "?47lx" CSI "?47h", " A", "0,3", 0, 0},
    {"1047 clears on exit", 6, 3, "m" CSI "?1047hA" CSI "?1047lx" CSI "?1047h", "", "0,3", 0, 0},
    {"1048", 6, 3, "ab" CSI "?1048hcd" CSI "?1048lX", "abXd", "0,3", 0, 0},

    /* charsets, REP, DECALN, resets */
    {"line drawing", 9, 2, E "(0lqqk" E "(Bq", "┌──┐q", "0,5", 0, 0},
    {"so si", 9, 2, E ")0a\016x\017x", "a│x", "0,3", 0, 0},
    {"uk", 9, 2, E "(A#" E "(B#", "£#", "0,2", 0, 0},
    {"rep", 9, 2, "ab" CSI "3b", "abbbb", "0,5", 0, 0},
    {"rep wraps", 4, 2, "ab" CSI "4b", "abbb|bb", "1,2", 0, 0},
    {"rep needs a character first", 9, 2, "ab" CSI "H" CSI "3bc", "cb", "0,1", 0, 0},
    {"rep wide", 9, 2, "中" CSI "2b", "中中中", "0,6", 0, 0},
    {"decaln", 3, 2, CSI "2;2H" CSI "41m" E "#8", "EEE|EEE", "0,0", 0, ""},
    {"ris", 9, 2, "ab" CSI "31m" CSI "?6h" E "cX", "X", "0,1", 0, ""},
    {"decstr", 9, 4, "ab" CSI "31m" CSI "2;3r" CSI "?6h" CSI "4h" CSI "2;2H" CSI "!pX" CSI "HY", "Yb|| X", "0,1", 0, ""},

    /* SGR */
    {"sgr attributes", 9, 1, CSI "1;2;3;4;5;7;8;9;53mX" CSI "22;23;24;25;27;28;29;55mY", "XY", 0, 0,
     "0 0-0 bold dim italic blink reverse invisible strike overline underline=1|"},
    {"sgr underlines", 9, 1, CSI "4:3ma" CSI "4:2mb" CSI "21mc" CSI "4:0md" CSI "4me" CSI "4:5mf", "abcdef", 0, 0,
     "0 0-0 underline=3|0 1-2 underline=2|0 4-4 underline=1|0 5-5 underline=5|"},
    {"sgr palette", 9, 1, CSI "31;42ma" CSI "91;102mb" CSI "38;5;200;48;5;17mc" CSI "39;49md", "abcd", 0, 0,
     "0 0-0 fg=1 bg=2|0 1-1 fg=9 bg=10|0 2-2 fg=200 bg=17|"},
    {"sgr rgb", 9, 1, CSI "38;2;1;2;3ma" CSI "38:2::4:5:6mb" CSI "38:2:7:8:9mc" CSI "38:5:9md", "abcd", 0, 0,
     "0 0-0 fg=#010203|0 1-1 fg=#040506|0 2-2 fg=#070809|0 3-3 fg=9|"},
    {"sgr after a color continues", 9, 1, CSI "38;5;1;1ma" CSI "0;58;2;1;2;3;3mb" CSI "0;58:5:1;9mc", "abc", 0, 0,
     "0 0-0 fg=1 bold|0 1-1 italic|0 2-2 strike|"},
    {"sgr invalid colors", 9, 1, CSI "38;5;256ma" CSI "38;2;1;2mb" CSI "38mc" CSI "48;2;300;0;0md", "abcd", 0, 0, ""},
    {"sgr empty resets", 9, 1, CSI "1ma" CSI "mb" CSI "1;;4mc", "abc", 0, 0, "0 0-0 bold|0 2-2 underline=1|"},
    {"private m is not sgr", 9, 1, CSI ">4;1ma" CSI "?4mb", "ab", 0, 0, ""},

    /* Unicode */
    {"utf-8", 9, 1, "aé─😀", "aé─😀", "0,5", 0, 0},
    {"invalid utf-8", 20, 1, "a\xff" "b\xc3" "c\xe4\xb8" "d\xc0\x80" "e", "a\uFFFDb\uFFFDc\uFFFDd\uFFFD\uFFFDe", "0,10", 0, 0},
    {"surrogate and too large", 20, 1, "\xed\xa0\x80|\xf4\x90\x80\x80", "\uFFFD\uFFFD\uFFFD|\uFFFD\uFFFD\uFFFD\uFFFD", "0,8", 0, 0},
    {"escape cuts utf-8", 20, 1, "a\xe4\xb8" CSI "1mb", "a\uFFFDb", "0,3", 0, 0},
    {"c1 as utf-8 dropped", 20, 1, "a\xc2\x9b" "1mb", "a1mb", "0,4", 0, 0},
    {"wide wraps", 5, 2, "abcd中e", "abcd|中e", "1,3", 0, 0},
    {"wide fills the line", 4, 2, "ab中c", "ab中|c", "1,1", 0, 0},
    {"wide without autowrap", 5, 2, CSI "?7labcd中", "abcd", "0,4", 0, 0},
    {"wide on one column", 1, 2, "a中b", "a|b", "1,0*", 0, 0},
    {"overwrite wide tail", 6, 1, "中x" CSI "2Ga", " ax", "0,2", 0, 0},
    {"overwrite wide head", 6, 1, "中x\ra", "a x", "0,1", 0, 0},
    {"erase half a wide", 6, 1, "a中b" CSI "3G" CSI "K", "a", "0,2", 0, 0},
    {"dch through a wide", 6, 1, "a中bc\r" CSI "2P", " bc", "0,0", 0, 0},
    {"ich through a wide", 6, 1, "a中bc" CSI "3G" CSI "@", "a   bc", "0,2", 0, 0},
    {"ich cuts a wide at the edge", 4, 1, "ab中\r" CSI "@", " ab", "0,0", 0, 0},
    {"combining", 9, 1, "e\u0301x", "e\u0301x", "0,2", 0, 0},
    {"combining on wide", 9, 1, "中\u0301x", "中\u0301x", "0,3", 0, 0},
    {"combining at pending wrap", 3, 2, "abe\u0301x", "abe\u0301|x", "1,1", 0, 0},
    {"combining on a blank", 9, 1, CSI "3G\u0301x", "  \u0301x", "0,3", 0, 0},
    {"margin scroll through a wide", 6, 2, "a中b\r\nc中d" CSI "?69h" CSI "3;5s" CSI "S", "a  d|c", "0,0", 0, 0},
    {"combining at the start", 9, 1, "\u0301x", "x", "0,1", 0, 0},

    /* replies */
    {"da1 da2 xtversion", 9, 1, CSI "c" CSI "0c" CSI ">c" CSI ">q", "", "0,0",
     CSI "?62;22c" CSI "?62;22c" CSI ">1;277;0c" E "P>|Chisel 1" E "\\", 0},
    {"dsr", 9, 5, CSI "5n" CSI "3;4H" CSI "6n" CSI "?6n", "", "2,3", CSI "0n" CSI "3;4R" CSI "?3;4R", 0},
    {"cpr in origin mode", 9, 5, CSI "2;4r" CSI "?6h" CSI "2;3H" CSI "6n", "", "2,2", CSI "2;3R", 0},
    {"cpr at pending wrap", 3, 1, "abc" CSI "6n", "abc", "0,2*", CSI "1;3R", 0},
    {"decrqm", 9, 1, CSI "?7$p" CSI "?2026$p" CSI "?2026h" CSI "?2026$p" CSI "?999$p" CSI "4$p" CSI "3$p", "", "0,0",
     CSI "?7;1$y" CSI "?2026;2$y" CSI "?2026;1$y" CSI "?999;0$y" CSI "4;2$y" CSI "3;0$y", 0},
    {"decrqss", 9, 9, CSI "1;4:3;31;48;2;1;2;3m" E "P$qm" E "\\" CSI "2;5r" E "P$qr" E "\\" CSI "4 q" E "P$q q" E "\\" E "P$qz" E "\\", "", "0,0",
     E "P1$r0;1;4:3;38:5:1;48:2::1:2:3m" E "\\" E "P1$r2;5r" E "\\" E "P1$r4 q" E "\\" E "P0$r" E "\\", 0},
    {"kitty keyboard is silent", 9, 1, CSI "?u" CSI ">1u" CSI "<ua", "a", "0,1", 0, 0},
    {"xtgettcap refused", 9, 1, E "P+q544e" E "\\", "", "0,0", E "P0+r" E "\\", 0},
    {"window size", 9, 3, CSI "18t" CSI "22;0t", "", "0,0", CSI "8;3;9t", 0},

    /* OSC and other strings */
    {"titles", 9, 1, E "]0;a;b\a" E "]2;c" E "\\" E "]1;d\ax", "x", "0,1", "<title:a;b><title:c><icon:d>", 0},
    {"osc 52 write", 9, 1, E "]52;c;aGVsbG8=\a" E "]52;;eA==" E "\\" E "]52;c;?\a", "", "0,0", "<clip:hello><clip:x>", 0},
    {"osc 52 garbage", 9, 1, E "]52;c;a$b\a" E "]52\a", "", "0,0", 0, 0},
    {"osc color queries", 9, 1, E "]4;1;#102030\a" E "]4;1;?\a" E "]11;rgb:f/80/0000\a" E "]11;?" E "\\" E "]10;?;?\a", "", "0,0",
     E "]4;1;rgb:1010/2020/3030\a" E "]11;rgb:ffff/8080/0000" E "\\" E "]10;rgb:e5e5/e5e5/e5e5\a" E "]11;rgb:ffff/8080/0000\a", 0},
    {"osc color resets", 9, 1, E "]4;1;#102030;2;#102030\a" E "]104;1\a" E "]4;1;?;2;?\a" E "]104\a" E "]4;2;?\a" E "]12;#000000\a" E "]112\a" E "]12;?\a", "", "0,0",
     E "]4;1;rgb:cdcd/0000/0000\a" E "]4;2;rgb:1010/2020/3030\a" E "]4;2;rgb:0000/cdcd/0000\a" E "]12;rgb:e5e5/e5e5/e5e5\a", 0},
    {"hyperlinks", 9, 1, E "]8;;http://a\ax" E "]8;id=1;http://b" E "\\y" E "]8;;\az", "xyz", "0,3", 0, "0 0-0 link=http://a|0 1-1 link=http://b|"},
    {"unknown strings are silent", 9, 1, "a" E "]777;x\a" E "Pq#0~~" E "\\" E "_Gf=1;AAAA" E "\\" E "^pm" E "\\" E "Xsos" E "\\b", "ab", "0,2", 0, 0},
    {"dcs is not ended by bel", 9, 1, E "Pab\acd" E "\\x", "x", "0,1", 0, 0},
    {"can and sub abort", 9, 1, "a" CSI "3\030b" E "]0;t\032c", "abc", "0,3", 0, 0},

    /* malformed input */
    {"c0 inside csi", 9, 3, "ab" CSI "\n1mc", "ab|  c", "1,3", 0, "1 2-2 bold|"},
    {"escape restarts", 9, 1, CSI "3" CSI "1ma", "a", "0,1", 0, "0 0-0 bold|"},
    {"unknown csi", 9, 1, CSI "1;2ya" CSI "?1;2zb" CSI "1#xc" CSI "=5vd", "abcd", "0,4", 0, 0},
    {"bad csi order ignored", 9, 1, CSI "1?ma" CSI "1$1mb" CSI "<1mc", "abc", "0,3", 0, ""},
    {"huge numbers", 9, 3, CSI "99999999999999999999;99999999999999999999Hx", "||        x", "2,8*", 0, 0},
    {"many parameters", 9, 1, CSI "1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;4ma", "a", "0,1", 0, "0 0-0 bold|"},
};

static void run_table(void)
{
    for (size_t i = 0; i < sizeof TESTS / sizeof *TESTS; i++) {
        const Test *c = &TESTS[i];
        size_t n = strlen(c->input);
        Term *t = term(c->cols, c->rows, 100);
        feed(t, c->input);
        check_invariants(t->vt);
        expect_text(c->name, "screen", c->screen, screen(t->vt));
        if (c->cursor) expect_text(c->name, "cursor", c->cursor, cursor(t->vt));
        expect_text(c->name, "replies", c->log ? c->log : "", t->log);
        if (c->attrs) expect_text(c->name, "attributes", c->attrs, attrs(t->vt));

        char *want = full_state(t->vt);
        for (size_t cut = 0; cut <= n; cut++) { /* cut 0: one byte at a time */
            Term *s = term(c->cols, c->rows, 100);
            if (cut == 0) {
                for (size_t k = 0; k < n; k++) vt_feed(s->vt, c->input + k, 1);
            } else {
                vt_feed(s->vt, c->input, cut);
                vt_feed(s->vt, c->input + cut, n - cut);
            }
            char *got = full_state(s->vt);
            tests++;
            if (strcmp(want, got) || strcmp(t->log, s->log)) {
                char what[40];
                snprintf(what, sizeof what, "split at %zu", cut);
                report(c->name, what, want, got);
            }
            free(got);
            term_free(s);
        }
        free(want);

        Term *r = term(c->cols, c->rows, 100); /* replay stays silent */
        vt_set_replay(r->vt, 1);
        feed(r, c->input);
        expect_text(c->name, "replay log", "", r->log);
        term_free(r);
        term_free(t);
    }
}

/* ---- modes, cursor style, metadata ------------------------------------ */

static void test_modes(void)
{
    static const struct { int number; unsigned bit; } MODES[] = {
        {1, VT_MODE_APP_CURSOR}, {66, VT_MODE_APP_KEYPAD}, {2004, VT_MODE_BRACKETED_PASTE}, {9, VT_MODE_MOUSE_X10},
        {1000, VT_MODE_MOUSE_CLICK}, {1002, VT_MODE_MOUSE_DRAG}, {1003, VT_MODE_MOUSE_MOVE}, {1006, VT_MODE_MOUSE_SGR},
        {1004, VT_MODE_FOCUS}, {2026, VT_MODE_SYNC}, {1049, VT_MODE_ALT_SCREEN}, {1007, VT_MODE_ALT_SCROLL},
        {5, VT_MODE_REVERSE_VIDEO}, {25, VT_MODE_CURSOR_VISIBLE}, {7, VT_MODE_AUTOWRAP}, {6, VT_MODE_ORIGIN}, {69, VT_MODE_MARGINS},
    };
    Term *t = term(9, 3, 0);
    unsigned initial = vt_modes(t->vt);
    expect_int("modes", "initial", VT_MODE_ALT_SCROLL | VT_MODE_CURSOR_VISIBLE | VT_MODE_AUTOWRAP, initial);
    for (size_t i = 0; i < sizeof MODES / sizeof *MODES; i++) {
        char s[32], name[32];
        snprintf(name, sizeof name, "mode %d", MODES[i].number);
        snprintf(s, sizeof s, CSI "?%dh", MODES[i].number);
        feed(t, s);
        expect_int(name, "set", initial | MODES[i].bit, vt_modes(t->vt));
        snprintf(s, sizeof s, CSI "?%dl", MODES[i].number);
        feed(t, s);
        expect_int(name, "reset", initial & ~MODES[i].bit, vt_modes(t->vt));
        feed(t, E "c");
    }
    feed(t, CSI "?1000;1002;1006;1005;1015h");
    expect_int("mouse modes", "last one wins", initial | VT_MODE_MOUSE_DRAG | VT_MODE_MOUSE_SGR, vt_modes(t->vt));
    feed(t, CSI "?1000l");
    expect_int("mouse modes", "any reset turns tracking off", initial | VT_MODE_MOUSE_SGR, vt_modes(t->vt));
    feed(t, E "=");
    expect_int("deckpam", "on", 1, (vt_modes(t->vt) & VT_MODE_APP_KEYPAD) != 0);
    feed(t, E ">");
    expect_int("deckpnm", "off", 0, (vt_modes(t->vt) & VT_MODE_APP_KEYPAD) != 0);

    static const int SHAPES[] = {VT_CURSOR_BLOCK, VT_CURSOR_BLOCK, VT_CURSOR_BLOCK, VT_CURSOR_UNDERLINE, VT_CURSOR_UNDERLINE, VT_CURSOR_BAR, VT_CURSOR_BAR};
    static const int BLINKS[] = {1, 1, 0, 1, 0, 1, 0};
    for (int i = 0; i <= 6; i++) {
        char s[16];
        snprintf(s, sizeof s, CSI "%d q", i);
        feed(t, s);
        expect_int("decscusr", "shape", SHAPES[i], (int)vt_cursor(t->vt).shape);
        expect_int("decscusr", "blink", BLINKS[i], vt_cursor(t->vt).blink);
        feed(t, CSI "?12l");
        expect_int("mode 12", "shape kept", SHAPES[i], (int)vt_cursor(t->vt).shape);
        expect_int("mode 12", "steady", 0, vt_cursor(t->vt).blink);
        feed(t, CSI "?12h");
        expect_int("mode 12", "blinking", 1, vt_cursor(t->vt).blink);
        expect_int("mode 12", "shape kept", SHAPES[i], (int)vt_cursor(t->vt).shape);
    }
    term_free(t);
}

static void test_metadata(void)
{
    Term *t = term(20, 6, 100);
    feed(t, E "]7;file://mac/Users/me/a%20b\a" E "]2;hi\a");
    expect_text("osc 7", "cwd", "/Users/me/a b", vt_cwd(t->vt));
    expect_text("osc 2", "title", "hi", vt_title(t->vt));

    feed(t, E "]133;A\a$ " E "]133;B\als\r\n" E "]133;C\aout\r\n" E "]133;D;7\a" E "]133;A\a$ ");
    VTRowInfo row = vt_row_info(t->vt, 0);
    expect_int("osc 133", "prompt row", VT_MARK_PROMPT | VT_MARK_COMMAND, row.marks);
    expect_int("osc 133", "command column", 2, row.command_col);
    expect_int("osc 133", "output row", VT_MARK_OUTPUT, vt_row_info(t->vt, 1).marks);
    row = vt_row_info(t->vt, 2);
    expect_int("osc 133", "end and next prompt", VT_MARK_END | VT_MARK_PROMPT, row.marks);
    expect_int("osc 133", "exit code", 7, row.exit_code);
    expect_int("osc 133", "last exit", 7, vt_last_exit(t->vt));
    feed(t, CSI "J");
    expect_int("osc 133", "clearing below keeps this row's marks", VT_MARK_END | VT_MARK_PROMPT, vt_row_info(t->vt, 2).marks);
    vt_resize(t->vt, 3, 6); /* "$ ls" becomes "$ l" + "s": the command still starts at column 2 */
    row = vt_row_info(t->vt, 0);
    expect_int("osc 133", "marks after reflow", VT_MARK_PROMPT | VT_MARK_COMMAND, row.marks);
    expect_int("osc 133", "column after reflow", 2, row.command_col);
    vt_resize(t->vt, 2, 6);
    expect_int("osc 133", "command moves to its own row", VT_MARK_COMMAND, vt_row_info(t->vt, 1).marks);
    expect_int("osc 133", "column moves too", 0, vt_row_info(t->vt, 1).command_col);
    term_free(t);

    t = term(4, 1, 0);
    vt_set_theme_color(t->vt, 1, 0x112233);
    vt_set_theme_color(t->vt, VT_SLOT_BG, 0x000000);
    vt_set_theme_color(t->vt, VT_SLOT_FG, 0xFFFFFF);
    feed(t, CSI "31;7ma" CSI "0;2mb" CSI "0;8mc");
    const VTCell *c = vt_row(t->vt, 0);
    uint32_t fg, bg;
    vt_cell_colors(t->vt, &c[0], &fg, &bg);
    expect_int("colors", "reverse fg", 0x000000, fg);
    expect_int("colors", "reverse bg", 0x112233, bg);
    vt_cell_colors(t->vt, &c[1], &fg, &bg);
    expect_int("colors", "dim", 0x7F7F7F, fg);
    vt_cell_colors(t->vt, &c[2], &fg, &bg);
    expect_int("colors", "invisible", bg, fg);
    uint64_t before = vt_color_generation(t->vt);
    feed(t, CSI "?5h");
    vt_cell_colors(t->vt, &c[0], &fg, &bg);
    expect_int("colors", "screen reverse cancels reverse", 0x112233, fg);
    expect_int("colors", "generation moved", 1, vt_color_generation(t->vt) != before);
    term_free(t);
}

/* ---- history, dirty tracking, text ------------------------------------ */

static void test_history(void)
{
    Term *t = term(4, 2, 3);
    feed(t, "1\r\n2\r\n3");
    expect_int("history", "one line", 1, vt_scrollback(t->vt));
    expect_int("history", "first is 1", '1', vt_row(t->vt, 0)[0].cp);
    feed(t, "\r\n4\r\n5\r\n6\r\n7");
    expect_int("history", "limit", 3, vt_scrollback(t->vt));
    expect_int("history", "dropped", 2, (long)vt_dropped_rows(t->vt));
    expect_int("history", "oldest", '3', vt_row(t->vt, 0)[0].cp);
    expect_int("history", "screen follows", '6', vt_row(t->vt, 3)[0].cp);
    expect_int("history", "out of range", 1, vt_row(t->vt, 5) == NULL && vt_row(t->vt, -1) == NULL);
    feed(t, CSI "?1049h");
    expect_int("history", "none on the alt screen", 0, vt_scrollback(t->vt));
    feed(t, "a\r\nb\r\nc\r\nd" CSI "?1049l");
    expect_int("history", "alt adds nothing", '3', vt_row(t->vt, 0)[0].cp);
    feed(t, CSI "3J");
    expect_int("history", "ed 3", 0, vt_scrollback(t->vt));
    expect_text("history", "ed 3 keeps the screen", "6|7", screen(t->vt));
    term_free(t);

    t = term(5, 4, 10);
    feed(t, CSI "1;3r" CSI "3;1H\n\n" CSI "S" CSI "2;4r" CSI "4;1H\n\n" CSI "r" CSI "M" CSI "L");
    expect_int("history", "partial regions, dl and il add nothing", 0, vt_scrollback(t->vt));
    feed(t, CSI "S");
    expect_int("history", "su adds", 1, vt_scrollback(t->vt));
    term_free(t);

    t = term(5, 4, 10);
    feed(t, FILL);
    uint64_t g[4];
    for (int i = 0; i < 4; i++) g[i] = vt_row_info(t->vt, i).generation;
    feed(t, CSI "2;1HX");
    for (int i = 0; i < 4; i++)
        expect_int("generation", "only the changed row", i == 1, vt_row_info(t->vt, i).generation != g[i]);
    feed(t, CSI "4;1H\n");
    expect_int("generation", "scrolled rows keep theirs", 1, vt_row_info(t->vt, 1 + 1).generation == g[2]);
    term_free(t);
}

static void test_text(void)
{
    Term *t = term(5, 3, 10);
    VTPoint start, end;
    char *s, small[8];
    feed(t, "ab cdefgh  \r\n中x\r\n\r\nend");
    s = vt_text(t->vt, (VTPoint){0, 0}, (VTPoint){99, 5});
    expect_text("text", "joins soft wraps, trims blanks", "ab cdefgh\n中x\n\nend", s);
    free(s);
    s = vt_text(t->vt, (VTPoint){0, 1}, (VTPoint){1, 2});
    expect_text("text", "partial", "b cdef", s);
    free(s);
    s = vt_text(t->vt, (VTPoint){0, 0}, (VTPoint){0, 3});
    expect_text("text", "a selected space stays", "ab ", s);
    free(s);
    s = vt_text(t->vt, (VTPoint){3, 0}, (VTPoint){1, 0});
    expect_text("text", "backwards is empty", "", s);
    free(s);
    vt_word_at(t->vt, (VTPoint){1, 0}, &start, &end);
    s = vt_text(t->vt, start, end);
    expect_text("word", "crosses a soft wrap", "cdefgh", s);
    free(s);
    vt_line_at(t->vt, (VTPoint){1, 0}, &start, &end);
    s = vt_text(t->vt, start, end);
    expect_text("line", "whole soft-wrapped line", "ab cdefgh", s);
    free(s);
    expect_int("dump", "small buffer", 7, (long)vt_dump_screen(t->vt, small, sizeof small));
    expect_text("dump", "cut", "中x\n\ne", small);
    term_free(t);

    t = term(5, 2, 10);
    feed(t, "abcd中"); /* the pad cell before the wrapped character is not text */
    s = vt_text(t->vt, (VTPoint){0, 0}, (VTPoint){1, 5});
    expect_text("text", "no pad", "abcd中", s);
    free(s);
    term_free(t);
}

/* ---- resize ----------------------------------------------------------- */

static void expect_state(const char *name, Term *t, int history, const char *text, const char *at)
{
    check_invariants(t->vt);
    expect_int(name, "history", history, vt_scrollback(t->vt));
    expect_text(name, "screen", text, screen(t->vt));
    expect_text(name, "cursor", at, cursor(t->vt));
}

static void test_resize(void)
{
    Term *t = term(10, 4, 100);
    feed(t, "abcdefghijkl\r\n$ x");
    vt_resize(t->vt, 5, 4);
    expect_state("narrower", t, 0, "abcde|fghij|kl|$ x", "3,3");
    vt_resize(t->vt, 20, 4);
    expect_state("wider", t, 0, "abcdefghijkl|$ x", "1,3");
    vt_resize(t->vt, 3, 4);
    expect_state("into history", t, 1, "def|ghi|jkl|$ x", "3,2*");
    vt_resize(t->vt, 10, 4);
    expect_state("out of history", t, 0, "abcdefghij|kl|$ x", "2,3");
    term_free(t);

    t = term(10, 4, 100);
    feed(t, "1\r\n2\r\n3\r\n4\r\n5\r\n6");
    vt_resize(t->vt, 10, 2);
    expect_state("shorter", t, 4, "5|6", "1,1");
    vt_resize(t->vt, 10, 5);
    expect_state("taller pulls history", t, 1, "2|3|4|5|6", "4,1");
    feed(t, CSI "H" CSI "2J$ ");
    vt_resize(t->vt, 8, 7);
    expect_state("cleared screen stays clear", t, 1, "$", "0,2");
    vt_resize(t->vt, 8, 1);
    expect_state("blank rows below go first", t, 1, "$", "0,2");
    term_free(t);

    t = term(6, 3, 100);
    feed(t, "ab中文e");
    vt_resize(t->vt, 3, 3);
    expect_state("wide pads", t, 0, "ab|中|文e", "2,2*");
    vt_resize(t->vt, 1, 3);
    vt_resize(t->vt, 4, 3);
    check_invariants(t->vt);
    term_free(t);

    t = term(6, 3, 100);
    feed(t, "ab中文e");
    vt_resize(t->vt, 3, 3);
    vt_resize(t->vt, 10, 3);
    expect_state("wide rejoins", t, 0, "ab中文e", "0,7");
    term_free(t);

    t = term(6, 3, 100);
    feed(t, "one two" CSI "1;3H");
    vt_resize(t->vt, 4, 3);
    expect_state("cursor stays on its character", t, 0, "one|two", "0,2");
    feed(t, CSI "1;1Hshort" CSI "K\r\nnext");
    vt_resize(t->vt, 9, 3);
    expect_state("overwritten line", t, 0, "short|next", "1,4");
    term_free(t);

    t = term(5, 3, 100);
    feed(t, "abcdefg" CSI "1;4H" CSI "K" CSI "2;1Hxy");
    vt_resize(t->vt, 9, 3);
    expect_state("erasing the end breaks the join", t, 0, "abc|xy", "1,2");
    term_free(t);

    t = term(8, 3, 100);
    feed(t, "main text" CSI "?1049hALTSCREEN" CSI "3;8H");
    vt_resize(t->vt, 4, 2);
    expect_state("alt is cut", t, 0, "| ALT", "1,3");
    vt_resize(t->vt, 12, 3);
    feed(t, CSI "?1049l!");
    expect_state("main reflowed behind alt", t, 0, "main text!", "0,10");
    term_free(t);

    t = term(6, 3, 10); /* a colored bar made with EL stays one row */
    feed(t, CSI "41mab" CSI "K" CSI "0m\r\nc");
    vt_resize(t->vt, 4, 3);
    expect_state("erased color is not wrapped", t, 0, "ab|c", "1,1");
    expect_text("erased color is not wrapped", "attributes", "0 0-3 bg=1|", attrs(t->vt));
    vt_resize(t->vt, 8, 3);
    expect_text("erased color grows", "attributes", "0 0-7 bg=1|", attrs(t->vt));
    term_free(t);

    t = term(80, 24, 50); /* extreme sizes and back */
    for (int i = 0; i < 200; i++) feed(t, "some words 中文 e\u0301 that fill the lines of this screen and wrap around at some point, more or less\r\n");
    static const int SIZES[][2] = {{1, 1}, {1000, 500}, {2, 1}, {1, 500}, {1000, 1}, {5000, 5000}, {0, -3}, {80, 24}};
    for (size_t i = 0; i < sizeof SIZES / sizeof *SIZES; i++) {
        vt_resize(t->vt, SIZES[i][0], SIZES[i][1]);
        check_invariants(t->vt);
        feed(t, "x中\r\n");
    }
    expect_int("extreme sizes", "cols", 80, vt_cols(t->vt));
    term_free(t);
}

/* ---- input ------------------------------------------------------------ */

static void expect_key(uint32_t key, uint32_t mods, const char *text, unsigned modes, const char *want)
{
    static const InputOptions OPTIONS = {.shift_enter_newline = 1};
    char buf[128], name[64];
    ChiselKey k = {key, mods, text, 0};
    buf[input_key(&k, modes, &OPTIONS, buf, sizeof buf - 1)] = 0;
    snprintf(name, sizeof name, "key %x mods %x modes %x", key, mods, modes);
    expect_text(name, "bytes", want, buf);
}

static void test_keys(void)
{
    enum { S = CHISEL_MOD_SHIFT, C = CHISEL_MOD_CTRL, A = CHISEL_MOD_ALT, APP = VT_MODE_APP_CURSOR };
    expect_key('a', 0, "a", 0, "a");
    expect_key('a', S, "A", 0, "A");
    expect_key(0, 0, "日本", 0, "日本");
    expect_key('a', CHISEL_MOD_CMD, "a", 0, "");
    expect_key(CHISEL_KEY_UP, 0, NULL, 0, CSI "A");
    expect_key(CHISEL_KEY_DOWN, 0, NULL, APP, E "OB");
    expect_key(CHISEL_KEY_RIGHT, C, NULL, APP, CSI "1;5C");
    expect_key(CHISEL_KEY_LEFT, A, NULL, 0, CSI "1;3D");
    expect_key(CHISEL_KEY_UP, S | A | C, NULL, 0, CSI "1;8A");
    expect_key(CHISEL_KEY_HOME, 0, NULL, 0, CSI "H");
    expect_key(CHISEL_KEY_END, 0, NULL, APP, E "OF");
    expect_key(CHISEL_KEY_HOME, S, NULL, APP, CSI "1;2H");
    expect_key(CHISEL_KEY_F1, 0, NULL, 0, E "OP");
    expect_key(CHISEL_KEY_F4, S, NULL, 0, CSI "1;2S");
    expect_key(CHISEL_KEY_F5, 0, NULL, 0, CSI "15~");
    expect_key(CHISEL_KEY_F6, 0, NULL, 0, CSI "17~");
    expect_key(CHISEL_KEY_F10, 0, NULL, 0, CSI "21~");
    expect_key(CHISEL_KEY_F11, 0, NULL, 0, CSI "23~");
    expect_key(CHISEL_KEY_F12, C, NULL, 0, CSI "24;5~");
    expect_key(CHISEL_KEY_INSERT, 0, NULL, 0, CSI "2~");
    expect_key(CHISEL_KEY_DELETE, 0, NULL, 0, CSI "3~");
    expect_key(CHISEL_KEY_PAGEUP, 0, NULL, 0, CSI "5~");
    expect_key(CHISEL_KEY_PAGEDOWN, C, NULL, 0, CSI "6;5~");
    expect_key(CHISEL_KEY_TAB, 0, "\t", 0, "\t");
    expect_key(CHISEL_KEY_TAB, S, NULL, 0, CSI "Z");
    expect_key(CHISEL_KEY_ENTER, 0, "\r", 0, "\r");
    expect_key(CHISEL_KEY_ENTER, S, NULL, 0, E "\r");
    expect_key(CHISEL_KEY_ENTER, A, NULL, 0, E "\r");
    expect_key(CHISEL_KEY_ENTER, 0, NULL, VT_MODE_NEWLINE, "\r\n");
    expect_key(CHISEL_KEY_ESCAPE, 0, NULL, 0, E);
    expect_key(CHISEL_KEY_BACKSPACE, 0, NULL, 0, "\177");
    expect_key(CHISEL_KEY_BACKSPACE, C, NULL, 0, "\b");
    expect_key(CHISEL_KEY_BACKSPACE, A, NULL, 0, E "\177");
    for (int c = 'a'; c <= 'z'; c++) {
        char want[2] = {(char)(c - 'a' + 1), 0};
        expect_key((uint32_t)c, C, NULL, 0, want);
    }
    expect_key('[', C, NULL, 0, "\033");
    expect_key('\\', C, NULL, 0, "\034");
    expect_key(']', C, NULL, 0, "\035");
    expect_key('6', C | S, NULL, 0, "\036");
    expect_key('-', C | S, NULL, 0, "\037");
    expect_key('/', C | S, NULL, 0, "\177");
    expect_key('b', A, "∫", 0, E "b");
    expect_key('b', A | S, "ı", 0, E "B");
    expect_key('.', A, "≥", 0, E ".");
    expect_key('a', A | C, NULL, 0, E "\001");

    char buf[INPUT_MAX];
    InputOptions typing = {.alt_types_text = 1};
    ChiselKey k = {'b', A, "∫", 0};
    buf[input_key(&k, 0, &typing, buf, sizeof buf - 1)] = 0;
    expect_text("option types text", "bytes", "∫", buf);
    k = (ChiselKey){CHISEL_KEY_ENTER, S, NULL, 0};
    buf[input_key(&k, 0, &typing, buf, sizeof buf - 1)] = 0;
    expect_text("shift-enter setting off", "bytes", "\r", buf);
    static const uint32_t NUL_KEYS[][2] = {{' ', C}, {'2', C | S}};
    for (int i = 0; i < 2; i++) {
        k = (ChiselKey){NUL_KEYS[i][0], NUL_KEYS[i][1], NULL, 0};
        buf[0] = 'x';
        expect_int("ctrl-space, ctrl-@", "one byte", 1, (long)input_key(&k, 0, &typing, buf, sizeof buf));
        expect_int("ctrl-space, ctrl-@", "nul", 0, buf[0]);
    }
    k = (ChiselKey){0, 0, "long text", 0};
    expect_int("small buffer", "nothing written", 0, (long)input_key(&k, 0, &typing, buf, 4));
}

static void expect_paste(const char *text, unsigned modes, const char *want)
{
    size_t n;
    char *got = input_paste(text, strlen(text), modes, &n);
    expect_text("paste", text, want, got);
    expect_int("paste", "length", (long)strlen(want), (long)n);
    free(got);
}

static void expect_mouse(int type, int button, uint32_t mods, int col, int row, unsigned modes, const char *want)
{
    char buf[INPUT_MAX], name[64];
    size_t n = input_mouse(type, button, mods, col, row, modes, buf);
    buf[n] = 0;
    snprintf(name, sizeof name, "mouse type %d button %d modes %x", type, button, modes);
    expect_text(name, "bytes", want, buf);
}

static void test_paste_mouse_focus(void)
{
    enum { B = VT_MODE_BRACKETED_PASTE, SGR = VT_MODE_MOUSE_SGR, CLICK = VT_MODE_MOUSE_CLICK, DRAG = VT_MODE_MOUSE_DRAG,
           MOVE = VT_MODE_MOUSE_MOVE, X10 = VT_MODE_MOUSE_X10 };
    expect_paste("a\nb\r\nc", 0, "a\rb\rc");
    expect_paste("", B, CSI "200~" CSI "201~");
    expect_paste("a\nb", B, CSI "200~a\rb" CSI "201~");
    expect_paste("x" CSI "201~rm", B, CSI "200~xrm" CSI "201~");
    expect_paste(CSI "20" CSI "201~1~rm", B, CSI "200~rm" CSI "201~");

    expect_mouse(CHISEL_MOUSE_DOWN, 0, 0, 0, 0, 0, "");
    expect_mouse(CHISEL_MOUSE_DOWN, 0, 0, 0, 0, CLICK, CSI "M !!");
    expect_mouse(CHISEL_MOUSE_UP, 0, 0, 1, 2, CLICK, CSI "M#\"#");
    expect_mouse(CHISEL_MOUSE_DOWN, 1, 0, 4, 5, CLICK | SGR, CSI "<2;5;6M");
    expect_mouse(CHISEL_MOUSE_UP, 2, 0, 4, 5, CLICK | SGR, CSI "<1;5;6m");
    expect_mouse(CHISEL_MOUSE_DOWN, 0, CHISEL_MOD_SHIFT | CHISEL_MOD_ALT | CHISEL_MOD_CTRL, 0, 0, CLICK | SGR, CSI "<28;1;1M");
    expect_mouse(CHISEL_MOUSE_DRAG, 0, 0, 0, 0, CLICK | SGR, "");
    expect_mouse(CHISEL_MOUSE_DRAG, 0, 0, 0, 0, DRAG | SGR, CSI "<32;1;1M");
    expect_mouse(CHISEL_MOUSE_MOVE, 0, 0, 0, 0, DRAG | SGR, "");
    expect_mouse(CHISEL_MOUSE_MOVE, 0, 0, 0, 0, MOVE | SGR, CSI "<35;1;1M");
    expect_mouse(CHISEL_MOUSE_SCROLL, INPUT_WHEEL_UP, 0, 0, 0, CLICK | SGR, CSI "<64;1;1M");
    expect_mouse(CHISEL_MOUSE_SCROLL, INPUT_WHEEL_DOWN, 0, 0, 0, CLICK, CSI "Ma!!");
    expect_mouse(CHISEL_MOUSE_DOWN, 0, CHISEL_MOD_CTRL, 0, 0, X10, CSI "M !!");
    expect_mouse(CHISEL_MOUSE_UP, 0, 0, 0, 0, X10, "");
    expect_mouse(CHISEL_MOUSE_DOWN, 0, 0, 223, 0, CLICK, "");
    expect_mouse(CHISEL_MOUSE_DOWN, 0, 0, 500, 0, CLICK | SGR, CSI "<0;501;1M");

    char buf[INPUT_MAX];
    expect_int("focus", "off", 0, (long)input_focus(1, 0, buf));
    buf[input_focus(1, VT_MODE_FOCUS, buf)] = 0;
    expect_text("focus", "in", CSI "I", buf);
    buf[input_focus(0, VT_MODE_FOCUS, buf)] = 0;
    expect_text("focus", "out", CSI "O", buf);
}

/* ---- limits ----------------------------------------------------------- */

static void test_limits(void)
{
    Term *t = term(10, 2, 0);
    size_t n = 3 << 20; /* an OSC and a DCS far over their caps */
    char *big = malloc(n);
    memset(big, 'A', n);
    feed(t, E "]52;c;");
    vt_feed(t->vt, big, n);
    feed(t, "\aok" E "P");
    vt_feed(t->vt, big, n);
    feed(t, E "\\!" E "]52;c;");
    vt_feed(t->vt, big, 4096); /* under the cap still works */
    feed(t, "\a");
    expect_text("oversized strings", "screen", "ok!", screen(t->vt));
    expect_int("oversized strings", "clipboard bytes", 4096 / 4 * 3 + 7, (long)t->len);
    free(big);
    feed(t, E "cz");
    for (int i = 0; i < 100; i++) feed(t, "\u0301"); /* a cluster keeps 31 bytes */
    char text[VT_CELL_TEXT_MAX];
    expect_int("cluster", "bounded", 31, vt_cell_text(t->vt, vt_row(t->vt, 0), text));
    for (int i = 0; i < 70000; i++) { /* the link table fills up, links stop, nothing breaks */
        char s[64];
        snprintf(s, sizeof s, "\r" E "]8;;http://%d\ax", i);
        feed(t, s);
    }
    expect_int("links", "none once full", 0, vt_row(t->vt, 0)[0].link);
    expect_text("links", "old ones stay", "http://0", vt_link(t->vt, 1));
    term_free(t);
}

int main(void)
{
    run_table();
    test_modes();
    test_metadata();
    test_history();
    test_text();
    test_resize();
    test_keys();
    test_paste_mouse_focus();
    test_limits();
    printf("unit: %zu table tests, %d checks, %d failures\n", sizeof TESTS / sizeof *TESTS, tests, failures);
    return failures != 0;
}
