/* grid.c: draws a terminal. See term.h.
 *
 * Every row becomes two quad lists (behind the text, and the text), kept until
 * its contents change, so a frame mostly copies. Order: pane background, row
 * backgrounds, selection, text, cursor, scrollbar, bell flash.
 * Reading order: one row, selection, cursor, the frame. */
#include "box.h"
#include "term.h"

/* ---- one row ------------------------------------------------------------ */
static int font_style(const VTCell *c) {
    return (c->attrs & VT_BOLD ? FONT_BOLD : 0) | (c->attrs & VT_ITALIC ? FONT_ITALIC : 0);
}

static void draw_cell_text(const Term *t, const VTCell *c, float x, float y, uint32_t color) {
    char text[VT_CELL_TEXT_MAX];
    if (c->cp & VT_CLUSTER) vt_cell_text(t->vt, c, text);
    else if (c->cp <= ' ') return;
    draw_glyph(term_font(t), x, y, c->cp & VT_CLUSTER ? 0 : c->cp, c->cp & VT_CLUSTER ? text : NULL, font_style(c),
               c->attrs & VT_WIDE ? 2 : 1, color);
}

static void draw_underline(const Font *f, int style, float x, uint32_t color) {
    float y = (float)f->underline, line = (float)f->line, w = (float)f->cell_w;
    if (style == 3) draw_glyph(f, x, 0, BOX_CURLY, NULL, 0, 1, color);
    else if (style == 4) for (float i = 0; i < w; i += 2 * line) draw_rect((Area){x + i, y, fminf(line, w - i), line}, color);
    else if (style == 5) draw_rect((Area){x + roundf(w / 4), y, roundf(w / 2), line}, color);
    else if (style == 2) {
        y = fminf(y, (float)f->cell_h - 3 * line); /* room for both */
        draw_rect((Area){x, y, w, line}, color);
        draw_rect((Area){x, y + 2 * line, w, line}, color);
    } else draw_rect((Area){x, y, w, line}, color);
}

static const RowCache *cached_row(Term *t, int row, uint32_t pane_bg) {
    uint64_t generation = vt_row_info(t->vt, row).generation;
    RowCache *rc = &t->cache[generation & (ROW_CACHE - 1)];
    if (rc->generation == generation) return rc;
    rc->generation = generation;
    rc->back.n = rc->front.n = 0;

    const Font *f = term_font(t);
    const VTCell *cells = vt_row(t->vt, row);
    float w = (float)f->cell_w, h = (float)f->cell_h;
    Quads *before = draw_to(&rc->back);
    for (int c = 0; c < vt_cols(t->vt); c++) {
        const VTCell *cell = &cells[c];
        uint32_t fg, bg;
        vt_cell_colors(t->vt, cell, &fg, &bg);
        float x = (float)c * w;
        draw_to(&rc->back);
        if (bg != pane_bg) draw_rect((Area){x, 0, w, h}, OPAQUE(bg));
        if (cell->attrs & VT_UNDERLINE) draw_underline(f, VT_UNDERLINE_STYLE(cell->attrs), x, OPAQUE(fg));
        if (cell->attrs & VT_OVERLINE) draw_rect((Area){x, 0, w, (float)f->line}, OPAQUE(fg));
        draw_to(&rc->front);
        if (fg != bg) draw_cell_text(t, cell, x, 0, OPAQUE(fg));
        if (cell->attrs & VT_STRIKE) draw_rect((Area){x, roundf((float)f->baseline * 0.68f), w, (float)f->line}, OPAQUE(fg));
    }
    draw_to(before);
    return rc;
}

/* Rows were drawn with colors and glyphs that are gone: draw them again. */
static void check_cache(Term *t) {
    if (t->cache_glyphs == font_generation() && t->cache_colors == vt_color_generation(t->vt)) return;
    t->cache_glyphs = font_generation();
    t->cache_colors = vt_color_generation(t->vt);
    for (int i = 0; i < ROW_CACHE; i++) t->cache[i].generation = 0;
}

/* ---- selection, cursor, scrollbar ------------------------------------------ */
static void draw_selection(const Term *t, int row, float x, float y) {
    const Font *f = term_font(t);
    int64_t line = row + (int64_t)vt_dropped_rows(t->vt);
    if (line < t->sel_start.row || line > t->sel_end.row) return;
    int from = line == t->sel_start.row ? t->sel_start.col : 0;
    int to = line == t->sel_end.row ? t->sel_end.col : vt_cols(t->vt);
    if (to > from) draw_rect((Area){x + (float)(from * f->cell_w), y, (float)((to - from) * f->cell_w), (float)f->cell_h}, SELECTION_COLOR);
}

/* Is the cursor lit now? If it blinks, ask for a frame at the next change. */
static int cursor_lit(const Term *t, int blink, double now) {
    double idle = now - t->active_at;
    if (!blink || !t->focused || idle > CURSOR_BLINK_STOP || idle < 0) return 1;
    double phase = fmod(idle, 2 * CURSOR_BLINK_TIME);
    int lit = phase < CURSOR_BLINK_TIME;
    host->request_frame_after((lit ? CURSOR_BLINK_TIME : 2 * CURSOR_BLINK_TIME) - phase + 0.001);
    return lit;
}

/* x, y: the top left of the screen's first row. */
static void draw_cursor(const Term *t, float x, float y, uint32_t bg, double now) {
    const Font *f = term_font(t);
    VTCursor cur = vt_cursor(t->vt);
    if (cur.by_default) cur.shape = CURSOR_SHAPE, cur.blink = CURSOR_BLINK;
    x += (float)(cur.col * f->cell_w);
    y += (float)(cur.row * f->cell_h);
    if (t->focused) host->set_caret(x, y, (float)f->cell_h);
    if (!cur.visible || !cursor_lit(t, cur.blink, now)) return;

    const VTCell *cell = vt_row(t->vt, vt_scrollback(t->vt) + cur.row) + cur.col;
    float w = (float)(f->cell_w * (cell->attrs & VT_WIDE ? 2 : 1)), h = (float)f->cell_h, thin = fmaxf(px(1), 1);
    uint32_t color = OPAQUE(vt_color(t->vt, VT_SLOT_CURSOR));
    if (!t->focused) draw_outline((Area){x, y, w, h}, thin, color);
    else if (cur.shape == VT_CURSOR_BAR) draw_rect((Area){x, y, thin * 2, h}, color);
    else if (cur.shape == VT_CURSOR_UNDERLINE) draw_rect((Area){x, y + h - thin * 2, w, thin * 2}, color);
    else {
        draw_rect((Area){x, y, w, h}, color);
        draw_cell_text(t, cell, x, y, OPAQUE(bg));
    }
}

static void draw_scrollbar(const Term *t) {
    if (t->scroll <= 0) return;
    float cell = (float)term_font(t)->cell_h, view = (float)vt_rows(t->vt) * cell;
    float total = (float)vt_total_rows(t->vt) * cell, w = px(3), track = t->rect.h - 2 * w;
    float h = fmaxf(track * view / total, px(24));
    float y = (track - h) * (1 - t->scroll / (total - view));
    draw_rect((Area){t->rect.x + t->rect.w - w - px(2), t->rect.y + w + roundf(y), w, roundf(h)}, SCROLLBAR_COLOR);
}

/* ---- the frame ---------------------------------------------------------------- */
static void build(Term *t, double now) {
    const Font *f = term_font(t);
    Area grid = term_grid(t);
    uint32_t fg, bg;
    vt_cell_colors(t->vt, &(VTCell){0}, &fg, &bg); /* a blank cell: the pane's background */
    check_cache(t);

    Area outside = draw_clip(t->rect);
    draw_rect(t->rect, OPAQUE(bg));
    float offset, h = (float)f->cell_h;
    int top = term_top_row(t, &offset), rows = vt_rows(t->vt) + (offset > 0);
    float y = grid.y - offset;
    if (offset > 0) draw_clip((Area){t->rect.x, grid.y, t->rect.w, (float)vt_rows(t->vt) * h});
    for (int r = 0; r < rows; r++) draw_copy(&cached_row(t, top + r, bg)->back, grid.x, y + (float)r * h);
    for (int r = 0; r < rows; r++) draw_selection(t, top + r, grid.x, y + (float)r * h);
    for (int r = 0; r < rows; r++) draw_copy(&cached_row(t, top + r, bg)->front, grid.x, y + (float)r * h);
    draw_cursor(t, grid.x, y + (float)(vt_scrollback(t->vt) - top) * h, bg, now);
    draw_clip(t->rect);
    draw_scrollbar(t);
    draw_clip(outside);
}

void term_draw(Term *t, double now) {
    const double SYNC_TIMEOUT = 0.15, FLASH = 0.12; /* seconds */
    term_drag_scroll(t, now);
    /* A program is in the middle of an update (mode 2026): keep the old picture,
     * but not for long, in case it never ends. */
    double held = now - t->sync_at;
    if (vt_modes(t->vt) & VT_MODE_SYNC && held < SYNC_TIMEOUT && t->shown.n && t->cache_glyphs == font_generation()) {
        host->request_frame_after(SYNC_TIMEOUT - held);
    } else {
        t->shown.n = 0;
        Quads *before = draw_to(&t->shown);
        build(t, now);
        draw_to(before);
    }
    draw_copy(&t->shown, 0, 0);

    double flash = FLASH - (now - t->bell_at);
    if (t->bell_at && flash > 0) {
        draw_rect(t->rect, BELL_COLOR);
        host->request_frame_after(flash);
    }
}
