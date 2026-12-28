/* surface.c: the entry point, and the only file that knows the layout.
 *
 * It owns the terminals (`terms`), decides where each one goes (layout), draws
 * them and the bar (draw_all), sends input to the right one, and handles the
 * app's shortcuts. Files, from the bottom up:
 *
 *   chisel.h   the kernel's contract         config.h   every setting
 *   base.h     host, scale, Area             vt.*       parser, grid, history (vt_width.c, scan.S)
 *   input.*    keys, paste, mouse as bytes   box.*      line drawing characters
 *   font.*     fonts and the glyph atlas     draw.*     rectangles, text, panels
 *   term.h     one terminal: term.c life and input, grid.c drawing, select.c mouse
 *   stream.*   Claude's output in words      bar.*      the Cmd-K bar and toasts
 *   history.*  past conversations with Claude
 *
 * Several terminals already work everywhere but here: to add tabs or splits,
 * call add_term, give each a rectangle in layout, and change `active`. */
#include "bar.h"
#include "term.h"

const ChiselHost *host;
float ui_scale;

#define MAX_TERMS 32
static Term *terms[MAX_TERMS];
static int term_count;
static int active;        /* index of the terminal that gets the keyboard */
static Term *mouse_owner; /* the terminal where a button went down */
static Area window;
static int window_focused = 1;
static char window_title[256];

/* ---- terminals and layout --------------------------------------------------- */
static Term *active_term(void) { return active < term_count ? terms[active] : NULL; }

/* Where terminal i goes. The stock surface has one, and it fills the window. */
static Area layout_rect(int i) {
    (void)i;
    return window;
}

/* After anything that moves things: the window size, a terminal added or gone. */
static void layout(void) {
    for (int i = 0; i < term_count; i++) term_set_rect(terms[i], layout_rect(i));
    host->request_frame();
}

static void update_focus(void) {
    for (int i = 0; i < term_count; i++) term_focus(terms[i], window_focused && i == active && !bar_is_open());
}

/* pty 0 starts a shell in cwd (NULL: home). */
static Term *add_term(int pty, const char *cwd) {
    if (term_count == MAX_TERMS) return NULL;
    Term *t = terms[term_count] = term_new(layout_rect(term_count), FONT_SIZE, pty, cwd);
    term_count++;
    return t;
}

static void remove_term(int i) {
    if (mouse_owner == terms[i]) mouse_owner = NULL;
    term_free(terms[i]);
    memmove(&terms[i], &terms[i + 1], (size_t)(--term_count - i) * sizeof *terms);
    if (active > i || active == term_count) active = active > 0 ? active - 1 : 0;
}

static int term_with_pty(int pty) {
    for (int i = 0; i < term_count; i++)
        if (terms[i]->pty == pty) return i;
    return -1;
}

/* ---- start, stop, reload ------------------------------------------------------- */
/* What a terminal keeps across a reload besides its output, which is replayed. */
typedef struct SavedTerm { int pty, active; float font_size, scroll; } SavedTerm;

static void attach(int pty) {
    Term *t = add_term(pty, NULL);
    if (!t) return;
    host->pty_replay(pty);
    size_t n;
    const SavedTerm *saved = host->state_get("terms", &n);
    for (size_t i = 0; saved && i < n / sizeof *saved; i++) {
        if (saved[i].pty != pty) continue;
        term_set_font_size(t, saved[i].font_size);
        term_scroll(t, saved[i].scroll);
        if (saved[i].active) active = term_count - 1;
    }
}

static void surface_init(const ChiselHost *h, int w, int height, float scale, int reloaded) {
    int ptys[MAX_TERMS];
    host = h;
    ui_scale = scale;
    window = (Area){0, 0, (float)w, (float)height};
    host->set_option_as_meta(OPTION_AS_META);
    font_reset();
    int count = reloaded ? host->pty_list(ptys, MAX_TERMS) : 0;
    for (int i = 0; i < count; i++) attach(ptys[i]);
    if (!term_count) add_term(0, NULL);
    bar_init(reloaded);
    host->request_frame();
}

static void surface_shutdown(void) {
    SavedTerm saved[MAX_TERMS];
    for (int i = 0; i < term_count; i++)
        saved[i] = (SavedTerm){terms[i]->pty, i == active, terms[i]->font_size, terms[i]->scroll};
    host->state_set("terms", saved, (size_t)term_count * sizeof *saved);
    bar_save();
    while (term_count) remove_term(term_count - 1);
    font_reset();
}

static void surface_resize(int w, int h, float scale) {
    if (scale != ui_scale) {
        ui_scale = scale;
        font_reset();
    }
    window = (Area){0, 0, (float)w, (float)h};
    layout();
}

/* ---- input ------------------------------------------------------------------------ */
static void surface_focus(int focused) {
    window_focused = focused;
    update_focus();
}

static void copy(void) {
    char *text = active_term() ? term_selection(active_term()) : NULL;
    if (text && *text) host->clipboard_set(text);
    free(text);
}

static void paste(void) {
    char *text = host->clipboard_get();
    if (text && bar_is_open()) bar_paste(text);
    else if (text && active_term()) term_paste(active_term(), text);
    free(text);
}

/* Cmd shortcuts of the app. Returns 0 for a key it does not know. */
static int shortcut(const ChiselKey *k) {
    Term *t = active_term();
    if (!(k->mods & CHISEL_MOD_CMD)) return 0;
    switch (k->key) {
    case 'k': bar_toggle(); update_focus(); return 1;
    case 'c': copy(); return 1;
    case 'v': paste(); return 1;
    case '=': case '+': if (t) term_set_font_size(t, t->font_size + 1); return 1;
    case '-': if (t) term_set_font_size(t, t->font_size - 1); return 1;
    case '0': if (t) term_set_font_size(t, FONT_SIZE); return 1;
    }
    return 0;
}

static void surface_key(const ChiselKey *k) {
    if (shortcut(k)) return;
    if (bar_is_open()) {
        bar_key(k);
        update_focus();
    } else if (active_term()) term_key(active_term(), k);
}

static void surface_mouse(const ChiselMouse *m) {
    if (!mouse_owner && bar_mouse(m)) return;
    Term *t = mouse_owner; /* a drag stays with the terminal it started in */
    for (int i = 0; !t && i < term_count; i++)
        if (area_has(terms[i]->rect, m->x, m->y)) t = terms[i];
    if (m->type == CHISEL_MOUSE_DOWN) {
        mouse_owner = t;
        for (int i = 0; i < term_count; i++) if (terms[i] == t) active = i;
        bar_close(); /* a click goes back to the terminal */
        update_focus();
    }
    if (m->type == CHISEL_MOUSE_UP) mouse_owner = NULL;
    if (t) term_mouse(t, m);
}

/* ---- from the kernel ----------------------------------------------------------------- */
static void surface_pty_data(int pty, const uint8_t *data, size_t n, int replay) {
    int i = term_with_pty(pty);
    if (i >= 0) term_feed(terms[i], data, n, replay);
}

static void surface_pty_exit(int pty, int status) {
    (void)status;
    int i = term_with_pty(pty);
    if (i < 0) return;
    if (term_count == 1) { host->quit(); return; } /* its last output stays visible */
    remove_term(i);
    layout();
    update_focus();
}

static size_t surface_dump_text(char *buf, size_t cap) {
    if (cap) buf[0] = 0;
    return active_term() ? term_dump(active_term(), buf, cap) : 0;
}

/* ---- the frame --------------------------------------------------------------------------- */
static void draw_all(double now) {
    for (int i = 0; i < term_count; i++) term_draw(terms[i], now);
    bar_draw(window, now);
}

static void surface_frame(double now) {
    const char *title = active_term() ? vt_title(active_term()->vt) : "";
    if (!*title) title = "Chisel";
    if (strncmp(title, window_title, sizeof window_title - 1)) {
        strlcpy(window_title, title, sizeof window_title);
        host->set_title(window_title);
    }
    /* If the glyph atlas filled up and started over, glyphs drawn before that
     * are wrong: draw once more. */
    for (int tries = 0; tries < 2; tries++) {
        unsigned glyphs = font_generation();
        draw_begin();
        draw_all(now);
        if (glyphs == font_generation()) break;
    }
    draw_end(OPAQUE(THEME_BG));
}

__attribute__((visibility("default"))) const ChiselSurface *chisel_surface_entry(void) {
    static const ChiselSurface surface = {
        .api_version = CHISEL_API_VERSION, .init = surface_init, .shutdown = surface_shutdown,
        .resize = surface_resize, .focus = surface_focus, .key = surface_key, .mouse = surface_mouse,
        .pty_data = surface_pty_data, .pty_exit = surface_pty_exit, .frame = surface_frame,
        .agent = bar_agent, .notice = bar_toast, .dump_text = surface_dump_text,
    };
    return &surface;
}
