/* term.h: one terminal: a VT, its PTY, and a rectangle it is drawn in.
 *
 * There can be any number of these, anywhere in the window. surface.c owns them
 * and tells each its rectangle, its input and whether it has the focus.
 *   term.c    create, feed, resize, scroll, keys
 *   grid.c    drawing: rows, cursor, selection, scrollbar
 *   select.c  mouse: selection, reports to programs, links */
#ifndef TERM_H
#define TERM_H

#include "draw.h"
#include "vt.h"

/* A place in the text that stays put while output scrolls:
 * row = VT row + vt_dropped_rows. */
typedef struct TextPos { int64_t row; int col; } TextPos;

typedef struct RowCache { /* the finished quads of one row, relative to its top left */
    uint64_t generation;  /* which contents: see VTRowInfo */
    Quads back, front;    /* backgrounds and underlines; glyphs */
} RowCache;
#define ROW_CACHE 256     /* more than the rows on a screen; power of two */

typedef struct Term {
    int pty;               /* 0: the shell could not start */
    VT *vt;
    Area rect;             /* the whole pane; the grid sits inside, after the padding */
    float font_size;       /* points */
    float scroll;          /* pixels scrolled up from the bottom; 0 follows the output */
    int focused;

    /* Selected text: [sel_start, sel_end). Empty when they are equal. */
    TextPos sel_start, sel_end;
    TextPos anchor_start, anchor_end; /* what the first click selected */
    int sel_unit;          /* 1 characters, 2 words, 3 lines */

    /* Mouse */
    int drag;              /* DRAG_*: what the held button is doing */
    float drag_x, drag_y;
    int report_col, report_row; /* the last cell reported to the program */
    float wheel;           /* scrolled pixels that do not make a whole line yet */

    /* Drawing */
    double active_at;      /* last key or output: the cursor stays lit after it */
    double bell_at, sync_at, drawn_at;
    RowCache *cache;
    uint64_t cache_colors; /* what the cache was made with */
    unsigned cache_glyphs;
    Quads shown;           /* the last complete picture */
} Term;

enum { DRAG_NONE, DRAG_SELECT, DRAG_REPORT };

/* term.c. pty 0 starts a new shell in cwd (NULL: home). An existing PTY id is
 * attached: call host->pty_replay(pty) once term_feed can be reached. */
Term *term_new(Area rect, float font_size, int pty, const char *cwd);
void term_free(Term *t);              /* does not close the PTY */
void term_feed(Term *t, const uint8_t *data, size_t n, int replay);
void term_set_rect(Term *t, Area rect);
void term_set_font_size(Term *t, float points);
void term_focus(Term *t, int focused);
void term_key(Term *t, const ChiselKey *key);
void term_paste(Term *t, const char *utf8);
void term_scroll(Term *t, float pixels);  /* positive: towards older output */
size_t term_dump(const Term *t, char *buf, size_t cap); /* the visible rows as text */

/* Geometry, shared by the three files. */
const Font *term_font(const Term *t);
Area term_grid(const Term *t);        /* the cells, without padding */
int term_top_row(const Term *t, float *offset); /* VT row at the top edge; offset: pixels of it cut off */

/* grid.c */
void term_draw(Term *t, double now);  /* asks for the next frame itself (blink, bell) */

/* select.c */
void term_mouse(Term *t, const ChiselMouse *m);
void term_drag_scroll(Term *t, double now); /* keep scrolling while dragging outside */
void term_select_none(Term *t);
char *term_selection(const Term *t);  /* malloc'd; NULL when nothing is selected */
#endif
