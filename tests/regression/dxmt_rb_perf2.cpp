#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../../src/dxmt/dxmt_allocation.hpp"
#include "../../src/dxmt/dxmt_buffer.hpp"
#include "../../src/dxmt/dxmt_buffer_pool.hpp"
#include "../../src/dxmt/dxmt_command_list.hpp"
#include "../../src/dxmt/dxmt_command_queue.hpp"
#include "../../src/dxmt/dxmt_context.hpp"
#include "../../src/dxmt/dxmt_dynamic.hpp"
#include "../../src/dxmt/dxmt_format.hpp"
#include "../../src/dxmt/dxmt_residency.hpp"
#include "../../src/dxmt/dxmt_staging.hpp"
#include "../../src/dxmt/dxmt_texture.hpp"
#include "../../src/util/config/config.hpp"
#include "../../src/util/log/log.hpp"
#include "../../src/util/util_env.hpp"
#include "../../src/util/wsi_platform.hpp"
#include "airconv_public.h"

namespace {

enum class MockKind {
  Device,
  Buffer,
  Texture,
  View,
  Encoder,
  CmdBuf,
  Fence,
  Event,
  Sampler,
};

struct MockObj {
  MockKind kind;
  uint32_t refcount = 1;
  uint64_t gpu_address = 0;
  std::vector<uint8_t> storage;
};

struct RecordedRenderPass {
  WMTRenderPassInfo info{};
  obj_handle_t encoder = 0;
};

struct RecordedComputeCmd {
  WMTComputeCommandType type{};
  uint64_t buffer = 0;
  uint64_t offset = 0;
  uint8_t index = 0;
};

struct RecordedComputeEncoder {
  obj_handle_t encoder = 0;
  std::vector<RecordedComputeCmd> cmds;
};

static uint64_t g_next_handle = 100;
static std::unordered_map<obj_handle_t, MockObj> g_objs;
static std::unordered_map<obj_handle_t, std::unordered_set<obj_handle_t>> g_residency_committed;
static std::unordered_map<obj_handle_t, std::unordered_set<obj_handle_t>> g_residency_staged;
static uint32_t g_residency_add_calls = 0;
static uint32_t g_residency_remove_calls = 0;
static std::vector<RecordedRenderPass> g_render_passes;
static std::vector<RecordedComputeEncoder> g_compute_encoders;

obj_handle_t
alloc_obj(MockKind k) {
  obj_handle_t h = g_next_handle++;
  g_objs.emplace(h, MockObj{k, 1, h * 0x1000ull, {}});
  return h;
}

std::string
read_text(const char *path) {
  std::ifstream ifs(path);
  assert(ifs.good());
  return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

} // namespace

namespace dxmt {

void
Logger::warn(const std::string &) {}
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
Config::getOptionValue(const char *option) const {
  if (std::strcmp(option, "dxmt.poolLinearTextureBuffers") == 0)
    return "True";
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

namespace env {
std::string
getEnvVar(const char *) {
  return "";
}
} // namespace env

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

uint32_t
DepthStencilPlanarFlags(WMTPixelFormat format) {
  switch (format) {
  case WMTPixelFormatDepth32Float:
  case WMTPixelFormatDepth16Unorm:
    return 1;
  case WMTPixelFormatStencil8:
    return 2;
  case WMTPixelFormatDepth24Unorm_Stencil8:
  case WMTPixelFormatDepth32Float_Stencil8:
    return 3;
  default:
    return 0;
  }
}

uint32_t
MTLGetTexelSize(WMTPixelFormat) {
  return 4;
}

WMTPixelFormat
MTLGetUnsignedIntegerFormat(WMTPixelFormat format) {
  return format;
}

void
SanitizeRTVClearColor(WMTPixelFormat, WMTClearColor &) {}

InternalCommandLibrary::InternalCommandLibrary(WMT::Device) {}

EmulatedCommandContext::EmulatedCommandContext(WMT::Device, InternalCommandLibrary &, ArgumentEncodingContext &ctx) :
    ctx(ctx) {}

DepthStencilBlitContext::DepthStencilBlitContext(
    WMT::Device device, InternalCommandLibrary &, ArgumentEncodingContext &ctx
) :
    ctx_(ctx),
    device_(device) {}

void
DepthStencilBlitContext::copyFromBuffer(
    const Rc<Buffer> &, uint64_t, uint64_t, uint32_t, uint32_t, const Rc<Texture> &, uint32_t, uint32_t, bool
) {}

void
DepthStencilBlitContext::copyFromTexture(
    const Rc<Texture> &, uint32_t, uint32_t, const Rc<Buffer> &, uint64_t, uint64_t, uint32_t, uint32_t, bool
) {}

MTLFXMVScaleContext::MTLFXMVScaleContext(
    WMT::Device device, InternalCommandLibrary &, ArgumentEncodingContext &ctx
) :
    ctx_(ctx),
    device_(device) {}

void
MTLFXMVScaleContext::dispatch(
    const Rc<Texture> &, TextureViewKey, const Rc<Texture> &, TextureViewKey, float, float
) {}

TileBarrierContext::TileBarrierContext(
    WMT::Device device, InternalCommandLibrary &, ArgumentEncodingContext &ctx
) :
    ctx_(ctx),
    device_(device) {}

void
TileBarrierContext::dispatch() {}

WMT::MetalDrawable
Presenter::encodeCommands(
    WMT::CommandBuffer, WMT::Texture, uint32_t, uint32_t, DXMTPresentMetadata, const obj_handle_t *, size_t,
    const obj_handle_t *, size_t
) {
  return {};
}

CaptureState::CaptureState() = default;

void
Sampler::decRef() {
  if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u) {
    std::atomic_thread_fence(std::memory_order_acquire);
    delete this;
  }
}

void
SpatialScaler::incRef() {
  refcount_.fetch_add(1u, std::memory_order_relaxed);
}

void
SpatialScaler::decRef() {
  if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u) {
    std::atomic_thread_fence(std::memory_order_acquire);
    delete this;
  }
}

void
TemporalScaler::incRef() {
  refcount_.fetch_add(1u, std::memory_order_relaxed);
}

void
TemporalScaler::decRef() {
  if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u) {
    std::atomic_thread_fence(std::memory_order_acquire);
    delete this;
  }
}

CommandQueue::CommandQueue(WMT::Device device) :
    device(device),
    staging_allocator({device, WMTResourceHazardTrackingModeUntracked, false}),
    copy_temp_allocator({device, WMTResourceHazardTrackingModeUntracked | WMTResourceStorageModePrivate}),
    argbuf_allocator({device, WMTResourceHazardTrackingModeUntracked, false}),
    cpu_command_allocator({}),
    reftracker_storage_allocator({}),
    cmd_library(device),
    argument_encoding_ctx(*this, device, cmd_library),
    initializer(device),
    counter_pool(device) {}

CommandQueue::~CommandQueue() = default;

void
CommandQueue::RetainSlow(uint64_t, Allocation *) {}

} // namespace dxmt

extern "C" void
NSObject_retain(obj_handle_t obj) {
  if (!obj)
    return;
  auto it = g_objs.find(obj);
  if (it != g_objs.end())
    ++it->second.refcount;
}

extern "C" void
NSObject_release(obj_handle_t obj) {
  if (!obj)
    return;
  auto it = g_objs.find(obj);
  if (it == g_objs.end())
    return;
  assert(it->second.refcount > 0);
  if (--it->second.refcount == 0)
    g_objs.erase(it);
}

extern "C" bool
MTLDevice_hasUnifiedMemory(obj_handle_t) {
  return true;
}

extern "C" bool
MTLDevice_supportsFamily(obj_handle_t, enum WMTGPUFamily) {
  return true;
}

extern "C" obj_handle_t
MTLDevice_newBuffer(obj_handle_t, struct WMTBufferInfo *info) {
  obj_handle_t h = alloc_obj(MockKind::Buffer);
  auto &obj = g_objs[h];
  if ((info->options & 0xf0) != WMTResourceStorageModePrivate) {
    obj.storage.assign(static_cast<size_t>(info->length), 0);
    info->memory.set(obj.storage.data());
  } else {
    info->memory.set(nullptr);
  }
  info->gpu_address = obj.gpu_address;
  return h;
}

extern "C" obj_handle_t
MTLHeap_newBuffer(obj_handle_t, struct WMTBufferInfo *info, uint64_t) {
  return MTLDevice_newBuffer(0, info);
}

extern "C" obj_handle_t
MTLDevice_newTexture(obj_handle_t, struct WMTTextureInfo *info) {
  obj_handle_t h = alloc_obj(MockKind::Texture);
  info->gpu_resource_id = h * 0x100ull;
  return h;
}

extern "C" obj_handle_t
MTLDevice_newSharedTexture(obj_handle_t, struct WMTTextureInfo *info) {
  return MTLDevice_newTexture(0, info);
}

extern "C" obj_handle_t
MTLHeap_newTexture(obj_handle_t, struct WMTTextureInfo *info, uint64_t) {
  return MTLDevice_newTexture(0, info);
}

extern "C" obj_handle_t
MTLBuffer_newTexture(obj_handle_t, struct WMTTextureInfo *info, uint64_t, uint64_t) {
  obj_handle_t h = alloc_obj(MockKind::Texture);
  info->gpu_resource_id = h * 0x100ull;
  return h;
}

extern "C" obj_handle_t
MTLTexture_newTextureView(
    obj_handle_t, enum WMTPixelFormat, enum WMTTextureType, uint16_t, uint16_t, uint16_t, uint16_t,
    struct WMTTextureSwizzleChannels, uint64_t *gpu_resource_id
) {
  obj_handle_t h = alloc_obj(MockKind::View);
  if (gpu_resource_id)
    *gpu_resource_id = h * 0x100ull;
  return h;
}

extern "C" void
MTLTexture_replaceRegion(
    obj_handle_t, struct WMTOrigin, struct WMTSize, uint64_t, uint64_t, struct WMTMemoryPointer, uint64_t, uint64_t
) {}

extern "C" void
MTLBuffer_didModifyRange(obj_handle_t, uint64_t, uint64_t) {}

extern "C" void
MTLBuffer_updateContents(obj_handle_t, uint64_t, struct WMTConstMemoryPointer, uint64_t) {}

extern "C" obj_handle_t
MTLDevice_newSharedEvent(obj_handle_t) {
  return alloc_obj(MockKind::Event);
}

extern "C" uint64_t
MTLSharedEvent_signaledValue(obj_handle_t) {
  return 0;
}

extern "C" bool
MTLSharedEvent_waitUntilSignaledValue(obj_handle_t, uint64_t, uint64_t) {
  return true;
}

extern "C" obj_handle_t
NSAutoreleasePool_alloc_init() {
  return 0;
}

extern "C" obj_handle_t
MTLDevice_newDepthStencilState(obj_handle_t, const struct WMTDepthStencilInfo *) {
  return alloc_obj(MockKind::Sampler);
}

extern "C" obj_handle_t
MTLDevice_newComputePipelineState(obj_handle_t, const struct WMTComputePipelineInfo *, obj_handle_t *err_out) {
  if (err_out)
    *err_out = 0;
  return alloc_obj(MockKind::Sampler);
}

extern "C" obj_handle_t
MTLLibrary_newFunction(obj_handle_t, const char *) {
  return alloc_obj(MockKind::Sampler);
}

extern "C" obj_handle_t
NSString_alloc_init(const char *, enum WMTStringEncoding) {
  return alloc_obj(MockKind::Sampler);
}

extern "C" uint32_t
NSString_getCString(obj_handle_t, char *buffer, uint64_t maxLength, enum WMTStringEncoding) {
  if (buffer && maxLength)
    buffer[0] = '\0';
  return 1;
}

extern "C" uint64_t
NSString_lengthOfBytesUsingEncoding(obj_handle_t, enum WMTStringEncoding) {
  return 0;
}

extern "C" obj_handle_t
NSObject_description(obj_handle_t) {
  return alloc_obj(MockKind::Sampler);
}

extern "C" uint64_t
MTLCommandBuffer_property(obj_handle_t, enum WMTCommandBufferProperty) {
  return 0;
}

extern "C" obj_handle_t
MTLDevice_newSamplerState(obj_handle_t, struct WMTSamplerInfo *info) {
  obj_handle_t h = alloc_obj(MockKind::Sampler);
  info->gpu_resource_id = h * 0x100ull;
  return h;
}

extern "C" obj_handle_t
MTLDevice_newEvent(obj_handle_t) {
  return alloc_obj(MockKind::Event);
}

extern "C" obj_handle_t
MTLDevice_newFence(obj_handle_t) {
  return alloc_obj(MockKind::Fence);
}

extern "C" obj_handle_t
MTLDevice_newCommandQueue(obj_handle_t, uint64_t) {
  return alloc_obj(MockKind::Device);
}

extern "C" obj_handle_t
MTLCommandQueue_commandBuffer(obj_handle_t) {
  return alloc_obj(MockKind::CmdBuf);
}

extern "C" void
MTLCommandBuffer_commit(obj_handle_t) {}

extern "C" void
MTLCommandBuffer_encodeSignalEvent(obj_handle_t, obj_handle_t, uint64_t) {}

extern "C" void
MTLCommandBuffer_encodeWaitForEvent(obj_handle_t, obj_handle_t, uint64_t) {}

extern "C" void
MTLCommandBuffer_presentDrawable(obj_handle_t, obj_handle_t) {}

extern "C" void
MTLCommandBuffer_presentDrawableAfterMinimumDuration(obj_handle_t, obj_handle_t, double) {}

extern "C" void
MTLCommandBuffer_encodeSpatialScale(obj_handle_t, obj_handle_t, obj_handle_t, obj_handle_t, obj_handle_t) {}

extern "C" void
MTLCommandBuffer_encodeTemporalScale(
    obj_handle_t, obj_handle_t, obj_handle_t, obj_handle_t, obj_handle_t, obj_handle_t, obj_handle_t, obj_handle_t,
    const struct WMTFXTemporalScalerProps *
) {}

extern "C" obj_handle_t
MTLCommandBuffer_renderCommandEncoder(obj_handle_t, struct WMTRenderPassInfo *info) {
  obj_handle_t h = alloc_obj(MockKind::Encoder);
  g_render_passes.push_back({*info, h});
  return h;
}

extern "C" obj_handle_t
MTLCommandBuffer_computeCommandEncoder(obj_handle_t, bool) {
  obj_handle_t h = alloc_obj(MockKind::Encoder);
  g_compute_encoders.push_back({h, {}});
  return h;
}

extern "C" obj_handle_t
MTLCommandBuffer_blitCommandEncoder(obj_handle_t) {
  return alloc_obj(MockKind::Encoder);
}

extern "C" obj_handle_t
MTLCommandBuffer_blitCommandEncoderWithSampleBuffers(obj_handle_t, struct WMTSampleBufferAttachmentInfo *, uint64_t) {
  return alloc_obj(MockKind::Encoder);
}

extern "C" void
MTLRenderCommandEncoder_encodeCommands(obj_handle_t, const struct wmtcmd_base *) {}

extern "C" void
MTLComputeCommandEncoder_encodeCommands(obj_handle_t encoder, const struct wmtcmd_base *head) {
  for (auto &enc : g_compute_encoders) {
    if (enc.encoder == encoder) {
      struct wmtcmd_base *cur = const_cast<struct wmtcmd_base *>(head);
      while (cur) {
        RecordedComputeCmd rec{};
        rec.type = static_cast<WMTComputeCommandType>(cur->type);
        if (rec.type == WMTComputeCommandSetBuffer) {
          const auto *sb = reinterpret_cast<const wmtcmd_compute_setbuffer *>(cur);
          rec.buffer = sb->buffer;
          rec.offset = sb->offset;
          rec.index = sb->index;
        } else if (rec.type == WMTComputeCommandSetBufferOffset) {
          const auto *sbo = reinterpret_cast<const wmtcmd_compute_setbufferoffset *>(cur);
          rec.offset = sbo->offset;
          rec.index = sbo->index;
        } else if (rec.type == WMTComputeCommandSetBytes) {
          const auto *sby = reinterpret_cast<const wmtcmd_compute_setbytes *>(cur);
          rec.index = sby->index;
        }
        enc.cmds.push_back(rec);
        cur = static_cast<struct wmtcmd_base *>(cur->next.get());
      }
      break;
    }
  }
}

extern "C" void
MTLBlitCommandEncoder_encodeCommands(obj_handle_t, const struct wmtcmd_base *) {}

extern "C" void
MTLRenderCommandEncoder_useResource(obj_handle_t, obj_handle_t, enum WMTResourceUsage, enum WMTRenderStages) {}

extern "C" void
MTLRenderCommandEncoder_memoryBarrier(obj_handle_t, enum WMTBarrierScope, enum WMTRenderStages, enum WMTRenderStages) {}

extern "C" void
MTLCommandEncoder_setLabel(obj_handle_t, obj_handle_t) {}

extern "C" obj_handle_t
WMTString_alloc(const char *, enum WMTStringEncoding) {
  return alloc_obj(MockKind::Sampler);
}

extern "C" const char *
WMTString_getUTF8String(obj_handle_t) {
  return "";
}

extern "C" obj_handle_t
WMTError_description(obj_handle_t) {
  return 0;
}

extern "C" obj_handle_t
MTLDevice_newCounterSampleBuffer(obj_handle_t, uint64_t, bool) {
  return 0;
}

extern "C" void
MTLCounterSampleBuffer_resolveCounterRange(obj_handle_t, uint32_t, uint32_t, void *, uint64_t) {}

extern "C" uint64_t
MTLCommandBuffer_gpuEndTime(obj_handle_t) {
  return 0;
}

extern "C" void
MTLResidencySet_addAllocations(obj_handle_t set, const obj_handle_t *allocs, uint64_t count) {
  ++g_residency_add_calls;
  for (uint64_t i = 0; i < count; ++i)
    g_residency_staged[set].insert(allocs[i]);
}

extern "C" void
MTLResidencySet_removeAllocations(obj_handle_t set, const obj_handle_t *allocs, uint64_t count) {
  ++g_residency_remove_calls;
  for (uint64_t i = 0; i < count; ++i)
    g_residency_staged[set].erase(allocs[i]);
}

extern "C" void
MTLResidencySet_removeAllAllocations(obj_handle_t set) {
  g_residency_staged[set].clear();
}

extern "C" void
MTLResidencySet_commit(obj_handle_t set) {
  g_residency_committed[set] = g_residency_staged[set];
}

namespace {

void
test_residency_fast_paths() {
  using namespace dxmt;
  g_residency_add_calls = 0;
  g_residency_remove_calls = 0;

  WMT::Device dev{alloc_obj(MockKind::Device)};
  ResidencyBudget budget{
      .max_alloc_bytes = 8192,
      .max_total_bytes = 12288,
      .max_pending_removal_bytes = 65536,
  };
  const obj_handle_t kSetA = 5001;
  const obj_handle_t kSetB = 5002;
  Rc<ResidencySetTracker> tracker = new ResidencySetTracker(WMT::Reference<WMT::ResidencySet>(kSetA), budget);
  assert(tracker->maxAllocBytes() == 8192);
  const uint64_t ep0 = tracker->budgetEpoch();
  assert(ep0 >= 1);

  // Removing unknown or 0-byte allocation must not bump budgetEpoch().
  WMT::Allocation zero_alloc{alloc_obj(MockKind::Buffer)};
  tracker->add(zero_alloc, 0, 1);
  assert(tracker->budgetEpoch() == ep0);
  tracker->remove(zero_alloc, 0);
  assert(tracker->budgetEpoch() == ep0);
  WMT::Allocation unknown_alloc{alloc_obj(MockKind::Buffer)};
  tracker->remove(unknown_alloc, 4096);
  assert(tracker->budgetEpoch() == ep0);

  // Allocation exceeding maxAllocBytes() fast-returns false and marks TransientUpload without add().
  Rc<Buffer> huge_buf = new Buffer(16384, dev);
  auto huge_alloc = huge_buf->allocate(Flags<BufferAllocationFlag>{});
  assert(huge_alloc->residencyHint() == ResidencyHint::Persistent);
  assert(!huge_alloc->tryUseResidencySet(tracker.ptr(), huge_alloc->buffer(), huge_alloc->length(), 1));
  assert(huge_alloc->residencyHint() == ResidencyHint::TransientUpload);
  assert(tracker->residentBytes() == 0);
  assert(tracker->budgetEpoch() == ep0);

  // Cross-queue oversize refusal still detaches previous tracker.
  ResidencyBudget big_budget{.max_alloc_bytes = 65536, .max_total_bytes = 65536, .max_pending_removal_bytes = 65536};
  Rc<ResidencySetTracker> big_tracker = new ResidencySetTracker(WMT::Reference<WMT::ResidencySet>(kSetB), big_budget);
  auto xq_alloc = huge_buf->allocate(Flags<BufferAllocationFlag>{});
  assert(xq_alloc->tryUseResidencySet(big_tracker.ptr(), xq_alloc->buffer(), xq_alloc->length(), 1));
  assert(big_tracker->residentBytes() == 16384);
  assert(!xq_alloc->tryUseResidencySet(tracker.ptr(), xq_alloc->buffer(), xq_alloc->length(), 2));
  assert(xq_alloc->residencyHint() == ResidencyHint::TransientUpload);
  assert(big_tracker->residentBytes() == 0);
  assert(!xq_alloc->isResidentIn(big_tracker.ptr()));

  // Unlimited maxAllocBytes() (0) must not mark TransientUpload.
  Rc<ResidencySetTracker> unlimited = new ResidencySetTracker(WMT::Reference<WMT::ResidencySet>(5003));
  assert(unlimited->maxAllocBytes() == 0);
  auto unlim_alloc = huge_buf->allocate(Flags<BufferAllocationFlag>{});
  assert(unlim_alloc->tryUseResidencySet(unlimited.ptr(), unlim_alloc->buffer(), unlim_alloc->length(), 1));
  assert(unlim_alloc->residencyHint() == ResidencyHint::Persistent);
  unlim_alloc = nullptr;

  // Over total-budget refusal caches budgetEpoch() and retries once remove() or advanceEpochAndEvict() decreases bytes.
  Rc<Buffer> buf8k = new Buffer(8192, dev);
  Rc<Buffer> buf4k = new Buffer(4096, dev);
  Flags<BufferAllocationFlag> priv_flags;
  priv_flags.set(BufferAllocationFlag::CpuInvisible);
  auto a1 = buf8k->allocate(priv_flags);
  auto a2 = buf8k->allocate(priv_flags);
  auto a3 = buf4k->allocate(priv_flags);

  assert(a1->tryUseResidencySet(tracker.ptr(), a1->buffer(), a1->length(), 10));
  assert(tracker->residentBytes() == 8192);
  // a2 (8192) exceeds remaining 4096 budget -> fails in current budgetEpoch(), stays Persistent.
  assert(!a2->tryUseResidencySet(tracker.ptr(), a2->buffer(), a2->length(), 11));
  assert(a2->residencyHint() == ResidencyHint::Persistent);
  assert(tracker->budgetEpoch() == ep0);
  // Calling again in same budgetEpoch() stays false.
  assert(!a2->tryUseResidencySet(tracker.ptr(), a2->buffer(), a2->length(), 12));

  // Cross-queue check: refusal on `tracker` at ep0 must NOT block adding `a2` to `big_tracker` (also at epoch 1!).
  assert(a2->tryUseResidencySet(big_tracker.ptr(), a2->buffer(), a2->length(), 13));
  assert(big_tracker->residentBytes() == 8192);
  a2 = buf8k->allocate(priv_flags);
  assert(!a2->tryUseResidencySet(tracker.ptr(), a2->buffer(), a2->length(), 14));

  // Removing a1 (still in pending_add_) decreases resident_bytes_ and bumps budgetEpoch() -> a2 succeeds!
  a1 = nullptr;
  assert(tracker->residentBytes() == 0);
  const uint64_t ep1 = tracker->budgetEpoch();
  assert(ep1 > ep0);
  assert(a2->tryUseResidencySet(tracker.ptr(), a2->buffer(), a2->length(), 20));
  tracker->commit();
  assert(tracker->residentBytes() == 8192);

  // Now test advanceEpochAndEvict() bumping budgetEpoch():
  assert(a3->tryUseResidencySet(tracker.ptr(), a3->buffer(), a3->length(), 21)); // 8192 + 4096 == 12288 fits!
  assert(tracker->residentBytes() == 12288);
  auto a4 = buf4k->allocate(priv_flags);
  assert(!a4->tryUseResidencySet(tracker.ptr(), a4->buffer(), a4->length(), 22)); // 12288 + 4096 > 12288 fails!
  const uint64_t ep2 = tracker->budgetEpoch();
  assert(ep2 == ep1);

  // Keep a3 fresh while a2 goes stale, advance epochs, and evict a2.
  assert(tracker->advanceEpochAndEvict(20, 22) == 0);
  assert(a3->refreshResidencyEpoch(tracker.ptr(), 30));
  assert(tracker->advanceEpochAndEvict(20, 30) == 0);
  assert(a3->refreshResidencyEpoch(tracker.ptr(), 35));
  assert(tracker->advanceEpochAndEvict(35, 40) == 1);
  assert(tracker->residentBytes() == 4096);
  assert(tracker->budgetEpoch() > ep2);

  // Now a4 retries cleanly because budgetEpoch() advanced!
  assert(a4->tryUseResidencySet(tracker.ptr(), a4->buffer(), a4->length(), 41));
  assert(tracker->residentBytes() == 8192);
}

void
test_command_list_dtor_list() {
  using namespace dxmt;

  // Trivially destructible lambda keeps zero overhead (inherits CommandBase, not NonTrivialCommandBase).
  auto trivial_fn = [x = uint64_t{42}](int &acc) { acc += static_cast<int>(x); };
  using TrivialCmd = impl::LambdaCommand<int, decltype(trivial_fn)>;
  static_assert(std::is_trivially_destructible_v<decltype(trivial_fn)>);
  static_assert(std::is_base_of_v<impl::CommandBase<int>, TrivialCmd>);
  static_assert(!std::is_base_of_v<impl::NonTrivialCommandBase<int>, TrivialCmd>);
  static_assert(sizeof(TrivialCmd) == sizeof(impl::CommandBase<int>) + sizeof(decltype(trivial_fn)));

  struct Tracked {
    int id;
    std::vector<int> *dtor_order;
    Tracked(int i, std::vector<int> *o) : id(i), dtor_order(o) {}
    Tracked(Tracked &&other) noexcept : id(other.id), dtor_order(other.dtor_order) {
      other.id = -1;
      other.dtor_order = nullptr;
    }
    Tracked(const Tracked &) = delete;
    ~Tracked() {
      if (dtor_order && id >= 0)
        dtor_order->push_back(id);
    }
  };
  auto non_trivial_sample = [t = Tracked{0, nullptr}](int &) {};
  using NonTrivialCmd = impl::LambdaCommand<int, decltype(non_trivial_sample)>;
  static_assert(!std::is_trivially_destructible_v<decltype(non_trivial_sample)>);
  static_assert(std::is_base_of_v<impl::NonTrivialCommandBase<int>, NonTrivialCmd>);

  std::vector<char> arena(8192);
  size_t off = 0;
  auto alloc_cmd = [&](size_t sz) -> void * {
    off = (off + 15) & ~size_t(15);
    assert(off + sz <= arena.size());
    void *p = arena.data() + off;
    off += sz;
    return p;
  };

  std::vector<int> dtor_order;
  {
    CommandList<int> a;
    a.reset(); // empty reset

    auto emit_trivial = [&](CommandList<int> &l, int v) {
      auto fn = [v](int &acc) { acc += v; };
      l.emit(std::move(fn), alloc_cmd(l.calculateCommandSize<decltype(fn)>()));
    };
    auto emit_tracked = [&](CommandList<int> &l, int v, int id) {
      auto fn = [v, t = Tracked{id, &dtor_order}](int &acc) {
        (void)t;
        acc += v;
      };
      l.emit(std::move(fn), alloc_cmd(l.calculateCommandSize<decltype(fn)>()));
    };

    emit_trivial(a, 1);
    emit_tracked(a, 2, 10);
    emit_trivial(a, 3);
    emit_tracked(a, 4, 20);

    CommandList<int> empty_list;
    a.append(std::move(empty_list));
    empty_list.append(std::move(a)); // move into empty_list via append
    assert(dtor_order.empty());

    CommandList<int> b;
    emit_tracked(b, 5, 30);
    emit_trivial(b, 6);
    empty_list.append(std::move(b));

    // Move constructor + move assignment (including from empty list)
    CommandList<int> c(std::move(empty_list));
    CommandList<int> d;
    d = std::move(c);
    CommandList<int> empty2;
    c = std::move(empty2);
    // Self move assignment check via helper reference
    CommandList<int> &d_ref = d;
    d = std::move(d_ref);

    int sum = 0;
    d.execute(sum);
    assert(sum == 1 + 2 + 3 + 4 + 5 + 6);
    assert(dtor_order.empty());

    d.reset();
    assert((dtor_order == std::vector<int>{10, 20, 30}));

    // Reuse after reset
    dtor_order.clear();
    emit_tracked(d, 7, 40);
    sum = 0;
    d.execute(sum);
    assert(sum == 7);
  }
  assert((dtor_order == std::vector<int>{40}));
}

void
test_no_zero_init_dynamic_linear_texture() {
  using namespace dxmt;
  WMT::Device dev{alloc_obj(MockKind::Device)};
  WMTTextureInfo info{};
  info.type = WMTTextureType2D;
  info.width = 32;
  info.height = 16;
  info.depth = 1;
  info.array_length = 1;
  info.mipmap_level_count = 1;
  info.sample_count = 1;
  info.pixel_format = WMTPixelFormatRGBA8Unorm;
  info.usage = WMTTextureUsageShaderRead;

  Rc<Texture> tex = new Texture(2048, 128, info, dev);
  Flags<TextureAllocationFlag> base_flags;
  base_flags.set(TextureAllocationFlag::ShaderReadonly);
  base_flags.set(TextureAllocationFlag::CpuWriteCombined);
  base_flags.set(TextureAllocationFlag::TransientUpload);

  // Put a dirty buffer into GlobalBufferPool()
  {
    auto a0 = tex->allocate(base_flags);
    assert(a0->mappedMemory != nullptr);
    std::memset(a0->mappedMemory, 0x5A, 2048);
  }
  // Without NoZeroInit: reacquired buffer is zero-filled
  {
    auto a1 = tex->allocate(base_flags);
    const auto *p = static_cast<const uint8_t *>(a1->mappedMemory);
    for (size_t i = 0; i < 2048; ++i)
      assert(p[i] == 0);
    std::memset(a1->mappedMemory, 0xA5, 2048);
  }
  // With NoZeroInit: reacquired buffer skips memset and retains 0xA5
  {
    auto no_zero_flags = base_flags;
    no_zero_flags.set(TextureAllocationFlag::NoZeroInit);
    auto a2 = tex->allocate(no_zero_flags);
    const auto *p = static_cast<const uint8_t *>(a2->mappedMemory);
    for (size_t i = 0; i < 2048; ++i)
      assert(p[i] == 0xA5);
  }

  // DynamicLinearTexture::allocate() sets NoZeroInit automatically.
  auto initial = tex->allocate(base_flags);
  tex->rename(Rc(initial));
  Rc<DynamicLinearTexture> dyn = new DynamicLinearTexture(tex.ptr(), base_flags);
  {
    auto dirty_alloc = tex->allocate(base_flags);
    std::memset(dirty_alloc->mappedMemory, 0x3C, 2048);
    // dirty_alloc drops back into GlobalBufferPool()
  }
  auto dyn_alloc = dyn->allocate(0);
  const auto *dp = static_cast<const uint8_t *>(dyn_alloc->mappedMemory);
  for (size_t i = 0; i < 2048; ++i)
    assert(dp[i] == 0x3C);
}

void
test_context_resolve_pending_stores_and_compute_merge() {
  using namespace dxmt;
  WMT::Device dev{alloc_obj(MockKind::Device)};
  CommandQueue queue(dev);
  auto &ctx = queue.argument_encoding_ctx;

  auto make_msaa_tex = [&](WMTTextureType type, uint32_t slices) {
    WMTTextureInfo info{};
    info.type = type;
    info.pixel_format = WMTPixelFormatRGBA8Unorm;
    info.width = 64;
    info.height = 64;
    info.depth = 1;
    info.array_length = slices;
    info.mipmap_level_count = 1;
    info.sample_count = 4;
    info.usage = WMTTextureUsageRenderTarget | WMTTextureUsageShaderRead;
    info.options = WMTResourceStorageModePrivate;
    Rc<Texture> t = new Texture(info, dev);
    t->rename(t->allocate(Flags<TextureAllocationFlag>{TextureAllocationFlag::GpuPrivate}));
    return t;
  };
  auto make_dst_tex = [&](WMTTextureType type, uint32_t slices) {
    WMTTextureInfo info{};
    info.type = type;
    info.pixel_format = WMTPixelFormatRGBA8Unorm;
    info.width = 64;
    info.height = 64;
    info.depth = 1;
    info.array_length = slices;
    info.mipmap_level_count = 1;
    info.sample_count = 1;
    info.usage = WMTTextureUsageRenderTarget | WMTTextureUsageShaderRead;
    info.options = WMTResourceStorageModePrivate;
    Rc<Texture> t = new Texture(info, dev);
    t->rename(t->allocate(Flags<TextureAllocationFlag>{TextureAllocationFlag::GpuPrivate}));
    return t;
  };

  // 1. Unfolded Resolve -> Clear downgrades Resolve store_action to WMTStoreActionMultisampleResolve,
  //    while preceding Render keeps WMTStoreActionStore.
  {
    g_render_passes.clear();
    ctx.$$setEncodingContext(1, 1);

    auto msaa = make_msaa_tex(WMTTextureType2DMultisample, 1);
    auto dst = make_dst_tex(WMTTextureType2D, 1);
    auto blocker = make_dst_tex(WMTTextureType2D, 1);

    // Render to msaa
    {
      auto *r = ctx.startRenderPass(0, 0, 1, 0);
      r->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(msaa, msaa->fullView, ResourceAccess::ReadWrite);
      r->colors[0].load_action = WMTLoadActionClear;
      r->colors[0].store_action = WMTStoreActionStore;
      r->render_target_width = 64;
      r->render_target_height = 64;
      r->render_target_array_length = 0;
      r->default_raster_sample_count = 4;
      ctx.endPass();
    }
    // Blocker compute pass reads `msaa` so Render cannot fold with Resolve (and Render must Store msaa).
    {
      ctx.startComputePass(0);
      (void)ctx.access(msaa, msaa->fullView, ResourceAccess::Read);
      ctx.endPass();
    }
    // Resolve msaa -> dst (remains unfolded EncoderType::Resolve)
    ctx.resolveTexture(Rc(msaa), msaa->fullView, Rc(dst), dst->fullView);
    // Clear msaa (full overwrite -> downgrades Resolve to WMTStoreActionMultisampleResolve)
    ctx.clearColor(Rc(msaa), msaa->fullView, 0, {0.0, 0.0, 0.0, 1.0});

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 1, 1);

    assert(g_render_passes.size() == 3);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStore);
    assert(g_render_passes[1].info.colors[0].resolve_texture != 0);
    assert(g_render_passes[1].info.colors[0].store_action == WMTStoreActionMultisampleResolve);
  }

  // 2. Unfolded Resolve -> Discard downgrades Resolve store_action to WMTStoreActionMultisampleResolve.
  {
    g_render_passes.clear();
    ctx.$$setEncodingContext(2, 2);

    auto msaa = make_msaa_tex(WMTTextureType2DMultisample, 1);
    auto dst = make_dst_tex(WMTTextureType2D, 1);

    ctx.resolveTexture(Rc(msaa), msaa->fullView, Rc(dst), dst->fullView);
    ctx.discardTexture(Rc(msaa), msaa->fullView, 1, true);

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 2, 2);

    assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].resolve_texture != 0);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionMultisampleResolve);
  }

  // 3. Unfolded Resolve -> Read(msaa) -> Clear(msaa) MUST keep WMTStoreActionStoreAndMultisampleResolve!
  {
    g_render_passes.clear();
    ctx.$$setEncodingContext(3, 3);

    auto msaa = make_msaa_tex(WMTTextureType2DMultisample, 1);
    auto dst = make_dst_tex(WMTTextureType2D, 1);

    ctx.resolveTexture(Rc(msaa), msaa->fullView, Rc(dst), dst->fullView);
    ctx.startComputePass(0);
    (void)ctx.access(msaa, msaa->fullView, ResourceAccess::Read);
    ctx.endPass();
    ctx.clearColor(Rc(msaa), msaa->fullView, 0, {0.0, 0.0, 0.0, 1.0});

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 3, 3);

    assert(g_render_passes.size() == 2);
    assert(g_render_passes[0].info.colors[0].resolve_texture != 0);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);
  }

  // 4. Folded Render + Resolve -> Clear(msaa) still downgrades folded Render to WMTStoreActionMultisampleResolve.
  {
    g_render_passes.clear();
    ctx.$$setEncodingContext(4, 4);

    auto msaa = make_msaa_tex(WMTTextureType2DMultisample, 1);
    auto dst = make_dst_tex(WMTTextureType2D, 1);

    {
      auto *r = ctx.startRenderPass(0, 0, 1, 0);
      r->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(msaa, msaa->fullView, ResourceAccess::ReadWrite);
      r->colors[0].load_action = WMTLoadActionClear;
      r->colors[0].store_action = WMTStoreActionStore;
      r->render_target_width = 64;
      r->render_target_height = 64;
      r->render_target_array_length = 0;
      r->default_raster_sample_count = 4;
      ctx.endPass();
    }
    ctx.resolveTexture(Rc(msaa), msaa->fullView, Rc(dst), dst->fullView);
    ctx.clearColor(Rc(msaa), msaa->fullView, 0, {0.0, 0.0, 0.0, 1.0});

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 4, 4);

    assert(g_render_passes.size() == 2);
    assert(g_render_passes[0].info.colors[0].resolve_texture != 0);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionMultisampleResolve);
  }

  // 5. Array MSAA Resolve slice 1 -> Clear slice 1 downgrades to WMTStoreActionMultisampleResolve.
  {
    g_render_passes.clear();
    ctx.$$setEncodingContext(5, 5);

    auto msaa_arr = make_msaa_tex(WMTTextureType2DMultisampleArray, 2);
    auto dst = make_dst_tex(WMTTextureType2D, 1);
    auto slice1 = msaa_arr->createView({
        .format = WMTPixelFormatRGBA8Unorm,
        .type = WMTTextureType2DMultisampleArray,
        .firstMiplevel = 0,
        .miplevelCount = 1,
        .firstArraySlice = 1,
        .arraySize = 1,
    });

    ctx.resolveTexture(Rc(msaa_arr), slice1, Rc(dst), dst->fullView);
    ctx.clearColor(Rc(msaa_arr), slice1, 1, {0.0, 0.0, 0.0, 1.0});

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 5, 5);

    assert(g_render_passes.size() == 2);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionMultisampleResolve);
  }

  // 6. Compute merge: clobbers_argbuf (encoder_argbuf_size == 0) must rebind CB & AT before merged successor.
  {
    g_compute_encoders.clear();
    ctx.$$setEncodingContext(6, 6);

    WMT::Buffer custom_buf{alloc_obj(MockKind::Buffer)};

    // Pass 0: encoder_argbuf_size == 0 (clobbers_argbuf = true), emits SetBuffer at slot 0.
    ctx.startComputePass(0);
    {
      auto &sb = ctx.encodeComputeCommand<wmtcmd_compute_setbuffer>();
      sb.type = WMTComputeCommandSetBuffer;
      sb.buffer = custom_buf;
      sb.offset = 0;
      sb.index = SM50_BINDING_INDEX_CONSTANT_BUFFER;
    }
    ctx.endPass();

    // Pass 1: normal compute pass (encoder_argbuf_size == 64), likely shares same backing argbuf block.
    ctx.startComputePass(64);
    WMT::Buffer c1_argbuf = static_cast<ComputeEncoderData *>(ctx.currentEncoder())->allocated_argbuf;
    {
      auto &sbo = ctx.encodeComputeCommand<wmtcmd_compute_setbufferoffset>();
      sbo.type = WMTComputeCommandSetBufferOffset;
      sbo.offset = 0;
      sbo.index = SM50_BINDING_INDEX_ARGUMENT_TABLE;
    }
    ctx.endPass();

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 6, 6);

    assert(g_compute_encoders.size() == 1);
    const auto &cmds = g_compute_encoders[0].cmds;
    // Expected sequence includes custom SetBuffer(0), then spliced SetBuffer(c1_argbuf, 0) & (c1_argbuf, 1) before SetBufferOffset!
    size_t custom_idx = ~size_t(0), rebind0_idx = ~size_t(0), rebind1_idx = ~size_t(0), offset_idx = ~size_t(0);
    for (size_t i = 0; i < cmds.size(); ++i) {
      if (cmds[i].type == WMTComputeCommandSetBuffer && cmds[i].buffer == custom_buf.handle &&
          cmds[i].index == SM50_BINDING_INDEX_CONSTANT_BUFFER)
        custom_idx = i;
      if (custom_idx != ~size_t(0) && i > custom_idx && cmds[i].type == WMTComputeCommandSetBuffer &&
          cmds[i].buffer == c1_argbuf.handle && cmds[i].index == SM50_BINDING_INDEX_CONSTANT_BUFFER)
        rebind0_idx = i;
      if (custom_idx != ~size_t(0) && i > custom_idx && cmds[i].type == WMTComputeCommandSetBuffer &&
          cmds[i].buffer == c1_argbuf.handle && cmds[i].index == SM50_BINDING_INDEX_ARGUMENT_TABLE)
        rebind1_idx = i;
      if (cmds[i].type == WMTComputeCommandSetBufferOffset)
        offset_idx = i;
    }
    assert(custom_idx != ~size_t(0));
    assert(rebind0_idx != ~size_t(0) && rebind0_idx > custom_idx);
    assert(rebind1_idx != ~size_t(0) && rebind1_idx > custom_idx);
    assert(offset_idx != ~size_t(0) && offset_idx > rebind0_idx && offset_idx > rebind1_idx);
  }

  // 7. Compute merge fence-intersection guard: intersecting fence_wait/fence_update prevents merging.
  {
    g_compute_encoders.clear();
    ctx.$$setEncodingContext(7, 7);

    auto *c0 = static_cast<ComputeEncoderData *>(ctx.startComputePass(64));
    c0->fence_wait = {1};
    c0->fence_update = {2};
    {
      auto &d = ctx.encodeComputeCommand<wmtcmd_compute_dispatch>();
      d.type = WMTComputeCommandDispatchThreads;
      d.size = {1, 1, 1};
    }
    ctx.endPass();

    auto *c1 = static_cast<ComputeEncoderData *>(ctx.startComputePass(64));
    c1->fence_wait = {2};
    c1->fence_update = {1}; // intersects c0->fence_wait!
    {
      auto &d = ctx.encodeComputeCommand<wmtcmd_compute_dispatch>();
      d.type = WMTComputeCommandDispatchThreads;
      d.size = {1, 1, 1};
    }
    ctx.endPass();

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 7, 7);
    assert(g_compute_encoders.size() == 2);
  }
}

void
test_structural_checks(int argc, char **argv) {
  assert(argc >= 6);
  std::string dev_child = read_text(argv[1]);
  std::string ctx_impl = read_text(argv[2]);
  std::string buf_cpp = read_text(argv[3]);
  std::string tex_cpp = read_text(argv[4]);
  std::string stg_cpp = read_text(argv[5]);

  // 1. SetPrivateData guards WKPDID_D3DDebugObjectName in DXMT_DEBUG and removes unconditional MakeAutoreleasePool.
  auto set_priv_pos = dev_child.find("SetPrivateData(");
  auto set_priv_iface_pos = dev_child.find("SetPrivateDataInterface(");
  assert(set_priv_pos != std::string::npos && set_priv_iface_pos != std::string::npos);
  std::string set_priv_body = dev_child.substr(set_priv_pos, set_priv_iface_pos - set_priv_pos);
  assert(set_priv_body.find("MakeAutoreleasePool") == std::string::npos);
  assert(set_priv_body.find("#ifdef DXMT_DEBUG") != std::string::npos);
  assert(set_priv_body.find("WKPDID_D3DDebugObjectName") != std::string::npos);
  assert(set_priv_body.find("m_privateData.setData") != std::string::npos);

  // 4. PreDraw dirty guard, IsScissorEnabled scoped inside Scissors, 256-entry local PSO cache, and last_pso dedup.
  auto predraw_pos = ctx_impl.find("PreDraw()");
  auto predraw_end = ctx_impl.find("FinalizeCurrentComputePipeline()");
  assert(predraw_pos != std::string::npos && predraw_end != std::string::npos);
  std::string predraw_body = ctx_impl.substr(predraw_pos, predraw_end - predraw_pos);
  assert(predraw_body.find("if (unlikely(!dirty_state.isClear()))") != std::string::npos);
  auto scissors_pos = predraw_body.find("DirtyState::Scissors");
  auto scissor_enabled_pos = predraw_body.find("IsScissorEnabled()");
  assert(scissors_pos != std::string::npos && scissor_enabled_pos != std::string::npos);
  assert(scissor_enabled_pos > scissors_pos);
  assert(ctx_impl.find("local_graphics_pso_cache_[") != std::string::npos);
  assert(ctx_impl.find("std::array<LocalGraphicsPSOCacheEntry, 256>") != std::string::npos);
  assert(ctx_impl.find("GraphicsPipeline.PipelineState != encoder->last_pso") != std::string::npos);

  // 7. incRef uses memory_order_relaxed and decRef uses acquire fence before delete this.
  for (const std::string &src : {buf_cpp, tex_cpp, stg_cpp}) {
    assert(src.find("std::memory_order_acquire") != std::string::npos);
    assert(src.find("std::atomic_thread_fence(std::memory_order_acquire)") != std::string::npos);
    assert(src.find("refcount_.fetch_add(1u, std::memory_order_relaxed)") != std::string::npos);
    // Ensure no leftover memory_order_acquire inside fetch_add in incRef.
    assert(src.find("refcount_.fetch_add(1u, std::memory_order_acquire)") == std::string::npos);
  }
}

} // namespace

int
main(int argc, char **argv) {
  test_residency_fast_paths();
  test_command_list_dtor_list();
  test_no_zero_init_dynamic_linear_texture();
  test_context_resolve_pending_stores_and_compute_merge();
  test_structural_checks(argc, argv);
  std::puts("dxmt-rb-perf2: ok");
  return 0;
}
