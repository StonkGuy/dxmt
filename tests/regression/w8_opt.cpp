#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#include "../../src/dxmt/dxmt_allocation.hpp"
#include "../../src/dxmt/dxmt_buffer.hpp"
#include "../../src/dxmt/dxmt_buffer_pool.hpp"
#include "../../src/dxmt/dxmt_command_queue.hpp"
#include "../../src/dxmt/dxmt_context.hpp"
#include "../../src/dxmt/dxmt_dynamic.hpp"
#include "../../src/dxmt/dxmt_format.hpp"
#include "../../src/dxmt/dxmt_render_pass_opt.hpp"
#include "../../src/dxmt/dxmt_residency.hpp"
#include "../../src/dxmt/dxmt_resource_initializer.hpp"
#include "../../src/dxmt/dxmt_staging.hpp"
#include "../../src/dxmt/dxmt_texture.hpp"
#include "../../src/util/config/config.hpp"
#include "../../src/util/log/log.hpp"
#include "../../src/util/util_env.hpp"
#include "../../src/util/wsi_platform.hpp"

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

static uint64_t g_next_handle = 2000;
static std::unordered_map<obj_handle_t, MockObj> g_objs;
static std::vector<RecordedRenderPass> g_render_passes;
static std::string g_msaa_discard_env;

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
Config::getOptionValue(const char *) const {
  return "";
}

bool
Config::parseOptionValue(const std::string &, bool &) {
  return false;
}

namespace env {
std::string
getEnvVar(const char *name) {
  if (name && std::strcmp(name, "DXMT_MSAA_DISCARD_AFTER_RESOLVE") == 0)
    return g_msaa_discard_env;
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
  return alloc_obj(MockKind::Encoder);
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
MTLComputeCommandEncoder_encodeCommands(obj_handle_t, const struct wmtcmd_base *) {}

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
MTLResidencySet_addAllocations(obj_handle_t, const obj_handle_t *, uint64_t) {}

extern "C" void
MTLResidencySet_removeAllocations(obj_handle_t, const obj_handle_t *, uint64_t) {}

extern "C" void
MTLResidencySet_removeAllAllocations(obj_handle_t) {}

extern "C" void
MTLResidencySet_commit(obj_handle_t) {}

namespace {

using namespace dxmt;

Rc<Texture>
make_tex(
    WMT::Device dev, uint32_t sample_count, WMTPixelFormat fmt, bool has_srv, bool has_uav, bool is_dsv,
    bool shared = false, uint32_t array_length = 1
) {
  WMTTextureInfo info{};
  if (sample_count > 1)
    info.type = array_length > 1 ? WMTTextureType2DMultisampleArray : WMTTextureType2DMultisample;
  else
    info.type = array_length > 1 ? WMTTextureType2DArray : WMTTextureType2D;
  info.pixel_format = fmt;
  info.width = 64;
  info.height = 64;
  info.depth = 1;
  info.array_length = array_length;
  info.mipmap_level_count = 1;
  info.sample_count = sample_count;
  info.usage = WMTTextureUsageRenderTarget | WMTTextureUsageShaderRead;
  info.options = WMTResourceStorageModePrivate;
  Rc<Texture> t = new Texture(info, dev);
  t->setBindFlags(has_srv, has_uav, is_dsv);
  Flags<TextureAllocationFlag> flags{TextureAllocationFlag::GpuPrivate};
  if (shared)
    flags.set(TextureAllocationFlag::Shared);
  t->rename(t->allocate(flags));
  return t;
}

void
run_clear_render_resolve_chunk(
    ArgumentEncodingContext &ctx, WMT::Device dev, uint64_t seq, const Rc<Texture> &msaa, const Rc<Texture> &dst,
    bool use_clear_load = true, uint64_t frame_id = ~0ull
) {
  g_render_passes.clear();
  uint64_t fid = (frame_id == ~0ull) ? seq : frame_id;
  ctx.$$setEncodingContext(seq, fid);
  if (use_clear_load)
    ctx.clearColor(Rc(msaa), msaa->fullView, 0, {0.0, 0.0, 0.0, 1.0});

  auto *r = ctx.startRenderPass(0, 0, 1, 0);
  r->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(msaa, msaa->fullView, ResourceAccess::ReadWrite);
  r->colors[0].load_action = WMTLoadActionLoad;
  r->colors[0].store_action = WMTStoreActionStore;
  r->render_target_width = 64;
  r->render_target_height = 64;
  r->render_target_array_length = 0;
  r->default_raster_sample_count = 4;
  ctx.endPass();

  ctx.resolveTexture(Rc(msaa), msaa->fullView, Rc(dst), dst->fullView);

  WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
  (void)ctx.flushCommands(cb, seq, seq);
}

template <typename Fn>
void
run_in_child(const char *env_val, Fn &&fn) {
  std::fflush(nullptr);
  pid_t pid = fork();
  assert(pid >= 0);
  if (pid == 0) {
    g_msaa_discard_env = env_val ? env_val : "";
    fn();
    std::fflush(nullptr);
    _exit(0);
  }
  int status = 0;
  pid_t waited = waitpid(pid, &status, 0);
  assert(waited == pid);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

void
test_explicit_discard_and_merged_depth_inheritance() {
  WMT::Device dev{alloc_obj(MockKind::Device)};
  CommandQueue queue(dev);
  auto &ctx = queue.argument_encoding_ctx;

  // 1. Explicit Discard on RT & DSV downgrades Store -> DontCare, and StoreAndMultisampleResolve -> MultisampleResolve.
  {
    g_render_passes.clear();
    ctx.$$setEncodingContext(1, 1);

    auto rt = make_tex(dev, 1, WMTPixelFormatRGBA8Unorm, true, false, false);
    auto dsv = make_tex(dev, 1, WMTPixelFormatDepth32Float_Stencil8, true, false, true);

    auto *r = ctx.startRenderPass(3, 0, 1, 0);
    r->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(rt, rt->fullView, ResourceAccess::ReadWrite);
    r->colors[0].load_action = WMTLoadActionLoad;
    r->colors[0].store_action = WMTStoreActionStore;
    r->depth.attachment = &ctx.access<PipelineStage::Pixel>(dsv, dsv->fullView, ResourceAccess::Read);
    r->depth.load_action = WMTLoadActionLoad;
    r->depth.store_action = WMTStoreActionStore;
    r->depth_written = true;
    r->stencil.attachment = &ctx.access<PipelineStage::Pixel>(dsv, dsv->fullView, ResourceAccess::Read);
    r->stencil.load_action = WMTLoadActionLoad;
    r->stencil.store_action = WMTStoreActionStore;
    r->stencil_written = true;
    r->render_target_width = 64;
    r->render_target_height = 64;
    r->render_target_array_length = 1;
    r->default_raster_sample_count = 1;
    ctx.endPass();

    ctx.discardTexture(Rc(rt), rt->fullView, 1, true);
    ctx.discardTexture(Rc(dsv), dsv->fullView, 3, true);

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 1, 1);

    assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionDontCare);
    assert(g_render_passes[0].info.depth.store_action == WMTStoreActionDontCare);
    assert(g_render_passes[0].info.stencil.store_action == WMTStoreActionDontCare);
  }

  // 2. Render(r0: depth_written=true) merged into Render(r1: depth_written=false) -> Discard(dsv):
  //    r1 inherits r0's depth store and must still be downgraded to WMTStoreActionDontCare!
  {
    g_render_passes.clear();
    ctx.$$setEncodingContext(2, 2);

    auto rt = make_tex(dev, 1, WMTPixelFormatRGBA8Unorm, true, false, false);
    auto dsv = make_tex(dev, 1, WMTPixelFormatDepth32Float, false, false, true);

    {
      auto *r0 = ctx.startRenderPass(1, 0, 1, 0);
      r0->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(rt, rt->fullView, ResourceAccess::ReadWrite);
      r0->colors[0].load_action = WMTLoadActionClear;
      r0->colors[0].store_action = WMTStoreActionStore;
      r0->depth.attachment = &ctx.access<PipelineStage::Pixel>(dsv, dsv->fullView, ResourceAccess::Read);
      r0->depth.load_action = WMTLoadActionClear;
      r0->depth.store_action = WMTStoreActionStore;
      r0->depth_written = true;
      r0->render_target_width = 64;
      r0->render_target_height = 64;
      r0->render_target_array_length = 1;
      r0->default_raster_sample_count = 1;
      ctx.endPass();
    }
    {
      auto *r1 = ctx.startRenderPass(1, 0, 1, 0);
      r1->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(rt, rt->fullView, ResourceAccess::ReadWrite);
      r1->colors[0].load_action = WMTLoadActionLoad;
      r1->colors[0].store_action = WMTStoreActionStore;
      r1->depth.attachment = &ctx.access<PipelineStage::Pixel>(dsv, dsv->fullView, ResourceAccess::Read);
      r1->depth.load_action = WMTLoadActionLoad;
      r1->depth.store_action = WMTStoreActionStore;
      r1->depth_written = false;
      r1->render_target_width = 64;
      r1->render_target_height = 64;
      r1->render_target_array_length = 1;
      r1->default_raster_sample_count = 1;
      ctx.endPass();
    }
    ctx.discardTexture(Rc(dsv), dsv->fullView, 1, false);

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 2, 2);

    assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.depth.store_action == WMTStoreActionDontCare);
  }

  // 3. Explicit Discard on MSAA (sample_count > 1) always downgrades Store -> DontCare
  //    and StoreAndMultisampleResolve -> MultisampleResolve, even when opt-in speculative discard is OFF.
  {
    g_render_passes.clear();
    ctx.$$setEncodingContext(3, 3);

    auto msaa_rt = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, true, false, false);
    auto msaa_dsv = make_tex(dev, 4, WMTPixelFormatDepth32Float_Stencil8, true, false, true);
    auto dst = make_tex(dev, 1, WMTPixelFormatRGBA8Unorm, true, false, false);

    auto *r = ctx.startRenderPass(3, 0, 1, 0);
    r->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(msaa_rt, msaa_rt->fullView, ResourceAccess::ReadWrite);
    r->colors[0].load_action = WMTLoadActionClear;
    r->colors[0].store_action = WMTStoreActionStore;
    r->depth.attachment = &ctx.access<PipelineStage::Pixel>(msaa_dsv, msaa_dsv->fullView, ResourceAccess::Read);
    r->depth.load_action = WMTLoadActionClear;
    r->depth.store_action = WMTStoreActionStore;
    r->depth_written = true;
    r->stencil.attachment = &ctx.access<PipelineStage::Pixel>(msaa_dsv, msaa_dsv->fullView, ResourceAccess::Read);
    r->stencil.load_action = WMTLoadActionClear;
    r->stencil.store_action = WMTStoreActionStore;
    r->stencil_written = true;
    r->render_target_width = 64;
    r->render_target_height = 64;
    r->render_target_array_length = 0;
    r->default_raster_sample_count = 4;
    ctx.endPass();

    ctx.resolveTexture(Rc(msaa_rt), msaa_rt->fullView, Rc(dst), dst->fullView);
    ctx.discardTexture(Rc(msaa_rt), msaa_rt->fullView, 1, true);
    ctx.discardTexture(Rc(msaa_dsv), msaa_dsv->fullView, 3, true);

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 3, 3);

    assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionMultisampleResolve);
    assert(g_render_passes[0].info.depth.store_action == WMTStoreActionDontCare);
    assert(g_render_passes[0].info.stencil.store_action == WMTStoreActionDontCare);
  }

  // 4. 3-pass merge hop: r0(depth_written=true) -> r1(depth_written=false) -> r2(depth_written=false) -> Discard(dsv).
  {
    g_render_passes.clear();
    ctx.$$setEncodingContext(4, 4);

    auto rt = make_tex(dev, 1, WMTPixelFormatRGBA8Unorm, true, false, false);
    auto dsv = make_tex(dev, 1, WMTPixelFormatDepth32Float, false, false, true);

    auto emit_r = [&](bool write_depth, WMTLoadAction load) {
      auto *r = ctx.startRenderPass(1, 0, 1, 0);
      r->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(rt, rt->fullView, ResourceAccess::ReadWrite);
      r->colors[0].load_action = load;
      r->colors[0].store_action = WMTStoreActionStore;
      r->depth.attachment = &ctx.access<PipelineStage::Pixel>(dsv, dsv->fullView, ResourceAccess::Read);
      r->depth.load_action = load;
      r->depth.store_action = WMTStoreActionStore;
      r->depth_written = write_depth;
      r->render_target_width = 64;
      r->render_target_height = 64;
      r->render_target_array_length = 1;
      r->default_raster_sample_count = 1;
      ctx.endPass();
    };

    emit_r(true, WMTLoadActionClear);
    emit_r(false, WMTLoadActionLoad);
    emit_r(false, WMTLoadActionLoad);
    ctx.discardTexture(Rc(dsv), dsv->fullView, 1, false);

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 4, 4);

    assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.depth.store_action == WMTStoreActionDontCare);
  }
}

void
test_msaa_color_transient_and_streak() {
  WMT::Device dev{alloc_obj(MockKind::Device)};
  CommandQueue queue(dev);
  auto &ctx = queue.argument_encoding_ctx;
  auto dst = make_tex(dev, 1, WMTPixelFormatRGBA8Unorm, true, false, false);

  // 1. Pure MSAA RT (!has_srv && !has_uav): NO Frame-1 bypass; requires streak >= 4 uniformly.
  {
    auto msaa_pure = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
    for (uint64_t f = 1; f <= 3; ++f) {
      run_clear_render_resolve_chunk(ctx, dev, 10 + f, msaa_pure, dst, true);
      assert(g_render_passes.size() == 1);
      assert(g_render_passes[0].info.colors[0].resolve_texture != 0);
      assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);
      assert(msaa_pure->clearResolveStreak() == f);
      assert(!msaa_pure->everNonResolveRead());
    }
    run_clear_render_resolve_chunk(ctx, dev, 14, msaa_pure, dst, true);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionMultisampleResolve);
    assert(msaa_pure->clearResolveStreak() == 4);
  }

  // 1a. Per-frame streak gating: multiple chunks in the same frame_id increment at most once.
  {
    auto msaa_pf = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
    for (uint64_t c = 0; c < 5; ++c) {
      run_clear_render_resolve_chunk(ctx, dev, 200 + c, msaa_pf, dst, true, 999);
      assert(msaa_pf->clearResolveStreak() == 1);
      assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);
    }
    // Distinct frame_ids advance streak cleanly.
    run_clear_render_resolve_chunk(ctx, dev, 210, msaa_pf, dst, true, 1000);
    assert(msaa_pf->clearResolveStreak() == 2);
    run_clear_render_resolve_chunk(ctx, dev, 211, msaa_pf, dst, true, 1001);
    assert(msaa_pf->clearResolveStreak() == 3);
    run_clear_render_resolve_chunk(ctx, dev, 212, msaa_pf, dst, true, 1002);
    assert(msaa_pf->clearResolveStreak() == 4);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionMultisampleResolve);

    // Saturating increment at UINT32_MAX.
    auto msaa_sat = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
    for (uint32_t i = 0; i < 10; ++i)
      assert(msaa_sat->incrementClearResolveStreak(i) == i + 1);
    assert(msaa_sat->incrementClearResolveStreak(9) == 10);
  }

  // 1b. Unresolved Store resets streak to 0.
  {
    auto msaa_rst = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
    for (uint64_t f = 1; f <= 3; ++f)
      run_clear_render_resolve_chunk(ctx, dev, 220 + f, msaa_rst, dst, true);
    assert(msaa_rst->clearResolveStreak() == 3);

    g_render_passes.clear();
    ctx.$$setEncodingContext(224, 224);
    ctx.clearColor(Rc(msaa_rst), msaa_rst->fullView, 0, {0.0, 0.0, 0.0, 1.0});
    auto *r = ctx.startRenderPass(0, 0, 1, 0);
    r->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(msaa_rst, msaa_rst->fullView, ResourceAccess::ReadWrite);
    r->colors[0].load_action = WMTLoadActionLoad;
    r->colors[0].store_action = WMTStoreActionStore;
    r->render_target_width = 64;
    r->render_target_height = 64;
    r->render_target_array_length = 0;
    r->default_raster_sample_count = 4;
    ctx.endPass();
    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 224, 224);
    assert(msaa_rst->clearResolveStreak() == 0);
  }

  // 1c. Multi-slice MSAA array (array_length > 1) never downgrades via streak.
  {
    auto msaa_arr = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false, false, 2);
    auto dst_arr = make_tex(dev, 1, WMTPixelFormatRGBA8Unorm, true, false, false, false, 2);
    for (uint64_t f = 1; f <= 6; ++f) {
      run_clear_render_resolve_chunk(ctx, dev, 230 + f, msaa_arr, dst_arr, true);
      assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);
      assert(msaa_arr->clearResolveStreak() == 0);
    }
  }

  // 2. MSAA RT with has_srv == true: keeps StoreAndMultisampleResolve for 3 frames,
  //    downgrades to MultisampleResolve starting at streak >= 4.
  {
    auto msaa_srv = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, true, false, false);
    for (uint64_t f = 1; f <= 3; ++f) {
      run_clear_render_resolve_chunk(ctx, dev, 20 + f, msaa_srv, dst, true);
      assert(g_render_passes.size() == 1);
      assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);
      assert(msaa_srv->clearResolveStreak() == f);
    }
    for (uint64_t f = 4; f <= 6; ++f) {
      run_clear_render_resolve_chunk(ctx, dev, 20 + f, msaa_srv, dst, true);
      assert(g_render_passes.size() == 1);
      assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionMultisampleResolve);
      assert(msaa_srv->clearResolveStreak() == f);
    }

    // 2a. Shader SRV bind permanently latches ever_non_resolve_read = true and forces StoreAndMultisampleResolve.
    ctx.bindTexture<PipelineStage::Pixel>(0, Rc(msaa_srv), msaa_srv->fullView);
    assert(msaa_srv->everNonResolveRead());
    assert(msaa_srv->clearResolveStreak() == 0);
    for (uint64_t f = 7; f <= 12; ++f) {
      run_clear_render_resolve_chunk(ctx, dev, 20 + f, msaa_srv, dst, true);
      assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);
    }
    ctx.clearState(true);
  }

  // 3. Latch via UAV bind.
  {
    auto msaa_uav = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, true, false);
    for (uint64_t f = 1; f <= 4; ++f)
      run_clear_render_resolve_chunk(ctx, dev, 40 + f, msaa_uav, dst, true);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionMultisampleResolve);

    ctx.bindOutputTexture<PipelineStage::Compute>(0, Rc(msaa_uav), msaa_uav->fullView);
    assert(msaa_uav->everNonResolveRead());
    run_clear_render_resolve_chunk(ctx, dev, 45, msaa_uav, dst, true);
    assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);
    ctx.clearState(true);
  }

  // 4. Latch via Copy source (access(tex, level, slice, Read)).
  {
    auto msaa_cp = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
    for (uint64_t f = 1; f <= 4; ++f)
      run_clear_render_resolve_chunk(ctx, dev, 50 + f, msaa_cp, dst, true);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionMultisampleResolve);

    ctx.$$setEncodingContext(55, 55);
    ctx.startBlitPass();
    (void)ctx.access(msaa_cp, 0, 0, ResourceAccess::Read);
    ctx.endPass();
    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 55, 55);

    assert(msaa_cp->everNonResolveRead());
    run_clear_render_resolve_chunk(ctx, dev, 56, msaa_cp, dst, true);
    assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);
  }

  // 5. Latch via cross-chunk WMTLoadActionLoad.
  {
    auto msaa_load = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, true, false, false);
    for (uint64_t f = 1; f <= 4; ++f)
      run_clear_render_resolve_chunk(ctx, dev, 60 + f, msaa_load, dst, true);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionMultisampleResolve);

    // Cross-chunk LoadActionLoad (no Clear) latches permanently.
    run_clear_render_resolve_chunk(ctx, dev, 65, msaa_load, dst, false);
    assert(msaa_load->everNonResolveRead());
    assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);

    for (uint64_t f = 6; f <= 10; ++f) {
      run_clear_render_resolve_chunk(ctx, dev, 60 + f, msaa_load, dst, true);
      assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);
    }
  }

  // 6. Same-chunk reader after Resolve blocks downgrade and latches ever_non_resolve_read.
  {
    auto msaa_sc = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
    g_render_passes.clear();
    ctx.$$setEncodingContext(70, 70);
    ctx.clearColor(Rc(msaa_sc), msaa_sc->fullView, 0, {0.0, 0.0, 0.0, 1.0});
    auto *r = ctx.startRenderPass(0, 0, 1, 0);
    r->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(msaa_sc, msaa_sc->fullView, ResourceAccess::ReadWrite);
    r->colors[0].load_action = WMTLoadActionLoad;
    r->colors[0].store_action = WMTStoreActionStore;
    r->render_target_width = 64;
    r->render_target_height = 64;
    r->render_target_array_length = 0;
    r->default_raster_sample_count = 4;
    ctx.endPass();

    ctx.resolveTexture(Rc(msaa_sc), msaa_sc->fullView, Rc(dst), dst->fullView);

    ctx.startComputePass(0);
    ctx.bindTexture<PipelineStage::Compute>(0, Rc(msaa_sc), msaa_sc->fullView);
    (void)ctx.access<PipelineStage::Compute>(msaa_sc, msaa_sc->fullView, ResourceAccess::Read);
    ctx.endPass();

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 70, 70);
    assert(g_render_passes.size() == 1);
    assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);
    assert(msaa_sc->everNonResolveRead());
    ctx.clearState(true);
  }

  // 7. Shared MSAA texture never downgrades.
  {
    auto msaa_shared = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false, true);
    for (uint64_t f = 1; f <= 5; ++f) {
      run_clear_render_resolve_chunk(ctx, dev, 80 + f, msaa_shared, dst, true);
      assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);
    }
  }

  // 8. promotePixelFormatView (!skip_copy) latches everNonResolveRead and invalidates pendingStores.
  {
    auto msaa_pfv = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
    msaa_pfv->deferPixelFormatView();
    msaa_pfv->requirePixelFormatView(WMTPixelFormatRGBA8Uint);
    assert(msaa_pfv->pixelFormatViewPending());

    g_render_passes.clear();
    ctx.$$setEncodingContext(90, 90);
    ctx.clearColor(Rc(msaa_pfv), msaa_pfv->fullView, 0, {0.0, 0.0, 0.0, 1.0});
    auto *r = ctx.startRenderPass(0, 0, 1, 0);
    r->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(msaa_pfv, msaa_pfv->fullView, ResourceAccess::ReadWrite);
    r->colors[0].load_action = WMTLoadActionLoad;
    r->colors[0].store_action = WMTStoreActionStore;
    r->render_target_width = 64;
    r->render_target_height = 64;
    r->render_target_array_length = 0;
    r->default_raster_sample_count = 4;
    ctx.endPass();

    ctx.promotePixelFormatView(Rc(msaa_pfv), false);
    assert(r->color_store_read_mask & 1u);
    assert(msaa_pfv->everNonResolveRead());

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 90, 90);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStore);
  }

  // 9. Surviving standalone Resolve latches everNonResolveRead.
  {
    auto msaa_surv = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
    g_render_passes.clear();
    ctx.$$setEncodingContext(92, 92);
    WMT::Event ev{alloc_obj(MockKind::Event)};
    ctx.clearColor(Rc(msaa_surv), msaa_surv->fullView, 0, {0.0, 0.0, 0.0, 1.0});
    auto *r = ctx.startRenderPass(0, 0, 1, 0);
    r->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(msaa_surv, msaa_surv->fullView, ResourceAccess::ReadWrite);
    r->colors[0].load_action = WMTLoadActionLoad;
    r->colors[0].store_action = WMTStoreActionStore;
    r->render_target_width = 64;
    r->render_target_height = 64;
    r->render_target_array_length = 0;
    r->default_raster_sample_count = 4;
    ctx.endPass();

    ctx.signalEvent(std::move(ev), 1);
    ctx.resolveTexture(Rc(msaa_surv), msaa_surv->fullView, Rc(dst), dst->fullView);

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 92, 92);
    assert(msaa_surv->everNonResolveRead());
  }

  // 10. Repeat same-chunk resolve latches everNonResolveRead (markPendingStoreResolved).
  {
    auto msaa_rep = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
    auto dst2 = make_tex(dev, 1, WMTPixelFormatRGBA8Unorm, true, false, false);
    g_render_passes.clear();
    ctx.$$setEncodingContext(94, 94);
    ctx.clearColor(Rc(msaa_rep), msaa_rep->fullView, 0, {0.0, 0.0, 0.0, 1.0});
    auto *r = ctx.startRenderPass(0, 0, 1, 0);
    r->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(msaa_rep, msaa_rep->fullView, ResourceAccess::ReadWrite);
    r->colors[0].load_action = WMTLoadActionLoad;
    r->colors[0].store_action = WMTStoreActionStore;
    r->render_target_width = 64;
    r->render_target_height = 64;
    r->render_target_array_length = 0;
    r->default_raster_sample_count = 4;
    ctx.endPass();

    ctx.resolveTexture(Rc(msaa_rep), msaa_rep->fullView, Rc(dst), dst->fullView);
    ctx.resolveTexture(Rc(msaa_rep), msaa_rep->fullView, Rc(dst2), dst2->fullView);

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 94, 94);
    assert(msaa_rep->everNonResolveRead());
    assert(g_render_passes.size() == 2);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);
  }

  // 11. MSAA present(), upscale(), upscaleTemporal(), and setComputeTexture(Read) latch everNonResolveRead.
  {
    {
      CommandQueue q_p(dev);
      auto &c_p = q_p.argument_encoding_ctx;
      auto msaa_p = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
      Rc<Presenter> pres;
      c_p.$$setEncodingContext(96, 96);
      c_p.present(msaa_p, pres, 0.0, {});
      assert(msaa_p->everNonResolveRead());
    }

    auto out = make_tex(dev, 1, WMTPixelFormatRGBA8Unorm, true, false, false);
    {
      CommandQueue q_u(dev);
      auto &c_u = q_u.argument_encoding_ctx;
      auto msaa_up = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
      Rc<SpatialScaler> sc;
      c_u.$$setEncodingContext(97, 97);
      c_u.upscale(msaa_up, out, sc);
      assert(msaa_up->everNonResolveRead());
    }

    {
      CommandQueue q_tu(dev);
      auto &c_tu = q_tu.argument_encoding_ctx;
      auto msaa_tu_in = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
      auto msaa_tu_d = make_tex(dev, 4, WMTPixelFormatDepth32Float, false, false, true);
      auto msaa_tu_mv = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
      auto msaa_tu_ex = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
      Rc<TemporalScaler> tsc;
      WMTFXTemporalScalerProps props{};
      c_tu.$$setEncodingContext(98, 98);
      c_tu.upscaleTemporal(msaa_tu_in, out, msaa_tu_d, msaa_tu_mv, msaa_tu_mv->fullView, msaa_tu_ex, tsc, props);
      assert(msaa_tu_in->everNonResolveRead());
      assert(msaa_tu_d->everNonResolveRead());
      assert(msaa_tu_mv->everNonResolveRead());
      assert(msaa_tu_ex->everNonResolveRead());
    }

    auto msaa_cs = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
    ctx.$$setEncodingContext(99, 99);
    ctx.startComputePass(0);
    SimpleCommandContext<ArgumentEncodingContext> sctx{ctx};
    sctx.setComputeTexture(0, msaa_cs, msaa_cs->fullView, ResourceAccess::Read);
    ctx.endPass();
    WMT::CommandBuffer cb4{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb4, 99, 99);
    assert(msaa_cs->everNonResolveRead());
  }
}

void
test_msaa_depth_transient_store_downgrade() {
  WMT::Device dev{alloc_obj(MockKind::Device)};
  CommandQueue queue(dev);
  auto &ctx = queue.argument_encoding_ctx;
  auto rt = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
  auto rt2 = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
  auto dst = make_tex(dev, 1, WMTPixelFormatRGBA8Unorm, true, false, false);

  auto run_depth_only_chunk = [&](uint64_t seq, const Rc<Texture> &dsv, bool clear_first) {
    g_render_passes.clear();
    ctx.$$setEncodingContext(seq, seq);
    if (clear_first)
      ctx.clearDepthStencil(Rc(dsv), dsv->fullView, 1, 3, 1.0f, 0);
    auto *r = ctx.startRenderPass(3, 0, 0, 0);
    r->depth.attachment = &ctx.access<PipelineStage::Pixel>(dsv, dsv->fullView, ResourceAccess::Read);
    r->depth.load_action = WMTLoadActionLoad;
    r->depth.store_action = WMTStoreActionStore;
    r->depth_written = true;
    r->stencil.attachment = &ctx.access<PipelineStage::Pixel>(dsv, dsv->fullView, ResourceAccess::Read);
    r->stencil.load_action = WMTLoadActionLoad;
    r->stencil.store_action = WMTStoreActionStore;
    r->stencil_written = true;
    r->render_target_width = 64;
    r->render_target_height = 64;
    r->render_target_array_length = 1;
    r->default_raster_sample_count = 4;
    ctx.endPass();

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, seq, seq);
  };

  auto run_color_depth_resolve_chunk = [&](uint64_t seq, const Rc<Texture> &dsv, bool clear_first, bool extra_unresolved_color) {
    g_render_passes.clear();
    ctx.$$setEncodingContext(seq, seq);
    if (clear_first) {
      ctx.clearColor(Rc(rt), rt->fullView, 0, {0.0, 0.0, 0.0, 1.0});
      if (extra_unresolved_color)
        ctx.clearColor(Rc(rt2), rt2->fullView, 0, {0.0, 0.0, 0.0, 1.0});
      ctx.clearDepthStencil(Rc(dsv), dsv->fullView, 0, 3, 1.0f, 0);
    }
    auto *r = ctx.startRenderPass(3, 0, extra_unresolved_color ? 2 : 1, 0);
    r->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(rt, rt->fullView, ResourceAccess::ReadWrite);
    r->colors[0].load_action = WMTLoadActionLoad;
    r->colors[0].store_action = WMTStoreActionStore;
    if (extra_unresolved_color) {
      r->colors[1].attachment = &ctx.access<PipelineStage::Pixel>(rt2, rt2->fullView, ResourceAccess::ReadWrite);
      r->colors[1].load_action = WMTLoadActionLoad;
      r->colors[1].store_action = WMTStoreActionStore;
    }
    r->depth.attachment = &ctx.access<PipelineStage::Pixel>(dsv, dsv->fullView, ResourceAccess::Read);
    r->depth.load_action = WMTLoadActionLoad;
    r->depth.store_action = WMTStoreActionStore;
    r->depth_written = true;
    r->stencil.attachment = &ctx.access<PipelineStage::Pixel>(dsv, dsv->fullView, ResourceAccess::Read);
    r->stencil.load_action = WMTLoadActionLoad;
    r->stencil.store_action = WMTStoreActionStore;
    r->stencil_written = true;
    r->render_target_width = 64;
    r->render_target_height = 64;
    r->render_target_array_length = 0;
    r->default_raster_sample_count = 4;
    ctx.endPass();

    ctx.resolveTexture(Rc(rt), rt->fullView, Rc(dst), dst->fullView);

    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, seq, seq);
  };

  // 1. Depth prepass without folded MSAA color resolve NEVER discards depth/stencil.
  {
    auto dsv_prepass = make_tex(dev, 4, WMTPixelFormatDepth32Float_Stencil8, false, false, true);
    for (uint64_t f = 1; f <= 6; ++f) {
      run_depth_only_chunk(100 + f, dsv_prepass, true);
      assert(g_render_passes[0].info.depth.store_action == WMTStoreActionStore);
      assert(g_render_passes[0].info.stencil.store_action == WMTStoreActionStore);
      assert(dsv_prepass->clearResolveStreak() == 0);
    }
  }

  // 2. Render pass with folded MSAA color0 resolve + unresolved MSAA color1 Store NEVER discards depth/stencil.
  {
    auto dsv_mixed = make_tex(dev, 4, WMTPixelFormatDepth32Float_Stencil8, false, false, true);
    for (uint64_t f = 1; f <= 6; ++f) {
      run_color_depth_resolve_chunk(110 + f, dsv_mixed, true, true);
      assert(g_render_passes[0].info.depth.store_action == WMTStoreActionStore);
      assert(g_render_passes[0].info.stencil.store_action == WMTStoreActionStore);
      assert(dsv_mixed->clearResolveStreak() == 0);
    }
  }

  // 3. Pure transient MSAA depth in a pass WITH a folded MSAA color resolve (and no unresolved MSAA color Store):
  //    Store for 3 frames, DontCare from frame 4+.
  {
    auto dsv_pure = make_tex(dev, 4, WMTPixelFormatDepth32Float_Stencil8, false, false, true);
    for (uint64_t f = 1; f <= 3; ++f) {
      run_color_depth_resolve_chunk(120 + f, dsv_pure, true, false);
      assert(g_render_passes[0].info.depth.store_action == WMTStoreActionStore);
      assert(g_render_passes[0].info.stencil.store_action == WMTStoreActionStore);
    }
    for (uint64_t f = 4; f <= 6; ++f) {
      run_color_depth_resolve_chunk(120 + f, dsv_pure, true, false);
      assert(g_render_passes[0].info.depth.store_action == WMTStoreActionDontCare);
      assert(g_render_passes[0].info.stencil.store_action == WMTStoreActionDontCare);
    }

    // Cross-chunk LoadActionLoad latches ever_non_resolve_read permanently -> stays Store forever.
    run_color_depth_resolve_chunk(130, dsv_pure, false, false);
    assert(dsv_pure->everNonResolveRead());
    assert(g_render_passes[0].info.depth.store_action == WMTStoreActionStore);
    assert(g_render_passes[0].info.stencil.store_action == WMTStoreActionStore);

    for (uint64_t f = 1; f <= 5; ++f) {
      run_color_depth_resolve_chunk(130 + f, dsv_pure, true, false);
      assert(g_render_passes[0].info.depth.store_action == WMTStoreActionStore);
      assert(g_render_passes[0].info.stencil.store_action == WMTStoreActionStore);
    }
  }

  // 4. MSAA depth with has_srv == true never downgrades via streak.
  {
    auto dsv_srv = make_tex(dev, 4, WMTPixelFormatDepth32Float_Stencil8, true, false, true);
    for (uint64_t f = 1; f <= 6; ++f) {
      run_color_depth_resolve_chunk(140 + f, dsv_srv, true, false);
      assert(g_render_passes[0].info.depth.store_action == WMTStoreActionStore);
      assert(g_render_passes[0].info.stencil.store_action == WMTStoreActionStore);
    }
  }
}

void
test_msaa_opt_in_default_off() {
  WMT::Device dev{alloc_obj(MockKind::Device)};
  CommandQueue queue(dev);
  auto &ctx = queue.argument_encoding_ctx;
  auto dst = make_tex(dev, 1, WMTPixelFormatRGBA8Unorm, true, false, false);
  auto msaa_rt = make_tex(dev, 4, WMTPixelFormatRGBA8Unorm, false, false, false);
  auto msaa_dsv = make_tex(dev, 4, WMTPixelFormatDepth32Float_Stencil8, false, false, true);

  for (uint64_t f = 1; f <= 6; ++f) {
    g_render_passes.clear();
    ctx.$$setEncodingContext(300 + f, 300 + f);
    ctx.clearColor(Rc(msaa_rt), msaa_rt->fullView, 0, {0.0, 0.0, 0.0, 1.0});
    ctx.clearDepthStencil(Rc(msaa_dsv), msaa_dsv->fullView, 0, 3, 1.0f, 0);
    auto *r = ctx.startRenderPass(3, 0, 1, 0);
    r->colors[0].attachment = &ctx.access<PipelineStage::Pixel>(msaa_rt, msaa_rt->fullView, ResourceAccess::ReadWrite);
    r->colors[0].load_action = WMTLoadActionLoad;
    r->colors[0].store_action = WMTStoreActionStore;
    r->depth.attachment = &ctx.access<PipelineStage::Pixel>(msaa_dsv, msaa_dsv->fullView, ResourceAccess::Read);
    r->depth.load_action = WMTLoadActionLoad;
    r->depth.store_action = WMTStoreActionStore;
    r->depth_written = true;
    r->stencil.attachment = &ctx.access<PipelineStage::Pixel>(msaa_dsv, msaa_dsv->fullView, ResourceAccess::Read);
    r->stencil.load_action = WMTLoadActionLoad;
    r->stencil.store_action = WMTStoreActionStore;
    r->stencil_written = true;
    r->render_target_width = 64;
    r->render_target_height = 64;
    r->render_target_array_length = 0;
    r->default_raster_sample_count = 4;
    ctx.endPass();
    ctx.resolveTexture(Rc(msaa_rt), msaa_rt->fullView, Rc(dst), dst->fullView);
    WMT::CommandBuffer cb{alloc_obj(MockKind::CmdBuf)};
    (void)ctx.flushCommands(cb, 300 + f, 300 + f);
    assert(g_render_passes.size() == 1);
    assert(g_render_passes[0].info.colors[0].store_action == WMTStoreActionStoreAndMultisampleResolve);
    assert(g_render_passes[0].info.depth.store_action == WMTStoreActionStore);
    assert(g_render_passes[0].info.stencil.store_action == WMTStoreActionStore);
  }
}

void
test_structural_checks(int argc, char **argv) {
  assert(argc >= 7);
  std::string winemetal_unix = read_text(argv[1]);
  std::string pipeline_cache = read_text(argv[2]);
  std::string tex_device = read_text(argv[3]);
  std::string dxmt_ctx = read_text(argv[4]);
  std::string d3d11_swapchain = read_text(argv[5]);
  std::string dxmt_cmd = read_text(argv[6]);

  assert(winemetal_unix.find("WMTBinaryArchiveSerializeState") != std::string::npos);
  assert(winemetal_unix.find("wmt_binary_archive_state") != std::string::npos);
  assert(winemetal_unix.find("g_binary_archive_serialize_group") != std::string::npos);
  assert(winemetal_unix.find("g_binary_archive_shutting_down") != std::string::npos);
  assert(winemetal_unix.find("wmt_binary_archive_shutdown_drain") != std::string::npos);
  assert(winemetal_unix.find("__attribute__((destructor))") != std::string::npos);
  assert(winemetal_unix.find("atexit(wmt_binary_archive_drain)") == std::string::npos);
  assert(winemetal_unix.find("wmt_binary_archive_run_serialize") != std::string::npos);
  assert(winemetal_unix.find("params->url.ptr == NULL") != std::string::npos);
  assert(winemetal_unix.find("dispatch_async(wmt_binary_archive_queue()") != std::string::npos);

  assert(pipeline_cache.find("serialize_archive.serialize(nullptr, drain_err)") != std::string::npos);
  assert(tex_device.find("texture->setBindFlags(") != std::string::npos);
  assert(dxmt_ctx.find("env::getEnvVar(\"DXMT_MSAA_DISCARD_AFTER_RESOLVE\") == \"1\"") != std::string::npos);
  assert(d3d11_swapchain.find("desc_.SampleDesc.Count > 1 && backbuffer_->texture()") != std::string::npos);
  assert(dxmt_cmd.find("dilated && dilated->sampleCount() > 1") != std::string::npos);
}

} // namespace

int
main(int argc, char **argv) {
  run_in_child("", [] {
    test_explicit_discard_and_merged_depth_inheritance();
    test_msaa_opt_in_default_off();
  });
  run_in_child("0", [] {
    test_explicit_discard_and_merged_depth_inheritance();
    test_msaa_opt_in_default_off();
  });
  run_in_child("1", [] {
    test_explicit_discard_and_merged_depth_inheritance();
    test_msaa_color_transient_and_streak();
    test_msaa_depth_transient_store_downgrade();
  });
  test_structural_checks(argc, argv);
  std::puts("w8-opt: ok");
  return 0;
}
