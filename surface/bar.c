/* bar.c: see bar.h. All state is one plain struct that survives a reload.
 * Reading order: state, conversations, editing, keys and mouse, the agent, drawing. */
#include "bar.h"
#include "history.h"
#include "stream.h"

static struct {
    int open, running;
    char session[64];       /* the conversation on show; "": none, or not logged */
    int fresh;              /* the next request starts a new conversation */
    int scroll;             /* lines the conversation is scrolled up */
    int listing;            /* choosing from the list of conversations: */
    int listed, pick;       /* how many there are, and the marked one */
    char input[2000];       /* the request being typed */
    int cursor;             /* byte offset into input */
    int recall;             /* which earlier request is in input (history_prompt); -1: none */
    char draft[2000];       /* what was typed before recalling */
    char doing[400];        /* its latest step */
    char said[1200];        /* its latest words, shown until there is an answer */
    double started;
    char toast[600];
    int toast_level;
    double toast_until;
} bar;

#define PAGE 10 /* what Page Up scrolls, and the most rows of the list */

static Area panel, list; /* where the bar and the rows of the list are, for the mouse */
static int list_top;     /* the first conversation in view */
static float wheel;      /* scrolled, but less than a line so far */

void bar_save(void) { host->state_set("bar", &bar, sizeof bar); }

/* ---- conversations ------------------------------------------------------------- */
static void show(const char *session, int go_on) {
    strlcpy(bar.session, session, sizeof bar.session);
    bar.fresh = !go_on;
    bar.scroll = bar.listing = 0;
    history_open(session);
}

/* The latest one. After some hours the next request no longer continues it. */
static void show_current(void) {
    char name[sizeof bar.session];
    show(name, history_current(name, sizeof name) || bar.running);
}

static void open_list(void) {
    bar.listed = history_sessions();
    bar.listing = 1, bar.pick = 0;
    bar.recall = -1; /* history_sessions forgot those */
}

void bar_init(int reloaded) {
    size_t n;
    const void *saved = host->state_get("bar", &n);
    memset(&bar, 0, sizeof bar);
    if (reloaded && saved && n == sizeof bar) memcpy(&bar, saved, n);
    /* The struct may have changed since it was saved: trust nothing in it. */
    bar.input[sizeof bar.input - 1] = bar.session[sizeof bar.session - 1] = bar.doing[sizeof bar.doing - 1] = 0;
    bar.said[sizeof bar.said - 1] = bar.toast[sizeof bar.toast - 1] = 0;
    bar.listing = 0, bar.recall = -1;
    bar.cursor = clampi(bar.cursor, 0, (int)strlen(bar.input));
    if (bar.toast_until > host->now() + ERROR_SECONDS) bar.toast_until = 0;
    bar.running = host->agent_running();
    /* An agent this bar did not start (the kernel's update): time it from now. */
    if (bar.running && (bar.started <= 0 || bar.started > host->now())) bar.started = host->now();
    if (bar.running) show_current();
    else history_open(bar.open ? bar.session : "");
}

/* ---- editing the request ----------------------------------------------------- */
static void insert(const char *text) {
    size_t n = strlen(text), length = strlen(bar.input);
    if (length + n >= sizeof bar.input) return;
    memmove(bar.input + bar.cursor + n, bar.input + bar.cursor, length - (size_t)bar.cursor + 1);
    memcpy(bar.input + bar.cursor, text, n);
    for (size_t i = 0; i < n; i++)
        if ((uint8_t)bar.input[bar.cursor + (int)i] < ' ') bar.input[bar.cursor + (int)i] = ' ';
    bar.cursor += (int)n;
}

static void erase(int from, int to) {
    memmove(bar.input + from, bar.input + to, strlen(bar.input + to) + 1);
    bar.cursor = from;
}

/* The offset one character to the left (-1) or right (1). */
static int step(int at, int direction) {
    int end = (int)strlen(bar.input);
    do at += direction; while (at > 0 && at < end && ((uint8_t)bar.input[at] & 0xC0) == 0x80);
    return clampi(at, 0, end);
}

/* Older (1) or newer (-1) requests, like Up and Down in a shell. */
static void recall(int direction) {
    int to = bar.recall + direction;
    if (to < -1) return;
    if (bar.recall < 0) {
        history_sessions();
        strlcpy(bar.draft, bar.input, sizeof bar.draft);
    }
    const char *text = to < 0 ? bar.draft : history_prompt(to);
    if (!text) return;
    bar.recall = to;
    erase(0, (int)strlen(bar.input));
    insert(text);
}

static void submit(void) {
    char *request = bar.input;
    while (*request == ' ') request++;
    if (!*request) return;
    bar.toast_until = 0;
    if (host->agent_start_in(request, bar.fresh ? NULL : bar.session)) {
        /* The kernel says why in a notice, except when an agent is running. */
        if (bar.toast_until == 0) bar_toast(CHISEL_NOTICE_ERROR, "Claude could not start.");
        return;
    }
    char session[sizeof bar.session];
    history_current(session, sizeof session);
    if (bar.fresh || strcmp(session, bar.session)) history_open(""); /* it is not a follow-up */
    history_ask(request);
    strlcpy(bar.session, session, sizeof bar.session);
    strlcpy(bar.doing, "Starting", sizeof bar.doing);
    bar.said[0] = bar.input[0] = 0;
    bar.cursor = bar.fresh = bar.scroll = 0;
    bar.recall = -1;
    bar.running = 1;
    bar.started = host->now();
    bar_save();
}

/* ---- keys and mouse ---------------------------------------------------------------------- */
int bar_is_open(void) { return bar.open; }

void bar_toggle(void) {
    if (bar.open) { bar_close(); return; }
    bar.open = 1;
    bar.recall = -1;
    show_current();
    host->request_frame();
}

void bar_close(void) {
    if (!bar.running) bar.input[0] = 0, bar.cursor = 0;
    bar.open = bar.listing = 0;
    host->request_frame();
}

void bar_paste(const char *utf8) {
    if (!bar.running && !bar.listing) insert(utf8);
    host->request_frame();
}

static float list_row_height(void) { return (float)font_at(UI_FONT_SIZE)->cell_h + px(6); }

static void move_pick(int by) { bar.pick = clampi(bar.pick + by, 0, bar.listed ? bar.listed - 1 : 0); }
static void open_pick(void) { if (bar.listed) show(history_session(bar.pick)->name, 1); }

static void list_key(const ChiselKey *k) {
    if (k->key == CHISEL_KEY_ENTER) open_pick();
    else if (k->key == CHISEL_KEY_UP) move_pick(-1);
    else if (k->key == CHISEL_KEY_DOWN) move_pick(1);
    else if (k->key == CHISEL_KEY_PAGEUP) move_pick(-PAGE);
    else if (k->key == CHISEL_KEY_PAGEDOWN) move_pick(PAGE);
}

int bar_mouse(const ChiselMouse *m) {
    if (!bar.open || !area_has(panel, m->x, m->y)) return 0;
    if (m->type == CHISEL_MOUSE_SCROLL) {
        int lines = (int)(wheel += m->dy / (float)font_at(UI_FONT_SIZE)->cell_h);
        wheel -= (float)lines;
        if (bar.listing) move_pick(-lines); else bar.scroll += lines;
    } else if (m->type == CHISEL_MOUSE_DOWN && bar.listing && area_has(list, m->x, m->y)) {
        bar.pick = list_top + (int)((m->y - list.y) / list_row_height());
        open_pick();
    }
    host->request_frame();
    return 1;
}

void bar_key(const ChiselKey *k) {
    int ctrl = k->mods & CHISEL_MOD_CTRL, cmd = k->mods & CHISEL_MOD_CMD;
    int end = (int)strlen(bar.input), cancel = k->key == CHISEL_KEY_ESCAPE || (ctrl && k->key == 'c');
    host->request_frame();
    if (bar.listing) {
        if (cancel || (cmd && k->key == 'y')) bar.listing = 0;
        else list_key(k);
    } else if (k->key == CHISEL_KEY_PAGEUP) bar.scroll += PAGE; /* drawing limits it */
    else if (k->key == CHISEL_KEY_PAGEDOWN) bar.scroll -= PAGE;
    else if (bar.running) {
        if (cancel) { strlcpy(bar.doing, "Stopping", sizeof bar.doing); host->agent_stop(); }
        else if (k->key == CHISEL_KEY_ENTER) bar_close();
    } else if (cancel) bar_close();
    else if (k->key == CHISEL_KEY_ENTER) submit();
    else if (cmd && k->key == 'n') show("", 0);
    else if (cmd && k->key == 'y') open_list();
    else if (k->key == CHISEL_KEY_UP) recall(1);
    else if (k->key == CHISEL_KEY_DOWN) recall(-1);
    else if (k->key == CHISEL_KEY_LEFT) bar.cursor = cmd ? 0 : step(bar.cursor, -1);
    else if (k->key == CHISEL_KEY_RIGHT) bar.cursor = cmd ? end : step(bar.cursor, 1);
    else if (k->key == CHISEL_KEY_HOME || (ctrl && k->key == 'a')) bar.cursor = 0;
    else if (k->key == CHISEL_KEY_END || (ctrl && k->key == 'e')) bar.cursor = end;
    else if ((cmd && k->key == CHISEL_KEY_BACKSPACE) || (ctrl && k->key == 'u')) erase(0, bar.cursor);
    else if (k->key == CHISEL_KEY_BACKSPACE) erase(step(bar.cursor, -1), bar.cursor);
    else if (k->key == CHISEL_KEY_DELETE) erase(bar.cursor, step(bar.cursor, 1));
    else if (k->text && !ctrl && !cmd) insert(k->text);
}

/* ---- the agent and messages ------------------------------------------------------ */
void bar_toast(int level, const char *utf8) {
    strlcpy(bar.toast, utf8, sizeof bar.toast);
    bar.toast_level = level;
    bar.toast_until = host->now() + (level == CHISEL_NOTICE_ERROR ? ERROR_SECONDS : TOAST_SECONDS);
    host->request_frame();
}

static void agent_finished(int code) {
    int count;
    char session[sizeof bar.session];
    bar.running = bar.said[0] = 0;
    history_end(code);
    const Turn *turns = history_turns(&count), *last = count ? &turns[count - 1] : NULL;
    if (!bar.open) {
        bar_toast(last && last->failed ? CHISEL_NOTICE_ERROR : CHISEL_NOTICE_INFO, last ? last->answer : "Done.");
        bar.toast_until = host->now() + ERROR_SECONDS; /* it may be a few sentences */
    }
    /* The kernel starts a new session when Claude no longer has the old one. */
    history_current(session, sizeof session);
    if (strcmp(session, bar.session)) show(session, 1);
}

void bar_agent(int kind, const char *data, size_t n) {
    char text[sizeof bar.said];
    if (kind == CHISEL_AGENT_EXIT) agent_finished(atoi(data));
    else switch (stream_read(data, n, text, sizeof text)) {
        case STREAM_TEXT: strlcpy(bar.said, text, sizeof bar.said); break;
        case STREAM_TOOL: strlcpy(bar.doing, text, sizeof bar.doing); break;
        case STREAM_RESULT: case STREAM_FAILED: history_feed(data, n);
    }
    host->request_frame();
}

/* ---- drawing ----------------------------------------------------------------------- */
/* "✻ Edit surface/term.c     0:42", cut to fit width. Animates. */
static void draw_progress(const Font *f, float x, float y, float width, double now) {
    static const char *const STAR[] = {"·", "✢", "✳", "✶", "✻", "✽", "✻", "✶", "✳", "✢"};
    char clock[32];
    int seconds = (int)(now - bar.started);
    snprintf(clock, sizeof clock, "%d:%02d", seconds / 60, seconds % 60);
    float cell = (float)f->cell_w, clock_x = x + width - draw_text_width(f, clock);
    draw_text(f, x, y, STAR[(int)(now * 8) % 10], UI_ACCENT);
    Area old = draw_clip((Area){x, y, clock_x - x - cell, (float)f->cell_h});
    draw_text(f, x + 2 * cell, y, bar.doing, UI_TEXT);
    draw_clip(old);
    draw_text(f, clock_x, y, clock, UI_DIM);
    host->request_frame_after(0.125);
}

/* The request with its caret, scrolled sideways to keep the caret in view. */
static void draw_input(const Font *f, float x, float y, float width) {
    float cell = (float)f->cell_w, h = (float)f->cell_h;
    char left[sizeof bar.input];
    snprintf(left, sizeof left, "%.*s", bar.cursor, bar.input);
    draw_text(f, x, y, "❯", UI_ACCENT);
    x += 2 * cell;
    width -= 2 * cell;
    float caret = draw_text_width(f, left), shift = fmaxf(0, caret - width + cell);
    Area old = draw_clip((Area){x, y, width, h});
    if (bar.input[0]) draw_text(f, x - shift, y, bar.input, UI_TEXT);
    else draw_text(f, x, y, bar.fresh ? "Ask Claude to change this terminal" : "Ask a follow-up", UI_DIM);
    draw_clip(old);
    draw_rect((Area){x + caret - shift - px(1), y, px(1), h}, UI_ACCENT);
    host->set_caret(x + caret - shift, y, h);
}

static float bar_width(const Font *f, Area window) { return fminf(window.w - px(60), 84 * (float)f->cell_w); }

/* An empty panel at the bottom of the window. Returns the area for its contents. */
static Area draw_open_panel(Area window, float w, float h) {
    Area in = {window.x + roundf((window.w - w) / 2), window.y + window.h - h - px(30), w, h};
    panel = (Area){in.x - px(14), in.y - px(14), w + 2 * px(14), h + 2 * px(14)};
    draw_panel(panel);
    return in;
}

/* The bottom line of the panel: keys on the left, a note on the right if it fits. */
static void draw_hint(const Font *f, Area in, const char *keys, const char *note) {
    float cell = (float)f->cell_w, y = in.y + in.h - (float)f->cell_h, x = in.x + in.w - draw_text_width(f, note);
    if (draw_text(f, in.x, y, keys, UI_DIM) + 2 * cell <= x) draw_text(f, x, y, note, UI_DIM);
}

/* Requests and answers, oldest first, a blank line between two. Returns the
 * number of lines. dry_run: only count them. */
static int draw_turns(const Font *f, float x, float y, float width, int dry_run) {
    int count, lines = 0;
    const Turn *t = history_turns(&count);
    float h = (float)f->cell_h, indent = 2 * (float)f->cell_w;
    for (int i = 0; i < count; i++) {
        const char *answer = t[i].answer ? t[i].answer : bar.running && i == count - 1 ? bar.said : "Interrupted.";
        if (i) lines++;
        if (!dry_run) draw_text(f, x, y + (float)lines * h, "❯", UI_DIM);
        lines += draw_text_wrapped(f, x + indent, y + (float)lines * h, width - indent, 999, t[i].prompt, UI_DIM, dry_run);
        lines += draw_text_wrapped(f, x + indent, y + (float)lines * h, width - indent, 999, answer,
                                   t[i].failed ? UI_ERROR : answer == bar.said || t[i].answer ? UI_TEXT : UI_DIM, dry_run);
    }
    return lines;
}

/* The part of the conversation that is in view, `rows` of its `lines`. */
static void draw_talk(const Font *f, Area r, int lines, int rows) {
    float h = (float)f->cell_h;
    Area old = draw_clip(r);
    draw_turns(f, r.x, r.y - (float)(lines - rows - bar.scroll) * h, r.w, 0);
    draw_clip(old);
    if (lines <= rows) return;
    float thumb = fmaxf(px(16), r.h * (float)rows / (float)lines), up = (r.h - thumb) * (float)bar.scroll / (float)(lines - rows);
    draw_rect((Area){r.x + r.w + px(6), r.y + r.h - thumb - up, px(3), thumb}, SCROLLBAR_COLOR);
}

static void draw_open(const Font *f, Area window, double now) {
    float width = bar_width(f, window), h = (float)f->cell_h, gap = px(8);
    int lines = draw_turns(f, 0, 0, width, 1), rows = clampi(lines, 0, (int)fmaxf(3, window.h * UI_TALK_HEIGHT / h));
    float talk = rows ? (float)rows * h + 2 * gap : 0, height = talk + h + gap + h; /* then the input and the hint */
    bar.scroll = clampi(bar.scroll, 0, lines - rows);
    Area in = draw_open_panel(window, width, height);
    if (rows) draw_talk(f, (Area){in.x, in.y, in.w, (float)rows * h}, lines, rows);
    if (bar.running) {
        draw_progress(f, in.x, in.y + talk, in.w, now);
        draw_hint(f, in, "  esc stop   ⌘K hide", "");
    } else {
        draw_input(f, in.x, in.y + talk, in.w);
        draw_hint(f, in, "  return send   ⌘N new   ⌘Y history   esc close",
                  bar.fresh ? "starts a new conversation" : "continues this conversation");
    }
}

/* "Today 11:06", "Yesterday 18:20", "Dec 24 09:15". */
static void format_time(time_t t, char *out, size_t cap) {
    time_t now = time(NULL);
    struct tm at = *localtime(&t), day = *localtime(&now);
    time_t midnight = now - day.tm_hour * 3600 - day.tm_min * 60 - day.tm_sec;
    strftime(out, cap, t >= midnight ? "Today %H:%M" : t >= midnight - 86400 ? "Yesterday %H:%M" : "%b %e %H:%M", &at);
}

static void draw_session(const Font *f, Area r, int i) {
    char when[32], turns[32];
    const Session *s = history_session(i);
    float cell = (float)f->cell_w, y = r.y + roundf((r.h - (float)f->cell_h) / 2);
    format_time(s->used, when, sizeof when);
    snprintf(turns, sizeof turns, "%d turn%s", s->turns, s->turns == 1 ? "" : "s");
    uint32_t side = i == bar.pick ? UI_TEXT : UI_DIM; /* readable on the marker */
    if (i == bar.pick) draw_round_rect((Area){r.x - px(6), r.y, r.w + px(12), r.h}, px(4), UI_BORDER);
    draw_text(f, r.x, y, when, side);
    draw_text_wrapped(f, r.x + 17 * cell, y, r.w - 28 * cell, 1, s->first, UI_TEXT, 0);
    draw_text(f, r.x + r.w - draw_text_width(f, turns), y, turns, side);
}

static void draw_list(const Font *f, Area window) {
    char note[32] = "";
    float h = (float)f->cell_h, row = list_row_height();
    int rows = clampi(bar.listed, 0, clampi((int)(window.h * UI_TALK_HEIGHT / row), 1, PAGE));
    Area in = draw_open_panel(window, bar_width(f, window), (rows ? (float)rows * row : h) + 2 * px(8) + h);
    list = (Area){in.x, in.y, in.w, (float)rows * row};
    list_top = clampi(bar.pick - rows / 2, 0, bar.listed - rows);
    for (int i = 0; i < rows; i++) draw_session(f, (Area){in.x, in.y + (float)i * row, in.w, row}, list_top + i);
    if (rows) snprintf(note, sizeof note, "%d of %d", bar.pick + 1, bar.listed);
    else draw_text(f, in.x, in.y, "No conversations yet", UI_DIM);
    draw_hint(f, in, "↑↓ move   return open   esc back", note);
}

/* The agent works while the bar is closed: one line in the corner. */
static void draw_chip(const Font *f, Area window, double now) {
    float cell = (float)f->cell_w, pad = px(8);
    float w = fminf(window.w - px(24), fminf(draw_text_width(f, bar.doing), 44 * cell) + 9 * cell + 2 * pad), h = (float)f->cell_h + 2 * px(5);
    Area r = {window.x + window.w - w - px(12), window.y + window.h - h - px(12), w, h};
    draw_panel(r);
    draw_progress(f, r.x + pad, r.y + px(5), w - 2 * pad, now);
}

static void draw_toast(const Font *f, Area window) {
    float cell = (float)f->cell_w, pad = px(12);
    float longest = fminf(window.w - px(24) - 2 * pad - 2 * cell, 60 * cell);
    float text = fminf(draw_text_width(f, bar.toast), longest);
    int lines = draw_text_wrapped(f, 0, 0, text, 8, bar.toast, 0, 1);
    Area r = {0, window.y + px(12), text + 2 * pad + 2 * cell, (float)(lines * f->cell_h) + 2 * px(8)};
    r.x = window.x + window.w - r.w - px(12);
    int error = bar.toast_level == CHISEL_NOTICE_ERROR;
    draw_panel(r);
    draw_text(f, r.x + pad, r.y + px(8), error ? "✗" : "✓", error ? UI_ERROR : UI_OK);
    draw_text_wrapped(f, r.x + pad + 2 * cell, r.y + px(8), text, 8, bar.toast, error ? UI_ERROR : UI_TEXT, 0);
}

void bar_draw(Area window, double now) {
    const Font *f = font_at(UI_FONT_SIZE);
    if (bar.open && bar.listing) draw_list(f, window);
    else if (bar.open) draw_open(f, window, now);
    else if (bar.running) draw_chip(f, window, now);
    if (now < bar.toast_until) {
        draw_toast(f, window);
        host->request_frame_after(bar.toast_until - now);
    }
}
