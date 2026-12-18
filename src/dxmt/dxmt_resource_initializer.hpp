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

#pragma once
#include "Metal.hpp"
#include "dxmt_buffer.hpp"
#include "dxmt_context.hpp"
#include "dxmt_ring_bump_allocator.hpp"
#include "dxmt_texture.hpp"

#include <atomic>
#include <cstdlib>
#include <utility>
#include <vector>

namespace dxmt {

constexpr size_t kResourceInitializerCpuCommandHeapSize = 0x100000; // 1MB
constexpr size_t kResourceInitializerGpuUploadHeapSize = 0x2000000; // 32MB
constexpr size_t kResourceInitializerGpuUploadHeapAlignment = 256;
constexpr size_t kResourceInitializerChunks = 2;

static_assert(kResourceInitializerChunks > 1);

class ResourceInitializer {
public:
  struct ClearRenderPassInfo {
    WMTRenderPassInfo info;
    ClearRenderPassInfo *next;
  };

  struct PendingBatch {
    void *cpu_command_heap = nullptr;
    wmtcmd_base *blit_cmd_first = nullptr;
    wmtcmd_base *blit_cmd_tail = nullptr;
    ClearRenderPassInfo *clear_render_pass_first = nullptr;
    AllocationRefTracking ref_tracker;
    WMT::Reference<WMT::Buffer> zero_buffer;
    uint64_t seq_id = 0;
    uint64_t upload_queue_wait_seq_id = 0;

    PendingBatch() noexcept = default;
    PendingBatch(const PendingBatch &) = delete;
    PendingBatch &operator=(const PendingBatch &) = delete;

    PendingBatch(PendingBatch &&other) noexcept :
        cpu_command_heap(std::exchange(other.cpu_command_heap, nullptr)),
        blit_cmd_first(std::exchange(other.blit_cmd_first, nullptr)),
        blit_cmd_tail(std::exchange(other.blit_cmd_tail, nullptr)),
        clear_render_pass_first(std::exchange(other.clear_render_pass_first, nullptr)),
        ref_tracker(std::move(other.ref_tracker)),
        zero_buffer(std::move(other.zero_buffer)),
        seq_id(std::exchange(other.seq_id, 0)),
        upload_queue_wait_seq_id(std::exchange(other.upload_queue_wait_seq_id, 0)) {}

    PendingBatch &
    operator=(PendingBatch &&other) noexcept {
      if (this != &other) {
        reset();
        cpu_command_heap = std::exchange(other.cpu_command_heap, nullptr);
        blit_cmd_first = std::exchange(other.blit_cmd_first, nullptr);
        blit_cmd_tail = std::exchange(other.blit_cmd_tail, nullptr);
        clear_render_pass_first = std::exchange(other.clear_render_pass_first, nullptr);
        ref_tracker = std::move(other.ref_tracker);
        zero_buffer = std::move(other.zero_buffer);
        seq_id = std::exchange(other.seq_id, 0);
        upload_queue_wait_seq_id = std::exchange(other.upload_queue_wait_seq_id, 0);
      }
      return *this;
    }

    ~PendingBatch() {
      reset();
    }

    bool
    empty() const noexcept {
      return !blit_cmd_first && !clear_render_pass_first;
    }

    void
    reset() noexcept {
      ref_tracker.clear();
      zero_buffer = nullptr;
      blit_cmd_first = nullptr;
      blit_cmd_tail = nullptr;
      clear_render_pass_first = nullptr;
      seq_id = 0;
      upload_queue_wait_seq_id = 0;
      if (cpu_command_heap) {
        free(cpu_command_heap);
        cpu_command_heap = nullptr;
      }
    }
  };

  ResourceInitializer(WMT::Device device);
  ~ResourceInitializer();

  uint64_t initWithZero(BufferAllocation *buffer, uint64_t offset, uint64_t length);

  uint64_t initDepthStencilWithZero(
      const Texture *texture, TextureAllocation *allocation, uint32_t slice, uint32_t level, uint32_t dsv_planar
  );
  uint64_t
  initRenderTargetWithZero(const Texture *texture, TextureAllocation *allocation, uint32_t slice, uint32_t level);
  uint64_t initWithZero(const Texture *texture, TextureAllocation *allocation, uint32_t slice, uint32_t level);
  uint64_t initWithData(
      const Texture *texture, TextureAllocation *allocation, uint32_t slice, uint32_t level, const void *data,
      size_t row_pitch, size_t depth_pitch, uint32_t format_flags
  );

  /*
   * Flush pending works and return the event id to wait
   * 0 may be returned, meaning no work to wait
   */
  uint64_t flushToWait();

  /*
   * Extract pending initialization commands into a batch without performing any
   * Metal work on the caller thread.
   */
  PendingBatch takePendingBatch();

  void encodeBatch(PendingBatch &batch, WMT::CommandBuffer cmdbuf);

  void retireBatch(PendingBatch &batch);

  void
  wait(uint64_t seq_id, uint64_t timeout = -1) {
    if (!seq_id || cached_coherent_seq_id.load(std::memory_order_acquire) >= seq_id)
      return;
    upload_queue_event_.waitUntilSignaledValue(seq_id, timeout);
  }

  WMT::Event
  event() {
    return upload_queue_event_;
  }

private:
  uint64_t flushInternal();
  uint64_t currentCoherentSeqId();
  void updateCachedCoherentSeqId(uint64_t value) noexcept;
  void waitInflightBatchesLocked();
  static void encodeLists(
      ClearRenderPassInfo *clear_first, wmtcmd_base *blit_first, wmtcmd_base *blit_tail, WMT::CommandBuffer cmdbuf
  );

  uint64_t initDepthStencilWithData(
      const Texture *texture, TextureAllocation *allocation, uint32_t slice, uint32_t level, const void *data,
      size_t row_pitch, bool is_d24s8
  );

  bool
  idle() {
    if (blit_cmd_head.next.ptr)
      return false;
    if (clear_render_pass_head.next)
      return false;
    return true;
  }

  void reset();

  void encode(WMT::CommandBuffer cmdbuf);

  template <typename T>
  T *
  allocateCpuHeap() {
    constexpr size_t size = sizeof(T);
    constexpr size_t alignment = alignof(T);
    size_t adjustment = align_forward_adjustment((void *)cpu_command_heap_offset, alignment);
    auto aligned = cpu_command_heap_offset + adjustment;
    if (aligned + size > kResourceInitializerCpuCommandHeapSize)
      return nullptr;
    cpu_command_heap_offset = aligned + size;
    return reinterpret_cast<T *>(ptr_add(cpu_command_heap, aligned));
  }

  template <typename T>
  bool
  allocateBlit(T **p) {
    if (auto cmd = allocateCpuHeap<T>()) {
      cmd->type = WMTBlitCommandNop;
      cmd->next.set(nullptr);
      auto ptr = reinterpret_cast<wmtcmd_base *>(cmd);
      blit_cmd_tail->next.set(ptr);
      blit_cmd_tail = ptr;
      *p = cmd;
      return true;
    }
    return false;
  }

  void
  rollbackBlit(wmtcmd_base *saved_tail, size_t saved_cpu_offset) noexcept {
    blit_cmd_tail = saved_tail;
    blit_cmd_tail->next.set(nullptr);
    cpu_command_heap_offset = saved_cpu_offset;
  }

  bool
  allocateClear(WMTRenderPassInfo **p) {
    if (auto ptr = allocateCpuHeap<ClearRenderPassInfo>()) {
      clear_render_pass_tail->next = ptr;
      clear_render_pass_tail = ptr;
      ptr->next = nullptr;
      WMT::InitializeRenderPassInfo(ptr->info);
      *p = &ptr->info;
      return true;
    }
    return false;
  }

  WMT::Buffer allocateGpuHeap(size_t size, size_t &offset, void *&mapped);

  WMT::Buffer allocateZeroBuffer(size_t size);

  bool retainAllocation(Allocation *allocation);

  uint64_t current_seq_id_ = 1;
  std::atomic_uint64_t cached_coherent_seq_id{0};
  uint64_t upload_queue_last_seq_id_ = 0;
  uint64_t last_batch_seq_id_ = 0;
  std::atomic_uint64_t batch_completed_seq_id_{0};
  WMT::Device device_;
  WMT::Reference<WMT::CommandQueue> upload_queue_;
  WMT::Reference<WMT::SharedEvent> upload_queue_event_;
  WMT::Reference<WMT::Buffer> zero_buffer_;
  size_t zero_buffer_size_ = 0;
  uint64_t zero_buffer_last_used_seq_id_ = 0;
  uint64_t idle_flush_ticks_ = 0;
  dxmt::mutex mutex_;
  dxmt::mutex free_heaps_mutex_;
  std::vector<void *> free_cpu_heaps_;

  void *cpu_command_heap;
  size_t cpu_command_heap_size;
  size_t cpu_command_heap_offset;

  RingBumpState<StagingBufferBlockAllocator, kResourceInitializerGpuUploadHeapSize> gpu_command_heap_allocator;

  wmtcmd_blit_nop blit_cmd_head;
  wmtcmd_base *blit_cmd_tail;

  ClearRenderPassInfo clear_render_pass_head;
  ClearRenderPassInfo *clear_render_pass_tail;

  AllocationRefTracking ref_tracker;
};

} // namespace dxmt