// Real-Metal validation (MTL_DEBUG_LAYER=1) of batched WMT*CommandEndEncoding
// in Blit, Compute, and Render command encoders, plus legacy endEncoding() compatibility.
#import <Metal/Metal.h>
#include "winemetal.h"
#include "../../src/dxmt/dxmt_command_batch.hpp"
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

namespace {

struct BumpArena {
  alignas(16) uint8_t buf[8192]{};
  size_t off = 0;

  void *
  operator()(size_t sz, size_t align) {
    off = (off + align - 1) & ~(align - 1);
    assert(off + sz <= sizeof(buf));
    void *p = buf + off;
    off += sz;
    return p;
  }
};

void
dispatch_blit_commands(id<MTLBlitCommandEncoder> encoder, const struct wmtcmd_base *next) {
  while (next) {
    switch ((enum WMTBlitCommandType)next->type) {
    default:
      assert(!next->type && "unhandled blit command type");
      break;
    case WMTBlitCommandCopyFromBufferToBuffer: {
      const auto *body = reinterpret_cast<const struct wmtcmd_blit_copy_from_buffer_to_buffer *>(next);
      [encoder copyFromBuffer:(__bridge id<MTLBuffer>)(void *)body->src
                 sourceOffset:body->src_offset
                     toBuffer:(__bridge id<MTLBuffer>)(void *)body->dst
            destinationOffset:body->dst_offset
                         size:body->copy_length];
      break;
    }
    case WMTBlitCommandFillBuffer: {
      const auto *body = reinterpret_cast<const struct wmtcmd_blit_fillbuffer *>(next);
      [encoder fillBuffer:(__bridge id<MTLBuffer>)(void *)body->buffer
                    range:NSMakeRange(body->offset, body->length)
                    value:body->value];
      break;
    }
    case WMTBlitCommandEndEncoding: {
      [encoder endEncoding];
      break;
    }
    }
    next = static_cast<const struct wmtcmd_base *>(next->next.ptr);
  }
}

void
dispatch_compute_commands(id<MTLComputeCommandEncoder> encoder, const struct wmtcmd_base *next) {
  MTLSize threadgroup_size = {0, 0, 0};
  while (next) {
    switch ((enum WMTComputeCommandType)next->type) {
    default:
      assert(!next->type && "unhandled compute command type");
      break;
    case WMTComputeCommandSetPSO: {
      const auto *body = reinterpret_cast<const struct wmtcmd_compute_setpso *>(next);
      [encoder setComputePipelineState:(__bridge id<MTLComputePipelineState>)(void *)body->pso];
      threadgroup_size = MTLSizeMake(
          body->threadgroup_size.width, body->threadgroup_size.height, body->threadgroup_size.depth
      );
      break;
    }
    case WMTComputeCommandSetBuffer: {
      const auto *body = reinterpret_cast<const struct wmtcmd_compute_setbuffer *>(next);
      [encoder setBuffer:(__bridge id<MTLBuffer>)(void *)body->buffer offset:body->offset atIndex:body->index];
      break;
    }
    case WMTComputeCommandDispatchThreads: {
      const auto *body = reinterpret_cast<const struct wmtcmd_compute_dispatch *>(next);
      [encoder dispatchThreads:MTLSizeMake(body->size.width, body->size.height, body->size.depth)
          threadsPerThreadgroup:threadgroup_size];
      break;
    }
    case WMTComputeCommandEndEncoding: {
      [encoder endEncoding];
      break;
    }
    }
    next = static_cast<const struct wmtcmd_base *>(next->next.ptr);
  }
}

void
dispatch_render_commands(id<MTLRenderCommandEncoder> encoder, const struct wmtcmd_base *next) {
  while (next) {
    switch ((enum WMTRenderCommandType)next->type) {
    default:
      assert(!next->type && "unhandled render command type");
      break;
    case WMTRenderCommandSetPSO: {
      const auto *body = reinterpret_cast<const struct wmtcmd_render_setpso *>(next);
      [encoder setRenderPipelineState:(__bridge id<MTLRenderPipelineState>)(void *)body->pso];
      break;
    }
    case WMTRenderCommandSetViewport: {
      const auto *body = reinterpret_cast<const struct wmtcmd_render_setviewport *>(next);
      MTLViewport vp = {
          body->viewport.originX, body->viewport.originY, body->viewport.width,
          body->viewport.height,  body->viewport.znear,   body->viewport.zfar,
      };
      [encoder setViewport:vp];
      break;
    }
    case WMTRenderCommandDraw: {
      const auto *body = reinterpret_cast<const struct wmtcmd_render_draw *>(next);
      [encoder drawPrimitives:(MTLPrimitiveType)body->primitive_type
                  vertexStart:body->vertex_start
                  vertexCount:body->vertex_count
                instanceCount:body->instance_count
                 baseInstance:body->base_instance];
      break;
    }
    case WMTRenderCommandEndEncoding: {
      [encoder endEncoding];
      break;
    }
    }
    next = static_cast<const struct wmtcmd_base *>(next->next.ptr);
  }
}

static const char *kShaderSource = R"(
#include <metal_stdlib>
using namespace metal;
kernel void add_one(device const uint *in_buf [[buffer(0)]],
                    device uint *out_buf [[buffer(1)]],
                    uint gid [[thread_position_in_grid]]) {
  out_buf[gid] = in_buf[gid] + 1u;
}
struct VOut { float4 pos [[position]]; };
vertex VOut vs_tri(uint id [[vertex_id]]) {
  float2 p = float2((id << 1) & 2, id & 2);
  VOut o;
  o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
  return o;
}
fragment float4 fs_solid() {
  return float4(0.0f, 1.0f, 0.0f, 1.0f);
}
)";

} // namespace

int
main(int argc, char **argv) {
  static_assert(sizeof(wmtcmd_base) == 16);
  static_assert(sizeof(wmtcmd_blit_nop) == 16);
  static_assert(sizeof(wmtcmd_compute_nop) == 16);
  static_assert(sizeof(wmtcmd_render_nop) == 16);

  if (argc >= 2) {
    std::ifstream in(argv[1]);
    assert(in.good());
    std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    assert(src.find("case WMTBlitCommandEndEncoding:") != std::string::npos);
    assert(src.find("case WMTComputeCommandEndEncoding:") != std::string::npos);
    assert(src.find("case WMTRenderCommandEndEncoding:") != std::string::npos);
    assert(src.find("_MTLCommandEncoder_endEncoding") != std::string::npos);
  }

  @autoreleasepool {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) {
      std::puts("encoder-end-encoding-metal: no Metal device, skipped");
      return 77;
    }
    NSError *error = nil;
    id<MTLLibrary> lib = [device newLibraryWithSource:@(kShaderSource) options:nil error:&error];
    if (!lib || error) {
      std::fprintf(stderr, "newLibraryWithSource failed: %s\n",
                   error ? error.localizedDescription.UTF8String : "unknown");
    }
    assert(lib && !error);

    id<MTLComputePipelineState> compute_pso =
        [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"add_one"] error:&error];
    assert(compute_pso && !error);

    MTLRenderPipelineDescriptor *rp_desc = [MTLRenderPipelineDescriptor new];
    rp_desc.vertexFunction = [lib newFunctionWithName:@"vs_tri"];
    rp_desc.fragmentFunction = [lib newFunctionWithName:@"fs_solid"];
    rp_desc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    id<MTLRenderPipelineState> render_pso = [device newRenderPipelineStateWithDescriptor:rp_desc error:&error];
    assert(render_pso && !error);

    constexpr uint32_t kCount = 64;
    constexpr uint32_t kBytes = kCount * sizeof(uint32_t);
    id<MTLBuffer> src_buf = [device newBufferWithLength:kBytes options:MTLResourceStorageModeShared];
    id<MTLBuffer> mid_buf = [device newBufferWithLength:kBytes options:MTLResourceStorageModeShared];
    id<MTLBuffer> out_buf = [device newBufferWithLength:kBytes options:MTLResourceStorageModeShared];
    id<MTLBuffer> legacy_buf = [device newBufferWithLength:kBytes options:MTLResourceStorageModeShared];

    auto *src_words = static_cast<uint32_t *>(src_buf.contents);
    for (uint32_t i = 0; i < kCount; ++i)
      src_words[i] = 100u + i;
    std::memset(mid_buf.contents, 0, kBytes);
    std::memset(out_buf.contents, 0, kBytes);
    std::memset(legacy_buf.contents, 0, kBytes);

    MTLTextureDescriptor *rt_desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                       width:8
                                                                                      height:8
                                                                                   mipmapped:NO];
    rt_desc.storageMode = MTLStorageModeShared;
    rt_desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> rt_tex = [device newTextureWithDescriptor:rt_desc];
    assert(rt_tex);

    id<MTLCommandQueue> queue = [device newCommandQueue];
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    BumpArena arena;

    // 1. Blit copy ended solely via WMTBlitCommandEndEncoding in the batch.
    {
      id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
      dxmt::CommandListBatch<wmtcmd_blit_nop, BumpArena> batch(arena);
      auto &cp = batch.append<wmtcmd_blit_copy_from_buffer_to_buffer>();
      cp.type = WMTBlitCommandCopyFromBufferToBuffer;
      cp.src = reinterpret_cast<obj_handle_t>((__bridge void *)src_buf);
      cp.src_offset = 0;
      cp.dst = reinterpret_cast<obj_handle_t>((__bridge void *)mid_buf);
      cp.dst_offset = 0;
      cp.copy_length = kBytes;
      auto &end = batch.append<wmtcmd_blit_nop>();
      end.type = WMTBlitCommandEndEncoding;
      dispatch_blit_commands(blit, reinterpret_cast<const struct wmtcmd_base *>(batch.head()));
    }

    // 2. Empty Blit encoder with only WMTBlitCommandEndEncoding; if encoder #1 was not ended,
    //    creating encoder #2 triggers an immediate MTL_DEBUG_LAYER=1 assertion failure.
    {
      id<MTLBlitCommandEncoder> empty_blit = [cb blitCommandEncoder];
      dxmt::CommandListBatch<wmtcmd_blit_nop, BumpArena> batch(arena);
      auto &end = batch.append<wmtcmd_blit_nop>();
      end.type = WMTBlitCommandEndEncoding;
      dispatch_blit_commands(empty_blit, reinterpret_cast<const struct wmtcmd_base *>(batch.head()));
    }

    // 3. Compute encoder ended via WMTComputeCommandEndEncoding.
    {
      id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
      dxmt::CommandListBatch<wmtcmd_compute_nop, BumpArena> batch(arena);
      auto &pso = batch.append<wmtcmd_compute_setpso>();
      pso.type = WMTComputeCommandSetPSO;
      pso.pso = reinterpret_cast<obj_handle_t>((__bridge void *)compute_pso);
      pso.threadgroup_size = {16, 1, 1};
      auto &b0 = batch.append<wmtcmd_compute_setbuffer>();
      b0.type = WMTComputeCommandSetBuffer;
      b0.buffer = reinterpret_cast<obj_handle_t>((__bridge void *)mid_buf);
      b0.offset = 0;
      b0.index = 0;
      auto &b1 = batch.append<wmtcmd_compute_setbuffer>();
      b1.type = WMTComputeCommandSetBuffer;
      b1.buffer = reinterpret_cast<obj_handle_t>((__bridge void *)out_buf);
      b1.offset = 0;
      b1.index = 1;
      auto &disp = batch.append<wmtcmd_compute_dispatch>();
      disp.type = WMTComputeCommandDispatchThreads;
      disp.size = {kCount, 1, 1};
      auto &end = batch.append<wmtcmd_compute_nop>();
      end.type = WMTComputeCommandEndEncoding;
      dispatch_compute_commands(ce, reinterpret_cast<const struct wmtcmd_base *>(batch.head()));
    }

    // 4. Render encoder ended via WMTRenderCommandEndEncoding.
    {
      MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
      rp.colorAttachments[0].texture = rt_tex;
      rp.colorAttachments[0].loadAction = MTLLoadActionClear;
      rp.colorAttachments[0].storeAction = MTLStoreActionStore;
      id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
      dxmt::CommandListBatch<wmtcmd_render_nop, BumpArena> batch(arena);
      auto &pso = batch.append<wmtcmd_render_setpso>();
      pso.type = WMTRenderCommandSetPSO;
      pso.pso = reinterpret_cast<obj_handle_t>((__bridge void *)render_pso);
      auto &vp = batch.append<wmtcmd_render_setviewport>();
      vp.type = WMTRenderCommandSetViewport;
      vp.viewport = {0.0, 0.0, 8.0, 8.0, 0.0, 1.0};
      auto &draw = batch.append<wmtcmd_render_draw>();
      draw.type = WMTRenderCommandDraw;
      draw.primitive_type = WMTPrimitiveTypeTriangle;
      draw.vertex_start = 0;
      draw.vertex_count = 3;
      draw.instance_count = 1;
      draw.base_instance = 0;
      auto &end = batch.append<wmtcmd_render_nop>();
      end.type = WMTRenderCommandEndEncoding;
      dispatch_render_commands(re, reinterpret_cast<const struct wmtcmd_base *>(batch.head()));
    }

    // 5. Legacy separate endEncoding() path still works on subsequent encoder.
    {
      id<MTLBlitCommandEncoder> legacy_blit = [cb blitCommandEncoder];
      dxmt::CommandListBatch<wmtcmd_blit_nop, BumpArena> batch(arena);
      auto &fill = batch.append<wmtcmd_blit_fillbuffer>();
      fill.type = WMTBlitCommandFillBuffer;
      fill.buffer = reinterpret_cast<obj_handle_t>((__bridge void *)legacy_buf);
      fill.offset = 0;
      fill.length = kBytes;
      fill.value = 0x42;
      dispatch_blit_commands(legacy_blit, reinterpret_cast<const struct wmtcmd_base *>(batch.head()));
      [(id<MTLCommandEncoder>)legacy_blit endEncoding];
    }

    [cb commit];
    [cb waitUntilCompleted];
    assert(cb.status == MTLCommandBufferStatusCompleted && !cb.error);

    const auto *mid_words = static_cast<const uint32_t *>(mid_buf.contents);
    const auto *out_words = static_cast<const uint32_t *>(out_buf.contents);
    const auto *legacy_bytes = static_cast<const uint8_t *>(legacy_buf.contents);
    for (uint32_t i = 0; i < kCount; ++i) {
      assert(mid_words[i] == 100u + i);
      assert(out_words[i] == 101u + i);
    }
    for (uint32_t i = 0; i < kBytes; ++i)
      assert(legacy_bytes[i] == 0x42);

    uint8_t pixel[4]{};
    [rt_tex getBytes:pixel bytesPerRow:8 * 4 fromRegion:MTLRegionMake2D(4, 4, 1, 1) mipmapLevel:0];
    assert(pixel[0] == 0 && pixel[1] == 255 && pixel[2] == 0 && pixel[3] == 255);

    std::puts("encoder-end-encoding-metal: ok");
  }
  return 0;
}
