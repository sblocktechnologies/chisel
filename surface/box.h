/* box.h: characters drawn by code instead of by the font, so that lines and
 * blocks join without gaps at any size: box drawing (U+2500..257F), blocks
 * (U+2580..259F) and the Powerline separators (U+E0B0..E0B3). */
#ifndef BOX_H
#define BOX_H

#include <stdint.h>

#define BOX_CURLY 0x110000u /* not a character: one cell of curly underline */

int box_has(uint32_t cp);
/* Fill a w x h cell (row by row, 0..255 coverage, zeroed by the caller).
 * `line` is the thickness of a light line, `underline` the row of BOX_CURLY. */
void box_draw(uint32_t cp, int w, int h, int line, int underline, uint8_t *alpha);
#endif
