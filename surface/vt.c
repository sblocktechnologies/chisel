/* vt.c: escape-sequence parser, screen grid, scrollback. See vt.h for the API.
 *
 * Reading order: data structures, rows and blanks, scrolling, printing,
 * erasing, cursor movement, modes, SGR, CSI, ESC, OSC, DCS, the parser state
 * machine, resize with reflow, then the read-only API.
 *
 * Behaviour follows xterm. Coordinates are 0-based inside this file.
 */
#include "vt.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PARAMS   32
#define MAX_PARAM    65535
#define MAX_OSC      (1 << 20) /* clipboard writes can be large */
#define MAX_DCS      4096
#define MAX_INTERNED 65535     /* cluster and link ids must fit in 16 bits */
#define REPLACEMENT  0xFFFD

/* ---- data structures -------------------------------------------------- */

typedef struct Line {
    VTCell  *cells;       /* always vt->cols cells */
    uint64_t gen;
    int32_t  exit_code;
    uint16_t command_col;
    uint8_t  wrapped;
    uint8_t  marks;
} Line;

typedef struct Cursor {
    int     x, y;
    int     pending;      /* deferred wrap: x is the last column, already filled */
    VTCell  pen;          /* colors, attributes and link for new cells; cp is 0 */
    uint8_t charset[4];   /* G0..G3: 'B' ASCII, '0' line drawing, 'A' UK */
    uint8_t gl;           /* which of G0..G3 is active */
    uint8_t origin;       /* only used in saved cursors */
    uint8_t saved;        /* a saved cursor that has been set */
} Cursor;

/* Append-only set of strings. Ids are 1..count; 0 means none or full. */
typedef struct Intern {
    char   **items;
    int      count, cap;
    int     *slots;       /* open-addressing hash of ids */
    int      slot_count;  /* power of two */
} Intern;

typedef enum {
    GROUND, ESCAPE, ESCAPE_INTER, CSI_START, CSI_PARAM, CSI_INTER, CSI_IGNORE, STRING,
} State;

struct VT {
    int cols, rows;
    VTCallbacks cb;
    int replay;
    uint64_t gen;         /* bumped on every change; copied into changed lines */

    /* Grid. `lines` is main_lines or alt_lines. */
    Line *lines, *main_lines, *alt_lines;
    Line *history;        /* ring of history_limit lines */
    int history_limit, history_count, history_head; /* head: oldest */
    uint64_t dropped;

    Cursor cur;
    Cursor saved_main, saved_alt; /* DECSC */
    int main_x, main_y, main_pending; /* main cursor while on the alt screen */
    int top, bottom, left, right; /* scroll region, inclusive */
    unsigned modes;
    int cursor_style;     /* DECSCUSR 0..6 */
    uint8_t tabs[VT_MAX_COLS];
    uint32_t last_printed; /* for REP; 0 when the last thing was not a character */

    /* Parser */
    State state;
    int params[MAX_PARAMS];
    uint32_t subparam;    /* bit i: params[i] followed a ':' */
    int param_count;
    int param_overflow;
    char prefix;          /* one of < = > ? or 0 */
    char inter[2];        /* intermediate bytes, 0 when absent */
    int inter_count;
    char string_kind;     /* ']' OSC, 'P' DCS, 'X' ignored (SOS, PM, APC) */
    char *str;
    size_t str_len, str_cap;
    int str_overflow;
    int ended_by_bel;
    int utf8_need;        /* continuation bytes still expected */
    uint32_t utf8_cp;
    uint8_t utf8_lo, utf8_hi; /* valid range for the next byte */

    uint64_t color_gen;
    uint32_t theme[VT_SLOT_COUNT], colors[VT_SLOT_COUNT];
    Intern clusters, links;
    char *title, *cwd;
    int last_exit;
};

static void *must_realloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p) abort();
    return p;
}

static void *must_calloc(size_t count, size_t size)
{
    void *p = calloc(count ? count : 1, size);
    if (!p) abort();
    return p;
}

static void set_string(char **slot, const char *s)
{
    size_t n = strlen(s) + 1;
    *slot = must_realloc(*slot, n);
    memcpy(*slot, s, n);
}

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int min(int a, int b) { return a < b ? a : b; }
static int max(int a, int b) { return a > b ? a : b; }

/* ---- interned strings (hyperlinks, combining clusters) ---------------- */

static uint32_t hash_string(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

static int intern(Intern *t, const char *s)
{
    if (t->count * 2 >= t->slot_count) { /* keep it at most half full */
        free(t->slots);
        t->slot_count = t->slot_count ? t->slot_count * 2 : 64;
        t->slots = must_calloc((size_t)t->slot_count, sizeof *t->slots);
        for (int id = 1; id <= t->count; id++) {
            uint32_t i = hash_string(t->items[id - 1]);
            while (t->slots[i & (uint32_t)(t->slot_count - 1)]) i++;
            t->slots[i & (uint32_t)(t->slot_count - 1)] = id;
        }
    }
    uint32_t i = hash_string(s);
    int id;
    while ((id = t->slots[i & (uint32_t)(t->slot_count - 1)]) != 0) {
        if (strcmp(t->items[id - 1], s) == 0) return id;
        i++;
    }
    if (t->count == MAX_INTERNED) return 0;
    if (t->count == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 32;
        t->items = must_realloc(t->items, (size_t)t->cap * sizeof *t->items);
    }
    t->items[t->count] = NULL;
    set_string(&t->items[t->count], s);
    t->slots[i & (uint32_t)(t->slot_count - 1)] = ++t->count;
    return t->count;
}

static void intern_free(Intern *t)
{
    for (int i = 0; i < t->count; i++) free(t->items[i]);
    free(t->items);
    free(t->slots);
}

/* ---- rows and blanks -------------------------------------------------- */

static void touch(VT *vt, Line *l) { l->gen = ++vt->gen; }

/* What erasing leaves behind: a blank in the current background color. */
static VTCell blank(const VT *vt)
{
    VTCell c = {0};
    c.bg = vt->cur.pen.bg;
    return c;
}

static void fill(VTCell *cells, int n, VTCell c)
{
    for (int i = 0; i < n; i++) cells[i] = c;
}

static Line *cursor_line(VT *vt) { return &vt->lines[vt->cur.y]; }

static void clear_line(VT *vt, Line *l)
{
    fill(l->cells, vt->cols, blank(vt));
    l->wrapped = 0;
    l->marks = 0;
    touch(vt, l);
}

/* Something is about to change on one side of the boundary before column x. If
 * a wide character straddles it, turn both halves into blanks. */
static void split_wide(VT *vt, Line *l, int x)
{
    if (x <= 0 || x >= vt->cols || !(l->cells[x].attrs & VT_WIDE_TAIL)) return;
    l->cells[x - 1].cp = 0;
    l->cells[x - 1].attrs &= (uint16_t)~VT_WIDE;
    l->cells[x].attrs &= (uint16_t)~VT_WIDE_TAIL;
}

static void erase_cells(VT *vt, int y, int x0, int x1)
{
    Line *l = &vt->lines[y];
    split_wide(vt, l, x0);
    split_wide(vt, l, x1);
    fill(l->cells + x0, x1 - x0, blank(vt));
    if (x1 == vt->cols) l->wrapped = 0;
    touch(vt, l);
}

static Line new_line(int cols)
{
    Line l = {0};
    l.cells = must_calloc((size_t)cols, sizeof(VTCell));
    l.exit_code = -1;
    return l;
}

static Line *new_lines(int rows, int cols)
{
    Line *lines = must_calloc((size_t)rows, sizeof(Line));
    for (int i = 0; i < rows; i++) lines[i] = new_line(cols);
    return lines;
}

static void free_lines(Line *lines, int n)
{
    if (!lines) return;
    for (int i = 0; i < n; i++) free(lines[i].cells);
    free(lines);
}

static Line *history_line(const VT *vt, int i)
{
    return &vt->history[(vt->history_head + i) % vt->history_limit];
}

/* Move a line into history. Returns a line whose cells can be reused. */
static Line push_history(VT *vt, Line l)
{
    if (vt->history_limit == 0) {
        vt->dropped++;
        return l;
    }
    if (vt->history_count < vt->history_limit) {
        *history_line(vt, vt->history_count++) = l;
        return new_line(vt->cols);
    }
    Line *oldest = history_line(vt, 0);
    Line reuse = *oldest;
    *oldest = l;
    vt->history_head = (vt->history_head + 1) % vt->history_limit;
    vt->dropped++;
    return reuse;
}

static void clear_history(VT *vt)
{
    for (int i = 0; i < vt->history_count; i++) free(history_line(vt, i)->cells);
    vt->dropped += (uint64_t)vt->history_count;
    vt->history_count = vt->history_head = 0;
}

/* ---- scrolling -------------------------------------------------------- */

/* Scroll rows top..bottom by n: up when n > 0, down when n < 0. Honors the
 * left/right margins. save: lines leaving a full main screen go to history. */
static void scroll(VT *vt, int top, int bottom, int n, int save)
{
    int height = bottom - top + 1;
    int count = min(abs(n), height);
    int keep = height - count;
    if (count == 0) return;

    if (vt->left > 0 || vt->right < vt->cols - 1) { /* move cells, not lines */
        int width = vt->right - vt->left + 1;
        for (int i = 0; i < keep; i++) {
            int to = n > 0 ? top + i : bottom - i;
            Line *dst = &vt->lines[to], *src = &vt->lines[n > 0 ? to + count : to - count];
            split_wide(vt, src, vt->left);
            split_wide(vt, src, vt->right + 1);
            split_wide(vt, dst, vt->left);
            split_wide(vt, dst, vt->right + 1);
            memcpy(dst->cells + vt->left, src->cells + vt->left, (size_t)width * sizeof(VTCell));
            touch(vt, dst);
        }
        for (int i = 0; i < count; i++)
            erase_cells(vt, n > 0 ? bottom - i : top + i, vt->left, vt->right + 1);
        return;
    }

    /* The line above the region no longer continues into it. */
    if (top > 0) vt->lines[top - 1].wrapped = 0;
    save = save && top == 0 && bottom == vt->rows - 1 && vt->lines == vt->main_lines;
    for (int i = 0; i < count; i++) {
        Line *first = &vt->lines[top], *last = &vt->lines[bottom];
        if (n > 0) {
            Line l = *first;
            if (save) l = push_history(vt, l);
            memmove(first, first + 1, (size_t)(height - 1) * sizeof(Line));
            *last = l;
            clear_line(vt, last);
        } else {
            Line l = *last;
            memmove(first + 1, first, (size_t)(height - 1) * sizeof(Line));
            *first = l;
            clear_line(vt, first);
            last->wrapped = 0;
        }
    }
}

static int in_margins(const VT *vt)
{
    return vt->cur.x >= vt->left && vt->cur.x <= vt->right;
}

/* IND: down one line, scrolling at the bottom of the region. */
static void line_down(VT *vt)
{
    vt->cur.pending = 0;
    if (vt->cur.y == vt->bottom) {
        if (in_margins(vt)) scroll(vt, vt->top, vt->bottom, 1, 1);
    } else if (vt->cur.y < vt->rows - 1) {
        vt->cur.y++;
    }
}

/* RI: up one line, scrolling at the top of the region. */
static void line_up(VT *vt)
{
    vt->cur.pending = 0;
    if (vt->cur.y == vt->top) {
        if (in_margins(vt)) scroll(vt, vt->top, vt->bottom, -1, 0);
    } else if (vt->cur.y > 0) {
        vt->cur.y--;
    }
}

/* ---- printing --------------------------------------------------------- */

/* Last column the cursor may print in, and the column a wrap returns to. */
static int right_limit(const VT *vt) { return vt->cur.x <= vt->right ? vt->right : vt->cols - 1; }
static int left_limit(const VT *vt) { return vt->cur.x >= vt->left ? vt->left : 0; }

static void carriage_return(VT *vt)
{
    vt->cur.x = left_limit(vt);
    vt->cur.pending = 0;
}

static void wrap(VT *vt)
{
    if (right_limit(vt) == vt->cols - 1) cursor_line(vt)->wrapped = 1;
    line_down(vt);
    carriage_return(vt);
}

/* ICH (n > 0) and DCH (n < 0): shift cells right of the cursor. */
static void shift_cells(VT *vt, int n)
{
    if (!in_margins(vt)) return;
    Line *l = cursor_line(vt);
    int x = vt->cur.x, end = vt->right + 1;
    int count = min(abs(n), end - x);
    size_t bytes = (size_t)(end - x - count) * sizeof(VTCell);
    split_wide(vt, l, x);
    split_wide(vt, l, end);
    if (n > 0) {
        split_wide(vt, l, end - count);
        memmove(l->cells + x + count, l->cells + x, bytes);
        fill(l->cells + x, count, blank(vt));
    } else {
        split_wide(vt, l, x + count);
        memmove(l->cells + x, l->cells + x + count, bytes);
        fill(l->cells + end - count, count, blank(vt));
    }
    if (end == vt->cols) l->wrapped = 0;
    touch(vt, l);
}

/* Move past `width` cells just written at the cursor. */
static void advance(VT *vt, int width, int right)
{
    if (vt->cur.x + width > right) {
        if (right == vt->cols - 1) cursor_line(vt)->wrapped = 0;
        vt->cur.x = right;
        vt->cur.pending = 1;
    } else {
        vt->cur.x += width;
    }
}

static void combine(VT *vt, uint32_t cp);

static uint32_t map_charset(const VT *vt, uint32_t cp)
{
    /* DEC special graphics for 0x5f..0x7e */
    static const uint16_t GRAPHICS[] = {
        0x00A0, 0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0,
        0x00B1, 0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C,
        0x23BA, 0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534,
        0x252C, 0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7,
    };
    uint8_t set = vt->cur.charset[vt->cur.gl];
    if (set == '0' && cp >= 0x5F && cp <= 0x7E) return GRAPHICS[cp - 0x5F];
    if (set == 'A' && cp == '#') return 0xA3;
    return cp;
}

static void print_char(VT *vt, uint32_t cp)
{
    cp = map_charset(vt, cp);
    int width = vt_char_width(cp);
    if (width == 0) {
        combine(vt, cp);
        return;
    }
    if (vt->cur.pending) {
        vt->cur.pending = 0;
        if (vt->modes & VT_MODE_AUTOWRAP) wrap(vt);
    }
    int right = right_limit(vt);
    if (width == 2 && vt->cur.x == right) { /* no room for the second half */
        if (!(vt->modes & VT_MODE_AUTOWRAP) || right == left_limit(vt)) return;
        VTCell *last = &cursor_line(vt)->cells[right];
        if (last->cp == 0) last->attrs |= VT_WRAP_PAD;
        wrap(vt);
        right = right_limit(vt);
    }
    if (vt->modes & VT_MODE_INSERT) shift_cells(vt, width);

    Line *l = cursor_line(vt);
    int x = vt->cur.x;
    split_wide(vt, l, x);
    split_wide(vt, l, x + width);
    VTCell c = vt->cur.pen;
    if (width == 2) {
        c.attrs |= VT_WIDE_TAIL;
        l->cells[x + 1] = c;
        c.attrs ^= VT_WIDE_TAIL | VT_WIDE;
    }
    c.cp = cp;
    l->cells[x] = c;
    touch(vt, l);
    advance(vt, width, right);
    vt->last_printed = cp;
}

/* Fast path for a run of printable ASCII. */
static void print_ascii(VT *vt, const uint8_t *p, size_t n)
{
    if (vt->cur.charset[vt->cur.gl] != 'B' || (vt->modes & VT_MODE_INSERT)) {
        for (size_t i = 0; i < n; i++) print_char(vt, p[i]);
        return;
    }
    vt->last_printed = p[n - 1];
    while (n > 0) {
        if (vt->cur.pending) {
            vt->cur.pending = 0;
            if (vt->modes & VT_MODE_AUTOWRAP) wrap(vt);
        }
        int right = right_limit(vt), x = vt->cur.x;
        int room = right + 1 - x;
        int count = n < (size_t)room ? (int)n : room;
        Line *l = cursor_line(vt);
        split_wide(vt, l, x);
        split_wide(vt, l, x + count);
        VTCell c = vt->cur.pen;
        VTCell *out = l->cells + x;
        for (int i = 0; i < count; i++) {
            c.cp = p[i];
            out[i] = c;
        }
        touch(vt, l);
        advance(vt, count, right);
        p += count;
        n -= (size_t)count;
    }
}

static int put_utf8(char *out, uint32_t cp)
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | cp >> 6);
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | cp >> 12);
        out[1] = (char)(0x80 | (cp >> 6 & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | cp >> 18);
    out[1] = (char)(0x80 | (cp >> 12 & 0x3F));
    out[2] = (char)(0x80 | (cp >> 6 & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* The base character and its marks are interned as one UTF-8 string and the
 * cell holds the id. Marks are dropped when a cluster is full (31 bytes) or
 * the table is. */
static void combine(VT *vt, uint32_t cp)
{
    Line *l = cursor_line(vt);
    int x = vt->cur.pending ? vt->cur.x : vt->cur.x - 1;
    if (x > 0 && (l->cells[x].attrs & VT_WIDE_TAIL)) x--;
    if (x < 0) return;

    char text[VT_CELL_TEXT_MAX + 4];
    int n = vt_cell_text(vt, &l->cells[x], text);
    n += put_utf8(text + n, cp);
    if (n >= VT_CELL_TEXT_MAX) return;
    text[n] = 0;
    int id = intern(&vt->clusters, text);
    if (id == 0) return;
    l->cells[x].cp = VT_CLUSTER | (uint32_t)id;
    touch(vt, l);
}

/* ---- erasing ---------------------------------------------------------- */

static void erase_line(VT *vt, int how) /* EL */
{
    int x = vt->cur.x, y = vt->cur.y;
    switch (how) {
    case 0: erase_cells(vt, y, x, vt->cols); vt->cur.pending = 0; break;
    case 1: erase_cells(vt, y, 0, x + 1); break;
    case 2: erase_cells(vt, y, 0, vt->cols); break;
    }
}

static void clear_rows(VT *vt, int from, int to)
{
    for (int y = from; y < to; y++) clear_line(vt, &vt->lines[y]);
}

static void erase_display(VT *vt, int how) /* ED */
{
    switch (how) {
    case 0:
        erase_line(vt, 0);
        clear_rows(vt, vt->cur.y + 1, vt->rows);
        break;
    case 1:
        clear_rows(vt, 0, vt->cur.y);
        erase_line(vt, 1);
        break;
    case 2: clear_rows(vt, 0, vt->rows); break;
    case 3: clear_history(vt); break;
    }
}

/* ---- cursor movement -------------------------------------------------- */

static void move_to(VT *vt, int x, int y)
{
    vt->cur.x = clamp(x, 0, vt->cols - 1);
    vt->cur.y = clamp(y, 0, vt->rows - 1);
    vt->cur.pending = 0;
}

/* Absolute position as programs give it: relative to the region in origin mode. */
static void move_to_origin(VT *vt, int x, int y)
{
    if (vt->modes & VT_MODE_ORIGIN) {
        x = min(vt->left + x, vt->right);
        y = min(vt->top + y, vt->bottom);
    }
    move_to(vt, x, y);
}

/* The cursor's row as move_to_origin takes it. */
static int origin_row(const VT *vt)
{
    return vt->modes & VT_MODE_ORIGIN ? vt->cur.y - vt->top : vt->cur.y;
}

static int origin_col(const VT *vt)
{
    return vt->modes & VT_MODE_ORIGIN ? vt->cur.x - vt->left : vt->cur.x;
}

/* Relative moves stop at the margins when they start inside them. */
static void move_up(VT *vt, int n)
{
    int limit = vt->cur.y >= vt->top ? vt->top : 0;
    move_to(vt, vt->cur.x, max(vt->cur.y - n, limit));
}

static void move_down(VT *vt, int n)
{
    int limit = vt->cur.y <= vt->bottom ? vt->bottom : vt->rows - 1;
    move_to(vt, vt->cur.x, min(vt->cur.y + n, limit));
}

static void move_right(VT *vt, int n) { move_to(vt, min(vt->cur.x + n, right_limit(vt)), vt->cur.y); }
static void move_left(VT *vt, int n) { move_to(vt, max(vt->cur.x - n, left_limit(vt)), vt->cur.y); }

/* Tabs keep a pending wrap, as xterm does. */
static void tab_forward(VT *vt, int n)
{
    int right = right_limit(vt);
    while (n-- > 0 && vt->cur.x < right) {
        do vt->cur.x++;
        while (vt->cur.x < right && !vt->tabs[vt->cur.x]);
    }
}

static void tab_backward(VT *vt, int n)
{
    vt->cur.pending = 0;
    while (n-- > 0 && vt->cur.x > 0) {
        do vt->cur.x--;
        while (vt->cur.x > 0 && !vt->tabs[vt->cur.x]);
    }
}

static void reset_tabs(VT *vt)
{
    for (int i = 0; i < VT_MAX_COLS; i++) vt->tabs[i] = i % 8 == 0;
}

/* ---- cursor save, alternate screen, reset ----------------------------- */

static Cursor *saved_cursor(VT *vt)
{
    return vt->lines == vt->main_lines ? &vt->saved_main : &vt->saved_alt;
}

static void set_mode(VT *vt, unsigned bit, int on)
{
    if (on) vt->modes |= bit;
    else vt->modes &= ~bit;
}

static void save_cursor(VT *vt)
{
    Cursor *s = saved_cursor(vt);
    *s = vt->cur;
    s->origin = (vt->modes & VT_MODE_ORIGIN) != 0;
    s->saved = 1;
}

static void restore_cursor(VT *vt)
{
    Cursor *s = saved_cursor(vt);
    vt->cur = *s;
    set_mode(vt, VT_MODE_ORIGIN, s->origin);
    move_to(vt, s->x, s->y);
    vt->cur.pending = s->pending && vt->cur.x == vt->cols - 1;
}

static void default_cursor(Cursor *c)
{
    memset(c, 0, sizeof *c);
    memset(c->charset, 'B', sizeof c->charset);
}

static void reset_margins(VT *vt)
{
    vt->top = vt->left = 0;
    vt->bottom = vt->rows - 1;
    vt->right = vt->cols - 1;
}

/* The cursor position carries over between screens, as in xterm. */
static void switch_screen(VT *vt, int alt)
{
    int is_alt = vt->lines == vt->alt_lines;
    if (alt == is_alt) return;
    if (alt) {
        vt->main_x = vt->cur.x;
        vt->main_y = vt->cur.y;
        vt->main_pending = vt->cur.pending;
    }
    vt->lines = alt ? vt->alt_lines : vt->main_lines;
    set_mode(vt, VT_MODE_ALT_SCREEN, alt);
}

static void soft_reset(VT *vt) /* DECSTR */
{
    vt->modes &= ~(unsigned)(VT_MODE_ORIGIN | VT_MODE_INSERT | VT_MODE_APP_CURSOR |
                             VT_MODE_APP_KEYPAD | VT_MODE_MARGINS);
    vt->modes |= VT_MODE_CURSOR_VISIBLE | VT_MODE_AUTOWRAP;
    reset_margins(vt);
    int x = vt->cur.x, y = vt->cur.y;
    default_cursor(&vt->cur);
    vt->cur.x = x;
    vt->cur.y = y;
    default_cursor(saved_cursor(vt));
    vt->cursor_style = 0;
}

static void full_reset(VT *vt) /* RIS. History stays. */
{
    default_cursor(&vt->cur);
    default_cursor(&vt->saved_main);
    default_cursor(&vt->saved_alt);
    vt->modes = VT_MODE_CURSOR_VISIBLE | VT_MODE_AUTOWRAP | VT_MODE_ALT_SCROLL;
    vt->cursor_style = 0;
    vt->last_printed = 0;
    memcpy(vt->colors, vt->theme, sizeof vt->colors);
    vt->color_gen++;
    reset_margins(vt);
    reset_tabs(vt);
    vt->lines = vt->alt_lines;
    clear_rows(vt, 0, vt->rows);
    vt->lines = vt->main_lines;
    clear_rows(vt, 0, vt->rows);
}

/* ---- replies ---------------------------------------------------------- */

static void reply(VT *vt, const char *fmt, ...)
{
    if (vt->replay || !vt->cb.write) return;
    char buf[256];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, args);
    va_end(args);
    if (n > 0) vt->cb.write(vt->cb.user, buf, (size_t)min(n, (int)sizeof buf - 1));
}

/* ---- modes ------------------------------------------------------------ */

/* DEC private modes that are just a bit. The rest are in set_private_mode. */
static const struct { int number; unsigned bit; } PRIVATE_MODES[] = {
    {1, VT_MODE_APP_CURSOR},     {5, VT_MODE_REVERSE_VIDEO},   {6, VT_MODE_ORIGIN},
    {7, VT_MODE_AUTOWRAP},       {9, VT_MODE_MOUSE_X10},       {25, VT_MODE_CURSOR_VISIBLE},
    {47, VT_MODE_ALT_SCREEN},    {66, VT_MODE_APP_KEYPAD},     {69, VT_MODE_MARGINS},
    {1000, VT_MODE_MOUSE_CLICK}, {1002, VT_MODE_MOUSE_DRAG},   {1003, VT_MODE_MOUSE_MOVE},
    {1004, VT_MODE_FOCUS},       {1006, VT_MODE_MOUSE_SGR},    {1007, VT_MODE_ALT_SCROLL},
    {1047, VT_MODE_ALT_SCREEN},  {1049, VT_MODE_ALT_SCREEN},   {2004, VT_MODE_BRACKETED_PASTE},
    {2026, VT_MODE_SYNC},
};

static unsigned private_mode_bit(int number)
{
    for (size_t i = 0; i < sizeof PRIVATE_MODES / sizeof *PRIVATE_MODES; i++)
        if (PRIVATE_MODES[i].number == number) return PRIVATE_MODES[i].bit;
    return 0;
}

static void set_private_mode(VT *vt, int number, int on) /* DECSET, DECRST */
{
    switch (number) {
    case 12: /* blinking cursor: odd styles blink; 0 is the blinking default */
        if (on) vt->cursor_style = vt->cursor_style ? (vt->cursor_style - 1) | 1 : 0;
        else vt->cursor_style = vt->cursor_style ? (vt->cursor_style + 1) & ~1 : 2;
        return;
    case 47:
        switch_screen(vt, on);
        return;
    case 1047: /* clears the alternate screen on the way out */
        if (!on && vt->lines == vt->alt_lines) clear_rows(vt, 0, vt->rows);
        switch_screen(vt, on);
        return;
    case 1048:
        if (on) save_cursor(vt);
        else restore_cursor(vt);
        return;
    case 1049: /* saves the cursor and clears on the way in */
        if (on) {
            save_cursor(vt);
            switch_screen(vt, 1);
            clear_rows(vt, 0, vt->rows);
        } else { /* restores even when already on the main screen */
            switch_screen(vt, 0);
            if (vt->saved_main.saved) restore_cursor(vt);
        }
        return;
    }
    unsigned bit = private_mode_bit(number);
    if (bit & VT_MODE_MOUSE_ANY) vt->modes &= ~(unsigned)VT_MODE_MOUSE_ANY; /* one at a time */
    set_mode(vt, bit, on);
    if (bit == VT_MODE_REVERSE_VIDEO) vt->color_gen++;
    if (bit == VT_MODE_ORIGIN) move_to_origin(vt, 0, 0);
    if (bit == VT_MODE_MARGINS) {
        vt->left = 0;
        vt->right = vt->cols - 1;
    }
}

/* DECRQM answers: 0 not recognized, 1 set, 2 reset */
static int private_mode_state(const VT *vt, int number)
{
    if (number == 12) return vt->cursor_style == 0 || (vt->cursor_style & 1) ? 1 : 2;
    unsigned bit = private_mode_bit(number);
    return bit == 0 ? 0 : vt->modes & bit ? 1 : 2;
}

static unsigned ansi_mode_bit(int number)
{
    return number == 4 ? VT_MODE_INSERT : number == 20 ? VT_MODE_NEWLINE : 0;
}

/* ---- SGR -------------------------------------------------------------- */

static void set_underline(VT *vt, int style)
{
    uint16_t *attrs = &vt->cur.pen.attrs;
    *attrs = (uint16_t)((*attrs & ~VT_UNDERLINE) | style << 3);
}

/* Parse the color after 38, 48 or 58 at params[i]. `end` is one past the last
 * param of the SGR item when it used colons, else the end of all params.
 * Stores the color (untouched when invalid) and returns the next index. */
static int parse_color(const VT *vt, int i, int end, int colons, VTColor *color)
{
    const int *p = vt->params;
    int kind = i + 1 < end ? p[i + 1] : 0;
    if (kind == 5) {
        if (i + 2 < end && p[i + 2] <= 255) *color = VT_PALETTE(p[i + 2]);
        return colons ? end : min(i + 3, end);
    }
    if (kind == 2) {
        int rgb = i + 2;
        if (colons && end - i >= 6) rgb++; /* 38:2:colorspace:r:g:b */
        if (rgb + 2 < end && p[rgb] <= 255 && p[rgb + 1] <= 255 && p[rgb + 2] <= 255)
            *color = VT_RGB(p[rgb] << 16 | p[rgb + 1] << 8 | p[rgb + 2]);
        return colons ? end : min(rgb + 3, end);
    }
    return colons ? end : min(i + 2, end);
}

static void select_graphics(VT *vt) /* SGR */
{
    VTCell *pen = &vt->cur.pen;
    int count = max(vt->param_count, 1);
    int i = 0;
    while (i < count) {
        int p = vt->params[i];
        int end = i + 1; /* end of the colon group that starts here */
        while (end < count && (vt->subparam >> end & 1)) end++;
        int colons = end > i + 1;

        if (p == 38 || p == 48 || p == 58) {
            VTColor ignored; /* underline color */
            VTColor *slot = p == 38 ? &pen->fg : p == 48 ? &pen->bg : &ignored;
            i = parse_color(vt, i, colons ? end : count, colons, slot);
            continue;
        }
        switch (p) {
        case 0: pen->fg = pen->bg = 0; pen->attrs = 0; break;
        case 1: pen->attrs |= VT_BOLD; break;
        case 2: pen->attrs |= VT_DIM; break;
        case 3: pen->attrs |= VT_ITALIC; break;
        case 4: set_underline(vt, colons ? min(vt->params[i + 1], 5) : 1); break;
        case 5: case 6: pen->attrs |= VT_BLINK; break;
        case 7: pen->attrs |= VT_REVERSE; break;
        case 8: pen->attrs |= VT_INVISIBLE; break;
        case 9: pen->attrs |= VT_STRIKE; break;
        case 21: set_underline(vt, 2); break;
        case 22: pen->attrs &= (uint16_t)~(VT_BOLD | VT_DIM); break;
        case 23: pen->attrs &= (uint16_t)~VT_ITALIC; break;
        case 24: set_underline(vt, 0); break;
        case 25: pen->attrs &= (uint16_t)~VT_BLINK; break;
        case 27: pen->attrs &= (uint16_t)~VT_REVERSE; break;
        case 28: pen->attrs &= (uint16_t)~VT_INVISIBLE; break;
        case 29: pen->attrs &= (uint16_t)~VT_STRIKE; break;
        case 39: pen->fg = 0; break;
        case 49: pen->bg = 0; break;
        case 53: pen->attrs |= VT_OVERLINE; break;
        case 55: pen->attrs &= (uint16_t)~VT_OVERLINE; break;
        default:
            if (p >= 30 && p <= 37) pen->fg = VT_PALETTE(p - 30);
            else if (p >= 40 && p <= 47) pen->bg = VT_PALETTE(p - 40);
            else if (p >= 90 && p <= 97) pen->fg = VT_PALETTE(p - 90 + 8);
            else if (p >= 100 && p <= 107) pen->bg = VT_PALETTE(p - 100 + 8);
        }
        i = end;
    }
}

/* The current SGR as parameters, for DECRQSS. */
static void describe_graphics(const VT *vt, char *out, size_t cap)
{
    static const struct { int bit, sgr; } ATTRS[] = {
        {VT_BOLD, 1}, {VT_DIM, 2}, {VT_ITALIC, 3}, {VT_BLINK, 5}, {VT_REVERSE, 7},
        {VT_INVISIBLE, 8}, {VT_STRIKE, 9}, {VT_OVERLINE, 53},
    };
    const VTCell *pen = &vt->cur.pen;
    int n = snprintf(out, cap, "0");
    for (size_t i = 0; i < sizeof ATTRS / sizeof *ATTRS; i++)
        if (pen->attrs & ATTRS[i].bit) n += snprintf(out + n, cap - (size_t)n, ";%d", ATTRS[i].sgr);
    int underline = VT_UNDERLINE_STYLE(pen->attrs);
    if (underline == 1) n += snprintf(out + n, cap - (size_t)n, ";4");
    if (underline > 1) n += snprintf(out + n, cap - (size_t)n, ";4:%d", underline);
    for (int i = 0; i < 2; i++) {
        VTColor c = i == 0 ? pen->fg : pen->bg;
        int base = i == 0 ? 38 : 48;
        if (VT_IS_PALETTE(c))
            n += snprintf(out + n, cap - (size_t)n, ";%d:5:%u", base, c & 0xFF);
        if (VT_IS_RGB(c))
            n += snprintf(out + n, cap - (size_t)n, ";%d:2::%u:%u:%u", base,
                          c >> 16 & 0xFF, c >> 8 & 0xFF, c & 0xFF);
    }
}

/* ---- CSI -------------------------------------------------------------- */

/* Parameter i, 0 when absent. */
static int param(const VT *vt, int i) { return i < vt->param_count ? vt->params[i] : 0; }
/* Parameter i as a count or 1-based position: absent and 0 mean 1. */
static int param1(const VT *vt, int i) { return max(param(vt, i), 1); }

static void csi_private(VT *vt, char final) /* CSI ? ... */
{
    switch (final) {
    case 'h':
    case 'l':
        for (int i = 0; i < vt->param_count; i++) set_private_mode(vt, vt->params[i], final == 'h');
        break;
    case 'J': erase_display(vt, param(vt, 0)); break; /* DECSED; no protected cells here */
    case 'K': erase_line(vt, param(vt, 0)); break;
    case 'n':
        if (param(vt, 0) == 6) reply(vt, "\033[?%d;%dR", origin_row(vt) + 1, origin_col(vt) + 1);
        break;
    /* 'u' (kitty keyboard query): silence tells programs it is unsupported. */
    }
}

static void csi_with_intermediate(VT *vt, char final)
{
    char inter = vt->inter[0];
    if (vt->inter_count > 1) return;
    if (inter == ' ' && final == 'q' && !vt->prefix) { /* DECSCUSR */
        if (param(vt, 0) <= 6) vt->cursor_style = param(vt, 0);
    } else if (inter == '!' && final == 'p' && !vt->prefix) {
        soft_reset(vt);
    } else if (inter == '$' && final == 'p' && vt->prefix == '?') { /* DECRQM */
        int mode = param(vt, 0);
        reply(vt, "\033[?%d;%d$y", mode, private_mode_state(vt, mode));
    } else if (inter == '$' && final == 'p' && !vt->prefix) {
        int mode = param(vt, 0);
        unsigned bit = ansi_mode_bit(mode);
        reply(vt, "\033[%d;%d$y", mode, bit == 0 ? 0 : vt->modes & bit ? 1 : 2);
    }
}

static void set_margin_rows(VT *vt) /* DECSTBM */
{
    int top = param1(vt, 0) - 1;
    int bottom = param(vt, 1) == 0 ? vt->rows - 1 : min(param(vt, 1), vt->rows) - 1;
    if (top >= bottom) return;
    vt->top = top;
    vt->bottom = bottom;
    move_to_origin(vt, 0, 0);
}

static void set_margin_cols(VT *vt) /* DECSLRM */
{
    int left = param1(vt, 0) - 1;
    int right = param(vt, 1) == 0 ? vt->cols - 1 : min(param(vt, 1), vt->cols) - 1;
    if (left >= right) return;
    vt->left = left;
    vt->right = right;
    move_to_origin(vt, 0, 0);
}

static void repeat_char(VT *vt, uint32_t cp, int n) /* REP */
{
    if (cp == 0) return;
    n = min(n, vt->cols * vt->rows);
    while (n-- > 0) print_char(vt, cp);
    vt->last_printed = 0;
}

static void csi_plain(VT *vt, char final, uint32_t last_printed)
{
    int n = param1(vt, 0);
    int in_region = vt->cur.y >= vt->top && vt->cur.y <= vt->bottom && in_margins(vt);
    switch (final) {
    case '@': shift_cells(vt, n); vt->cur.pending = 0; break;           /* ICH */
    case 'A': move_up(vt, n); break;                                    /* CUU */
    case 'B': case 'e': move_down(vt, n); break;                        /* CUD VPR */
    case 'C': case 'a': move_right(vt, n); break;                       /* CUF HPR */
    case 'D': move_left(vt, n); break;                                  /* CUB */
    case 'E': move_down(vt, n); carriage_return(vt); break;             /* CNL */
    case 'F': move_up(vt, n); carriage_return(vt); break;               /* CPL */
    case 'G': case '`': move_to_origin(vt, n - 1, origin_row(vt)); break; /* CHA HPA */
    case 'H': case 'f': move_to_origin(vt, param1(vt, 1) - 1, n - 1); break; /* CUP HVP */
    case 'I': tab_forward(vt, n); break;                                /* CHT */
    case 'J': erase_display(vt, param(vt, 0)); break;                   /* ED */
    case 'K': erase_line(vt, param(vt, 0)); break;                      /* EL */
    case 'L':                                                           /* IL */
    case 'M':                                                           /* DL */
        if (in_region) scroll(vt, vt->cur.y, vt->bottom, final == 'M' ? n : -n, 0);
        vt->cur.pending = 0;
        break;
    case 'P': shift_cells(vt, -n); vt->cur.pending = 0; break;          /* DCH */
    case 'S': scroll(vt, vt->top, vt->bottom, n, 1); break;             /* SU */
    case 'T':                                                           /* SD */
        if (vt->param_count > 1) break; /* xterm highlight tracking */
        scroll(vt, vt->top, vt->bottom, -n, 0);
        break;
    case '^': scroll(vt, vt->top, vt->bottom, -n, 0); break;            /* SD */
    case 'X':                                                           /* ECH */
        erase_cells(vt, vt->cur.y, vt->cur.x, min(vt->cur.x + n, vt->cols));
        vt->cur.pending = 0;
        break;
    case 'Z': tab_backward(vt, n); break;                               /* CBT */
    case 'b': repeat_char(vt, last_printed, n); break;                  /* REP */
    case 'c':                                                           /* DA1 */
        if (param(vt, 0) == 0) reply(vt, "\033[?62;22c"); /* VT220 with color */
        break;
    case 'd': move_to_origin(vt, origin_col(vt), n - 1); break;         /* VPA */
    case 'g':                                                           /* TBC */
        if (param(vt, 0) == 0) vt->tabs[vt->cur.x] = 0;
        if (param(vt, 0) == 3) memset(vt->tabs, 0, sizeof vt->tabs);
        break;
    case 'h':                                                           /* SM */
    case 'l':                                                           /* RM */
        for (int i = 0; i < vt->param_count; i++)
            set_mode(vt, ansi_mode_bit(vt->params[i]), final == 'h');
        break;
    case 'm': select_graphics(vt); break;                               /* SGR */
    case 'n':                                                           /* DSR */
        if (param(vt, 0) == 5) reply(vt, "\033[0n");
        if (param(vt, 0) == 6) reply(vt, "\033[%d;%dR", origin_row(vt) + 1, origin_col(vt) + 1);
        break;
    case 'r': set_margin_rows(vt); break;                               /* DECSTBM */
    case 's':                                                           /* DECSLRM SCOSC */
        if (vt->modes & VT_MODE_MARGINS) set_margin_cols(vt);
        else save_cursor(vt);
        break;
    case 't':
        if (param(vt, 0) == 18) reply(vt, "\033[8;%d;%dt", vt->rows, vt->cols);
        break;
    case 'u': restore_cursor(vt); break;                                /* SCORC */
    }
}

static void csi_dispatch(VT *vt, char final)
{
    uint32_t last = vt->last_printed;
    vt->last_printed = 0;
    if (vt->inter_count > 0) {
        csi_with_intermediate(vt, final);
    } else if (vt->prefix == '?') {
        csi_private(vt, final);
    } else if (vt->prefix == '>') {
        /* DA2. Type 1, version 277: vim turns on SGR mouse for 277 and up. */
        if (final == 'c' && param(vt, 0) == 0) reply(vt, "\033[>1;277;0c");
        if (final == 'q' && param(vt, 0) == 0) reply(vt, "\033P>|Chisel 1\033\\"); /* XTVERSION */
    } else if (vt->prefix == 0) {
        csi_plain(vt, final, last);
    }
}

/* ---- ESC and C0 ------------------------------------------------------- */

static void escape_dispatch(VT *vt, char final)
{
    vt->last_printed = 0;
    if (vt->inter_count > 0) {
        char inter = vt->inter[0];
        if (vt->inter_count > 1) return;
        if (inter >= '(' && inter <= '+') { /* designate G0..G3 */
            vt->cur.charset[inter - '('] = final == '0' || final == 'A' ? (uint8_t)final : 'B';
        } else if (inter == '#' && final == '8') { /* DECALN */
            reset_margins(vt);
            move_to(vt, 0, 0);
            VTCell e = {.cp = 'E'};
            clear_rows(vt, 0, vt->rows);
            for (int y = 0; y < vt->rows; y++) fill(vt->lines[y].cells, vt->cols, e);
        }
        return;
    }
    switch (final) {
    case '7': save_cursor(vt); break;                       /* DECSC */
    case '8': restore_cursor(vt); break;                    /* DECRC */
    case '=': set_mode(vt, VT_MODE_APP_KEYPAD, 1); break;   /* DECKPAM */
    case '>': set_mode(vt, VT_MODE_APP_KEYPAD, 0); break;   /* DECKPNM */
    case 'D': line_down(vt); break;                         /* IND */
    case 'E': line_down(vt); carriage_return(vt); break;    /* NEL */
    case 'H': vt->tabs[vt->cur.x] = 1; break;               /* HTS */
    case 'M': line_up(vt); break;                           /* RI */
    case 'Z': reply(vt, "\033[?62;22c"); break;             /* DECID */
    case 'c': full_reset(vt); break;                        /* RIS */
    case 'n': vt->cur.gl = 2; break;                        /* LS2 */
    case 'o': vt->cur.gl = 3; break;                        /* LS3 */
    }
}

static void control(VT *vt, uint8_t c) /* C0 */
{
    vt->last_printed = 0;
    switch (c) {
    case 0x07: if (vt->cb.bell && !vt->replay) vt->cb.bell(vt->cb.user); break;
    case 0x08: move_left(vt, 1); break;
    case 0x09: tab_forward(vt, 1); break;
    case 0x0A: case 0x0B: case 0x0C:
        line_down(vt);
        if (vt->modes & VT_MODE_NEWLINE) carriage_return(vt);
        break;
    case 0x0D: carriage_return(vt); break;
    case 0x0E: vt->cur.gl = 1; break;
    case 0x0F: vt->cur.gl = 0; break;
    }
}

/* ---- OSC -------------------------------------------------------------- */

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Up to 4 hex digits scaled to 0..255. Advances *s; returns -1 on no digits. */
static int parse_channel(const char **s, int max_digits)
{
    int value = 0, digits = 0, d;
    while (digits < max_digits && (d = hex_digit(**s)) >= 0) {
        value = value * 16 + d;
        digits++;
        (*s)++;
    }
    return digits == 0 ? -1 : value * 255 / ((1 << 4 * digits) - 1);
}

/* "rgb:R/G/B" with 1 to 4 digits each, or "#RRGGBB". */
static int parse_rgb(const char *s, uint32_t *rgb)
{
    int hash = s[0] == '#';
    if (hash) s++;
    else if (strncmp(s, "rgb:", 4) == 0) s += 4;
    else return 0;
    uint32_t value = 0;
    for (int i = 0; i < 3; i++) {
        if (i > 0 && !hash && *s++ != '/') return 0;
        int channel = parse_channel(&s, hash ? 2 : 4);
        if (channel < 0) return 0;
        value = value << 8 | (uint32_t)channel;
    }
    if (*s) return 0;
    *rgb = value;
    return 1;
}

/* Set or query one color slot. name is the OSC prefix a reply repeats. */
static void color_request(VT *vt, int slot, const char *name, const char *spec)
{
    if (strcmp(spec, "?") == 0) {
        uint32_t c = vt->colors[slot], r = c >> 16 & 0xFF, g = c >> 8 & 0xFF, b = c & 0xFF;
        reply(vt, "\033]%s;rgb:%02x%02x/%02x%02x/%02x%02x%s", name, r, r, g, g, b, b,
              vt->ended_by_bel ? "\007" : "\033\\");
    } else if (parse_rgb(spec, &vt->colors[slot])) {
        vt->color_gen++;
    }
}

/* Cut the next ';' field off *s. Returns NULL at the end. */
static char *next_field(char **s)
{
    char *field = *s;
    if (!field) return NULL;
    char *semi = strchr(field, ';');
    if (semi) *semi++ = 0;
    *s = semi;
    return field;
}

/* A decimal 0..max, or -1. */
static int parse_number(const char *s, int limit)
{
    int v = 0;
    if (!*s) return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10 + (*s - '0');
        if (v > limit) return -1;
    }
    return v;
}

static void osc_palette(VT *vt, char *args) /* OSC 4 ; index ; spec ... */
{
    char *index, *spec;
    while ((index = next_field(&args)) && (spec = next_field(&args))) {
        int slot = parse_number(index, 255);
        if (slot < 0) continue;
        char name[16];
        snprintf(name, sizeof name, "4;%d", slot);
        color_request(vt, slot, name, spec);
    }
}

static void osc_palette_reset(VT *vt, char *args) /* OSC 104 [; index ...] */
{
    if (!args || !*args) {
        memcpy(vt->colors, vt->theme, 256 * sizeof *vt->colors);
    } else {
        char *index;
        while ((index = next_field(&args))) {
            int slot = parse_number(index, 255);
            if (slot >= 0) vt->colors[slot] = vt->theme[slot];
        }
    }
    vt->color_gen++;
}

static void osc_dynamic_color(VT *vt, int number, char *args) /* OSC 10, 11, 12 */
{
    char *spec; /* extra specs apply to the following numbers */
    for (; number <= 12 && (spec = next_field(&args)); number++) {
        char name[4];
        snprintf(name, sizeof name, "%d", number);
        color_request(vt, VT_SLOT_FG + number - 10, name, spec);
    }
}

static void osc_cwd(VT *vt, char *uri) /* OSC 7 ; file://host/path */
{
    if (strncmp(uri, "file://", 7) == 0) {
        uri = strchr(uri + 7, '/');
        if (!uri) return;
    }
    char *out = uri; /* percent-decode in place */
    for (const char *in = uri; *in; in++) {
        int hi, lo;
        if (*in == '%' && (hi = hex_digit(in[1])) >= 0 && (lo = hex_digit(in[2])) >= 0 && hi + lo) {
            *out++ = (char)(hi << 4 | lo);
            in += 2;
        } else {
            *out++ = *in;
        }
    }
    *out = 0;
    set_string(&vt->cwd, uri);
}

static void osc_link(VT *vt, char *args) /* OSC 8 ; params ; uri */
{
    char *uri = strchr(args, ';');
    if (!uri) return;
    uri++;
    vt->cur.pen.link = *uri ? (uint16_t)intern(&vt->links, uri) : 0;
}

static int base64_digit(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

static void osc_clipboard(VT *vt, char *args) /* OSC 52 ; target ; base64 */
{
    char *data = strchr(args, ';');
    if (!data || !vt->cb.clipboard || vt->replay) return;
    data++;
    if (strcmp(data, "?") == 0) return; /* never let programs read the clipboard */
    char *out = data; /* decode in place */
    uint32_t bits = 0;
    int have = 0;
    for (const char *in = data; *in && *in != '='; in++) {
        int d = base64_digit(*in);
        if (d < 0) return;
        bits = bits << 6 | (uint32_t)d;
        have += 6;
        if (have >= 8) {
            have -= 8;
            *out++ = (char)(bits >> have & 0xFF);
        }
    }
    *out = 0;
    vt->cb.clipboard(vt->cb.user, data, (size_t)(out - data));
}

static void osc_shell_mark(VT *vt, const char *args) /* OSC 133 ; A|B|C|D [; ...] */
{
    Line *l = cursor_line(vt);
    if (args[0] && args[1] && args[1] != ';') return;
    switch (args[0]) {
    case 'A': l->marks = (l->marks & VT_MARK_END) | VT_MARK_PROMPT; break;
    case 'B':
        l->marks |= VT_MARK_COMMAND;
        l->command_col = (uint16_t)vt->cur.x;
        break;
    case 'C': l->marks |= VT_MARK_OUTPUT; break;
    case 'D':
        l->marks |= VT_MARK_END;
        l->exit_code = -1;
        if (args[1]) {
            char *end;
            long code = strtol(args + 2, &end, 10);
            if (end != args + 2 && code >= 0 && code <= 0xFFFFFF) l->exit_code = (int)code;
        }
        vt->last_exit = l->exit_code;
        break;
    }
}

static void osc_title(VT *vt, const char *text, int icon_only)
{
    if (!icon_only) set_string(&vt->title, text);
    if (vt->cb.title && !vt->replay) vt->cb.title(vt->cb.user, text, icon_only);
}

static void osc_dispatch(VT *vt)
{
    char *args = vt->str;
    char *name = next_field(&args);
    int number = parse_number(name, 9999);
    if (number == 104) {
        osc_palette_reset(vt, args);
        return;
    }
    if (number >= 110 && number <= 112) {
        int slot = VT_SLOT_FG + number - 110;
        vt->colors[slot] = vt->theme[slot];
        vt->color_gen++;
        return;
    }
    if (!args) return;
    switch (number) {
    case 0: case 1: case 2: osc_title(vt, args, number == 1); break;
    case 4: osc_palette(vt, args); break;
    case 7: osc_cwd(vt, args); break;
    case 8: osc_link(vt, args); break;
    case 10: case 11: case 12: osc_dynamic_color(vt, number, args); break;
    case 52: osc_clipboard(vt, args); break;
    case 133: osc_shell_mark(vt, args); break;
    }
}

/* ---- DCS -------------------------------------------------------------- */

static void dcs_dispatch(VT *vt)
{
    const char *s = vt->str;
    if (strncmp(s, "$q", 2) == 0) { /* DECRQSS */
        char value[160] = "";
        s += 2;
        if (strcmp(s, "m") == 0) describe_graphics(vt, value, sizeof value);
        else if (strcmp(s, "r") == 0) snprintf(value, sizeof value, "%d;%d", vt->top + 1, vt->bottom + 1);
        else if (strcmp(s, "s") == 0) snprintf(value, sizeof value, "%d;%d", vt->left + 1, vt->right + 1);
        else if (strcmp(s, " q") == 0) snprintf(value, sizeof value, "%d", vt->cursor_style);
        if (value[0]) reply(vt, "\033P1$r%s%s\033\\", value, s);
        else reply(vt, "\033P0$r\033\\");
    } else if (strncmp(s, "+q", 2) == 0) { /* XTGETTCAP: we offer none */
        reply(vt, "\033P0+r\033\\");
    }
}

/* ---- parser state machine --------------------------------------------- */

static void string_start(VT *vt, char kind)
{
    vt->state = STRING;
    vt->string_kind = kind;
    vt->str_len = 0;
    vt->str_overflow = 0;
}

static void string_byte(VT *vt, uint8_t b)
{
    if (vt->string_kind == 'X' || vt->str_overflow) return;
    if (vt->str_len + 1 >= vt->str_cap) {
        size_t limit = vt->string_kind == ']' ? MAX_OSC : MAX_DCS;
        if (vt->str_len + 1 >= limit) {
            vt->str_overflow = 1;
            return;
        }
        vt->str_cap = vt->str_cap ? vt->str_cap * 2 : 256;
        vt->str = must_realloc(vt->str, vt->str_cap);
    }
    vt->str[vt->str_len++] = (char)b;
}

static void string_end(VT *vt, int by_bel)
{
    vt->state = GROUND;
    vt->last_printed = 0;
    vt->ended_by_bel = by_bel;
    if (vt->string_kind == 'X' || vt->str_overflow) return;
    string_byte(vt, 0); /* NUL-terminate; also allocates an empty string */
    if (vt->str_overflow) return;
    if (vt->string_kind == ']') osc_dispatch(vt);
    else dcs_dispatch(vt);
}

static void start_sequence(VT *vt)
{
    memset(vt->params, 0, sizeof vt->params);
    vt->subparam = 0;
    vt->param_count = 0;
    vt->param_overflow = 0;
    vt->prefix = 0;
    memset(vt->inter, 0, sizeof vt->inter);
    vt->inter_count = 0;
}

static void param_byte(VT *vt, uint8_t b)
{
    if (vt->param_count == 0) vt->param_count = 1;
    if (vt->param_overflow) return;
    int *p = &vt->params[vt->param_count - 1];
    if (b >= '0' && b <= '9') {
        *p = min(*p * 10 + (b - '0'), MAX_PARAM);
    } else if (vt->param_count == MAX_PARAMS) {
        vt->param_overflow = 1; /* keep the first MAX_PARAMS */
    } else {
        if (b == ':') vt->subparam |= 1u << vt->param_count;
        vt->param_count++;
    }
}

static void intermediate_byte(VT *vt, uint8_t b)
{
    if (vt->inter_count < 2) vt->inter[vt->inter_count] = (char)b;
    if (vt->inter_count < 3) vt->inter_count++;
}

static void escape_byte(VT *vt, uint8_t b) /* right after ESC */
{
    switch (b) {
    case '[': vt->state = CSI_START; return;
    case ']': string_start(vt, ']'); return;
    case 'P': string_start(vt, 'P'); return;
    case 'X': case '^': case '_': string_start(vt, 'X'); return;
    }
    if (b < 0x30) {
        intermediate_byte(vt, b);
        vt->state = ESCAPE_INTER;
    } else {
        vt->state = GROUND;
        escape_dispatch(vt, (char)b);
    }
}

static void csi_byte(VT *vt, uint8_t b)
{
    if (b >= 0x40) {
        int ignore = vt->state == CSI_IGNORE;
        vt->state = GROUND;
        if (!ignore) csi_dispatch(vt, (char)b);
        else vt->last_printed = 0;
    } else if (vt->state == CSI_IGNORE) {
        return;
    } else if (b < 0x30) {
        intermediate_byte(vt, b);
        vt->state = CSI_INTER;
    } else if (vt->state == CSI_INTER) { /* parameter after an intermediate */
        vt->state = CSI_IGNORE;
    } else if (b <= ';') {
        param_byte(vt, b);
        vt->state = CSI_PARAM;
    } else if (vt->state == CSI_START) {
        vt->prefix = (char)b;
        vt->state = CSI_PARAM;
    } else {
        vt->state = CSI_IGNORE;
    }
}

/* Start or continue a UTF-8 character. Returns 0 when b does not belong to the
 * pending character and must be processed again. */
static int utf8_byte(VT *vt, uint8_t b)
{
    if (vt->utf8_need > 0) {
        if (b < vt->utf8_lo || b > vt->utf8_hi) {
            vt->utf8_need = 0;
            print_char(vt, REPLACEMENT);
            return 0;
        }
        vt->utf8_cp = vt->utf8_cp << 6 | (b & 0x3F);
        vt->utf8_lo = 0x80;
        vt->utf8_hi = 0xBF;
        /* C1 controls arriving as UTF-8 (U+0080..U+009F) are dropped. */
        if (--vt->utf8_need == 0 && vt->utf8_cp >= 0xA0) print_char(vt, vt->utf8_cp);
        return 1;
    }
    /* The first continuation byte's range rules out overlong forms,
     * surrogates and anything above U+10FFFF. */
    vt->utf8_lo = b == 0xE0 ? 0xA0 : b == 0xF0 ? 0x90 : 0x80;
    vt->utf8_hi = b == 0xED ? 0x9F : b == 0xF4 ? 0x8F : 0xBF;
    if (b >= 0xC2 && b <= 0xDF) {
        vt->utf8_need = 1;
        vt->utf8_cp = b & 0x1F;
    } else if (b >= 0xE0 && b <= 0xEF) {
        vt->utf8_need = 2;
        vt->utf8_cp = b & 0x0F;
    } else if (b >= 0xF0 && b <= 0xF4) {
        vt->utf8_need = 3;
        vt->utf8_cp = b & 0x07;
    } else {
        print_char(vt, REPLACEMENT);
    }
    return 1;
}

static void parse_byte(VT *vt, uint8_t b)
{
    if (vt->utf8_need > 0 && utf8_byte(vt, b)) return;

    /* These work in every state. */
    if (b == 0x1B) {
        if (vt->state == STRING) string_end(vt, 0); /* ESC \ or an aborted string */
        start_sequence(vt);
        vt->state = ESCAPE;
        return;
    }
    if (b == 0x18 || b == 0x1A) { /* CAN, SUB */
        vt->state = GROUND;
        return;
    }
    if (vt->state == STRING) {
        if (b == 0x07 && vt->string_kind == ']') string_end(vt, 1);
        else if (b >= 0x20) string_byte(vt, b);
        return;
    }
    if (b < 0x20) { /* C0 controls act even inside a sequence */
        control(vt, b);
        return;
    }
    if (b == 0x7F) return;

    if (vt->state == GROUND) {
        if (b < 0x80) print_char(vt, b);
        else utf8_byte(vt, b);
        return;
    }
    if (b >= 0x80) return; /* not valid inside a sequence */

    switch (vt->state) {
    case ESCAPE: escape_byte(vt, b); break;
    case ESCAPE_INTER:
        if (b < 0x30) {
            intermediate_byte(vt, b);
        } else {
            vt->state = GROUND;
            escape_dispatch(vt, (char)b);
        }
        break;
    default: csi_byte(vt, b); break;
    }
}

size_t vt_scan_ascii_c(const uint8_t *p, size_t n)
{
    size_t i = 0;
    while (i < n && p[i] >= 0x20 && p[i] <= 0x7E) i++;
    return i;
}

#if !defined(__arm64__) || defined(VT_NO_ASM)
size_t vt_scan_ascii(const uint8_t *p, size_t n) { return vt_scan_ascii_c(p, n); }
#endif

void vt_feed(VT *vt, const void *data, size_t n)
{
    const uint8_t *p = data, *end = p + n;
    while (p < end) {
        if (vt->state == GROUND && vt->utf8_need == 0) {
            size_t run = vt_scan_ascii(p, (size_t)(end - p));
            if (run > 0) {
                print_ascii(vt, p, run);
                p += run;
                continue;
            }
        }
        parse_byte(vt, *p++);
    }
    if (n > 0) vt->gen++;
}

/* ---- resize ----------------------------------------------------------- */

static int is_blank(const VTCell *c)
{
    return (c->cp == 0 || c->cp == ' ') && c->bg == 0 && c->link == 0 &&
           (c->attrs & ~(VT_BOLD | VT_DIM | VT_ITALIC | VT_WRAP_PAD)) == 0;
}

/* The color a line was erased with up to the right edge, or 0. That tail is
 * refilled to the new width instead of being wrapped like text. */
static VTColor fill_color(const Line *l, int cols)
{
    return l->cells[cols - 1].cp == 0 ? l->cells[cols - 1].bg : 0;
}

/* Cells up to and including the last one that shows something, without the
 * erased tail. */
static int content_width(const Line *l, int cols)
{
    VTColor fill = fill_color(l, cols);
    if (fill) while (cols > 0 && l->cells[cols - 1].cp == 0 && l->cells[cols - 1].bg == fill) cols--;
    else while (cols > 0 && is_blank(&l->cells[cols - 1])) cols--;
    return cols;
}

static int line_is_empty(const Line *l, int cols)
{
    return content_width(l, cols) == 0 && fill_color(l, cols) == 0;
}

/* Line i of history followed by the main screen. */
static Line *main_line(const VT *vt, int i)
{
    if (i < vt->history_count) return history_line(vt, i);
    return &vt->main_lines[i - vt->history_count];
}

/* Destination of a reflow: a ring keeping the last `cap` lines. */
typedef struct Reflow {
    Line *lines;
    int cap, cols;
    int64_t total;        /* lines produced so far */
    int x;                /* next free column in the last line */
} Reflow;

static Line *reflow_line(Reflow *r, int64_t i) { return &r->lines[i % r->cap]; }

static void reflow_newline(Reflow *r)
{
    Line *l = reflow_line(r, r->total);
    if (r->total >= r->cap) free(l->cells);
    *l = new_line(r->cols);
    r->total++;
    r->x = 0;
}

static void reflow_cell(Reflow *r, VTCell c)
{
    int width = c.attrs & VT_WIDE ? 2 : 1;
    if (width > r->cols) { /* a wide character cannot live on a 1-column screen */
        c.cp = 0;
        c.attrs &= (uint16_t)~VT_WIDE;
        width = 1;
    }
    if (r->x + width > r->cols) {
        Line *l = reflow_line(r, r->total - 1);
        if (r->x < r->cols) l->cells[r->x].attrs |= VT_WRAP_PAD;
        l->wrapped = 1;
        reflow_newline(r);
    }
    VTCell *out = &reflow_line(r, r->total - 1)->cells[r->x];
    out[0] = c;
    if (width == 2) {
        out[1] = c;
        out[1].cp = 0;
        out[1].attrs ^= VT_WIDE | VT_WIDE_TAIL;
    }
    r->x += width;
}

/* Rewrap history and the main screen to a new size. The cursor (*cx, *cy,
 * *pending) stays on its character. */
static void reflow_main(VT *vt, int cols, int rows, int *cx, int *cy, int *pending)
{
    int source_total = vt->history_count + vt->rows;
    int cursor_row = vt->history_count + *cy;
    int cursor_col = *cx + (*pending ? 1 : 0);
    int last = source_total - 1; /* blank rows below everything are not content */
    while (last > cursor_row && line_is_empty(main_line(vt, last), vt->cols)) last--;
    int was_full = last == source_total - 1;

    Reflow r = {.cap = vt->history_limit + rows, .cols = cols};
    r.lines = must_calloc((size_t)r.cap, sizeof(Line));
    int64_t screen_top = 0, cursor_line_out = 0;
    int cursor_x_out = 0;

    for (int i = 0; i <= last; i++) {
        const Line *src = main_line(vt, i);
        if (i == 0 || !main_line(vt, i - 1)->wrapped) reflow_newline(&r);
        if (i == vt->history_count) screen_top = r.total - 1;
        if (src->marks) {
            Line *dst = reflow_line(&r, r.total - 1);
            dst->marks |= src->marks & (uint8_t)~VT_MARK_COMMAND;
            if (src->marks & VT_MARK_END) dst->exit_code = src->exit_code;
        }
        int width = vt->cols;
        if (!src->wrapped) width = content_width(src, vt->cols);
        else if (src->cells[width - 1].attrs & VT_WRAP_PAD) width--;
        int cursor_here = i == cursor_row, command_here = (src->marks & VT_MARK_COMMAND) != 0;
        if (cursor_here) width = max(width, min(cursor_col, vt->cols));
        if (command_here) width = max(width, src->command_col);

        for (int x = 0; x <= width; x++) {
            /* A tail is copied with its head; x == width is one past the end. */
            int tail = x < width && (src->cells[x].attrs & VT_WIDE_TAIL);
            if (x < width && !tail) {
                VTCell c = src->cells[x];
                c.attrs &= (uint16_t)~VT_WRAP_PAD;
                reflow_cell(&r, c);
            }
            int written = x == width ? 0 : src->cells[x].attrs & (VT_WIDE | VT_WIDE_TAIL) && cols > 1 ? 2 : 1;
            int at = r.x - written;
            if (cursor_here && (x == cursor_col || (x == width && cursor_col > width))) {
                cursor_line_out = r.total - 1;
                cursor_x_out = at;
            }
            if (command_here && x == src->command_col) {
                Line *dst = reflow_line(&r, r.total - 1);
                dst->marks |= VT_MARK_COMMAND;
                dst->command_col = (uint16_t)min(at, cols - 1);
            }
        }
        if (!src->wrapped) {
            Line *dst = reflow_line(&r, r.total - 1);
            VTCell c = {.bg = fill_color(src, vt->cols)};
            fill(dst->cells + r.x, cols - r.x, c);
        }
    }

    /* Choose the new top of the screen. A full screen stays full (growing pulls
     * lines out of history). Otherwise the old top line stays on top as long
     * as everything fits. The cursor is always visible. */
    int64_t oldest = r.total > r.cap ? r.total - r.cap : 0;
    int64_t top = r.total - rows;
    if (!was_full && screen_top > top) top = screen_top;
    if (cursor_line_out < top) top = cursor_line_out;
    if (top < oldest) top = oldest;

    /* Move the lines into a new history ring and screen. */
    free_lines(vt->main_lines, vt->rows);
    clear_history(vt);
    vt->main_lines = must_calloc((size_t)rows, sizeof(Line));
    for (int64_t i = oldest; i < r.total; i++) {
        Line l = *reflow_line(&r, i);
        l.gen = ++vt->gen;
        if (i >= top + rows || i < top - vt->history_limit) free(l.cells);
        else if (i >= top) vt->main_lines[i - top] = l;
        else vt->history[vt->history_count++] = l;
    }
    for (int y = 0; y < rows; y++) {
        if (vt->main_lines[y].cells) continue;
        vt->main_lines[y] = new_line(cols);
        vt->main_lines[y].gen = ++vt->gen;
    }
    free(r.lines);

    *cy = cursor_line_out < top ? 0 : (int)(cursor_line_out - top);
    *cx = clamp(cursor_x_out, 0, cols - 1);
    *pending = cursor_x_out >= cols;
}

/* Cut or pad the alternate screen, keeping the top left corner. */
static void resize_alt(VT *vt, int cols, int rows)
{
    Line *lines = new_lines(rows, cols);
    for (int y = 0; y < rows; y++) {
        lines[y].gen = ++vt->gen;
        if (y >= vt->rows) continue;
        int keep = min(cols, vt->cols);
        split_wide(vt, &vt->alt_lines[y], keep);
        memcpy(lines[y].cells, vt->alt_lines[y].cells, (size_t)keep * sizeof(VTCell));
    }
    free_lines(vt->alt_lines, vt->rows);
    vt->alt_lines = lines;
}

void vt_resize(VT *vt, int cols, int rows)
{
    cols = clamp(cols, 1, VT_MAX_COLS);
    rows = clamp(rows, 1, VT_MAX_ROWS);
    if (cols == vt->cols && rows == vt->rows) return;

    int on_alt = vt->lines == vt->alt_lines;
    if (on_alt) {
        /* 1049 saved the same position; keep the two in step. */
        int linked = vt->saved_main.x == vt->main_x && vt->saved_main.y == vt->main_y;
        reflow_main(vt, cols, rows, &vt->main_x, &vt->main_y, &vt->main_pending);
        if (linked) {
            vt->saved_main.x = vt->main_x;
            vt->saved_main.y = vt->main_y;
            vt->saved_main.pending = vt->main_pending;
        }
    } else {
        reflow_main(vt, cols, rows, &vt->cur.x, &vt->cur.y, &vt->cur.pending);
    }
    resize_alt(vt, cols, rows);

    vt->cols = cols;
    vt->rows = rows;
    vt->lines = on_alt ? vt->alt_lines : vt->main_lines;
    reset_margins(vt);
    if (on_alt) move_to(vt, vt->cur.x, vt->cur.y);
    vt->gen++;
}

/* ---- lifecycle -------------------------------------------------------- */

static void default_theme(uint32_t *colors)
{
    static const uint32_t ANSI[16] = {
        0x000000, 0xCD0000, 0x00CD00, 0xCDCD00, 0x0000EE, 0xCD00CD, 0x00CDCD, 0xE5E5E5,
        0x7F7F7F, 0xFF0000, 0x00FF00, 0xFFFF00, 0x5C5CFF, 0xFF00FF, 0x00FFFF, 0xFFFFFF,
    };
    static const uint32_t STEPS[6] = {0x00, 0x5F, 0x87, 0xAF, 0xD7, 0xFF};
    memcpy(colors, ANSI, sizeof ANSI);
    for (int i = 0; i < 216; i++)
        colors[16 + i] = STEPS[i / 36] << 16 | STEPS[i / 6 % 6] << 8 | STEPS[i % 6];
    for (int i = 0; i < 24; i++) colors[232 + i] = (uint32_t)(8 + i * 10) * 0x010101;
    colors[VT_SLOT_FG] = colors[VT_SLOT_CURSOR] = 0xE5E5E5;
    colors[VT_SLOT_BG] = 0x000000;
}

VT *vt_new(int cols, int rows, int scrollback_limit, const VTCallbacks *cb)
{
    VT *vt = must_calloc(1, sizeof *vt);
    vt->cols = clamp(cols, 1, VT_MAX_COLS);
    vt->rows = clamp(rows, 1, VT_MAX_ROWS);
    if (cb) vt->cb = *cb;
    vt->history_limit = clamp(scrollback_limit, 0, 10000000);
    vt->history = must_calloc((size_t)vt->history_limit, sizeof(Line));
    vt->main_lines = new_lines(vt->rows, vt->cols);
    vt->alt_lines = new_lines(vt->rows, vt->cols);
    set_string(&vt->title, "");
    set_string(&vt->cwd, "");
    vt->last_exit = -1;
    default_theme(vt->theme);
    full_reset(vt);
    return vt;
}

void vt_free(VT *vt)
{
    if (!vt) return;
    clear_history(vt);
    free(vt->history);
    free_lines(vt->main_lines, vt->rows);
    free_lines(vt->alt_lines, vt->rows);
    intern_free(&vt->clusters);
    intern_free(&vt->links);
    free(vt->str);
    free(vt->title);
    free(vt->cwd);
    free(vt);
}

void vt_set_replay(VT *vt, int on) { vt->replay = on; }

/* ---- reading ---------------------------------------------------------- */

int vt_cols(const VT *vt) { return vt->cols; }
int vt_rows(const VT *vt) { return vt->rows; }
int vt_scrollback(const VT *vt) { return vt->lines == vt->main_lines ? vt->history_count : 0; }
int vt_total_rows(const VT *vt) { return vt_scrollback(vt) + vt->rows; }
uint64_t vt_dropped_rows(const VT *vt) { return vt->dropped; }
uint64_t vt_generation(const VT *vt) { return vt->gen; }
uint64_t vt_color_generation(const VT *vt) { return vt->color_gen; }
unsigned vt_modes(const VT *vt) { return vt->modes; }
const char *vt_title(const VT *vt) { return vt->title; }
const char *vt_cwd(const VT *vt) { return vt->cwd; }
int vt_last_exit(const VT *vt) { return vt->last_exit; }

static const Line *get_line(const VT *vt, int row)
{
    int history = vt_scrollback(vt);
    if (row < 0 || row >= history + vt->rows) return NULL;
    return row < history ? history_line(vt, row) : &vt->lines[row - history];
}

const VTCell *vt_row(const VT *vt, int row)
{
    const Line *l = get_line(vt, row);
    return l ? l->cells : NULL;
}

VTRowInfo vt_row_info(const VT *vt, int row)
{
    VTRowInfo info = {.exit_code = -1};
    const Line *l = get_line(vt, row);
    if (!l) return info;
    info.generation = l->gen;
    info.wrapped = l->wrapped;
    info.marks = l->marks;
    info.command_col = l->command_col;
    if (l->marks & VT_MARK_END) info.exit_code = l->exit_code;
    return info;
}

VTCursor vt_cursor(const VT *vt)
{
    VTCursor c = {.row = vt->cur.y, .col = vt->cur.x, .pending_wrap = vt->cur.pending};
    int style = vt->cursor_style;
    c.visible = (vt->modes & VT_MODE_CURSOR_VISIBLE) != 0;
    c.shape = style >= 5 ? VT_CURSOR_BAR : style >= 3 ? VT_CURSOR_UNDERLINE : VT_CURSOR_BLOCK;
    c.blink = style == 0 || (style & 1);
    c.by_default = style == 0;
    return c;
}

const char *vt_link(const VT *vt, int id)
{
    return id >= 1 && id <= vt->links.count ? vt->links.items[id - 1] : NULL;
}

VTDebug vt_debug(const VT *vt)
{
    return (VTDebug){.top = vt->top, .bottom = vt->bottom, .left = vt->left, .right = vt->right,
                     .pen = vt->cur.pen, .line_drawing = vt->cur.charset[vt->cur.gl] == '0'};
}

/* ---- colors ----------------------------------------------------------- */

void vt_set_theme_color(VT *vt, int slot, uint32_t rgb)
{
    if (slot < 0 || slot >= VT_SLOT_COUNT) return;
    /* A program's own override of this slot stays. */
    if (vt->colors[slot] == vt->theme[slot]) vt->colors[slot] = rgb & 0xFFFFFF;
    vt->theme[slot] = rgb & 0xFFFFFF;
    vt->color_gen++;
}

uint32_t vt_color(const VT *vt, int slot)
{
    return slot >= 0 && slot < VT_SLOT_COUNT ? vt->colors[slot] : 0;
}

static uint32_t resolve_color(const VT *vt, VTColor c, int default_slot)
{
    if (VT_IS_RGB(c)) return c & 0xFFFFFF;
    return vt->colors[VT_IS_PALETTE(c) ? (int)(c & 0xFF) : default_slot];
}

void vt_cell_colors(const VT *vt, const VTCell *cell, uint32_t *fg, uint32_t *bg)
{
    uint32_t f = resolve_color(vt, cell->fg, VT_SLOT_FG);
    uint32_t b = resolve_color(vt, cell->bg, VT_SLOT_BG);
    int reverse = (cell->attrs & VT_REVERSE) != 0;
    int screen_reverse = (vt->modes & VT_MODE_REVERSE_VIDEO) != 0;
    if (reverse != screen_reverse) {
        uint32_t t = f;
        f = b;
        b = t;
    }
    if (cell->attrs & VT_DIM) /* average each channel with the background */
        f = ((f & 0xFEFEFE) >> 1) + ((b & 0xFEFEFE) >> 1);
    if (cell->attrs & VT_INVISIBLE) f = b;
    *fg = f;
    *bg = b;
}

/* ---- text ------------------------------------------------------------- */

int vt_cell_text(const VT *vt, const VTCell *cell, char out[VT_CELL_TEXT_MAX])
{
    int n = 0;
    if (cell->cp & VT_CLUSTER) {
        uint32_t id = cell->cp & ~VT_CLUSTER;
        const char *s = id >= 1 && id <= (uint32_t)vt->clusters.count ? vt->clusters.items[id - 1] : "";
        n = (int)strlen(s);
        memcpy(out, s, (size_t)n);
    } else if (cell->cp != 0) {
        n = put_utf8(out, cell->cp);
    } else if (!(cell->attrs & VT_WIDE_TAIL)) {
        out[n++] = ' ';
    }
    out[n] = 0;
    return n;
}

/* Output that either fills a fixed buffer or grows. */
typedef struct TextOut {
    char *buf;
    size_t len, cap;
    int grow;
} TextOut;

static void text_add(TextOut *t, const char *s, size_t n)
{
    if (t->grow && t->len + n + 1 > t->cap) {
        t->cap = (t->len + n + 1) * 2;
        t->buf = must_realloc(t->buf, t->cap);
    }
    if (t->len + n + 1 > t->cap) {
        t->cap = t->len + 1; /* full: drop this and everything after it */
        return;
    }
    memcpy(t->buf + t->len, s, n);
    t->len += n;
}

static void text_add_cells(const VT *vt, TextOut *t, const VTCell *cells, int from, int to)
{
    char text[VT_CELL_TEXT_MAX];
    for (int x = from; x < to; x++) {
        if (cells[x].attrs & VT_WRAP_PAD) continue;
        text_add(t, text, (size_t)vt_cell_text(vt, &cells[x], text));
    }
}

/* Columns up to the last character; trailing spaces count only if `spaces`. */
static int text_width(const VTCell *cells, int cols, int spaces)
{
    while (cols > 0) {
        const VTCell *c = &cells[cols - 1];
        int empty = c->cp == 0 && !(c->attrs & VT_WIDE_TAIL);
        if (!empty && (spaces || c->cp != ' ')) break;
        cols--;
    }
    return cols;
}

size_t vt_dump_screen(const VT *vt, char *buf, size_t cap)
{
    if (cap == 0) return 0;
    TextOut t = {.buf = buf, .cap = cap};
    for (int y = 0; y < vt->rows; y++) {
        const VTCell *cells = vt->lines[y].cells;
        if (y > 0) text_add(&t, "\n", 1);
        text_add_cells(vt, &t, cells, 0, text_width(cells, vt->cols, 0));
    }
    buf[t.len] = 0;
    return t.len;
}

char *vt_text(const VT *vt, VTPoint start, VTPoint end)
{
    TextOut t = {.grow = 1};
    text_add(&t, "", 0);
    int last = min(end.row, vt_total_rows(vt) - 1);
    size_t line_start = 0; /* where the current soft-wrapped line begins in t */
    for (int row = max(start.row, 0); row <= last; row++) {
        const Line *l = get_line(vt, row);
        int from = row == start.row ? clamp(start.col, 0, vt->cols) : 0;
        int to = row == end.row ? clamp(end.col, 0, vt->cols) : vt->cols;
        int line_ends = to == vt->cols && !l->wrapped;
        if (!l->wrapped) to = min(to, text_width(l->cells, vt->cols, 1));
        text_add_cells(vt, &t, l->cells, from, to);
        if (line_ends)
            while (t.len > line_start && t.buf[t.len - 1] == ' ') t.len--;
        if (row < last && !l->wrapped) {
            text_add(&t, "\n", 1);
            line_start = t.len;
        }
    }
    t.buf[t.len] = 0;
    return t.buf;
}

void vt_line_at(const VT *vt, VTPoint p, VTPoint *start, VTPoint *end)
{
    int row = clamp(p.row, 0, vt_total_rows(vt) - 1);
    int first = row, last = row;
    while (first > 0 && get_line(vt, first - 1)->wrapped) first--;
    while (last < vt_total_rows(vt) - 1 && get_line(vt, last)->wrapped) last++;
    *start = (VTPoint){first, 0};
    *end = (VTPoint){last, vt->cols};
}

/* 0 blank, 1 word (letters, digits, and what paths and URLs use), 2 other */
static int char_class(const VTCell *c)
{
    uint32_t cp = c->cp;
    if (c->attrs & VT_WIDE_TAIL) return 1;
    if (cp == 0 || cp == ' ' || cp == 0xA0) return 0;
    if (cp >= 0x80) return cp >= 0x2010 && cp <= 0x2BFF ? 2 : 1; /* punctuation, arrows, boxes */
    if ((cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) return 1;
    return strchr("-_./~+@%#?&=:", (int)cp) ? 1 : 2;
}

void vt_word_at(const VT *vt, VTPoint p, VTPoint *start, VTPoint *end)
{
    int cols = vt->cols;
    VTPoint first, last;
    vt_line_at(vt, p, &first, &last);
    /* Work in cell offsets from the start of the soft-wrapped line. */
    int length = (last.row - first.row + 1) * cols;
    int at = clamp((p.row - first.row) * cols + clamp(p.col, 0, cols - 1), 0, length - 1);
    int class = char_class(&vt_row(vt, first.row + at / cols)[at % cols]);
    int from = at, to = at + 1;
    while (from > 0 && char_class(&vt_row(vt, first.row + (from - 1) / cols)[(from - 1) % cols]) == class) from--;
    while (to < length && char_class(&vt_row(vt, first.row + to / cols)[to % cols]) == class) to++;
    *start = (VTPoint){first.row + from / cols, from % cols};
    *end = (VTPoint){first.row + (to - 1) / cols, (to - 1) % cols + 1};
}
