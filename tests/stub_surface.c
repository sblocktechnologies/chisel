/* stub_surface.c: the smallest surface that passes `chisel check`. It shows the
 * output of one shell as plain ASCII and ignores most escape sequences. Used to
 * test the kernel without the real surface.
 *
 * Built with -DSTUB_CRASH, F9..F12 crash or hang it in different ways. */
#include "chisel.h"
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LINES 1000
#define MAX_COLS 512

static const ChiselHost *host;
static int width, height, cell_w, cell_h, cols, rows, pty;
static char lines[MAX_LINES][MAX_COLS + 1]; /* ring */
static int first, count, col;               /* oldest line, lines in use, cursor column */
static int esc;                             /* 0 text, 1 after ESC, 2 CSI, 3 OSC */
static int bar_open, meta;
static char bar[256], status[256];

static char *current(void) { return lines[(first + count - 1) % MAX_LINES]; }

static void new_line(void) {
    if (count < MAX_LINES) count++;
    else first = (first + 1) % MAX_LINES;
    current()[0] = 0;
}

static void put(uint8_t c) {
    if (esc == 1) { esc = c == '[' ? 2 : c == ']' ? 3 : 0; return; }
    if (esc == 2) {
        if (c < 0x40) return;
        if (c == 'K' && strlen(current()) > (size_t)col) current()[col] = 0;
        esc = 0;
        return;
    }
    if (esc == 3) { if (c == 7) esc = 0; else if (c == 27) esc = 1; return; }
    if (c == 27) esc = 1;
    else if (c == '\n') new_line();
    else if (c == '\r') col = 0;
    else if (c == '\b') { if (col) col--; }
    else if (c == '\t') do put(' '); while (col % 8);
    else if (c >= 32 && c < 127) {
        if (col >= cols) { new_line(); col = 0; }
        char *l = current();
        for (int n = (int)strlen(l); n <= col; n++) l[n] = ' ', l[n + 1] = 0;
        l[col++] = (char)c;
    }
}

static void load_font(float scale) {
    CTFontRef font = CTFontCreateWithName(CFSTR("Menlo"), 13 * scale, NULL);
    UniChar chars[95];
    CGGlyph glyphs[95];
    for (int i = 0; i < 95; i++) chars[i] = (UniChar)(32 + i);
    CTFontGetGlyphsForCharacters(font, chars, glyphs, 95);
    CGSize adv;
    CTFontGetAdvancesForGlyphs(font, kCTFontOrientationDefault, glyphs, &adv, 1);
    cell_w = (int)(adv.width + 0.99);
    cell_h = (int)(CTFontGetAscent(font) + CTFontGetDescent(font) + 0.99);
    int w = cell_w * 95;
    uint8_t *gray = calloc((size_t)w, (size_t)cell_h), *rgba = malloc((size_t)w * cell_h * 4);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceGray();
    CGContextRef ctx = CGBitmapContextCreate(gray, w, cell_h, 8, w, cs, kCGImageAlphaNone);
    CGContextSetGrayFillColor(ctx, 1, 1);
    for (int i = 0; i < 95; i++) {
        CGPoint at = {i * cell_w, CTFontGetDescent(font)};
        CTFontDrawGlyphs(font, &glyphs[i], &at, 1, ctx);
    }
    for (int i = 0; i < w * cell_h; i++) memset(rgba + i * 4, 255, 3), rgba[i * 4 + 3] = gray[i];
    host->atlas_upload(0, 0, w, cell_h, rgba);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);
    CFRelease(font);
    free(gray);
    free(rgba);
}

static void layout(int w, int h) {
    width = w;
    height = h;
    cols = w / cell_w < MAX_COLS ? w / cell_w : MAX_COLS;
    rows = h / cell_h;
    if (cols < 2) cols = 2;
    if (rows < 2) rows = 2;
}

static void init(const ChiselHost *h, int w, int hh, float scale, int reloaded) {
    host = h;
    count = 1;
    load_font(scale);
    layout(w, hh);
    if (reloaded && host->pty_list(&pty, 1) == 1) {
        host->pty_replay(pty);
        host->pty_resize(pty, cols, rows, w, hh);
    } else {
        ChiselSpawn s = {.cols = cols, .rows = rows};
        pty = host->pty_spawn(&s);
    }
    host->request_frame();
}

static void shutdown_(void) {}

static void resize(int w, int h, float scale) {
    (void)scale;
    layout(w, h);
    host->pty_resize(pty, cols, rows, w, h);
    host->request_frame();
}

static void focus(int f) { (void)f; }

#ifdef STUB_CRASH
static int sink(int n) { volatile char pad[4096]; pad[0] = (char)n; return sink(n + 1) + pad[0]; }
static void crash(uint32_t key) {
    if (key == CHISEL_KEY_F9) abort();
    if (key == CHISEL_KEY_F10) sink(0);
    if (key == CHISEL_KEY_F11) for (volatile int i = 0;; i++) {}
    if (key == CHISEL_KEY_F12) *(volatile int *)8 = 1;
}
#endif

static void key(const ChiselKey *k) {
#ifdef STUB_CRASH
    crash(k->key);
#endif
    host->request_frame();
    if (k->mods & CHISEL_MOD_CMD) {
        if (k->key == 'k') { bar_open = !bar_open; bar[0] = 0; }
        if (k->key == 'o') host->set_option_as_meta(meta = !meta);
        if (k->key == 'v') {
            char *s = host->clipboard_get();
            if (s) host->pty_write(pty, s, strlen(s));
            free(s);
        }
        return;
    }
    if (bar_open) {
        size_t n = strlen(bar);
        if (k->key == CHISEL_KEY_ESCAPE) bar_open = 0;
        else if (k->key == CHISEL_KEY_ENTER) {
            bar_open = 0;
            snprintf(status, sizeof status, host->agent_start(bar) ? "agent: could not start" : "agent: running");
        } else if (k->key == CHISEL_KEY_BACKSPACE) { if (n) bar[n - 1] = 0; }
        else if (k->text) strlcat(bar, k->text, sizeof bar);
        return;
    }
    char c = (char)(k->key & 0x1f), plain = (char)k->key;
    if (k->mods & CHISEL_MOD_ALT && !k->text) {
        host->pty_write(pty, "\x1b", 1);
        if (k->key < 128) { host->pty_write(pty, &plain, 1); return; }
    }
    if (k->mods & CHISEL_MOD_CTRL && k->key < 128) host->pty_write(pty, &c, 1);
    else if (k->text) host->pty_write(pty, k->text, strlen(k->text));
    else if (k->key == CHISEL_KEY_ENTER) host->pty_write(pty, "\r", 1);
    else if (k->key == CHISEL_KEY_BACKSPACE) host->pty_write(pty, "\x7f", 1);
    else if (k->key == CHISEL_KEY_TAB) host->pty_write(pty, "\t", 1);
    else if (k->key == CHISEL_KEY_ESCAPE) host->pty_write(pty, "\x1b", 1);
    else if (k->key >= CHISEL_KEY_UP && k->key <= CHISEL_KEY_RIGHT) {
        char seq[3] = {27, '[', "ABDC"[k->key - CHISEL_KEY_UP]};
        host->pty_write(pty, seq, 3);
    }
}

static void mouse(const ChiselMouse *m) { (void)m; }

static void pty_data(int id, const uint8_t *d, size_t n, int replay) {
    (void)replay;
    if (id != pty) return;
    for (size_t i = 0; i < n; i++) put(d[i]);
    host->request_frame();
}

static void pty_exit(int id, int st) { (void)id; (void)st; host->quit(); }

static ChiselQuad *quads;
static int nquads, cap;

static void quad(ChiselQuad q) {
    if (nquads == cap) quads = realloc(quads, (size_t)(cap = cap ? cap * 2 : 1024) * sizeof *quads);
    quads[nquads++] = q;
}

static void text(const char *s, int row, uint32_t color) {
    for (int x = 0; s[x]; x++)
        if (s[x] > 32 && s[x] < 127)
            quad((ChiselQuad){x * cell_w, row * cell_h, cell_w, cell_h, (s[x] - 32) * cell_w, 0, cell_w, cell_h,
                             color, CHISEL_QUAD_GLYPH});
}

static int top(void) { return count > rows ? count - rows : 0; }

static void frame(double now) {
    (void)now;
    nquads = 0;
    for (int r = 0; r < rows && top() + r < count; r++) text(lines[(first + top() + r) % MAX_LINES], r, 0xe0e0e0ff);
    int cur = count - 1 - top();
    host->set_caret(col * cell_w, cur * cell_h, cell_h);
    quad((ChiselQuad){.x = col * cell_w, .y = cur * cell_h, .w = cell_w, .h = cell_h, .color = 0xffffff80});
    if (bar_open || status[0]) {
        quad((ChiselQuad){.y = (rows - 1) * cell_h, .w = width, .h = height - (rows - 1) * cell_h, .color = 0x303060ff});
        text(bar_open ? "customize>" : status, rows - 1, 0xffd080ff);
        for (size_t i = strlen(bar); bar_open && i--;) {
            char one[2] = {bar[i], 0};
            text(one, rows - 1, 0xffffffff);
            if (bar[i] > 32) quads[nquads - 1].x = (11 + (int)i) * cell_w;
        }
    }
    host->draw(quads, nquads, 0x000000ff);
}

static void agent(int kind, const char *d, size_t n) {
    snprintf(status, sizeof status, "agent%s: %.*s", kind == CHISEL_AGENT_EXIT ? " exit" : "", (int)n, d);
    host->request_frame();
}

static void notice(int level, const char *s) {
    snprintf(status, sizeof status, "%s%s", level == CHISEL_NOTICE_ERROR ? "error: " : "", s);
    host->request_frame();
}

static size_t dump_text(char *buf, size_t size) {
    size_t n = 0;
    for (int r = 0; r < rows; r++) {
        const char *l = top() + r < count ? lines[(first + top() + r) % MAX_LINES] : "";
        size_t len = strlen(l);
        while (len && l[len - 1] == ' ') len--;
        if (n + len + 2 > size) break;
        if (r) buf[n++] = '\n';
        memcpy(buf + n, l, len);
        n += len;
    }
    if (size) buf[n] = 0;
    return n;
}

static const ChiselSurface surface = {
    .api_version = CHISEL_API_VERSION, .init = init, .shutdown = shutdown_, .resize = resize, .focus = focus,
    .key = key, .mouse = mouse, .pty_data = pty_data, .pty_exit = pty_exit, .frame = frame, .agent = agent,
    .notice = notice, .dump_text = dump_text,
};

__attribute__((visibility("default"))) const ChiselSurface *chisel_surface_entry(void) { return &surface; }
