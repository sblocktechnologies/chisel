/* font.h: fonts and the glyph atlas.
 *
 * A Font is the configured family at one size: four styles, cell metrics.
 * Glyphs are drawn once with CoreText (or box.c), kept in the atlas and found
 * again by character, style and size. When the atlas is full it starts over
 * empty; whoever remembers atlas positions compares font_generation(). */
#ifndef FONT_H
#define FONT_H

#include "base.h"

typedef struct Font {
    float points;
    int cell_w, cell_h;  /* one character cell, in pixels */
    int baseline;        /* from the top of the cell */
    int underline;       /* top of the underline, from the top of the cell */
    int line;            /* thickness of underlines and box drawing */
    const void *face[4]; /* CTFontRef by style; NULL until first used */
} Font;

enum { FONT_REGULAR = 0, FONT_BOLD = 1, FONT_ITALIC = 2 }; /* styles; add them up */

typedef struct Glyph {
    int16_t x, y, w, h; /* where to draw it, relative to the cell's top left; w = 0: nothing */
    int16_t u, v;       /* where it is in the atlas */
    int color;          /* 1: emoji, drawn as an image */
} Glyph;

/* Forget everything: at start, and when the scale changes. */
void font_reset(void);

const Font *font_at(float points); /* never NULL; stays valid until font_reset */

/* A character `cells` columns wide. For a base character with combining marks
 * pass its UTF-8 text as `cluster`, otherwise NULL. Valid until the next call. */
const Glyph *font_glyph(const Font *f, uint32_t cp, const char *cluster, int style, int cells);

/* Changes when glyphs already handed out are no longer in the atlas. */
unsigned font_generation(void);
#endif
