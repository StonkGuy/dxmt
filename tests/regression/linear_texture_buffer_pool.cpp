#include "../../src/dxmt/dxmt_texture.hpp"
#include "../../src/dxmt/dxmt_buffer_pool.hpp"
#include "../../src/util/config/config.hpp"
#include "../../src/util/log/log.hpp"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace {

enum class ObjKind {
  Buffer,
  Texture,
  View,
};

struct MockObj {
  ObjKind kind;
  uint32_t refcount = 1;
  std::vector<uint8_t> storage;
  uint64_t gpu_address = 0;
};

static uint64_t next_handle = 100;
static std::unordered_map<obj_handle_t, MockObj> mock_objects;
static std::vector<ObjKind> release_order;
static uint32_t new_buffer_calls = 0;
static uint32_t new_texture_from_buffer_calls = 0;
static uint32_t live_buffers = 0;
static uint32_t live_textures = 0;
static uint32_t live_views = 0;
static size_t pool_size_on_texture_release = 0;
static bool pool_config_enabled = true;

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
Config::getOptionValue(const char *option) const {
  if (std::strcmp(option, "dxmt.poolLinearTextureBuffers") == 0) {
    return pool_config_enabled ? "True" : "False";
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

BufferPool<WMT::Reference<WMT::Buffer>, dxmt::mutex> &
GlobalBufferPool() {
  static auto *pool = new BufferPool<WMT::Reference<WMT::Buffer>, dxmt::mutex>(true);
  return *pool;
}

} // namespace dxmt

extern "C" void
NSObject_retain(obj_handle_t obj) {
  if (!obj)
    return;
  auto it = mock_objects.find(obj);
  if (it != mock_objects.end())
    ++it->second.refcount;
}

extern "C" void
NSObject_release(obj_handle_t obj) {
  if (!obj)
    return;
  auto it = mock_objects.find(obj);
  if (it == mock_objects.end())
    return;
  assert(it->second.refcount > 0);
  if (--it->second.refcount == 0) {
    release_order.push_back(it->second.kind);
    switch (it->second.kind) {
    case ObjKind::Buffer:
      --live_buffers;
      break;
    case ObjKind::Texture:
      // Cached views must already be cleared before the linear texture wrapper is released,
      // and the backing buffer must not yet have been released into GlobalBufferPool().
      assert(live_views == 0);
      pool_size_on_texture_release = dxmt::GlobalBufferPool().size();
      --live_textures;
      break;
    case ObjKind::View:
      --live_views;
      break;
    }
    mock_objects.erase(it);
  }
}

extern "C" obj_handle_t
MTLDevice_newBuffer(obj_handle_t, struct WMTBufferInfo *info) {
  ++new_buffer_calls;
  obj_handle_t h = next_handle++;
  MockObj obj;
  obj.kind = ObjKind::Buffer;
  obj.gpu_address = h * 0x1000ull;
  bool has_mapping = (info->options & 0xf0) != WMTResourceStorageModePrivate;
  if (has_mapping) {
    obj.storage.assign(info->length, 0);
    info->memory.set(obj.storage.data());
  } else {
    info->memory.set(nullptr);
  }
  info->gpu_address = obj.gpu_address;
  mock_objects.emplace(h, std::move(obj));
  ++live_buffers;
  return h;
}

extern "C" obj_handle_t
MTLBuffer_newTexture(obj_handle_t buffer, struct WMTTextureInfo *info, uint64_t, uint64_t) {
  ++new_texture_from_buffer_calls;
  assert(mock_objects.contains(buffer));
  obj_handle_t h = next_handle++;
  MockObj obj;
  obj.kind = ObjKind::Texture;
  mock_objects.emplace(h, std::move(obj));
  info->gpu_resource_id = h * 0x100ull;
  ++live_textures;
  return h;
}

extern "C" obj_handle_t
MTLTexture_newTextureView(
    obj_handle_t texture, enum WMTPixelFormat, enum WMTTextureType, uint16_t, uint16_t, uint16_t, uint16_t,
    struct WMTTextureSwizzleChannels, uint64_t *gpu_resource_id
) {
  assert(mock_objects.contains(texture));
  obj_handle_t h = next_handle++;
  MockObj obj;
  obj.kind = ObjKind::View;
  mock_objects.emplace(h, std::move(obj));
  *gpu_resource_id = h * 0x100ull;
  ++live_views;
  return h;
}

extern "C" obj_handle_t
MTLDevice_newTexture(obj_handle_t, struct WMTTextureInfo *info) {
  obj_handle_t h = next_handle++;
  MockObj obj;
  obj.kind = ObjKind::Texture;
  mock_objects.emplace(h, std::move(obj));
  info->gpu_resource_id = h * 0x100ull;
  ++live_textures;
  return h;
}

extern "C" obj_handle_t
MTLDevice_newSharedTexture(obj_handle_t device, struct WMTTextureInfo *info) {
  return MTLDevice_newTexture(device, info);
}

extern "C" obj_handle_t
MTLHeap_newTexture(obj_handle_t, struct WMTTextureInfo *info, uint64_t) {
  obj_handle_t h = next_handle++;
  MockObj obj;
  obj.kind = ObjKind::Texture;
  mock_objects.emplace(h, std::move(obj));
  info->gpu_resource_id = h * 0x100ull;
  ++live_textures;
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

int
main() {
  using namespace dxmt;

  // 1. Policy helper checks
  {
    Flags<TextureAllocationFlag> shared_flags;
    shared_flags.set(TextureAllocationFlag::ShaderReadonly);
    shared_flags.set(TextureAllocationFlag::CpuWriteCombined);
    assert(LinearTextureBufferPoolable(shared_flags, false, true));
    assert(!LinearTextureBufferPoolable(shared_flags, true, true));
    assert(!LinearTextureBufferPoolable(shared_flags, false, false));

    auto managed = shared_flags;
    managed.set(TextureAllocationFlag::GpuManaged);
    assert(!LinearTextureBufferPoolable(managed, false, true));

    auto heap = shared_flags;
    heap.set(TextureAllocationFlag::AllocatedOnHeap);
    assert(!LinearTextureBufferPoolable(heap, false, true));

    auto priv = shared_flags;
    priv.set(TextureAllocationFlag::CpuInvisible);
    assert(!LinearTextureBufferPoolable(priv, false, true));
  }

  WMT::Device dev(obj_handle_t(1));
  WMTTextureInfo info{};
  info.type = WMTTextureType2D;
  info.width = 64;
  info.height = 16;
  info.depth = 1;
  info.array_length = 1;
  info.mipmap_level_count = 1;
  info.sample_count = 1;
  info.pixel_format = WMTPixelFormatRGBA8Unorm;
  info.usage = WMTTextureUsageShaderRead;

  Rc<Texture> tex = new Texture(4096, 256, info, dev);
  auto alt_view = tex->createView({
      .format = WMTPixelFormatRGBA8Unorm_sRGB,
      .type = WMTTextureType2D,
      .firstMiplevel = 0,
      .miplevelCount = 1,
      .firstArraySlice = 0,
      .arraySize = 1,
  });

  Flags<TextureAllocationFlag> shared_flags;
  shared_flags.set(TextureAllocationFlag::ShaderReadonly);
  shared_flags.set(TextureAllocationFlag::CpuWriteCombined);

  // 2. Shared linear texture allocation pools backing buffer and clears cached_view_ & obj_ before release
  {
    auto a1 = tex->allocate(shared_flags);
    assert(new_buffer_calls == 1);
    assert(new_texture_from_buffer_calls == 1);
    assert(a1->mappedMemory != nullptr);
    auto *bytes = static_cast<uint8_t *>(a1->mappedMemory);
    for (size_t i = 0; i < 4096; ++i)
      assert(bytes[i] == 0);
    std::memset(bytes, 0xa5, 4096);

    // Populate cached_view_ on a1
    (void)tex->view(alt_view, a1.ptr());
    assert(live_views == 1 && live_textures == 1 && live_buffers == 1);
    obj_handle_t buf_handle = a1->residencyObject().handle;

    release_order.clear();
    pool_size_on_texture_release = ~size_t(0);
    a1 = nullptr;

    // View released first, then linear texture wrapper, and backing buffer stays alive in GlobalBufferPool()
    assert(pool_size_on_texture_release == 0);
    assert((release_order == std::vector<ObjKind>{ObjKind::View, ObjKind::Texture}));
    assert(live_views == 0 && live_textures == 0 && live_buffers == 1);
    assert(GlobalBufferPool().size() == 1);
    assert(GlobalBufferPool().totalBytes() == 4096);

    // Next allocation hits the pool with zero new Metal buffers and zeroed memory
    auto a2 = tex->allocate(shared_flags);
    assert(new_buffer_calls == 1);
    assert(new_texture_from_buffer_calls == 2);
    assert(GlobalBufferPool().size() == 0);
    assert(a2->residencyObject().handle == buf_handle);
    auto *bytes2 = static_cast<uint8_t *>(a2->mappedMemory);
    for (size_t i = 0; i < 4096; ++i)
      assert(bytes2[i] == 0);
    std::memset(bytes2, 0x5a, 4096);
    a2 = nullptr;
    assert(GlobalBufferPool().size() == 1);
  }

  // 3. Pooled buffer preserves gpu_address for BufferAllocation consumers and vice versa
  {
    WMT::Reference<WMT::Buffer> acquired;
    uint64_t gpu_addr = 0;
    void *mapped = nullptr;
    WMTResourceOptions expected_opt = WMTResourceHazardTrackingModeUntracked | WMTResourceOptionCPUCacheModeWriteCombined;
    assert(GlobalBufferPool().acquire(dev.handle, 4096, expected_opt, acquired, gpu_addr, mapped));
    assert(acquired && gpu_addr != 0 && mapped != nullptr);
    std::memset(mapped, 0x77, 4096);
    GlobalBufferPool().release(dev.handle, 4096, expected_opt, std::move(acquired), gpu_addr, mapped);
    assert(GlobalBufferPool().size() == 1);

    auto a3 = tex->allocate(shared_flags);
    assert(new_buffer_calls == 1);
    auto *bytes3 = static_cast<uint8_t *>(a3->mappedMemory);
    for (size_t i = 0; i < 4096; ++i)
      assert(bytes3[i] == 0);
    a3 = nullptr;
    assert(GlobalBufferPool().size() == 1);
  }

  // 4. Non-poolable linear texture allocations (GpuManaged, CpuInvisible, AllocatedOnHeap) bypass GlobalBufferPool()
  {
    unsigned bufs_before = new_buffer_calls;
    Flags<TextureAllocationFlag> managed_flags;
    managed_flags.set(TextureAllocationFlag::ShaderReadonly);
    managed_flags.set(TextureAllocationFlag::GpuManaged);
    auto m1 = tex->allocate(managed_flags);
    assert(new_buffer_calls == bufs_before + 1);
    release_order.clear();
    pool_size_on_texture_release = ~size_t(0);
    m1 = nullptr;
    assert(pool_size_on_texture_release == 1);
    assert((release_order == std::vector<ObjKind>{ObjKind::Texture, ObjKind::Buffer}));
    assert(GlobalBufferPool().size() == 1);

    Flags<TextureAllocationFlag> private_flags;
    private_flags.set(TextureAllocationFlag::ShaderReadonly);
    private_flags.set(TextureAllocationFlag::CpuInvisible);
    auto p1 = tex->allocate(private_flags);
    assert(new_buffer_calls == bufs_before + 2);
    release_order.clear();
    pool_size_on_texture_release = ~size_t(0);
    p1 = nullptr;
    assert(pool_size_on_texture_release == 1);
    assert((release_order == std::vector<ObjKind>{ObjKind::Texture, ObjKind::Buffer}));
    assert(GlobalBufferPool().size() == 1);

    Flags<TextureAllocationFlag> heap_flags = shared_flags;
    heap_flags.set(TextureAllocationFlag::AllocatedOnHeap);
    auto h1 = tex->allocate(heap_flags);
    assert(new_buffer_calls == bufs_before + 3);
    release_order.clear();
    pool_size_on_texture_release = ~size_t(0);
    h1 = nullptr;
    assert(pool_size_on_texture_release == 1);
    assert((release_order == std::vector<ObjKind>{ObjKind::Texture, ObjKind::Buffer}));
    assert(GlobalBufferPool().size() == 1);
  }

  return 0;
}
