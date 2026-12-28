/* term.c: a terminal's life, its input and its scroll position. See term.h.
 * Reading order: geometry, VT callbacks, create, feed, resize, scroll, keys. */
#include "term.h"
#include "input.h"

/* ---- geometry ----------------------------------------------------------- */
const Font *term_font(const Term *t) { return font_at(t->font_size); }

Area term_grid(const Term *t) {
    float x = px(PADDING_X), y = px(PADDING_Y);
    return (Area){t->rect.x + x, t->rect.y + y, fmaxf(t->rect.w - 2 * x, 1), fmaxf(t->rect.h - 2 * y, 1)};
}

static void grid_size(const Term *t, int *cols, int *rows) {
    const Font *f = term_font(t);
    Area g = term_grid(t);
    *cols = clampi((int)g.w / f->cell_w, 2, VT_MAX_COLS);
    *rows = clampi((int)g.h / f->cell_h, 1, VT_MAX_ROWS);
}

int term_top_row(const Term *t, float *offset) {
    int h = term_font(t)->cell_h;
    int above = (int)ceilf(t->scroll / (float)h); /* rows of history in view, the first one partly */
    *offset = (float)(above * h) - t->scroll;
    return vt_scrollback(t->vt) - above;
}

/* ---- what the VT asks for ------------------------------------------------- */
static void on_write(void *user, const char *data, size_t n) {
    host->pty_write(((Term *)user)->pty, data, n);
}
static void on_bell(void *user) { ((Term *)user)->bell_at = host->now(); }
static void on_clipboard(void *user, const char *data, size_t n) {
    (void)user;
    if (PROGRAMS_SET_CLIPBOARD && n) host->clipboard_set(data);
}

static void set_colors(Term *t) {
    for (int i = 0; i < 16; i++) vt_set_theme_color(t->vt, i, THEME_ANSI[i]);
    vt_set_theme_color(t->vt, VT_SLOT_FG, THEME_FG);
    vt_set_theme_color(t->vt, VT_SLOT_BG, THEME_BG);
    vt_set_theme_color(t->vt, VT_SLOT_CURSOR, THEME_CURSOR);
}

/* ---- life ----------------------------------------------------------------- */
Term *term_new(Area rect, float font_size, int pty, const char *cwd) {
    Term *t = calloc(1, sizeof *t);
    t->rect = rect;
    t->font_size = font_size;
    t->active_at = host->now();
    t->cache = calloc(ROW_CACHE, sizeof *t->cache);
    int cols, rows;
    grid_size(t, &cols, &rows);
    VTCallbacks callbacks = {.user = t, .write = on_write, .bell = on_bell, .clipboard = on_clipboard};
    t->vt = vt_new(cols, rows, SCROLLBACK_ROWS, &callbacks);
    set_colors(t);
    if (!pty) {
        ChiselSpawn spawn = {.cwd = cwd, .cols = cols, .rows = rows};
        pty = host->pty_spawn(&spawn);
    } else host->pty_resize(pty, cols, rows, (int)rect.w, (int)rect.h);
    t->pty = pty > 0 ? pty : 0;
    if (!t->pty) {
        static const char failed[] = "Chisel could not start a shell.\r\n";
        vt_feed(t->vt, failed, sizeof failed - 1);
    }
    return t;
}

void term_free(Term *t) {
    for (int i = 0; i < ROW_CACHE; i++) {
        free(t->cache[i].back.q);
        free(t->cache[i].front.q);
    }
    free(t->cache);
    free(t->shown.q);
    vt_free(t->vt);
    free(t);
}

/* ---- output from the program ---------------------------------------------- */
void term_feed(Term *t, const uint8_t *data, size_t n, int replay) {
    unsigned before = vt_modes(t->vt);
    int64_t lines = (int64_t)vt_dropped_rows(t->vt) + vt_scrollback(t->vt);
    vt_set_replay(t->vt, replay);
    vt_feed(t->vt, data, n);
    vt_set_replay(t->vt, 0);
    unsigned after = vt_modes(t->vt);

    if (after & ~before & VT_MODE_SYNC) t->sync_at = host->now();
    if ((before ^ after) & VT_MODE_ALT_SCREEN) {
        t->scroll = 0;
        term_select_none(t);
    } else if (t->scroll > 0) { /* keep showing the same lines */
        lines = (int64_t)vt_dropped_rows(t->vt) + vt_scrollback(t->vt) - lines;
        t->scroll = SCROLL_ON_OUTPUT ? 0 : t->scroll + (float)(lines * term_font(t)->cell_h);
        term_scroll(t, 0);
    }
    t->active_at = host->now();
    host->request_frame();
}

/* ---- size ------------------------------------------------------------------- */
static void fit(Term *t) {
    int cols, rows;
    grid_size(t, &cols, &rows);
    if (cols != vt_cols(t->vt) || rows != vt_rows(t->vt)) {
        vt_resize(t->vt, cols, rows);
        term_select_none(t);
        if (t->pty) host->pty_resize(t->pty, cols, rows, (int)t->rect.w, (int)t->rect.h);
    }
    term_scroll(t, 0);
}

void term_set_rect(Term *t, Area rect) {
    t->rect = rect;
    fit(t);
}

void term_set_font_size(Term *t, float points) {
    float old = (float)term_font(t)->cell_h;
    t->font_size = clampf(points, FONT_SIZE_MIN, FONT_SIZE_MAX);
    t->scroll *= (float)term_font(t)->cell_h / old;
    t->cache_glyphs = 0; /* rows were drawn at the old size */
    fit(t);
}

/* ---- scrolling ---------------------------------------------------------------- */
void term_scroll(Term *t, float pixels) {
    float most = (float)(vt_scrollback(t->vt) * term_font(t)->cell_h);
    t->scroll = clampf(roundf(t->scroll + pixels), 0, most);
    host->request_frame();
}

/* Keys that move through the history. Returns 0 when the key is not one. */
static int scroll_key(Term *t, const ChiselKey *k) {
    float line = (float)term_font(t)->cell_h, page = line * (float)(vt_rows(t->vt) - 1);
    uint32_t mods = k->mods & (CHISEL_MOD_SHIFT | CHISEL_MOD_CMD | CHISEL_MOD_CTRL | CHISEL_MOD_ALT);
    if ((mods != CHISEL_MOD_SHIFT && mods != CHISEL_MOD_CMD) || vt_modes(t->vt) & VT_MODE_ALT_SCREEN) return 0;
    switch (k->key) {
    case CHISEL_KEY_PAGEUP:   term_scroll(t, page); return 1;
    case CHISEL_KEY_PAGEDOWN: term_scroll(t, -page); return 1;
    case CHISEL_KEY_HOME:     term_scroll(t, 1e9f); return 1;
    case CHISEL_KEY_END:      term_scroll(t, -1e9f); return 1;
    }
    if (mods != CHISEL_MOD_CMD) return 0;
    if (k->key == CHISEL_KEY_UP) { term_scroll(t, page / 2); return 1; }
    if (k->key == CHISEL_KEY_DOWN) { term_scroll(t, -page / 2); return 1; }
    return 0;
}

/* ---- keys and paste ------------------------------------------------------------ */
/* Something the user sent: show the end of the output and a lit cursor. */
static void send(Term *t, const char *data, size_t n) {
    if (!n || !t->pty) return;
    host->pty_write(t->pty, data, n);
    t->scroll = 0;
    t->active_at = host->now();
    term_select_none(t);
    host->request_frame();
}

void term_key(Term *t, const ChiselKey *k) {
    static const InputOptions options = {.alt_types_text = !OPTION_AS_META, .shift_enter_newline = SHIFT_ENTER_NEWLINE};
    if (scroll_key(t, k)) return;
    size_t cap = (k->text ? strlen(k->text) : 0) + INPUT_MAX;
    char *buf = malloc(cap);
    send(t, buf, input_key(k, vt_modes(t->vt), &options, buf, cap));
    free(buf);
}

void term_paste(Term *t, const char *utf8) {
    size_t n;
    char *data = input_paste(utf8, strlen(utf8), vt_modes(t->vt), &n);
    send(t, data, n);
    free(data);
}

void term_focus(Term *t, int focused) {
    char buf[INPUT_MAX];
    if (t->focused == focused) return;
    t->focused = focused;
    size_t n = input_focus(focused, vt_modes(t->vt), buf);
    if (n && t->pty) host->pty_write(t->pty, buf, n);
    t->active_at = host->now();
    host->request_frame();
}

/* ---- text ------------------------------------------------------------------------ */
size_t term_dump(const Term *t, char *buf, size_t cap) {
    float offset;
    int top = term_top_row(t, &offset), cols = vt_cols(t->vt);
    size_t n = 0;
    for (int r = 0; r < vt_rows(t->vt); r++) {
        char *line = vt_text(t->vt, (VTPoint){top + r, 0}, (VTPoint){top + r, cols});
        int wrote = n < cap ? snprintf(buf + n, cap - n, "%s%s", r ? "\n" : "", line) : 0;
        free(line);
        n += (size_t)wrote;
    }
    return n < cap ? n : cap ? cap - 1 : 0;
}
