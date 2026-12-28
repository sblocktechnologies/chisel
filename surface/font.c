/* font.c: see font.h. Reading order: fonts, atlas, drawing a glyph, the cache. */
#include "font.h"
#include "box.h"

#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>

/* ---- fonts -------------------------------------------------------------- */
static Font fonts[(int)FONT_SIZE_MAX * 2 + 1]; /* one per half point */

static CTFontRef open_family(CGFloat size) {
    static const char *const FAMILIES[] = {FONT_FAMILIES};
    for (size_t i = 0; i < sizeof FAMILIES / sizeof *FAMILIES; i++) {
        CFStringRef name = CFStringCreateWithCString(NULL, FAMILIES[i], kCFStringEncodingUTF8);
        CTFontRef font = CTFontCreateWithName(name, size, NULL);
        CFStringRef family = CTFontCopyFamilyName(font), full = CTFontCopyPostScriptName(font);
        /* CoreText answers an unknown name with another font. */
        int found = !CFStringCompare(name, family, kCFCompareCaseInsensitive) || !CFStringCompare(name, full, kCFCompareCaseInsensitive);
        CFRelease(name);
        CFRelease(family);
        CFRelease(full);
        if (found) return font;
        CFRelease(font);
    }
    return CTFontCreateWithName(CFSTR("Menlo"), size, NULL);
}

const Font *font_at(float points) {
    int slot = (int)lroundf(clampf(points, FONT_SIZE_MIN, FONT_SIZE_MAX) * 2);
    Font *f = &fonts[slot];
    if (f->face[0]) return f;
    f->points = (float)slot / 2;
    CTFontRef face = open_family(f->points * ui_scale);
    f->face[0] = face;
    UniChar m = 'M';
    CGGlyph glyph;
    CTFontGetGlyphsForCharacters(face, &m, &glyph, 1);
    double advance = CTFontGetAdvancesForGlyphs(face, kCTFontOrientationHorizontal, &glyph, NULL, 1);
    double ascent = CTFontGetAscent(face), natural = ascent + CTFontGetDescent(face) + CTFontGetLeading(face);
    f->cell_w = (int)fmax(1, round(advance));
    f->cell_h = (int)fmax(1, round(natural * LINE_HEIGHT));
    f->baseline = (int)round((f->cell_h - natural) / 2 + ascent);
    f->line = (int)fmax(1, round(CTFontGetSize(face) / 13)); /* about as heavy as the letters */
    f->underline = clampi((int)round(f->baseline - CTFontGetUnderlinePosition(face)), f->baseline + 1, f->cell_h - f->line);
    return f;
}

static CTFontRef face_for(const Font *f, int style) {
    const void **face = &fonts[(int)lroundf(f->points * 2)].face[style];
    if (!*face) {
        CTFontSymbolicTraits traits = (style & FONT_BOLD ? kCTFontBoldTrait : 0) | (style & FONT_ITALIC ? kCTFontItalicTrait : 0);
        *face = CTFontCreateCopyWithSymbolicTraits(f->face[0], 0, NULL, traits, traits);
        if (!*face) *face = CFRetain(f->face[0]); /* the family lacks this style */
    }
    return *face;
}

/* ---- the atlas: glyphs side by side in rows ------------------------------- */
static int shelf_x, shelf_y, shelf_h;

/* Room for w x h pixels, or 0 when the atlas is full. */
static int atlas_place(int w, int h, int16_t *u, int16_t *v) {
    if (shelf_x + w > CHISEL_ATLAS_SIZE) { shelf_y += shelf_h; shelf_x = shelf_h = 0; }
    if (shelf_y + h > CHISEL_ATLAS_SIZE || w > CHISEL_ATLAS_SIZE) return 0;
    *u = (int16_t)shelf_x;
    *v = (int16_t)shelf_y;
    shelf_x += w + 1;
    if (h + 1 > shelf_h) shelf_h = h + 1;
    return 1;
}

/* ---- drawing a glyph ------------------------------------------------------ */
typedef struct Image { uint8_t *rgba; int w, h; } Image; /* straight alpha */

static void image_from_box(const Font *f, uint32_t cp, Glyph *g, Image *out) {
    size_t n = (size_t)f->cell_w * (size_t)f->cell_h;
    uint8_t *alpha = calloc(n, 1);
    box_draw(cp, f->cell_w, f->cell_h, f->line, f->underline, alpha);
    *out = (Image){malloc(n * 4), f->cell_w, f->cell_h};
    memset(out->rgba, 255, n * 4);
    for (size_t i = 0; i < n; i++) out->rgba[i * 4 + 3] = alpha[i];
    free(alpha);
    g->x = g->y = 0;
}

/* One line of text laid out by CoreText, which also finds a fallback font for
 * characters ours lacks. */
static CTLineRef make_line(CTFontRef face, const char *utf8, int text_style, int *is_color) {
    char buf[80];
    snprintf(buf, sizeof buf, "%s%s", utf8, text_style ? "\xEF\xB8\x8E" : ""); /* U+FE0E: not as emoji */
    CFStringRef text = CFStringCreateWithCString(NULL, buf, kCFStringEncodingUTF8);
    if (!text) return NULL;
    const void *keys[] = {kCTFontAttributeName, kCTForegroundColorFromContextAttributeName};
    const void *values[] = {face, kCFBooleanTrue};
    CFDictionaryRef attributes = CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef string = CFAttributedStringCreate(NULL, text, attributes);
    CTLineRef line = CTLineCreateWithAttributedString(string);
    CFRelease(string);
    CFRelease(attributes);
    CFRelease(text);
    *is_color = 0;
    CFArrayRef runs = CTLineGetGlyphRuns(line);
    for (CFIndex i = 0; i < CFArrayGetCount(runs); i++) {
        CTFontRef used = CFDictionaryGetValue(CTRunGetAttributes(CFArrayGetValueAtIndex(runs, i)), kCTFontAttributeName);
        if (used && CTFontGetSymbolicTraits(used) & kCTFontTraitColorGlyphs) *is_color = 1;
    }
    return line;
}

static void image_from_text(const Font *f, const char *utf8, int one_symbol, int style, int cells, Glyph *g, Image *out) {
    CTFontRef face = face_for(f, style);
    CTLineRef line = make_line(face, utf8, 0, &g->color);
    if (line && g->color && cells == 1 && one_symbol) { /* a narrow symbol: prefer the text form */
        CFRelease(line);
        line = make_line(face, utf8, 1, &g->color);
    }
    if (!line) return;
    /* Draw into a canvas with a cell of room on both sides and half a cell
     * above and below, then cut out the part with ink. */
    int box = cells * f->cell_w, left = f->cell_w, top = f->cell_h / 2;
    int w = box + 2 * left, h = f->cell_h + 2 * top;
    uint8_t *canvas = calloc((size_t)w * (size_t)h, 4);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(canvas, (size_t)w, (size_t)h, 8, (size_t)w * 4, space, kCGImageAlphaPremultipliedLast);
    CGContextSetShouldSmoothFonts(ctx, FONT_THICKEN);
    CGContextSetRGBFillColor(ctx, 1, 1, 1, 1);
    double width = CTLineGetTypographicBounds(line, NULL, NULL, NULL);
    double fit = width > box * 1.08 ? box / width : 1; /* shrink what is too wide for its cells */
    CGContextTranslateCTM(ctx, left + round((box - width * fit) / 2), h - top - f->baseline);
    CGContextScaleCTM(ctx, fit, fit);
    CGContextSetTextPosition(ctx, 0, 0);
    CTLineDraw(line, ctx);
    CGContextRelease(ctx);
    CGColorSpaceRelease(space);
    CFRelease(line);

    int x0 = w, y0 = h, x1 = 0, y1 = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (canvas[(y * w + x) * 4 + 3]) {
                if (x < x0) x0 = x;
                if (x >= x1) x1 = x + 1;
                if (y < y0) y0 = y;
                y1 = y + 1;
            }
    if (x1 > x0) {
        *out = (Image){malloc((size_t)(x1 - x0) * (size_t)(y1 - y0) * 4), x1 - x0, y1 - y0};
        uint8_t *to = out->rgba;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++, to += 4) {
                const uint8_t *from = &canvas[(y * w + x) * 4];
                for (int i = 0; i < 3; i++) to[i] = g->color && from[3] ? (uint8_t)clampi(from[i] * 255 / from[3], 0, 255) : 255;
                to[3] = from[3];
            }
        g->x = (int16_t)(x0 - left);
        g->y = (int16_t)(y0 - top);
    }
    free(canvas);
}

static void put_utf8(uint32_t cp, char out[5]) {
    int n = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    static const uint8_t LEAD[] = {0, 0, 0xC0, 0xE0, 0xF0};
    for (int i = n - 1; i > 0; i--, cp >>= 6) out[i] = (char)(0x80 | (cp & 0x3F));
    out[0] = (char)(LEAD[n] | cp);
    out[n] = 0;
}

/* ---- the cache ------------------------------------------------------------ */
#define SLOTS 16384 /* power of two */
static struct { uint64_t key; Glyph glyph; } slots[SLOTS]; /* open addressing; key 0 is free */
static int used;
static unsigned generation = 1;

static void atlas_reset(void) {
    memset(slots, 0, sizeof slots);
    used = shelf_x = shelf_y = shelf_h = 0;
    generation++;
}

void font_reset(void) {
    for (size_t i = 0; i < sizeof fonts / sizeof *fonts; i++)
        for (int s = 0; s < 4; s++)
            if (fonts[i].face[s]) CFRelease(fonts[i].face[s]);
    memset(fonts, 0, sizeof fonts);
    atlas_reset();
}

unsigned font_generation(void) { return generation; }

const Glyph *font_glyph(const Font *f, uint32_t cp, const char *cluster, int style, int cells) {
    uint64_t key = cp;
    if (cluster) { /* FNV-1a of the text, 32 bits of it */
        uint64_t h = 14695981039346656037ull;
        for (const char *p = cluster; *p; p++) h = (h ^ (uint8_t)*p) * 1099511628211ull;
        key = (h >> 32 ^ h) & 0xFFFFFFFF;
    }
    if (box_has(cp)) style = 0;
    key |= (uint64_t)(cluster != NULL) << 32 | (uint64_t)style << 33 | (uint64_t)cells << 35 |
           (uint64_t)lroundf(f->points * 2) << 40;
    size_t at = (key * 0x9E3779B97F4A7C15ull) >> 50;
    for (; slots[at].key; at = (at + 1) & (SLOTS - 1))
        if (slots[at].key == key) return &slots[at].glyph;

    Glyph g = {0};
    Image image = {0};
    char text[5];
    if (!cluster) put_utf8(cp, text);
    if (!cluster && box_has(cp)) image_from_box(f, cp, &g, &image);
    else image_from_text(f, cluster ? cluster : text, !cluster, style, cells, &g, &image);
    if (used > SLOTS * 3 / 4 || !atlas_place(image.w, image.h, &g.u, &g.v)) {
        atlas_reset();
        at = (key * 0x9E3779B97F4A7C15ull) >> 50;
        if (!atlas_place(image.w, image.h, &g.u, &g.v)) image.w = 0; /* larger than the atlas */
    }
    if (image.w) {
        g.w = (int16_t)image.w;
        g.h = (int16_t)image.h;
        host->atlas_upload(g.u, g.v, g.w, g.h, image.rgba);
    }
    free(image.rgba);
    used++;
    slots[at].key = key;
    slots[at].glyph = g;
    return &slots[at].glyph;
}
