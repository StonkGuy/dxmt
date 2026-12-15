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
fragment uint4 fs_srv_uint(V in [[stage_in]], texture2d_ms<ushort, access::read> srv [[texture(0)]]) {
  uint2 coord = uint2(in.pos.xy);
  return uint4(srv.read(coord, 0));
}
kernel void readback_2d_uint(texture2d<uint, access::read> t [[texture(0)]], device uint4 *out [[buffer(0)]],
                             uint2 gid [[thread_position_in_grid]]) {
  out[gid.y * 64 + gid.x] = t.read(gid);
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

    // 3. Clear-without-copy: promote with skip_copy=true (fresh promoted texture, no blit copy), clear to known
    //    color via LoadActionClear, and read back through an RGBA16Uint view.
    id<MTLTexture> promoted_clear = [device newTextureWithDescriptor:desc];
    id<MTLTexture> clear_uint_view = [promoted_clear newTextureViewWithPixelFormat:MTLPixelFormatRGBA16Uint];
    assert(clear_uint_view);
    id<MTLBuffer> clear_actual = [device newBufferWithLength:bytes options:MTLResourceStorageModeShared];

    id<MTLCommandBuffer> cb_clear = [queue commandBuffer];
    MTLRenderPassDescriptor *rp_clear = [MTLRenderPassDescriptor renderPassDescriptor];
    rp_clear.colorAttachments[0].texture = promoted_clear;
    rp_clear.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp_clear.colorAttachments[0].clearColor = MTLClearColorMake(0.25, 0.5, 0.75, 1.0);
    rp_clear.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> re_clear = [cb_clear renderCommandEncoderWithDescriptor:rp_clear];
    [re_clear endEncoding];

    id<MTLComputeCommandEncoder> ce_clear = [cb_clear computeCommandEncoder];
    [ce_clear setComputePipelineState:read_uint];
    [ce_clear setTexture:clear_uint_view atIndex:0];
    [ce_clear setBuffer:clear_actual offset:0 atIndex:0];
    [ce_clear dispatchThreads:MTLSizeMake(64, 64, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [ce_clear endEncoding];
    [cb_clear commit];
    [cb_clear waitUntilCompleted];
    assert(cb_clear.status == MTLCommandBufferStatusCompleted);

    // IEEE-754 float16 bits for (0.25, 0.5, 0.75, 1.0) = {0x3400, 0x3800, 0x3a00, 0x3c00}
    const uint16_t expected_clear[4] = {0x3400, 0x3800, 0x3a00, 0x3c00};
    const uint16_t *ca = (const uint16_t *)clear_actual.contents;
    for (size_t i = 0; i < 64 * 64 * 4; i++) {
      if (memcmp(ca + i * 4, expected_clear, sizeof(expected_clear)) != 0) {
        std::puts("pixel-format-view-metal: clear-without-copy sample differs");
        return 1;
      }
    }

    // 4. SRV-bind-first promote: render into a deferred texture, promote before binding an RGBA16Uint SRV in a
    //    fragment shader (no RTV bind between render and SRV bind), and verify sampled sample-0 bits match.
    MTLTextureDescriptor *srv_rt_desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Uint
                                                                                           width:64 height:64 mipmapped:NO];
    srv_rt_desc.storageMode = MTLStorageModePrivate;
    srv_rt_desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> srv_rt = [device newTextureWithDescriptor:srv_rt_desc];

    MTLRenderPipelineDescriptor *srv_pd = [MTLRenderPipelineDescriptor new];
    srv_pd.vertexFunction = [lib newFunctionWithName:@"vs"];
    srv_pd.fragmentFunction = [lib newFunctionWithName:@"fs_srv_uint"];
    srv_pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Uint;
    id<MTLRenderPipelineState> srv_pso = [device newRenderPipelineStateWithDescriptor:srv_pd error:&error];
    assert(srv_pso);
    id<MTLComputePipelineState> read_2d_uint =
        [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"readback_2d_uint"] error:&error];
    assert(read_2d_uint);

    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> deferred_srv = [device newTextureWithDescriptor:desc];
    desc.usage |= MTLTextureUsagePixelFormatView;
    id<MTLTexture> promoted_srv = [device newTextureWithDescriptor:desc];

    id<MTLCommandBuffer> cb_srv = [queue commandBuffer];
    MTLRenderPassDescriptor *rp_src = [MTLRenderPassDescriptor renderPassDescriptor];
    rp_src.colorAttachments[0].texture = deferred_srv;
    rp_src.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp_src.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> re_src = [cb_srv renderCommandEncoderWithDescriptor:rp_src];
    [re_src setRenderPipelineState:pso];
    [re_src drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [re_src endEncoding];

    id<MTLBlitCommandEncoder> blit_srv = [cb_srv blitCommandEncoder];
    [blit_srv copyFromTexture:deferred_srv toTexture:promoted_srv];
    [blit_srv endEncoding];

    id<MTLTexture> srv_uint_view = [promoted_srv newTextureViewWithPixelFormat:MTLPixelFormatRGBA16Uint];
    assert(srv_uint_view);

    MTLRenderPassDescriptor *rp_dst = [MTLRenderPassDescriptor renderPassDescriptor];
    rp_dst.colorAttachments[0].texture = srv_rt;
    rp_dst.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    rp_dst.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> re_dst = [cb_srv renderCommandEncoderWithDescriptor:rp_dst];
    [re_dst setRenderPipelineState:srv_pso];
    [re_dst setFragmentTexture:srv_uint_view atIndex:0];
    [re_dst drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [re_dst endEncoding];

    const size_t srv_bytes = 64 * 64 * sizeof(uint32_t) * 4;
    id<MTLBuffer> srv_actual = [device newBufferWithLength:srv_bytes options:MTLResourceStorageModeShared];
    id<MTLComputeCommandEncoder> ce_srv = [cb_srv computeCommandEncoder];
    [ce_srv setComputePipelineState:read_2d_uint];
    [ce_srv setTexture:srv_rt atIndex:0];
    [ce_srv setBuffer:srv_actual offset:0 atIndex:0];
    [ce_srv dispatchThreads:MTLSizeMake(64, 64, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [ce_srv endEncoding];
    [cb_srv commit];
    [cb_srv waitUntilCompleted];
    assert(cb_srv.status == MTLCommandBufferStatusCompleted);

    const uint32_t *sa = (const uint32_t *)srv_actual.contents;
    for (size_t px = 0; px < 64 * 64; px++) {
      const uint16_t *exp_s0 = e + px * 4 * 4;
      const uint32_t *got = sa + px * 4;
      assert(got[0] == exp_s0[0] && got[1] == exp_s0[1] && got[2] == exp_s0[2] && got[3] == exp_s0[3]);
    }
    std::puts("pixel-format-view-metal: ok");
  }
  return 0;
}
