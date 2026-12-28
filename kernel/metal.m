/* metal.m: the GPU renderer. One pipeline, one atlas texture, one instanced
 * draw call per frame. raster.c follows the same rules on the CPU. */
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include "kernel.h"

static NSString *const shaders = @R"(
#include <metal_stdlib>
using namespace metal;
struct Quad { packed_float4 dst, src; uint color, kind; };
struct V {
    float4 pos [[position]];
    float2 uv;
    float4 bounds [[flat]];
    float4 color [[flat]];
    uint kind [[flat]];
};
vertex V vs(uint vid [[vertex_id]], uint iid [[instance_id]],
            const device Quad *quads [[buffer(0)]], constant float2 &size [[buffer(1)]]) {
    const device Quad &q = quads[iid];
    float4 dst = float4(q.dst), src = float4(q.src);
    float2 c = float2(vid & 1, vid >> 1);
    float2 p = (dst.xy + c * dst.zw) / size;
    V v;
    v.pos = float4(p.x * 2 - 1, 1 - p.y * 2, 0, 1);
    v.uv = src.xy + c * src.zw;
    v.bounds = float4(src.xy + 0.5, max(src.xy + src.zw - 0.5, src.xy + 0.5));
    v.color = float4(q.color >> 24, q.color >> 16 & 255, q.color >> 8 & 255, q.color & 255) / 255;
    v.kind = q.kind;
    return v;
}
fragment float4 fs(V v [[stage_in]], texture2d<float> atlas [[texture(0)]]) {
    constexpr sampler s(coord::pixel, filter::linear, address::clamp_to_edge);
    if (v.kind == 0) return v.color;
    float4 t = atlas.sample(s, clamp(v.uv, v.bounds.xy, v.bounds.zw));
    if (v.kind == 1) return float4(v.color.rgb, v.color.a * t.a);
    return float4(t.rgb, t.a * v.color.a);
}
)";

static CAMetalLayer *layer;
static id<MTLDevice> device;
static id<MTLCommandQueue> queue;
static id<MTLRenderPipelineState> pipeline;
static id<MTLTexture> atlas;
static id<MTLBuffer> buffers[3]; /* one per frame in flight */
static dispatch_semaphore_t in_flight;

bool metal_init(CAMetalLayer *l) {
    layer = l;
    device = MTLCreateSystemDefaultDevice();
    NSError *err = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:shaders options:nil error:&err];
    if (!lib) { klog("metal: %s", err.description.UTF8String); return false; }
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"vs"];
    d.fragmentFunction = [lib newFunctionWithName:@"fs"];
    MTLRenderPipelineColorAttachmentDescriptor *c = d.colorAttachments[0];
    c.pixelFormat = MTLPixelFormatBGRA8Unorm; /* not _sRGB: blend encoded values, like raster.c */
    c.blendingEnabled = YES;
    c.sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
    c.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    c.sourceAlphaBlendFactor = MTLBlendFactorOne;
    c.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    pipeline = [device newRenderPipelineStateWithDescriptor:d error:&err];
    if (!pipeline) { klog("metal: %s", err.description.UTF8String); return false; }
    MTLTextureDescriptor *t =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                           width:CHISEL_ATLAS_SIZE height:CHISEL_ATLAS_SIZE mipmapped:NO];
    t.storageMode = MTLStorageModePrivate;
    atlas = [device newTextureWithDescriptor:t];
    queue = [device newCommandQueue];
    in_flight = dispatch_semaphore_create(3);
    layer.device = device;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    layer.colorspace = srgb;
    CGColorSpaceRelease(srgb);
    layer.framebufferOnly = YES;
    layer.opaque = YES;
    return true;
}

/* Copy the changed part of the atlas inside the command buffer, so frames
 * already queued still see the old texture. */
static void upload_atlas(id<MTLCommandBuffer> cb) {
    int w = K.dirty_x1 - K.dirty_x0, h = K.dirty_y1 - K.dirty_y0;
    if (w <= 0 || h <= 0) return;
    size_t row = (size_t)w * 4;
    id<MTLBuffer> staging = [device newBufferWithLength:row * h options:MTLResourceStorageModeShared];
    for (int y = 0; y < h; y++)
        memcpy((uint8_t *)staging.contents + row * y,
               K.atlas + ((size_t)(K.dirty_y0 + y) * CHISEL_ATLAS_SIZE + K.dirty_x0) * 4, row);
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    [blit copyFromBuffer:staging sourceOffset:0 sourceBytesPerRow:row sourceBytesPerImage:row * h
              sourceSize:MTLSizeMake(w, h, 1) toTexture:atlas destinationSlice:0 destinationLevel:0
       destinationOrigin:MTLOriginMake(K.dirty_x0, K.dirty_y0, 0)];
    [blit endEncoding];
    K.dirty_x0 = K.dirty_y0 = CHISEL_ATLAS_SIZE;
    K.dirty_x1 = K.dirty_y1 = 0;
}

static id<MTLCommandBuffer> encode(id<MTLTexture> target) {
    static int turn;
    turn = (turn + 1) % 3;
    size_t bytes = (size_t)K.nquads * sizeof(ChiselQuad);
    if (!buffers[turn] || buffers[turn].length < bytes)
        buffers[turn] = [device newBufferWithLength:bytes * 2 + 65536 options:MTLResourceStorageModeShared];
    if (bytes) memcpy(buffers[turn].contents, K.quads, bytes);

    id<MTLCommandBuffer> cb = [queue commandBuffer];
    upload_atlas(cb);
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    double a = (K.clear & 255) / 255.0; /* below 1 the desktop shows through; the drawable is premultiplied */
    pass.colorAttachments[0].clearColor = MTLClearColorMake((K.clear >> 24) / 255.0 * a, (K.clear >> 16 & 255) / 255.0 * a,
                                                            (K.clear >> 8 & 255) / 255.0 * a, a);
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
    if (K.nquads) {
        float size[2] = {(float)target.width, (float)target.height};
        [enc setRenderPipelineState:pipeline];
        [enc setVertexBuffer:buffers[turn] offset:0 atIndex:0];
        [enc setVertexBytes:size length:sizeof size atIndex:1];
        [enc setFragmentTexture:atlas atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4 instanceCount:(NSUInteger)K.nquads];
    }
    [enc endEncoding];
    dispatch_semaphore_t done = in_flight;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> b) { (void)b; dispatch_semaphore_signal(done); }];
    return cb;
}

/* with_layout: present together with the window's own resize, so content does
 * not lag behind the frame. */
bool metal_draw(bool with_layout) {
    @autoreleasepool {
        layer.presentsWithTransaction = with_layout;
        static uint32_t backdrop = 0x000000FF;
        if (K.clear != backdrop) { /* a see-through clear color needs a see-through layer and window */
            backdrop = K.clear;
            layer.opaque = (backdrop & 255) == 255;
            app_backdrop(backdrop);
        }
        id<CAMetalDrawable> drawable = [layer nextDrawable];
        if (!drawable) return false;
        dispatch_semaphore_wait(in_flight, DISPATCH_TIME_FOREVER);
        id<MTLCommandBuffer> cb = encode(drawable.texture);
        if (with_layout) {
            [cb commit];
            [cb waitUntilScheduled];
            [drawable present];
        } else {
            [cb presentDrawable:drawable];
            [cb commit];
        }
        return true;
    }
}

/* Same frame through the same pipeline into a texture we can read back. */
bool gui_shot(const char *path) {
    @autoreleasepool {
        int w = K.width, h = K.height;
        MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                     width:w height:h mipmapped:NO];
        t.usage = MTLTextureUsageRenderTarget;
        t.storageMode = MTLStorageModeShared;
        id<MTLTexture> target = [device newTextureWithDescriptor:t];
        dispatch_semaphore_wait(in_flight, DISPATCH_TIME_FOREVER);
        id<MTLCommandBuffer> cb = encode(target);
        [cb commit];
        [cb waitUntilCompleted];
        uint8_t *px = malloc((size_t)w * h * 4);
        [target getBytes:px bytesPerRow:(NSUInteger)w * 4 fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
        for (size_t i = 0; i < (size_t)w * h; i++) {
            uint8_t b = px[i * 4];
            px[i * 4] = px[i * 4 + 2];
            px[i * 4 + 2] = b;
        }
        bool ok = png_write(path, px, w, h);
        free(px);
        return ok;
    }
}
