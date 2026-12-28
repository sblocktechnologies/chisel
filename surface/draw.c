/* draw.c: see draw.h. Reading order: quads, shapes, text. */
#include "draw.h"
#include "vt.h"

/* ---- quads -------------------------------------------------------------- */
static const Area NO_CLIP = {-1e6f, -1e6f, 2e6f, 2e6f};
static Quads frame;
static Quads *target = &frame;
static Area clip = {-1e6f, -1e6f, 2e6f, 2e6f};

void draw_begin(void) {
    frame.n = 0;
    target = &frame;
    clip = NO_CLIP;
}

void draw_end(uint32_t clear_color) { host->draw(frame.q, frame.n, clear_color); }

Quads *draw_to(Quads *list) {
    Quads *old = target;
    target = list ? list : &frame;
    return old;
}

Area draw_clip(Area r) {
    Area old = clip;
    clip = r;
    return old;
}

static void add(ChiselQuad q) {
    float x0 = fmaxf(q.x, clip.x), y0 = fmaxf(q.y, clip.y);
    float x1 = fminf(q.x + q.w, clip.x + clip.w), y1 = fminf(q.y + q.h, clip.y + clip.h);
    if (x1 <= x0 || y1 <= y0) return;
    if (x1 - x0 < q.w || y1 - y0 < q.h) { /* cut; glyphs are drawn 1:1, so the source shrinks alike */
        q.u += x0 - q.x;
        q.v += y0 - q.y;
        q.x = x0, q.y = y0;
        q.w = q.uw = x1 - x0, q.h = q.vh = y1 - y0;
    }
    if (target->n == target->cap) {
        target->cap = target->cap ? target->cap * 2 : 64;
        target->q = realloc(target->q, (size_t)target->cap * sizeof *target->q);
        if (!target->q) abort();
    }
    target->q[target->n++] = q;
}

void draw_copy(const Quads *list, float dx, float dy) {
    for (int i = 0; i < list->n; i++) {
        ChiselQuad q = list->q[i];
        q.x += dx;
        q.y += dy;
        add(q);
    }
}

/* ---- shapes ------------------------------------------------------------- */
void draw_rect(Area r, uint32_t color) {
    ChiselQuad *last = target->n ? &target->q[target->n - 1] : NULL;
    if (last && last->kind == CHISEL_QUAD_SOLID && last->color == color && last->y == r.y && last->h == r.h &&
        last->x + last->w == r.x && r.x + r.w <= clip.x + clip.w) {
        last->w += r.w; /* continue the previous one: backgrounds and underlines become one quad */
        return;
    }
    add((ChiselQuad){.x = r.x, .y = r.y, .w = r.w, .h = r.h, .color = color, .kind = CHISEL_QUAD_SOLID});
}

void draw_outline(Area r, float t, uint32_t color) {
    draw_rect((Area){r.x, r.y, r.w, t}, color);
    draw_rect((Area){r.x, r.y + r.h - t, r.w, t}, color);
    draw_rect((Area){r.x, r.y + t, t, r.h - 2 * t}, color);
    draw_rect((Area){r.x + r.w - t, r.y + t, t, r.h - 2 * t}, color);
}

/* One strip per pixel row in the corners, with a soft pixel at both ends. */
void draw_round_rect(Area r, float radius, uint32_t color) {
    radius = roundf(fminf(radius, fminf(r.w, r.h) / 2));
    for (int i = 0; i < (int)radius; i++) {
        float up = radius - (float)i - 0.5f, inset = radius - sqrtf(radius * radius - up * up);
        float solid = ceilf(inset);
        uint32_t soft = (color & 0xFFFFFF00) | (uint32_t)((float)(color & 0xFF) * (solid - inset));
        for (int bottom = 0; bottom < 2; bottom++) {
            float y = bottom ? r.y + r.h - 1 - (float)i : r.y + (float)i;
            draw_rect((Area){r.x + solid, y, r.w - 2 * solid, 1}, color);
            draw_rect((Area){r.x + solid - 1, y, 1, 1}, soft);
            draw_rect((Area){r.x + r.w - solid, y, 1, 1}, soft);
        }
    }
    draw_rect((Area){r.x, r.y + radius, r.w, r.h - 2 * radius}, color);
}

void draw_panel(Area r) {
    float line = px(0.5f), radius = px(8);
    draw_round_rect(r, radius, UI_BORDER);
    draw_round_rect((Area){r.x + line, r.y + line, r.w - 2 * line, r.h - 2 * line}, radius - line, UI_BG);
}

/* ---- text --------------------------------------------------------------- */
void draw_glyph(const Font *f, float x, float y, uint32_t cp, const char *cluster, int style, int cells, uint32_t color) {
    const Glyph *g = font_glyph(f, cp, cluster, style, cells);
    if (!g->w) return;
    add((ChiselQuad){roundf(x) + g->x, roundf(y) + g->y, g->w, g->h, g->u, g->v, g->w, g->h, color,
                    g->color ? CHISEL_QUAD_IMAGE : CHISEL_QUAD_GLYPH});
}

/* Decode one code point; bad bytes become U+FFFD one at a time. */
static const char *decode(const char *s, uint32_t *cp) {
    uint8_t c = (uint8_t)*s++;
    int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    *cp = c < 0x80 ? c : more ? c & (0x3F >> more) : 0xFFFD;
    for (; more > 0; more--, s++) {
        if (((uint8_t)*s & 0xC0) != 0x80) { *cp = 0xFFFD; break; }
        *cp = *cp << 6 | ((uint8_t)*s & 0x3F);
    }
    return s;
}

int draw_next_char(const char **s, uint32_t *cp, char out[32]) {
    const char *start = *s, *end = decode(start, cp);
    int width = vt_char_width(*cp);
    for (uint32_t next; *end; ) {
        const char *after = decode(end, &next);
        if (vt_char_width(next) != 0 || next < 0x20 || after - start > 31) break;
        end = after;
    }
    memcpy(out, start, (size_t)(end - start));
    out[end - start] = 0;
    *s = end;
    return width;
}

float draw_text(const Font *f, float x, float y, const char *s, uint32_t color) {
    char text[32];
    while (*s) {
        uint32_t cp;
        int cells = draw_next_char(&s, &cp, text);
        int cluster = *decode(text, &cp) != 0; /* more than one code point */
        if (cp > ' ' && cells > 0) draw_glyph(f, x, y, cp, cluster ? text : NULL, FONT_REGULAR, cells, color);
        x += (float)(cells * f->cell_w);
    }
    return x;
}

float draw_text_width(const Font *f, const char *s) {
    int cells = 0;
    uint32_t cp;
    char text[32];
    while (*s) cells += draw_next_char(&s, &cp, text);
    return (float)(cells * f->cell_w);
}

int draw_text_wrapped(const Font *f, float x, float y, float width, int max_lines, const char *s, uint32_t color, int dry_run) {
    int limit = (int)(width / (float)f->cell_w), lines = 0;
    while (*s && lines < max_lines) {
        /* Find where this line ends: the last space that fits, or the limit. */
        const char *end = s, *space = NULL, *p = s;
        int cells = 0, room = lines == max_lines - 1 ? limit - 1 : limit; /* the last one may need a "…" */
        uint32_t cp;
        char text[32], line[1024];
        while (*p && *p != '\n') {
            const char *before = p;
            cells += draw_next_char(&p, &cp, text);
            if (cp == ' ') space = before;
            if (cells > room) break;
            end = p;
        }
        if (cells > room && space && space > s) end = space;
        if (end == s && *s != '\n') end = p; /* narrower than one character */
        const char *next = end;
        while (*next == ' ') next++;
        if (*next == '\n') next++;
        int cut = *next && ++lines == max_lines, n = (int)(end - s);
        if (!*next) lines++;
        if (n > 1000) n = 1000;
        snprintf(line, sizeof line, "%.*s%s", n, s, cut ? "…" : "");
        if (!dry_run) draw_text(f, x, y + (float)((lines - 1) * f->cell_h), line, color);
        s = next;
    }
    return lines;
}
