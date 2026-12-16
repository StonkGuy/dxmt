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
struct FOut1 { float4 c1 [[color(1)]]; };
fragment FOut1 fs_solid1() {
  FOut1 o;
  o.c1 = float4(0.0f, 1.0f, 0.0f, 1.0f);
  return o;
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
    assert(src.find("@try") != std::string::npos);
    assert(src.find("@finally") != std::string::npos);
    assert(src.find("MTLLoadActionDontCare") != std::string::npos);
    assert(src.find("MTLStoreActionDontCare") != std::string::npos);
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

    // 6. C1 real-Metal validation: StorageModeShared replaceRegion zero-init across all 7 non-MSAA
    //    dummy types + StorageModePrivate Depth32Float clears across all 6 Metal-legal depth types.
    {
      id<MTLCommandBuffer> c1_cb = [queue commandBuffer];
      struct SharedDummyCase {
        MTLTextureType type;
        uint32_t slices;
        NSUInteger bytes_per_row;
        NSUInteger bytes_per_image;
      } shared_cases[] = {
          {MTLTextureType1D, 1, 0, 0},
          {MTLTextureType1DArray, 1, 0, 0},
          {MTLTextureType2D, 1, 4, 0},
          {MTLTextureType2DArray, 1, 4, 0},
          {MTLTextureType3D, 1, 4, 4},
          {MTLTextureTypeCube, 6, 4, 0},
          {MTLTextureTypeCubeArray, 6, 4, 0},
      };
      for (const auto &sc : shared_cases) {
        MTLTextureDescriptor *td = [MTLTextureDescriptor new];
        td.textureType = sc.type;
        td.pixelFormat = MTLPixelFormatRGBA8Unorm;
        td.width = 1;
        td.height = 1;
        td.depth = 1;
        td.mipmapLevelCount = 1;
        td.arrayLength = 1;
        td.sampleCount = 1;
        td.usage = MTLTextureUsageShaderRead;
        td.storageMode = MTLStorageModeShared;
        id<MTLTexture> tex = [device newTextureWithDescriptor:td];
        assert(tex);

        uint32_t zero_pixel = 0;
        for (uint32_t slice = 0; slice < sc.slices; ++slice) {
          [tex replaceRegion:MTLRegionMake3D(0, 0, 0, 1, 1, 1)
                 mipmapLevel:0
                       slice:slice
                   withBytes:&zero_pixel
                 bytesPerRow:sc.bytes_per_row
               bytesPerImage:sc.bytes_per_image];
        }
        for (uint32_t slice = 0; slice < sc.slices; ++slice) {
          uint32_t read_back = 0xDEADBEEFu;
          [tex getBytes:&read_back
               bytesPerRow:sc.bytes_per_row
             bytesPerImage:sc.bytes_per_image
                fromRegion:MTLRegionMake3D(0, 0, 0, 1, 1, 1)
               mipmapLevel:0
                     slice:slice];
          assert(read_back == 0);
        }
      }

      struct DepthDummyCase {
        MTLTextureType type;
        NSUInteger samples;
        uint32_t slices;
      } depth_cases[] = {
          {MTLTextureType2D, 1, 1},
          {MTLTextureType2DArray, 1, 1},
          {MTLTextureType2DMultisample, 4, 1},
          {MTLTextureType2DMultisampleArray, 4, 1},
          {MTLTextureTypeCube, 1, 6},
          {MTLTextureTypeCubeArray, 1, 6},
      };
      for (const auto &dc : depth_cases) {
        if (dc.samples > 1 && ![device supportsTextureSampleCount:dc.samples])
          continue;
        MTLTextureDescriptor *dd = [MTLTextureDescriptor new];
        dd.textureType = dc.type;
        dd.pixelFormat = MTLPixelFormatDepth32Float;
        dd.width = 1;
        dd.height = 1;
        dd.depth = 1;
        dd.mipmapLevelCount = 1;
        dd.arrayLength = 1;
        dd.sampleCount = dc.samples;
        dd.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
        dd.storageMode = MTLStorageModePrivate;
        id<MTLTexture> dtex = [device newTextureWithDescriptor:dd];
        assert(dtex);
        for (uint32_t slice = 0; slice < dc.slices; ++slice) {
          MTLRenderPassDescriptor *dp = [MTLRenderPassDescriptor renderPassDescriptor];
          dp.depthAttachment.texture = dtex;
          dp.depthAttachment.slice = slice;
          dp.depthAttachment.clearDepth = 0.0;
          dp.depthAttachment.loadAction = MTLLoadActionClear;
          dp.depthAttachment.storeAction = MTLStoreActionStore;
          dp.renderTargetWidth = 1;
          dp.renderTargetHeight = 1;
          id<MTLRenderCommandEncoder> enc = [c1_cb renderCommandEncoderWithDescriptor:dp];
          wmtcmd_render_nop end{};
          end.type = WMTRenderCommandEndEncoding;
          dispatch_render_commands(enc, reinterpret_cast<const struct wmtcmd_base *>(&end));
        }
      }
      [c1_cb commit];
      [c1_cb waitUntilCompleted];
      assert(c1_cb.status == MTLCommandBufferStatusCompleted && !c1_cb.error);
    }

    // 7. C3 real-Metal validation: TLS MTLRenderPassDescriptor non-texture attachment field reset
    //    prevents stale resolve/level/slice/depth/visibility state from poisoning the next pass.
    if ([device supportsTextureSampleCount:4]) {
      MTLTextureDescriptor *msaa_desc =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                             width:8
                                                            height:8
                                                         mipmapped:NO];
      msaa_desc.textureType = MTLTextureType2DMultisample;
      msaa_desc.sampleCount = 4;
      msaa_desc.storageMode = MTLStorageModePrivate;
      msaa_desc.usage = MTLTextureUsageRenderTarget;
      id<MTLTexture> msaa_tex = [device newTextureWithDescriptor:msaa_desc];
      assert(msaa_tex);

      MTLTextureDescriptor *depth_desc =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                             width:8
                                                            height:8
                                                         mipmapped:NO];
      depth_desc.textureType = MTLTextureType2DMultisample;
      depth_desc.sampleCount = 4;
      depth_desc.storageMode = MTLStorageModePrivate;
      depth_desc.usage = MTLTextureUsageRenderTarget;
      id<MTLTexture> depth_msaa_tex = [device newTextureWithDescriptor:depth_desc];
      assert(depth_msaa_tex);

      id<MTLTexture> resolve_dst = [device newTextureWithDescriptor:rt_desc];
      id<MTLTexture> slot1_dst = [device newTextureWithDescriptor:rt_desc];
      assert(resolve_dst && slot1_dst);
      id<MTLBuffer> vis_buf = [device newBufferWithLength:64 options:MTLResourceStorageModeShared];
      assert(vis_buf);

      MTLRenderPipelineDescriptor *slot1_pso_desc = [MTLRenderPipelineDescriptor new];
      slot1_pso_desc.vertexFunction = [lib newFunctionWithName:@"vs_tri"];
      slot1_pso_desc.fragmentFunction = [lib newFunctionWithName:@"fs_solid1"];
      slot1_pso_desc.colorAttachments[0].pixelFormat = MTLPixelFormatInvalid;
      slot1_pso_desc.colorAttachments[1].pixelFormat = MTLPixelFormatRGBA8Unorm;
      id<MTLRenderPipelineState> slot1_pso = [device newRenderPipelineStateWithDescriptor:slot1_pso_desc error:&error];
      assert(slot1_pso && !error);

      id<MTLCommandBuffer> c3_cb = [queue commandBuffer];
      MTLRenderPassDescriptor *reused = [MTLRenderPassDescriptor renderPassDescriptor];

      // Pass A: configure color[0] MSAA resolve, depth attachment, and visibilityResultBuffer.
      reused.colorAttachments[0].texture = msaa_tex;
      reused.colorAttachments[0].loadAction = MTLLoadActionClear;
      reused.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
      reused.colorAttachments[0].resolveTexture = resolve_dst;
      reused.depthAttachment.texture = depth_msaa_tex;
      reused.depthAttachment.loadAction = MTLLoadActionClear;
      reused.depthAttachment.storeAction = MTLStoreActionDontCare;
      reused.visibilityResultBuffer = vis_buf;
      reused.renderTargetWidth = 8;
      reused.renderTargetHeight = 8;
      id<MTLRenderCommandEncoder> enc_a = [c3_cb renderCommandEncoderWithDescriptor:reused];
      [enc_a endEncoding];

      // Mirror winemetal_unix.c @finally cleanup.
      reused.colorAttachments[0].texture = nil;
      reused.colorAttachments[0].loadAction = MTLLoadActionDontCare;
      reused.colorAttachments[0].storeAction = MTLStoreActionDontCare;
      reused.colorAttachments[0].level = 0;
      reused.colorAttachments[0].slice = 0;
      reused.colorAttachments[0].depthPlane = 0;
      reused.colorAttachments[0].resolveTexture = nil;
      reused.colorAttachments[0].resolveLevel = 0;
      reused.colorAttachments[0].resolveSlice = 0;
      reused.colorAttachments[0].resolveDepthPlane = 0;
      reused.depthAttachment.texture = nil;
      reused.depthAttachment.loadAction = MTLLoadActionDontCare;
      reused.depthAttachment.storeAction = MTLStoreActionDontCare;
      reused.depthAttachment.level = 0;
      reused.depthAttachment.slice = 0;
      reused.depthAttachment.depthPlane = 0;
      reused.visibilityResultBuffer = nil;

      // Pass B: reuse the same descriptor on color[1] only (color[0] completely unused).
      reused.colorAttachments[1].texture = slot1_dst;
      reused.colorAttachments[1].loadAction = MTLLoadActionClear;
      reused.colorAttachments[1].storeAction = MTLStoreActionStore;
      reused.renderTargetWidth = 8;
      reused.renderTargetHeight = 8;
      id<MTLRenderCommandEncoder> enc_b = [c3_cb renderCommandEncoderWithDescriptor:reused];
      [enc_b setRenderPipelineState:slot1_pso];
      [enc_b setViewport:{0.0, 0.0, 8.0, 8.0, 0.0, 1.0}];
      [enc_b drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      [enc_b endEncoding];

      [c3_cb commit];
      [c3_cb waitUntilCompleted];
      assert(c3_cb.status == MTLCommandBufferStatusCompleted && !c3_cb.error);

      uint8_t s1_px[4]{};
      [slot1_dst getBytes:s1_px bytesPerRow:8 * 4 fromRegion:MTLRegionMake2D(4, 4, 1, 1) mipmapLevel:0];
      assert(s1_px[0] == 0 && s1_px[1] == 255 && s1_px[2] == 0 && s1_px[3] == 255);
    }

    std::puts("encoder-end-encoding-metal: ok");
  }
  return 0;
}
