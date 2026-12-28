/* draw.h: what to call to put things on the screen.
 *
 * Between draw_begin and draw_end (surface.c does both, once per frame) call
 * these in back-to-front order. For example, a label with a background:
 *
 *     const Font *f = font_at(UI_FONT_SIZE);
 *     draw_rect((Area){x, y, draw_text_width(f, "hello"), f->cell_h}, UI_BG);
 *     draw_text(f, x, y, "hello", UI_TEXT);
 *
 * Colors are 0xRRGGBBAA. A terminal color 0xRRGGBB becomes one with OPAQUE(). */
#ifndef DRAW_H
#define DRAW_H

#include "font.h"

#define OPAQUE(rgb) ((uint32_t)(rgb) << 8 | 0xFF)

void draw_begin(void);
void draw_end(uint32_t clear_color); /* hands the frame to the kernel */

/* Everything drawn from now on is cut off at this rectangle. Returns the
 * previous one: put it back when done. */
Area draw_clip(Area r);

void draw_rect(Area r, uint32_t color);
void draw_outline(Area r, float thickness, uint32_t color); /* inside r */
void draw_round_rect(Area r, float radius, uint32_t color);
void draw_panel(Area r);     /* the look of the bar and toasts: border, background, round corners */

/* One terminal cell at x, y (its top left). See font_glyph for the arguments. */
void draw_glyph(const Font *f, float x, float y, uint32_t cp, const char *cluster, int style, int cells, uint32_t color);

/* One line of UTF-8 on the font's cell grid; y is the top of the line. Returns
 * the x after the last character. */
float draw_text(const Font *f, float x, float y, const char *utf8, uint32_t color);
float draw_text_width(const Font *f, const char *utf8);

/* Text broken into lines at spaces. At most max_lines, the last one ending in
 * "…" if there is more. Returns the number of lines. dry_run: only count them. */
int draw_text_wrapped(const Font *f, float x, float y, float width, int max_lines, const char *utf8, uint32_t color, int dry_run);

/* Step through UTF-8: copies the next character (with its combining marks) to
 * `out`, moves *s past it and returns its width in cells. */
int draw_next_char(const char **s, uint32_t *cp, char out[32]);

/* ---- keeping quads ------------------------------------------------------ */

/* A list of quads. Drawing goes to the frame, or to another list set with
 * draw_to: term.c keeps finished rows this way and copies them each frame. */
typedef struct Quads { ChiselQuad *q; int n, cap; } Quads;

Quads *draw_to(Quads *list); /* NULL: the frame. Returns the previous target. */
void draw_copy(const Quads *list, float dx, float dy);
#endif
