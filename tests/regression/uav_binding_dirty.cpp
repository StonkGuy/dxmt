#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

#include "../../src/dxmt/dxmt_binding_set.hpp"
#include "../../src/dxmt/dxmt_context.hpp"
#include "../../src/dxmt/dxmt_counter.hpp"
#include "../../src/dxmt/dxmt_deptrack.hpp"
#include "../../src/util/config/config.hpp"
#include "../../src/util/log/log.hpp"
#include "airconv_public.h"

namespace {

struct MockBufferObj {
  uint32_t refcount = 1;
  uint64_t gpu_address = 0;
  std::vector<uint8_t> storage;
};

static uint64_t g_next_handle = 1000;
static std::unordered_map<obj_handle_t, MockBufferObj> g_mock_buffers;

uint32_t
read_mock_u32(obj_handle_t handle, uint64_t offset) {
  auto it = g_mock_buffers.find(handle);
  assert(it != g_mock_buffers.end());
  assert(offset + sizeof(uint32_t) <= it->second.storage.size());
  uint32_t value = 0;
  std::memcpy(&value, it->second.storage.data() + offset, sizeof(uint32_t));
  return value;
}

} // namespace

namespace dxmt {

void
Logger::err(const std::string &) {}

Config::Config() = default;
Config::~Config() = default;

Config &
Config::getInstance() {
  static Config instance;
  return instance;
}

std::string
Config::getOptionValue(const char *) const {
  return "";
}

bool
Config::parseOptionValue(const std::string &value, bool &result) {
  if (value == "True") {
    result = true;
    return true;
  }
  if (value == "False") {
    result = false;
    return true;
  }
  return false;
}

uint32_t
MTLGetTexelSize(WMTPixelFormat) {
  return 4;
}

namespace wsi {

void *
aligned_malloc(size_t size, size_t alignment) {
  void *ptr = nullptr;
  if (posix_memalign(&ptr, alignment < sizeof(void *) ? sizeof(void *) : alignment, size) != 0)
    return nullptr;
  return ptr;
}

void
aligned_free(void *ptr) {
  std::free(ptr);
}

} // namespace wsi

} // namespace dxmt

extern "C" void
NSObject_retain(obj_handle_t obj) {
  if (!obj)
    return;
  auto it = g_mock_buffers.find(obj);
  if (it != g_mock_buffers.end())
    ++it->second.refcount;
}

extern "C" void
NSObject_release(obj_handle_t obj) {
  if (!obj)
    return;
  auto it = g_mock_buffers.find(obj);
  if (it == g_mock_buffers.end())
    return;
  assert(it->second.refcount > 0);
  if (--it->second.refcount == 0)
    g_mock_buffers.erase(it);
}

extern "C" obj_handle_t
MTLDevice_newBuffer(obj_handle_t, struct WMTBufferInfo *info) {
  obj_handle_t handle = g_next_handle++;
  MockBufferObj obj;
  obj.gpu_address = handle * 0x10000ull;
  obj.storage.assign(info->length, 0);
  if ((info->options & 0xf0) != WMTResourceStorageModePrivate)
    info->memory.set(obj.storage.data());
  else
    info->memory.set(nullptr);
  info->gpu_address = obj.gpu_address;
  g_mock_buffers.emplace(handle, std::move(obj));
  return handle;
}

extern "C" obj_handle_t
MTLHeap_newBuffer(obj_handle_t, struct WMTBufferInfo *info, uint64_t) {
  return MTLDevice_newBuffer(0, info);
}

extern "C" obj_handle_t
MTLBuffer_newTexture(obj_handle_t, struct WMTTextureInfo *info, uint64_t, uint64_t) {
  info->gpu_resource_id = 0;
  return 0;
}

extern "C" void
MTLBuffer_updateContents(obj_handle_t buffer, uint64_t offset, struct WMTConstMemoryPointer data, uint64_t length) {
  auto it = g_mock_buffers.find(buffer);
  assert(it != g_mock_buffers.end());
  assert(offset + length <= it->second.storage.size());
  std::memcpy(it->second.storage.data() + offset, data.ptr, length);
}

extern "C" bool
MTLDevice_supportsFamily(obj_handle_t, enum WMTGPUFamily) {
  return true;
}

extern "C" bool
MTLDevice_hasUnifiedMemory(obj_handle_t) {
  return true;
}

extern "C" void
MTLResidencySet_addAllocations(obj_handle_t, const obj_handle_t *, uint64_t) {}
extern "C" void
MTLResidencySet_removeAllocations(obj_handle_t, const obj_handle_t *, uint64_t) {}
extern "C" void
MTLResidencySet_removeAllAllocations(obj_handle_t) {}
extern "C" void
MTLResidencySet_commit(obj_handle_t) {}

namespace {

// Compile-time verification that ArgumentEncodingContext::trackShaderUAVs is declared for every stage.
static_assert(std::is_member_function_pointer_v<
              decltype(&dxmt::ArgumentEncodingContext::trackShaderUAVs<dxmt::PipelineStage::Vertex>)>);
static_assert(std::is_member_function_pointer_v<
              decltype(&dxmt::ArgumentEncodingContext::trackShaderUAVs<dxmt::PipelineStage::Pixel>)>);
static_assert(std::is_member_function_pointer_v<
              decltype(&dxmt::ArgumentEncodingContext::trackShaderUAVs<dxmt::PipelineStage::Hull>)>);
static_assert(std::is_member_function_pointer_v<
              decltype(&dxmt::ArgumentEncodingContext::trackShaderUAVs<dxmt::PipelineStage::Domain>)>);
static_assert(std::is_member_function_pointer_v<
              decltype(&dxmt::ArgumentEncodingContext::trackShaderUAVs<dxmt::PipelineStage::Geometry>)>);
static_assert(std::is_member_function_pointer_v<
              decltype(&dxmt::ArgumentEncodingContext::trackShaderUAVs<dxmt::PipelineStage::Compute>)>);

struct FakeBinding {
  const void *RawPointer = nullptr;
};

struct FakeUAV {
  dxmt::GenericAccessTracker tracker{};
  dxmt::Rc<dxmt::Counter> counter;

  bool
  hasCounter() const {
    return bool(counter.ptr());
  }
};

struct FakeUAVBinding {
  FakeUAV *RawPointer = nullptr;
  FakeUAV *View = nullptr;
};

struct FakeShader {
  MTL_SHADER_REFLECTION reflection{};
  std::vector<MTL_SM50_SHADER_ARGUMENT> args{};
  bool null_managed = false;
};

} // namespace

namespace dxmt {

template <> struct redundant_binding_trait<FakeBinding> {
  static bool
  is_redundant(const FakeBinding &left, const FakeBinding &right) {
    return left.RawPointer == right.RawPointer;
  }
};

template <> struct redundant_binding_trait<FakeUAVBinding> {
  static bool
  is_redundant(const FakeUAVBinding &left, const FakeUAVBinding &right) {
    return left.RawPointer == right.RawPointer;
  }
};

} // namespace dxmt

namespace {

struct FakeStageState {
  dxmt::BindingSet<FakeBinding, 128> SRVs;
  dxmt::BindingSet<FakeBinding, 16> Samplers;
  dxmt::BindingSet<FakeBinding, 14> ConstantBuffers;
  const FakeShader *Shader = nullptr;
};

struct TestUAVHarness {
  dxmt::CounterPool counter_pool;
  std::array<FakeStageState, 6> stages{};
  dxmt::BindingSet<FakeUAVBinding, 64> om_uavs;
  dxmt::BindingSet<FakeUAVBinding, 64> cs_uavs;
  std::array<uint64_t, 5> non_pixel_uav_dirty_mask{};

  // Encoding / barrier telemetry
  bool optimize_state_updates = true;
  dxmt::EncoderId current_encoder_id = 64;
  dxmt::FenceSet wait_fences;
  dxmt::FenceSet wait_fences_vertex;
  dxmt::EncoderBarrierState barrier_state;
  uint64_t intrapass_barrier_control_bits = 0;

  uint32_t cb_argbuf_allocs = 0;
  uint32_t res_argbuf_allocs = 0;
  uint32_t encode_calls = 0;
  uint32_t track_calls = 0;
  uint32_t make_resident_calls = 0;
  uint32_t set_buffer_offset_calls = 0;
  uint32_t bind_output_buffer_calls = 0;
  uint32_t update_counter_calls = 0;
  uint32_t compute_barriers_emitted = 0;
  uint32_t render_tile_barriers_emitted = 0;

  std::array<uint64_t, 64> encoded_cs_counter_addrs{};
  std::array<uint64_t, 64> encoded_om_counter_addrs{};
  std::array<FakeUAV *, 64> enc_cs_uavs{};
  std::array<FakeUAV *, 64> enc_om_uavs{};

  explicit TestUAVHarness(WMT::Device dev) : counter_pool(dev) {}

  void
  newEncoder() {
    current_encoder_id += 2;
    wait_fences = {};
    wait_fences_vertex = {};
    barrier_state = {};
    om_uavs.set_dirty();
    cs_uavs.set_dirty();
    non_pixel_uav_dirty_mask.fill(~0ull);
  }

  void
  markNonPixelUAVSlotDirty(unsigned slot) {
    uint64_t bit = 1ull << slot;
    non_pixel_uav_dirty_mask[unsigned(dxmt::PipelineStage::Vertex)] |= bit;
    non_pixel_uav_dirty_mask[unsigned(dxmt::PipelineStage::Geometry)] |= bit;
    non_pixel_uav_dirty_mask[unsigned(dxmt::PipelineStage::Hull)] |= bit;
    non_pixel_uav_dirty_mask[unsigned(dxmt::PipelineStage::Domain)] |= bit;
  }

  void
  markOutputMergerUAVSlotDirty(unsigned slot) {
    om_uavs.set_dirty(slot);
    markNonPixelUAVSlotDirty(slot);
  }

  void
  updateUAVCounter(FakeUAV *uav, uint32_t initial_count) {
    if (!uav->hasCounter())
      return;
    ++update_counter_calls;
    counter_pool.updateCounter(uav->counter, initial_count);
    for (const auto &[slot, bound] : cs_uavs) {
      if (bound.RawPointer == uav)
        cs_uavs.set_dirty(slot);
    }
    for (const auto &[slot, bound] : om_uavs) {
      if (bound.RawPointer == uav)
        markOutputMergerUAVSlotDirty(slot);
    }
  }

  void
  setCSUAV(unsigned slot, FakeUAV *uav, uint32_t initial_count = ~0u) {
    if (uav) {
      bool replaced = false;
      auto &entry = cs_uavs.bind(slot, {uav, nullptr}, replaced);
      if (initial_count != ~0u)
        updateUAVCounter(uav, initial_count);
      if (!replaced) {
        if (initial_count != ~0u && uav->hasCounter()) {
          cs_uavs.set_dirty(slot);
          enc_cs_uavs[slot] = uav;
          ++bind_output_buffer_calls;
        }
        return;
      }
      entry.View = uav;
      enc_cs_uavs[slot] = uav;
      ++bind_output_buffer_calls;
    } else if (cs_uavs.unbind(slot)) {
      enc_cs_uavs[slot] = nullptr;
      ++bind_output_buffer_calls;
    }
  }

  void
  setOMUAV(unsigned slot, FakeUAV *uav, uint32_t initial_count = ~0u) {
    if (uav) {
      bool replaced = false;
      auto &entry = om_uavs.bind(slot, {uav, nullptr}, replaced);
      if (initial_count != ~0u)
        updateUAVCounter(uav, initial_count);
      if (!replaced) {
        if (initial_count != ~0u && uav->hasCounter()) {
          markOutputMergerUAVSlotDirty(slot);
          enc_om_uavs[slot] = uav;
          ++bind_output_buffer_calls;
        }
        return;
      }
      entry.View = uav;
      markNonPixelUAVSlotDirty(slot);
      enc_om_uavs[slot] = uav;
      ++bind_output_buffer_calls;
    } else if (om_uavs.unbind(slot)) {
      markNonPixelUAVSlotDirty(slot);
      enc_om_uavs[slot] = nullptr;
      ++bind_output_buffer_calls;
    }
  }

  template <dxmt::PipelineStage stage>
  void
  setShader(const FakeShader *shader) {
    auto &st = stages[unsigned(stage)];
    if (shader) {
      if (st.Shader == shader)
        return;
      st.Shader = shader;
      st.ConstantBuffers.set_dirty();
      st.SRVs.set_dirty();
      st.Samplers.set_dirty();
      if constexpr (stage == dxmt::PipelineStage::Compute) {
        cs_uavs.set_dirty();
      } else if constexpr (stage == dxmt::PipelineStage::Pixel) {
        om_uavs.set_dirty();
      } else if (!shader->null_managed && shader->reflection.UAVSlotMask) {
        non_pixel_uav_dirty_mask[unsigned(stage)] = ~0ull;
      }
    } else {
      st.Shader = nullptr;
    }
  }

  template <dxmt::PipelineStage stage>
  void
  accessUAVs(const FakeShader *shader, bool encode) {
    auto &enc_uavs = stage == dxmt::PipelineStage::Compute ? enc_cs_uavs : enc_om_uavs;
    auto &encoded_addrs =
        stage == dxmt::PipelineStage::Compute ? encoded_cs_counter_addrs : encoded_om_counter_addrs;
    for (const auto &arg : shader->args) {
      if (arg.Type != SM50BindingType::UAV)
        continue;
      auto *uav = enc_uavs[arg.SM50BindingSlot];
      if (!uav) {
        if (encode && (arg.Flags & MTL_SM50_SHADER_ARGUMENT_UAV_COUNTER))
          encoded_addrs[arg.SM50BindingSlot] = 0;
        continue;
      }
      int access_flags = ((arg.Flags >> 10) & 3) | dxmt::ResourceAccess::UAV;
      if constexpr (stage == dxmt::PipelineStage::Compute) {
        if (access_flags & dxmt::ResourceAccess::Write)
          uav->tracker.accessExclusive(current_encoder_id, wait_fences, barrier_state, true);
        else
          uav->tracker.accessShared(current_encoder_id, wait_fences, barrier_state);
      } else if constexpr (stage == dxmt::PipelineStage::Pixel) {
        if (access_flags & dxmt::ResourceAccess::Write)
          uav->tracker.accessExclusiveFragment(current_encoder_id, wait_fences, barrier_state, true);
        else
          uav->tracker.accessSharedFragment(current_encoder_id, wait_fences, barrier_state);
      } else {
        if (access_flags & dxmt::ResourceAccess::Write)
          uav->tracker.accessExclusivePreRaster(
              current_encoder_id - 1, wait_fences_vertex, barrier_state, true
          );
        else
          uav->tracker.accessSharedPreRaster(current_encoder_id - 1, wait_fences_vertex, barrier_state);
      }
      if (encode)
        ++make_resident_calls;
      if (arg.Flags & MTL_SM50_SHADER_ARGUMENT_UAV_COUNTER) {
        if (uav->hasCounter()) {
          auto *alloc = counter_pool.getCurrentAllocation(uav->counter);
          if (encode) {
            encoded_addrs[arg.SM50BindingSlot] = alloc->buffer()->gpuAddress() + alloc->offset();
            ++make_resident_calls;
          }
        } else if (encode) {
          encoded_addrs[arg.SM50BindingSlot] = 0;
        }
      }
    }
  }

  template <dxmt::PipelineStage stage>
  void
  uploadStage() {
    auto &st = stages[unsigned(stage)];
    if (!st.Shader || st.Shader->null_managed)
      return;
    const auto &refl = st.Shader->reflection;
    auto &uav_set = stage == dxmt::PipelineStage::Compute ? cs_uavs : om_uavs;

    bool dirty_cb = st.ConstantBuffers.any_dirty_masked(refl.ConstantBufferSlotMask);
    bool dirty_sampler = st.Samplers.any_dirty_masked(refl.SamplerSlotMask);
    bool dirty_srv = st.SRVs.any_dirty_masked(refl.SRVSlotMaskHi, refl.SRVSlotMaskLo);
    bool uav_bound = uav_set.any_bound_masked(refl.UAVSlotMask);
    bool dirty_uav = false;
    if constexpr (stage == dxmt::PipelineStage::Pixel || stage == dxmt::PipelineStage::Compute) {
      dirty_uav = uav_set.any_dirty_masked(refl.UAVSlotMask);
    } else {
      dirty_uav = (non_pixel_uav_dirty_mask[unsigned(stage)] & refl.UAVSlotMask) != 0;
    }
    if (!optimize_state_updates && !dirty_uav)
      dirty_uav = uav_bound;

    if (!dirty_cb && !dirty_sampler && !dirty_srv && !dirty_uav && !uav_bound)
      return;

    if (refl.NumConstantBuffers && dirty_cb) {
      ++cb_argbuf_allocs;
      st.ConstantBuffers.clear_dirty_mask(refl.ConstantBufferSlotMask);
    }

    if (refl.NumArguments) {
      if (dirty_sampler || dirty_srv || dirty_uav) {
        ++res_argbuf_allocs;
        ++encode_calls;
        ++set_buffer_offset_calls;
        accessUAVs<stage>(st.Shader, true);
        st.Samplers.clear_dirty_mask(refl.SamplerSlotMask);
        st.SRVs.clear_dirty_mask(refl.SRVSlotMaskHi, refl.SRVSlotMaskLo);
        if constexpr (stage == dxmt::PipelineStage::Pixel || stage == dxmt::PipelineStage::Compute) {
          uav_set.clear_dirty_mask(refl.UAVSlotMask);
        } else {
          non_pixel_uav_dirty_mask[unsigned(stage)] &= ~refl.UAVSlotMask;
        }
      } else if (uav_bound) {
        ++track_calls;
        accessUAVs<stage>(st.Shader, false);
      }
    }
  }

  void
  resolveComputeBarrier() {
    if (barrier_state.barrierSet & ~intrapass_barrier_control_bits) {
      ++compute_barriers_emitted;
      barrier_state.barrierSet = 0;
    }
  }

  void
  resolveRenderBarrier() {
    if (barrier_state.barrierSet & ~intrapass_barrier_control_bits) {
      ++render_tile_barriers_emitted;
      barrier_state.barrierSet = 0;
    }
  }

  void
  dispatch() {
    uploadStage<dxmt::PipelineStage::Compute>();
    resolveComputeBarrier();
  }

  void
  drawOrdinary() {
    uploadStage<dxmt::PipelineStage::Vertex>();
    uploadStage<dxmt::PipelineStage::Pixel>();
    resolveRenderBarrier();
  }

  void
  drawTessellation() {
    uploadStage<dxmt::PipelineStage::Vertex>();
    uploadStage<dxmt::PipelineStage::Pixel>();
    uploadStage<dxmt::PipelineStage::Hull>();
    uploadStage<dxmt::PipelineStage::Domain>();
    resolveRenderBarrier();
  }
};

FakeShader
make_shader(uint16_t cb_mask, uint64_t uav_mask, uint32_t flags, uint32_t slot = 0) {
  FakeShader s{};
  s.reflection.NumConstantBuffers = cb_mask ? 1u : 0u;
  s.reflection.ConstantBufferSlotMask = cb_mask;
  s.reflection.UAVSlotMask = uav_mask;
  if (uav_mask) {
    MTL_SM50_SHADER_ARGUMENT arg{};
    arg.Type = SM50BindingType::UAV;
    arg.SM50BindingSlot = slot;
    arg.Flags = static_cast<MTL_SM50_SHADER_ARGUMENT_FLAG>(flags);
    arg.StructurePtrOffset = 0;
    s.args.push_back(arg);
    s.reflection.NumArguments = 1;
    s.reflection.ArgumentTableQwords = 4;
  }
  return s;
}

void
test_clean_uav_skips_argbuf_and_preserves_barriers(WMT::Device dev) {
  TestUAVHarness h(dev);
  FakeShader cs_rw = make_shader(
      1u, 1ull << 0,
      MTL_SM50_SHADER_ARGUMENT_BUFFER | MTL_SM50_SHADER_ARGUMENT_READ_ACCESS | MTL_SM50_SHADER_ARGUMENT_WRITE_ACCESS
  );
  FakeShader cs_ro =
      make_shader(0u, 1ull << 0, MTL_SM50_SHADER_ARGUMENT_BUFFER | MTL_SM50_SHADER_ARGUMENT_READ_ACCESS);
  FakeUAV uav0{};
  FakeBinding cb0{&cs_rw};

  h.newEncoder();
  h.setShader<dxmt::PipelineStage::Compute>(&cs_rw);
  h.stages[unsigned(dxmt::PipelineStage::Compute)].ConstantBuffers.at(0) = cb0;
  h.stages[unsigned(dxmt::PipelineStage::Compute)].ConstantBuffers.set_dirty(0);
  h.setCSUAV(0, &uav0);

  // Dispatch 1: UAV is dirty -> allocates argbuf, encodes resources, emits SetBufferOffset.
  h.dispatch();
  assert(h.cb_argbuf_allocs == 1);
  assert(h.res_argbuf_allocs == 1);
  assert(h.encode_calls == 1);
  assert(h.track_calls == 0);
  assert(h.make_resident_calls == 1);
  assert(h.set_buffer_offset_calls == 1);
  assert(h.compute_barriers_emitted == 0);

  // Dispatch 2: only CB is dirty, UAV is bound & clean -> skips resource argbuf alloc, runs trackShaderUAVs,
  // and GenericAccessTracker triggers a WaW barrier between consecutive dispatches.
  h.stages[unsigned(dxmt::PipelineStage::Compute)].ConstantBuffers.set_dirty(0);
  h.dispatch();
  assert(h.cb_argbuf_allocs == 2);
  assert(h.res_argbuf_allocs == 1);
  assert(h.encode_calls == 1);
  assert(h.track_calls == 1);
  assert(h.make_resident_calls == 1);
  assert(h.set_buffer_offset_calls == 1);
  assert(h.compute_barriers_emitted == 1);

  // Dispatch 3 under BeginUAVOverlap: WaW barrier suppressed, still skips argbuf alloc.
  h.intrapass_barrier_control_bits = dxmt::kIntrapassControlBitIgnoreUAVWaW;
  h.dispatch();
  assert(h.res_argbuf_allocs == 1);
  assert(h.track_calls == 2);
  assert(h.compute_barriers_emitted == 1);

  // Dispatch 4 after EndUAVOverlap: WaW barrier resumes without needing any argbuf reallocation.
  h.intrapass_barrier_control_bits = 0;
  h.dispatch();
  assert(h.res_argbuf_allocs == 1);
  assert(h.track_calls == 3);
  assert(h.compute_barriers_emitted == 2);

  // Render pass (PS UAV) also skips argbuf alloc on clean UAV and emits tile barrier via trackShaderUAVs.
  FakeShader vs_plain = make_shader(1u, 0ull, 0u);
  FakeShader ps_rw = make_shader(
      1u, 1ull << 0,
      MTL_SM50_SHADER_ARGUMENT_TEXTURE | MTL_SM50_SHADER_ARGUMENT_TEXTURE_MINLOD_CLAMP |
          MTL_SM50_SHADER_ARGUMENT_READ_ACCESS | MTL_SM50_SHADER_ARGUMENT_WRITE_ACCESS
  );
  FakeUAV om_uav0{};
  h.newEncoder();
  h.setShader<dxmt::PipelineStage::Vertex>(&vs_plain);
  h.setShader<dxmt::PipelineStage::Pixel>(&ps_rw);
  h.setOMUAV(0, &om_uav0);

  h.drawOrdinary();
  assert(h.res_argbuf_allocs == 2);
  assert(h.encode_calls == 2);
  assert(h.render_tile_barriers_emitted == 0);

  h.stages[unsigned(dxmt::PipelineStage::Pixel)].ConstantBuffers.set_dirty(0);
  h.drawOrdinary();
  assert(h.res_argbuf_allocs == 2);
  assert(h.encode_calls == 2);
  assert(h.track_calls == 4);
  assert(h.render_tile_barriers_emitted == 1);

  h.intrapass_barrier_control_bits = dxmt::kIntrapassControlBitIgnoreUAVWaW;
  h.drawOrdinary();
  assert(h.res_argbuf_allocs == 2);
  assert(h.track_calls == 5);
  assert(h.render_tile_barriers_emitted == 1);

  h.intrapass_barrier_control_bits = 0;
  h.drawOrdinary();
  assert(h.res_argbuf_allocs == 2);
  assert(h.track_calls == 6);
  assert(h.render_tile_barriers_emitted == 2);

  // Read-after-write sets RW barrier even if WaW is ignored; read-after-read emits no barrier.
  h.newEncoder();
  h.setShader<dxmt::PipelineStage::Compute>(&cs_rw);
  h.dispatch();
  assert(h.encode_calls == 3);
  h.setShader<dxmt::PipelineStage::Compute>(&cs_ro);
  h.dispatch();
  assert(h.encode_calls == 4);
  assert(h.compute_barriers_emitted == 3); // RW from cs_rw -> cs_ro
  h.intrapass_barrier_control_bits = dxmt::kIntrapassControlBitIgnoreUAVWaW;
  h.dispatch();
  assert(h.encode_calls == 4);
  assert(h.track_calls == 7);
  assert(h.compute_barriers_emitted == 3); // RR emits no barrier
  // Under BeginUAVOverlap, writing after read STILL triggers RW barrier!
  h.newEncoder();
  h.setShader<dxmt::PipelineStage::Compute>(&cs_ro);
  h.dispatch();
  assert(h.encode_calls == 5);
  h.setShader<dxmt::PipelineStage::Compute>(&cs_rw);
  h.dispatch();
  assert(h.encode_calls == 6);
  assert(h.compute_barriers_emitted == 4); // RW from cs_ro -> cs_rw
  h.intrapass_barrier_control_bits = 0;

  // Unbinding UAV (dirty_uav == true, uav_bound == false) re-encodes once to zero descriptor, then goes idle.
  h.setCSUAV(0, nullptr);
  h.dispatch();
  assert(h.encode_calls == 7);
  h.dispatch();
  assert(h.encode_calls == 7);
  assert(h.track_calls == 7);

  // optimize_state_updates = false preserves legacy full argbuf re-encode behavior.
  h.optimize_state_updates = false;
  h.setCSUAV(0, &uav0);
  h.dispatch();
  assert(h.encode_calls == 8);
  h.dispatch();
  assert(h.encode_calls == 9);
}

void
test_set_shader_uav_dirty_scoping(WMT::Device dev) {
  TestUAVHarness h(dev);
  FakeShader vs_a = make_shader(0u, 0ull, 0u);
  FakeShader vs_b = make_shader(0u, 0ull, 0u);
  FakeShader gs_null{};
  gs_null.null_managed = true;
  FakeShader ps_uav = make_shader(
      0u, 1ull << 0,
      MTL_SM50_SHADER_ARGUMENT_BUFFER | MTL_SM50_SHADER_ARGUMENT_READ_ACCESS | MTL_SM50_SHADER_ARGUMENT_WRITE_ACCESS
  );
  FakeShader ps_uav_alt = make_shader(
      0u, 1ull << 0,
      MTL_SM50_SHADER_ARGUMENT_BUFFER | MTL_SM50_SHADER_ARGUMENT_READ_ACCESS | MTL_SM50_SHADER_ARGUMENT_WRITE_ACCESS
  );
  FakeUAV om_uav0{};

  h.newEncoder();
  h.setShader<dxmt::PipelineStage::Vertex>(&vs_a);
  h.setShader<dxmt::PipelineStage::Pixel>(&ps_uav);
  h.setOMUAV(0, &om_uav0);

  h.drawOrdinary();
  assert(h.encode_calls == 1);
  assert(h.res_argbuf_allocs == 1);

  // Swapping VS (and binding/unbinding stream-out NullGeometryShader) must NOT dirty PS UAVs.
  h.setShader<dxmt::PipelineStage::Vertex>(&vs_b);
  h.setShader<dxmt::PipelineStage::Geometry>(&gs_null);
  assert(!h.om_uavs.test_dirty(0));
  h.drawOrdinary();
  assert(h.encode_calls == 1);
  assert(h.res_argbuf_allocs == 1);
  assert(h.track_calls == 1);

  // Swapping PS MUST dirty PS UAVs so the new PS gets its fragment argument table encoded.
  h.setShader<dxmt::PipelineStage::Pixel>(&ps_uav_alt);
  assert(h.om_uavs.test_dirty(0));
  h.drawOrdinary();
  assert(h.encode_calls == 2);
  assert(h.res_argbuf_allocs == 2);

  // Next draw with the new PS skips argbuf alloc again.
  h.drawOrdinary();
  assert(h.encode_calls == 2);
  assert(h.track_calls == 2);

  // Non-PS graphics stage with UAVSlotMask != 0: Pixel clearing OutputMerger.UAVs in PreDraw
  // must NOT lose Hull/Domain's UAV dirty bits, and swapping VS with UAVSlotMask != 0 only dirties VS.
  FakeShader ds_uav = make_shader(
      0u, 1ull << 0,
      MTL_SM50_SHADER_ARGUMENT_BUFFER | MTL_SM50_SHADER_ARGUMENT_READ_ACCESS | MTL_SM50_SHADER_ARGUMENT_WRITE_ACCESS
  );
  FakeShader vs_uav = make_shader(
      0u, 1ull << 0,
      MTL_SM50_SHADER_ARGUMENT_BUFFER | MTL_SM50_SHADER_ARGUMENT_READ_ACCESS | MTL_SM50_SHADER_ARGUMENT_WRITE_ACCESS
  );
  FakeShader vs_uav_b = make_shader(
      0u, 1ull << 0,
      MTL_SM50_SHADER_ARGUMENT_BUFFER | MTL_SM50_SHADER_ARGUMENT_READ_ACCESS | MTL_SM50_SHADER_ARGUMENT_WRITE_ACCESS
  );
  h.newEncoder();
  h.setShader<dxmt::PipelineStage::Vertex>(&vs_uav);
  h.setShader<dxmt::PipelineStage::Domain>(&ds_uav);
  h.setShader<dxmt::PipelineStage::Pixel>(&ps_uav);
  h.drawTessellation();
  // Vertex, Pixel, Domain each encoded once (3 total).
  assert(h.encode_calls == 5);

  // Steady-state tessellation draw: all 3 skip argbuf alloc and use trackShaderUAVs.
  h.drawTessellation();
  assert(h.encode_calls == 5);
  assert(h.track_calls == 5);

  // Swap VS (with UAVSlotMask != 0): only VS re-encodes; Pixel and Domain skip argbuf alloc!
  h.setShader<dxmt::PipelineStage::Vertex>(&vs_uav_b);
  h.drawTessellation();
  assert(h.encode_calls == 6);
  assert(h.track_calls == 7);
}

void
test_counter_rebind_on_non_replaced_uav(WMT::Device dev) {
  TestUAVHarness h(dev);
  FakeShader cs_counter = make_shader(
      0u, 1ull << 0,
      MTL_SM50_SHADER_ARGUMENT_BUFFER | MTL_SM50_SHADER_ARGUMENT_UAV_COUNTER |
          MTL_SM50_SHADER_ARGUMENT_READ_ACCESS | MTL_SM50_SHADER_ARGUMENT_WRITE_ACCESS
  );
  FakeShader ps_counter = make_shader(
      0u, 1ull << 0,
      MTL_SM50_SHADER_ARGUMENT_BUFFER | MTL_SM50_SHADER_ARGUMENT_UAV_COUNTER |
          MTL_SM50_SHADER_ARGUMENT_READ_ACCESS | MTL_SM50_SHADER_ARGUMENT_WRITE_ACCESS
  );
  FakeShader cs_no_counter = make_shader(
      0u, 1ull << 0,
      MTL_SM50_SHADER_ARGUMENT_BUFFER | MTL_SM50_SHADER_ARGUMENT_READ_ACCESS | MTL_SM50_SHADER_ARGUMENT_WRITE_ACCESS
  );

  FakeUAV uav_with_counter{};
  uav_with_counter.counter = new dxmt::Counter();
  FakeUAV uav_plain{};

  // 1. Initial bind on CS with InitialCount = 10 -> allocates CounterAllocation #1.
  h.newEncoder();
  h.setShader<dxmt::PipelineStage::Compute>(&cs_counter);
  h.setCSUAV(0, &uav_with_counter, 10u);
  h.dispatch();
  assert(h.encode_calls == 1);
  assert(h.update_counter_calls == 1);

  auto *alloc1 = h.counter_pool.getCurrentAllocation(uav_with_counter.counter);
  uint64_t addr1 = alloc1->buffer()->gpuAddress() + alloc1->offset();
  assert(h.encoded_cs_counter_addrs[0] == addr1);
  assert(read_mock_u32(alloc1->buffer()->buffer().handle, alloc1->offset()) == 10u);

  // 2. Re-bind SAME UAV with InitialCount = ~0u -> !replaced, counter unchanged, fast-path active.
  h.setCSUAV(0, &uav_with_counter, ~0u);
  assert(!h.cs_uavs.test_dirty(0));
  h.dispatch();
  assert(h.encode_calls == 1);
  assert(h.track_calls == 1);
  assert(h.update_counter_calls == 1);
  assert(h.encoded_cs_counter_addrs[0] == addr1);

  // 3. Re-bind SAME UAV with InitialCount = 42 -> !replaced && InitialCount != ~0u && hasCounter():
  //    allocates a NEW CounterAllocation offset, marks slot dirty, re-binds counter, and updates argbuf!
  uint32_t binds_before = h.bind_output_buffer_calls;
  h.setCSUAV(0, &uav_with_counter, 42u);
  assert(h.cs_uavs.test_dirty(0));
  assert(h.bind_output_buffer_calls == binds_before + 1);
  assert(h.update_counter_calls == 2);

  auto *alloc2 = h.counter_pool.getCurrentAllocation(uav_with_counter.counter);
  uint64_t addr2 = alloc2->buffer()->gpuAddress() + alloc2->offset();
  assert(alloc2 != alloc1);
  assert(alloc2->offset() != alloc1->offset());
  assert(read_mock_u32(alloc2->buffer()->buffer().handle, alloc2->offset()) == 42u);

  h.dispatch();
  assert(h.encode_calls == 2);
  assert(h.encoded_cs_counter_addrs[0] == addr2);

  // 4. Same check for OMSetRenderTargetsAndUnorderedAccessViews (!replaced && InitialCount != ~0u).
  h.newEncoder();
  h.setShader<dxmt::PipelineStage::Pixel>(&ps_counter);
  h.setOMUAV(0, &uav_with_counter, 7u);
  h.drawOrdinary();
  assert(h.encode_calls == 3);
  auto *alloc3 = h.counter_pool.getCurrentAllocation(uav_with_counter.counter);
  uint64_t addr3 = alloc3->buffer()->gpuAddress() + alloc3->offset();
  assert(h.encoded_om_counter_addrs[0] == addr3);
  assert(read_mock_u32(alloc3->buffer()->buffer().handle, alloc3->offset()) == 7u);

  uint32_t om_binds_before = h.bind_output_buffer_calls;
  h.setOMUAV(0, &uav_with_counter, 99u);
  assert(h.om_uavs.test_dirty(0));
  assert(h.bind_output_buffer_calls == om_binds_before + 1);
  auto *alloc4 = h.counter_pool.getCurrentAllocation(uav_with_counter.counter);
  uint64_t addr4 = alloc4->buffer()->gpuAddress() + alloc4->offset();
  assert(alloc4 != alloc3);
  assert(alloc4->offset() != alloc3->offset());
  assert(read_mock_u32(alloc4->buffer()->buffer().handle, alloc4->offset()) == 99u);

  h.drawOrdinary();
  assert(h.encode_calls == 4);
  assert(h.encoded_om_counter_addrs[0] == addr4);

  // 5. Cross-stage counter update: updating counter via CS while UAV is also bound on OM dirties OM too.
  h.cs_uavs.clear_dirty();
  h.om_uavs.clear_dirty();
  h.setCSUAV(0, &uav_with_counter, 123u);
  assert(h.cs_uavs.test_dirty(0));
  assert(h.om_uavs.test_dirty(0));

  // 6. Re-bind SAME non-counter UAV with InitialCount = 0 stays clean.
  h.setShader<dxmt::PipelineStage::Compute>(&cs_no_counter);
  h.setCSUAV(0, &uav_plain, 0u);
  h.dispatch();
  assert(h.encode_calls == 5);
  h.setCSUAV(0, &uav_plain, 0u);
  assert(!h.cs_uavs.test_dirty(0));
  h.dispatch();
  assert(h.encode_calls == 5);
  assert(h.track_calls == 2);
}

std::string
read_text_file(const char *path) {
  std::ifstream in(path);
  assert(in.good());
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void
test_source_invariants(const char *ctx_impl_path, const char *dxmt_ctx_hpp_path, const char *dxmt_ctx_cpp_path) {
  std::string impl = read_text_file(ctx_impl_path);
  std::string ctx_hpp = read_text_file(dxmt_ctx_hpp_path);
  std::string ctx_cpp = read_text_file(dxmt_ctx_cpp_path);

  // UploadShaderStageResourceBinding uses any_dirty_masked and calls trackShaderUAVs when clean+bound.
  assert(impl.find("UAVBindingSet.any_dirty_masked(reflection->UAVSlotMask)") != std::string::npos);
  assert(impl.find("enc.trackShaderUAVs<stage>(reflection, arg);") != std::string::npos);

  // SetShader scopes UAV dirtying to Compute / Pixel (and guards null GetManagedShader()).
  assert(impl.find("else if constexpr (stage == PipelineStage::Pixel)") != std::string::npos);
  assert(impl.find("managed && managed->reflection().UAVSlotMask") != std::string::npos);

  // Both *SetUnorderedAccessViews paths re-dirty & re-bind when !replaced && InitialCount != ~0u && pUAV->hasCounter().
  size_t first_counter_fix = impl.find("if (InitialCount != ~0u && pUAV->hasCounter())");
  assert(first_counter_fix != std::string::npos);
  size_t second_counter_fix = impl.find("if (InitialCount != ~0u && pUAV->hasCounter())", first_counter_fix + 1);
  assert(second_counter_fix != std::string::npos);
  assert(impl.find("EmitBindUnorderedAccessView<PipelineStage::Compute>(Slot, pUAV);") != std::string::npos);
  assert(impl.find("EmitBindUnorderedAccessView<PipelineStage::Pixel>(Slot, pUAV);") != std::string::npos);

  // dxmt_context.{hpp,cpp} declares, defines, and instantiates trackShaderUAVs without encode-only work.
  assert(ctx_hpp.find("void trackShaderUAVs(") != std::string::npos);
  assert(ctx_cpp.find("ArgumentEncodingContext::trackShaderUAVs(") != std::string::npos);
  assert(ctx_cpp.find("ArgumentEncodingContext::trackShaderUAVs<PipelineStage::Pixel>") != std::string::npos);
  assert(ctx_cpp.find("ArgumentEncodingContext::trackShaderUAVs<PipelineStage::Compute>") != std::string::npos);
  assert(ctx_cpp.find("processShaderUAVArgument<stage, PipelineKind::Ordinary, false>") != std::string::npos);
}

} // namespace

int
main(int argc, char **argv) {
  assert(argc == 4);
  WMT::Device dev(obj_handle_t(1));
  test_clean_uav_skips_argbuf_and_preserves_barriers(dev);
  test_set_shader_uav_dirty_scoping(dev);
  test_counter_rebind_on_non_replaced_uav(dev);
  test_source_invariants(argv[1], argv[2], argv[3]);
  return 0;
}
