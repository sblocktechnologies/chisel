/* base.h: what every file of the surface shares. */
#ifndef BASE_H
#define BASE_H

#include "config.h"
#include "chisel.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const ChiselHost *host; /* the kernel; set by surface.c before anything else runs */
extern float ui_scale;        /* pixels per point: 2 on Retina, 1 on older screens */

/* A rectangle. Everything on screen is measured in whole pixels, origin top left. */
typedef struct Area { float x, y, w, h; } Area;

static inline float px(float points) { return roundf(points * ui_scale); }
static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline int area_has(Area r, float x, float y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}
#endif
