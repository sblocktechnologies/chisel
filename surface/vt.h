/* vt.h: the terminal core. Escape-sequence parser, screen grid, scrollback.
 *
 * Pure C, no globals, no I/O. Bytes from the program go in through vt_feed;
 * the embedder reads cells, cursor and modes back out and draws them.
 *
 *     VT *vt = vt_new(80, 24, 10000, &callbacks);
 *     vt_feed(vt, bytes, n);
 *     for (int r = 0; r < vt_rows(vt); r++) {
 *         const VTCell *cells = vt_row(vt, vt_scrollback(vt) + r);
 *         ... draw vt_cols(vt) cells ...
 *     }
 *
 * Row numbers. Every function that takes a row uses one index space:
 *     0 .. vt_scrollback()-1                     history, oldest first
 *     vt_scrollback() .. vt_total_rows()-1       the live screen
 * Once history is full, each new line drops row 0 and shifts every index down
 * by one. `row + vt_dropped_rows()` stays the same for a line until a resize.
 * The alternate screen has no history: vt_scrollback() is 0 while it is on.
 *
 * Out of memory aborts the process. Everything else is safe for any input.
 */
#ifndef VT_H
#define VT_H

#include <stddef.h>
#include <stdint.h>

#define VT_MAX_COLS 2000
#define VT_MAX_ROWS 1000

typedef struct VT VT;

/* ---- cells ------------------------------------------------------------ */

/* Colors in a cell: 0 is "the default", otherwise a palette index or RGB. */
typedef uint32_t VTColor;
#define VT_DEFAULT_COLOR 0u
#define VT_PALETTE(i)    (0x01000000u | (uint32_t)(i)) /* 0..255 */
#define VT_RGB(rgb)      (0x02000000u | (uint32_t)(rgb)) /* 0xRRGGBB */
#define VT_IS_PALETTE(c) ((c) >> 24 == 1)
#define VT_IS_RGB(c)     ((c) >> 24 == 2)

enum {
    VT_BOLD      = 1 << 0,
    VT_DIM       = 1 << 1,
    VT_ITALIC    = 1 << 2,
    VT_UNDERLINE = 7 << 3, /* 3-bit style, see VT_UNDERLINE_STYLE */
    VT_BLINK     = 1 << 6,
    VT_REVERSE   = 1 << 7,
    VT_INVISIBLE = 1 << 8,
    VT_STRIKE    = 1 << 9,
    VT_OVERLINE  = 1 << 10,
    VT_WIDE      = 1 << 11, /* left half of a two-column character */
    VT_WIDE_TAIL = 1 << 12, /* right half; draw nothing but the background */
    VT_WRAP_PAD  = 1 << 13, /* unused last column: a wide char wrapped instead */
};
/* 0 none, 1 single, 2 double, 3 curly, 4 dotted, 5 dashed */
#define VT_UNDERLINE_STYLE(attrs) (((attrs) & VT_UNDERLINE) >> 3)

typedef struct VTCell {
    uint32_t cp;    /* 0 blank; a code point; or, with VT_CLUSTER set, a base
                     * character plus combining marks: use vt_cell_text. Either
                     * way it is a good glyph-cache key within one VT. */
    VTColor  fg, bg;
    uint16_t attrs; /* VT_BOLD ... */
    uint16_t link;  /* OSC 8 hyperlink id for vt_link, 0 none */
} VTCell;

#define VT_CLUSTER 0x80000000u
#define VT_CELL_TEXT_MAX 32

/* ---- lifecycle -------------------------------------------------------- */

/* Any callback may be NULL. They run inside vt_feed and must not call vt_feed
 * or vt_resize on the same VT. */
typedef struct VTCallbacks {
    void *user;
    void (*write)(void *user, const char *data, size_t n); /* query replies: send to the PTY */
    void (*bell)(void *user);
    void (*title)(void *user, const char *utf8, int icon_only); /* OSC 0/2, or OSC 1 (icon_only) */
    void (*clipboard)(void *user, const char *data, size_t n);  /* OSC 52 write, NUL-terminated */
} VTCallbacks;

VT  *vt_new(int cols, int rows, int scrollback_limit, const VTCallbacks *cb);
void vt_free(VT *vt);
void vt_feed(VT *vt, const void *data, size_t n);

/* While replay is on: no write, bell, title or clipboard callbacks. State
 * (including vt_title) still updates. */
void vt_set_replay(VT *vt, int on);

/* The main screen and history reflow soft-wrapped lines; the alternate screen
 * is cut or padded. Row numbers change, so drop any selection. Size is clamped
 * to 1..VT_MAX. */
void vt_resize(VT *vt, int cols, int rows);

/* ---- reading the grid ------------------------------------------------- */

int      vt_cols(const VT *vt);
int      vt_rows(const VT *vt);
int      vt_scrollback(const VT *vt);   /* history rows above the screen */
int      vt_total_rows(const VT *vt);   /* vt_scrollback + vt_rows */
uint64_t vt_dropped_rows(const VT *vt); /* history rows discarded so far */

/* vt_cols() cells, or NULL when row is out of range. Valid until the next
 * vt_feed or vt_resize. */
const VTCell *vt_row(const VT *vt, int row);

/* OSC 133 shell-integration marks. */
enum {
    VT_MARK_PROMPT  = 1 << 0, /* A: a prompt starts on this row */
    VT_MARK_COMMAND = 1 << 1, /* B: typed command starts at command_col */
    VT_MARK_OUTPUT  = 1 << 2, /* C: command output starts on this row */
    VT_MARK_END     = 1 << 3, /* D: the previous command ended; see exit_code */
};

typedef struct VTRowInfo {
    uint64_t generation; /* Unique per change: two reads (of any rows) that give
                          * the same generation have the same cells. */
    int wrapped;         /* the line continues on the next row (soft wrap) */
    int marks;           /* VT_MARK_* */
    int command_col;     /* with VT_MARK_COMMAND */
    int exit_code;       /* with VT_MARK_END; -1 when the shell gave none */
} VTRowInfo;

VTRowInfo vt_row_info(const VT *vt, int row);

/* Changes on every vt_feed and vt_resize: equal means nothing at all changed. */
uint64_t vt_generation(const VT *vt);

typedef enum { VT_CURSOR_BLOCK, VT_CURSOR_UNDERLINE, VT_CURSOR_BAR } VTCursorShape;

typedef struct VTCursor {
    int row, col;     /* row within the screen: 0 .. vt_rows()-1 */
    int visible;
    VTCursorShape shape;
    int blink;
    int by_default;   /* no program chose a shape (DECSCUSR 0): the embedder may */
    int pending_wrap; /* at the last column; the next character wraps first */
} VTCursor;

VTCursor vt_cursor(const VT *vt);

/* ---- modes ------------------------------------------------------------ */

enum {
    VT_MODE_APP_CURSOR      = 1 << 0,  /* ?1 */
    VT_MODE_APP_KEYPAD      = 1 << 1,  /* ESC = / ESC > / ?66 */
    VT_MODE_BRACKETED_PASTE = 1 << 2,  /* ?2004 */
    VT_MODE_MOUSE_X10       = 1 << 3,  /* ?9: presses only. At most one MOUSE_ */
    VT_MODE_MOUSE_CLICK     = 1 << 4,  /* ?1000: press and release   tracking */
    VT_MODE_MOUSE_DRAG      = 1 << 5,  /* ?1002: and drags          bit is set */
    VT_MODE_MOUSE_MOVE      = 1 << 6,  /* ?1003: and all motion */
    VT_MODE_MOUSE_SGR       = 1 << 7,  /* ?1006 encoding */
    VT_MODE_FOCUS           = 1 << 8,  /* ?1004 */
    VT_MODE_SYNC            = 1 << 9,  /* ?2026: hold drawing (embedder adds a timeout) */
    VT_MODE_ALT_SCREEN      = 1 << 10, /* ?47 ?1047 ?1049 */
    VT_MODE_ALT_SCROLL      = 1 << 11, /* ?1007: wheel sends arrows on the alt screen; on by default */
    VT_MODE_REVERSE_VIDEO   = 1 << 12, /* ?5: already applied by vt_cell_colors */
    VT_MODE_CURSOR_VISIBLE  = 1 << 13, /* ?25 */
    VT_MODE_AUTOWRAP        = 1 << 14, /* ?7 */
    VT_MODE_ORIGIN          = 1 << 15, /* ?6 */
    VT_MODE_INSERT          = 1 << 16, /* 4 */
    VT_MODE_NEWLINE         = 1 << 17, /* 20 */
    VT_MODE_MARGINS         = 1 << 18, /* ?69: left/right margins allowed */
};
#define VT_MODE_MOUSE_ANY \
    (VT_MODE_MOUSE_X10 | VT_MODE_MOUSE_CLICK | VT_MODE_MOUSE_DRAG | VT_MODE_MOUSE_MOVE)

unsigned vt_modes(const VT *vt); /* VT_MODE_* bits */

/* ---- colors ----------------------------------------------------------- */

/* Color slots: 0..255 the palette, then the three below. Values are 0xRRGGBB.
 * The embedder sets the theme; a program may override slots (OSC 4/10/11/12)
 * and reset them back to the theme (OSC 104/110/111/112). */
enum { VT_SLOT_FG = 256, VT_SLOT_BG, VT_SLOT_CURSOR, VT_SLOT_COUNT };

void     vt_set_theme_color(VT *vt, int slot, uint32_t rgb);
uint32_t vt_color(const VT *vt, int slot);

/* Changes when any slot or the screen's reverse video does. Row generations do
 * not cover this: a cache of drawn rows needs both numbers. */
uint64_t vt_color_generation(const VT *vt);

/* Final 0xRRGGBB for a cell: palette, reverse (cell and screen), dim, invisible. */
void vt_cell_colors(const VT *vt, const VTCell *cell, uint32_t *fg, uint32_t *bg);

/* ---- text ------------------------------------------------------------- */

/* The cell's character as UTF-8 (a space for a blank, "" for a wide tail). */
int vt_cell_text(const VT *vt, const VTCell *cell, char out[VT_CELL_TEXT_MAX]);

/* The live screen: one line per row, trailing blanks trimmed, joined by '\n'.
 * Always NUL-terminates when cap > 0. Returns bytes written without the NUL. */
size_t vt_dump_screen(const VT *vt, char *buf, size_t cap);

typedef struct VTPoint { int row, col; } VTPoint;

/* Text from start (inclusive) to end (exclusive; col may be vt_cols()), in
 * reading order. Soft-wrapped rows join without a newline. Caller frees. */
char *vt_text(const VT *vt, VTPoint start, VTPoint end);

/* The word, or the whole soft-wrapped line, around p. Same range convention. */
void vt_word_at(const VT *vt, VTPoint p, VTPoint *start, VTPoint *end);
void vt_line_at(const VT *vt, VTPoint p, VTPoint *start, VTPoint *end);

/* ---- metadata the program reported ------------------------------------ */

const char *vt_title(const VT *vt);         /* OSC 0/2, "" if never set */
const char *vt_cwd(const VT *vt);           /* OSC 7 path, "" if never set */
const char *vt_link(const VT *vt, int id);  /* URI for VTCell.link, or NULL */
int         vt_last_exit(const VT *vt);     /* last OSC 133 D code, -1 unknown */

/* ---- internals shared with the tests ---------------------------------- */

int    vt_char_width(uint32_t cp);                    /* 0, 1 or 2 (vt_width.c) */
size_t vt_scan_ascii(const uint8_t *p, size_t n);     /* scan.S: leading run of 0x20..0x7e */
size_t vt_scan_ascii_c(const uint8_t *p, size_t n);   /* the same in C */

typedef struct VTDebug {
    int top, bottom, left, right; /* scroll region, inclusive, 0-based */
    VTCell pen;                   /* what the next character would look like */
    int line_drawing;             /* the active charset is DEC graphics */
} VTDebug;
VTDebug vt_debug(const VT *vt);

#endif
