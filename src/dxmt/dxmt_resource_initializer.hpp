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
#include <deque>
#include <vector>

namespace dxmt {

constexpr size_t kResourceInitializerCpuCommandHeapSize = 0x100000; // 1MB
constexpr size_t kResourceInitializerGpuUploadHeapSize = 0x2000000; // 32MB
constexpr size_t kResourceInitializerGpuUploadHeapAlignment = 256;
constexpr size_t kResourceInitializerChunks = 2;

static_assert(kResourceInitializerChunks > 1);

class ResourceInitializer {
public:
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

  struct ClearRenderPassInfo {
    WMTRenderPassInfo info;
    ClearRenderPassInfo *next;
  };

  struct PendingBatch {
    PendingBatch() noexcept {
      blit_cmd_head.type = WMTBlitCommandNop;
      blit_cmd_head.next.set(nullptr);
      blit_cmd_tail = reinterpret_cast<wmtcmd_base *>(&blit_cmd_head);
      clear_render_pass_head.next = nullptr;
      clear_render_pass_tail = &clear_render_pass_head;
    }
    PendingBatch(PendingBatch &&other) noexcept {
      moveFrom(std::move(other));
    }
    PendingBatch &operator=(PendingBatch &&other) noexcept {
      if (this != &other) {
        reset();
        moveFrom(std::move(other));
      }
      return *this;
    }
    PendingBatch(const PendingBatch &) = delete;
    PendingBatch &operator=(const PendingBatch &) = delete;
    ~PendingBatch() {
      reset();
    }

    bool hasCommands() const noexcept {
      return cpu_command_heap != nullptr &&
             (blit_cmd_head.next.ptr != nullptr || clear_render_pass_head.next != nullptr);
    }
    bool empty() const noexcept {
      return !hasCommands() && wait_upload_seq_id == 0;
    }

    void encode(WMT::CommandBuffer cmdbuf);
    void reset() noexcept;

    void *cpu_command_heap = nullptr;
    wmtcmd_blit_nop blit_cmd_head{};
    wmtcmd_base *blit_cmd_tail = nullptr;
    ClearRenderPassInfo clear_render_pass_head{};
    ClearRenderPassInfo *clear_render_pass_tail = nullptr;
    AllocationRefTracking ref_tracker;
    WMT::Reference<WMT::Buffer> zero_buffer_ref;
    uint64_t seq_id = 0;
    uint64_t wait_upload_seq_id = 0;

  private:
    void moveFrom(PendingBatch &&other) noexcept;
  };

  /*
   * Flush pending works and return the event id to wait
   * 0 may be returned, meaning no work to wait
   */
  uint64_t flushToWait();

  PendingBatch takePendingBatch();
  void recycleBatch(PendingBatch &&batch);

  void
  wait(uint64_t seq_id, uint64_t timeout = -1) {
    if (cached_coherent_seq_id.load(std::memory_order_acquire) >= seq_id)
      return;
    upload_queue_event_.waitUntilSignaledValue(seq_id, timeout);
  }

  WMT::Event
  event() {
    return upload_queue_event_;
  }

private:
  uint64_t flushInternal();
  uint64_t effectiveCoherentSeqLocked();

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
  std::atomic<uint64_t> cached_coherent_seq_id{0};
  uint64_t cached_upload_coherent_seq_id_ = 0;
  uint64_t last_upload_seq_id_ = 0;
  uint64_t last_pending_upload_seq_id_ = 0;
  std::deque<uint64_t> inflight_encode_seqs_;
  std::vector<void *> free_cpu_heaps_;
  WMT::Device device_;
  WMT::Reference<WMT::CommandQueue> upload_queue_;
  WMT::Reference<WMT::SharedEvent> upload_queue_event_;
  WMT::Reference<WMT::Buffer> zero_buffer_;
  size_t zero_buffer_size_ = 0;
  uint64_t zero_buffer_last_used_seq_id_ = 0;
  uint64_t idle_flush_ticks_ = 0;
  dxmt::mutex mutex_;
  dxmt::condition_variable batch_cv_;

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