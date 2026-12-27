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

#include "dxmt_context.hpp"
#include "Metal.hpp"
#include "dxmt_command_batch.hpp"
#include "dxmt_command_queue.hpp"
#include "dxmt_deptrack.hpp"
#include "dxmt_format.hpp"
#include "dxmt_occlusion_query.hpp"
#include "dxmt_presenter.hpp"
#include "dxmt_render_pass_opt.hpp"
#include "util_env.hpp"
#include "wsi_platform.hpp"
#include <cstdint>
#include <cfloat>

namespace dxmt {

namespace {

bool
ShouldEncodeLabels() {
#ifdef DXMT_DEBUG
  return true;
#else
  auto is_enabled = [](const char *name) {
    auto val = env::getEnvVar(name);
    return !val.empty() && val != "0";
  };
  return is_enabled("MTL_DEBUG_LAYER") || is_enabled("DXMT_DEBUG") || is_enabled("MTL_CAPTURE_ENABLED") ||
         is_enabled("METAL_CAPTURE_ENABLED") || !env::getEnvVar("DXMT_CAPTURE_FRAME").empty();
#endif
}

bool
MsaaDiscardAfterResolveEnabled() {
  static const bool enabled = env::getEnvVar("DXMT_MSAA_DISCARD_AFTER_RESOLVE") == "1";
  return enabled;
}

} // namespace

ArgumentEncodingContext::ArgumentEncodingContext(CommandQueue &queue, WMT::Device device, InternalCommandLibrary &lib) :
    device_(device),
    lib(lib),
    emulated_cmd(device, lib, *this),
    clear_rt_cmd(device, *this),
    blit_depth_stencil_cmd(device, lib, *this),
    clear_uav_cmd(device, *this),
    mv_scale_cmd(device, lib, *this),
    tile_barrier_cmd(device, lib, *this),
    timestamp_state_(device),
    queue_(queue),
    encode_labels_(ShouldEncodeLabels()) {
  dummy_sampler_info_.support_argument_buffers = true;
  dummy_sampler_info_.border_color = WMTSamplerBorderColorTransparentBlack;
  dummy_sampler_info_.compare_function = WMTCompareFunctionNever;
  dummy_sampler_info_.normalized_coords = true;
  dummy_sampler_info_.r_address_mode = WMTSamplerAddressModeClampToEdge;
  dummy_sampler_info_.s_address_mode = WMTSamplerAddressModeClampToEdge;
  dummy_sampler_info_.t_address_mode = WMTSamplerAddressModeClampToEdge;
  // an unbound sampler samples as D3D11's default sampler state, with
  // D3D11_FILTER_MIN_MAG_MIP_LINEAR
  dummy_sampler_info_.min_filter = WMTSamplerMinMagFilterLinear;
  dummy_sampler_info_.mag_filter = WMTSamplerMinMagFilterLinear;
  dummy_sampler_info_.mip_filter = WMTSamplerMipFilterLinear;
  dummy_sampler_info_.lod_min_clamp = 0.0f;
  dummy_sampler_info_.lod_max_clamp = FLT_MAX;
  dummy_sampler_info_.max_anisotroy = 1;
  dummy_sampler_info_.lod_average = false;
  dummy_sampler_ = device.newSamplerState(dummy_sampler_info_);
  dummy_cbuffer_host_ = kStagingBufferPlaced ? wsi::aligned_malloc(65536, DXMT_PAGE_SIZE) : nullptr;
  dummy_cbuffer_info_.length = 65536;
  dummy_cbuffer_info_.memory.set(dummy_cbuffer_host_);
  dummy_cbuffer_info_.options = WMTResourceOptionCPUCacheModeWriteCombined | WMTResourceStorageModeShared |
                                WMTResourceHazardTrackingModeUntracked;
  dummy_cbuffer_ = device.newBuffer(dummy_cbuffer_info_);
  if (void *mapped = dummy_cbuffer_info_.memory.get_accessible_or_null())
    std::memset(mapped, 0, 65536);
  cpu_buffer_chunks_.emplace_back();
  barrier_event_ = device_.newEvent();
  for (unsigned i = 0; i < kParityLane; i++) {
    fence_pool_[i] = device.newFence();
  }
  if (encode_labels_) {
    label_clear_pass_ = WMT::MakeString("ClearPass", WMTUTF8StringEncoding);
    label_resolve_pass_ = WMT::MakeString("ResolvePass", WMTUTF8StringEncoding);
    label_begin_scaler_ = WMT::MakeString("BeginScaler", WMTUTF8StringEncoding);
    label_end_scaler_ = WMT::MakeString("EndScaler", WMTUTF8StringEncoding);
    label_sample_timestamp_ = WMT::MakeString("SampleTimestamp", WMTUTF8StringEncoding);
  }
};

ArgumentEncodingContext::~ArgumentEncodingContext() {
  if (residency_set_) {
    if (dummy_cbuffer_resident_ && dummy_cbuffer_) {
      residency_set_->remove(dummy_cbuffer_, dummy_cbuffer_info_.length);
      dummy_cbuffer_resident_ = false;
    }
    if (dummy_tbuffer_resident_ && dummy_tbuffer_) {
      residency_set_->remove(dummy_tbuffer_, 16);
      dummy_tbuffer_resident_ = false;
    }
    for (auto &entry : dummy_srv_textures_) {
      if (entry.resident && entry.texture) {
        residency_set_->remove(entry.texture, 0);
        entry.resident = false;
      }
    }
  }
  dummy_cbuffer_ = nullptr;
  if (dummy_cbuffer_host_) {
    wsi::aligned_free(dummy_cbuffer_host_);
    dummy_cbuffer_host_ = nullptr;
  }
};

void
ArgumentEncodingContext::setResidencySet(ResidencySetTracker *residency_set) {
  if (residency_set_) {
    if (dummy_cbuffer_resident_ && dummy_cbuffer_) {
      residency_set_->remove(dummy_cbuffer_, dummy_cbuffer_info_.length);
      dummy_cbuffer_resident_ = false;
    }
    if (dummy_tbuffer_resident_ && dummy_tbuffer_) {
      residency_set_->remove(dummy_tbuffer_, 16);
      dummy_tbuffer_resident_ = false;
    }
    for (auto &entry : dummy_srv_textures_) {
      if (entry.resident && entry.texture) {
        residency_set_->remove(entry.texture, 0);
        entry.resident = false;
      }
    }
  }
  residency_set_ = residency_set;
  if (residency_set_) {
    if (dummy_cbuffer_) {
      residency_set_->add(dummy_cbuffer_, dummy_cbuffer_info_.length);
      dummy_cbuffer_resident_ = true;
    }
    if (dummy_tbuffer_) {
      residency_set_->add(dummy_tbuffer_, 16);
      dummy_tbuffer_resident_ = true;
    }
    for (size_t i = 0; i < dummy_srv_textures_.size(); i++) {
      auto &entry = dummy_srv_textures_[i];
      size_t tex_type = i / kDummySRVScalarCount;
      if (entry.texture && tex_type != (MTL_SM50_SHADER_ARGUMENT_TEX_BUFFER >> MTL_SM50_SHADER_ARGUMENT_TEX_TYPE_SHIFT)) {
        residency_set_->add(entry.texture, 0);
        entry.resident = true;
      }
    }
  }
}

ArgumentEncodingContext::DummySRVTexture &
ArgumentEncodingContext::getDummySRVTexture(uint32_t arg_flags) {
  uint32_t tex_type = (arg_flags & MTL_SM50_SHADER_ARGUMENT_TEX_TYPE_MASK) >> MTL_SM50_SHADER_ARGUMENT_TEX_TYPE_SHIFT;
  if (tex_type == 0 || tex_type >= kDummySRVTexTypeCount) {
    if (arg_flags & MTL_SM50_SHADER_ARGUMENT_TBUFFER_OFFSET)
      tex_type = MTL_SM50_SHADER_ARGUMENT_TEX_BUFFER >> MTL_SM50_SHADER_ARGUMENT_TEX_TYPE_SHIFT;
    else if (arg_flags & MTL_SM50_SHADER_ARGUMENT_TEXTURE_ARRAY)
      tex_type = MTL_SM50_SHADER_ARGUMENT_TEX_2D_ARRAY >> MTL_SM50_SHADER_ARGUMENT_TEX_TYPE_SHIFT;
    else
      tex_type = MTL_SM50_SHADER_ARGUMENT_TEX_2D >> MTL_SM50_SHADER_ARGUMENT_TEX_TYPE_SHIFT;
  }
  uint32_t scalar = (arg_flags & MTL_SM50_SHADER_ARGUMENT_TEX_SCALAR_MASK) >> MTL_SM50_SHADER_ARGUMENT_TEX_SCALAR_SHIFT;
  if (scalar >= kDummySRVScalarCount)
    scalar = 0;

  // Match air_signature.hpp to_air_resource_type(): only 2D/2DArray/2DMS/2DMSArray/Cube/CubeArray
  // are legal depth textures in Metal; 1D/1DArray/3D/TextureBuffer fall back to non-depth RGBA8Unorm.
  const bool supports_depth =
      tex_type == 3 || tex_type == 4 || tex_type == 5 || tex_type == 6 || tex_type == 8 || tex_type == 9;
  if (scalar == 3 && !supports_depth)
    scalar = 0;

  DummySRVTexture &entry = dummy_srv_textures_[tex_type * kDummySRVScalarCount + scalar];
  if (entry.texture)
    return entry;

  WMTPixelFormat fmt = WMTPixelFormatRGBA8Unorm;
  switch (scalar) {
  case 1:
    fmt = WMTPixelFormatRGBA8Uint;
    break;
  case 2:
    fmt = WMTPixelFormatRGBA8Sint;
    break;
  case 3:
    fmt = WMTPixelFormatDepth32Float;
    break;
  default:
    fmt = WMTPixelFormatRGBA8Unorm;
    break;
  }

  WMTTextureInfo info{};
  info.pixel_format = fmt;
  info.width = 1;
  info.height = 1;
  info.depth = 1;
  info.array_length = 1;
  info.mipmap_level_count = 1;
  info.sample_count = 1;
  info.usage = WMTTextureUsageShaderRead;
  info.options = WMTResourceStorageModeShared | WMTResourceHazardTrackingModeUntracked;

  bool is_tbuffer = false;
  bool is_msaa = false;
  bool is_depth = (scalar == 3);
  switch (tex_type) {
  case 1:
    info.type = WMTTextureType1D;
    break;
  case 2:
    info.type = WMTTextureType1DArray;
    break;
  case 3:
    info.type = WMTTextureType2D;
    break;
  case 4:
    info.type = WMTTextureType2DArray;
    break;
  case 5:
    info.type = WMTTextureType2DMultisample;
    is_msaa = true;
    break;
  case 6:
    info.type = WMTTextureType2DMultisampleArray;
    is_msaa = true;
    break;
  case 7:
    info.type = WMTTextureType3D;
    break;
  case 8:
    info.type = WMTTextureTypeCube;
    break;
  case 9:
    info.type = WMTTextureTypeCubeArray;
    break;
  case 10:
    info.type = WMTTextureTypeTextureBuffer;
    is_tbuffer = true;
    break;
  default:
    info.type = WMTTextureType2D;
    break;
  }

  if (is_tbuffer) {
    if (!dummy_tbuffer_) {
      WMTBufferInfo buf_info{};
      buf_info.length = 16;
      buf_info.options = WMTResourceStorageModeShared | WMTResourceHazardTrackingModeUntracked;
      dummy_tbuffer_ = device_.newBuffer(buf_info);
      if (buf_info.memory.get_accessible_or_null())
        std::memset(buf_info.memory.get_accessible_or_null(), 0, 16);
      if (residency_set_ && dummy_tbuffer_) {
        residency_set_->add(dummy_tbuffer_, 16);
        dummy_tbuffer_resident_ = true;
      }
    }
    info.width = 4;
    entry.texture = dummy_tbuffer_.newTexture(info, 0, 16);
    entry.gpu_resource_id = info.gpu_resource_id;
    return entry;
  }

  if (is_msaa || is_depth) {
    info.options = WMTResourceStorageModePrivate;
    info.usage = WMTTextureUsage(WMTTextureUsageShaderRead | WMTTextureUsageRenderTarget);
    if (is_msaa)
      info.sample_count = 4;
  }

  entry.texture = device_.newTexture(info);
  entry.gpu_resource_id = info.gpu_resource_id;
  if (residency_set_ && entry.texture) {
    residency_set_->add(entry.texture, 0);
    entry.resident = true;
  }
  if ((is_msaa || is_depth) && entry.texture) {
    uint32_t slice_count = (info.type == WMTTextureTypeCube || info.type == WMTTextureTypeCubeArray) ? 6u : 1u;
    pending_dummy_clears_.push_back({entry.texture, is_depth, slice_count});
  } else if (entry.texture) {
    static constexpr uint32_t zero_pixel = 0;
    const uint32_t slice_count = (info.type == WMTTextureTypeCube || info.type == WMTTextureTypeCubeArray) ? 6u : 1u;
    uint64_t bytes_per_row = 4;
    uint64_t bytes_per_image = 0;
    if (info.type == WMTTextureType1D || info.type == WMTTextureType1DArray) {
      bytes_per_row = 0;
    } else if (info.type == WMTTextureType3D) {
      bytes_per_image = 4;
    }
    for (uint32_t slice = 0; slice < slice_count; ++slice) {
      entry.texture.replaceRegion({0, 0, 0}, {1, 1, 1}, 0, slice, &zero_pixel, bytes_per_row, bytes_per_image);
    }
  }
  return entry;
}

void
ArgumentEncodingContext::flushPendingDummyClears(WMT::CommandBuffer cmdbuf) {
  if (pending_dummy_clears_.empty())
    return;
  for (const auto &pending : pending_dummy_clears_) {
    for (uint32_t slice = 0; slice < pending.slice_count; ++slice) {
      WMTRenderPassInfo info;
      WMT::InitializeRenderPassInfo(info);
      if (pending.is_depth) {
        info.depth.texture = pending.texture;
        info.depth.slice = slice;
        info.depth.clear_depth = 0.0f;
        info.depth.load_action = WMTLoadActionClear;
        info.depth.store_action = WMTStoreActionStore;
      } else {
        info.colors[0].texture = pending.texture;
        info.colors[0].slice = slice;
        info.colors[0].clear_color = {0.0, 0.0, 0.0, 0.0};
        info.colors[0].load_action = WMTLoadActionClear;
        info.colors[0].store_action = WMTStoreActionStore;
      }
      info.render_target_width = 1;
      info.render_target_height = 1;
      auto enc = cmdbuf.renderCommandEncoder(info);
      wmtcmd_render_nop end{};
      end.type = WMTRenderCommandEndEncoding;
      enc.encodeCommands(&end);
    }
  }
  pending_dummy_clears_.clear();
  barrierOnQueue(cmdbuf);
}

template void ArgumentEncodingContext::encodeVertexBuffers<PipelineKind::Ordinary>(uint32_t slot_mask, uint64_t argument_buffer_offset);
template void ArgumentEncodingContext::encodeVertexBuffers<PipelineKind::Tessellation>(uint32_t slot_mask, uint64_t argument_buffer_offset);
template void ArgumentEncodingContext::encodeVertexBuffers<PipelineKind::Geometry>(uint32_t slot_mask, uint64_t argument_buffer_offset);

template <PipelineKind kind>
void
ArgumentEncodingContext::encodeVertexBuffers(uint32_t slot_mask, uint64_t offset) {
  struct VERTEX_BUFFER_ENTRY {
    uint64_t buffer_handle;
    uint32_t stride;
    uint32_t length;
  };
  uint32_t max_slot = 32 - __builtin_clz(slot_mask);

  VERTEX_BUFFER_ENTRY *entries = getMappedArgumentBuffer<VERTEX_BUFFER_ENTRY>(offset);
  if (unlikely(!entries))
    return;

  for (unsigned slot = 0, index = 0; slot < max_slot; slot++) {
    if (!(slot_mask & (1 << slot)))
      continue;
    auto &state = vbuf_[slot];
    auto &buffer = state.buffer;
    if (!buffer.ptr()) {
      entries[index].buffer_handle = 0;
      entries[index].stride = 0;
      entries[index++].length = 0;
      continue;
    }
    auto valid_length = buffer->length() > state.offset ? buffer->length() - state.offset : 0;
    auto [buffer_alloc, buffer_offset] =
        access<PipelineStage::Vertex>(buffer, state.offset, valid_length, ResourceAccess::Read);
    entries[index].buffer_handle = buffer_alloc->gpuAddress() + buffer_offset + state.offset;
    entries[index].stride = state.stride;
    entries[index++].length = valid_length;
    // FIXME: did we intended to use the whole buffer?
    makeResident<PipelineStage::Vertex, kind>(buffer.ptr());
  };
  {
    auto &cmd = encodeRenderCommand<wmtcmd_render_setbufferoffset>();
    cmd.offset = getFinalArgumentBufferOffset(offset);
    cmd.index = SM50_BINDING_INDEX_VERTEX_BUFFER;
    if constexpr (kind == PipelineKind::Geometry || kind == PipelineKind::Tessellation)
      cmd.type = WMTRenderCommandSetObjectBufferOffset;
    else
      cmd.type = WMTRenderCommandSetVertexBufferOffset;
  }
}
struct SO_BUFFER_ENTRY {
  uint64_t buffer_handle;
  uint32_t remaining_bytes;
  uint32_t vertices_per_instance;
};
static_assert(sizeof(SO_BUFFER_ENTRY) == 16);

template <>
void
ArgumentEncodingContext::encodeStreamOutputBuffers<PipelineKind::Ordinary>(uint64_t offset) {

  SO_BUFFER_ENTRY *entries = getMappedArgumentBuffer<SO_BUFFER_ENTRY>(offset);
  if (unlikely(!entries))
    return;

  for (unsigned slot = 0; slot < kStreamOutputSlots; slot++) {
    auto &state = so_[slot];
    auto &buffer = state.buffer;
    if (!buffer.ptr() || state.offset >= buffer->length()) {
      entries[slot].buffer_handle = 0;
      entries[slot].remaining_bytes = 0;
      entries[slot].vertices_per_instance = so_vertices_per_instance_;
      continue;
    }
    auto [buffer_alloc, buffer_offset] = access<PipelineStage::Vertex>(buffer, state.offset, 0, ResourceAccess::Write);
    uint64_t valid_len = buffer->length() - state.offset;
    entries[slot].buffer_handle = buffer_alloc->gpuAddress() + buffer_offset + state.offset;
    entries[slot].remaining_bytes = static_cast<uint32_t>(std::min<uint64_t>(valid_len, UINT32_MAX));
    entries[slot].vertices_per_instance = so_vertices_per_instance_;
    makeResident<PipelineStage::Vertex, PipelineKind::Ordinary>(buffer.ptr(), false, true);
  };
  {
    auto &cmd = encodeRenderCommand<wmtcmd_render_setbufferoffset>();
    cmd.offset = getFinalArgumentBufferOffset(offset);
    cmd.index = SM50_BINDING_INDEX_STREAM_OUTPUT0;
    cmd.type = WMTRenderCommandSetVertexBufferOffset;
  }

  currentRenderEncoder()->use_emulated_so = 1;
}

template <>
void
ArgumentEncodingContext::encodeStreamOutputBuffers<PipelineKind::Tessellation>(uint64_t offset) {
  ERR("unimplemented stream output from tessellation pipeline");
}
template <>
void
ArgumentEncodingContext::encodeStreamOutputBuffers<PipelineKind::Geometry>(uint64_t offset) {
  ERR("unimplemented stream output from geometry pipeline");
}

template void ArgumentEncodingContext::encodeConstantBuffers<PipelineStage::Vertex, PipelineKind::Ordinary>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *constant_buffers,
    uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeConstantBuffers<PipelineStage::Pixel, PipelineKind::Ordinary>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *constant_buffers,
    uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeConstantBuffers<PipelineStage::Vertex, PipelineKind::Tessellation>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *constant_buffers,
    uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeConstantBuffers<PipelineStage::Pixel, PipelineKind::Tessellation>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *constant_buffers,
    uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeConstantBuffers<PipelineStage::Hull, PipelineKind::Tessellation>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *constant_buffers,
    uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeConstantBuffers<PipelineStage::Domain, PipelineKind::Tessellation>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *constant_buffers,
    uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeConstantBuffers<PipelineStage::Compute, PipelineKind::Ordinary>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *constant_buffers,
    uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeConstantBuffers<PipelineStage::Vertex, PipelineKind::Geometry>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *constant_buffers,
    uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeConstantBuffers<PipelineStage::Geometry, PipelineKind::Geometry>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *constant_buffers,
    uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeConstantBuffers<PipelineStage::Pixel, PipelineKind::Geometry>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *constant_buffers,
    uint64_t argument_buffer_offset
);

namespace {

inline void
mixArgHash(uint64_t &h1, uint64_t &h2, uint64_t a, uint64_t b) noexcept {
  h1 = (h1 ^ a ^ (h2 >> 17)) * 0x9e3779b97f4a7c15ull;
  h1 ^= h1 >> 31;
  h2 = (h2 ^ b ^ (h1 >> 23)) * 0xbf58476d1ce4e5b9ull;
  h2 ^= h2 >> 29;
}

template <PipelineStage stage, PipelineKind kind>
constexpr unsigned
argBufCacheSlot() noexcept {
  if constexpr (stage == PipelineStage::Vertex) {
    if constexpr (kind == PipelineKind::Geometry)
      return 2u;
    if constexpr (kind == PipelineKind::Tessellation)
      return 3u;
    return 0u;
  } else if constexpr (stage == PipelineStage::Pixel) {
    return 1u;
  } else if constexpr (stage == PipelineStage::Hull) {
    return 2u;
  } else if constexpr (stage == PipelineStage::Domain) {
    return 4u;
  } else if constexpr (stage == PipelineStage::Geometry) {
    return 4u;
  }
  return 0u;
}

} // namespace

template <PipelineStage stage, PipelineKind kind>
void
ArgumentEncodingContext::encodeConstantBuffers(const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT * constant_buffers, uint64_t offset) {
  if (!reflection)
    return;
  uint64_t *encoded_buffer = getMappedArgumentBuffer<uint64_t, stage == PipelineStage::Compute>(offset);
  if (unlikely(!encoded_buffer))
    return;

  uint64_t h1 = 0x243f6a8885a308d3ull;
  uint64_t h2 = 0x13198a2e03707344ull;
  if (constant_buffers) {
    for (unsigned i = 0; i < reflection->NumConstantBuffers; i++) {
      auto &arg = constant_buffers[i];
      if (arg.Type != SM50BindingType::ConstantBuffer || arg.SM50BindingSlot >= 14)
        continue;
      auto slot = 14 * unsigned(stage) + arg.SM50BindingSlot;
      auto &cbuf = cbuf_[slot];
      if (!cbuf.buffer.ptr()) {
        encoded_buffer[arg.StructurePtrOffset] = dummy_cbuffer_info_.gpu_address;
        mixArgHash(h1, h2, arg.StructurePtrOffset, dummy_cbuffer_info_.gpu_address);
        if (!residency_set_)
          makeResident<stage, kind>(dummy_cbuffer_, GetResidencyMask<kind>(stage, true, false));
        continue;
      }
      const auto &argbuf = cbuf.buffer;
      auto valid_length = argbuf->length() > cbuf.offset ? argbuf->length() - cbuf.offset : 0;
      auto [argbuf_alloc, argbuf_offset] = access<stage>(argbuf, cbuf.offset, valid_length, ResourceAccess::Read);
      const uint64_t addr = argbuf_alloc->gpuAddress() + argbuf_offset + cbuf.offset;
      encoded_buffer[arg.StructurePtrOffset] = addr;
      mixArgHash(h1, h2, arg.StructurePtrOffset, addr);
      makeResident<stage, kind>(argbuf.ptr());
    }
  }

  if constexpr (stage == PipelineStage::Compute) {
    auto &cmd = encodeComputeCommand<wmtcmd_compute_setbufferoffset>();
    cmd.type = WMTComputeCommandSetBufferOffset;
    cmd.offset = getFinalArgumentBufferOffset<true>(offset);
    cmd.index = SM50_BINDING_INDEX_CONSTANT_BUFFER;
  } else {
    auto *render = static_cast<RenderEncoderData *>(encoder_current);
    constexpr unsigned cache_slot = argBufCacheSlot<stage, kind>();
    const uint16_t cache_bit = static_cast<uint16_t>(1u << cache_slot);
    auto &cache = render->last_argbuf_cb[cache_slot];
    if ((render->argbuf_cb_valid_mask & cache_bit) &&
        cache.reflection == reflection && cache.h1 == h1 && cache.h2 == h2) {
      return;
    }
    render->argbuf_cb_valid_mask |= cache_bit;
    cache = {reflection, h1, h2};

    auto &cmd = encodeRenderCommand<wmtcmd_render_setbufferoffset>();
    cmd.offset = getFinalArgumentBufferOffset(offset);
    cmd.index = SM50_BINDING_INDEX_CONSTANT_BUFFER;
    if constexpr (stage == PipelineStage::Vertex) {
      if constexpr (kind == PipelineKind::Geometry)
        cmd.type = WMTRenderCommandSetObjectBufferOffset;
      else if constexpr (kind == PipelineKind::Tessellation) {
        cmd.type = WMTRenderCommandSetObjectBufferOffset;
        cmd.index = SM50_BINDING_INDEX_CONSTANT_BUFFER2;
      } else
        cmd.type = WMTRenderCommandSetVertexBufferOffset;
    } else if constexpr (stage == PipelineStage::Pixel) {
      cmd.type = WMTRenderCommandSetFragmentBufferOffset;
    } else if constexpr (stage == PipelineStage::Hull) {
      cmd.type = WMTRenderCommandSetObjectBufferOffset;
    } else if constexpr (stage == PipelineStage::Domain) {
      cmd.type = WMTRenderCommandSetMeshBufferOffset;
    } else if constexpr (stage == PipelineStage::Geometry) {
      cmd.type = WMTRenderCommandSetMeshBufferOffset;
    } else {
      assert(0 && "Not implemented or unreachable");
    }
  }
};

template void ArgumentEncodingContext::encodeShaderResources<PipelineStage::Vertex, PipelineKind::Ordinary>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments, uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeShaderResources<PipelineStage::Pixel, PipelineKind::Ordinary>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments, uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeShaderResources<PipelineStage::Vertex, PipelineKind::Tessellation>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments, uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeShaderResources<PipelineStage::Pixel, PipelineKind::Tessellation>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments, uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeShaderResources<PipelineStage::Hull, PipelineKind::Tessellation>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments, uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeShaderResources<PipelineStage::Domain, PipelineKind::Tessellation>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments, uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeShaderResources<PipelineStage::Compute, PipelineKind::Ordinary>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments, uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeShaderResources<PipelineStage::Vertex, PipelineKind::Geometry>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments, uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeShaderResources<PipelineStage::Geometry, PipelineKind::Geometry>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments, uint64_t argument_buffer_offset
);
template void ArgumentEncodingContext::encodeShaderResources<PipelineStage::Pixel, PipelineKind::Geometry>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments, uint64_t argument_buffer_offset
);

inline uint64_t
TextureMetadata(uint32_t array_length, float min_lod) {
  return ((uint64_t)array_length << 32) | (uint64_t)std::bit_cast<uint32_t>(min_lod);
}

template <PipelineStage stage, PipelineKind kind, bool encode>
static void
processShaderUAVArgument(
    ArgumentEncodingContext &ctx, const MTL_SM50_SHADER_ARGUMENT &arg,
    const UnorderedAccessViewBinding &uav, uint64_t *encoded_buffer,
    uint64_t *hash_h1 = nullptr, uint64_t *hash_h2 = nullptr
) {
  int access_flags = ((arg.Flags >> 10) & 3) | ResourceAccess::UAV;

  if (arg.Flags & MTL_SM50_SHADER_ARGUMENT_BUFFER) {
    if (uav.buffer.ptr()) {
      auto [uav_alloc, offset] = ctx.access<stage>(uav.buffer, uav.slice.byteOffset, uav.slice.byteLength, access_flags);
      if constexpr (encode) {
        bool read = (arg.Flags >> 10) & 1, write = (arg.Flags >> 10) & 2;
        const uint64_t v0 = uav_alloc->gpuAddress() + offset + uav.slice.byteOffset;
        const uint64_t v1 = uav.slice.byteLength;
        encoded_buffer[arg.StructurePtrOffset] = v0;
        encoded_buffer[arg.StructurePtrOffset + 1] = v1;
        if (hash_h1)
          mixArgHash(*hash_h1, *hash_h2, v0, v1);
        ctx.makeResident<stage, kind>(uav.buffer.ptr(), read, write);
      } else {
        (void)uav_alloc;
        (void)offset;
      }
    } else if constexpr (encode) {
      encoded_buffer[arg.StructurePtrOffset] = 0;
      encoded_buffer[arg.StructurePtrOffset + 1] = 0;
      if (hash_h1)
        mixArgHash(*hash_h1, *hash_h2, 0, 0);
    }
  } else if (arg.Flags & MTL_SM50_SHADER_ARGUMENT_TEXTURE) {
    if (uav.buffer.ptr()) {
      assert(arg.Flags & MTL_SM50_SHADER_ARGUMENT_TBUFFER_OFFSET);
      auto [view, offset] = ctx.access<stage>(uav.buffer, uav.viewId, access_flags);
      if constexpr (encode) {
        bool read = (arg.Flags >> 10) & 1, write = (arg.Flags >> 10) & 2;
        const uint64_t v0 = view.gpu_resource_id;
        const uint64_t v1 = ((uint64_t)uav.slice.elementCount << 32) | (uint64_t)(uav.slice.firstElement + offset);
        encoded_buffer[arg.StructurePtrOffset] = v0;
        encoded_buffer[arg.StructurePtrOffset + 1] = v1;
        if (hash_h1)
          mixArgHash(*hash_h1, *hash_h2, v0, v1);
        ctx.makeResident<stage, kind>(uav.buffer.ptr(), uav.viewId, read, write);
      } else {
        (void)view;
        (void)offset;
      }
    } else if (uav.texture.ptr()) {
      assert(arg.Flags & MTL_SM50_SHADER_ARGUMENT_TEXTURE_MINLOD_CLAMP);
      auto viewIdChecked = uav.texture->checkViewUseArray(uav.viewId, arg.Flags & MTL_SM50_SHADER_ARGUMENT_TEXTURE_ARRAY);
      auto &view = ctx.access<stage>(uav.texture, viewIdChecked, access_flags);
      if (uav.texture->sampleCount() > 1)
        uav.texture->markNonResolveRead();
      ctx.markSamplesDsvAsSrvIfNeeded(view.allocation);
      if constexpr (encode) {
        bool read = (arg.Flags >> 10) & 1, write = (arg.Flags >> 10) & 2;
        const uint64_t v0 = view.gpuResourceID;
        const uint64_t v1 = TextureMetadata(uav.texture->arrayLength(viewIdChecked), 0);
        encoded_buffer[arg.StructurePtrOffset] = v0;
        encoded_buffer[arg.StructurePtrOffset + 1] = v1;
        if (hash_h1)
          mixArgHash(*hash_h1, *hash_h2, v0, v1);
        ctx.makeResident<stage, kind>(uav.texture.ptr(), viewIdChecked, read, write);
      } else {
        (void)view;
      }
    } else if constexpr (encode) {
      encoded_buffer[arg.StructurePtrOffset] = 0;
      encoded_buffer[arg.StructurePtrOffset + 1] = 0;
      if (hash_h1)
        mixArgHash(*hash_h1, *hash_h2, 0, 0);
    }
  }
  if (arg.Flags & MTL_SM50_SHADER_ARGUMENT_UAV_COUNTER) {
    if (uav.counter) {
      auto [counter_alloc, offset] = ctx.access<stage>(uav.counter);
      if constexpr (encode) {
        const uint64_t v2 = counter_alloc->gpuAddress() + offset;
        encoded_buffer[arg.StructurePtrOffset + 2] = v2;
        if (hash_h1)
          mixArgHash(*hash_h1, *hash_h2, v2, arg.StructurePtrOffset + 2);
        ctx.makeResident<stage, kind>(uav.counter.ptr());
      } else {
        (void)counter_alloc;
        (void)offset;
      }
    } else if constexpr (encode) {
      /*
       * potentially cause gpu pagefault, even providing a dummy buffer doesn't improve since the returned
       * counter value is likely to be used as an index to another read/write operation.
       */
      encoded_buffer[arg.StructurePtrOffset + 2] = 0;
      if (hash_h1)
        mixArgHash(*hash_h1, *hash_h2, 0, arg.StructurePtrOffset + 2);
    }
  }
}

template <PipelineStage stage, PipelineKind kind>
void
ArgumentEncodingContext::encodeShaderResources(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments, uint64_t offset
) {
  auto BindingCount = reflection->NumArguments;
  uint64_t *encoded_buffer = getMappedArgumentBuffer<uint64_t, stage == PipelineStage::Compute>(offset);
  if (unlikely(!encoded_buffer))
    return;

  auto &UAVBindingSet = stage == PipelineStage::Compute ? cs_uav_ : om_uav_;
  uint64_t h1 = 0x517cc1b727220a95ull;
  uint64_t h2 = 0x9e3779b97f4a7c15ull;

  for (unsigned i = 0; i < BindingCount; i++) {
    auto &arg = arguments[i];
    switch (arg.Type) {
    case SM50BindingType::ConstantBuffer: {
      DXMT_UNREACHABLE
    }
    case SM50BindingType::Sampler: {
      auto slot = 16 * unsigned(stage) + arg.SM50BindingSlot;
      auto &sampler = sampler_[slot].sampler;
      if (!sampler) {
        const uint64_t v0 = dummy_sampler_info_.gpu_resource_id;
        const uint64_t v2 = (uint64_t)std::bit_cast<uint32_t>(0.0f);
        encoded_buffer[arg.StructurePtrOffset] = v0;
        encoded_buffer[arg.StructurePtrOffset + 1] = v0;
        encoded_buffer[arg.StructurePtrOffset + 2] = v2;
        mixArgHash(h1, h2, v0, v0);
        mixArgHash(h1, h2, v2, arg.StructurePtrOffset);
        break;
      }
      const uint64_t v0 = sampler->sampler_state_handle;
      const uint64_t v1 = sampler->sampler_state_cube_handle;
      const uint64_t v2 = (uint64_t)std::bit_cast<uint32_t>(sampler->lod_bias);
      encoded_buffer[arg.StructurePtrOffset] = v0;
      encoded_buffer[arg.StructurePtrOffset + 1] = v1;
      encoded_buffer[arg.StructurePtrOffset + 2] = v2;
      mixArgHash(h1, h2, v0, v1);
      mixArgHash(h1, h2, v2, arg.StructurePtrOffset);
      break;
    }
    case SM50BindingType::SRV: {
      auto slot = 128 * unsigned(stage) + arg.SM50BindingSlot;
      auto &srv = resview_[slot];

      if (arg.Flags & MTL_SM50_SHADER_ARGUMENT_BUFFER) {
        if (srv.buffer.ptr()) {
          auto [srv_alloc, offset] = access<stage>(srv.buffer, srv.slice.byteOffset, srv.slice.byteLength, ResourceAccess::Read);
          const uint64_t v0 = srv_alloc->gpuAddress() + offset + srv.slice.byteOffset;
          const uint64_t v1 = srv.slice.byteLength;
          encoded_buffer[arg.StructurePtrOffset] = v0;
          encoded_buffer[arg.StructurePtrOffset + 1] = v1;
          mixArgHash(h1, h2, v0, v1);
          makeResident<stage, kind>(srv.buffer.ptr());
        } else {
          encoded_buffer[arg.StructurePtrOffset] = 0;
          encoded_buffer[arg.StructurePtrOffset + 1] = 0;
          mixArgHash(h1, h2, 0, 0);
        }
      } else if (arg.Flags & MTL_SM50_SHADER_ARGUMENT_TEXTURE) {
        if (srv.buffer.ptr()) {
          assert(arg.Flags & MTL_SM50_SHADER_ARGUMENT_TBUFFER_OFFSET);
          auto [view, offset] = access<stage>(srv.buffer, srv.viewId, ResourceAccess::Read);
          const uint64_t v0 = view.gpu_resource_id;
          const uint64_t v1 = ((uint64_t)srv.slice.elementCount << 32) | (uint64_t)(srv.slice.firstElement + offset);
          encoded_buffer[arg.StructurePtrOffset] = v0;
          encoded_buffer[arg.StructurePtrOffset + 1] = v1;
          mixArgHash(h1, h2, v0, v1);
          makeResident<stage, kind>(srv.buffer.ptr(), srv.viewId);
        } else if (srv.texture.ptr()) {
          assert(arg.Flags & MTL_SM50_SHADER_ARGUMENT_TEXTURE_MINLOD_CLAMP);
          auto viewIdChecked = srv.texture->checkViewUseArray(srv.viewId, arg.Flags & MTL_SM50_SHADER_ARGUMENT_TEXTURE_ARRAY);
          auto &view = access<stage>(srv.texture, viewIdChecked, ResourceAccess::Read);
          if (srv.texture->sampleCount() > 1)
            srv.texture->markNonResolveRead();
          markSamplesDsvAsSrvIfNeeded(view.allocation);
          const uint64_t v0 = view.gpuResourceID;
          const uint64_t v1 = TextureMetadata(srv.texture->arrayLength(viewIdChecked), 0);
          encoded_buffer[arg.StructurePtrOffset] = v0;
          encoded_buffer[arg.StructurePtrOffset + 1] = v1;
          mixArgHash(h1, h2, v0, v1);
          makeResident<stage, kind>(srv.texture.ptr(), viewIdChecked);
        } else {
          auto &dummy = getDummySRVTexture(arg.Flags);
          const uint64_t v0 = dummy.gpu_resource_id;
          const uint64_t v1 = (arg.Flags & MTL_SM50_SHADER_ARGUMENT_TBUFFER_OFFSET) ? 0 : TextureMetadata(1, 0.0f);
          encoded_buffer[arg.StructurePtrOffset] = v0;
          encoded_buffer[arg.StructurePtrOffset + 1] = v1;
          mixArgHash(h1, h2, v0, v1);
          if (!residency_set_ && dummy.texture)
            makeResident<stage, kind>(dummy.texture, GetResidencyMask<kind>(stage, true, false));
        }
      }
      if (arg.Flags & MTL_SM50_SHADER_ARGUMENT_UAV_COUNTER) {
        assert(0 && "srv can not have counter associated");
      }
      break;
    }
    case SM50BindingType::UAV: {
      processShaderUAVArgument<stage, kind, true>(
          *this, arg, UAVBindingSet[arg.SM50BindingSlot], encoded_buffer, &h1, &h2
      );
      break;
    }
    }
  }

  if constexpr (stage == PipelineStage::Compute) {
    auto &cmd = encodeComputeCommand<wmtcmd_compute_setbufferoffset>();
    cmd.type = WMTComputeCommandSetBufferOffset;
    cmd.offset = getFinalArgumentBufferOffset<true>(offset);
    cmd.index = SM50_BINDING_INDEX_ARGUMENT_TABLE;
  } else {
    auto *render = static_cast<RenderEncoderData *>(encoder_current);
    constexpr unsigned cache_slot = argBufCacheSlot<stage, kind>();
    const uint16_t cache_bit = static_cast<uint16_t>(1u << cache_slot);
    auto &cache = render->last_argbuf_srv[cache_slot];
    if ((render->argbuf_srv_valid_mask & cache_bit) &&
        cache.reflection == reflection && cache.h1 == h1 && cache.h2 == h2) {
      return;
    }
    render->argbuf_srv_valid_mask |= cache_bit;
    cache = {reflection, h1, h2};

    auto &cmd = encodeRenderCommand<wmtcmd_render_setbufferoffset>();
    cmd.offset = getFinalArgumentBufferOffset(offset);
    cmd.index = SM50_BINDING_INDEX_ARGUMENT_TABLE;
    if constexpr (stage == PipelineStage::Vertex) {
      if constexpr (kind == PipelineKind::Geometry)
        cmd.type = WMTRenderCommandSetObjectBufferOffset;
      else if constexpr (kind == PipelineKind::Tessellation) {
        cmd.type = WMTRenderCommandSetObjectBufferOffset;
        cmd.index = SM50_BINDING_INDEX_ARGUMENT_TABLE2;
      } else
        cmd.type = WMTRenderCommandSetVertexBufferOffset;
    } else if constexpr (stage == PipelineStage::Pixel) {
      cmd.type = WMTRenderCommandSetFragmentBufferOffset;
    } else if constexpr (stage == PipelineStage::Hull) {
      cmd.type = WMTRenderCommandSetObjectBufferOffset;
    } else if constexpr (stage == PipelineStage::Domain) {
      cmd.type = WMTRenderCommandSetMeshBufferOffset;
    } else if constexpr (stage == PipelineStage::Geometry) {
      cmd.type = WMTRenderCommandSetMeshBufferOffset;
    } else {
      assert(0 && "Not implemented or unreachable");
    }
  }
}

template void ArgumentEncodingContext::trackShaderUAVs<PipelineStage::Vertex>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments
);
template void ArgumentEncodingContext::trackShaderUAVs<PipelineStage::Pixel>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments
);
template void ArgumentEncodingContext::trackShaderUAVs<PipelineStage::Hull>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments
);
template void ArgumentEncodingContext::trackShaderUAVs<PipelineStage::Domain>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments
);
template void ArgumentEncodingContext::trackShaderUAVs<PipelineStage::Geometry>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments
);
template void ArgumentEncodingContext::trackShaderUAVs<PipelineStage::Compute>(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments
);

template <PipelineStage stage>
void
ArgumentEncodingContext::trackShaderUAVs(
    const MTL_SHADER_REFLECTION *reflection, const MTL_SM50_SHADER_ARGUMENT *arguments
) {
  auto BindingCount = reflection->NumArguments;
  auto &UAVBindingSet = stage == PipelineStage::Compute ? cs_uav_ : om_uav_;

  for (unsigned i = 0; i < BindingCount; i++) {
    auto &arg = arguments[i];
    if (arg.Type != SM50BindingType::UAV)
      continue;
    processShaderUAVArgument<stage, PipelineKind::Ordinary, false>(
        *this, arg, UAVBindingSet[arg.SM50BindingSlot], nullptr
    );
  }
}

CounterAllocation *
ArgumentEncodingContext::getCounterAllocation(Rc<Counter> const &counter) {
  return queue_.counter_pool.getCurrentAllocation(counter);
}

void
ArgumentEncodingContext::retainAllocationSlow(Allocation* allocation) {
  queue_.Retain(seq_id_, allocation);
}

void
ArgumentEncodingContext::clearColor(Rc<Texture> &&texture, uint64_t viewId, unsigned arrayLength, WMTClearColor color) {
  assert(!encoder_current);
  auto encoder_info = allocate<ClearEncoderData>();
  encoder_info->type = EncoderType::Clear;
  encoder_info->id = nextEncoderId();
  encoder_info->fence_wait = {};
  encoder_info->fence_update = {encoder_info->id};
  encoder_info->clear_dsv = 0;
  encoder_info->color = color;
  SanitizeRTVClearColor(texture->pixelFormat(viewId), encoder_info->color);
  encoder_info->array_length = arrayLength;
  encoder_info->width = texture->width(viewId);
  encoder_info->height = texture->height(viewId);
  encoder_current = encoder_info;

  if (auto *alloc = texture->current()) {
    downgradePendingStoreOnOverwrite(
        alloc, viewId, 1, encoder_info->width, encoder_info->height, arrayLength, true
    );
  }
  encoder_info->attachment = access(texture, viewId, ResourceAccess::Write);

  currentFrameStatistics().clear_pass_count++;

  endPass();
}

void
ArgumentEncodingContext::clearDepthStencil(
    Rc<Texture> &&texture, uint64_t viewId, unsigned arrayLength, unsigned flag, float depth, uint8_t stencil
) {
  assert(!encoder_current);
  auto encoder_info = allocate<ClearEncoderData>();
  encoder_info->type = EncoderType::Clear;
  encoder_info->id = nextEncoderId();
  encoder_info->fence_wait = {};
  encoder_info->fence_update = {encoder_info->id};
  encoder_info->clear_dsv = flag & DepthStencilPlanarFlags(texture->pixelFormat());
  encoder_info->depth_stencil = {depth, stencil};
  encoder_info->array_length = arrayLength;
  encoder_info->width = texture->width(viewId);
  encoder_info->height = texture->height(viewId);
  encoder_current = encoder_info;

  if (auto *alloc = texture->current()) {
    downgradePendingStoreOnOverwrite(
        alloc, viewId, encoder_info->clear_dsv, encoder_info->width, encoder_info->height, arrayLength, true
    );
  }
  encoder_info->attachment = access(texture, viewId, ResourceAccess::Write);

  currentFrameStatistics().clear_pass_count++;
  
  endPass();
}

void
ArgumentEncodingContext::resolveTexture(
    Rc<Texture> &&src, TextureViewKey src_view, Rc<Texture> &&dst, TextureViewKey dst_view
) {
  assert(!encoder_current);
  auto encoder_info = allocate<ResolveEncoderData>();
  encoder_info->type = EncoderType::Resolve;
  encoder_info->id = nextEncoderId();
  encoder_info->fence_wait = {};
  encoder_info->fence_update = {encoder_info->id};
  encoder_current = encoder_info;

  encoder_info->src = accessForResolveSrc(src, src_view, encoder_info->id);
  encoder_info->dst = access(dst, dst_view, ResourceAccess::Write);
  recordPendingResolveStore(encoder_info->src->allocation, src_view, encoder_info);

  endPass();
};

void
ArgumentEncodingContext::promotePixelFormatView(Rc<Texture> &&texture, bool skip_copy) {
  assert(!encoder_current);
  if (!texture->pixelFormatViewPending())
    return;
  auto old_allocation = texture->current();
  if (!old_allocation || (old_allocation->usage() & WMTTextureUsagePixelFormatView)) {
    texture->markPixelFormatViewPromoted();
    return;
  }
  auto flags = old_allocation->flags();
  flags.clr(TextureAllocationFlag::AllocatedOnHeap);
  flags.set(TextureAllocationFlag::PixelFormatView);
  auto new_allocation = texture->allocate(flags);

  if (skip_copy) {
    const size_t n = std::min(old_allocation->fenceTrackers.size(), new_allocation->fenceTrackers.size());
    for (size_t i = 0; i < n; ++i) {
      if (uint8_t planes = old_allocation->fenceTrackers[i].discardedPlanes())
        new_allocation->fenceTrackers[i].markDiscarded(planes);
    }
    texture->rename(std::move(new_allocation));
    texture->markPixelFormatViewPromoted();
    return;
  }

  const size_t n_trackers = std::min(old_allocation->fenceTrackers.size(), new_allocation->fenceTrackers.size());
  std::vector<uint8_t> saved_discarded;
  for (size_t i = 0; i < n_trackers; ++i) {
    if (uint8_t planes = old_allocation->fenceTrackers[i].discardedPlanes()) {
      if (saved_discarded.empty())
        saved_discarded.resize(n_trackers, 0);
      saved_discarded[i] = planes;
    }
  }

  if (texture->sampleCount() > 1)
    texture->markNonResolveRead();
  if (!old_allocation->pendingStores.empty())
    invalidatePendingStoreOnAccess(old_allocation, 0, texture->arrayLength(), 0, texture->miplevelCount(), 3);

  startBlitPass();
  retainAllocation(old_allocation);
  for (auto &tracker : old_allocation->fenceTrackers)
    track<PipelineStage::Compute>(tracker, ResourceAccess::Read);
  auto &cmd = encodeBlitCommand<wmtcmd_blit_copy_texture>();
  cmd.type = WMTBlitCommandCopyTexture;
  cmd.src = old_allocation->texture().handle;
  cmd.dst = new_allocation->texture().handle;
  texture->rename(std::move(new_allocation));
  auto allocation = texture->current();
  retainAllocation(allocation);
  for (auto &tracker : allocation->fenceTrackers)
    track<PipelineStage::Compute>(tracker, ResourceAccess::Write);
  endPass();

  for (size_t i = 0; i < saved_discarded.size(); ++i) {
    if (saved_discarded[i])
      allocation->fenceTrackers[i].markDiscarded(saved_discarded[i]);
  }

  texture->markPixelFormatViewPromoted();
}

void
ArgumentEncodingContext::emitDiscard(
    TextureAllocation *allocation, TextureViewKey view, unsigned planeMask, bool fullResource
) {
  downgradePendingStoreOnOverwrite(allocation, view, planeMask, 0, 0, 0, false);

  for (unsigned slice = view.array_start; slice < view.array_end; slice++) {
    for (unsigned level = view.mip_start; level < view.mip_end; level++) {
      allocation->fenceTrackers[slice * view.mip_count + level].markDiscarded(planeMask);
    }
  }

  retainAllocation(allocation);
  auto encoder_info = allocate<DiscardEncoderData>();
  encoder_info->type = EncoderType::Discard;
  encoder_info->next = nullptr;
  encoder_info->id = ~0ull;
  encoder_info->fence_wait = {};
  encoder_info->fence_update = {};
  encoder_info->attachment = DiscardTarget{allocation, view};
  encoder_info->discard_planes = planeMask;
  encoder_info->full_resource = fullResource;
  encoder_last->next = encoder_info;
  encoder_last = encoder_info;
  encoder_count_++;
}

void
ArgumentEncodingContext::flushPendingDiscards() {
  for (const auto &pending : pending_discards_) {
    emitDiscard(pending.allocation, pending.view, pending.plane_mask, pending.full_resource);
  }
  pending_discards_.clear();
}

void
ArgumentEncodingContext::cancelPendingDiscard(
    TextureAllocation *allocation, unsigned slice_start, unsigned slice_end, unsigned mip_start, unsigned mip_end
) {
  std::erase_if(pending_discards_, [&](const PendingDiscard &d) {
    return d.allocation == allocation &&
           d.view.array_start < slice_end && slice_start < d.view.array_end &&
           d.view.mip_start < mip_end && mip_start < d.view.mip_end;
  });
}

void
ArgumentEncodingContext::discardTexture(
    Rc<Texture> &&texture, uint64_t viewId, unsigned planeMask, bool fullResource
) {
  if (!texture || !viewId || !planeMask)
    return;
  if (texture->textureType() == WMTTextureType3D)
    return;
  auto allocation = texture->current();
  if (!allocation || allocation->mappedMemory != nullptr)
    return;
  if (allocation->flags().test(TextureAllocationFlag::GpuReadonly) ||
      allocation->flags().test(TextureAllocationFlag::ShaderReadonly))
    return;

  TextureViewKey view = viewId;
  if (encoder_current != nullptr) {
    // Keep temporal order [..., active encoder, Discard] without splitting unrelated passes.
    retainAllocation(allocation);
    pending_discards_.push_back({allocation, view, planeMask, fullResource});
    return;
  }
  emitDiscard(allocation, view, planeMask, fullResource);
}

bool
ArgumentEncodingContext::isTextureDiscarded(
    Rc<Texture> const &texture, uint64_t viewId, unsigned planeBit
) const {
  if (!texture || !viewId || !planeBit)
    return false;
  if (texture->textureType() == WMTTextureType3D)
    return false;
  auto allocation = texture->current();
  if (!allocation || allocation->mappedMemory != nullptr)
    return false;
  if (allocation->flags().test(TextureAllocationFlag::GpuReadonly) ||
      allocation->flags().test(TextureAllocationFlag::ShaderReadonly))
    return false;
  TextureViewKey view = viewId;
  if (view.array_start >= view.array_end || view.mip_start >= view.mip_end)
    return false;
  for (unsigned slice = view.array_start; slice < view.array_end; slice++) {
    for (unsigned level = view.mip_start; level < view.mip_end; level++) {
      if (!allocation->fenceTrackers[slice * view.mip_count + level].isDiscarded(planeBit))
        return false;
    }
  }
  return true;
}

void
ArgumentEncodingContext::present(Rc<Texture> &texture, Rc<Presenter> &presenter, double after, DXMTPresentMetadata metadata) {
  assert(!encoder_current);
  auto encoder_info = allocate<PresentData>();
  encoder_info->type = EncoderType::Present;
  encoder_info->id = nextEncoderId();
  encoder_info->fence_wait = {};
  encoder_info->fence_update = {encoder_info->id};
  encoder_info->presenter = presenter;
  encoder_info->after = after;
  encoder_info->metadata = metadata;

  if (texture && texture->sampleCount() > 1)
    texture->markNonResolveRead();
  encoder_current = encoder_info;
  encoder_info->backbuffer = access(texture, texture->fullView, ResourceAccess::Read).texture;
  encoder_info->backbuffer_width = texture->width();
  encoder_info->backbuffer_height = texture->height();
  endPass();
}

void
ArgumentEncodingContext::upscale(Rc<Texture> &texture, Rc<Texture> &upscaled, Rc<SpatialScaler> &scaler) {
  assert(!encoder_current);
  auto encoder_info = allocate<SpatialUpscaleData>();
  encoder_info->type = EncoderType::SpatialUpscale;
  encoder_info->id = nextEncoderId();
  encoder_info->fence_wait = {};
  encoder_info->fence_update = {encoder_info->id};
  encoder_info->scaler = scaler;

  if (texture && texture->sampleCount() > 1)
    texture->markNonResolveRead();
  encoder_current = encoder_info;
  encoder_info->backbuffer = access(texture, texture->fullView, ResourceAccess::Read).texture;
  encoder_info->upscaled = access(upscaled, upscaled->fullView, ResourceAccess::Write).texture;
  endPass();
}

void
ArgumentEncodingContext::upscaleTemporal(
    Rc<Texture> &input, Rc<Texture> &output, Rc<Texture> &depth, Rc<Texture> &motion_vector, TextureViewKey mvViewId,
    Rc<Texture> &exposure, Rc<TemporalScaler> &scaler, const WMTFXTemporalScalerProps &props
) {
  assert(!encoder_current);
  auto encoder_info = allocate<TemporalUpscaleData>();
  encoder_info->type = EncoderType::TemporalUpscale;
  encoder_info->id = nextEncoderId();
  encoder_info->fence_wait = {};
  encoder_info->fence_update = {encoder_info->id};
  encoder_info->scaler = scaler;
  encoder_info->props = props;

  if (input && input->sampleCount() > 1)
    input->markNonResolveRead();
  if (depth && depth->sampleCount() > 1)
    depth->markNonResolveRead();
  if (motion_vector && motion_vector->sampleCount() > 1)
    motion_vector->markNonResolveRead();
  if (exposure && exposure->sampleCount() > 1)
    exposure->markNonResolveRead();
  encoder_current = encoder_info;
  encoder_info->input = access(input, input->fullView, ResourceAccess::Read).texture;
  encoder_info->depth = access(depth, depth->fullView, ResourceAccess::Read).texture;
  encoder_info->motion_vector = access(motion_vector, mvViewId, ResourceAccess::Read).texture;
  encoder_info->output = access(output, output->fullView, ResourceAccess::Write).texture;
  if (exposure) {
    encoder_info->exposure = access(exposure, exposure->fullView, ResourceAccess::Read).texture;
  }
  endPass();
}

void
ArgumentEncodingContext::signalEvent(uint64_t value) {
  assert(!encoder_current);
  auto encoder_info = allocate<SignalEventData>();
  encoder_info->type = EncoderType::SignalEvent;
  encoder_info->id = ~0ull;
  encoder_info->event = queue_.event;
  encoder_info->value = value;

  encoder_current = encoder_info;
  endPass();
}

void
ArgumentEncodingContext::signalEvent(WMT::Reference<WMT::Event> &&event, uint64_t value) {
  assert(!encoder_current);
  ++pending_store_generation_;
  auto encoder_info = allocate<SignalEventData>();
  encoder_info->type = EncoderType::SignalEvent;
  encoder_info->id = ~0ull;
  encoder_info->event = std::move(event);
  encoder_info->value = value;

  encoder_current = encoder_info;
  endPass();
}

void
ArgumentEncodingContext::waitEvent(WMT::Reference<WMT::Event> &&event, uint64_t value) {
  assert(!encoder_current);
  auto encoder_info = allocate<WaitForEventData>();
  encoder_info->type = EncoderType::WaitForEvent;
  encoder_info->id = ~0ull;
  encoder_info->event = std::move(event);
  encoder_info->value = value;

  encoder_current = encoder_info;
  endPass();
}

RenderEncoderData *
ArgumentEncodingContext::startRenderPass(
    uint8_t dsv_planar_flags, uint8_t dsv_readonly_flags, uint8_t render_target_count, uint64_t encoder_argbuf_size
) {
  assert(!encoder_current);
  auto encoder_info = allocate<RenderEncoderData>(render_target_count);
  encoder_info->type = EncoderType::Render;
  encoder_info->encoder_id_vertex = nextEncoderId();
  encoder_info->fence_wait_vertex = {};
  encoder_info->fence_update_vertex = {encoder_info->encoder_id_vertex};
  encoder_info->id = nextEncoderId();
  encoder_info->fence_wait = {};
  encoder_info->fence_update = {encoder_info->id};
  encoder_info->cmd_head.type = WMTRenderCommandNop;
  encoder_info->cmd_head.next.set(0);
  encoder_info->cmd_tail = (wmtcmd_base *)&encoder_info->cmd_head;
  encoder_info->dsv_planar_flags = dsv_planar_flags;
  encoder_info->dsv_readonly_flags = dsv_readonly_flags;
  encoder_info->render_target_count = render_target_count;
  auto [gpu_buffer_contents, gpu_buffer_, offset] = queue_.AllocateArgumentBuffer(seq_id_, encoder_argbuf_size);
  if (unlikely(encoder_argbuf_size > 0 && (!gpu_buffer_ || !gpu_buffer_contents)))
    ERR("startRenderPass: failed to allocate argument buffer of size ", encoder_argbuf_size);
  encoder_info->allocated_argbuf = gpu_buffer_;
  encoder_info->tail_argbuf = gpu_buffer_;
  encoder_info->allocated_argbuf_offset = offset;
  encoder_info->allocated_argbuf_mapping = gpu_buffer_contents;
  encoder_current = encoder_info;

  currentFrameStatistics().render_pass_count++;

  vro_state_.beginEncoder();

  return encoder_info;
}

EncoderData *
ArgumentEncodingContext::startComputePass(uint64_t encoder_argbuf_size) {
  assert(!encoder_current);
  auto encoder_info = allocate<ComputeEncoderData>();
  encoder_info->type = EncoderType::Compute;
  encoder_info->id = nextEncoderId();
  encoder_info->fence_wait = {};
  encoder_info->fence_update = {encoder_info->id};
  encoder_info->cmd_head.type = WMTComputeCommandNop;
  encoder_info->cmd_head.next.set(0);
  encoder_info->cmd_tail = (wmtcmd_base *)&encoder_info->cmd_head;
  auto [gpu_buffer_contents, gpu_buffer_, offset] = queue_.AllocateArgumentBuffer(seq_id_, encoder_argbuf_size);
  if (unlikely(encoder_argbuf_size > 0 && (!gpu_buffer_ || !gpu_buffer_contents)))
    ERR("startComputePass: failed to allocate argument buffer of size ", encoder_argbuf_size);
  encoder_info->allocated_argbuf = gpu_buffer_;
  encoder_info->tail_argbuf = encoder_argbuf_size ? gpu_buffer_ : WMT::Buffer{};
  encoder_info->clobbers_argbuf = (encoder_argbuf_size == 0);
  encoder_info->allocated_argbuf_offset = offset;
  encoder_info->allocated_argbuf_mapping = gpu_buffer_contents;
  encoder_current = encoder_info;

  currentFrameStatistics().compute_pass_count++;

  return encoder_info;
}

EncoderData *
ArgumentEncodingContext::startBlitPass() {
  assert(!encoder_current);
  auto encoder_info = allocate<BlitEncoderData>();
  encoder_info->type = EncoderType::Blit;
  encoder_info->id = nextEncoderId();
  encoder_info->fence_wait = {};
  encoder_info->fence_update = {encoder_info->id};
  encoder_info->cmd_head.type = WMTBlitCommandNop;
  encoder_info->cmd_head.next.set(0);
  encoder_info->cmd_tail = (wmtcmd_base *)&encoder_info->cmd_head;
  encoder_current = encoder_info;

  currentFrameStatistics().blit_pass_count++;

  return encoder_info;
}

void
ArgumentEncodingContext::endPass() {
  assert(encoder_current);
  encoder_last->next = encoder_current;
  encoder_last = encoder_current;

  if (encoder_current->id != ~0ull) {
    if (encoder_current->type == EncoderType::Render) {
      vro_state_.endEncoder();
      auto render_encoder = static_cast<RenderEncoderData *>(encoder_current);

      if (render_encoder->depth.attachment && !(render_encoder->dsv_readonly_flags & 1)) {
        if (render_encoder->depth_written || render_encoder->depth.load_action == WMTLoadActionClear) {
          access<PipelineStage::Pixel>(
              render_encoder->depth.attachment->allocation->descriptor, render_encoder->depth.attachment->key,
              ResourceAccess::Write
          );
        } else {
          render_encoder->depth.store_action = WMTStoreActionDontCare;
        }
      }
      if (render_encoder->stencil.attachment && !(render_encoder->dsv_readonly_flags & 2)) {
        if (render_encoder->stencil_written || render_encoder->stencil.load_action == WMTLoadActionClear) {
          access<PipelineStage::Pixel>(
              render_encoder->stencil.attachment->allocation->descriptor, render_encoder->stencil.attachment->key,
              ResourceAccess::Write
          );
        } else {
          render_encoder->stencil.store_action = WMTStoreActionDontCare;
        }
      }

      render_encoder->fence_wait_vertex =
          fence_locality_.collectAndSimplifyWaits(render_encoder->fence_wait_vertex, render_encoder->encoder_id_vertex);
      encoder_current->fence_wait =
          fence_locality_.collectAndSimplifyWaits(encoder_current->fence_wait, encoder_last->id, true);
      recordPendingRenderStores(render_encoder);
    } else {
      encoder_current->fence_wait =
          fence_locality_.collectAndSimplifyWaits(encoder_current->fence_wait, encoder_last->id);
    }
  }

  encoder_current = nullptr;
  encoder_count_++;
  if (unlikely(!pending_discards_.empty()))
    flushPendingDiscards();
}

TextureView &
ArgumentEncodingContext::accessForResolveSrc(Rc<Texture> const &texture, TextureViewKey viewId, uint64_t resolve_id) {
  assert(viewId);
  if (texture->isDepthStencil())
    texture->markNonResolveRead();
  auto allocation = texture->current();
  retainAllocation(allocation);
  auto &view = texture->view(viewId, allocation);
  if (!allocation->pendingStores.empty())
    markPendingStoreResolved(allocation, viewId, resolve_id);
  if (!allocation->flags().test(TextureAllocationFlag::GpuReadonly)) {
    if (likely(allocation->flags().test(TextureAllocationFlag::ShaderReadonly))) {
      track<PipelineStage::Compute>(allocation->fenceTrackers[0], ResourceAccess::Read);
    } else {
      for (unsigned slice = viewId.array_start; slice < viewId.array_end; slice++) {
        for (unsigned level = viewId.mip_start; level < viewId.mip_end; level++) {
          auto &tracker = allocation->fenceTrackers[slice * viewId.mip_count + level];
          track<PipelineStage::Compute>(tracker, ResourceAccess::Read);
        }
      }
    }
  }
  return view;
}

void
ArgumentEncodingContext::recordPendingRenderStores(RenderEncoderData *render) {
  auto record_att = [&](TextureView *view, WMTStoreAction store_action, uint16_t level, uint16_t slice,
                        uint32_t depth_plane, uint8_t att_index, uint8_t kind) {
    if (!view || store_action != WMTStoreActionStore)
      return;
    if (level != 0 || slice != 0 || depth_plane != 0)
      return;
    auto *alloc = view->allocation;
    if (!alloc || alloc->pendingStores.empty())
      return;
    if (alloc->descriptor->textureType() == WMTTextureType3D)
      return;
    if (alloc->flags().test(TextureAllocationFlag::Shared) ||
        alloc->flags().test(TextureAllocationFlag::GpuReadonly) ||
        alloc->flags().test(TextureAllocationFlag::ShaderReadonly))
      return;
    TextureViewKey key = view->key;
    if (key.mip_end <= key.mip_start || (key.mip_end - key.mip_start) != 1)
      return;
    const unsigned plane_idx = (kind == 2) ? 1u : 0u;
    const uint16_t mip = key.mip_start;
    for (unsigned s = key.array_start; s < key.array_end; ++s) {
      size_t idx = s * key.mip_count + mip;
      if (idx >= alloc->pendingStores.size())
        continue;
      auto &slot = alloc->pendingStores[idx].planes[plane_idx];
      slot.generation = pending_store_generation_;
      slot.requires_resolve_id = 0;
      slot.encoder = render;
      slot.att_key = key;
      slot.width = static_cast<uint16_t>(std::min<uint32_t>(render->render_target_width, UINT16_MAX));
      slot.height = static_cast<uint16_t>(std::min<uint32_t>(render->render_target_height, UINT16_MAX));
      slot.array_length = render->render_target_array_length;
      slot.att_index = att_index;
      slot.kind = kind;
      if (kind == 0)
        alloc->pendingStores[idx].resolve = {};
    }
  };

  for (unsigned i = 0; i < render->render_target_count; ++i) {
    const auto &c = render->colors[i];
    record_att(c.attachment.ptr(), c.store_action, c.level, c.slice, c.depth_plane, static_cast<uint8_t>(i), 0);
  }
  if (render->depth.attachment && !(render->dsv_readonly_flags & 1)) {
    record_att(
        render->depth.attachment.ptr(), render->depth.store_action, render->depth.level, render->depth.slice,
        render->depth.depth_plane, 0, 1
    );
  }
  if (render->stencil.attachment && !(render->dsv_readonly_flags & 2)) {
    record_att(
        render->stencil.attachment.ptr(), render->stencil.store_action, render->stencil.level, render->stencil.slice,
        render->stencil.depth_plane, 0, 2
    );
  }
}

void
ArgumentEncodingContext::recordPendingResolveStore(
    TextureAllocation *alloc, TextureViewKey src_view, ResolveEncoderData *resolve
) {
  if (!alloc || alloc->pendingStores.empty() || !resolve)
    return;
  if (alloc->descriptor->textureType() == WMTTextureType3D)
    return;
  if (alloc->flags().test(TextureAllocationFlag::Shared) ||
      alloc->flags().test(TextureAllocationFlag::GpuReadonly) ||
      alloc->flags().test(TextureAllocationFlag::ShaderReadonly))
    return;
  if (src_view.mip_end <= src_view.mip_start || (src_view.mip_end - src_view.mip_start) != 1)
    return;
  const uint16_t mip = src_view.mip_start;
  const uint16_t w = static_cast<uint16_t>(std::min<uint32_t>(alloc->descriptor->width(src_view), UINT16_MAX));
  const uint16_t h = static_cast<uint16_t>(std::min<uint32_t>(alloc->descriptor->height(src_view), UINT16_MAX));
  for (unsigned s = src_view.array_start; s < src_view.array_end; ++s) {
    size_t idx = s * src_view.mip_count + mip;
    if (idx >= alloc->pendingStores.size())
      continue;
    auto &rslot = alloc->pendingStores[idx].resolve;
    rslot.generation = pending_store_generation_;
    rslot.encoder = resolve;
    rslot.src_key = src_view;
    rslot.width = w;
    rslot.height = h;
  }
}

void
ArgumentEncodingContext::invalidatePendingStoreOnAccess(
    TextureAllocation *allocation, unsigned slice_start, unsigned slice_end, unsigned mip_start, unsigned mip_end,
    unsigned plane_mask
) {
  if (!allocation || allocation->pendingStores.empty() || !plane_mask ||
      allocation->descriptor->textureType() == WMTTextureType3D)
    return;
  const unsigned mip_count = allocation->descriptor->miplevelCount();
  for (unsigned s = slice_start; s < slice_end; ++s) {
    for (unsigned m = mip_start; m < mip_end; ++m) {
      size_t idx = s * mip_count + m;
      if (idx >= allocation->pendingStores.size())
        continue;
      for (unsigned p = 0; p < 2; ++p) {
        if (!(plane_mask & (1u << p)))
          continue;
        auto &slot = allocation->pendingStores[idx].planes[p];
        if (slot.generation == pending_store_generation_ && slot.encoder) {
          if (slot.kind == 0)
            slot.encoder->color_store_read_mask |= (1u << slot.att_index);
          else if (slot.kind == 1)
            slot.encoder->depth_store_read = true;
          else
            slot.encoder->stencil_store_read = true;
        }
        slot.encoder = nullptr;
        slot.generation = 0;
      }
      if (plane_mask & 1) {
        auto &rslot = allocation->pendingStores[idx].resolve;
        if (rslot.generation == pending_store_generation_ && rslot.encoder)
          rslot.encoder->resolve_store_read = true;
        rslot.encoder = nullptr;
        rslot.generation = 0;
      }
    }
  }
}

void
ArgumentEncodingContext::markPendingStoreResolved(
    TextureAllocation *allocation, TextureViewKey src_view, uint64_t resolve_id
) {
  if (!allocation || allocation->pendingStores.empty() ||
      allocation->descriptor->textureType() == WMTTextureType3D)
    return;
  const unsigned mip_count = allocation->descriptor->miplevelCount();
  for (unsigned s = src_view.array_start; s < src_view.array_end; ++s) {
    for (unsigned m = src_view.mip_start; m < src_view.mip_end; ++m) {
      size_t idx = s * mip_count + m;
      if (idx >= allocation->pendingStores.size())
        continue;
      auto &slot = allocation->pendingStores[idx].planes[0];
      if (slot.generation == pending_store_generation_ && slot.encoder) {
        if (slot.kind == 0 && slot.requires_resolve_id == 0 &&
            slot.att_key.mip_start == src_view.mip_start && slot.att_key.mip_end == src_view.mip_end &&
            slot.att_key.array_start == src_view.array_start && slot.att_key.array_end == src_view.array_end) {
          slot.requires_resolve_id = resolve_id;
        } else {
          if (slot.requires_resolve_id != 0 && allocation->descriptor->sampleCount() > 1)
            allocation->descriptor->markNonResolveRead();
          if (slot.kind == 0)
            slot.encoder->color_store_read_mask |= (1u << slot.att_index);
          else if (slot.kind == 1)
            slot.encoder->depth_store_read = true;
          slot.encoder = nullptr;
          slot.generation = 0;
        }
      }
      auto &rslot = allocation->pendingStores[idx].resolve;
      if (rslot.generation == pending_store_generation_ && rslot.encoder)
        rslot.encoder->resolve_store_read = true;
      rslot.encoder = nullptr;
      rslot.generation = 0;
    }
  }
}

void
ArgumentEncodingContext::downgradePendingStoreOnOverwrite(
    TextureAllocation *allocation, TextureViewKey ov_view, unsigned plane_mask, uint32_t ov_width,
    uint32_t ov_height, uint32_t ov_array_length, bool check_dimensions
) {
  if (!allocation || allocation->pendingStores.empty() || !plane_mask ||
      allocation->descriptor->textureType() == WMTTextureType3D)
    return;
  const unsigned mip_count = allocation->descriptor->miplevelCount();
  for (unsigned s = ov_view.array_start; s < ov_view.array_end; ++s) {
    for (unsigned m = ov_view.mip_start; m < ov_view.mip_end; ++m) {
      size_t idx = s * mip_count + m;
      if (idx >= allocation->pendingStores.size())
        continue;
      for (unsigned p = 0; p < 2; ++p) {
        if (!(plane_mask & (1u << p)))
          continue;
        auto &slot = allocation->pendingStores[idx].planes[p];
        if (slot.generation == pending_store_generation_ && slot.encoder) {
          bool covered = ov_view.mip_start <= slot.att_key.mip_start && ov_view.mip_end >= slot.att_key.mip_end &&
                         ov_view.array_start <= slot.att_key.array_start && ov_view.array_end >= slot.att_key.array_end;
          if (covered && check_dimensions) {
            covered = (ov_width >= slot.width && ov_height >= slot.height && ov_array_length == slot.array_length);
          }
          if (covered) {
            if (slot.kind == 0) {
              slot.encoder->dead_color_store_mask |= (1u << slot.att_index);
              slot.encoder->dead_color_requires_resolve_id[slot.att_index] = slot.requires_resolve_id;
            } else if (slot.kind == 1) {
              slot.encoder->dead_depth_store = true;
            } else {
              slot.encoder->dead_stencil_store = true;
            }
          } else {
            if (slot.kind == 0)
              slot.encoder->color_store_read_mask |= (1u << slot.att_index);
            else if (slot.kind == 1)
              slot.encoder->depth_store_read = true;
            else
              slot.encoder->stencil_store_read = true;
          }
        }
        slot.encoder = nullptr;
        slot.generation = 0;
      }
      if (plane_mask & 1) {
        auto &rslot = allocation->pendingStores[idx].resolve;
        if (rslot.generation == pending_store_generation_ && rslot.encoder) {
          bool covered = ov_view.mip_start <= rslot.src_key.mip_start && ov_view.mip_end >= rslot.src_key.mip_end &&
                         ov_view.array_start <= rslot.src_key.array_start && ov_view.array_end >= rslot.src_key.array_end;
          if (covered && check_dimensions) {
            covered = (ov_width >= rslot.width && ov_height >= rslot.height &&
                       (ov_array_length == 0
                            ? (rslot.src_key.array_start == ov_view.array_start)
                            : (ov_view.array_start + ov_array_length >= rslot.src_key.array_end)));
          }
          if (covered) {
            rslot.encoder->dead_resolve_store = true;
          } else {
            rslot.encoder->resolve_store_read = true;
          }
        }
        rslot.encoder = nullptr;
        rslot.generation = 0;
      }
    }
  }
}

std::pair<WMT::Buffer, size_t>
ArgumentEncodingContext::allocateTempBuffer(size_t size, size_t alignment) {
  return queue_.AllocateTempBuffer(seq_id_, size, alignment);
};

AllocatedTempBufferSlice
ArgumentEncodingContext::allocateTempBuffer1(size_t size, size_t alignment) {
  return queue_.AllocateTempBuffer1(seq_id_, size, alignment);
};

void
ArgumentEncodingContext::beginVisibilityResultQuery(Rc<VisibilityResultQuery> &&query) {
  query->begin(seq_id_, vro_state_.getNextReadOffset());
  active_visibility_query_count_++;
  pending_queries_.push_back(std::move(query));
}
void
ArgumentEncodingContext::endVisibilityResultQuery(Rc<VisibilityResultQuery> &&query) {
  query->end(seq_id_, vro_state_.getNextReadOffset());
  assert(active_visibility_query_count_);
  active_visibility_query_count_--;
}
void
ArgumentEncodingContext::bumpVisibilityResultOffset() {
  auto render_encoder = currentRenderEncoder();
  render_encoder->use_visibility_result = render_encoder->use_visibility_result || bool(active_visibility_query_count_);

  uint64_t offset;
  if (vro_state_.tryGetNextWriteOffset(active_visibility_query_count_, offset)) {
    auto &cmd = encodeRenderCommand<wmtcmd_render_setvisibilitymode>();
    cmd.type = WMTRenderCommandSetVisibilityMode;
    if (~offset == 0) {
      cmd.mode = WMTVisibilityResultModeDisabled;
      cmd.offset = 0;
    } else {
      cmd.mode = WMTVisibilityResultModeCounting;
      cmd.offset = offset << 3;
    }
  }
}

FrameStatistics&
ArgumentEncodingContext::currentFrameStatistics() {
  return queue_.statistics.at(frame_id_);
}

void
ArgumentEncodingContext::sampleTimestamp(Rc<TimestampQuery> &&query) {
  assert(!encoder_current);
  if (encoder_last && encoder_last->type == EncoderType::SampleTimestamp) {
    timestamp_state_.coalesceQuery(query.ptr());
    static_cast<SampleTimestampData *>(encoder_last)->queries.push_back(std::move(query));
    return;
  }
  auto encoder_info = allocate<SampleTimestampData>();
  encoder_info->type = EncoderType::SampleTimestamp;
  encoder_info->id = ~0ull;
  encoder_info->readback_index = timestamp_state_.addQuery(query.ptr());
  encoder_info->queries = {};
  encoder_info->queries.push_back(std::move(query));

  encoder_current = encoder_info;
  endPass();
}

void
ArgumentEncodingContext::resolveComputePassBarrier() {
  assert(encoder_current);
  assert(encoder_current->type == EncoderType::Compute);
  auto &barrier_state = encoder_current->barrier_state;
  if (barrier_state.barrierSet & ~intrapass_barrier_control_bits_) {
    auto &cmd = encodeComputeCommand<wmtcmd_compute_memory_barrier>();
    cmd.type = WMTComputeCommandMemoryBarrier;
    cmd.scope = WMTBarrierScopeBuffers | WMTBarrierScopeTextures;
    barrier_state.barrierSet = 0;
  }
}

void
ArgumentEncodingContext::resolveRenderPassBarrier() {
  assert(encoder_current);
  assert(encoder_current->type == EncoderType::Render);
  auto &barrier_state = encoder_current->barrier_state;
  if (barrier_state.barrierPreRasterAfterFragmentSet & ~intrapass_barrier_control_bits_) {
    // TODO(barrier): encoder split
    WARN("A fragment-vertex barrier is omitted");
    barrier_state.barrierSet = 0;
    barrier_state.barrierPreRasterSet = 0;
    barrier_state.barrierFragmentAfterPreRasterSet = 0;
    barrier_state.barrierPreRasterAfterFragmentSet = 0;
    return;
  }
  // Individual barriers
  if (barrier_state.barrierSet & ~intrapass_barrier_control_bits_) {
    tile_barrier_cmd.dispatch();
    barrier_state.barrierSet = 0;
    auto *render = static_cast<RenderEncoderData *>(encoder_current);
    render->argbuf_cb_valid_mask = 0;
    render->argbuf_srv_valid_mask = 0;
  }
  if (barrier_state.barrierPreRasterSet & ~intrapass_barrier_control_bits_) {
    auto &cmd = encodeRenderCommand<wmtcmd_render_memory_barrier>();
    cmd.type = WMTRenderCommandMemoryBarrier;
    cmd.scope = WMTBarrierScopeBuffers | WMTBarrierScopeTextures;
    cmd.stages_before = WMTRenderStagePreRaster;
    cmd.stages_after = WMTRenderStagePreRaster;
    barrier_state.barrierPreRasterSet = 0;
  }
  if (barrier_state.barrierFragmentAfterPreRasterSet & ~intrapass_barrier_control_bits_) {
    auto &cmd = encodeRenderCommand<wmtcmd_render_memory_barrier>();
    cmd.type = WMTRenderCommandMemoryBarrier;
    cmd.scope = WMTBarrierScopeBuffers | WMTBarrierScopeTextures;
    cmd.stages_before = WMTRenderStageFragment;
    cmd.stages_after = WMTRenderStagePreRaster;
    barrier_state.barrierFragmentAfterPreRasterSet = 0;
  }
}

void
ArgumentEncodingContext::$$setEncodingContext(uint64_t seq_id, uint64_t frame_id, AllocationRefTracking *ref_tracker) {
  current_buffer_chunk_ = 0;
  cpu_buffer_ = cpu_buffer_chunks_[current_buffer_chunk_].ptr;
  cpu_buffer_offset_ = 0;
  seq_id_ = seq_id;
  frame_id_ = frame_id;
  current_ref_tracker_ = ref_tracker;
  chunk_start_encoder_id_ = encoder_id_;
  ++pending_store_generation_;
}

constexpr unsigned kEncoderOptimizerThreshold = 64;

QueryReadbacks
ArgumentEncodingContext::flushCommands(WMT::CommandBuffer cmdbuf, uint64_t seqId, uint64_t event_seq_id) {
  assert(!encoder_current);
  if (unlikely(!pending_discards_.empty()))
    flushPendingDiscards();
  flushPendingDummyClears(cmdbuf);

  unsigned encoder_count = encoder_count_;
  unsigned encoder_index = 0;
  EncoderData **encoders =
      reinterpret_cast<EncoderData **>(allocate_cpu_heap(sizeof(EncoderData *) * encoder_count, alignof(EncoderData *))
      );

  {
    EncoderData *current = encoder_head.next;
    while (current) {
      encoders[encoder_index++] = current;
      current = current->next;
    }
    assert(encoder_index == encoder_count);
  }

  if (encoder_count > 1) {
    unsigned j, i;
    for (j = encoder_count - 2; j != ~0u; j--) {
      // TODO(fences): we don't actively move encoders other than clear and render
      if (encoders[j]->type != EncoderType::Clear && encoders[j]->type != EncoderType::Render)
        continue;
      for (i = j + 1; i < encoder_count; i++) {
        if (encoders[i]->type == EncoderType::Null)
          continue;
        if (checkEncoderRelation(encoders, encoder_count, j, i) == DXMT_ENCODER_LIST_OP_SYNCHRONIZE)
          break;
      }
      unsigned cur = j;
      unsigned next = i;
      while (encoders[cur]->type == EncoderType::Null && next < encoder_count &&
             encoders[next]->type == EncoderType::Render) {
        cur = next;
        for (next = cur + 1; next < encoder_count; next++) {
          if (encoders[next]->type == EncoderType::Null)
            continue;
          if (checkEncoderRelation(encoders, encoder_count, cur, next) == DXMT_ENCODER_LIST_OP_SYNCHRONIZE)
            break;
        }
      }
    }
  }

  for (unsigned idx = 0; idx < encoder_count; idx++) {
    if (encoders[idx]->type == EncoderType::Resolve) {
      auto *res = static_cast<ResolveEncoderData *>(encoders[idx]);
      if (res->dead_resolve_store && !res->resolve_store_read)
        res->store_action = DowngradeStoreActionOnClear(res->store_action);
      continue;
    }
    if (encoders[idx]->type != EncoderType::Render)
      continue;
    auto *r = static_cast<RenderEncoderData *>(encoders[idx]);
    for (unsigned c = 0; c < r->render_target_count; ++c) {
      if ((r->dead_color_store_mask & (1u << c)) && !(r->color_store_read_mask & (1u << c))) {
        if (r->dead_color_requires_resolve_id[c] == 0 ||
            r->folded_resolve_id[c] == r->dead_color_requires_resolve_id[c]) {
          r->colors[c].store_action = DowngradeStoreActionOnClear(r->colors[c].store_action);
        }
      }
    }
    if (r->dead_depth_store && !r->depth_store_read && !(r->dsv_readonly_flags & 1))
      r->depth.store_action = DowngradeStoreActionOnClear(r->depth.store_action);
    if (r->dead_stencil_store && !r->stencil_store_read && !(r->dsv_readonly_flags & 2))
      r->stencil.store_action = DowngradeStoreActionOnClear(r->stencil.store_action);
  }

  // Pass 1: latch ever_non_resolve_read for any MSAA LoadActionLoad, same-chunk reader,
  // surviving standalone Resolve, or Render followed by SignalEvent + later dependent access.
  unsigned last_signal_event = 0;
  bool has_signal_event = false;
  for (unsigned idx = 0; idx < encoder_count; idx++) {
    if (encoders[idx]->type == EncoderType::SignalEvent) {
      last_signal_event = idx;
      has_signal_event = true;
    }
  }
  for (unsigned idx = 0; idx < encoder_count; idx++) {
    if (encoders[idx]->type == EncoderType::Resolve) {
      auto *res = static_cast<ResolveEncoderData *>(encoders[idx]);
      if (res->src && res->src->allocation->descriptor->sampleCount() > 1)
        res->src->allocation->descriptor->markNonResolveRead();
      continue;
    }
    if (encoders[idx]->type != EncoderType::Render)
      continue;
    auto *r = static_cast<RenderEncoderData *>(encoders[idx]);
    bool has_msaa_att = false;
    for (unsigned c = 0; c < r->render_target_count; ++c) {
      auto &att = r->colors[c];
      if (!att.attachment)
        continue;
      auto *tex = att.attachment->allocation->descriptor;
      if (tex->sampleCount() <= 1)
        continue;
      has_msaa_att = true;
      if (att.load_action == WMTLoadActionLoad || (r->color_store_read_mask & (1u << c)))
        tex->markNonResolveRead();
    }
    if (r->depth.attachment) {
      auto *tex = r->depth.attachment->allocation->descriptor;
      if (tex->sampleCount() > 1) {
        has_msaa_att = true;
        if (r->depth.load_action == WMTLoadActionLoad || r->depth_store_read)
          tex->markNonResolveRead();
      }
    }
    if (r->stencil.attachment) {
      auto *tex = r->stencil.attachment->allocation->descriptor;
      if (tex->sampleCount() > 1) {
        has_msaa_att = true;
        if (r->stencil.load_action == WMTLoadActionLoad || r->stencil_store_read)
          tex->markNonResolveRead();
      }
    }
    if (has_msaa_att && has_signal_event && idx < last_signal_event) {
      unsigned sig_idx = idx + 1;
      while (sig_idx <= last_signal_event && encoders[sig_idx]->type != EncoderType::SignalEvent)
        ++sig_idx;
      bool later_dep = false;
      for (unsigned later = sig_idx + 1; later < encoder_count; ++later) {
        if (encoders[later]->type == EncoderType::Null)
          continue;
        if (hasDataDependency(encoders[later], r)) {
          later_dep = true;
          break;
        }
      }
      if (later_dep) {
        for (unsigned c = 0; c < r->render_target_count; ++c) {
          if (r->colors[c].attachment) {
            auto *tex = r->colors[c].attachment->allocation->descriptor;
            if (tex->sampleCount() > 1)
              tex->markNonResolveRead();
          }
        }
        if (r->depth.attachment && r->depth.attachment->allocation->descriptor->sampleCount() > 1)
          r->depth.attachment->allocation->descriptor->markNonResolveRead();
        if (r->stencil.attachment && r->stencil.attachment->allocation->descriptor->sampleCount() > 1)
          r->stencil.attachment->allocation->descriptor->markNonResolveRead();
      }
    }
  }

  // Pass 2: speculative MSAA store-action downgrades.
  const bool msaa_discard_after_resolve = MsaaDiscardAfterResolveEnabled();
  for (unsigned idx = 0; idx < encoder_count; idx++) {
    if (encoders[idx]->type != EncoderType::Render)
      continue;
    auto *r = static_cast<RenderEncoderData *>(encoders[idx]);
    bool has_folded_msaa_color_resolve = false;
    bool has_unresolved_msaa_color_store = false;
    for (unsigned c = 0; c < r->render_target_count; ++c) {
      auto &att = r->colors[c];
      if (!att.attachment)
        continue;
      auto *alloc = att.attachment->allocation;
      auto *tex = alloc->descriptor;
      if (tex->sampleCount() <= 1)
        continue;
      if (alloc->flags().test(TextureAllocationFlag::Shared)) {
        if (att.store_action == WMTStoreActionStore)
          has_unresolved_msaa_color_store = true;
        continue;
      }
      const bool loaded_clean =
          att.load_action == WMTLoadActionClear || att.load_action == WMTLoadActionDontCare;
      const bool no_same_chunk_reader = !(r->color_store_read_mask & (1u << c));
      const bool is_resolve = att.store_action == WMTStoreActionStoreAndMultisampleResolve ||
                              att.store_action == WMTStoreActionMultisampleResolve;
      if (is_resolve) {
        if (loaded_clean && no_same_chunk_reader && tex->arrayLength() == 1 && !tex->everNonResolveRead()) {
          uint32_t streak = tex->incrementClearResolveStreak(frame_id_);
          if (msaa_discard_after_resolve &&
              att.store_action == WMTStoreActionStoreAndMultisampleResolve &&
              streak >= 4) {
            att.store_action = WMTStoreActionMultisampleResolve;
          }
          if (r->folded_resolve_id[c] != 0 || att.resolve_attachment)
            has_folded_msaa_color_resolve = true;
        } else {
          tex->resetClearResolveStreak();
          if (att.store_action == WMTStoreActionStoreAndMultisampleResolve)
            has_unresolved_msaa_color_store = true;
        }
      } else if (att.store_action == WMTStoreActionStore) {
        tex->resetClearResolveStreak();
        has_unresolved_msaa_color_store = true;
      }
    }

    Texture *dsv_tex = nullptr;
    TextureAllocation *dsv_alloc = nullptr;
    if (r->depth.attachment) {
      dsv_alloc = r->depth.attachment->allocation;
      dsv_tex = dsv_alloc->descriptor;
    } else if (r->stencil.attachment) {
      dsv_alloc = r->stencil.attachment->allocation;
      dsv_tex = dsv_alloc->descriptor;
    }
    if (dsv_tex && dsv_tex->sampleCount() > 1 && dsv_tex->isDepthStencil() &&
        !dsv_tex->hasSrvBindFlag() && !dsv_tex->hasUavBindFlag() &&
        !dsv_alloc->flags().test(TextureAllocationFlag::Shared) &&
        !dsv_tex->everNonResolveRead()) {
      const bool depth_active = r->depth.attachment && !(r->dsv_readonly_flags & 1);
      const bool stencil_active = r->stencil.attachment && !(r->dsv_readonly_flags & 2);
      const bool depth_ok = !depth_active ||
          ((r->depth.load_action == WMTLoadActionClear || r->depth.load_action == WMTLoadActionDontCare) &&
           !r->depth_store_read);
      const bool stencil_ok = !stencil_active ||
          ((r->stencil.load_action == WMTLoadActionClear || r->stencil.load_action == WMTLoadActionDontCare) &&
           !r->stencil_store_read);
      if ((depth_active || stencil_active) && depth_ok && stencil_ok &&
          dsv_tex->arrayLength() == 1 && has_folded_msaa_color_resolve && !has_unresolved_msaa_color_store) {
        uint32_t streak = dsv_tex->incrementClearResolveStreak(frame_id_);
        if (msaa_discard_after_resolve && streak >= 4) {
          if (depth_active && r->depth.store_action == WMTStoreActionStore)
            r->depth.store_action = WMTStoreActionDontCare;
          if (stencil_active && r->stencil.store_action == WMTStoreActionStore)
            r->stencil.store_action = WMTStoreActionDontCare;
        }
      } else if (depth_active || stencil_active) {
        dsv_tex->resetClearResolveStreak();
      }
    }
  }

  if (encoder_count > 1) {
    EncoderData *prev = nullptr;
    for (unsigned idx = 0; idx < encoder_count; idx++) {
      EncoderData *cur = encoders[idx];
      if (cur->type == EncoderType::Null)
        continue;
      if (prev && prev->type == cur->type) {
        const bool dep = hasDataDependency(cur, prev);
        if (cur->type == EncoderType::Blit && !dep) {
          auto b0 = static_cast<BlitEncoderData *>(prev);
          auto b1 = static_cast<BlitEncoderData *>(cur);
          PrependCommandList(b0->cmd_head, b0->cmd_tail, b1->cmd_head, b1->cmd_tail);
          b1->fence_update.merge(b0->fence_update);
          b1->fence_wait.merge(b0->fence_wait);
          b1->fence_wait.subtract(b0->fence_update);
          b0->~BlitEncoderData();
          b0->next = nullptr;
          b0->type = EncoderType::Null;
          prev = cur;
          continue;
        }
        if (cur->type == EncoderType::Compute) {
          auto c0 = static_cast<ComputeEncoderData *>(prev);
          auto c1 = static_cast<ComputeEncoderData *>(cur);
          if (c0->fence_wait.intersectedWith(c1->fence_update) ||
              c0->fence_update.intersectedWith(c1->fence_update)) {
            prev = cur;
            continue;
          }
          bool c0_has_cmds = c0->cmd_head.next.get() != nullptr;
          bool c1_has_cmds = c1->cmd_head.next.get() != nullptr;
          if (c0_has_cmds) {
            if (c1_has_cmds) {
              if (dep) {
                auto &barrier = appendCommand<wmtcmd_compute_memory_barrier>(c0);
                barrier.type = WMTComputeCommandMemoryBarrier;
                barrier.scope = WMTBarrierScopeBuffers | WMTBarrierScopeTextures;
              }
              if ((c0->clobbers_argbuf || c0->tail_argbuf != c1->allocated_argbuf) && c1->allocated_argbuf) {
                auto splice_compute_buf = [&](uint8_t index) {
                  auto &cmd = appendCommand<wmtcmd_compute_setbuffer>(c0);
                  cmd.type = WMTComputeCommandSetBuffer;
                  cmd.buffer = c1->allocated_argbuf;
                  cmd.offset = 0;
                  cmd.index = index;
                };
                splice_compute_buf(SM50_BINDING_INDEX_CONSTANT_BUFFER);
                splice_compute_buf(SM50_BINDING_INDEX_ARGUMENT_TABLE);
              }
            }
            PrependCommandList(c0->cmd_head, c0->cmd_tail, c1->cmd_head, c1->cmd_tail);
            c1->allocated_argbuf = c0->allocated_argbuf;
            if (!c1_has_cmds) {
              c1->tail_argbuf = c0->tail_argbuf;
              c1->clobbers_argbuf = c0->clobbers_argbuf;
            }
          }
          c1->fence_update.merge(c0->fence_update);
          c1->fence_wait.merge(c0->fence_wait);
          c1->fence_wait.subtract(c0->fence_update);
          c0->~ComputeEncoderData();
          c0->next = nullptr;
          c0->type = EncoderType::Null;
          prev = cur;
          continue;
        }
      }
      prev = cur;
    }
  }

  QueryReadbacks readbacks{};

  const auto visibility_count = vro_state_.reset();

  bool has_ending_visibility_query = false;
  for (const auto &query : pending_queries_) {
    if (query->queryEndAt() == seqId) {
      has_ending_visibility_query = true;
      break;
    }
  }

  if (visibility_count || has_ending_visibility_query) {
    readbacks.visibility = std::make_unique<VisibilityResultReadback>(
        device_, seqId, visibility_count, pending_queries_, queue_.visibilityBufferPool()
    );
  }

  std::erase_if(pending_queries_, [=](auto &query) -> bool { return query->queryEndAt() == seqId; });

  readbacks.timestamp = timestamp_state_.flush(cmdbuf);

  auto encode_render_fence_batch = [&](WMT::RenderCommandEncoder encoder, EncoderData *data) {
    auto alloc = [&](size_t sz, size_t align) { return allocate_cpu_heap(sz, align); };
    CommandListBatch<wmtcmd_render_nop, decltype(alloc)> batch(alloc);
    data->fence_wait.forEach([&](auto id) {
      auto &cmd = batch.append<wmtcmd_render_fence_op>();
      cmd.type = WMTRenderCommandWaitForFence;
      cmd.fence = fence_pool_[id];
      cmd.stages = WMTRenderStageFragment;
    });
    data->fence_update.forEach([&](auto id) {
      auto &cmd = batch.append<wmtcmd_render_fence_op>();
      cmd.type = WMTRenderCommandUpdateFence;
      cmd.fence = fence_pool_[id];
      cmd.stages = WMTRenderStageFragment;
    });
    auto &end = batch.append<wmtcmd_render_nop>();
    end.type = WMTRenderCommandEndEncoding;
    encoder.encodeCommands(batch.head());
  };

  auto encode_scaler_begin = [&](EncoderData *data, WMT::Fence scaler_fence) {
    auto encoder = cmdbuf.blitCommandEncoder();
    if (encode_labels_)
      encoder.setLabel(label_begin_scaler_);
    auto alloc = [&](size_t sz, size_t align) { return allocate_cpu_heap(sz, align); };
    CommandListBatch<wmtcmd_blit_nop, decltype(alloc)> batch(alloc);
    data->fence_wait.forEach([&](auto id) {
      auto &cmd = batch.append<wmtcmd_blit_fence_op>();
      cmd.type = WMTBlitCommandWaitForFence;
      cmd.fence = fence_pool_[id];
    });
    auto &uf = batch.append<wmtcmd_blit_fence_op>();
    uf.type = WMTBlitCommandUpdateFence;
    uf.fence = scaler_fence;
    auto &end = batch.append<wmtcmd_blit_nop>();
    end.type = WMTBlitCommandEndEncoding;
    encoder.encodeCommands(batch.head());
  };

  auto encode_scaler_end = [&](EncoderData *data, WMT::Fence scaler_fence) {
    auto encoder = cmdbuf.blitCommandEncoder();
    if (encode_labels_)
      encoder.setLabel(label_end_scaler_);
    auto alloc = [&](size_t sz, size_t align) { return allocate_cpu_heap(sz, align); };
    CommandListBatch<wmtcmd_blit_nop, decltype(alloc)> batch(alloc);
    auto &wf = batch.append<wmtcmd_blit_fence_op>();
    wf.type = WMTBlitCommandWaitForFence;
    wf.fence = scaler_fence;
    data->fence_update.forEach([&](auto id) {
      auto &cmd = batch.append<wmtcmd_blit_fence_op>();
      cmd.type = WMTBlitCommandUpdateFence;
      cmd.fence = fence_pool_[id];
    });
    auto &end = batch.append<wmtcmd_blit_nop>();
    end.type = WMTBlitCommandEndEncoding;
    encoder.encodeCommands(batch.head());
  };

  while (encoder_index) {
    auto current = encoders[encoder_count - encoder_index];
    switch (current->type) {
    case EncoderType::Render: {
      auto data = static_cast<RenderEncoderData *>(current);
      WMTRenderPassInfo render_pass_info;
      WMT::InitializeRenderPassInfo(render_pass_info);
      {
        for (unsigned i = 0; i < data->render_target_count; i++) {
          auto &color_data = data->colors[i];
          if (!color_data.attachment)
            continue;
          auto &color_info = render_pass_info.colors[i];
          color_info.texture = color_data.attachment.texture();
          color_info.load_action = color_data.load_action;
          color_info.store_action = color_data.store_action;
          color_info.level = color_data.level;
          color_info.slice = color_data.slice;
          color_info.depth_plane = color_data.depth_plane;
          color_info.clear_color = color_data.clear_color;
          color_info.resolve_texture = color_data.resolve_attachment.texture();
          color_info.resolve_level = color_data.resolve_level;
          color_info.resolve_slice = color_data.resolve_slice;
          color_info.resolve_depth_plane = color_data.resolve_depth_plane;
        }
        if (data->depth.attachment) {
          auto &depth_info = render_pass_info.depth;
          auto &depth_data = data->depth;
          depth_info.texture = depth_data.attachment.texture();
          depth_info.load_action = depth_data.load_action;
          depth_info.store_action = depth_data.store_action;
          depth_info.level = depth_data.level;
          depth_info.slice = depth_data.slice;
          depth_info.depth_plane = depth_data.depth_plane;
          depth_info.clear_depth = depth_data.clear_depth;
        }
        if (data->stencil.attachment) {
          auto &stencil_info = render_pass_info.stencil;
          auto &stencil_data = data->stencil;
          stencil_info.texture = stencil_data.attachment.texture();
          stencil_info.load_action = stencil_data.load_action;
          stencil_info.store_action = stencil_data.store_action;
          stencil_info.level = stencil_data.level;
          stencil_info.slice = stencil_data.slice;
          stencil_info.depth_plane = stencil_data.depth_plane;
          stencil_info.clear_stencil = stencil_data.clear_stencil;
        }
        render_pass_info.default_raster_sample_count = data->default_raster_sample_count;
        render_pass_info.render_target_array_length = data->render_target_array_length;
        render_pass_info.render_target_width = data->render_target_width;
        render_pass_info.render_target_height = data->render_target_height;
      }
      if (data->use_visibility_result) {
        assert(readbacks.visibility);
        render_pass_info.visibility_buffer = readbacks.visibility->visibility_result_heap;
      }
      auto gpu_buffer_ = data->allocated_argbuf;
      auto encoder = cmdbuf.renderCommandEncoder(render_pass_info);
      auto alloc = [&](size_t sz, size_t align) { return allocate_cpu_heap(sz, align); };
      CommandListBatch<wmtcmd_render_nop, decltype(alloc)> batch(alloc);
      auto append_render_fence = [&](auto &b, WMTRenderCommandType type, uint32_t id, WMTRenderStages stages) {
        auto &cmd = b.template append<wmtcmd_render_fence_op>();
        cmd.type = type;
        cmd.fence = fence_pool_[id];
        cmd.stages = stages;
      };
      auto append_render_buf = [&](auto &b, WMTRenderCommandType type, uint8_t index) {
        auto &cmd = b.template append<wmtcmd_render_setbuffer>();
        cmd.type = type;
        cmd.buffer = gpu_buffer_;
        cmd.offset = 0;
        cmd.index = index;
      };
      data->fence_wait.forEach(
          data->fence_wait_vertex, // if a fence is waited pre-raster, no need to wait again at fragment
          [&](auto id) { append_render_fence(batch, WMTRenderCommandWaitForFence, id, WMTRenderStagePreRaster); },
          [&](auto id) { append_render_fence(batch, WMTRenderCommandWaitForFence, id, WMTRenderStageFragment); }
      );
      if (gpu_buffer_) {
        append_render_buf(batch, WMTRenderCommandSetVertexBuffer, SM50_BINDING_INDEX_VERTEX_BUFFER);
        append_render_buf(batch, WMTRenderCommandSetVertexBuffer, SM50_BINDING_INDEX_CONSTANT_BUFFER);
        append_render_buf(batch, WMTRenderCommandSetVertexBuffer, SM50_BINDING_INDEX_ARGUMENT_TABLE);
        if (data->use_emulated_so)
          append_render_buf(batch, WMTRenderCommandSetVertexBuffer, SM50_BINDING_INDEX_STREAM_OUTPUT0);
        append_render_buf(batch, WMTRenderCommandSetFragmentBuffer, SM50_BINDING_INDEX_CONSTANT_BUFFER);
        append_render_buf(batch, WMTRenderCommandSetFragmentBuffer, SM50_BINDING_INDEX_ARGUMENT_TABLE);
        if (data->use_geometry || data->use_tessellation) {
          append_render_buf(batch, WMTRenderCommandSetObjectBuffer, SM50_BINDING_INDEX_VERTEX_BUFFER);
          append_render_buf(batch, WMTRenderCommandSetObjectBuffer, SM50_BINDING_INDEX_DRAW_ARGUMENTS);
          if (data->use_tessellation) {
            append_render_buf(batch, WMTRenderCommandSetObjectBuffer, SM50_BINDING_INDEX_CONSTANT_BUFFER2);
            append_render_buf(batch, WMTRenderCommandSetObjectBuffer, SM50_BINDING_INDEX_ARGUMENT_TABLE2);
          }
          append_render_buf(batch, WMTRenderCommandSetObjectBuffer, SM50_BINDING_INDEX_CONSTANT_BUFFER);
          append_render_buf(batch, WMTRenderCommandSetObjectBuffer, SM50_BINDING_INDEX_ARGUMENT_TABLE);
          append_render_buf(batch, WMTRenderCommandSetMeshBuffer, SM50_BINDING_INDEX_CONSTANT_BUFFER);
          append_render_buf(batch, WMTRenderCommandSetMeshBuffer, SM50_BINDING_INDEX_ARGUMENT_TABLE);
        }
      }
      if (data->gs_arg_marshal_tasks.size() > 0 || data->ts_arg_marshal_tasks.size() > 0) {
        encoder.encodeCommands(batch.head());
        if (data->gs_arg_marshal_tasks.size()) {
          auto task_count = data->gs_arg_marshal_tasks.size();
          struct GS_MARSHAL_TASK {
            uint64_t draw_args;
            uint64_t dispatch_args_out;
            uint64_t max_object_threadgroups;
            uint32_t vertex_count_per_warp;
            uint32_t end_of_command;
          };
          auto [mapped_task_data, task_data_buffer, task_data_buffer_offset] =
              queue_.AllocateArgumentBuffer(seq_id_, sizeof(GS_MARSHAL_TASK) * task_count);
          if (likely(mapped_task_data && task_data_buffer)) {
            auto tasks_data = (GS_MARSHAL_TASK *)mapped_task_data;
            for (unsigned i = 0; i < task_count; i++) {
              auto &task = data->gs_arg_marshal_tasks[i];
              tasks_data[i].draw_args = task.draw_arguments_va;
              tasks_data[i].dispatch_args_out = task.dispatch_arguments_va;
              tasks_data[i].max_object_threadgroups = task.max_object_threadgroups;
              tasks_data[i].vertex_count_per_warp = task.vertex_count_per_warp;
              tasks_data[i].end_of_command = 0;
              encoder.useResource(task.draw_arguments, WMTResourceUsageRead, WMTRenderStageVertex);
              encoder.useResource(task.dispatch_arguments_buffer, WMTResourceUsageWrite, WMTRenderStageVertex);
            }
            tasks_data[task_count - 1].end_of_command = 1;
            emulated_cmd.MarshalGSDispatchArguments(encoder, task_data_buffer, task_data_buffer_offset);
          }
        }
        if (data->ts_arg_marshal_tasks.size()) {
          auto task_count = data->ts_arg_marshal_tasks.size();
          struct TS_MARSHAL_TASK {
            uint64_t draw_args;
            uint64_t dispatch_args_out;
            uint64_t max_object_threadgroups;
            uint16_t control_point_count;
            uint16_t patch_per_group;
            uint32_t end_of_command;
          };
          auto [mapped_task_data, task_data_buffer, task_data_buffer_offset] =
              queue_.AllocateArgumentBuffer(seq_id_, sizeof(TS_MARSHAL_TASK) * task_count);
          if (likely(mapped_task_data && task_data_buffer)) {
            auto tasks_data = (TS_MARSHAL_TASK *)mapped_task_data;
            for (unsigned i = 0; i < task_count; i++) {
              auto &task = data->ts_arg_marshal_tasks[i];
              tasks_data[i].draw_args = task.draw_arguments_va;
              tasks_data[i].dispatch_args_out = task.dispatch_arguments_va;
              tasks_data[i].max_object_threadgroups = task.max_object_threadgroups;
              tasks_data[i].control_point_count = task.control_point_count;
              tasks_data[i].patch_per_group = task.patch_per_group;
              tasks_data[i].end_of_command = 0;
              encoder.useResource(task.draw_arguments, WMTResourceUsageRead, WMTRenderStageVertex);
              encoder.useResource(task.dispatch_arguments_buffer, WMTResourceUsageWrite, WMTRenderStageVertex);
            }
            tasks_data[task_count - 1].end_of_command = 1;
            emulated_cmd.MarshalTSDispatchArguments(encoder, task_data_buffer, task_data_buffer_offset);
          }
        }
        encoder.memoryBarrier(
            WMTBarrierScopeBuffers, WMTRenderStageVertex,
            WMTRenderStageVertex | WMTRenderStageMesh | WMTRenderStageObject
        );
        CommandListBatch<wmtcmd_render_nop, decltype(alloc)> tail_batch(alloc);
        if (gpu_buffer_)
          append_render_buf(tail_batch, WMTRenderCommandSetVertexBuffer, kCustomBufferArgumentIndex0);
        tail_batch.splice(data->cmd_head, data->cmd_tail);
        data->fence_update_vertex.forEach(
            data->fence_update, // if a fence is updated at fragment, no need to update again pre-raster
            [&](auto id) { append_render_fence(tail_batch, WMTRenderCommandUpdateFence, id, WMTRenderStageFragment); },
            [&](auto id) { append_render_fence(tail_batch, WMTRenderCommandUpdateFence, id, WMTRenderStagePreRaster); }
        );
        auto &end = tail_batch.template append<wmtcmd_render_nop>();
        end.type = WMTRenderCommandEndEncoding;
        encoder.encodeCommands(tail_batch.head());
      } else {
        batch.splice(data->cmd_head, data->cmd_tail);
        data->fence_update_vertex.forEach(
            data->fence_update, // if a fence is updated at fragment, no need to update again pre-raster
            [&](auto id) { append_render_fence(batch, WMTRenderCommandUpdateFence, id, WMTRenderStageFragment); },
            [&](auto id) { append_render_fence(batch, WMTRenderCommandUpdateFence, id, WMTRenderStagePreRaster); }
        );
        auto &end = batch.template append<wmtcmd_render_nop>();
        end.type = WMTRenderCommandEndEncoding;
        encoder.encodeCommands(batch.head());
      }
      data->~RenderEncoderData();
      break;
    }
    case EncoderType::Compute: {
      auto data = static_cast<ComputeEncoderData *>(current);
      auto encoder = cmdbuf.computeCommandEncoder(true);
      auto alloc = [&](size_t sz, size_t align) { return allocate_cpu_heap(sz, align); };
      CommandListBatch<wmtcmd_compute_nop, decltype(alloc)> batch(alloc);
      data->fence_wait.forEach([&](auto id) {
        auto &cmd = batch.append<wmtcmd_compute_fence_op>();
        cmd.type = WMTComputeCommandWaitForFence;
        cmd.fence = fence_pool_[id];
      });
      auto append_compute_buf = [&](uint8_t index) {
        auto &cmd = batch.append<wmtcmd_compute_setbuffer>();
        cmd.type = WMTComputeCommandSetBuffer;
        cmd.buffer = data->allocated_argbuf;
        cmd.offset = 0;
        cmd.index = index;
      };
      if (data->allocated_argbuf) {
        append_compute_buf(SM50_BINDING_INDEX_CONSTANT_BUFFER);
        append_compute_buf(SM50_BINDING_INDEX_ARGUMENT_TABLE);
      }
      batch.splice(data->cmd_head, data->cmd_tail);
      data->fence_update.forEach([&](auto id) {
        auto &cmd = batch.append<wmtcmd_compute_fence_op>();
        cmd.type = WMTComputeCommandUpdateFence;
        cmd.fence = fence_pool_[id];
      });
      auto &end = batch.append<wmtcmd_compute_nop>();
      end.type = WMTComputeCommandEndEncoding;
      encoder.encodeCommands(batch.head());
      data->~ComputeEncoderData();
      break;
    }
    case EncoderType::Blit: {
      auto data = static_cast<BlitEncoderData *>(current);
      auto encoder = cmdbuf.blitCommandEncoder();
      auto alloc = [&](size_t sz, size_t align) { return allocate_cpu_heap(sz, align); };
      CommandListBatch<wmtcmd_blit_nop, decltype(alloc)> batch(alloc);
      data->fence_wait.forEach([&](auto id) {
        auto &cmd = batch.append<wmtcmd_blit_fence_op>();
        cmd.type = WMTBlitCommandWaitForFence;
        cmd.fence = fence_pool_[id];
      });
      batch.splice(data->cmd_head, data->cmd_tail);
      data->fence_update.forEach([&](auto id) {
        auto &cmd = batch.append<wmtcmd_blit_fence_op>();
        cmd.type = WMTBlitCommandUpdateFence;
        cmd.fence = fence_pool_[id];
      });
      auto &end = batch.append<wmtcmd_blit_nop>();
      end.type = WMTBlitCommandEndEncoding;
      encoder.encodeCommands(batch.head());
      data->~BlitEncoderData();
      break;
    }
    case EncoderType::Present: {
      auto data = static_cast<PresentData *>(current);
      auto t0 = clock::now();
      std::array<obj_handle_t, kParityLane> wait_fences;
      size_t num_wait_fences = 0;
      data->fence_wait.forEach([&](auto id) {
        if (num_wait_fences < wait_fences.size())
          wait_fences[num_wait_fences++] = fence_pool_[id].handle;
      });
      std::array<obj_handle_t, kParityLane> update_fences;
      size_t num_update_fences = 0;
      data->fence_update.forEach([&](auto id) {
        if (num_update_fences < update_fences.size())
          update_fences[num_update_fences++] = fence_pool_[id].handle;
      });
      auto drawable = data->presenter->encodeCommands(
          cmdbuf, data->backbuffer, data->backbuffer_width, data->backbuffer_height, data->metadata,
          wait_fences.data(), num_wait_fences, update_fences.data(), num_update_fences
      );
      auto t1 = clock::now();
      currentFrameStatistics().drawable_blocking_interval += (t1 - t0);
      if (data->after > 0)
        cmdbuf.presentDrawableAfterMinimumDuration(drawable, data->after);
      else
        cmdbuf.presentDrawable(drawable);
      data->~PresentData();
      break;
    }
    case EncoderType::Clear: {
      auto data = static_cast<ClearEncoderData *>(current);
      {
        WMTRenderPassInfo info;
        WMT::InitializeRenderPassInfo(info);
        if (data->clear_dsv) {
          if (data->clear_dsv & 1) {
            info.depth.clear_depth = data->depth_stencil.first;
            info.depth.texture = data->attachment.texture();
            info.depth.load_action = WMTLoadActionClear;
            info.depth.store_action = WMTStoreActionStore;
          }
          if (data->clear_dsv & 2) {
            info.stencil.clear_stencil = data->depth_stencil.second;
            info.stencil.texture = data->attachment.texture();
            info.stencil.load_action = WMTLoadActionClear;
            info.stencil.store_action = WMTStoreActionStore;
          }
          info.render_target_width = data->width;
          info.render_target_height = data->height;
        } else {
          info.colors[0].clear_color = data->color;
          info.colors[0].texture = data->attachment.texture();
          info.colors[0].load_action = WMTLoadActionClear;
          info.colors[0].store_action = WMTStoreActionStore;
        }
        info.render_target_array_length = data->array_length;
        auto encoder = cmdbuf.renderCommandEncoder(info);
        if (encode_labels_)
          encoder.setLabel(label_clear_pass_);
        encode_render_fence_batch(encoder, data);
      }
      data->~ClearEncoderData();
      break;
    }
    case EncoderType::Resolve: {
      auto data = static_cast<ResolveEncoderData *>(current);
      {
        WMTRenderPassInfo info;
        WMT::InitializeRenderPassInfo(info);
        info.colors[0].texture = data->src.texture();
        info.colors[0].load_action = WMTLoadActionLoad;
        info.colors[0].store_action = data->store_action;
        info.colors[0].resolve_texture = data->dst.texture();

        auto encoder = cmdbuf.renderCommandEncoder(info);
        if (encode_labels_)
          encoder.setLabel(label_resolve_pass_);
        encode_render_fence_batch(encoder, data);
      }
      data->~ResolveEncoderData();
      break;
    }
    case EncoderType::SpatialUpscale: {
      auto data = static_cast<SpatialUpscaleData *>(current);
      encode_scaler_begin(data, data->scaler->fence());
      cmdbuf.encodeSpatialScale(data->scaler->scaler(), data->backbuffer, data->upscaled, data->scaler->fence());
      encode_scaler_end(data, data->scaler->fence());
      data->~SpatialUpscaleData();
      break;
    }
    case EncoderType::SignalEvent: {
      auto data = static_cast<SignalEventData *>(current);
      cmdbuf.encodeSignalEvent(data->event, data->value);
      data->~SignalEventData();
      break;
    }
    case EncoderType::WaitForEvent: {
      auto data = static_cast<WaitForEventData *>(current);
      cmdbuf.encodeWaitForEvent(data->event, data->value);
      data->~WaitForEventData();
      break;
    }
    case EncoderType::TemporalUpscale: {
      auto data = static_cast<TemporalUpscaleData *>(current);
      encode_scaler_begin(data, data->scaler->fence());
      cmdbuf.encodeTemporalScale(
          data->scaler->scaler(), data->input, data->output, data->depth, data->motion_vector, data->exposure,
          data->scaler->fence(), data->props
      );
      encode_scaler_end(data, data->scaler->fence());
      data->~TemporalUpscaleData();
      break;
    }
    case EncoderType::SampleTimestamp: {
      auto data = static_cast<SampleTimestampData *>(current);
      if (auto readback = readbacks.timestamp.get(); readback->sampleBuffer()) {

        /**
        Since Metal driver may change the execution order of encoders, implement a "barrier" to prevent that
        FIXME: Not an elegant implementation, should get rid of it when fence-based synchronization is done
        */
        barrierOnQueue(cmdbuf);

        WMTSampleBufferAttachmentInfo sample_buffer_info{};
        sample_buffer_info.sample_buffer = readback->sampleBuffer();
        sample_buffer_info.start_of_encoder_sample_index = data->readback_index;
        sample_buffer_info.end_of_encoder_sample_index = ~0ull; /* MTLCounterDontSample */
        auto encoder = cmdbuf.blitCommandEncoderWithSampleBuffers(&sample_buffer_info, 1);
        if (encode_labels_)
          encoder.setLabel(label_sample_timestamp_);
        {
          /**
          `sampleBufferAttachments` does not work when the blit encoder is empty, just do something
          FIXME: potential perf overhead? 
          */
          struct wmtcmd_blit_fillbuffer fill{};
          struct wmtcmd_blit_nop end{};
          fill.next.set(&end);
          fill.type = WMTBlitCommandFillBuffer;
          fill.buffer = dummy_cbuffer_;
          fill.offset = 0;
          fill.length = 4;
          fill.value = 0;
          end.next.set(nullptr);
          end.type = WMTBlitCommandEndEncoding;
          MTLBlitCommandEncoder_encodeCommands(encoder, (const struct wmtcmd_base *)&fill);
        }

      } else {
        // Use timestamp from command buffer's `gpuEndTime`
      }
      data->~SampleTimestampData();
      break;
    }
    case EncoderType::Discard: {
      auto data = static_cast<DiscardEncoderData *>(current);
      data->~DiscardEncoderData();
      break;
    }
    default:
      break;
    }
    encoder_index--;
  }
  encoder_head.next = nullptr;
  encoder_last = &encoder_head;
  encoder_count_ = 0;

  cmdbuf.encodeSignalEvent(queue_.event, event_seq_id);

  for (size_t i = cpu_buffer_chunks_.size() - 1; i > current_buffer_chunk_; i--) {
    if (++cpu_buffer_chunks_[i].underused_times > kEncodingContextCPUHeapLifetime) {
      cpu_buffer_chunks_.pop_back();
    }
  }

  return readbacks;
}

DXMT_ENCODER_LIST_OP
ArgumentEncodingContext::checkEncoderRelation(
    EncoderData **encoders, unsigned encoder_count, unsigned former_idx, unsigned latter_idx
) {
  EncoderData *former = encoders[former_idx];
  EncoderData *latter = encoders[latter_idx];

  if (former->type == EncoderType::Null)
    return DXMT_ENCODER_LIST_OP_SWAP;
  if (latter->type == EncoderType::Null)
    return DXMT_ENCODER_LIST_OP_SWAP;
  if (former->type == EncoderType::SignalEvent)
    return DXMT_ENCODER_LIST_OP_SYNCHRONIZE;
  if (latter->type == EncoderType::SignalEvent)
    return DXMT_ENCODER_LIST_OP_SYNCHRONIZE;
  if (former->type == EncoderType::WaitForEvent)
    return DXMT_ENCODER_LIST_OP_SYNCHRONIZE;
  if (latter->type == EncoderType::WaitForEvent)
    return DXMT_ENCODER_LIST_OP_SYNCHRONIZE;
  if (former->type == EncoderType::SampleTimestamp)
    return DXMT_ENCODER_LIST_OP_SYNCHRONIZE;
  if (latter->type == EncoderType::SampleTimestamp)
    return DXMT_ENCODER_LIST_OP_SYNCHRONIZE;
  if (former->type == EncoderType::Discard)
    return DXMT_ENCODER_LIST_OP_SWAP;
  if (latter->type == EncoderType::Discard) {
    auto discard = reinterpret_cast<DiscardEncoderData *>(latter);
    if (former->type == EncoderType::Render) {
      auto render = reinterpret_cast<RenderEncoderData *>(former);
      OptimizeRenderToDiscardStoreActions(render, discard);
    } else if (former->type == EncoderType::Clear) {
      auto is_null = [](const EncoderData *e) { return e->type == EncoderType::Null; };
      auto is_discard = [](const EncoderData *e) { return e->type == EncoderType::Discard; };
      auto is_fence_carrier = [](const EncoderData *e) {
        return e->type == EncoderType::Render || e->type == EncoderType::Compute ||
               e->type == EncoderType::Blit || e->type == EncoderType::Clear ||
               e->type == EncoderType::Resolve;
      };
      auto is_barrier = [](const EncoderData *e) {
        return e->type == EncoderType::SignalEvent || e->type == EncoderType::WaitForEvent ||
               e->type == EncoderType::SampleTimestamp;
      };
      auto is_render = [](const EncoderData *e) { return e->type == EncoderType::Render; };
      if (TryEliminateClearWithDiscard<EncoderData, ClearEncoderData, DiscardEncoderData, RenderEncoderData>(
              encoders, encoder_count, former_idx, latter_idx,
              is_null, is_discard, is_fence_carrier, is_barrier, is_render)) {
        auto clear = reinterpret_cast<ClearEncoderData *>(former);
        currentFrameStatistics().clear_pass_optimized++;
        clear->~ClearEncoderData();
        clear->next = nullptr;
        clear->type = EncoderType::Null;
        return DXMT_ENCODER_LIST_OP_SYNCHRONIZE;
      }
    }
    return DXMT_ENCODER_LIST_OP_SWAP;
  }

  while (former->type != latter->type) {
    if (former->type == EncoderType::Clear && latter->type == EncoderType::Render) {
      auto render = reinterpret_cast<RenderEncoderData *>(latter);
      auto clear = reinterpret_cast<ClearEncoderData *>(former);

      if (render->render_target_array_length != clear->array_length)
        break;

      if (clear->clear_dsv) {
        if (TryFoldClearDepthStencilIntoRender(
                clear, render,
                [this](ClearEncoderData *c, RenderEncoderData *r) { return isClearDepthSignatureMatched(c, r); },
                [this](ClearEncoderData *c, RenderEncoderData *r) { return isClearStencilSignatureMatched(c, r); })) {
          render->fence_update.merge(clear->fence_update);
          render->fence_wait.merge(clear->fence_wait);
          render->fence_wait.subtract(clear->fence_update);
          currentFrameStatistics().clear_pass_optimized++;
          clear->~ClearEncoderData();
          clear->next = nullptr;
          clear->type = EncoderType::Null;
          return DXMT_ENCODER_LIST_OP_SYNCHRONIZE;
        }
      } else {
        if (auto attachment = isClearColorSignatureMatched(clear, render)) {
          if (attachment->load_action == WMTLoadActionLoad) {
            attachment->load_action = WMTLoadActionClear;
            attachment->clear_color = clear->color;
          }
          render->fence_update.merge(clear->fence_update);
          render->fence_wait.merge(clear->fence_wait);
          render->fence_wait.subtract(clear->fence_update);
          currentFrameStatistics().clear_pass_optimized++;
          clear->~ClearEncoderData();
          clear->next = nullptr;
          clear->type = EncoderType::Null;
          return DXMT_ENCODER_LIST_OP_SYNCHRONIZE;
        }
      }
      break;
    }
    if (latter->type == EncoderType::Clear && former->type == EncoderType::Render) {
      auto render = reinterpret_cast<RenderEncoderData *>(former);
      auto clear = reinterpret_cast<ClearEncoderData *>(latter);

      // DontCare (or MultisampleResolve without Store) can be used because the attachment
      // is going to be cleared before any subsequent read.
      OptimizeRenderToClearStoreActions(render, clear);
    }
    if (former->type == EncoderType::Render && latter->type == EncoderType::Resolve) {
      auto render = reinterpret_cast<RenderEncoderData *>(former);
      auto resolve = reinterpret_cast<ResolveEncoderData *>(latter);
      auto result = isResolveSignatureMatched(render, resolve);
      if (result.src) {
        size_t att_idx = static_cast<size_t>(result.src - render->colors);
        result.src->store_action = WMTStoreActionStoreAndMultisampleResolve;
        result.src->resolve_attachment = result.dst;
        render->folded_resolve_id[att_idx] = resolve->id;
        render->fence_update.merge(resolve->fence_update);
        render->fence_wait.merge(resolve->fence_wait);
        render->fence_wait.subtract(resolve->fence_update);

        currentFrameStatistics().resolve_pass_optimized++;
        resolve->~ResolveEncoderData();
        resolve->next = nullptr;
        resolve->type = EncoderType::Null;
        return DXMT_ENCODER_LIST_OP_SWAP; // carry on (RENDER -> RESOLVE -> RESOLVE -> ...)
      }
    }
    return hasDataDependency(latter, former) ? DXMT_ENCODER_LIST_OP_SYNCHRONIZE : DXMT_ENCODER_LIST_OP_SWAP;
  }

  if (former->type == EncoderType::Render) {
    auto r1 = reinterpret_cast<RenderEncoderData *>(latter);
    auto r0 = reinterpret_cast<RenderEncoderData *>(former);

    if (isEncoderSignatureMatched(r0, r1) &&
        // can't merge if latter's vertex wait for former's fragment
        !r1->fence_wait_vertex.intersectedWith(r0->fence_update)) {
      for (unsigned i = 0; i < r0->render_target_count; i++) {
        auto &a0 = r0->colors[i];
        auto &a1 = r1->colors[i];
        a1.load_action = a0.load_action;
        a1.clear_color = a0.clear_color;
      }

      r1->depth.load_action = r0->depth.load_action;
      r1->depth.clear_depth = r0->depth.clear_depth;
      if (((r0->dsv_readonly_flags ^ r1->dsv_readonly_flags) & 1) != 0) {
        r1->dsv_readonly_flags &= ~1;
        r1->depth.store_action = r0->depth.store_action;
        r1->depth_written = r0->depth_written;
      } else {
        if (r0->depth_written && !r1->depth_written && !(r1->dsv_readonly_flags & 1))
          r1->depth.store_action = r0->depth.store_action;
        r1->depth_written = r0->depth_written || r1->depth_written;
      }
      r1->stencil.load_action = r0->stencil.load_action;
      r1->stencil.clear_stencil = r0->stencil.clear_stencil;
      if (((r0->dsv_readonly_flags ^ r1->dsv_readonly_flags) & 2) != 0) {
        r1->dsv_readonly_flags &= ~2;
        r1->stencil.store_action = r0->stencil.store_action;
        r1->stencil_written = r0->stencil_written;
      } else {
        if (r0->stencil_written && !r1->stencil_written && !(r1->dsv_readonly_flags & 2))
          r1->stencil.store_action = r0->stencil.store_action;
        r1->stencil_written = r0->stencil_written || r1->stencil_written;
      }
      r1->samples_dsv_as_srv = r0->samples_dsv_as_srv || r1->samples_dsv_as_srv;

      bool r0_has_cmds = r0->cmd_head.next.get() != nullptr;
      bool r1_has_cmds = r1->cmd_head.next.get() != nullptr;
      if (r0_has_cmds) {
        if (r1_has_cmds && (r0->tail_argbuf != r1->allocated_argbuf || r0->clobbers_argbuf_bindings)) {
          auto splice_render_buf = [&](WMTRenderCommandType type, uint8_t index) {
            auto &cmd = appendCommand<wmtcmd_render_setbuffer>(r0);
            cmd.type = type;
            cmd.buffer = r1->allocated_argbuf;
            cmd.offset = 0;
            cmd.index = index;
          };
          splice_render_buf(WMTRenderCommandSetVertexBuffer, SM50_BINDING_INDEX_VERTEX_BUFFER);
          splice_render_buf(WMTRenderCommandSetVertexBuffer, SM50_BINDING_INDEX_CONSTANT_BUFFER);
          splice_render_buf(WMTRenderCommandSetVertexBuffer, SM50_BINDING_INDEX_ARGUMENT_TABLE);
          if (r1->use_emulated_so)
            splice_render_buf(WMTRenderCommandSetVertexBuffer, SM50_BINDING_INDEX_STREAM_OUTPUT0);
          splice_render_buf(WMTRenderCommandSetFragmentBuffer, SM50_BINDING_INDEX_CONSTANT_BUFFER);
          splice_render_buf(WMTRenderCommandSetFragmentBuffer, SM50_BINDING_INDEX_ARGUMENT_TABLE);
          if (r1->use_geometry || r1->use_tessellation) {
            splice_render_buf(WMTRenderCommandSetObjectBuffer, SM50_BINDING_INDEX_VERTEX_BUFFER);
            splice_render_buf(WMTRenderCommandSetObjectBuffer, SM50_BINDING_INDEX_DRAW_ARGUMENTS);
            if (r1->use_tessellation) {
              splice_render_buf(WMTRenderCommandSetObjectBuffer, SM50_BINDING_INDEX_CONSTANT_BUFFER2);
              splice_render_buf(WMTRenderCommandSetObjectBuffer, SM50_BINDING_INDEX_ARGUMENT_TABLE2);
            }
            splice_render_buf(WMTRenderCommandSetObjectBuffer, SM50_BINDING_INDEX_CONSTANT_BUFFER);
            splice_render_buf(WMTRenderCommandSetObjectBuffer, SM50_BINDING_INDEX_ARGUMENT_TABLE);
            splice_render_buf(WMTRenderCommandSetMeshBuffer, SM50_BINDING_INDEX_CONSTANT_BUFFER);
            splice_render_buf(WMTRenderCommandSetMeshBuffer, SM50_BINDING_INDEX_ARGUMENT_TABLE);
          }
        }
        PrependCommandList(r0->cmd_head, r0->cmd_tail, r1->cmd_head, r1->cmd_tail);
        r1->allocated_argbuf = r0->allocated_argbuf;
        if (!r1_has_cmds) {
          r1->tail_argbuf = r0->tail_argbuf;
          r1->clobbers_argbuf_bindings = r0->clobbers_argbuf_bindings || r1->clobbers_argbuf_bindings;
        }
      }
      r1->use_tessellation = r0->use_tessellation || r1->use_tessellation;
      r1->use_geometry = r0->use_geometry || r1->use_geometry;
      r1->use_emulated_so = r0->use_emulated_so || r1->use_emulated_so;
      std::move(
        r1->gs_arg_marshal_tasks.begin(),
        r1->gs_arg_marshal_tasks.end(),
        std::back_inserter(r0->gs_arg_marshal_tasks)
      );
      std::move(
        r1->ts_arg_marshal_tasks.begin(),
        r1->ts_arg_marshal_tasks.end(),
        std::back_inserter(r0->ts_arg_marshal_tasks)
      );
      r1->gs_arg_marshal_tasks = std::move(r0->gs_arg_marshal_tasks);
      r1->ts_arg_marshal_tasks = std::move(r0->ts_arg_marshal_tasks);
      r1->use_visibility_result = r0->use_visibility_result || r1->use_visibility_result;

      r1->fence_update.merge(r0->fence_update);
      r1->fence_wait.merge(r0->fence_wait);
      r1->fence_wait.subtract(r0->fence_update);
      r1->fence_update_vertex.merge(r0->fence_update_vertex);
      r1->fence_wait_vertex.merge(r0->fence_wait_vertex);
      r1->fence_wait_vertex.subtract(r0->fence_update_vertex);

      // just in case
      r1->fence_wait.subtract(r0->fence_update_vertex);
      /* 
      r1->fence_wait_vertex.subtract(r0->fence_update);
      does not make sense
      */

      currentFrameStatistics().render_pass_optimized++;
      r0->~RenderEncoderData();
      r0->next = nullptr;
      r0->type = EncoderType::Null;

      return DXMT_ENCODER_LIST_OP_SYNCHRONIZE;
    }
    OptimizeRenderToRenderStoreActions(r0, r1);
  }

  return hasDataDependency(latter, former) ? DXMT_ENCODER_LIST_OP_SYNCHRONIZE : DXMT_ENCODER_LIST_OP_SWAP;
}

bool
ArgumentEncodingContext::hasDataDependency(EncoderData *latter, EncoderData *former) {
  if (former->type == EncoderType::Render) {
    auto r0 = reinterpret_cast<RenderEncoderData *>(former);
    FenceSet fence_wait_r0 = r0->fence_wait.unionOf(r0->fence_wait_vertex);
    FenceSet fence_update_r0 = r0->fence_update_vertex.unionOf(r0->fence_update);
    if (latter->type == EncoderType::Render) {
      auto r1 = reinterpret_cast<RenderEncoderData *>(latter);
      FenceSet fence_wait_r1 = r1->fence_wait.unionOf(r1->fence_wait_vertex);
      FenceSet fence_update_r1 = r1->fence_update_vertex.unionOf(r1->fence_update);
      return fence_update_r0.intersectedWith(fence_wait_r1) || fence_update_r1.intersectedWith(fence_wait_r0);
    }
    return fence_update_r0.intersectedWith(latter->fence_wait) || latter->fence_update.intersectedWith(fence_wait_r0);
  }
  if (latter->type == EncoderType::Render) {
    auto r1 = reinterpret_cast<RenderEncoderData *>(latter);
    FenceSet fence_wait = r1->fence_wait.unionOf(r1->fence_wait_vertex);
    FenceSet fence_update = r1->fence_update_vertex.unionOf(r1->fence_update);
    return former->fence_update.intersectedWith(fence_wait) || fence_update.intersectedWith(former->fence_wait);
  }
  return former->fence_update.intersectedWith(latter->fence_wait) ||
         latter->fence_update.intersectedWith(former->fence_wait);
}

bool
ArgumentEncodingContext::isEncoderSignatureMatched(RenderEncoderData *r0, RenderEncoderData *r1) {
  if (r0->clobbers_argbuf_bindings || r1->clobbers_argbuf_bindings)
    return false;
  // FIXME: it can be different?
  if (r0->render_target_count != r1->render_target_count)
    return false;
  if (r0->dsv_planar_flags != r1->dsv_planar_flags)
    return false;
  if (r0->dsv_readonly_flags != r1->dsv_readonly_flags) {
    if ((r0->dsv_readonly_flags & ~r1->dsv_readonly_flags) != 0)
      return false;
    if (r1->samples_dsv_as_srv)
      return false;
  }
  if (r0->render_target_array_length != r1->render_target_array_length)
    return false;

  if (r0->dsv_planar_flags & 1) {
    if (r0->depth.attachment != r1->depth.attachment)
      return false;
    if (r0->dsv_readonly_flags & 1) {
      if (r1->depth.load_action == WMTLoadActionClear)
        return false;
    } else {
      if (r0->depth.store_action != WMTStoreActionStore && r0->depth_written)
        return false;
      if (r1->depth.load_action != WMTLoadActionLoad)
        return false;
      if ((r1->dsv_readonly_flags & 1) && r1->depth_written)
        return false;
    }
  }
  if (r0->dsv_planar_flags & 2) {
    if (r0->stencil.attachment != r1->stencil.attachment)
      return false;
    if (r0->dsv_readonly_flags & 2) {
      if (r1->stencil.load_action == WMTLoadActionClear)
        return false;
    } else {
      if (r0->stencil.store_action != WMTStoreActionStore && r0->stencil_written)
        return false;
      if (r1->stencil.load_action != WMTLoadActionLoad)
        return false;
      if ((r1->dsv_readonly_flags & 2) && r1->stencil_written)
        return false;
    }
  }
  bool has_attachment = r0->dsv_planar_flags;
  for (unsigned i = 0; i < r0->render_target_count; i++) {
    auto &a0 = r0->colors[i];
    auto &a1 = r1->colors[i];
    if (a0.attachment != a1.attachment)
      return false;
    if (a0.depth_plane != a1.depth_plane)
      return false;
    if (!a0.attachment)
      continue;
    has_attachment = true;
    if (a0.store_action != WMTStoreActionStore)
      return false;
    if (a1.load_action != WMTLoadActionLoad)
      return false;
  }
  // Attachments decide about the sample count, and passes with them do not all set the default one
  return has_attachment || r0->default_raster_sample_count == r1->default_raster_sample_count;
}

RenderEncoderColorAttachmentData *
ArgumentEncodingContext::isClearColorSignatureMatched(ClearEncoderData *clear, RenderEncoderData *render) {
  for (unsigned i = 0; i < render->render_target_count; i++) {
    auto &attachment = render->colors[i];
    if (attachment.attachment == clear->attachment) {
      return &attachment;
    }
  }
  return nullptr;
}

RenderEncoderDepthAttachmentData *
ArgumentEncodingContext::isClearDepthSignatureMatched(ClearEncoderData *clear, RenderEncoderData *render) {
  if ((clear->clear_dsv & 1) == 0 || (render->dsv_readonly_flags & 1) != 0)
    return nullptr;
  if (render->depth.attachment != clear->attachment)
    return nullptr;
  // its shaders can sample it, and a load action clears the tile memory only
  if (render->dsv_readonly_flags & 1)
    return nullptr;
  return &render->depth;
}

RenderEncoderStencilAttachmentData *
ArgumentEncodingContext::isClearStencilSignatureMatched(ClearEncoderData *clear, RenderEncoderData *render) {
  if ((clear->clear_dsv & 2) == 0 || (render->dsv_readonly_flags & 2) != 0)
    return nullptr;
  if (render->stencil.attachment != clear->attachment)
    return nullptr;
  if (render->dsv_readonly_flags & 2)
    return nullptr;
  return &render->stencil;
}

ArgumentEncodingContext::ResolveSignatureMatchResult
ArgumentEncodingContext::isResolveSignatureMatched(RenderEncoderData *render, ResolveEncoderData *resolve) {
  ResolveSignatureMatchResult ret{};
  for (unsigned i = 0; i < render->render_target_count; i++) {
    auto &color = render->colors[i];
    if (!color.attachment)
      continue;
    if (color.store_action != WMTStoreActionStore)
      continue;
    if (color.resolve_attachment)
      continue;
    if (color.attachment->allocation != resolve->src->allocation)
      continue;
    if (color.attachment->key == resolve->src->key) {
      ret.src = &color;
      ret.dst = resolve->dst;
      break;
    };
    auto &descriptor_src = resolve->src->allocation->descriptor;
    auto &descriptor_dst = resolve->dst->allocation->descriptor;
    auto color_format = descriptor_src->pixelFormat(color.attachment->key);
    auto view_src_in_color_format = descriptor_src->checkViewUseFormat(resolve->src->key, color_format);
    if (color.attachment->key == view_src_in_color_format) {
      auto view_dst_in_color_format = descriptor_dst->checkViewUseFormat(resolve->dst->key, color_format);
      ret.src = &color;
      ret.dst = descriptor_dst->view(view_dst_in_color_format, resolve->dst->allocation);
      break;
    }
  }
  return ret;
}

template <>
WMT::Reference<WMT::ComputePipelineState>
SimpleCommandContext<ArgumentEncodingContext>::getComputePipeline(std::string name) {
  auto lib = ctx.lib.getLibrary();
  auto func = lib.newFunction(name.c_str());
  if (!func)
    return {};
  WMT::Reference<WMT::Error> err;
  auto pso = ctx.device_.newComputePipelineState(func, err);
  if (err) {
    ERR("Failed to create compute PSO: ", err.description().getUTF8String());
  }
  return pso;
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::startComputePass() {
  ctx.startComputePass(0);
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::endPass() {
  ctx.endPass();
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::setComputePSO(WMT::ComputePipelineState pso, WMTSize tgsize) {
  auto &setpso = ctx.encodeComputeCommand<wmtcmd_compute_setpso>();
  setpso.type = WMTComputeCommandSetPSO;
  setpso.pso = pso;
  setpso.threadgroup_size = tgsize;
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::dispatch(WMTSize size) {
  auto &dispatch = ctx.encodeComputeCommand<wmtcmd_compute_dispatch>();
  dispatch.type = WMTComputeCommandDispatchThreads;
  dispatch.size = size;
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::setComputeTexture(
    uint32_t index, const Rc<Texture> &texture, uint64_t viewId, int flags
) {
  if ((flags & ResourceAccess::Read) && texture && texture->sampleCount() > 1)
    texture->markNonResolveRead();
  auto &dst_ = ctx.access(texture, viewId, flags);
  auto &settex = ctx.encodeComputeCommand<wmtcmd_compute_settexture>();
  settex.type = WMTComputeCommandSetTexture;
  settex.texture = dst_.texture;
  settex.index = index;
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::setComputeTexelBuffer(
    uint32_t index, const Rc<Buffer> &buffer, uint64_t viewId, int flags
) {
  auto [dst_, dst_sub_offset] = ctx.access(buffer, viewId, flags);
  auto &settexbuf = ctx.encodeComputeCommand<wmtcmd_compute_settexture>();
  settexbuf.type = WMTComputeCommandSetTexture;
  settexbuf.texture = dst_.texture;
  settexbuf.index = index;
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::setComputeBuffer(
    uint32_t index, const Rc<Buffer> &buffer, uint32_t offset, uint32_t length, int flags
) {
  auto [dst_, dst_sub_offset] = ctx.access(buffer, offset, length, flags);
  auto &setbuf = ctx.encodeComputeCommand<wmtcmd_compute_setbuffer>();
  setbuf.type = WMTComputeCommandSetBuffer;
  setbuf.buffer = dst_->buffer();
  setbuf.index = index;
  setbuf.offset = 0; // the `offset` and `length` parameter of this function are just for (potential) hazard tracking,
                     // which we don't need here
}

template <>
void *
SimpleCommandContext<ArgumentEncodingContext>::setComputeBytes(uint32_t index, uint32_t length) {
  auto &setmeta = ctx.encodeComputeCommand<wmtcmd_compute_setbytes>();
  setmeta.type = WMTComputeCommandSetBytes;
  void *temp = ctx.allocate_cpu_heap(length, 16);
  setmeta.bytes.set(temp);
  setmeta.length = length;
  setmeta.index = index;
  return temp;
}

template <>
WMT::Library
SimpleCommandContext<ArgumentEncodingContext>::getDefaultLibrary() {
  return ctx.lib.getLibrary();
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::startRenderPass() {
  auto render = ctx.startRenderPass(0, 0, 0, 0);
  render->clobbers_argbuf_bindings = true;
  render->render_target_width = 16384;
  render->render_target_height = 16384;
  render->render_target_array_length = 0;
  render->default_raster_sample_count = 1;
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::setColorAttachment(
    uint32_t index, const Rc<Texture> &texture, uint64_t viewId, uint32_t depth_plane
) {
  auto encoder = static_cast<RenderEncoderData *>(ctx.encoder_current);
  encoder->ensureColorAttachment(index);

  encoder->colors[index].attachment = ctx.access<PipelineStage::Pixel>(texture, viewId, ResourceAccess::Write);
  encoder->colors[index].depth_plane = depth_plane;
  encoder->colors[index].load_action = WMTLoadActionLoad;
  encoder->colors[index].store_action = WMTStoreActionStore;
  encoder->render_target_width = std::min<uint32_t>(encoder->render_target_width, texture->width(viewId));
  encoder->render_target_height = std::min<uint32_t>(encoder->render_target_height, texture->height(viewId));
  encoder->render_target_array_length = texture->textureType() == WMTTextureType3D
                                            ? (texture->depth(viewId) - depth_plane)
                                            : texture->arrayLength(viewId);
  encoder->default_raster_sample_count = texture->sampleCount();
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::setDepthStencilAttachment(
    const Rc<Texture> &texture, uint64_t viewId, uint32_t dsv_flag
) {
  auto encoder = static_cast<RenderEncoderData *>(ctx.encoder_current);
  if (dsv_flag & 1) {
    encoder->depth.attachment = ctx.access<PipelineStage::Pixel>(texture, viewId, ResourceAccess::Write);
    encoder->depth.load_action = WMTLoadActionLoad;
    encoder->depth.store_action = WMTStoreActionStore;
    encoder->depth_written = true;
  }
  if (dsv_flag & 2) {
    encoder->stencil.attachment = ctx.access<PipelineStage::Pixel>(texture, viewId, ResourceAccess::Write);
    encoder->stencil.load_action = WMTLoadActionLoad;
    encoder->stencil.store_action = WMTStoreActionStore;
    encoder->stencil_written = true;
  }
  encoder->dsv_planar_flags = dsv_flag;
  encoder->render_target_width = std::min<uint32_t>(encoder->render_target_width, texture->width(viewId));
  encoder->render_target_height = std::min<uint32_t>(encoder->render_target_height, texture->height(viewId));
  encoder->render_target_array_length = texture->arrayLength(viewId);
  encoder->default_raster_sample_count = texture->sampleCount();
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::setRenderPSO(WMT::RenderPipelineState pso) {
  auto &cmd = ctx.encodeRenderCommand<wmtcmd_render_setpso>();
  cmd.type = WMTRenderCommandSetPSO;
  cmd.pso = pso;
  ctx.currentRenderEncoder()->last_pso = pso;
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::setViewport(WMTViewport viewport) {
  auto &cmd = ctx.encodeRenderCommand<wmtcmd_render_setviewport>();
  cmd.type = WMTRenderCommandSetViewport;
  cmd.viewport = viewport;
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::setDepthStencilState(WMT::DepthStencilState dsso) {
  auto &cmd = ctx.encodeRenderCommand<wmtcmd_render_setdepthstencilstate>();
  cmd.type = WMTRenderCommandSetDepthStencilState;
  cmd.depth_stencil_state = dsso;
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::setScissorRect(WMTScissorRect rect) {
  auto &cmd = ctx.encodeRenderCommand<wmtcmd_render_setscissorrect>();
  cmd.type = WMTRenderCommandSetScissorRect;
  cmd.scissor_rect = rect;
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::setStencilReference(uint8_t stencil_ref) {
  auto &cmd = ctx.encodeRenderCommand<wmtcmd_render_setstencilref>();
  cmd.type = WMTRenderCommandSetStencilRef;
  cmd.stencil_ref = stencil_ref;
}

template <>
void *
SimpleCommandContext<ArgumentEncodingContext>::setFragmentBytes(uint32_t index, uint32_t length) {
  auto &setmeta = ctx.encodeRenderCommand<wmtcmd_render_setbytes>();
  setmeta.type = WMTRenderCommandSetFragmentBytes;
  void *temp = ctx.allocate_cpu_heap(length, 16);
  setmeta.bytes.set(temp);
  setmeta.length = length;
  setmeta.index = index;
  return temp;
}

template <>
void
SimpleCommandContext<ArgumentEncodingContext>::draw(
    WMTPrimitiveType primitive, uint32_t vertex_start, uint32_t vertex_count, int32_t base_instance,
    uint32_t instance_count
) {
  auto &draw = ctx.encodeRenderCommand<wmtcmd_render_draw>();
  draw.type = WMTRenderCommandDraw;
  draw.primitive_type = primitive;
  draw.vertex_start = vertex_start;
  draw.vertex_count = vertex_count;
  draw.base_instance = base_instance;
  draw.instance_count = instance_count;
}

} // namespace dxmt