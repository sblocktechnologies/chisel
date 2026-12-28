/* select.c: the mouse in a terminal. See term.h.
 *
 * A button press goes to the program if it asked for the mouse (Shift keeps it
 * for us); otherwise it selects. Cmd-click opens links. The wheel scrolls the
 * history, or the program when it is full-screen.
 * Reading order: positions, selecting, links, reports, wheel, term_mouse. */
#include "input.h"
#include "term.h"

/* ---- positions ------------------------------------------------------------ */
/* The cell under a pixel, clamped to the visible grid. *half: 1 when the pixel
 * is in the right half of the cell. */
static VTPoint cell_at(const Term *t, float x, float y, int *half) {
    const Font *f = term_font(t);
    Area g = term_grid(t);
    float offset, column = (x - g.x) / (float)f->cell_w;
    int top = term_top_row(t, &offset), last = vt_rows(t->vt) - 1;
    int row = clampi((int)floorf((y - g.y + offset) / (float)f->cell_h), 0, last);
    int col = clampi((int)floorf(column), 0, vt_cols(t->vt) - 1);
    if (half) *half = column - (float)col >= 0.5f;
    return (VTPoint){top + row, col};
}

static TextPos to_text(const Term *t, VTPoint p) { return (TextPos){p.row + (int64_t)vt_dropped_rows(t->vt), p.col}; }
static int before(TextPos a, TextPos b) { return a.row < b.row || (a.row == b.row && a.col < b.col); }

/* ---- selecting ------------------------------------------------------------ */
static int has_selection(const Term *t) { return before(t->sel_start, t->sel_end); }

/* What a click at x, y covers: a gap between characters, a word or a line. */
static void unit_at(const Term *t, float x, float y, TextPos *start, TextPos *end) {
    int half;
    VTPoint p = cell_at(t, x, y, &half), a, b;
    if (t->sel_unit == 2) vt_word_at(t->vt, p, &a, &b);
    else if (t->sel_unit == 3) vt_line_at(t->vt, p, &a, &b);
    else {
        const VTCell *cells = vt_row(t->vt, p.row);
        if (cells[p.col].attrs & VT_WIDE_TAIL && p.col > 0) p.col--, half = 1;
        else if (cells[p.col].attrs & VT_WIDE) half = 0;
        p.col += half ? cells[p.col].attrs & VT_WIDE ? 2 : 1 : 0;
        a = b = p;
    }
    *start = to_text(t, a);
    *end = to_text(t, b);
}

static void select_begin(Term *t, const ChiselMouse *m) {
    t->sel_unit = clampi(m->clicks, 1, 3);
    unit_at(t, m->x, m->y, &t->anchor_start, &t->anchor_end);
    t->sel_start = t->anchor_start;
    t->sel_end = t->anchor_end;
}

/* Stretch the selection from the anchor to x, y. */
static void select_to(Term *t, float x, float y) {
    TextPos a, b;
    unit_at(t, x, y, &a, &b);
    t->sel_start = before(a, t->anchor_start) ? a : t->anchor_start;
    t->sel_end = before(t->anchor_end, b) ? b : t->anchor_end;
}

void term_select_none(Term *t) {
    t->sel_start = t->sel_end = t->anchor_start = t->anchor_end = (TextPos){0, 0};
    if (t->drag == DRAG_SELECT) t->drag = DRAG_NONE;
}

char *term_selection(const Term *t) {
    int64_t dropped = (int64_t)vt_dropped_rows(t->vt);
    if (!has_selection(t) || t->sel_end.row < dropped) return NULL;
    VTPoint a = {(int)(t->sel_start.row - dropped), t->sel_start.col}, b = {(int)(t->sel_end.row - dropped), t->sel_end.col};
    if (a.row < 0) a = (VTPoint){0, 0};
    return vt_text(t->vt, a, b);
}

void term_drag_scroll(Term *t, double now) {
    double elapsed = fmin(now - t->drawn_at, 0.05);
    t->drawn_at = now;
    if (t->drag != DRAG_SELECT) return;
    Area g = term_grid(t);
    float past = t->drag_y < g.y ? g.y - t->drag_y : t->drag_y > g.y + g.h ? g.y + g.h - t->drag_y : 0;
    if (!past) return;
    term_scroll(t, past * 12 * (float)elapsed + (past > 0 ? 1 : -1)); /* also asks for the next frame */
    select_to(t, t->drag_x, t->drag_y);
}

/* ---- links ------------------------------------------------------------------ */
/* The http(s) address around byte `at` of text, malloc'd, or NULL. */
static char *url_around(const char *text, size_t at) {
    for (const char *s = text; (s = strstr(s, "http")); s += 4) {
        if (strncmp(s, "http://", 7) && strncmp(s, "https://", 8)) continue;
        size_t from = (size_t)(s - text), n = strcspn(s, " \t\n\"'`<>|\\^{}");
        int opened = 0;
        for (size_t i = 0; i < n; i++) opened += (s[i] == '(') - (s[i] == ')');
        /* Punctuation after an address is rarely part of it. */
        while (n && (strchr(".,;:!?*]", s[n - 1]) || (s[n - 1] == ')' && opened < 0))) opened += s[--n] == ')';
        if (at >= from && at < from + n) return strndup(s, n);
    }
    return NULL;
}

static int open_link(const Term *t, float x, float y) {
    VTPoint p = cell_at(t, x, y, NULL), start, end;
    const char *link = vt_link(t->vt, vt_row(t->vt, p.row)[p.col].link);
    if (link) { host->open_url(link); return 1; }
    vt_line_at(t->vt, p, &start, &end);
    char *line = vt_text(t->vt, start, end), *left = vt_text(t->vt, start, p), *url = url_around(line, strlen(left));
    int found = url != NULL;
    if (found) host->open_url(url);
    free(line);
    free(left);
    free(url);
    return found;
}

/* ---- the program's mouse ------------------------------------------------------ */
static int program_wants_mouse(const Term *t, uint32_t mods) {
    return vt_modes(t->vt) & VT_MODE_MOUSE_ANY && !(mods & CHISEL_MOD_SHIFT);
}

static void report(Term *t, int type, int button, const ChiselMouse *m) {
    char buf[INPUT_MAX];
    VTPoint p = cell_at(t, m->x, m->y, NULL);
    int row = clampi(p.row - vt_scrollback(t->vt), 0, vt_rows(t->vt) - 1);
    int moved = p.col != t->report_col || row != t->report_row;
    if ((type == CHISEL_MOUSE_MOVE || type == CHISEL_MOUSE_DRAG) && !moved) return;
    t->report_col = p.col;
    t->report_row = row;
    size_t n = input_mouse(type, button, m->mods, p.col, row, vt_modes(t->vt), buf);
    if (n && t->pty) host->pty_write(t->pty, buf, n);
}

static void wheel(Term *t, const ChiselMouse *m) {
    unsigned modes = vt_modes(t->vt);
    int to_program = program_wants_mouse(t, m->mods);
    int as_arrows = !to_program && modes & VT_MODE_ALT_SCREEN && modes & VT_MODE_ALT_SCROLL;
    if (!to_program && !as_arrows) { term_scroll(t, m->dy * SCROLL_SPEED); return; }
    float line = (float)term_font(t)->cell_h;
    if (t->wheel * m->dy < 0) t->wheel = 0; /* turned around */
    t->wheel += m->dy * SCROLL_SPEED;
    int lines = clampi((int)(t->wheel / line), -50, 50);
    t->wheel -= (float)lines * line;
    ChiselKey arrow = {.key = lines > 0 ? CHISEL_KEY_UP : CHISEL_KEY_DOWN};
    for (int i = abs(lines); i > 0; i--) {
        if (to_program) report(t, CHISEL_MOUSE_SCROLL, lines > 0 ? INPUT_WHEEL_UP : INPUT_WHEEL_DOWN, m);
        else term_key(t, &arrow);
    }
}

/* ---- events --------------------------------------------------------------------- */
void term_mouse(Term *t, const ChiselMouse *m) {
    t->drag_x = m->x;
    t->drag_y = m->y;
    switch (m->type) {
    case CHISEL_MOUSE_SCROLL:
        wheel(t, m);
        break;
    case CHISEL_MOUSE_DOWN:
        if (m->button == 0 && m->mods & CHISEL_MOD_CMD && open_link(t, m->x, m->y)) break;
        if (program_wants_mouse(t, m->mods)) {
            t->drag = DRAG_REPORT;
            report(t, m->type, m->button, m);
        } else if (m->button == 0) {
            if (m->mods & CHISEL_MOD_SHIFT && has_selection(t)) select_to(t, m->x, m->y);
            else select_begin(t, m);
            t->drag = DRAG_SELECT;
        }
        break;
    case CHISEL_MOUSE_DRAG:
        if (t->drag == DRAG_REPORT) report(t, m->type, m->button, m);
        else if (t->drag == DRAG_SELECT) select_to(t, m->x, m->y);
        break;
    case CHISEL_MOUSE_UP:
        if (t->drag == DRAG_REPORT) report(t, m->type, m->button, m);
        t->drag = DRAG_NONE;
        break;
    case CHISEL_MOUSE_MOVE:
        if (program_wants_mouse(t, m->mods)) report(t, m->type, m->button, m);
        return;
    }
    host->request_frame();
}
