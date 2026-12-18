#include "../../src/dxmt/dxmt_buffer_pool.hpp"
#include "../../src/dxmt/dxmt_counter.hpp"
#include "../../src/dxmt/dxmt_format.hpp"
#include "../../src/dxmt/dxmt_resource_initializer.hpp"
#include "../../src/dxmt/dxmt_ring_bump_allocator.hpp"
#include "../../src/util/config/config.hpp"
#include "../../src/util/log/log.hpp"
#include "../../src/util/wsi_platform.hpp"
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace {

enum class ObjKind {
  Buffer,
  Texture,
  View,
  Queue,
  CommandBuffer,
  Encoder,
  Event,
  AutoreleasePool,
};

struct MockBufferData {
  std::vector<uint8_t> owned_storage;
  void *placed_ptr = nullptr;
  size_t length = 0;
  WMTResourceOptions options = WMTResourceOptionCPUCacheModeDefault;
  uint64_t gpu_address = 0;

  uint8_t *
  bytes() {
    return placed_ptr ? static_cast<uint8_t *>(placed_ptr) : owned_storage.data();
  }
};

struct MockObj {
  ObjKind kind;
  uint32_t refcount = 1;
  MockBufferData buffer{};
  uint64_t event_value = 0;
};

struct DidModifyRecord {
  obj_handle_t buffer;
  uint64_t start;
  uint64_t length;
};

struct UpdateContentsRecord {
  obj_handle_t buffer;
  uint64_t offset;
  uint64_t length;
};

struct EncodedCopyToTexture {
  obj_handle_t src;
  uint64_t src_offset;
  uint32_t bytes_per_row;
  uint32_t bytes_per_image;
  WMTSize size;
  uint16_t options;
  bool is_depth_stencil_option = false;
};

static uint64_t g_next_handle = 100;
static std::unordered_map<obj_handle_t, MockObj> g_objects;
static std::unordered_map<obj_handle_t, bool> g_device_unified_memory;

static bool g_config_shared_staging = true;
static bool g_force_null_mapping = false;
static bool g_reject_placed_newbuffer = false;
static bool g_reject_all_newbuffer = false;

static uint32_t g_aligned_malloc_calls = 0;
static uint32_t g_aligned_free_calls = 0;
static uint32_t g_placed_buffers_released_before_free = 0;
static std::unordered_map<void *, std::pair<size_t, size_t>> g_live_aligned_allocs;

static uint32_t g_new_buffer_calls = 0;
static std::vector<DidModifyRecord> g_did_modify_calls;
static std::vector<UpdateContentsRecord> g_update_contents_calls;
static std::vector<EncodedCopyToTexture> g_encoded_copies;

static void
reset_counters() {
  g_aligned_malloc_calls = 0;
  g_aligned_free_calls = 0;
  g_placed_buffers_released_before_free = 0;
  g_new_buffer_calls = 0;
  g_did_modify_calls.clear();
  g_update_contents_calls.clear();
  g_encoded_copies.clear();
}

static obj_handle_t
alloc_obj(ObjKind kind) {
  obj_handle_t h = g_next_handle++;
  MockObj obj{};
  obj.kind = kind;
  g_objects.emplace(h, std::move(obj));
  return h;
}

static const uint8_t *
buffer_bytes(obj_handle_t h, size_t *out_len = nullptr) {
  auto it = g_objects.find(h);
  assert(it != g_objects.end() && it->second.kind == ObjKind::Buffer);
  if (out_len)
    *out_len = it->second.buffer.length;
  return it->second.buffer.bytes();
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
  if (std::strcmp(option, "dxmt.sharedStagingBuffers") == 0) {
    return g_config_shared_staging ? "True" : "False";
  }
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
DepthStencilPlanarFlags(WMTPixelFormat format) {
  return format == WMTPixelFormatDepth32Float_Stencil8 ? 3u : 0u;
}

uint32_t
MTLGetTexelSize(WMTPixelFormat format) {
  switch (format) {
  case WMTPixelFormatRGBA8Unorm:
    return 4;
  case WMTPixelFormatDepth32Float_Stencil8:
    return 8;
  default:
    return 4;
  }
}

namespace wsi {

void *
aligned_malloc(size_t size, size_t alignment) {
  ++g_aligned_malloc_calls;
  size_t aligned_size = ((size + alignment - 1) / alignment) * alignment;
  if (aligned_size == 0)
    aligned_size = alignment;
  void *ptr = std::aligned_alloc(alignment, aligned_size);
  assert(ptr != nullptr);
  assert((reinterpret_cast<std::uintptr_t>(ptr) % alignment) == 0);
  g_live_aligned_allocs.emplace(ptr, std::make_pair(size, alignment));
  return ptr;
}

void
aligned_free(void *ptr) {
  ++g_aligned_free_calls;
  auto it = g_live_aligned_allocs.find(ptr);
  assert(it != g_live_aligned_allocs.end());
  g_live_aligned_allocs.erase(it);
  std::free(ptr);
}

} // namespace wsi

} // namespace dxmt

extern "C" void
NSObject_retain(obj_handle_t obj) {
  if (!obj)
    return;
  auto it = g_objects.find(obj);
  if (it != g_objects.end())
    ++it->second.refcount;
}

extern "C" void
NSObject_release(obj_handle_t obj) {
  if (!obj)
    return;
  auto it = g_objects.find(obj);
  if (it == g_objects.end())
    return;
  assert(it->second.refcount > 0);
  if (--it->second.refcount == 0) {
    if (it->second.kind == ObjKind::Buffer && it->second.buffer.placed_ptr != nullptr) {
      assert(g_live_aligned_allocs.contains(it->second.buffer.placed_ptr));
      ++g_placed_buffers_released_before_free;
    }
    g_objects.erase(it);
  }
}

extern "C" obj_handle_t
NSAutoreleasePool_alloc_init() {
  return alloc_obj(ObjKind::AutoreleasePool);
}

extern "C" bool
MTLDevice_hasUnifiedMemory(obj_handle_t device) {
  auto it = g_device_unified_memory.find(device);
  return it != g_device_unified_memory.end() ? it->second : true;
}

extern "C" bool
MTLDevice_supportsFamily(obj_handle_t, enum WMTGPUFamily) {
  return true;
}

extern "C" obj_handle_t
MTLDevice_newBuffer(obj_handle_t, struct WMTBufferInfo *info) {
  ++g_new_buffer_calls;
  if (g_reject_all_newbuffer)
    return NULL_OBJECT_HANDLE;
  if (info->memory.ptr && g_reject_placed_newbuffer)
    return NULL_OBJECT_HANDLE;
  obj_handle_t h = alloc_obj(ObjKind::Buffer);
  auto &buf = g_objects.at(h).buffer;
  buf.length = info->length;
  buf.options = info->options;
  buf.gpu_address = h * 0x1000ull;
  if (info->memory.ptr) {
    buf.placed_ptr = info->memory.ptr;
    std::memset(buf.placed_ptr, 0, info->length);
  } else if ((info->options & 0xf0) != WMTResourceStorageModePrivate) {
    buf.owned_storage.assign(info->length, 0);
    info->memory.set(g_force_null_mapping ? nullptr : buf.owned_storage.data());
  } else {
    info->memory.set(nullptr);
  }
  if (g_force_null_mapping)
    info->memory.set(nullptr);
  info->gpu_address = buf.gpu_address;
  return h;
}

extern "C" obj_handle_t
MTLHeap_newBuffer(obj_handle_t, struct WMTBufferInfo *info, uint64_t) {
  return MTLDevice_newBuffer(0, info);
}

extern "C" obj_handle_t
MTLDevice_newCommandQueue(obj_handle_t, uint64_t) {
  return alloc_obj(ObjKind::Queue);
}

extern "C" obj_handle_t
MTLDevice_newSharedEvent(obj_handle_t) {
  return alloc_obj(ObjKind::Event);
}

extern "C" uint64_t
MTLSharedEvent_signaledValue(obj_handle_t event) {
  auto it = g_objects.find(event);
  return it != g_objects.end() ? it->second.event_value : 0;
}

extern "C" bool
MTLSharedEvent_waitUntilSignaledValue(obj_handle_t event, uint64_t value, uint64_t) {
  auto it = g_objects.find(event);
  return it != g_objects.end() && it->second.event_value >= value;
}

extern "C" obj_handle_t
MTLCommandQueue_commandBuffer(obj_handle_t) {
  return alloc_obj(ObjKind::CommandBuffer);
}

extern "C" obj_handle_t
MTLCommandBuffer_blitCommandEncoder(obj_handle_t) {
  return alloc_obj(ObjKind::Encoder);
}

extern "C" obj_handle_t
MTLCommandBuffer_renderCommandEncoder(obj_handle_t, struct WMTRenderPassInfo *) {
  return alloc_obj(ObjKind::Encoder);
}

extern "C" void
MTLCommandBuffer_encodeSignalEvent(obj_handle_t, obj_handle_t event, uint64_t value) {
  auto it = g_objects.find(event);
  if (it != g_objects.end())
    it->second.event_value = value;
}

extern "C" void
MTLCommandBuffer_encodeWaitForEvent(obj_handle_t, obj_handle_t, uint64_t) {}

extern "C" void
MTLCommandBuffer_commit(obj_handle_t) {}

extern "C" void
MTLCommandEncoder_endEncoding(obj_handle_t) {}

extern "C" void
MTLBlitCommandEncoder_encodeCommands(obj_handle_t, const struct wmtcmd_base *cmd_head) {
  for (const wmtcmd_base *cur = static_cast<const wmtcmd_base *>(cmd_head->next.ptr); cur != nullptr;
       cur = static_cast<const wmtcmd_base *>(cur->next.ptr)) {
    if (cur->type == WMTBlitCommandCopyFromBufferToTexture) {
      const auto *cp = reinterpret_cast<const wmtcmd_blit_copy_from_buffer_to_texture *>(cur);
      g_encoded_copies.push_back({
          .src = cp->src,
          .src_offset = cp->src_offset,
          .bytes_per_row = cp->bytes_per_row,
          .bytes_per_image = cp->bytes_per_image,
          .size = cp->size,
          .options = 0,
          .is_depth_stencil_option = false,
      });
    } else if (cur->type == WMTBlitCommandCopyFromBufferToTextureWithBlitOption) {
      const auto *cp = reinterpret_cast<const wmtcmd_blit_copy_from_buffer_to_texture_withblitoption *>(cur);
      g_encoded_copies.push_back({
          .src = cp->src,
          .src_offset = cp->src_offset,
          .bytes_per_row = cp->bytes_per_row,
          .bytes_per_image = cp->bytes_per_image,
          .size = cp->size,
          .options = cp->options,
          .is_depth_stencil_option = true,
      });
    }
  }
}

extern "C" void
MTLRenderCommandEncoder_encodeCommands(obj_handle_t, const struct wmtcmd_base *) {}

extern "C" void
MTLBuffer_didModifyRange(obj_handle_t buffer, uint64_t start, uint64_t length) {
  auto it = g_objects.find(buffer);
  assert(it != g_objects.end() && it->second.kind == ObjKind::Buffer);
  assert((it->second.buffer.options & 0xf0) == WMTResourceStorageModeManaged);
  assert(start + length <= it->second.buffer.length);
  g_did_modify_calls.push_back({buffer, start, length});
}

extern "C" void
MTLBuffer_updateContents(obj_handle_t buffer, uint64_t offset, struct WMTConstMemoryPointer data, uint64_t length) {
  auto it = g_objects.find(buffer);
  assert(it != g_objects.end() && it->second.kind == ObjKind::Buffer);
  assert(offset + length <= it->second.buffer.length);
  if (length)
    std::memcpy(it->second.buffer.bytes() + offset, data.ptr, length);
  g_update_contents_calls.push_back({buffer, offset, length});
}

extern "C" obj_handle_t
MTLDevice_newTexture(obj_handle_t, struct WMTTextureInfo *info) {
  obj_handle_t h = alloc_obj(ObjKind::Texture);
  info->gpu_resource_id = h * 0x100ull;
  return h;
}

extern "C" obj_handle_t
MTLDevice_newSharedTexture(obj_handle_t dev, struct WMTTextureInfo *info) {
  return MTLDevice_newTexture(dev, info);
}

extern "C" obj_handle_t
MTLHeap_newTexture(obj_handle_t, struct WMTTextureInfo *info, uint64_t) {
  return MTLDevice_newTexture(0, info);
}

extern "C" obj_handle_t
MTLBuffer_newTexture(obj_handle_t, struct WMTTextureInfo *info, uint64_t, uint64_t) {
  return MTLDevice_newTexture(0, info);
}

extern "C" obj_handle_t
MTLTexture_newTextureView(
    obj_handle_t, enum WMTPixelFormat, enum WMTTextureType, uint16_t, uint16_t, uint16_t, uint16_t,
    struct WMTTextureSwizzleChannels, uint64_t *gpu_resource_id
) {
  obj_handle_t h = alloc_obj(ObjKind::View);
  *gpu_resource_id = h * 0x100ull;
  return h;
}

extern "C" void
MTLResidencySet_addAllocations(obj_handle_t, const obj_handle_t *, uint64_t) {}
extern "C" void
MTLResidencySet_removeAllocations(obj_handle_t, const obj_handle_t *, uint64_t) {}
extern "C" void
MTLResidencySet_removeAllAllocations(obj_handle_t) {}
extern "C" void
MTLResidencySet_commit(obj_handle_t) {}

static WMTTextureInfo
make_tex_info(WMTPixelFormat fmt, uint32_t w, uint32_t h, uint32_t d = 1) {
  WMTTextureInfo info{};
  info.type = d > 1 ? WMTTextureType3D : WMTTextureType2D;
  info.width = w;
  info.height = h;
  info.depth = d;
  info.array_length = 1;
  info.mipmap_level_count = 1;
  info.sample_count = 1;
  info.pixel_format = fmt;
  info.usage = WMTTextureUsageShaderRead;
  return info;
}

int
main() {
  using namespace dxmt;

  const WMT::Device unified_dev(obj_handle_t(1));
  const WMT::Device discrete_dev(obj_handle_t(2));
  g_device_unified_memory[unified_dev.handle] = true;
  g_device_unified_memory[discrete_dev.handle] = false;

  // 1. Storage option selection and config gating
  {
    g_config_shared_staging = true;
    assert(UseSharedStagingBuffers(unified_dev));
    assert(!UseSharedStagingBuffers(discrete_dev));
    assert((StagingBufferResourceOptions(unified_dev, WMTResourceOptionCPUCacheModeWriteCombined) & 0xf0) ==
           WMTResourceStorageModeShared);
    assert((StagingBufferResourceOptions(discrete_dev, WMTResourceOptionCPUCacheModeWriteCombined) & 0xf0) ==
           WMTResourceStorageModeManaged);

    g_config_shared_staging = false;
    assert(!UseSharedStagingBuffers(unified_dev));
    assert((StagingBufferResourceOptions(unified_dev) & 0xf0) == WMTResourceStorageModeManaged);

    g_config_shared_staging = true;
  }

  // 2. StagingBufferBlockAllocator + RingBumpState mapped_address & aligned_malloc/free
  {
    reset_counters();
    RingBumpState<StagingBufferBlockAllocator, 8192> shared_ring(
        StagingBufferBlockAllocator(
            unified_dev, StagingBufferResourceOptions(unified_dev, WMTResourceOptionCPUCacheModeWriteCombined), false
        )
    );
    assert(!shared_ring.allocator().is_managed());

    auto [b0, off0] = shared_ring.allocate(1, 0, 256, 16);
    assert(off0 == 0);
    assert(b0.placed_address == nullptr);
    assert(b0.mapped_address != nullptr);
    assert(g_aligned_malloc_calls == 0);

    auto [b1, off1] = shared_ring.allocate(1, 0, 128, 64);
    assert(b1.buffer.handle == b0.buffer.handle);
    assert(off1 == 256);
    assert(b1.mapped_address == b0.mapped_address);

    std::vector<uint8_t> payload(128, 0x3c);
    WriteStagingData(b1.buffer, off1, ptr_add(b1.mapped_address, off1), shared_ring.allocator().is_managed(), payload.data(), payload.size());
    assert(g_update_contents_calls.empty());
    assert(g_did_modify_calls.empty());
    const uint8_t *raw = buffer_bytes(b1.buffer.handle);
    for (size_t i = 0; i < payload.size(); ++i)
      assert(raw[off1 + i] == 0x3c);
    shared_ring.free_blocks(~0ull);
  }

  // 3. placed_buffer = true uses >=16KB page-aligned wsi::aligned_malloc, releases buffer before aligned_free,
  //    and falls back to non-placed newBuffer if BytesNoCopy fails
  {
    reset_counters();
    {
      RingBumpState<StagingBufferBlockAllocator, 16384> placed_ring(
          StagingBufferBlockAllocator(
              unified_dev, StagingBufferResourceOptions(unified_dev, WMTResourceOptionCPUCacheModeWriteCombined), true
          )
      );
      auto [b0, off0] = placed_ring.allocate(1, 0, 512, 16);
      assert(off0 == 0);
      assert(b0.placed_address != nullptr);
      assert(b0.mapped_address == b0.placed_address);
      assert(reinterpret_cast<std::uintptr_t>(b0.placed_address) % 16384 == 0);
      assert(g_aligned_malloc_calls == 1);

      // Oversized unaligned ad-hoc allocation rounds placed backing size up to 16KB page multiple.
      auto [b1, off1] = placed_ring.allocate(2, 0, 17001, 16);
      assert(off1 == 0);
      assert(b1.placed_address != nullptr);
      assert(b1.mapped_address == b1.placed_address);
      assert(reinterpret_cast<std::uintptr_t>(b1.placed_address) % 16384 == 0);
      assert(g_aligned_malloc_calls == 2);
      size_t backing_len = 0;
      (void)buffer_bytes(b1.buffer.handle, &backing_len);
      assert(backing_len == 32768);

      placed_ring.free_blocks(~0ull);
      assert(g_placed_buffers_released_before_free == 2);
      assert(g_aligned_free_calls == 2);
      assert(g_live_aligned_allocs.empty());
    }
    assert(g_live_aligned_allocs.empty());

    // BytesNoCopy rejection fallback frees placed_address and allocates a non-placed buffer cleanly
    reset_counters();
    g_reject_placed_newbuffer = true;
    StagingBufferBlockAllocator placed_alloc(
        unified_dev, StagingBufferResourceOptions(unified_dev, WMTResourceOptionCPUCacheModeWriteCombined), true
    );
    auto fb = placed_alloc.allocate(512);
    assert(g_aligned_malloc_calls == 1);
    assert(g_aligned_free_calls == 1);
    assert(g_new_buffer_calls == 2);
    assert(g_live_aligned_allocs.empty());
    assert(fb.buffer != nullptr);
    assert(fb.placed_address == nullptr);
    assert(fb.mapped_address != nullptr);
    assert(fb.gpu_address != 0);
    g_reject_placed_newbuffer = false;

    // Total allocation failure handles null buffer safely with no leaks
    reset_counters();
    g_reject_all_newbuffer = true;
    auto nb = placed_alloc.allocate(512);
    assert(g_aligned_malloc_calls == 1);
    assert(g_aligned_free_calls == 1);
    assert(g_live_aligned_allocs.empty());
    assert(nb.buffer == nullptr);
    assert(nb.placed_address == nullptr);
    assert(nb.mapped_address == nullptr);
    assert(nb.gpu_address == 0);
    g_reject_all_newbuffer = false;
  }

  // 4. Multi-row pitch-mismatched uploads (WriteStagingData3D) on unified vs !hasUnifiedMemory()
  {
    // Source: 3 slices, 4 rows per slice, row bytes = 12, src_row_pitch = 20, src_depth_pitch = 96
    std::vector<uint8_t> src(3 * 96, 0xee);
    for (size_t z = 0; z < 3; ++z)
      for (size_t r = 0; r < 4; ++r)
        for (size_t c = 0; c < 12; ++c)
          src[z * 96 + r * 20 + c] = static_cast<uint8_t>((z * 64 + r * 16 + c) & 0xffu);

    // Unified memory: 0 updateContents, 0 didModifyRange
    reset_counters();
    RingBumpState<StagingBufferBlockAllocator, 8192> unified_ring(
        StagingBufferBlockAllocator(unified_dev, StagingBufferResourceOptions(unified_dev), false)
    );
    auto [ub, uoff] = unified_ring.allocate(1, 0, 3 * 4 * 12, 16);
    WriteStagingData3D(
        ub.buffer, uoff, ptr_add(ub.mapped_address, uoff), unified_ring.allocator().is_managed(),
        src.data(), 3, 4, 12, 48, 20, 96, 12, 48, 3 * 48
    );
    assert(g_update_contents_calls.empty());
    assert(g_did_modify_calls.empty());
    const uint8_t *udata = buffer_bytes(ub.buffer.handle) + uoff;
    for (size_t z = 0; z < 3; ++z)
      for (size_t r = 0; r < 4; ++r)
        for (size_t c = 0; c < 12; ++c)
          assert(udata[z * 48 + r * 12 + c] == static_cast<uint8_t>((z * 64 + r * 16 + c) & 0xffu));

    // Discrete GPU (!hasUnifiedMemory()): 0 updateContents, 1 single-range didModifyRange
    reset_counters();
    RingBumpState<StagingBufferBlockAllocator, 8192> discrete_ring(
        StagingBufferBlockAllocator(discrete_dev, StagingBufferResourceOptions(discrete_dev), false)
    );
    assert(discrete_ring.allocator().is_managed());
    auto [unused_b, unused_off] = discrete_ring.allocate(1, 0, 64, 16);
    (void)unused_b;
    (void)unused_off;
    auto [db, doff] = discrete_ring.allocate(1, 0, 3 * 48, 16);
    assert(doff == 64);
    WriteStagingData3D(
        db.buffer, doff, ptr_add(db.mapped_address, doff), discrete_ring.allocator().is_managed(),
        src.data(), 3, 4, 12, 48, 20, 96, 12, 48, 3 * 48
    );
    assert(g_update_contents_calls.empty());
    assert(g_did_modify_calls.size() == 1);
    assert(g_did_modify_calls[0].buffer == db.buffer.handle);
    assert(g_did_modify_calls[0].start == doff);
    assert(g_did_modify_calls[0].length == 3 * 48);
    const uint8_t *ddata = buffer_bytes(db.buffer.handle) + doff;
    for (size_t z = 0; z < 3; ++z)
      for (size_t r = 0; r < 4; ++r)
        for (size_t c = 0; c < 12; ++c)
          assert(ddata[z * 48 + r * 12 + c] == static_cast<uint8_t>((z * 64 + r * 16 + c) & 0xffu));

    // depth_count > 1 contiguous 3D upload (src_row_pitch == dst_row_pitch && src_depth_pitch == dst_depth_pitch)
    {
      std::vector<uint8_t> contig3d(3 * 48);
      for (size_t i = 0; i < contig3d.size(); ++i)
        contig3d[i] = static_cast<uint8_t>((i * 5 + 3) & 0xffu);

      reset_counters();
      auto [cu, cuoff] = unified_ring.allocate(2, 0, contig3d.size(), 16);
      WriteStagingData3D(
          cu.buffer, cuoff, ptr_add(cu.mapped_address, cuoff), unified_ring.allocator().is_managed(),
          contig3d.data(), 3, 4, 12, 48, 12, 48, 12, 48, contig3d.size()
      );
      assert(g_update_contents_calls.empty());
      assert(g_did_modify_calls.empty());
      assert(std::memcmp(buffer_bytes(cu.buffer.handle) + cuoff, contig3d.data(), contig3d.size()) == 0);

      reset_counters();
      auto [cd, cdoff] = discrete_ring.allocate(2, 0, contig3d.size(), 16);
      WriteStagingData3D(
          cd.buffer, cdoff, ptr_add(cd.mapped_address, cdoff), discrete_ring.allocator().is_managed(),
          contig3d.data(), 3, 4, 12, 48, 12, 48, 12, 48, contig3d.size()
      );
      assert(g_update_contents_calls.empty());
      assert(g_did_modify_calls.size() == 1);
      assert(g_did_modify_calls[0].buffer == cd.buffer.handle);
      assert(g_did_modify_calls[0].start == cdoff);
      assert(g_did_modify_calls[0].length == contig3d.size());
      assert(std::memcmp(buffer_bytes(cd.buffer.handle) + cdoff, contig3d.data(), contig3d.size()) == 0);
    }

    // depth_count > 1 slice-strided 3D upload (src_row_pitch == dst_row_pitch, src_depth_pitch > dst_depth_pitch)
    {
      std::vector<uint8_t> sliced3d(3 * 64, 0xcc);
      for (size_t z = 0; z < 3; ++z)
        for (size_t i = 0; i < 48; ++i)
          sliced3d[z * 64 + i] = static_cast<uint8_t>((z * 48 + i + 7) & 0xffu);

      reset_counters();
      auto [su, suoff] = unified_ring.allocate(3, 0, 3 * 48, 16);
      WriteStagingData3D(
          su.buffer, suoff, ptr_add(su.mapped_address, suoff), unified_ring.allocator().is_managed(),
          sliced3d.data(), 3, 4, 12, 48, 12, 64, 12, 48, 3 * 48
      );
      assert(g_update_contents_calls.empty());
      assert(g_did_modify_calls.empty());
      const uint8_t *sudata = buffer_bytes(su.buffer.handle) + suoff;
      for (size_t z = 0; z < 3; ++z)
        for (size_t i = 0; i < 48; ++i)
          assert(sudata[z * 48 + i] == static_cast<uint8_t>((z * 48 + i + 7) & 0xffu));

      reset_counters();
      auto [sd, sdoff] = discrete_ring.allocate(3, 0, 3 * 48, 16);
      WriteStagingData3D(
          sd.buffer, sdoff, ptr_add(sd.mapped_address, sdoff), discrete_ring.allocator().is_managed(),
          sliced3d.data(), 3, 4, 12, 48, 12, 64, 12, 48, 3 * 48
      );
      assert(g_update_contents_calls.empty());
      assert(g_did_modify_calls.size() == 1);
      assert(g_did_modify_calls[0].buffer == sd.buffer.handle);
      assert(g_did_modify_calls[0].start == sdoff);
      assert(g_did_modify_calls[0].length == 3 * 48);
      const uint8_t *sddata = buffer_bytes(sd.buffer.handle) + sdoff;
      for (size_t z = 0; z < 3; ++z)
        for (size_t i = 0; i < 48; ++i)
          assert(sddata[z * 48 + i] == static_cast<uint8_t>((z * 48 + i + 7) & 0xffu));
    }
  }

  // 5. ResourceInitializer::initWithData & initDepthStencilWithData (unified, discrete, and null-map fallback)
  {
    auto test_initializer = [&](WMT::Device dev, bool null_map, bool expect_did_modify, bool expect_update_contents) {
      reset_counters();
      g_force_null_mapping = null_map;

      ResourceInitializer init(dev);

      // 2D RGBA8 texture with pitch mismatch (width=3 -> 12 bytes/row, height=4, src row_pitch=20)
      auto rgba_info = make_tex_info(WMTPixelFormatRGBA8Unorm, 3, 4);
      Rc<Texture> rgba_tex = new Texture(rgba_info, dev);
      Flags<TextureAllocationFlag> tex_flags;
      tex_flags.set(TextureAllocationFlag::GpuPrivate);
      auto rgba_alloc = rgba_tex->allocate(tex_flags);

      std::vector<uint8_t> rgba_src(4 * 20, 0xaa);
      for (uint32_t r = 0; r < 4; ++r)
        for (uint32_t c = 0; c < 12; ++c)
          rgba_src[r * 20 + c] = static_cast<uint8_t>(r * 13 + c + 1);

      init.initWithData(rgba_tex.ptr(), rgba_alloc.ptr(), 0, 0, rgba_src.data(), 20, 0, 0);
      init.flushToWait();

      assert(g_encoded_copies.size() == 1);
      const auto &cp0 = g_encoded_copies[0];
      assert(!cp0.is_depth_stencil_option);
      assert(cp0.bytes_per_row == 12);
      const uint8_t *buf0 = buffer_bytes(cp0.src) + cp0.src_offset;
      for (uint32_t r = 0; r < 4; ++r)
        for (uint32_t c = 0; c < 12; ++c)
          assert(buf0[r * 12 + c] == static_cast<uint8_t>(r * 13 + c + 1));

      if (expect_update_contents) {
        assert(g_update_contents_calls.size() == 4);
        assert(g_did_modify_calls.empty());
      } else if (expect_did_modify) {
        assert(g_update_contents_calls.empty());
        assert(g_did_modify_calls.size() == 1);
        assert(g_did_modify_calls[0].buffer == cp0.src);
        assert(g_did_modify_calls[0].start == cp0.src_offset);
        assert(g_did_modify_calls[0].length == 48);
      } else {
        assert(g_update_contents_calls.empty());
        assert(g_did_modify_calls.empty());
      }

      // D24S8 depth-stencil initialization (4x3 pixels -> previously 24 updateContents calls)
      g_did_modify_calls.clear();
      g_update_contents_calls.clear();
      g_encoded_copies.clear();

      auto ds_info = make_tex_info(WMTPixelFormatDepth32Float_Stencil8, 4, 3);
      Rc<Texture> ds_tex = new Texture(ds_info, dev);
      auto ds_alloc = ds_tex->allocate(tex_flags);

      std::vector<uint8_t> d24s8_src(3 * 24, 0);
      for (uint32_t r = 0; r < 3; ++r) {
        for (uint32_t x = 0; x < 4; ++x) {
          uint32_t depth24 = (r * 4 + x + 1) * 0x10000u;
          uint8_t stencil = static_cast<uint8_t>(0x40 + r * 4 + x);
          uint32_t packed = (uint32_t(stencil) << 24) | (depth24 & 0xFFFFFFu);
          std::memcpy(d24s8_src.data() + r * 24 + x * 4, &packed, sizeof(packed));
        }
      }

      init.initWithData(
          ds_tex.ptr(), ds_alloc.ptr(), 0, 0, d24s8_src.data(), 24, 0, MTL_DXGI_FORMAT_EMULATED_D24
      );
      init.flushToWait();

      assert(g_encoded_copies.size() == 2);
      const auto &depth_cp = g_encoded_copies[0];
      const auto &stencil_cp = g_encoded_copies[1];
      assert(depth_cp.is_depth_stencil_option && depth_cp.options == WMTBlitOptionDepthFromDepthStencil);
      assert(stencil_cp.is_depth_stencil_option && stencil_cp.options == WMTBlitOptionStencilFromDepthStencil);

      const uint8_t *dbuf = buffer_bytes(depth_cp.src) + depth_cp.src_offset;
      const uint8_t *sbuf = buffer_bytes(stencil_cp.src) + stencil_cp.src_offset;
      for (uint32_t r = 0; r < 3; ++r) {
        for (uint32_t x = 0; x < 4; ++x) {
          float got_depth = 0.0f;
          std::memcpy(&got_depth, dbuf + r * depth_cp.bytes_per_row + x * 4, sizeof(got_depth));
          float expected_depth = static_cast<float>(((r * 4 + x + 1) * 0x10000u) & 0xFFFFFFu) / static_cast<float>(0xFFFFFFu);
          assert(std::fabs(got_depth - expected_depth) < 1e-6f);
          assert(sbuf[r * stencil_cp.bytes_per_row + x] == static_cast<uint8_t>(0x40 + r * 4 + x));
        }
      }

      if (expect_update_contents) {
        assert(g_update_contents_calls.size() == 24);
        assert(g_did_modify_calls.empty());
      } else if (expect_did_modify) {
        assert(g_update_contents_calls.empty());
        assert(g_did_modify_calls.size() == 2);
        assert(g_did_modify_calls[0].buffer == depth_cp.src && g_did_modify_calls[0].start == depth_cp.src_offset &&
               g_did_modify_calls[0].length == depth_cp.bytes_per_row * 3);
        assert(g_did_modify_calls[1].buffer == stencil_cp.src && g_did_modify_calls[1].start == stencil_cp.src_offset &&
               g_did_modify_calls[1].length == stencil_cp.bytes_per_row * 3);
      } else {
        assert(g_update_contents_calls.empty());
        assert(g_did_modify_calls.empty());
      }

      // D32S8 depth-stencil initialization (4x3 pixels)
      g_did_modify_calls.clear();
      g_update_contents_calls.clear();
      g_encoded_copies.clear();

      std::vector<uint8_t> d32s8_src(3 * 40, 0);
      for (uint32_t r = 0; r < 3; ++r) {
        for (uint32_t x = 0; x < 4; ++x) {
          float depth_val = 0.1f * static_cast<float>(r * 4 + x + 1);
          uint8_t stencil = static_cast<uint8_t>(0x80 + r * 4 + x);
          std::memcpy(d32s8_src.data() + r * 40 + x * 8, &depth_val, sizeof(depth_val));
          d32s8_src[r * 40 + x * 8 + 4] = stencil;
        }
      }

      init.initWithData(ds_tex.ptr(), ds_alloc.ptr(), 0, 0, d32s8_src.data(), 40, 0, 0);
      init.flushToWait();

      assert(g_encoded_copies.size() == 2);
      const uint8_t *d32buf = buffer_bytes(g_encoded_copies[0].src) + g_encoded_copies[0].src_offset;
      const uint8_t *s32buf = buffer_bytes(g_encoded_copies[1].src) + g_encoded_copies[1].src_offset;
      for (uint32_t r = 0; r < 3; ++r) {
        for (uint32_t x = 0; x < 4; ++x) {
          float got_depth = 0.0f;
          std::memcpy(&got_depth, d32buf + r * g_encoded_copies[0].bytes_per_row + x * 4, sizeof(got_depth));
          float expected_depth = 0.1f * static_cast<float>(r * 4 + x + 1);
          assert(got_depth == expected_depth);
          assert(s32buf[r * g_encoded_copies[1].bytes_per_row + x] == static_cast<uint8_t>(0x80 + r * 4 + x));
        }
      }
      if (expect_update_contents) {
        assert(g_update_contents_calls.size() == 24);
      } else if (expect_did_modify) {
        assert(g_update_contents_calls.empty());
        assert(g_did_modify_calls.size() == 2);
      } else {
        assert(g_update_contents_calls.empty());
        assert(g_did_modify_calls.empty());
      }

      g_force_null_mapping = false;
    };

    g_config_shared_staging = true;
    test_initializer(unified_dev, false, false, false);
    test_initializer(discrete_dev, false, true, false);
    test_initializer(unified_dev, true, false, true);
    test_initializer(discrete_dev, true, true, true);
  }

  // 6. Null-map (__i386__) fallback at non-zero offset (must NOT turn nullptr + offset into non-null!)
  {
    reset_counters();
    g_force_null_mapping = true;
    RingBumpState<StagingBufferBlockAllocator, 8192> null_ring(
        StagingBufferBlockAllocator(unified_dev, StagingBufferResourceOptions(unified_dev), false)
    );
    auto [b0, off0] = null_ring.allocate(1, 0, 128, 16);
    auto [b1, off1] = null_ring.allocate(1, 0, 256, 16);
    assert(off0 == 0 && off1 == 128);
    assert(b0.mapped_address == nullptr && b1.mapped_address == nullptr);

    void *mapped1 = b1.mapped_address ? ptr_add(b1.mapped_address, off1) : nullptr;
    assert(mapped1 == nullptr);

    std::vector<uint8_t> linear(256, 0x7a);
    WriteStagingData(b1.buffer, off1, mapped1, null_ring.allocator().is_managed(), linear.data(), linear.size());
    assert(g_update_contents_calls.size() == 1);
    assert(g_did_modify_calls.empty());
    const uint8_t *raw = buffer_bytes(b1.buffer.handle) + off1;
    for (size_t i = 0; i < linear.size(); ++i)
      assert(raw[i] == 0x7a);

    auto [b2, off2] = null_ring.allocate(1, 0, 32, 16);
    void *mapped2 = b2.mapped_address ? ptr_add(b2.mapped_address, off2) : nullptr;
    assert(mapped2 == nullptr);
    std::vector<uint8_t> rect(2 * 16, 0);
    for (size_t r = 0; r < 2; ++r)
      for (size_t c = 0; c < 8; ++c)
        rect[r * 16 + c] = static_cast<uint8_t>(0x90 + r * 8 + c);
    WriteStagingData3D(
        b2.buffer, off2, mapped2, null_ring.allocator().is_managed(),
        rect.data(), 1, 2, 8, 16, 16, 32, 8, 16, 16
    );
    assert(g_update_contents_calls.size() == 3);
    const uint8_t *raw2 = buffer_bytes(b2.buffer.handle) + off2;
    for (size_t r = 0; r < 2; ++r)
      for (size_t c = 0; c < 8; ++c)
        assert(raw2[r * 8 + c] == static_cast<uint8_t>(0x90 + r * 8 + c));

    // depth_count > 1 slice-strided null-map fallback
    auto [b3, off3] = null_ring.allocate(1, 0, 3 * 16, 16);
    void *mapped3 = b3.mapped_address ? ptr_add(b3.mapped_address, off3) : nullptr;
    assert(mapped3 == nullptr);
    std::vector<uint8_t> vol(3 * 24, 0);
    for (size_t z = 0; z < 3; ++z)
      for (size_t i = 0; i < 16; ++i)
        vol[z * 24 + i] = static_cast<uint8_t>(0x20 + z * 16 + i);
    WriteStagingData3D(
        b3.buffer, off3, mapped3, null_ring.allocator().is_managed(),
        vol.data(), 3, 2, 8, 16, 8, 24, 8, 16, 3 * 16
    );
    assert(g_update_contents_calls.size() == 6);
    const uint8_t *raw3 = buffer_bytes(b3.buffer.handle) + off3;
    for (size_t z = 0; z < 3; ++z)
      for (size_t i = 0; i < 16; ++i)
        assert(raw3[z * 16 + i] == static_cast<uint8_t>(0x20 + z * 16 + i));

    g_force_null_mapping = false;
  }

  // 7. CounterPool::allocateCounterSet avoids GpuManaged on unified memory and preserves it on discrete
  {
    reset_counters();
    CounterPool unified_pool(unified_dev);
    Rc<Counter> uc = new Counter();
    unified_pool.updateCounter(uc, 0x12345678u);
    assert(g_update_contents_calls.empty());
    CounterAllocation *ualloc = unified_pool.getCurrentAllocation(uc);
    uint32_t got_val = 0;
    std::memcpy(&got_val, buffer_bytes(ualloc->buffer()->buffer().handle) + ualloc->offset(), sizeof(got_val));
    assert(got_val == 0x12345678u);

    reset_counters();
    CounterPool discrete_pool(discrete_dev);
    Rc<Counter> dc = new Counter();
    discrete_pool.updateCounter(dc, 0xdeadbeefu);
    assert(g_update_contents_calls.size() == 1);
    CounterAllocation *dalloc = discrete_pool.getCurrentAllocation(dc);
    std::memcpy(&got_val, buffer_bytes(dalloc->buffer()->buffer().handle) + dalloc->offset(), sizeof(got_val));
    assert(got_val == 0xdeadbeefu);
  }

  return 0;
}
