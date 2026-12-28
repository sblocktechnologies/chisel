/* raster.c: draws a quad list in software, with the same rules as metal.m:
 *  - a pixel belongs to a quad when its center is inside it (no edge blending)
 *  - the atlas is sampled bilinearly, clamped to the quad's source rect, so an
 *    unscaled glyph on whole pixels copies texels exactly
 *  - blending happens on sRGB-encoded values, as most terminals do */
#include "kernel.h"
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <math.h>
#include <stdlib.h>

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static void sample(const ChiselQuad *q, float px, float py, float out[4]) {
    const int S = CHISEL_ATLAS_SIZE;
    float u = clampf(q->u + (px - q->x) / q->w * q->uw, q->u + 0.5f, fmaxf(q->u + q->uw - 0.5f, q->u + 0.5f)) - 0.5f;
    float v = clampf(q->v + (py - q->y) / q->h * q->vh, q->v + 0.5f, fmaxf(q->v + q->vh - 0.5f, q->v + 0.5f)) - 0.5f;
    u = clampf(u, 0, S - 1);
    v = clampf(v, 0, S - 1);
    int x0 = (int)u, y0 = (int)v;
    float fx = u - x0, fy = v - y0;
    int x1 = x0 + 1 < S ? x0 + 1 : x0, y1 = y0 + 1 < S ? y0 + 1 : y0;
    const uint8_t *a = K.atlas + ((size_t)y0 * S + x0) * 4, *b = K.atlas + ((size_t)y0 * S + x1) * 4;
    const uint8_t *c = K.atlas + ((size_t)y1 * S + x0) * 4, *d = K.atlas + ((size_t)y1 * S + x1) * 4;
    for (int i = 0; i < 4; i++)
        out[i] = (a[i] * (1 - fx) + b[i] * fx) * (1 - fy) + (c[i] * (1 - fx) + d[i] * fx) * fy;
}

uint8_t *raster_frame(void) {
    int W = K.width, H = K.height;
    uint8_t *img = malloc((size_t)W * H * 4 + 1);
    for (size_t i = 0; i < (size_t)W * H; i++) {
        img[i * 4] = (uint8_t)(K.clear >> 24);
        img[i * 4 + 1] = (uint8_t)(K.clear >> 16);
        img[i * 4 + 2] = (uint8_t)(K.clear >> 8);
        img[i * 4 + 3] = 255; /* the window is opaque */
    }
    for (int n = 0; n < K.nquads; n++) {
        const ChiselQuad *q = &K.quads[n];
        if (!(q->w > 0) || !(q->h > 0) || !isfinite(q->x + q->y + q->w + q->h)) continue;
        /* First and last pixel whose center is inside. */
        int x0 = (int)clampf(ceilf(q->x - 0.5f), 0, W), x1 = (int)clampf(ceilf(q->x + q->w - 0.5f), 0, W);
        int y0 = (int)clampf(ceilf(q->y - 0.5f), 0, H), y1 = (int)clampf(ceilf(q->y + q->h - 0.5f), 0, H);
        float rgb[3] = {(float)(q->color >> 24), (float)(q->color >> 16 & 255), (float)(q->color >> 8 & 255)};
        float alpha = (float)(q->color & 255) / 255;
        for (int y = y0; y < y1; y++) {
            uint8_t *p = img + ((size_t)y * W + x0) * 4;
            for (int x = x0; x < x1; x++, p += 4) {
                float t[4], a = alpha;
                const float *src = rgb;
                if (q->kind != CHISEL_QUAD_SOLID) {
                    sample(q, (float)x + 0.5f, (float)y + 0.5f, t);
                    a *= t[3] / 255;
                    if (q->kind == CHISEL_QUAD_IMAGE) src = t;
                }
                for (int i = 0; i < 3; i++) p[i] = (uint8_t)(src[i] * a + p[i] * (1 - a) + 0.5f);
            }
        }
    }
    return img;
}

bool png_write(const char *path, const uint8_t *rgba, int w, int h) {
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGDataProviderRef dp = CGDataProviderCreateWithData(NULL, rgba, (size_t)w * h * 4, NULL);
    CGImageRef img = CGImageCreate((size_t)w, (size_t)h, 8, 32, (size_t)w * 4, cs,
                                   kCGImageAlphaNoneSkipLast | kCGBitmapByteOrderDefault, dp, NULL, false,
                                   kCGRenderingIntentDefault);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    CGImageDestinationRef dst = url ? CGImageDestinationCreateWithURL(url, CFSTR("public.png"), 1, NULL) : NULL;
    bool ok = false;
    if (dst && img) {
        CGImageDestinationAddImage(dst, img, NULL);
        ok = CGImageDestinationFinalize(dst);
    }
    if (dst) CFRelease(dst);
    if (url) CFRelease(url);
    CGImageRelease(img);
    CGDataProviderRelease(dp);
    CGColorSpaceRelease(cs);
    return ok;
}
