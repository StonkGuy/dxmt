#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "../../src/dxmt/dxmt_allocation.hpp"
#include "../../src/dxmt/dxmt_buffer.hpp"
#include "../../src/dxmt/dxmt_buffer_pool.hpp"
#include "../../src/dxmt/dxmt_command_queue.hpp"
#include "../../src/dxmt/dxmt_context.hpp"
#include "../../src/dxmt/dxmt_dynamic.hpp"
#include "../../src/dxmt/dxmt_format.hpp"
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

static uint64_t g_next_handle = 1000;
static std::unordered_map<obj_handle_t, MockObj> g_objs;
static std::vector<RecordedRenderPass> g_render_passes;
static uint32_t g_blit_encoders = 0;
static uint32_t g_blit_cmds = 0;

obj_handle_t
alloc_obj(MockKind k) {
  obj_handle_t h = g_next_handle++;
  g_objs.emplace(h, MockObj{k, 1, h * 0x1000ull, {}});
  return h;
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
  if (it != g_objs.end() && --it->second.refcount == 0)
    g_objs.erase(it);
}

extern "C" bool
MTLDevice_supportsFamily(obj_handle_t, enum WMTGPUFamily) {
  return true;
}

extern "C" bool
MTLDevice_hasUnifiedMemory(obj_handle_t) {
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
  ++g_blit_encoders;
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
MTLBlitCommandEncoder_encodeCommands(obj_handle_t, const struct wmtcmd_base *head) {
  struct wmtcmd_base *cur = const_cast<struct wmtcmd_base *>(head);
  while (cur) {
    if (cur->type != WMTBlitCommandNop && cur->type != WMTBlitCommandEndEncoding)
      ++g_blit_cmds;
    cur = static_cast<struct wmtcmd_base *>(cur->next.get());
  }
}

extern "C" void
MTLRenderCommandEncoder_useResource(obj_handle_t, obj_handle_t, enum WMTResourceUsage, enum WMTRenderStages) {}

extern "C" void
MTLRenderCommandEncoder_memoryBarrier(obj_handle_t, enum WMTBarrierScope, enum WMTRenderStages, enum WMTRenderStages) {}

extern "C" void
MTLCommandEncoder_setLabel(obj_handle_t, obj_handle_t) {}

extern "C" void
MTLCommandEncoder_endEncoding(obj_handle_t) {}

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
make_dsv_texture(WMT::Device dev) {
  WMTTextureInfo info{};
  info.type = WMTTextureType2D;
  info.pixel_format = WMTPixelFormatDepth32Float;
  info.width = 64;
  info.height = 64;
  info.depth = 1;
  info.array_length = 1;
  info.mipmap_level_count = 1;
  info.sample_count = 1;
  info.usage = WMTTextureUsageRenderTarget | WMTTextureUsageShaderRead;
  return new Texture(info, dev);
}

void
test_w7_03_and_11_render_encoder_divert() {
  WMT::Device dev{alloc_obj(MockKind::Device)};
  CommandQueue queue(dev);
  ArgumentEncodingContext &ctx = queue.argument_encoding_ctx;

  RenderEncoderData red(0);
  assert(red.render_target_count == 0);
  red.ensureColorAttachment(2);
  assert(red.render_target_count == 3);
  red.ensureColorAttachment(1);
  assert(red.render_target_count == 3);

  static_assert(sizeof(RenderEncoderData::last_argbuf_cb) / sizeof(RenderEncoderData::last_argbuf_cb[0]) == 5);
  static_assert(sizeof(RenderEncoderData::last_argbuf_srv) / sizeof(RenderEncoderData::last_argbuf_srv[0]) == 5);

  ctx.$$setEncodingContext(1, 1, nullptr);
  auto *enc = ctx.startRenderPass(0, 0, 0, 0);
  assert(enc != nullptr);
  enc->render_target_width = 64;
  enc->render_target_height = 64;
  enc->render_target_array_length = 1;
  enc->default_raster_sample_count = 1;
  assert(!enc->pipeline_invalid);

  enc->pipeline_invalid = true;
  wmtcmd_render_draw &diverted = ctx.encodeRenderCommand<wmtcmd_render_draw>();
  diverted.type = WMTRenderCommandDraw;
  diverted.primitive_type = WMTPrimitiveTypeTriangle;
  diverted.vertex_start = 0;
  diverted.vertex_count = 3;
  diverted.instance_count = 1;
  diverted.base_instance = 0;
  // Diverted draw must NOT enter cmd_tail linked list!
  assert(enc->cmd_tail == reinterpret_cast<wmtcmd_base *>(&enc->cmd_head));

  enc->pipeline_invalid = false;
  wmtcmd_render_draw &real_draw = ctx.encodeRenderCommand<wmtcmd_render_draw>();
  real_draw.type = WMTRenderCommandDraw;
  assert(enc->cmd_tail == reinterpret_cast<wmtcmd_base *>(&real_draw));

  enc->argbuf_cb_valid_mask = 0x1f;
  enc->argbuf_srv_valid_mask = 0x1f;
  ctx.invalidateRenderArgbufBindings();
  assert(enc->argbuf_cb_valid_mask == 0);
  assert(enc->argbuf_srv_valid_mask == 0);

  ctx.endPass();
  WMT::Reference<WMT::CommandBuffer> cmdbuf = WMT::CommandQueue{dev}.commandBuffer();
  ctx.flushCommands(cmdbuf, 1, 1);
}

void
test_w7_04_resource_initializer_batch() {
  WMT::Device dev{alloc_obj(MockKind::Device)};
  ResourceInitializer init(dev);

  auto empty_batch = init.takePendingBatch();
  assert(empty_batch.empty());
  init.recycleBatch(std::move(empty_batch));

  g_blit_encoders = 0;
  g_blit_cmds = 0;
  Rc<Buffer> buf = new Buffer(4096, dev);
  Flags<BufferAllocationFlag> flags;
  flags.set(BufferAllocationFlag::CpuInvisible);
  auto alloc = buf->allocate(flags);

  init.initWithZero(alloc.ptr(), 0, 4096);

  auto batch = init.takePendingBatch();
  assert(!batch.empty());
  assert(batch.hasCommands());

  // Subsequent takePendingBatch() must be empty once first batch is taken.
  auto second_empty = init.takePendingBatch();
  assert(second_empty.empty());

  WMT::Reference<WMT::CommandBuffer> cmdbuf = WMT::CommandQueue{dev}.commandBuffer();
  batch.encode(cmdbuf);
  assert(g_blit_encoders == 1);
  assert(g_blit_cmds == 1);

  init.recycleBatch(std::move(batch));
  assert(batch.empty());
  assert(batch.cpu_command_heap == nullptr);

  // Verify recycled heap works on next initialization.
  auto alloc2 = buf->allocate(flags);
  init.initWithZero(alloc2.ptr(), 0, 4096);
  auto batch2 = init.takePendingBatch();
  assert(batch2.hasCommands());
  batch2.encode(cmdbuf);
  assert(g_blit_encoders == 2);
  assert(g_blit_cmds == 2);
  init.recycleBatch(std::move(batch2));

  // Verify zero_buffer_ initialization emits immediate upload_queue_ fill and wait_upload_seq_id.
  WMTTextureInfo sr_info{};
  sr_info.type = WMTTextureType2D;
  sr_info.pixel_format = WMTPixelFormatRGBA8Unorm;
  sr_info.width = 16;
  sr_info.height = 16;
  sr_info.depth = 1;
  sr_info.array_length = 1;
  sr_info.mipmap_level_count = 1;
  sr_info.sample_count = 1;
  sr_info.usage = WMTTextureUsageShaderRead;
  Rc<Texture> sr_tex = new Texture(sr_info, dev);
  auto sr_alloc = sr_tex->allocate(Flags<TextureAllocationFlag>{TextureAllocationFlag::GpuPrivate});
  g_blit_cmds = 0;
  init.initWithZero(sr_tex.ptr(), sr_alloc.ptr(), 0, 0);
  assert(g_blit_cmds == 1); // zero_buffer_ FillBuffer committed immediately on upload_queue_
  auto batch3 = init.takePendingBatch();
  assert(batch3.wait_upload_seq_id != 0);
  assert(batch3.hasCommands());
  init.recycleBatch(std::move(batch3));
  assert(init.flushToWait() != 0);
}

void
test_w7_05_rw_ro_dsv_merge_guards() {
  WMT::Device dev{alloc_obj(MockKind::Device)};
  CommandQueue queue(dev);
  ArgumentEncodingContext &ctx = queue.argument_encoding_ctx;
  Rc<Texture> dsv = make_dsv_texture(dev);
  auto dsv_alloc = dsv->allocate(Flags<TextureAllocationFlag>{TextureAllocationFlag::GpuPrivate});
  dsv->rename(Rc<TextureAllocation>(dsv_alloc));
  auto &dsv_view = dsv->view(dsv->fullView, dsv_alloc.ptr());

  auto run_rw_then_ro = [&](bool set_samples_srv, bool set_ro_depth_written) -> size_t {
    g_render_passes.clear();
    ctx.$$setEncodingContext(1, 1, nullptr);

    auto *r0 = ctx.startRenderPass(1, 0, 0, 0);
    r0->render_target_width = 64;
    r0->render_target_height = 64;
    r0->render_target_array_length = 1;
    r0->default_raster_sample_count = 1;
    r0->depth.attachment = dsv_view;
    r0->depth.load_action = WMTLoadActionClear;
    r0->depth.store_action = WMTStoreActionStore;
    r0->depth_written = true;
    ctx.endPass();

    auto *r1 = ctx.startRenderPass(1, 1, 0, 0);
    r1->render_target_width = 64;
    r1->render_target_height = 64;
    r1->render_target_array_length = 1;
    r1->default_raster_sample_count = 1;
    r1->depth.attachment = dsv_view;
    r1->depth.load_action = WMTLoadActionLoad;
    r1->depth.store_action = WMTStoreActionDontCare;
    if (set_samples_srv)
      r1->samples_dsv_as_srv = true;
    if (set_ro_depth_written)
      r1->depth_written = true;
    ctx.endPass();

    WMT::Reference<WMT::CommandBuffer> cmdbuf = WMT::CommandQueue{dev}.commandBuffer();
    ctx.flushCommands(cmdbuf, 1, 1);
    return g_render_passes.size();
  };

  // Safe RW -> RO merges into 1 render encoder with store_action preserved.
  assert(run_rw_then_ro(false, false) == 1);
  assert(g_render_passes[0].info.depth.store_action == WMTStoreActionStore);

  // Blocked when RO pass samples DSV as SRV/UAV.
  assert(run_rw_then_ro(true, false) == 2);

  // Blocked when RO pass writes depth (depth_written == true).
  assert(run_rw_then_ro(false, true) == 2);

  // 3-pass test: RW -> RO(depth_written=true) -> RO(depth_written=false).
  // r1 + r2 merge while preserving depth_written == true, blocking merge with r0 -> 2 passes.
  {
    g_render_passes.clear();
    ctx.$$setEncodingContext(1, 1, nullptr);
    auto *r0 = ctx.startRenderPass(1, 0, 0, 0);
    r0->render_target_width = 64;
    r0->render_target_height = 64;
    r0->render_target_array_length = 1;
    r0->default_raster_sample_count = 1;
    r0->depth.attachment = dsv_view;
    r0->depth.load_action = WMTLoadActionClear;
    r0->depth.store_action = WMTStoreActionStore;
    r0->depth_written = true;
    ctx.endPass();

    auto *r1 = ctx.startRenderPass(1, 1, 0, 0);
    r1->render_target_width = 64;
    r1->render_target_height = 64;
    r1->render_target_array_length = 1;
    r1->default_raster_sample_count = 1;
    r1->depth.attachment = dsv_view;
    r1->depth.load_action = WMTLoadActionLoad;
    r1->depth.store_action = WMTStoreActionDontCare;
    r1->depth_written = true;
    ctx.endPass();

    auto *r2 = ctx.startRenderPass(1, 1, 0, 0);
    r2->render_target_width = 64;
    r2->render_target_height = 64;
    r2->render_target_array_length = 1;
    r2->default_raster_sample_count = 1;
    r2->depth.attachment = dsv_view;
    r2->depth.load_action = WMTLoadActionLoad;
    r2->depth.store_action = WMTStoreActionDontCare;
    ctx.endPass();

    WMT::Reference<WMT::CommandBuffer> cmdbuf = WMT::CommandQueue{dev}.commandBuffer();
    ctx.flushCommands(cmdbuf, 1, 1);
    assert(g_render_passes.size() == 2);
  }
}

void
test_w7_07_and_10_pool_and_texture_view() {
  static_assert(BufferPool<WMT::Reference<WMT::Buffer>>::kMaxEntries == 64);
  static_assert(BufferPool<WMT::Reference<WMT::Buffer>>::kMaxTotalBytes == 64 * 1024 * 1024);

  WMT::Device dev{alloc_obj(MockKind::Device)};
  Rc<Texture> tex = make_dsv_texture(dev);
  auto alloc = tex->allocate(Flags<TextureAllocationFlag>{TextureAllocationFlag::GpuPrivate});
  tex->rename(Rc<TextureAllocation>(alloc));

  TextureViewDescriptor full_desc{};
  full_desc.type = WMTTextureType2D;
  full_desc.format = WMTPixelFormatDepth32Float;
  full_desc.firstMiplevel = 0;
  full_desc.miplevelCount = 1;
  full_desc.firstArraySlice = 0;
  full_desc.arraySize = 1;

  // Matching fullViewDescriptor_ hits lock-free fast path returning fullView.
  TextureViewKey k0 = tex->createView(full_desc);
  assert(k0 == tex->fullView);

  // Calling inline view() succeeds for both fullView and custom view.
  TextureView &v0 = tex->view(k0);
  assert(v0.texture);

  TextureViewDescriptor sub_desc = full_desc;
  sub_desc.format = WMTPixelFormatR32Float;
  TextureViewKey k1 = tex->createView(sub_desc);
  assert(k1 != tex->fullView);
  TextureViewKey k2 = tex->createView(sub_desc);
  assert(k1 == k2);
  assert(tex->view(k1).texture);
}

} // namespace

int
main() {
  test_w7_03_and_11_render_encoder_divert();
  test_w7_04_resource_initializer_batch();
  test_w7_05_rw_ro_dsv_merge_guards();
  test_w7_07_and_10_pool_and_texture_view();
  return 0;
}
