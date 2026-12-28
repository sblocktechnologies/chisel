/* box.c: see box.h. Reading order: helpers, lines, curves, blocks, box_draw. */
#include "box.h"
#include "base.h"

typedef struct Cell { uint8_t *a; int w, h, line; } Cell;

static void fill(Cell *c, int x0, int y0, int x1, int y1, uint8_t v) {
    for (int y = clampi(y0, 0, c->h); y < clampi(y1, 0, c->h); y++)
        for (int x = clampi(x0, 0, c->w); x < clampi(x1, 0, c->w); x++) c->a[y * c->w + x] = v;
}

/* Paint one pixel of a stroke whose center line is `distance` pixels away. */
static void stroke(Cell *c, int x, int y, float distance, float thickness) {
    float v = clampf(thickness / 2 + 0.5f - fabsf(distance), 0, 1) * 255;
    uint8_t *p = &c->a[y * c->w + x];
    if (v > *p) *p = (uint8_t)v;
}

/* ---- straight lines ----------------------------------------------------- */
enum { NONE, LIGHT, HEAVY, DOUBLE };

/* The four arms of U+2500..257F, 2 bits each: up, right, down, left. Zero:
 * dashes, arcs and diagonals, drawn separately. */
static const uint8_t ARMS[128] = {
    0x11, 0x22, 0x44, 0x88, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x14, 0x24, 0x18, 0x28,
    0x05, 0x06, 0x09, 0x0a, 0x50, 0x60, 0x90, 0xa0, 0x41, 0x42, 0x81, 0x82, 0x54, 0x64, 0x94, 0x58,
    0x98, 0xa4, 0x68, 0xa8, 0x45, 0x46, 0x85, 0x49, 0x89, 0x86, 0x4a, 0x8a, 0x15, 0x16, 0x25, 0x26,
    0x19, 0x1a, 0x29, 0x2a, 0x51, 0x52, 0x61, 0x62, 0x91, 0x92, 0xa1, 0xa2, 0x55, 0x56, 0x65, 0x66,
    0x95, 0x59, 0x99, 0x96, 0xa5, 0x5a, 0x69, 0xa6, 0x6a, 0x9a, 0xa9, 0xaa, 0x00, 0x00, 0x00, 0x00,
    0x33, 0xcc, 0x34, 0x1c, 0x3c, 0x07, 0x0d, 0x0f, 0x70, 0xd0, 0xf0, 0x43, 0xc1, 0xc3, 0x74, 0xdc,
    0xfc, 0x47, 0xcd, 0xcf, 0x37, 0x1d, 0x3f, 0x73, 0xd1, 0xf3, 0x77, 0xdd, 0xff, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x40, 0x10, 0x04, 0x02, 0x80, 0x20, 0x08, 0x21, 0x48, 0x12, 0x84,
};

static int thickness(const Cell *c, int weight) {
    return weight == NONE ? 0 : weight == HEAVY ? c->line * 2 + (c->line & 1) : c->line; /* same parity: same center */
}

/* Direction 0 up, 1 right, 2 down, 3 left. The arm runs from `from` pixels past
 * the center (negative: before it) to the edge, `offset` pixels to the side.
 * `crossing` is the thickness of the line it meets at the center. */
static void arm(Cell *c, int dir, int from, int offset, int thick, int crossing) {
    int vertical = !(dir & 1);
    int side = (vertical ? c->w : c->h) / 2 + offset - thick / 2; /* first pixel across */
    int mid = (vertical ? c->h : c->w) / 2;
    int a = dir == 1 || dir == 2 ? mid + from : 0;
    int b = dir == 1 || dir == 2 ? c->w + c->h : mid - from + (crossing & 1);
    if (vertical) fill(c, side, a, side + thick, b, 255);
    else fill(c, a, side, b, side + thick, 255);
}

static void lines(Cell *c, uint8_t arms) {
    int weight[4], gap = c->line * 2; /* rails of a double line sit at -gap/2, +gap/2 */
    for (int d = 0; d < 4; d++) weight[d] = arms >> (6 - 2 * d) & 3;
    for (int d = 0; d < 4; d++) {
        if (!weight[d]) continue;
        /* The arms to the sides, with positive meaning down or right. */
        int minus = weight[d & 1 ? 0 : 3], plus = weight[d & 1 ? 2 : 1];
        int widest = thickness(c, minus) > thickness(c, plus) ? thickness(c, minus) : thickness(c, plus);
        int corner = widest / 2; /* reach back over the crossing line */
        if (weight[d] != DOUBLE) {
            int from = -corner;
            if (minus == DOUBLE && plus == DOUBLE && !weight[(d + 2) & 3]) from = gap / 2 - corner;
            else if (minus == DOUBLE || plus == DOUBLE) from = -gap / 2 - corner;
            arm(c, d, from, 0, thickness(c, weight[d]), widest);
        } else for (int s = -1; s <= 1; s += 2) {
            int near = s < 0 ? minus : plus, far = s < 0 ? plus : minus;
            int from = near == DOUBLE ? gap / 2 - corner : far == DOUBLE ? -gap / 2 - corner : -corner;
            arm(c, d, from, s * gap / 2, c->line, widest);
        }
    }
}

/* n dashes across the cell, centered in their share of it. */
static void dashes(Cell *c, int vertical, int n, int thick) {
    int length = vertical ? c->h : c->w, side = (vertical ? c->w : c->h) / 2 - thick / 2;
    int gap = length / n / 3 > 1 ? length / n / 3 : 1;
    for (int i = 0; i < n; i++) {
        int a = length * i / n + gap / 2, b = length * (i + 1) / n - (gap + 1) / 2;
        if (vertical) fill(c, side, a, side + thick, b, 255);
        else fill(c, a, side, b, side + thick, 255);
    }
}

/* ---- curves and slopes -------------------------------------------------- */
/* A rounded corner. sx, sy: which way (+1 right/down) the arms leave. */
static void arc(Cell *c, int sx, int sy) {
    float cx = (float)(c->w / 2 - c->line / 2) + c->line / 2.0f, cy = (float)(c->h / 2 - c->line / 2) + c->line / 2.0f;
    float r = fminf(c->w, c->h) / 2.0f;
    for (int y = 0; y < c->h; y++)
        for (int x = 0; x < c->w; x++) {
            float dx = ((float)x + 0.5f - cx) * (float)sx, dy = ((float)y + 0.5f - cy) * (float)sy;
            if (dx >= r) stroke(c, x, y, dy, (float)c->line);
            else if (dy >= r) stroke(c, x, y, dx, (float)c->line);
            else stroke(c, x, y, hypotf(r - dx, r - dy) - r, (float)c->line);
        }
}

/* The line through (x0,y0) and (x1,y1). */
static void slope(Cell *c, float x0, float y0, float x1, float y1) {
    float dx = x1 - x0, dy = y1 - y0, length = hypotf(dx, dy);
    for (int y = 0; y < c->h; y++)
        for (int x = 0; x < c->w; x++)
            stroke(c, x, y, (((float)x + 0.5f - x0) * dy - ((float)y + 0.5f - y0) * dx) / length, (float)c->line);
}

static void powerline(Cell *c, int left, int outline) {
    float w = (float)c->w, h = (float)c->h, base = left ? w : 0, tip = left ? 0 : w;
    if (outline) {
        Cell half = *c; /* the upper and the lower half are one line each */
        half.h = c->h / 2;
        slope(&half, base, 0, tip, h / 2);
        for (int y = half.h; y < c->h; y++) memcpy(c->a + y * c->w, c->a + (c->h - 1 - y) * c->w, (size_t)c->w);
        return;
    }
    for (int y = 0; y < c->h; y++) {
        float reach = w * (1 - fabsf((float)y + 0.5f - h / 2) / (h / 2));
        for (int x = 0; x < c->w; x++)
            c->a[y * c->w + (left ? c->w - 1 - x : x)] = (uint8_t)(clampf(reach - (float)x, 0, 1) * 255);
    }
}

static void curly(Cell *c, int row) {
    float height = clampf((float)(c->h - row - c->line) / 2, 1, (float)c->line * 1.5f), mid = (float)row + c->line / 2.0f;
    if (mid + height + c->line / 2.0f > (float)c->h) mid = (float)c->h - height - c->line / 2.0f;
    for (int y = row / 2; y < c->h; y++)
        for (int x = 0; x < c->w; x++)
            stroke(c, x, y, (float)y + 0.5f - mid - height * sinf(((float)x + 0.5f) / (float)c->w * 2 * (float)M_PI), (float)c->line);
}

/* ---- blocks ------------------------------------------------------------- */
static void block(Cell *c, uint32_t cp) {
    /* U+2596..259F: bit 0 upper left, 1 upper right, 2 lower left, 3 lower right */
    static const uint8_t QUADRANTS[] = {4, 8, 1, 13, 9, 7, 11, 2, 6, 14};
    int w = c->w, h = c->h, n = (int)(cp - 0x2580);
    if (n == 0) fill(c, 0, 0, w, h / 2, 255);
    else if (n <= 8) fill(c, 0, h - (h * n + 4) / 8, w, h, 255);
    else if (n < 16) fill(c, 0, 0, (w * (16 - n) + 4) / 8, h, 255);
    else if (n == 16) fill(c, w / 2, 0, w, h, 255);
    else if (n < 20) fill(c, 0, 0, w, h, (uint8_t)(64 * (n - 16)));
    else if (n == 20) fill(c, 0, 0, w, (h + 4) / 8, 255);
    else if (n == 21) fill(c, w - (w + 4) / 8, 0, w, h, 255);
    else for (int q = 0; q < 4; q++)
        if (QUADRANTS[n - 22] >> q & 1)
            fill(c, q & 1 ? w / 2 : 0, q & 2 ? h / 2 : 0, q & 1 ? w : w / 2, q & 2 ? h : h / 2, 255);
}

/* ---- entry points ------------------------------------------------------- */
int box_has(uint32_t cp) {
    return (cp >= 0x2500 && cp <= 0x259F) || (cp >= 0xE0B0 && cp <= 0xE0B3) || cp == BOX_CURLY;
}

void box_draw(uint32_t cp, int w, int h, int line, int underline, uint8_t *alpha) {
    Cell c = {alpha, w, h, line};
    int n = (int)(cp - 0x2500);
    if (cp == BOX_CURLY) curly(&c, underline);
    else if (cp >= 0xE0B0) powerline(&c, cp >= 0xE0B2, cp & 1);
    else if (cp >= 0x2580) block(&c, cp);
    else if (ARMS[n]) lines(&c, ARMS[n]);
    else if (n >= 0x6D && n <= 0x70) arc(&c, n == 0x6D || n == 0x70 ? 1 : -1, n <= 0x6E ? 1 : -1);
    else if (n >= 0x71 && n <= 0x73) {
        if (n != 0x72) slope(&c, (float)w, 0, 0, (float)h);
        if (n != 0x71) slope(&c, 0, 0, (float)w, (float)h);
    } else { /* U+2504..250B: 3 and 4 dashes; U+254C..254F: 2 */
        int count = n >= 0x4C ? 2 : n < 8 ? 3 : 4;
        dashes(&c, n >= 0x4C ? n >= 0x4E : n >> 1 & 1, count, thickness(&c, n & 1 ? HEAVY : LIGHT));
    }
}
