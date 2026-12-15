// Real-Metal check of what deferred pixel-format-view textures rely on (run with MTL_DEBUG_LAYER=1):
//  1. a 4x MSAA RGBA16Float render target without MTLTextureUsagePixelFormatView accepts same-format and sRGB views;
//  2. promotion (whole-texture blit copy into a texture that has the usage) keeps every sample bit-exact, read back
//     through an RGBA16Uint view of the promoted texture.
#import <Metal/Metal.h>
#include <cassert>
#include <cstdio>
#include <cstring>

static const char *kSource = R"(
#include <metal_stdlib>
using namespace metal;
struct V { float4 pos [[position]]; };
vertex V vs(uint id [[vertex_id]]) {
  float2 p = float2((id << 1) & 2, id & 2);
  V o; o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0); return o;
}
fragment float4 fs(V in [[stage_in]]) {
  float2 q = floor(in.pos.xy);
  return float4(q.x / 64.0, q.y / 64.0, fract(sin(q.x * 12.9898 + q.y * 78.233) * 43758.5453), 0.5);
}
kernel void readback(texture2d_ms<ushort, access::read> t [[texture(0)]], device ushort4 *out [[buffer(0)]],
                     uint2 gid [[thread_position_in_grid]]) {
  for (uint s = 0; s < 4; s++) out[(gid.y * 64 + gid.x) * 4 + s] = t.read(gid, s);
}
kernel void readback_half(texture2d_ms<half, access::read> t [[texture(0)]], device ushort4 *out [[buffer(0)]],
                          uint2 gid [[thread_position_in_grid]]) {
  for (uint s = 0; s < 4; s++) out[(gid.y * 64 + gid.x) * 4 + s] = as_type<ushort4>(t.read(gid, s));
}
)";

int main() {
  @autoreleasepool {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) {
      std::puts("pixel-format-view-metal: no Metal device, skipped");
      return 77;
    }
    NSError *error = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:@(kSource) options:nil error:&error];
    assert(lib);
    id<MTLCommandQueue> queue = [device newCommandQueue];

    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                    width:64 height:64 mipmapped:NO];
    desc.textureType = MTLTextureType2DMultisample;
    desc.sampleCount = 4;
    desc.storageMode = MTLStorageModePrivate;
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> deferred = [device newTextureWithDescriptor:desc];
    desc.usage |= MTLTextureUsagePixelFormatView;
    id<MTLTexture> promoted = [device newTextureWithDescriptor:desc];

    // 1. legal views without the usage (the debug layer asserts otherwise)
    assert([deferred newTextureViewWithPixelFormat:MTLPixelFormatRGBA16Float]);
    MTLTextureDescriptor *srgb_desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                         width:64 height:64 mipmapped:NO];
    srgb_desc.textureType = MTLTextureType2DMultisample;
    srgb_desc.sampleCount = 4;
    srgb_desc.storageMode = MTLStorageModePrivate;
    srgb_desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    assert([[device newTextureWithDescriptor:srgb_desc] newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm_sRGB]);

    // render into the deferred texture
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [lib newFunctionWithName:@"vs"];
    pd.fragmentFunction = [lib newFunctionWithName:@"fs"];
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
    pd.rasterSampleCount = 4;
    id<MTLRenderPipelineState> pso = [device newRenderPipelineStateWithDescriptor:pd error:&error];
    assert(pso);
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = deferred;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
    [re setRenderPipelineState:pso];
    [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [re endEncoding];

    // 2. promotion copy, as ArgumentEncodingContext::promotePixelFormatView encodes it
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    [blit copyFromTexture:deferred toTexture:promoted];
    [blit endEncoding];

    const size_t bytes = 64 * 64 * 4 * sizeof(uint16_t) * 4;
    id<MTLBuffer> expected = [device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    id<MTLBuffer> actual = [device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    id<MTLComputePipelineState> read_half =
        [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"readback_half"] error:&error];
    id<MTLComputePipelineState> read_uint =
        [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"readback"] error:&error];
    id<MTLTexture> uint_view = [promoted newTextureViewWithPixelFormat:MTLPixelFormatRGBA16Uint];
    assert(uint_view);
    id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
    [ce setComputePipelineState:read_half];
    [ce setTexture:deferred atIndex:0];
    [ce setBuffer:expected offset:0 atIndex:0];
    [ce dispatchThreads:MTLSizeMake(64, 64, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [ce setComputePipelineState:read_uint];
    [ce setTexture:uint_view atIndex:0];
    [ce setBuffer:actual offset:0 atIndex:0];
    [ce dispatchThreads:MTLSizeMake(64, 64, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [ce endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    assert(cb.status == MTLCommandBufferStatusCompleted);

    const uint16_t *e = (const uint16_t *)expected.contents;
    bool nonzero = false;
    for (size_t i = 0; i < bytes / 2; i++)
      nonzero |= e[i] != 0;
    assert(nonzero);
    if (memcmp(expected.contents, actual.contents, bytes) != 0) {
      std::puts("pixel-format-view-metal: promoted copy differs");
      return 1;
    }
    std::puts("pixel-format-view-metal: ok");
  }
  return 0;
}
