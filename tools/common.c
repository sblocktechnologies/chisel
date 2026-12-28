/* common.c: see common.h. */
#include "common.h"

#include <stdlib.h>
#include <string.h>

uint8_t *read_all(FILE *f, size_t *n)
{
    size_t cap = 65536, len = 0, got;
    uint8_t *buf = malloc(cap);
    while (buf && (got = fread(buf + len, 1, cap - len, f)) > 0) {
        len += got;
        if (len == cap) buf = realloc(buf, cap *= 2);
    }
    if (!buf) abort();
    *n = len;
    return buf;
}

void print_screen(const VT *vt, FILE *out)
{
    size_t cap = (size_t)vt_cols(vt) * (size_t)vt_rows(vt) * VT_CELL_TEXT_MAX + (size_t)vt_rows(vt) + 1;
    char *buf = malloc(cap);
    if (!buf) abort();
    size_t n = vt_dump_screen(vt, buf, cap);
    fwrite(buf, 1, n, out);
    fputc('\n', out);
    free(buf);
}

static void print_color(FILE *out, const char *name, VTColor c)
{
    if (VT_IS_PALETTE(c)) fprintf(out, " %s=%u", name, c & 0xFF);
    if (VT_IS_RGB(c)) fprintf(out, " %s=#%06x", name, c & 0xFFFFFF);
}

static void print_style(FILE *out, const VT *vt, const VTCell *c)
{
    static const struct { int bit; const char *name; } NAMES[] = {
        {VT_BOLD, "bold"}, {VT_DIM, "dim"}, {VT_ITALIC, "italic"}, {VT_BLINK, "blink"},
        {VT_REVERSE, "reverse"}, {VT_INVISIBLE, "invisible"}, {VT_STRIKE, "strike"},
        {VT_OVERLINE, "overline"},
    };
    print_color(out, "fg", c->fg);
    print_color(out, "bg", c->bg);
    for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++)
        if (c->attrs & NAMES[i].bit) fprintf(out, " %s", NAMES[i].name);
    if (VT_UNDERLINE_STYLE(c->attrs)) fprintf(out, " underline=%d", VT_UNDERLINE_STYLE(c->attrs));
    if (c->link) fprintf(out, " link=%s", vt_link(vt, c->link));
}

static int same_style(const VTCell *a, const VTCell *b)
{
    int mask = ~(VT_WIDE | VT_WIDE_TAIL | VT_WRAP_PAD);
    return a->fg == b->fg && a->bg == b->bg && a->link == b->link &&
           (a->attrs & mask) == (b->attrs & mask);
}

void print_attrs(const VT *vt, FILE *out)
{
    static const VTCell PLAIN = {0};
    for (int r = 0; r < vt_rows(vt); r++) {
        const VTCell *cells = vt_row(vt, vt_scrollback(vt) + r);
        for (int x = 0, end; x < vt_cols(vt); x = end) {
            for (end = x + 1; end < vt_cols(vt) && same_style(&cells[x], &cells[end]); end++) { }
            if (same_style(&cells[x], &PLAIN)) continue;
            fprintf(out, "%d %d-%d", r, x, end - 1);
            print_style(out, vt, &cells[x]);
            fputc('\n', out);
        }
    }
}

void print_cursor(const VT *vt, FILE *out)
{
    static const char *const SHAPES[] = {"block", "underline", "bar"};
    VTCursor c = vt_cursor(vt);
    fprintf(out, "cursor %d %d%s%s %s%s\n", c.row, c.col, c.pending_wrap ? " pending" : "",
            c.visible ? "" : " hidden", SHAPES[c.shape], c.blink ? " blink" : "");
}

char *full_state(const VT *vt)
{
    char *buf = NULL, text[VT_CELL_TEXT_MAX];
    size_t n = 0;
    FILE *out = open_memstream(&buf, &n);
    if (!out) abort();
    fprintf(out, "%dx%d history %d dropped %llu modes %x title '%s' cwd '%s' exit %d\n", vt_cols(vt),
            vt_rows(vt), vt_scrollback(vt), (unsigned long long)vt_dropped_rows(vt), vt_modes(vt),
            vt_title(vt), vt_cwd(vt), vt_last_exit(vt));
    print_cursor(vt, out);
    for (int i = 0; i < VT_SLOT_COUNT; i++) fprintf(out, "%x ", vt_color(vt, i));
    for (int r = 0; r < vt_total_rows(vt); r++) {
        VTRowInfo info = vt_row_info(vt, r);
        const VTCell *cells = vt_row(vt, r);
        fprintf(out, "\nrow %d wrap %d marks %d %d %d:", r, info.wrapped, info.marks,
                info.marks & VT_MARK_COMMAND ? info.command_col : 0, info.exit_code);
        for (int x = 0; x < vt_cols(vt); x++) {
            const VTCell *c = &cells[x];
            vt_cell_text(vt, c, text);
            fprintf(out, "[%s %x %x %x %x %d]", text, c->cp & VT_CLUSTER ? 0 : c->cp, c->fg, c->bg,
                    c->attrs, c->link);
        }
    }
    fclose(out);
    return buf;
}

size_t next_token(const uint8_t *p, size_t n)
{
    if (n <= 1) return n;
    if (p[0] >= 0xC2) {
        size_t want = p[0] >= 0xF0 ? 4 : p[0] >= 0xE0 ? 3 : 2, i = 1;
        while (i < want && i < n && (p[i] & 0xC0) == 0x80) i++;
        return i;
    }
    if (p[0] != 0x1B) return 1;
    size_t i = 1;
    if (p[1] == '[') {
        for (i = 2; i < n && (p[i] < 0x40 || p[i] > 0x7E); i++) { }
    } else if (strchr("]PX^_k", p[1]) && p[1]) {
        for (i = 2; i < n; i++) {
            if (p[i] == 0x07 && p[1] == ']') break;
            if (p[i] == 0x1B) {
                i++;
                break;
            }
        }
    } else {
        while (i < n && p[i] >= 0x20 && p[i] < 0x30) i++;
    }
    return i < n ? i + 1 : n;
}

/* Does a wide character straddle the boundary before column x? */
static int straddles(const VT *vt, int screen_row, int x)
{
    if (x <= 0 || x >= vt_cols(vt)) return 0;
    return vt_row(vt, vt_scrollback(vt) + screen_row)[x].attrs & VT_WIDE_TAIL;
}

const char *tmux_differs(const VT *vt, const uint8_t *t, size_t n)
{
    VTCursor cursor = vt_cursor(vt);
    int csi = n >= 3 && t[0] == 0x1B && t[1] == '[';
    int final = t[n - 1];
    int private = csi && t[2] == '?';
    int text = t[0] >= 0x20 && t[0] != 0x7F;

    if (cursor.pending_wrap && !text && t[0] != '\r' && !(csi && strchr("Hfm", final)))
        return "after filling the last column tmux keeps the cursor one past it; xterm keeps it on it";
    VTDebug d = vt_debug(vt);
    unsigned modes = vt_modes(vt);
    int outside = cursor.row < d.top || cursor.row > d.bottom;

    if (text && cursor.row == d.bottom && d.pen.bg &&
        (cursor.pending_wrap || cursor.col == vt_cols(vt) - 1))
        return "a wrap that scrolls: xterm fills the new line with the background color, tmux does not";
    if (text) {
        uint32_t cp = t[0] < 0x80 ? t[0] : t[0] >= 0xF0 ? 0x1F600 : t[0] >= 0xE0 ? (t[0] & 0xFu) << 12 | (t[1] & 0x3Fu) << 6 | (t[2] & 0x3Fu)
                                                                                 : (t[0] & 0x1Fu) << 6 | (t[1] & 0x3Fu);
        int width = vt_char_width(cp);
        int will_wrap = (cursor.pending_wrap || cursor.col + width > vt_cols(vt)) && (modes & VT_MODE_AUTOWRAP);
        int row = will_wrap && cursor.row < vt_rows(vt) - 1 ? cursor.row + 1 : cursor.row, col = will_wrap ? 0 : cursor.col;
        if (width == 0 && !(modes & VT_MODE_AUTOWRAP) && cursor.col == vt_cols(vt) - 1)
            return "combining mark at the last column without autowrap: tmux adds it one cell early";
        if (width == 0 && straddles(vt, row, col))
            return "combining mark with the cursor inside a wide character: tmux drops it";
        if ((modes & VT_MODE_INSERT) && col + 2 * width >= vt_cols(vt))
            return "insert mode at the right edge: tmux shifts before it wraps and keeps cut wide characters";
        if ((modes & VT_MODE_INSERT) && (will_wrap || straddles(vt, row, vt_cols(vt) - width)))
            return "insert mode at the right edge: tmux shifts before it wraps and keeps cut wide characters";
        if (width && (straddles(vt, row, col) || straddles(vt, row, col + width)))
            return "overwriting half a wide character: xterm keeps the other half's colors, tmux resets them";
    }
    if (t[0] == '\b' && cursor.col == 0)
        return "BS in column 0: tmux goes back over a wrapped line, xterm stays";
    if (t[0] == '\t' && (modes & VT_MODE_INSERT))
        return "tab in insert mode: tmux stores one cell and shifts it as one";
    if (t[0] == '\t' && vt_row(vt, vt_scrollback(vt) + cursor.row)[cursor.col].bg)
        return "tab over colored blanks: tmux stores a tab character and overwriting it later drops the color";
    if (n == 8 && !memcmp(t, "\033[?1049", 7) && (modes & VT_MODE_ORIGIN))
        return "1049 in origin mode: xterm saves and restores the mode with the cursor";
    if (n == 8 && !memcmp(t, "\033[?1049h", 8) && (d.pen.bg || (modes & VT_MODE_ALT_SCREEN)))
        return "1049h: xterm clears with the current background, and again when already on the alt screen";
    int count = csi && !private ? atoi((const char *)t + 2) : 0, room = vt_cols(vt) - cursor.col;
    if (csi && final == '@' && count * 2 > room)
        return "ICH by more than half the rest of the line: tmux leaves old cells behind";
    if (csi && final == 'b' && count * 2 > room) /* it may repeat a wide character */
        return "REP past the margin: xterm wraps, tmux stops";
    for (int x = 0; csi && final == 'b' && x <= (count ? count : 1) * 2; x++)
        if (straddles(vt, cursor.row, cursor.col + x))
            return "REP over half a wide character: as for overwriting";
    if (csi && final == 'b' && cursor.col > 0 &&
        (vt_row(vt, vt_scrollback(vt) + cursor.row)[cursor.col - 1].cp & VT_CLUSTER))
        return "REP after a combining mark: tmux repeats the mark, we repeat the character";
    if (csi && !private && strchr("JKXP@", final)) {
        int x = cursor.col, y = cursor.row, to = x + (count ? count : 1);
        int left = strchr("JK", final) && count == 1;
        if (straddles(vt, y, x) || straddles(vt, y, left ? x + 1 : final == '@' ? vt_cols(vt) - (to - x) : to))
            return "erasing or shifting half a wide character: tmux keeps the whole character";
    }
    if (csi && !private && outside && strchr("LM", final))
        return "IL and DL outside the scroll region: xterm ignores them";
    if (csi && final == 'r' && (modes & VT_MODE_ORIGIN))
        return "DECSTBM in origin mode: xterm homes to the region, tmux to the screen";
    if (n == 4 && !memcmp(t, "\033[!p", 4))
        return "DECSTR: xterm also resets colors and attributes";
    if (csi && !private && strchr("ea", final))
        return "VPR and HPR are missing in tmux";
    if (csi && final == 'r' && n > 4 && t[n - 2] == '0' && t[n - 3] == ';')
        return "tmux rejects an explicit 0 bottom margin; xterm takes it as the default";
    return NULL;
}

static void fail(const char *what, int row, int col)
{
    fprintf(stderr, "invariant broken: %s at row %d col %d\n", what, row, col);
    abort();
}

void check_invariants(const VT *vt)
{
    VTCursor c = vt_cursor(vt);
    int cols = vt_cols(vt);
    if (c.row < 0 || c.row >= vt_rows(vt) || c.col < 0 || c.col >= cols) fail("cursor", c.row, c.col);
    for (int r = 0; r < vt_total_rows(vt); r++) {
        const VTCell *cells = vt_row(vt, r);
        for (int x = 0; x < cols; x++) {
            int wide = cells[x].attrs & VT_WIDE, tail = cells[x].attrs & VT_WIDE_TAIL;
            if (wide && (x + 1 >= cols || !(cells[x + 1].attrs & VT_WIDE_TAIL))) fail("wide without tail", r, x);
            if (tail && (x == 0 || !(cells[x - 1].attrs & VT_WIDE))) fail("tail without wide", r, x);
            if (tail && cells[x].cp) fail("tail with text", r, x);
            if (cells[x].link && !vt_link(vt, cells[x].link)) fail("dangling link", r, x);
        }
    }
}
