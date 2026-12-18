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
#include "dxmt_command.hpp"
#include "dxmt_command_clear.hpp"
#include "dxmt_counter.hpp"
#include "dxmt_deptrack.hpp"
#include "dxmt_occlusion_query.hpp"
#include "dxmt_presenter.hpp"
#include "dxmt_residency.hpp"
#include "dxmt_sampler.hpp"
#include "dxmt_scaler.hpp"
#include "dxmt_statistics.hpp"
#include "dxmt_texture.hpp"
#include "log/log.hpp"
#include "rc/util_rc_ptr.hpp"
#include "airconv_public.h"
#include <cassert>
#include <type_traits>

#define DXMT_IMPLEMENT_ME __builtin_unreachable();
#define DXMT_UNREACHABLE __builtin_unreachable();

namespace dxmt {

constexpr size_t kCommandChunkCPUHeapSize = 0x400000;
constexpr size_t kCommandChunkGPUHeapSize = 0x400000;
constexpr size_t kEncodingContextCPUHeapSize = 0x100000;
constexpr size_t kEncodingContextCPUHeapLifetime = 600;

constexpr auto kIntrapassControlBitIgnoreUAVWaW = 1ull << 1;

inline std::size_t
align_forward_adjustment(const void *const ptr, const std::size_t &alignment) noexcept {
  const auto iptr = reinterpret_cast<std::uintptr_t>(ptr);
  const auto aligned = (iptr - 1u + alignment) & -alignment;
  return aligned - iptr;
}

inline void *
ptr_add(const void *const p, const std::uintptr_t &amount) noexcept {
  return reinterpret_cast<void *>(reinterpret_cast<std::uintptr_t>(p) + amount);
}

enum class PipelineStage { Vertex = 0, Pixel = 1, Geometry = 2, Hull = 3, Domain = 4, Compute = 5 };

enum class PipelineKind { Ordinary, Tessellation, Geometry };

constexpr unsigned kStages = 6;
constexpr unsigned kSRVBindings = 128;
constexpr unsigned kUAVBindings = 64;
constexpr unsigned kVertexBufferSlots = 32;
constexpr unsigned kStreamOutputSlots = 4;

struct VertexBufferBinding {
  Rc<Buffer> buffer;
  unsigned offset;
  unsigned stride;
};

struct ConstantBufferBinding {
  Rc<Buffer> buffer;
  unsigned offset;
};

struct SamplerBinding {
  Rc<Sampler> sampler;
};

struct ResourceViewBinding {
  uint64_t viewId;
  Rc<Buffer> buffer;
  Rc<Texture> texture;
  BufferSlice slice;
};

struct UnorderedAccessViewBinding {
  uint64_t viewId;
  Rc<Buffer> buffer;
  Rc<Texture> texture;
  Rc<Counter> counter;
  BufferSlice slice;
};

struct StreamOutputBinding {
  Rc<Buffer> buffer;
  uint64_t offset;
  Rc<Buffer> counter;
};

enum class EncoderType {
  Null,
  Render,
  Compute,
  Blit,
  Clear,
  Resolve,
  Present,
  SpatialUpscale,
  SignalEvent,
  TemporalUpscale,
  WaitForEvent,
  SampleTimestamp,
  Discard,
};

struct EncoderData {
  EncoderType type = EncoderType::Null;
  EncoderData *next = nullptr;
  EncoderId id = 0;
  FenceSet fence_wait;
  FenceSet fence_update;
  EncoderBarrierState barrier_state;
};

struct GSDispatchArgumentsMarshal {
  WMT::Reference<WMT::Buffer> draw_arguments;
  uint64_t draw_arguments_va;
  uint64_t max_object_threadgroups;
  WMT::Buffer dispatch_arguments_buffer;
  uint64_t dispatch_arguments_va;
  uint32_t vertex_count_per_warp;
};

struct TSDispatchArgumentsMarshal {
  WMT::Reference<WMT::Buffer> draw_arguments;
  uint64_t draw_arguments_va;
  uint64_t max_object_threadgroups;
  WMT::Buffer dispatch_arguments_buffer;
  uint64_t dispatch_arguments_va;
  uint32_t control_point_count;
  uint32_t patch_per_group;
};

struct RenderEncoderColorAttachmentData {
  TextureViewRef attachment;
  enum WMTLoadAction load_action = WMTLoadActionDontCare;
  enum WMTStoreAction store_action = WMTStoreActionDontCare;
  uint16_t level = 0;
  uint16_t slice = 0;
  uint32_t depth_plane = 0;
  struct WMTClearColor clear_color = {};
  TextureViewRef resolve_attachment;
  uint16_t resolve_level = 0;
  uint16_t resolve_slice = 0;
  uint32_t resolve_depth_plane = 0;
};

struct RenderEncoderDepthAttachmentData {
  TextureViewRef attachment;
  enum WMTLoadAction load_action = WMTLoadActionDontCare;
  enum WMTStoreAction store_action = WMTStoreActionDontCare;
  uint16_t level = 0;
  uint16_t slice = 0;
  uint32_t depth_plane = 0;
  float clear_depth = 0.0f;
};

struct RenderEncoderStencilAttachmentData {
  TextureViewRef attachment;
  enum WMTLoadAction load_action = WMTLoadActionDontCare;
  enum WMTStoreAction store_action = WMTStoreActionDontCare;
  uint16_t level = 0;
  uint16_t slice = 0;
  uint32_t depth_plane = 0;
  uint8_t clear_stencil = 0;
};

struct RenderEncoderData : EncoderData {
  union {
    RenderEncoderColorAttachmentData colors[8];
  };
  RenderEncoderDepthAttachmentData depth;
  RenderEncoderStencilAttachmentData stencil;
  uint8_t default_raster_sample_count = 0;
  uint16_t render_target_array_length = 0;
  uint32_t render_target_height = 0;
  uint32_t render_target_width = 0;
  std::vector<GSDispatchArgumentsMarshal> gs_arg_marshal_tasks;
  std::vector<TSDispatchArgumentsMarshal> ts_arg_marshal_tasks;
  wmtcmd_render_nop cmd_head = {};
  wmtcmd_base *cmd_tail = nullptr;
  WMT::Buffer allocated_argbuf;
  WMT::Buffer tail_argbuf;
  uint64_t allocated_argbuf_offset = 0;
  uint64_t encoder_id_vertex = 0;
  FenceSet fence_wait_vertex;
  FenceSet fence_update_vertex;
  void *allocated_argbuf_mapping = nullptr;
  uint8_t dsv_planar_flags = 0;
  uint8_t dsv_readonly_flags = 0;
  uint8_t render_target_count = 0;
  bool use_visibility_result = 0;
  bool use_tessellation = 0;
  bool use_geometry = 0;
  bool use_emulated_so = 0;
  bool clobbers_argbuf_bindings = false;
  bool samples_dsv_as_srv = false;
  TileBarrierPSOKey tile_barrier_pso_key = {};
  WMT::RenderPipelineState last_pso = {};
  /* Set when a pipeline finalize yielded no PipelineState (Metal
   * rejected the PSO); draw commands are diverted to scratch until a
   * later finalize binds a valid pipeline and clears this.  Internal
   * SetPSO emissions (e.g. the intrapass tile barrier) must NOT clear
   * it: they bind their own PSO and recover last_pso, which is nil or
   * stale while the app pipeline is invalid. */
  bool pipeline_invalid = 0;
  bool depth_written = false;
  bool stencil_written = false;
  uint8_t color_store_read_mask = 0;
  uint8_t dead_color_store_mask = 0;
  bool depth_store_read = false;
  bool stencil_store_read = false;
  bool dead_depth_store = false;
  bool dead_stencil_store = false;
  uint8_t valid_cb_cache_mask = 0;
  uint8_t valid_res_cache_mask = 0;
  uint16_t valid_bound_offset_mask = 0;
  uint64_t dead_color_requires_resolve_id[8] = {};
  uint64_t folded_resolve_id[8] = {};

  struct StageArgbufCache {
    const void *reflection;
    uint64_t epoch;
    uint64_t final_offset;
    uint8_t kind;
  };
  StageArgbufCache cb_cache[5];
  StageArgbufCache res_cache[5];
  uint64_t bound_argbuf_offset[10];

  explicit RenderEncoderData(uint8_t rt_count) noexcept : EncoderData{}, render_target_count(rt_count) {
    assert(rt_count <= 8);
    for (uint8_t i = 0; i < rt_count; ++i) {
      new (&colors[i]) RenderEncoderColorAttachmentData{};
      dead_color_requires_resolve_id[i] = 0;
      folded_resolve_id[i] = 0;
    }
  }

  ~RenderEncoderData() noexcept {
    for (uint8_t i = 0; i < render_target_count; ++i) {
      colors[i].~RenderEncoderColorAttachmentData();
    }
  }
};

struct ComputeEncoderData : EncoderData {
  wmtcmd_compute_nop cmd_head;
  wmtcmd_base *cmd_tail;
  WMT::Buffer allocated_argbuf;
  WMT::Buffer tail_argbuf;
  uint64_t allocated_argbuf_offset;
  void *allocated_argbuf_mapping;
  bool clobbers_argbuf = false;
};

struct BlitEncoderData : EncoderData {
  wmtcmd_blit_nop cmd_head;
  wmtcmd_base *cmd_tail;
};

struct ClearEncoderData : EncoderData {
  union {
    WMTClearColor color;
    std::pair<float, uint8_t> depth_stencil;
  };
  TextureViewRef attachment;
  unsigned clear_dsv;
  unsigned array_length;
  unsigned width;
  unsigned height;

  ClearEncoderData() {}
};

struct ResolveEncoderData : EncoderData {
  TextureViewRef src;
  TextureViewRef dst;
  WMTStoreAction store_action = WMTStoreActionStoreAndMultisampleResolve;
  bool resolve_store_read = false;
  bool dead_resolve_store = false;
};

struct DiscardTarget {
  TextureAllocation *allocation = nullptr;
  TextureViewKey key{};

  const DiscardTarget *operator->() const noexcept { return this; }
  explicit operator bool() const noexcept { return allocation != nullptr; }
};

struct DiscardEncoderData : EncoderData {
  DiscardTarget attachment;
  unsigned discard_planes;
  bool full_resource;
};

class Presenter;

struct PresentData : EncoderData {
  WMT::Reference<WMT::Texture> backbuffer;
  uint32_t backbuffer_width;
  uint32_t backbuffer_height;
  Rc<Presenter> presenter;
  double after;
  DXMTPresentMetadata metadata;
};

struct SpatialUpscaleData : EncoderData {
  WMT::Reference<WMT::Texture> backbuffer;
  WMT::Reference<WMT::Texture> upscaled;
  Rc<SpatialScaler> scaler;
};

struct SignalEventData : EncoderData {
  WMT::Reference<WMT::Event> event;
  uint64_t value;
};

struct WaitForEventData : EncoderData {
  WMT::Reference<WMT::Event> event;
  uint64_t value;
};

struct SampleTimestampData: EncoderData {
  uint64_t readback_index;
  // TODO: small_vector opt
  std::vector<Rc<TimestampQuery>> queries;
};

struct TemporalUpscaleData : EncoderData {
  WMT::Reference<WMT::Texture> input;
  WMT::Reference<WMT::Texture> output;
  WMT::Reference<WMT::Texture> depth;
  WMT::Reference<WMT::Texture> motion_vector;
  WMT::Reference<WMT::Texture> exposure;
  Rc<TemporalScaler> scaler;
  WMTFXTemporalScalerProps props;
};

template <PipelineKind kind>
constexpr DXMT_RESOURCE_RESIDENCY
GetResidencyMask(PipelineStage type, bool read, bool write) {
  switch (type) {
  case PipelineStage::Vertex:
    if constexpr (kind == PipelineKind::Tessellation)
      return (read ? DXMT_RESOURCE_RESIDENCY_OBJECT_READ : DXMT_RESOURCE_RESIDENCY_NULL) |
             (write ? DXMT_RESOURCE_RESIDENCY_OBJECT_WRITE : DXMT_RESOURCE_RESIDENCY_NULL);
    else if constexpr (kind == PipelineKind::Geometry)
      return (read ? DXMT_RESOURCE_RESIDENCY_OBJECT_GS_READ : DXMT_RESOURCE_RESIDENCY_NULL) |
             (write ? DXMT_RESOURCE_RESIDENCY_OBJECT_GS_WRITE : DXMT_RESOURCE_RESIDENCY_NULL);
    else
      return (read ? DXMT_RESOURCE_RESIDENCY_VERTEX_READ : DXMT_RESOURCE_RESIDENCY_NULL) |
             (write ? DXMT_RESOURCE_RESIDENCY_VERTEX_WRITE : DXMT_RESOURCE_RESIDENCY_NULL);
  case PipelineStage::Pixel:
    return (read ? DXMT_RESOURCE_RESIDENCY_FRAGMENT_READ : DXMT_RESOURCE_RESIDENCY_NULL) |
           (write ? DXMT_RESOURCE_RESIDENCY_FRAGMENT_WRITE : DXMT_RESOURCE_RESIDENCY_NULL);
  case PipelineStage::Hull:
    return (read ? DXMT_RESOURCE_RESIDENCY_OBJECT_READ : DXMT_RESOURCE_RESIDENCY_NULL) |
           (write ? DXMT_RESOURCE_RESIDENCY_OBJECT_WRITE : DXMT_RESOURCE_RESIDENCY_NULL);
  case PipelineStage::Geometry:
    return (read ? DXMT_RESOURCE_RESIDENCY_MESH_GS_READ : DXMT_RESOURCE_RESIDENCY_NULL) |
           (write ? DXMT_RESOURCE_RESIDENCY_MESH_GS_WRITE : DXMT_RESOURCE_RESIDENCY_NULL);
  case PipelineStage::Domain:
    return (read ? DXMT_RESOURCE_RESIDENCY_MESH_READ : DXMT_RESOURCE_RESIDENCY_NULL) |
           (write ? DXMT_RESOURCE_RESIDENCY_MESH_WRITE : DXMT_RESOURCE_RESIDENCY_NULL);
  case PipelineStage::Compute:
    return (read ? DXMT_RESOURCE_RESIDENCY_READ : DXMT_RESOURCE_RESIDENCY_NULL) |
           (write ? DXMT_RESOURCE_RESIDENCY_WRITE : DXMT_RESOURCE_RESIDENCY_NULL);
  }
  DXMT_UNREACHABLE;
}

enum DXMT_ENCODER_LIST_OP {
  DXMT_ENCODER_LIST_OP_SWAP = 0,
  DXMT_ENCODER_LIST_OP_SYNCHRONIZE = 1,
};

class CommandQueue;

struct AllocatedTempBufferSlice {
  WMT::Buffer gpu_buffer;
  uint64_t offset;
  uint64_t gpu_address;
};

class ArgumentEncodingContext {
  friend struct SimpleCommandContext<ArgumentEncodingContext>;
private:
  template <PipelineStage stage> void track(GenericAccessTracker &tracker, int flags);

public:
  template <PipelineStage stage>
  void
  trackBuffer(BufferAllocation *allocation, int flags) {
    retainAllocation(allocation);
    if (allocation->flags().test(BufferAllocationFlag::GpuReadonly))
      return;
    auto &tracker = allocation->fenceTrackers[allocation->currentSuballocation()];
    track<stage>(tracker, flags);
  }

  template<PipelineStage stage>
  TextureView &
  accessTextureView(Rc<Texture> const &texture, uint64_t viewId, int flags, bool mark_non_resolve_read) {
    assert(viewId);
    if (mark_non_resolve_read && (flags & ResourceAccess::Read) && texture->sampleCount() > 1)
      texture->markNonResolveRead();
    auto allocation = texture->current();
    retainAllocation(allocation);
    auto &view = texture->view(viewId, allocation);
    if (unlikely(!pending_discards_.empty()) && (flags & ResourceAccess::Write)) {
      TextureViewKey v = viewId;
      cancelPendingDiscard(allocation, v.array_start, v.array_end, v.mip_start, v.mip_end);
    }
    if (unlikely(!allocation->pendingStores.empty()) && (flags & (ResourceAccess::Read | ResourceAccess::Write))) {
      TextureViewKey v = viewId;
      invalidatePendingStoreOnAccess(allocation, v.array_start, v.array_end, v.mip_start, v.mip_end, 3);
    }
    if (!allocation->flags().test(TextureAllocationFlag::GpuReadonly)) {
      if (likely(allocation->flags().test(TextureAllocationFlag::ShaderReadonly))) {
        track<stage>(allocation->fenceTrackers[0], flags);
      } else {
        TextureViewKey view = viewId;
        for (unsigned slice = view.array_start; slice < view.array_end; slice++) {
          for (unsigned level = view.mip_start; level < view.mip_end; level++) {
            auto &tracker = allocation->fenceTrackers[slice * view.mip_count + level];
            track<stage>(tracker, flags);
          }
        }
      }
    }
    return view;
  }

public:
  template<PipelineStage stage = PipelineStage::Compute>
  std::pair<BufferAllocation *, uint64_t>
  access(Rc<Buffer> const &buffer, unsigned offset, unsigned length, int flags) {
    auto allocation = buffer->current();
    trackBuffer<stage>(allocation, flags);
    return {allocation, allocation->currentSuballocationOffset()};
  }

  template<PipelineStage stage = PipelineStage::Compute>
  std::pair<BufferView const &, uint32_t>
  access(Rc<Buffer> const &buffer, uint64_t viewId, int flags) {
    auto allocation = buffer->current();
    trackBuffer<stage>(allocation, flags);
    auto &view = buffer->view_(viewId, allocation);
    return {view, allocation->currentSuballocationOffset(view.suballocation_texel)};
  }

  template<PipelineStage stage = PipelineStage::Compute>
  WMT::Texture
  access(Rc<Texture> const &texture, unsigned level, unsigned slice, int flags) {
    if ((flags & ResourceAccess::Read) && texture->sampleCount() > 1)
      texture->markNonResolveRead();
    auto allocation = texture->current();
    retainAllocation(allocation);
    if (unlikely(!pending_discards_.empty()) && (flags & ResourceAccess::Write))
      cancelPendingDiscard(allocation, slice, slice + 1, level, level + 1);
    if (unlikely(!allocation->pendingStores.empty()) && (flags & (ResourceAccess::Read | ResourceAccess::Write)))
      invalidatePendingStoreOnAccess(allocation, slice, slice + 1, level, level + 1, 3);
    if (!allocation->flags().test(TextureAllocationFlag::GpuReadonly)) {
      if (likely(allocation->flags().test(TextureAllocationFlag::ShaderReadonly))) {
        track<stage>(allocation->fenceTrackers[0], flags);
      } else {
        auto &tracker = allocation->fenceTrackers[slice * allocation->descriptor->miplevelCount() + level];
        track<stage>(tracker, flags);
      }
    }
    return allocation->texture();
  }

  template<PipelineStage stage = PipelineStage::Compute>
  TextureView &
  access(Rc<Texture> const &texture, uint64_t viewId, int flags) {
    return accessTextureView<stage>(texture, viewId, flags, true);
  }

  template<PipelineStage stage = PipelineStage::Pixel>
  TextureView &
  accessRenderAttachment(Rc<Texture> const &texture, uint64_t viewId, int flags) {
    return accessTextureView<stage>(texture, viewId, flags, false);
  }

  bool
  hasLiveReadInChunk(TextureAllocation *allocation) const noexcept {
    if (!allocation)
      return false;
    for (const auto &tracker : allocation->fenceTrackers) {
      if (tracker.hasSharedSince(chunk_start_encoder_id_))
        return true;
    }
    return false;
  }

  CounterAllocation *getCounterAllocation(Rc<Counter> const &counter);

  template <PipelineStage stage = PipelineStage::Compute>
  std::pair<BufferAllocation *, uint64_t>
  access(Rc<Counter> const &counter, Rc<Buffer> const &buffer_to_synchronize) {
    auto allocation = getCounterAllocation(counter);
    retainAllocation(allocation);
    trackBuffer<stage>(buffer_to_synchronize->current(), ResourceAccess::All);
    return {allocation->buffer(), allocation->offset()};
  }

  template <PipelineStage stage = PipelineStage::Compute>
  std::pair<BufferAllocation *, uint64_t>
  access(Rc<Counter> const &counter) {
    auto allocation = getCounterAllocation(counter);
    retainAllocation(allocation);
    return {allocation->buffer(), allocation->offset()};
  }

  template <PipelineStage stage>
  void
  bindConstantBuffer(unsigned slot, unsigned offset, Rc<Buffer> &&buffer) noexcept {
    unsigned idx = slot + 14 * unsigned(stage);
    auto &entry = cbuf_[idx];
    entry.offset = offset;
    entry.buffer = std::move(buffer);
    cbuf_epoch_[unsigned(stage)]++;
  }

  template <PipelineStage stage>
  void
  bindConstantBufferOffset(unsigned slot, unsigned offset) noexcept {
    unsigned idx = slot + 14 * unsigned(stage);
    auto &entry = cbuf_[idx];
    entry.offset = offset;
    cbuf_epoch_[unsigned(stage)]++;
  }

  template <PipelineStage stage>
  void
  bindSampler(unsigned slot, Rc<Sampler> sampler) noexcept {
    unsigned idx = slot + 16 * unsigned(stage);
    auto &entry = sampler_[idx];
    entry.sampler = std::move(sampler);
    res_epoch_[unsigned(stage)]++;
  }

  template <PipelineStage stage>
  void
  bindBuffer(unsigned slot, Rc<Buffer> &&buffer, uint64_t viewId, BufferSlice slice) noexcept {
    unsigned idx = slot + kSRVBindings * unsigned(stage);
    auto &entry = resview_[idx];
    if (unlikely(entry.texture.ptr() != nullptr))
      entry.texture = nullptr;
    entry.buffer = std::move(buffer);
    entry.viewId = viewId;
    entry.slice = slice;
    res_epoch_[unsigned(stage)]++;
  }

  template <PipelineStage stage>
  void
  bindTexture(unsigned slot, Rc<Texture> &&texture, uint64_t viewId) noexcept {
    if (texture && texture->sampleCount() > 1)
      texture->markNonResolveRead();
    unsigned idx = slot + kSRVBindings * unsigned(stage);
    auto &entry = resview_[idx];
    if (unlikely(entry.buffer.ptr() != nullptr))
      entry.buffer = nullptr;
    entry.texture = std::move(texture);
    entry.viewId = viewId;
    res_epoch_[unsigned(stage)]++;
  }

  template <PipelineStage stage>
  void bindOutputBuffer(unsigned slot, Rc<Buffer> &&buffer, uint64_t viewId, Rc<Counter> &&counter, BufferSlice slice) noexcept;

  template <PipelineStage stage> void bindOutputTexture(unsigned slot, Rc<Texture> &&texture, uint64_t viewId) noexcept;

  void bindStreamOutputBuffer(unsigned slot, unsigned offset, Rc<Buffer> &&buffer, Rc<Buffer> &&counter) {
    auto &entry = so_[slot];
    entry.buffer = std::move(buffer);
    entry.offset = offset;
    entry.counter = std::move(counter);
  }
  
  void bindStreamOutputBufferOffset(unsigned slot, unsigned offset) {
    auto &entry = so_[slot];
    entry.offset = offset;
  }

  void setStreamOutputVerticesPerInstance(uint32_t vertices_per_instance) {
    so_vertices_per_instance_ = vertices_per_instance;
  }

  void
  bindVertexBuffer(unsigned slot, unsigned offset, unsigned stride, Rc<Buffer> &&buffer) {
    auto &entry = vbuf_[slot];
    entry.buffer = std::move(buffer);
    entry.offset = offset;
    entry.stride = stride;
  }

  void
  bindVertexBufferOffset(unsigned slot, unsigned offset, unsigned stride) {
    auto &entry = vbuf_[slot];
    entry.offset = offset;
    entry.stride = stride;
  }

  void
  bindIndexBuffer(Rc<Buffer> &&buffer) {
    ibuf_ = std::move(buffer);
  }

  std::pair<WMT::Buffer, uint64_t>
  currentIndexBuffer() {
    // because of indirect draw, we can't predicate the accessed buffer range
    auto [ibuf_alloc, offset] = access<PipelineStage::Vertex>(ibuf_, 0, ibuf_->length(), ResourceAccess::Read);
    return {ibuf_alloc->buffer(), offset};
  };

  void clearState(bool release_queries = false) {
    vbuf_ = {{}};
    ibuf_ = {};
    cbuf_ = {{}};
    sampler_ = {{}};
    resview_ = {{}};
    om_uav_ = {{}};
    cs_uav_ = {{}};
    so_ = {{}};
    so_vertices_per_instance_ = 0;
    invalidateRenderArgbufBindings();
    if (release_queries) {
      pending_queries_.clear();
      active_visibility_query_count_ = 0;
      deferred_visibility_query_stack_.clear();
      pending_discards_.clear();
    }
  }

  void
  invalidateRenderArgbufBindings() noexcept {
    for (unsigned s = 0; s < kStages; ++s) {
      cbuf_epoch_[s]++;
      res_epoch_[s]++;
    }
  }

  template <PipelineKind kind> void encodeVertexBuffers(uint32_t ia_slot_mask, uint64_t argument_buffer_offset);
  template <PipelineStage stage, PipelineKind kind>
  void encodeConstantBuffers(
      const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *constant_buffers,
      uint64_t argument_buffer_offset
  );
  template <PipelineStage stage, PipelineKind kind>
  void encodeShaderResources(
      const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments,
      uint64_t argument_buffer_offset
  );
  /**
   * Records UAV access tracking for intrapass barriers without re-encoding shader argument buffers.
   */
  template <PipelineStage stage>
  void trackShaderUAVs(
      const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments
  );
  template <PipelineKind kind> void encodeStreamOutputBuffers(uint64_t offset);

  void retainAllocationSlow(Allocation *allocation);

  inline void
  retainAllocation(Allocation *allocation) {
    if (likely(allocation->checkRetained(seq_id_)))
      return;
    retainAllocationSlow(allocation);
  }

  void setResidencySet(ResidencySetTracker *residency_set);

  // returns false if the allocation still needs `useResource`
  bool
  makeResidentInSet(BufferAllocation *allocation) {
    if (!residency_set_ ||
        allocation->flags().any(BufferAllocationFlag::AllocatedOnHeap, BufferAllocationFlag::TransientUpload))
      return false;
    if (likely(allocation->isResidentInCurrentEpoch(residency_set_)))
      return true;
    if (allocation->refreshResidencyEpoch(residency_set_, seq_id_))
      return true;
    return allocation->tryUseResidencySet(residency_set_, allocation->buffer(), allocation->backingLength(), seq_id_);
  }

  bool
  makeResidentInSet(TextureAllocation *allocation) {
    if (!residency_set_ ||
        allocation->flags().any(TextureAllocationFlag::AllocatedOnHeap, TextureAllocationFlag::TransientUpload))
      return false;
    if (likely(allocation->isResidentInCurrentEpoch(residency_set_)))
      return true;
    if (allocation->refreshResidencyEpoch(residency_set_, seq_id_))
      return true;
    return allocation->tryUseResidencySet(residency_set_, allocation->residencyObject(), allocation->estimatedBytes(), seq_id_);
  }

  template <PipelineStage stage, PipelineKind kind>
  void
  makeResident(WMT::Resource resource, DXMT_RESOURCE_RESIDENCY requested) {
    if constexpr (stage == PipelineStage::Compute) {
      auto &cmd = encodeComputeCommand<wmtcmd_compute_useresource>();
      cmd.type = WMTComputeCommandUseResource;
      cmd.resource = resource;
      cmd.usage = GetUsageFromResidencyMask(requested);
    } else {
      auto &cmd = encodeRenderCommand<wmtcmd_render_useresource>();
      cmd.type = WMTRenderCommandUseResource;
      cmd.resource = resource;
      cmd.usage = GetUsageFromResidencyMask(requested);
      cmd.stages = GetStagesFromResidencyMask(requested);
    }
  }
  template <PipelineStage stage, PipelineKind kind>
  void
  makeResident(Counter *counter) {
    auto allocation = getCounterAllocation(counter)->buffer();
    if (makeResidentInSet(allocation))
      return;
    uint64_t encoder_id = currentEncoder()->id;
    DXMT_RESOURCE_RESIDENCY requested = GetResidencyMask<kind>(stage, true, true);
    if (CheckResourceResidency(allocation->residencyState, encoder_id, requested)) {
      makeResident<stage, kind>(allocation->buffer(), requested);
    };
  }
  template <PipelineStage stage, PipelineKind kind>
  void
  makeResident(Buffer *buffer, bool read = true, bool write = false) {
    auto allocation = buffer->current();
    if (makeResidentInSet(allocation))
      return;
    uint64_t encoder_id = currentEncoder()->id;
    DXMT_RESOURCE_RESIDENCY requested = GetResidencyMask<kind>(stage, read, write);
    if (CheckResourceResidency(allocation->residencyState, encoder_id, requested)) {
      makeResident<stage, kind>(allocation->buffer(), requested);
    };
  }
  template <PipelineStage stage, PipelineKind kind>
  void
  makeResident(Buffer *buffer, uint64_t viewId, bool read = true, bool write = false) {
    auto allocation = buffer->current();
    if (makeResidentInSet(allocation))
      return;
    uint64_t encoder_id = currentEncoder()->id;
    DXMT_RESOURCE_RESIDENCY requested = GetResidencyMask<kind>(stage, read, write);
    if (CheckResourceResidency(buffer->residency(viewId, allocation), encoder_id, requested)) {
      makeResident<stage, kind>(buffer->view(viewId, allocation), requested);
    };
  }
  template <PipelineStage stage, PipelineKind kind>
  void
  makeResident(Texture *texture, uint64_t viewId, bool read = true, bool write = false) {
    auto allocation = texture->current();
    if (makeResidentInSet(allocation))
      return;
    uint64_t encoder_id = currentEncoder()->id;
    DXMT_RESOURCE_RESIDENCY requested = GetResidencyMask<kind>(stage, read, write);
    auto &view = texture->view(viewId, allocation);
    if (CheckResourceResidency(view.residency, encoder_id, requested)) {
      makeResident<stage, kind>(view.texture, requested);
    };
  }

  template <typename cmd_struct, typename EncoderT>
  cmd_struct &
  appendCommand(EncoderT *encoder) {
    auto storage = (cmd_struct *)allocate_cpu_heap(sizeof(cmd_struct), 16);
    *storage = {};
    encoder->cmd_tail->next.set(storage);
    encoder->cmd_tail = (wmtcmd_base *)storage;
    storage->next.set(nullptr);
    return *storage;
  }

  template <typename cmd_struct>
  static constexpr bool is_render_draw_command =
      std::disjunction_v<
          std::is_same<cmd_struct, wmtcmd_render_draw>,
          std::is_same<cmd_struct, wmtcmd_render_draw_indexed>,
          std::is_same<cmd_struct, wmtcmd_render_draw_indirect>,
          std::is_same<cmd_struct, wmtcmd_render_draw_indexed_indirect>,
          std::is_same<cmd_struct, wmtcmd_render_draw_meshthreadgroups>,
          std::is_same<cmd_struct, wmtcmd_render_draw_meshthreadgroups_indirect>,
          std::is_same<cmd_struct, wmtcmd_render_dxmt_geometry_draw>,
          std::is_same<cmd_struct, wmtcmd_render_dxmt_geometry_draw_indexed>,
          std::is_same<cmd_struct, wmtcmd_render_dxmt_geometry_draw_indirect>,
          std::is_same<cmd_struct, wmtcmd_render_dxmt_geometry_draw_indexed_indirect>,
          std::is_same<cmd_struct, wmtcmd_render_dxmt_tessellation_mesh_draw>,
          std::is_same<cmd_struct, wmtcmd_render_dxmt_tessellation_mesh_draw_indexed>,
          std::is_same<cmd_struct, wmtcmd_render_dxmt_tessellation_mesh_draw_indirect>,
          std::is_same<cmd_struct, wmtcmd_render_dxmt_tessellation_mesh_draw_indexed_indirect>>;

  template <typename cmd_struct>
  cmd_struct &
  encodeRenderCommand() {
    assert(encoder_current->type == EncoderType::Render);
    auto encoder = static_cast<RenderEncoderData *>(encoder_current);
    if constexpr (is_render_draw_command<cmd_struct>) {
      if (encoder->pipeline_invalid) {
        /* Divert to scratch: allocated but never linked into the
         * command list, so the caller can fill it in harmlessly. */
        auto scratch = (cmd_struct *)allocate_cpu_heap(sizeof(cmd_struct), 16);
        scratch->next.set(nullptr);
        return *scratch;
      }
    }
    auto storage = (cmd_struct *)allocate_cpu_heap(sizeof(cmd_struct), 16);
    encoder->cmd_tail->next.set(storage);
    encoder->cmd_tail = (wmtcmd_base *)storage;
    storage->next.set(nullptr);
    return *storage;
  }

  void
  encodeGSDispatchArgumentsMarshal(
      WMT::Buffer draw_args, uint64_t draw_args_resource_id, uint32_t draw_args_offset, uint32_t vertex_count_per_warp,
      WMT::Buffer dispatch_args, uint64_t dispatch_args_resource_id, uint32_t write_offset, uint64_t max_object_threadgroups
  ) {
    assert(encoder_current->type == EncoderType::Render);
    auto data = static_cast<RenderEncoderData *>(encoder_current);
    data->gs_arg_marshal_tasks.push_back(
        {draw_args, draw_args_resource_id + draw_args_offset, max_object_threadgroups, dispatch_args,
         dispatch_args_resource_id + write_offset, vertex_count_per_warp}
    );
  }

  void
  encodeTSDispatchArgumentsMarshal(
      WMT::Buffer draw_args, uint64_t draw_args_resource_id, uint32_t draw_args_offset, uint32_t control_point_count,
      uint32_t patch_per_group, WMT::Buffer dispatch_args, uint64_t dispatch_args_resource_id, uint32_t write_offset,
      uint64_t max_object_threadgroups
  ) {
    assert(encoder_current->type == EncoderType::Render);
    auto data = static_cast<RenderEncoderData *>(encoder_current);
    data->ts_arg_marshal_tasks.push_back(
        {draw_args, draw_args_resource_id + draw_args_offset, max_object_threadgroups, dispatch_args,
         dispatch_args_resource_id + write_offset, control_point_count, patch_per_group}
    );
  }

  template <typename cmd_struct>
  cmd_struct &
  encodeComputeCommand() {
    assert(encoder_current->type == EncoderType::Compute);
    auto encoder = static_cast<ComputeEncoderData *>(encoder_current);
    if constexpr (std::is_same_v<cmd_struct, wmtcmd_compute_setbuffer> ||
                  std::is_same_v<cmd_struct, wmtcmd_compute_setbytes>) {
      encoder->clobbers_argbuf = true;
      encoder->tail_argbuf = {};
    }
    auto storage = (cmd_struct *)allocate_cpu_heap(sizeof(cmd_struct), 16);
    encoder->cmd_tail->next.set(storage);
    encoder->cmd_tail = (wmtcmd_base *)storage;
    storage->next.set(nullptr);
    return *storage;
  }

  template <typename cmd_struct>
  cmd_struct &
  encodeBlitCommand() {
    assert(encoder_current->type == EncoderType::Blit);
    auto encoder = static_cast<BlitEncoderData *>(encoder_current);
    auto storage = (cmd_struct *)allocate_cpu_heap(sizeof(cmd_struct), 16);
    encoder->cmd_tail->next.set(storage);
    encoder->cmd_tail = (wmtcmd_base *)storage;
    storage->next.set(nullptr);
    return *storage;
  }

  template <typename T, typename... Args>
  T *
  allocate(Args &&...args) {
    return (new (allocate_cpu_heap(sizeof(T), alignof(T))) T(std::forward<Args>(args)...));
  };

  void present(Rc<Texture> &texture, Rc<Presenter> &presenter, double after, DXMTPresentMetadata metadata);

  void upscale(Rc<Texture> &texture, Rc<Texture> &upscaled, Rc<SpatialScaler> &scaler);

  void upscaleTemporal(
      Rc<Texture> &input, Rc<Texture> &output, Rc<Texture> &depth, Rc<Texture> &motion_vector, TextureViewKey mvViewId,
      Rc<Texture> &exposure, Rc<TemporalScaler> &scaler, const WMTFXTemporalScalerProps &props
  );

  void signalEvent(uint64_t value);
  void signalEvent(WMT::Reference<WMT::Event> &&event, uint64_t value);
  void waitEvent(WMT::Reference<WMT::Event> &&event, uint64_t value);

  uint64_t
  nextEncoderId() {
    return encoder_id_++;
  };

  void clearColor(Rc<Texture> &&texture, uint64_t viewId, unsigned arrayLength, WMTClearColor color);
  void clearDepthStencil(
      Rc<Texture> &&texture, uint64_t viewId, unsigned arrayLength, unsigned flag, float depth, uint8_t stencil
  );
  void resolveTexture(Rc<Texture> &&src, TextureViewKey src_view, Rc<Texture> &&dst, TextureViewKey dst_view);

  /**
   * Gives a texture created with deferred pixel-format-view usage (see `Texture::deferPixelFormatView()`) an
   * allocation that has the usage: copies the current allocation into a new one (unless `skip_copy` is true because
   * the caller is about to overwrite/discard the entire texture) and renames. Must be encoded outside any encoder and
   * before the first use of the view that needs it. No-op once promoted.
   */
  void promotePixelFormatView(Rc<Texture> &&texture, bool skip_copy = false);
  void discardTexture(Rc<Texture> &&texture, uint64_t viewId, unsigned planeMask, bool fullResource);
  bool isTextureDiscarded(Rc<Texture> const &texture, uint64_t viewId, unsigned planeBit) const;

  RenderEncoderData *startRenderPass(
      uint8_t dsv_planar_flags, uint8_t dsv_readonly_flags, uint8_t render_target_count, uint64_t argument_buffer_size
  );
  EncoderData *startComputePass(uint64_t argument_buffer_size);
  EncoderData *startBlitPass();

  void endPass();

  constexpr EncoderData *
  currentEncoder() {
    assert(encoder_current);
    return encoder_current;
  }

  constexpr uint64_t
  currentEncoderId() {
    assert(encoder_current);
    return encoder_current->id;
  }

  constexpr RenderEncoderData *
  currentRenderEncoder() {
    assert(encoder_current && encoder_current->type == EncoderType::Render);
    return static_cast<RenderEncoderData *>(encoder_current);
  }

  void *
  allocate_cpu_heap(size_t size, size_t alignment) {
    assert(size < kEncodingContextCPUHeapSize);
    for (;;) {
      std::size_t adjustment = align_forward_adjustment((void *)cpu_buffer_offset_, alignment);
      auto aligned = cpu_buffer_offset_ + adjustment;
      cpu_buffer_offset_ = aligned + size;
      if (unlikely(cpu_buffer_offset_ >= kEncodingContextCPUHeapSize)) {
        current_buffer_chunk_++;
        while (current_buffer_chunk_ >= cpu_buffer_chunks_.size()) {
          cpu_buffer_chunks_.emplace_back();
        }
        auto &chunk = cpu_buffer_chunks_[current_buffer_chunk_];
        chunk.underused_times = 0;
        cpu_buffer_ = chunk.ptr;
        cpu_buffer_offset_ = 0;
        continue;
      }
      return ptr_add(cpu_buffer_, aligned);
    }
  }

  template <typename T, bool ComputeCommandEncoder = false>
  T *
  getMappedArgumentBuffer(size_t offset) {
    void *base = ComputeCommandEncoder
                     ? static_cast<ComputeEncoderData *>(encoder_current)->allocated_argbuf_mapping
                     : static_cast<RenderEncoderData *>(encoder_current)->allocated_argbuf_mapping;
    return base ? reinterpret_cast<T *>(static_cast<char *>(base) + offset) : nullptr;
  }

  template <bool ComputeCommandEncoder = false>
  uint64_t
  getFinalArgumentBufferOffset(size_t offset) {
    if constexpr (ComputeCommandEncoder)
      return static_cast<ComputeEncoderData *>(encoder_current)->allocated_argbuf_offset + offset;
    return static_cast<RenderEncoderData *>(encoder_current)->allocated_argbuf_offset + offset;
  }

  template <bool ComputeCommandEncoder = false>
  WMT::Buffer
  getFinalArgumentBuffer() {
    if constexpr (ComputeCommandEncoder)
      return static_cast<ComputeEncoderData *>(encoder_current)->allocated_argbuf;
    return static_cast<RenderEncoderData *>(encoder_current)->allocated_argbuf;
  }

  std::pair<WMT::Buffer , size_t> allocateTempBuffer(size_t size, size_t alignment);
  
  AllocatedTempBufferSlice allocateTempBuffer1(size_t size, size_t alignment);

  QueryReadbacks flushCommands(WMT::CommandBuffer cmdbuf, uint64_t seqId, uint64_t event_seq_id);

  uint64_t currentSeqId() {return seq_id_;}

  uint64_t currentFrameId() {return frame_id_;}

  CommandQueue& queue() { return queue_;}

  void
  $$setEncodingContext(uint64_t seq_id, uint64_t frame_id);

  void bumpVisibilityResultOffset();
  void beginVisibilityResultQuery(Rc<VisibilityResultQuery> &&query);
  void endVisibilityResultQuery(Rc<VisibilityResultQuery> &&query);
  void
  pushDeferredVisibilityQueries(Rc<VisibilityResultQuery> *list) {
    deferred_visibility_query_stack_.push_back(list);
  }
  void
  popDeferredVisibilityQueries() {
    assert(!deferred_visibility_query_stack_.empty());
    deferred_visibility_query_stack_.pop_back();
  }
  Rc<VisibilityResultQuery>
  currentDeferredVisibilityQuery(uint32_t query_id) {
    assert(!deferred_visibility_query_stack_.empty());
    return deferred_visibility_query_stack_.back()[query_id];
  }

  void sampleTimestamp(Rc<TimestampQuery> &&query);

  void barrierOnQueue(WMT::CommandBuffer cmdbuf) {
    barrier_index_++;
    cmdbuf.encodeSignalEvent(barrier_event_, barrier_index_);
    cmdbuf.encodeWaitForEvent(barrier_event_, barrier_index_);
  };

  void resolveComputePassBarrier();

  void resolveRenderPassBarrier();

  FrameStatistics&
  currentFrameStatistics();

  void
  setCompatibilityFlag(FeatureCompatibility flag) {
    currentFrameStatistics().compatibility_flags.set(flag);
  }

  void
  setIntrapassBarrierControl(uint64_t control_bits) {
    intrapass_barrier_control_bits_ = control_bits;
  }

  ArgumentEncodingContext(CommandQueue &queue, WMT::Device device, InternalCommandLibrary &lib);
  ~ArgumentEncodingContext();

  uint32_t tess_num_output_control_point_element;
  uint32_t tess_threads_per_patch;

private:
  // Declared ahead of the command helpers below, which build their pipelines through this context
  // in their constructors (ClearUAV reaches device_ through getComputePipeline): members start in
  // declaration order, so declared after them it was still uninitialised memory there, and a game
  // could die at start in newComputePipelineStateWithDescriptor on a garbage device.
  WMT::Device device_;

public:
  InternalCommandLibrary &lib;
  EmulatedCommandContext emulated_cmd;
  ClearRTV<ArgumentEncodingContext> clear_rt_cmd;
  DepthStencilBlitContext blit_depth_stencil_cmd;
  ClearUAV<ArgumentEncodingContext> clear_uav_cmd;
  MTLFXMVScaleContext mv_scale_cmd;
  TileBarrierContext tile_barrier_cmd;

private:
  void emitDiscard(TextureAllocation *allocation, TextureViewKey view, unsigned planeMask, bool fullResource);
  void flushPendingDiscards();
  void cancelPendingDiscard(
      TextureAllocation *allocation, unsigned slice_start, unsigned slice_end, unsigned mip_start, unsigned mip_end
  );
  TextureView &accessForResolveSrc(Rc<Texture> const &texture, TextureViewKey viewId, uint64_t resolve_id);
  void recordPendingRenderStores(RenderEncoderData *render);
  void recordPendingResolveStore(TextureAllocation *alloc, TextureViewKey src_view, ResolveEncoderData *resolve);
  void invalidatePendingStoreOnAccess(
      TextureAllocation *allocation, unsigned slice_start, unsigned slice_end, unsigned mip_start, unsigned mip_end,
      unsigned plane_mask
  );
  void markPendingStoreResolved(TextureAllocation *allocation, TextureViewKey src_view, uint64_t resolve_id);
  void downgradePendingStoreOnOverwrite(
      TextureAllocation *allocation, TextureViewKey ov_view, unsigned plane_mask, uint32_t ov_width,
      uint32_t ov_height, uint32_t ov_array_length, bool check_dimensions
  );

  DXMT_ENCODER_LIST_OP checkEncoderRelation(
      EncoderData **encoders, unsigned encoder_count, unsigned former_idx, unsigned latter_idx
  );
  bool hasDataDependency(EncoderData* from, EncoderData* to);
  bool isEncoderSignatureMatched(RenderEncoderData* former, RenderEncoderData* latter);
  RenderEncoderColorAttachmentData *isClearColorSignatureMatched(ClearEncoderData* former, RenderEncoderData* latter);
  RenderEncoderDepthAttachmentData *isClearDepthSignatureMatched(ClearEncoderData* former, RenderEncoderData* latter);
  RenderEncoderStencilAttachmentData *isClearStencilSignatureMatched(ClearEncoderData* former, RenderEncoderData* latter);

  class ResolveSignatureMatchResult {
  public:
    RenderEncoderColorAttachmentData *src{};
    TextureViewRef dst{};
  };
  ResolveSignatureMatchResult isResolveSignatureMatched(RenderEncoderData *former, ResolveEncoderData *latter);

  std::array<VertexBufferBinding, kVertexBufferSlots> vbuf_;
  Rc<Buffer> ibuf_;

  std::array<ConstantBufferBinding, 14 * kStages> cbuf_;
  std::array<SamplerBinding, 16 * kStages> sampler_;
  std::array<ResourceViewBinding, kSRVBindings * kStages> resview_;

  std::array<UnorderedAccessViewBinding, kUAVBindings> om_uav_;
  std::array<UnorderedAccessViewBinding, kUAVBindings> cs_uav_;

  std::array<StreamOutputBinding, kStreamOutputSlots> so_;
  uint32_t so_vertices_per_instance_ = 0;
  std::array<uint64_t, kStages> cbuf_epoch_{};
  std::array<uint64_t, kStages> res_epoch_{};

  struct DummySRVTexture {
    WMT::Reference<WMT::Texture> texture;
    uint64_t gpu_resource_id = 0;
    bool resident = false;
  };
  struct PendingDummyClear {
    WMT::Texture texture;
    bool is_depth = false;
    uint32_t slice_count = 1;
  };
  static constexpr size_t kDummySRVTexTypeCount = 11;
  static constexpr size_t kDummySRVScalarCount = 4;
  std::array<DummySRVTexture, kDummySRVTexTypeCount * kDummySRVScalarCount> dummy_srv_textures_{};
  WMT::Reference<WMT::Buffer> dummy_tbuffer_;
  bool dummy_tbuffer_resident_ = false;
  std::vector<PendingDummyClear> pending_dummy_clears_;

  DummySRVTexture &getDummySRVTexture(uint32_t arg_flags);
  void flushPendingDummyClears(WMT::CommandBuffer cmdbuf);

  WMT::Reference<WMT::SamplerState> dummy_sampler_;
  WMTSamplerInfo dummy_sampler_info_;
  WMT::Reference<WMT::Buffer> dummy_cbuffer_;
  void *dummy_cbuffer_host_;
  WMTBufferInfo dummy_cbuffer_info_;
  bool dummy_cbuffer_resident_ = false;

  struct PendingDiscard {
    TextureAllocation *allocation;
    TextureViewKey view;
    unsigned plane_mask;
    bool full_resource;
  };
  std::vector<PendingDiscard> pending_discards_;

  EncoderData encoder_head = {EncoderType::Null, nullptr, ~0ull};
  EncoderData *encoder_last = &encoder_head;
  EncoderData *encoder_current = nullptr;
  unsigned encoder_count_ = 0;
  
  uint64_t encoder_id_ = kParityLane; // actually important to not start from 0
  EncoderId chunk_start_encoder_id_ = kParityLane;
  uint64_t pending_store_generation_ = 1;
  std::array<WMT::Reference<WMT::Fence>, kParityLane> fence_pool_;
  FenceLocalityCheck fence_locality_;

  uint64_t seq_id_;
  uint64_t frame_id_;

  struct chunk {
    void *ptr;
    size_t underused_times;

    chunk() {
      ptr = malloc(kEncodingContextCPUHeapSize);
      underused_times = 0;
    }
    chunk(const chunk &copy) = delete;
    chunk(chunk &&move) {
      ptr = move.ptr;
      underused_times = move.underused_times;
      move.ptr = nullptr;
    };
    ~chunk() {
      free(ptr);
      ptr = nullptr;
    }
  };
  std::vector<chunk> cpu_buffer_chunks_;
  uint32_t current_buffer_chunk_ = 0;
  void *cpu_buffer_;
  uint64_t cpu_buffer_offset_;

  VisibilityResultOffsetBumpState vro_state_;
  std::vector<Rc<VisibilityResultQuery>> pending_queries_;
  unsigned active_visibility_query_count_ = 0;
  Flags<FeatureCompatibility> compatibility_flag_;
  TimestampQueryState timestamp_state_;
  std::vector<Rc<VisibilityResultQuery> *> deferred_visibility_query_stack_;

  WMT::Reference<WMT::Event> barrier_event_;
  uint64_t barrier_index_ = 0;

  uint64_t intrapass_barrier_control_bits_ = 0;

  CommandQueue& queue_;

  ResidencySetTracker *residency_set_ = nullptr;

  bool encode_labels_ = false;
  WMT::Reference<WMT::String> label_clear_pass_;
  WMT::Reference<WMT::String> label_resolve_pass_;
  WMT::Reference<WMT::String> label_begin_scaler_;
  WMT::Reference<WMT::String> label_end_scaler_;
  WMT::Reference<WMT::String> label_sample_timestamp_;
};

template <>
inline void
ArgumentEncodingContext::bindOutputBuffer<PipelineStage::Compute>(
    unsigned slot, Rc<Buffer> &&buffer, uint64_t viewId, Rc<Counter> &&counter, BufferSlice slice
) noexcept {
  auto &entry = cs_uav_[slot];
  if (unlikely(entry.texture.ptr() != nullptr))
    entry.texture = nullptr;
  entry.buffer = std::move(buffer);
  entry.viewId = viewId;
  entry.counter = std::move(counter);
  entry.slice = slice;
  res_epoch_[unsigned(PipelineStage::Compute)]++;
}
template <>
inline void
ArgumentEncodingContext::bindOutputBuffer<PipelineStage::Pixel>(
    unsigned slot, Rc<Buffer> &&buffer, uint64_t viewId, Rc<Counter> &&counter, BufferSlice slice
) noexcept {
  auto &entry = om_uav_[slot];
  if (unlikely(entry.texture.ptr() != nullptr))
    entry.texture = nullptr;
  entry.buffer = std::move(buffer);
  entry.viewId = viewId;
  entry.counter = std::move(counter);
  entry.slice = slice;
  for (unsigned s = 0; s < unsigned(PipelineStage::Compute); ++s)
    res_epoch_[s]++;
}

template <>
inline void
ArgumentEncodingContext::bindOutputTexture<PipelineStage::Compute>(
    unsigned slot, Rc<Texture> &&texture, uint64_t viewId
) noexcept {
  if (texture && texture->sampleCount() > 1)
    texture->markNonResolveRead();
  auto &entry = cs_uav_[slot];
  if (unlikely(entry.buffer.ptr() != nullptr))
    entry.buffer = nullptr;
  if (unlikely(entry.counter.ptr() != nullptr))
    entry.counter = nullptr;
  entry.texture = std::move(texture);
  entry.viewId = viewId;
  res_epoch_[unsigned(PipelineStage::Compute)]++;
}
template <>
inline void
ArgumentEncodingContext::bindOutputTexture<PipelineStage::Pixel>(
    unsigned slot, Rc<Texture> &&texture, uint64_t viewId
) noexcept {
  if (texture && texture->sampleCount() > 1)
    texture->markNonResolveRead();
  auto &entry = om_uav_[slot];
  if (unlikely(entry.buffer.ptr() != nullptr))
    entry.buffer = nullptr;
  if (unlikely(entry.counter.ptr() != nullptr))
    entry.counter = nullptr;
  entry.texture = std::move(texture);
  entry.viewId = viewId;
  for (unsigned s = 0; s < unsigned(PipelineStage::Compute); ++s)
    res_epoch_[s]++;
}

template <PipelineStage stage>
inline void
ArgumentEncodingContext::track(GenericAccessTracker &tracker, int flags) {
  tracker.clearDiscarded();
  auto current_encoder = currentRenderEncoder();
  auto id = current_encoder->encoder_id_vertex;
  EncoderBarrierState &barrier_state = current_encoder->barrier_state;
  if (flags & ResourceAccess::Write)
    tracker.accessExclusivePreRaster(
        id, current_encoder->fence_wait_vertex, barrier_state, flags & ResourceAccess::UAV
    );
  else
    tracker.accessSharedPreRaster(id, current_encoder->fence_wait_vertex, barrier_state);
}

template <>
inline void
ArgumentEncodingContext::track<PipelineStage::Compute>(GenericAccessTracker &tracker, int flags) {
  tracker.clearDiscarded();
  auto current_encoder = currentEncoder();
  EncoderBarrierState &barrier_state = current_encoder->barrier_state;
  if (flags & ResourceAccess::Write)
    tracker.accessExclusive(
        currentEncoderId(), current_encoder->fence_wait, barrier_state, flags & ResourceAccess::UAV
    );
  else
    tracker.accessShared(currentEncoderId(), current_encoder->fence_wait, barrier_state);
}

template <>
inline void
ArgumentEncodingContext::track<PipelineStage::Pixel>(GenericAccessTracker &tracker, int flags) {
  tracker.clearDiscarded();
  auto current_encoder = currentRenderEncoder();
  EncoderBarrierState &barrier_state = current_encoder->barrier_state;
  if (flags & ResourceAccess::Write)
    tracker.accessExclusiveFragment(
        currentEncoderId(), current_encoder->fence_wait, barrier_state, flags & ResourceAccess::UAV
    );
  else
    tracker.accessSharedFragment(currentEncoderId(), current_encoder->fence_wait, barrier_state);
  return;
}

} // namespace dxmt