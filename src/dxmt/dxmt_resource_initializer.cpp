/*
 * Copyright 2026 Feifan He for CodeWeavers
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include "Metal.hpp"
#include "dxmt_resource_initializer.hpp"
#include "dxmt_format.hpp"
#include "util_math.hpp"
#include <algorithm>
#include <cstdint>
#include <mutex>

namespace dxmt {

#define ALLOC_BLIT(type, cmd)                                                                                          \
  type *cmd = nullptr;                                                                                                 \
  if (!allocateBlit(&cmd)) {                                                                                           \
    flushInternal();                                                                                                   \
    continue;                                                                                                          \
  }

#define ALLOC_CLEAR(info)                                                                                              \
  WMTRenderPassInfo *info;                                                                                             \
  if (!allocateClear(&info)) {                                                                                         \
    flushInternal();                                                                                                   \
    continue;                                                                                                          \
  }

#define ALLOC_GPU(buffer, size)                                                                                        \
  WMT::Buffer buffer;                                                                                                  \
  size_t buffer##_offset = 0;                                                                                          \
  void *buffer##_mapped = nullptr;                                                                                     \
  if (!(buffer = allocateGpuHeap(size, buffer##_offset, buffer##_mapped))) {                                           \
    if (!idle()) {                                                                                                     \
      uint64_t wait_seq = flushInternal();                                                                             \
      upload_queue_event_.waitUntilSignaledValue(wait_seq, -1);                                                        \
    } else if (last_upload_seq_id_ > cached_upload_coherent_seq_id_) {                                                 \
      upload_queue_event_.waitUntilSignaledValue(last_upload_seq_id_, -1);                                             \
    } else if (!inflight_encode_seqs_.empty()) {                                                                       \
      batch_cv_.wait(lock, [&]() { return inflight_encode_seqs_.empty(); });                                           \
    }                                                                                                                  \
    uint64_t coherent = effectiveCoherentSeqLocked();                                                                  \
    cached_coherent_seq_id.store(coherent, std::memory_order_release);                                                 \
    gpu_command_heap_allocator.free_blocks(coherent);                                                                  \
    continue;                                                                                                          \
  }

#define ALLOC_ZERO(buffer, size)                                                                                       \
  WMT::Buffer buffer;                                                                                                  \
  if (!(buffer = allocateZeroBuffer(size))) {                                                                          \
    if (!idle()) {                                                                                                     \
      flushInternal();                                                                                                 \
    } else if (last_upload_seq_id_ > cached_upload_coherent_seq_id_) {                                                 \
      upload_queue_event_.waitUntilSignaledValue(last_upload_seq_id_, -1);                                             \
    } else if (!inflight_encode_seqs_.empty()) {                                                                       \
      batch_cv_.wait(lock, [&]() { return inflight_encode_seqs_.empty(); });                                           \
    }                                                                                                                  \
    uint64_t coherent = effectiveCoherentSeqLocked();                                                                  \
    cached_coherent_seq_id.store(coherent, std::memory_order_release);                                                 \
    gpu_command_heap_allocator.free_blocks(coherent);                                                                  \
    continue;                                                                                                          \
  }

#define RETAIN(allocation)                                                                                             \
  if (!retainAllocation(allocation)) {                                                                                 \
    flushInternal();                                                                                                   \
    continue;                                                                                                          \
  }

ResourceInitializer::ResourceInitializer(WMT::Device device) :
    device_(device),
    gpu_command_heap_allocator(StagingBufferBlockAllocator(
        device, StagingBufferResourceOptions(device), kStagingBufferPlaced
    )) {
  upload_queue_ = device.newCommandQueue(kResourceInitializerChunks);
  upload_queue_event_ = device.newSharedEvent();

  cpu_command_heap_size = kResourceInitializerCpuCommandHeapSize;
  cpu_command_heap = malloc(cpu_command_heap_size);
  reset();
}

ResourceInitializer::~ResourceInitializer() {
  free(cpu_command_heap);
  for (void *heap : free_cpu_heaps_)
    free(heap);
}

uint64_t
ResourceInitializer::initWithZero(BufferAllocation *buffer, uint64_t offset, uint64_t length) {
  std::lock_guard<dxmt::mutex> lock(mutex_);

  bool succeeded = false;
  for (int attempt = 0; attempt < 3; ++attempt) {
    RETAIN(buffer);
    ALLOC_BLIT(wmtcmd_blit_fillbuffer, fill);
    fill->type = WMTBlitCommandFillBuffer;
    fill->buffer = buffer->buffer();
    fill->offset = offset;
    fill->length = length;
    fill->value = 0;
    succeeded = true;
    break;
  }
  if (!succeeded)
    ERR("ResourceInitializer::initWithZero(buffer): command allocation failed after retries");

  return current_seq_id_;
}

uint64_t
ResourceInitializer::initDepthStencilWithZero(
    const Texture *texture, TextureAllocation *allocation, uint32_t slice, uint32_t level, uint32_t dsv_planar
) {
  auto width_sub = std::max(1u, texture->width() >> level);
  auto height_sub = std::max(1u, texture->height() >> level);

  std::lock_guard<dxmt::mutex> lock(mutex_);
  bool succeeded = false;
  for (int attempt = 0; attempt < 3; ++attempt) {
    RETAIN(allocation);
    ALLOC_CLEAR(info);

    info->render_target_array_length = 0;
    info->render_target_width = width_sub;
    info->render_target_height = height_sub;
    if (dsv_planar & 1) {
      info->depth.texture = allocation->texture();
      info->depth.clear_depth = 0;
      info->depth.load_action = WMTLoadActionClear;
      info->depth.store_action = WMTStoreActionStore;
      info->depth.slice = slice;
      info->depth.level = level;
    }
    if (dsv_planar & 2) {
      info->stencil.texture = allocation->texture();
      info->stencil.clear_stencil = 0;
      info->stencil.load_action = WMTLoadActionClear;
      info->stencil.store_action = WMTStoreActionStore;
      info->stencil.slice = slice;
      info->stencil.level = level;
    }
    succeeded = true;
    break;
  }
  if (!succeeded)
    ERR("ResourceInitializer::initDepthStencilWithZero: command allocation failed after retries");

  return current_seq_id_;
}

uint64_t
ResourceInitializer::initRenderTargetWithZero(
    const Texture *texture, TextureAllocation *allocation, uint32_t slice, uint32_t level
) {
  auto width_sub = std::max(1u, texture->width() >> level);
  auto height_sub = std::max(1u, texture->height() >> level);

  std::lock_guard<dxmt::mutex> lock(mutex_);
  bool succeeded = false;
  for (int attempt = 0; attempt < 3; ++attempt) {
    RETAIN(allocation);
    ALLOC_CLEAR(info);

    info->render_target_array_length = texture->textureType() == WMTTextureType3D ? (texture->depth() >> level) : 0;
    info->render_target_width = width_sub;
    info->render_target_height = height_sub;
    info->colors[0].texture = allocation->texture();
    info->colors[0].load_action = WMTLoadActionClear;
    info->colors[0].clear_color = {0, 0, 0, 0};
    info->colors[0].store_action = WMTStoreActionStore;
    info->colors[0].slice = slice;
    info->colors[0].level = level;
    succeeded = true;
    break;
  }
  if (!succeeded)
    ERR("ResourceInitializer::initRenderTargetWithZero: command allocation failed after retries");

  return current_seq_id_;
}

uint64_t
ResourceInitializer::initWithZero(
    const Texture *texture, TextureAllocation *allocation, uint32_t slice, uint32_t level
) {
  if (auto dsv_planar = DepthStencilPlanarFlags(texture->pixelFormat())) {
    return initDepthStencilWithZero(texture, allocation, slice, level, dsv_planar);
  }
  if (texture->usage() & WMTTextureUsageRenderTarget) {
    return initRenderTargetWithZero(texture, allocation, slice, level);
  }

  auto width_sub = std::max(1u, texture->width() >> level);
  auto height_sub = std::max(1u, texture->height() >> level);
  auto depth_sub = std::max(1u, texture->depth() >> level);

  auto block_size = 1u;

  switch (texture->pixelFormat()) {
  case WMTPixelFormatBC1_RGBA:
  case WMTPixelFormatBC1_RGBA_sRGB:
  case WMTPixelFormatBC2_RGBA:
  case WMTPixelFormatBC2_RGBA_sRGB:
  case WMTPixelFormatBC3_RGBA:
  case WMTPixelFormatBC3_RGBA_sRGB:
  case WMTPixelFormatBC4_RSnorm:
  case WMTPixelFormatBC4_RUnorm:
  case WMTPixelFormatBC5_RGUnorm:
  case WMTPixelFormatBC5_RGSnorm:
  case WMTPixelFormatBC6H_RGBUfloat:
  case WMTPixelFormatBC6H_RGBFloat:
  case WMTPixelFormatBC7_RGBAUnorm:
  case WMTPixelFormatBC7_RGBAUnorm_sRGB:
    block_size = 4u;
    break;
  default:
    break;
  }

  bool is_3d_tex = texture->textureType() == WMTTextureType3D;
  size_t texel_size = MTLGetTexelSize(texture->pixelFormat());
  size_t bytes_per_row_needed = texel_size * align(width_sub, block_size) / block_size;
  size_t bytes_per_image_needed = bytes_per_row_needed * align(height_sub, block_size) / block_size;
  size_t total_bytes_needed = bytes_per_image_needed * depth_sub;

  std::unique_lock<dxmt::mutex> lock(mutex_);

  bool succeeded = false;
  for (int attempt = 0; attempt < 3; ++attempt) {
    ALLOC_ZERO(zero, total_bytes_needed);
    RETAIN(allocation);
    ALLOC_BLIT(wmtcmd_blit_copy_from_buffer_to_texture, copy);

    copy->type = WMTBlitCommandCopyFromBufferToTexture;
    copy->src = zero;
    copy->src_offset = 0;
    copy->bytes_per_row = bytes_per_row_needed;
    copy->bytes_per_image = is_3d_tex ? bytes_per_image_needed : 0;
    copy->size = {width_sub, height_sub, depth_sub};
    copy->dst = allocation->texture();
    copy->slice = slice;
    copy->level = level;
    copy->origin = {0, 0, 0};
    succeeded = true;
    break;
  }
  if (!succeeded)
    ERR("ResourceInitializer::initWithZero(texture): command allocation failed after retries");

  return current_seq_id_;
}

uint64_t
ResourceInitializer::initWithData(
    const Texture *texture, TextureAllocation *allocation, uint32_t slice, uint32_t level, const void *data,
    size_t row_pitch, size_t depth_pitch, uint32_t format_flags
) {
  auto width_sub = std::max(1u, texture->width() >> level);
  auto height_sub = std::max(1u, texture->height() >> level);
  auto depth_sub = std::max(1u, texture->depth() >> level);

  auto block_size = 1u;

  switch (texture->pixelFormat()) {
  case WMTPixelFormatBC1_RGBA:
  case WMTPixelFormatBC1_RGBA_sRGB:
  case WMTPixelFormatBC2_RGBA:
  case WMTPixelFormatBC2_RGBA_sRGB:
  case WMTPixelFormatBC3_RGBA:
  case WMTPixelFormatBC3_RGBA_sRGB:
  case WMTPixelFormatBC4_RSnorm:
  case WMTPixelFormatBC4_RUnorm:
  case WMTPixelFormatBC5_RGUnorm:
  case WMTPixelFormatBC5_RGSnorm:
  case WMTPixelFormatBC6H_RGBUfloat:
  case WMTPixelFormatBC6H_RGBFloat:
  case WMTPixelFormatBC7_RGBAUnorm:
  case WMTPixelFormatBC7_RGBAUnorm_sRGB:
    block_size = 4u;
    break;
  case WMTPixelFormatDepth32Float_Stencil8:
    return initDepthStencilWithData(
        texture, allocation, slice, level, data, row_pitch, (format_flags & MTL_DXGI_FORMAT_EMULATED_D24)
    );
  default:
    break;
  }

  bool is_1d_tex = (texture->textureType() == WMTTextureType1D) || (texture->textureType() == WMTTextureType1DArray);
  bool is_3d_tex = texture->textureType() == WMTTextureType3D;
  size_t texel_size = MTLGetTexelSize(texture->pixelFormat());
  size_t bytes_per_row_needed = texel_size * align(width_sub, block_size) / block_size;
  size_t bytes_per_row_increment = is_1d_tex ? bytes_per_row_needed : row_pitch;
  size_t bytes_per_row_valid = is_1d_tex ? bytes_per_row_needed : std::min(row_pitch, bytes_per_row_needed);
  size_t bytes_per_image_needed = bytes_per_row_needed * align(height_sub, block_size) / block_size;
  size_t bytes_per_image_increment = is_3d_tex ? depth_pitch : bytes_per_image_needed;
  size_t bytes_per_image_valid = is_3d_tex ? std::min(depth_pitch, bytes_per_image_needed) : bytes_per_image_needed;
  size_t total_bytes_needed = bytes_per_image_needed * depth_sub;

  std::unique_lock<dxmt::mutex> lock(mutex_);
  bool succeeded = false;
  for (int attempt = 0; attempt < 3; ++attempt) {
    RETAIN(allocation);
    ALLOC_GPU(temp, total_bytes_needed);
    ALLOC_BLIT(wmtcmd_blit_copy_from_buffer_to_texture, copy);

    WriteStagingData3D(
        temp, temp_offset, temp_mapped, gpu_command_heap_allocator.allocator().is_managed(), data,
        depth_sub, align(height_sub, block_size) / block_size,
        bytes_per_row_needed, bytes_per_image_needed,
        bytes_per_row_increment, bytes_per_image_increment,
        bytes_per_row_valid, bytes_per_image_valid, total_bytes_needed
    );

    copy->type = WMTBlitCommandCopyFromBufferToTexture;
    copy->src = temp;
    copy->src_offset = temp_offset;
    copy->bytes_per_row = bytes_per_row_needed;
    copy->bytes_per_image = is_3d_tex ? bytes_per_image_needed : 0;
    copy->size = {width_sub, height_sub, depth_sub};
    copy->dst = allocation->texture();
    copy->slice = slice;
    copy->level = level;
    copy->origin = {0, 0, 0};
    succeeded = true;
    break;
  }
  if (!succeeded)
    ERR("ResourceInitializer::initWithData: command allocation failed after retries");

  return current_seq_id_;
}

uint64_t
ResourceInitializer::initDepthStencilWithData(
    const Texture *texture, TextureAllocation *allocation, uint32_t slice, uint32_t level, const void *data,
    size_t row_pitch, bool is_d24s8
) {
  auto width_sub = std::max(1u, texture->width() >> level);
  auto height_sub = std::max(1u, texture->height() >> level);

  size_t depth_bytes_per_row = 4 * width_sub;
  size_t stencil_bytes_per_row = align(width_sub, 4u);

  size_t depth_bytes_per_image = depth_bytes_per_row * height_sub;
  size_t stencil_bytes_per_image = stencil_bytes_per_row * height_sub;

  std::unique_lock<dxmt::mutex> lock(mutex_);
  bool succeeded = false;
  size_t depth_staging_size = align(depth_bytes_per_image, kResourceInitializerGpuUploadHeapAlignment);
  for (int attempt = 0; attempt < 3; ++attempt) {
    RETAIN(allocation);
    ALLOC_GPU(staging_buf, depth_staging_size + stencil_bytes_per_image);
    WMT::Buffer depth_buf = staging_buf;
    size_t depth_buf_offset = staging_buf_offset;
    void *depth_buf_mapped = staging_buf_mapped;
    WMT::Buffer stencil_buf = staging_buf;
    size_t stencil_buf_offset = staging_buf_offset + depth_staging_size;
    void *stencil_buf_mapped = staging_buf_mapped ? ptr_add(staging_buf_mapped, depth_staging_size) : nullptr;

    size_t saved_cpu_offset = cpu_command_heap_offset;
    wmtcmd_base *saved_blit_tail = blit_cmd_tail;
    wmtcmd_blit_copy_from_buffer_to_texture_withblitoption *depth_copy = nullptr;
    wmtcmd_blit_copy_from_buffer_to_texture_withblitoption *stencil_copy = nullptr;
    if (!allocateBlit(&depth_copy) || !allocateBlit(&stencil_copy)) {
      rollbackBlit(saved_blit_tail, saved_cpu_offset);
      flushInternal();
      continue;
    }

    auto copy_depth_stencil = [&](auto &&write_depth, auto &&write_stencil) {
      for (auto row = 0u; row < height_sub; row++) {
        const auto *src_row = static_cast<const char *>(ptr_add(data, row * row_pitch));
        if (is_d24s8) {
          for (auto x = 0u; x < width_sub; x++) {
            uint32_t packed;
            std::memcpy(&packed, src_row + x * 4, sizeof(packed));
            float depth_val = static_cast<float>(packed & 0xFFFFFFu) / static_cast<float>(0xFFFFFFu);
            uint8_t stencil_val = static_cast<uint8_t>(packed >> 24);
            write_depth(row, x, &depth_val);
            write_stencil(row, x, stencil_val);
          }
        } else {
          for (auto x = 0u; x < width_sub; x++) {
            write_depth(row, x, src_row + x * 8);
            write_stencil(row, x, *reinterpret_cast<const uint8_t *>(src_row + x * 8 + 4));
          }
        }
      }
    };

    if (depth_buf_mapped && stencil_buf_mapped) {
      copy_depth_stencil(
          [&](uint32_t row, uint32_t x, const void *depth_src) {
            std::memcpy(ptr_add(depth_buf_mapped, row * depth_bytes_per_row + x * 4), depth_src, 4);
          },
          [&](uint32_t row, uint32_t x, uint8_t stencil_val) {
            static_cast<uint8_t *>(ptr_add(stencil_buf_mapped, row * stencil_bytes_per_row))[x] = stencil_val;
          }
      );
      if (gpu_command_heap_allocator.allocator().is_managed()) {
        if (depth_bytes_per_image)
          depth_buf.didModifyRange(depth_buf_offset, depth_bytes_per_image);
        if (stencil_bytes_per_image)
          stencil_buf.didModifyRange(stencil_buf_offset, stencil_bytes_per_image);
      }
    } else {
      copy_depth_stencil(
          [&](uint32_t row, uint32_t x, const void *depth_src) {
            depth_buf.updateContents(depth_buf_offset + row * depth_bytes_per_row + x * 4, depth_src, 4);
          },
          [&](uint32_t row, uint32_t x, uint8_t stencil_val) {
            stencil_buf.updateContents(stencil_buf_offset + row * stencil_bytes_per_row + x, &stencil_val, 1);
          }
      );
    }

    depth_copy->type = WMTBlitCommandCopyFromBufferToTextureWithBlitOption;
    depth_copy->src = depth_buf;
    depth_copy->src_offset = depth_buf_offset;
    depth_copy->bytes_per_row = depth_bytes_per_row;
    depth_copy->bytes_per_image = 0;
    depth_copy->size = {width_sub, height_sub, 1};
    depth_copy->dst = allocation->texture();
    depth_copy->slice = slice;
    depth_copy->level = level;
    depth_copy->origin = {0, 0, 0};
    depth_copy->options = WMTBlitOptionDepthFromDepthStencil;

    stencil_copy->type = WMTBlitCommandCopyFromBufferToTextureWithBlitOption;
    stencil_copy->src = stencil_buf;
    stencil_copy->src_offset = stencil_buf_offset;
    stencil_copy->bytes_per_row = stencil_bytes_per_row;
    stencil_copy->bytes_per_image = 0;
    stencil_copy->size = {width_sub, height_sub, 1};
    stencil_copy->dst = allocation->texture();
    stencil_copy->slice = slice;
    stencil_copy->level = level;
    stencil_copy->origin = {0, 0, 0};
    stencil_copy->options = WMTBlitOptionStencilFromDepthStencil;
    succeeded = true;
    break;
  }
  if (!succeeded)
    ERR("ResourceInitializer::initDepthStencilWithData: command allocation failed after retries");

  return current_seq_id_;
}

void
ResourceInitializer::PendingBatch::moveFrom(PendingBatch &&other) noexcept {
  cpu_command_heap = other.cpu_command_heap;
  blit_cmd_head = other.blit_cmd_head;
  blit_cmd_tail = (other.blit_cmd_head.next.ptr != nullptr)
                      ? other.blit_cmd_tail
                      : reinterpret_cast<wmtcmd_base *>(&blit_cmd_head);
  clear_render_pass_head = other.clear_render_pass_head;
  clear_render_pass_tail = (other.clear_render_pass_head.next != nullptr)
                               ? other.clear_render_pass_tail
                               : &clear_render_pass_head;
  ref_tracker = std::move(other.ref_tracker);
  zero_buffer_ref = std::move(other.zero_buffer_ref);
  seq_id = other.seq_id;
  wait_upload_seq_id = other.wait_upload_seq_id;

  other.cpu_command_heap = nullptr;
  other.blit_cmd_head.type = WMTBlitCommandNop;
  other.blit_cmd_head.next.set(nullptr);
  other.blit_cmd_tail = reinterpret_cast<wmtcmd_base *>(&other.blit_cmd_head);
  other.clear_render_pass_head.next = nullptr;
  other.clear_render_pass_tail = &other.clear_render_pass_head;
  other.seq_id = 0;
  other.wait_upload_seq_id = 0;
}

void
ResourceInitializer::PendingBatch::reset() noexcept {
  ref_tracker.clear();
  zero_buffer_ref = nullptr;
  blit_cmd_head.type = WMTBlitCommandNop;
  blit_cmd_head.next.set(nullptr);
  blit_cmd_tail = reinterpret_cast<wmtcmd_base *>(&blit_cmd_head);
  clear_render_pass_head.next = nullptr;
  clear_render_pass_tail = &clear_render_pass_head;
  if (cpu_command_heap) {
    free(cpu_command_heap);
    cpu_command_heap = nullptr;
  }
  seq_id = 0;
  wait_upload_seq_id = 0;
}

void
ResourceInitializer::PendingBatch::encode(WMT::CommandBuffer cmdbuf) {
  auto clear_pass = clear_render_pass_head.next;
  while (clear_pass) {
    auto r = cmdbuf.renderCommandEncoder(clear_pass->info);
    wmtcmd_render_nop end{};
    end.type = WMTRenderCommandEndEncoding;
    end.next.set(nullptr);
    r.encodeCommands(&end);
    clear_pass = clear_pass->next;
  }

  if (blit_cmd_head.next.ptr) {
    auto b = cmdbuf.blitCommandEncoder();
    wmtcmd_blit_nop end{};
    end.type = WMTBlitCommandEndEncoding;
    end.next.set(nullptr);
    blit_cmd_tail->next.set(&end);
    b.encodeCommands(&blit_cmd_head);
    blit_cmd_tail->next.set(nullptr);
  }
}

uint64_t
ResourceInitializer::effectiveCoherentSeqLocked() {
  if (cached_upload_coherent_seq_id_ < last_upload_seq_id_) {
    cached_upload_coherent_seq_id_ =
        std::max(cached_upload_coherent_seq_id_, upload_queue_event_.signaledValue());
  }
  const uint64_t upload_coherent =
      (last_upload_seq_id_ > cached_upload_coherent_seq_id_) ? cached_upload_coherent_seq_id_ : (current_seq_id_ - 1);
  const uint64_t encode_coherent =
      inflight_encode_seqs_.empty() ? (current_seq_id_ - 1) : (inflight_encode_seqs_.front() - 1);
  return std::min(upload_coherent, encode_coherent);
}

std::uint64_t
ResourceInitializer::flushInternal() {
  auto pool = WMT::MakeAutoreleasePool();

  idle_flush_ticks_ = 0;
  auto seq_id = current_seq_id_++;
  auto cmdbuf = upload_queue_.commandBuffer();
  if (last_upload_seq_id_ > cached_upload_coherent_seq_id_)
    cmdbuf.encodeWaitForEvent(upload_queue_event_, last_upload_seq_id_);
  encode(cmdbuf);
  cmdbuf.encodeSignalEvent(upload_queue_event_, seq_id);
  cmdbuf.commit();
  reset();
  last_upload_seq_id_ = seq_id;
  last_pending_upload_seq_id_ = seq_id;
  uint64_t coherent = effectiveCoherentSeqLocked();
  cached_coherent_seq_id.store(coherent, std::memory_order_release);
  constexpr uint64_t kZeroBufferIdleSeqs = 60;
  if (zero_buffer_size_ == 0 ||
      (zero_buffer_ && coherent >= zero_buffer_last_used_seq_id_ &&
       (coherent - zero_buffer_last_used_seq_id_) > kZeroBufferIdleSeqs)) {
    zero_buffer_ = nullptr;
    zero_buffer_size_ = 0;
  }
  gpu_command_heap_allocator.free_blocks(coherent);
  return seq_id;
}

uint64_t
ResourceInitializer::flushToWait() {
  std::unique_lock<dxmt::mutex> lock(mutex_);
  if (!inflight_encode_seqs_.empty()) {
    batch_cv_.wait(lock, [&]() { return inflight_encode_seqs_.empty(); });
  }

  if (idle()) {
    constexpr uint64_t kIdleTrimTicks = 60;
    uint64_t coherent = effectiveCoherentSeqLocked();
    cached_coherent_seq_id.store(coherent, std::memory_order_release);
    gpu_command_heap_allocator.free_blocks(coherent);
    if (last_upload_seq_id_ <= cached_upload_coherent_seq_id_) {
      if (++idle_flush_ticks_ > kIdleTrimTicks) {
        if (zero_buffer_) {
          zero_buffer_ = nullptr;
          zero_buffer_size_ = 0;
        }
        gpu_command_heap_allocator.free_blocks(~0ull);
        idle_flush_ticks_ = 0;
      }
      return 0;
    }
    idle_flush_ticks_ = 0;
    return last_upload_seq_id_;
  }

  return flushInternal();
}

ResourceInitializer::PendingBatch
ResourceInitializer::takePendingBatch() {
  std::lock_guard<dxmt::mutex> lock(mutex_);
  PendingBatch batch;
  if (idle()) {
    constexpr uint64_t kIdleTrimTicks = 60;
    uint64_t coherent = effectiveCoherentSeqLocked();
    cached_coherent_seq_id.store(coherent, std::memory_order_release);
    gpu_command_heap_allocator.free_blocks(coherent);
    if (coherent == current_seq_id_ - 1) {
      if (++idle_flush_ticks_ > kIdleTrimTicks) {
        if (zero_buffer_) {
          zero_buffer_ = nullptr;
          zero_buffer_size_ = 0;
        }
        gpu_command_heap_allocator.free_blocks(coherent);
        idle_flush_ticks_ = 0;
      }
    } else {
      idle_flush_ticks_ = 0;
    }
    if (last_pending_upload_seq_id_ > cached_upload_coherent_seq_id_) {
      batch.wait_upload_seq_id = last_pending_upload_seq_id_;
    }
    last_pending_upload_seq_id_ = 0;
    return batch;
  }

  idle_flush_ticks_ = 0;
  uint64_t seq_id = current_seq_id_++;
  inflight_encode_seqs_.push_back(seq_id);

  batch.seq_id = seq_id;
  if (last_pending_upload_seq_id_ > cached_upload_coherent_seq_id_) {
    batch.wait_upload_seq_id = last_pending_upload_seq_id_;
  }
  last_pending_upload_seq_id_ = 0;

  batch.cpu_command_heap = cpu_command_heap;
  batch.blit_cmd_head = blit_cmd_head;
  batch.blit_cmd_tail = (blit_cmd_head.next.ptr != nullptr)
                            ? blit_cmd_tail
                            : reinterpret_cast<wmtcmd_base *>(&batch.blit_cmd_head);
  batch.clear_render_pass_head = clear_render_pass_head;
  batch.clear_render_pass_tail = (clear_render_pass_head.next != nullptr)
                                     ? clear_render_pass_tail
                                     : &batch.clear_render_pass_head;
  batch.ref_tracker = std::move(ref_tracker);
  batch.zero_buffer_ref = zero_buffer_;

  if (!free_cpu_heaps_.empty()) {
    cpu_command_heap = free_cpu_heaps_.back();
    free_cpu_heaps_.pop_back();
  } else {
    cpu_command_heap = malloc(cpu_command_heap_size);
  }
  reset();

  uint64_t coherent = effectiveCoherentSeqLocked();
  cached_coherent_seq_id.store(coherent, std::memory_order_release);
  constexpr uint64_t kZeroBufferIdleSeqs = 60;
  if (zero_buffer_size_ == 0 ||
      (zero_buffer_ && coherent >= zero_buffer_last_used_seq_id_ &&
       (coherent - zero_buffer_last_used_seq_id_) > kZeroBufferIdleSeqs)) {
    zero_buffer_ = nullptr;
    zero_buffer_size_ = 0;
  }
  gpu_command_heap_allocator.free_blocks(coherent);
  return batch;
}

void
ResourceInitializer::recycleBatch(PendingBatch &&batch) {
  void *heap_to_recycle = batch.cpu_command_heap;
  uint64_t finished_seq = batch.seq_id;
  batch.ref_tracker.clear();
  batch.zero_buffer_ref = nullptr;
  batch.blit_cmd_head.type = WMTBlitCommandNop;
  batch.blit_cmd_head.next.set(nullptr);
  batch.blit_cmd_tail = reinterpret_cast<wmtcmd_base *>(&batch.blit_cmd_head);
  batch.clear_render_pass_head.next = nullptr;
  batch.clear_render_pass_tail = &batch.clear_render_pass_head;
  batch.cpu_command_heap = nullptr;
  batch.seq_id = 0;
  batch.wait_upload_seq_id = 0;

  if (!heap_to_recycle && finished_seq == 0)
    return;

  std::lock_guard<dxmt::mutex> lock(mutex_);
  if (heap_to_recycle) {
    if (free_cpu_heaps_.size() < kResourceInitializerChunks + 4) {
      free_cpu_heaps_.push_back(heap_to_recycle);
    } else {
      free(heap_to_recycle);
    }
  }
  if (finished_seq != 0) {
    auto it = std::find(inflight_encode_seqs_.begin(), inflight_encode_seqs_.end(), finished_seq);
    if (it != inflight_encode_seqs_.end())
      inflight_encode_seqs_.erase(it);
    uint64_t coherent = effectiveCoherentSeqLocked();
    cached_coherent_seq_id.store(coherent, std::memory_order_release);
    gpu_command_heap_allocator.free_blocks(coherent);
    batch_cv_.notify_all();
  }
}

void
ResourceInitializer::reset() {
  cpu_command_heap_offset = 0;

  clear_render_pass_head.next = nullptr;
  clear_render_pass_tail = &clear_render_pass_head;

  blit_cmd_head.type = WMTBlitCommandNop;
  blit_cmd_head.next.set(nullptr);
  blit_cmd_tail = (wmtcmd_base *)&blit_cmd_head;

  ref_tracker.clear();
}

void
ResourceInitializer::encode(WMT::CommandBuffer cmdbuf) {

  auto clear_pass = clear_render_pass_head.next;
  while (clear_pass) {
    auto r = cmdbuf.renderCommandEncoder(clear_pass->info);
    wmtcmd_render_nop end{};
    end.type = WMTRenderCommandEndEncoding;
    end.next.set(nullptr);
    r.encodeCommands(&end);
    clear_pass = clear_pass->next;
  }

  if (blit_cmd_head.next.ptr) {
    auto b = cmdbuf.blitCommandEncoder();
    wmtcmd_blit_nop end{};
    end.type = WMTBlitCommandEndEncoding;
    end.next.set(nullptr);
    blit_cmd_tail->next.set(&end);
    b.encodeCommands(&blit_cmd_head);
    blit_cmd_tail->next.set(nullptr);
  }
}

WMT::Buffer
ResourceInitializer::allocateGpuHeap(size_t size, size_t &offset, void *&mapped) {
  auto [block, offset_] = gpu_command_heap_allocator.allocate(
      current_seq_id_, cached_coherent_seq_id.load(std::memory_order_relaxed), size,
      kResourceInitializerGpuUploadHeapAlignment
  );
  offset = offset_;
  mapped = block.mapped_address ? ptr_add(block.mapped_address, offset_) : nullptr;
  return block.buffer;
}

bool
ResourceInitializer::retainAllocation(Allocation *allocation) {
  constexpr size_t block_size = 0x20;
  while (unlikely(!ref_tracker.track(allocation))) {
    auto temp = allocateCpuHeap<intptr_t[block_size]>();
    if (!temp)
      return false;
    ref_tracker.addStorage(temp, block_size * sizeof(intptr_t));
  }
  return true;
}

WMT::Buffer
ResourceInitializer::allocateZeroBuffer(size_t size) {
  if (zero_buffer_size_ < size) {
    if (!idle()) {
      // Flush pending blits (including any referencing an old zero_buffer_ or
      // staging allocations tagged with current_seq_id_) before advancing
      // current_seq_id_++ for the zero_buffer_ FillBuffer commit.
      zero_buffer_size_ = 0;
      return {};
    }
    if (zero_buffer_size_) {
      zero_buffer_ = nullptr;
      zero_buffer_size_ = 0;
    }

    WMTBufferInfo buffer_info{};
    buffer_info.gpu_address = 0;
    buffer_info.length = size;
    buffer_info.memory.set(nullptr);
    buffer_info.options = WMTResourceStorageModePrivate | WMTResourceHazardTrackingModeUntracked;
    auto new_buf = device_.newBuffer(buffer_info);
    if (!new_buf) {
      return {};
    }
    zero_buffer_ = std::move(new_buf);
    zero_buffer_size_ = size;

    auto pool = WMT::MakeAutoreleasePool();
    uint64_t prev_upload_seq_id = last_upload_seq_id_;
    uint64_t fill_seq = current_seq_id_++;
    auto cmdbuf = upload_queue_.commandBuffer();
    if (prev_upload_seq_id > cached_upload_coherent_seq_id_)
      cmdbuf.encodeWaitForEvent(upload_queue_event_, prev_upload_seq_id);
    auto b = cmdbuf.blitCommandEncoder();
    wmtcmd_blit_nop head{};
    head.type = WMTBlitCommandNop;
    wmtcmd_blit_fillbuffer fill{};
    fill.type = WMTBlitCommandFillBuffer;
    fill.buffer = zero_buffer_;
    fill.length = size;
    fill.offset = 0;
    fill.value = 0;
    wmtcmd_blit_nop end{};
    end.type = WMTBlitCommandEndEncoding;
    end.next.set(nullptr);
    fill.next.set(&end);
    head.next.set(&fill);
    b.encodeCommands(&head);
    cmdbuf.encodeSignalEvent(upload_queue_event_, fill_seq);
    cmdbuf.commit();
    last_upload_seq_id_ = fill_seq;
    last_pending_upload_seq_id_ = fill_seq;
  }
  zero_buffer_last_used_seq_id_ = current_seq_id_;
  idle_flush_ticks_ = 0;
  return zero_buffer_;
}

} // namespace dxmt