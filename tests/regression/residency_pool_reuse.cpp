#include "../../src/dxmt/dxmt_buffer.hpp"
#include "../../src/dxmt/dxmt_buffer_pool.hpp"
#include "../../src/dxmt/dxmt_texture.hpp"
#include "../../src/util/config/config.hpp"
#include "../../src/util/log/log.hpp"
#include "../../src/util/wsi_platform.hpp"
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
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
  bool placed = false;
};

enum class TraceEventKind {
  RemoveResidency,
  DestroyBuffer,
  DestroyTexture,
};

struct TraceEvent {
  TraceEventKind kind;
  obj_handle_t set;
  obj_handle_t obj;
};

static uint64_t next_handle = 100;
static std::unordered_map<obj_handle_t, MockObj> mock_objects;
static std::unordered_map<obj_handle_t, std::unordered_set<obj_handle_t>> staged_residency;
static std::unordered_map<obj_handle_t, std::unordered_set<obj_handle_t>> committed_residency;
static std::unordered_set<void *> live_placed_allocs;
static std::vector<TraceEvent> trace_events;

static uint32_t new_buffer_calls = 0;
static uint32_t add_alloc_calls = 0;
static uint32_t remove_alloc_calls = 0;
static uint32_t commit_calls = 0;
static bool verify_pool_unlocked_on_remove = false;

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
  live_placed_allocs.insert(ptr);
  return ptr;
}

void
aligned_free(void *ptr) {
  if (!ptr)
    return;
  assert(live_placed_allocs.erase(ptr) == 1);
  std::free(ptr);
}

} // namespace wsi

} // namespace dxmt

extern "C" bool
MTLDevice_supportsFamily(obj_handle_t, enum WMTGPUFamily) {
  return true;
}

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
    if (it->second.kind == ObjKind::Buffer) {
      trace_events.push_back({TraceEventKind::DestroyBuffer, 0, obj});
    } else if (it->second.kind == ObjKind::Texture) {
      trace_events.push_back({TraceEventKind::DestroyTexture, 0, obj});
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
  if (info->memory.ptr) {
    obj.placed = true;
  } else if ((info->options & 0xf0) != WMTResourceStorageModePrivate) {
    obj.storage.assign(static_cast<size_t>(info->length), 0);
    info->memory.set(obj.storage.data());
  } else {
    info->memory.set(nullptr);
  }
  info->gpu_address = obj.gpu_address;
  mock_objects.emplace(h, std::move(obj));
  return h;
}

extern "C" obj_handle_t
MTLHeap_newBuffer(obj_handle_t, struct WMTBufferInfo *info, uint64_t) {
  return MTLDevice_newBuffer(0, info);
}

extern "C" obj_handle_t
MTLBuffer_newTexture(obj_handle_t buffer, struct WMTTextureInfo *info, uint64_t, uint64_t) {
  assert(mock_objects.contains(buffer));
  obj_handle_t h = next_handle++;
  MockObj obj;
  obj.kind = ObjKind::Texture;
  mock_objects.emplace(h, std::move(obj));
  info->gpu_resource_id = h * 0x100ull;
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
  return h;
}

extern "C" obj_handle_t
MTLDevice_newTexture(obj_handle_t, struct WMTTextureInfo *info) {
  obj_handle_t h = next_handle++;
  MockObj obj;
  obj.kind = ObjKind::Texture;
  mock_objects.emplace(h, std::move(obj));
  info->gpu_resource_id = h * 0x100ull;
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
  return h;
}

extern "C" void
MTLResidencySet_addAllocations(obj_handle_t set, const obj_handle_t *allocations, uint64_t count) {
  ++add_alloc_calls;
  for (uint64_t i = 0; i < count; ++i) {
    assert(mock_objects.contains(allocations[i]));
    staged_residency[set].insert(allocations[i]);
  }
}

extern "C" void
MTLResidencySet_removeAllocations(obj_handle_t set, const obj_handle_t *allocations, uint64_t count) {
  ++remove_alloc_calls;
  if (verify_pool_unlocked_on_remove) {
    // Must not deadlock: GlobalBufferPool() drops evicted residency outside mutex_.
    (void)dxmt::GlobalBufferPool().size();
  }
  for (uint64_t i = 0; i < count; ++i) {
    // Residency removal must happen while the underlying Metal allocation is still live.
    assert(mock_objects.contains(allocations[i]));
    staged_residency[set].erase(allocations[i]);
    trace_events.push_back({TraceEventKind::RemoveResidency, set, allocations[i]});
  }
}

extern "C" void
MTLResidencySet_removeAllAllocations(obj_handle_t set) {
  staged_residency[set].clear();
}

extern "C" void
MTLResidencySet_commit(obj_handle_t set) {
  ++commit_calls;
  committed_residency[set] = staged_residency[set];
}

static size_t
find_trace_index(TraceEventKind kind, obj_handle_t obj) {
  for (size_t i = 0; i < trace_events.size(); ++i) {
    if (trace_events[i].kind == kind && trace_events[i].obj == obj)
      return i;
  }
  return ~size_t(0);
}

int
main() {
  using namespace dxmt;

  WMT::Device dev(obj_handle_t(1));
  const obj_handle_t kSet1Handle = 1001;
  const obj_handle_t kSet2Handle = 1002;
  Rc<ResidencySetTracker> set1 = new ResidencySetTracker(WMT::Reference<WMT::ResidencySet>(kSet1Handle));
  Rc<ResidencySetTracker> set2 = new ResidencySetTracker(WMT::Reference<WMT::ResidencySet>(kSet2Handle));

  // 1. 50 pooled BufferAllocation acquire/release cycles on the same ResidencySetTracker:
  //    only 1 addAllocations call and 0 removeAllocations calls across all 50 cycles.
  Rc<Buffer> buf = new Buffer(4096, dev);
  Flags<BufferAllocationFlag> shared_buf_flags;
  shared_buf_flags.set(BufferAllocationFlag::CpuWriteCombined);
  obj_handle_t pooled_handle = 0;
  {
    for (int i = 0; i < 50; ++i) {
      auto alloc = buf->allocate(shared_buf_flags);
      if (i == 0)
        pooled_handle = alloc->buffer().handle;
      assert(alloc->buffer().handle == pooled_handle);
      alloc->useResidencySet(set1.ptr(), alloc->buffer());
      set1->commit();
    }
    assert(new_buffer_calls == 1);
    assert(add_alloc_calls == 1);
    assert(remove_alloc_calls == 0);
    assert(GlobalBufferPool().size() == 1);
    assert(committed_residency[kSet1Handle].contains(pooled_handle));
  }

  // 2. 50 pooled linear TextureAllocation cycles cross-reusing the exact same pooled buffer
  //    on the same ResidencySetTracker: still 0 extra addAllocations and 0 removeAllocations.
  WMTTextureInfo tex_info{};
  tex_info.type = WMTTextureType2D;
  tex_info.width = 64;
  tex_info.height = 16;
  tex_info.depth = 1;
  tex_info.array_length = 1;
  tex_info.mipmap_level_count = 1;
  tex_info.sample_count = 1;
  tex_info.pixel_format = WMTPixelFormatRGBA8Unorm;
  tex_info.usage = WMTTextureUsageShaderRead;
  Rc<Texture> linear_tex = new Texture(4096, 256, tex_info, dev);
  Flags<TextureAllocationFlag> shared_tex_flags;
  shared_tex_flags.set(TextureAllocationFlag::ShaderReadonly);
  shared_tex_flags.set(TextureAllocationFlag::CpuWriteCombined);
  {
    for (int i = 0; i < 50; ++i) {
      auto alloc = linear_tex->allocate(shared_tex_flags);
      assert(alloc->residencyObject().handle == pooled_handle);
      alloc->useResidencySet(set1.ptr(), alloc->residencyObject());
      set1->commit();
    }
    assert(new_buffer_calls == 1);
    assert(add_alloc_calls == 1);
    assert(remove_alloc_calls == 0);
    assert(GlobalBufferPool().size() == 1);
  }

  // 3. Reusing the pooled buffer on a different CommandQueue/ResidencySetTracker (set2 != set1):
  //    removes from set1, adds to set2, and persists set2 membership across subsequent reuses.
  {
    auto alloc = buf->allocate(shared_buf_flags);
    assert(alloc->buffer().handle == pooled_handle);
    alloc->useResidencySet(set2.ptr(), alloc->buffer());
    set2->commit();
    assert(remove_alloc_calls == 1);
    assert(add_alloc_calls == 2);
    assert(!staged_residency[kSet1Handle].contains(pooled_handle));
    assert(committed_residency[kSet2Handle].contains(pooled_handle));
  }
  assert(remove_alloc_calls == 1);
  {
    for (int i = 0; i < 10; ++i) {
      auto alloc = buf->allocate(shared_buf_flags);
      assert(alloc->buffer().handle == pooled_handle);
      alloc->useResidencySet(set2.ptr(), alloc->buffer());
      set2->commit();
    }
    assert(remove_alloc_calls == 1);
    assert(add_alloc_calls == 2);
  }

  // 4. Pool eviction must remove evicted allocations from their ResidencySetTracker outside
  //    BufferPool::mutex_ and strictly BEFORE destroying the underlying MTLBuffer.
  trace_events.clear();
  verify_pool_unlocked_on_remove = true;
  using PoolType = BufferPool<WMT::Reference<WMT::Buffer>, dxmt::mutex>;
  std::vector<obj_handle_t> distinct_handles;
  const size_t total_distinct = PoolType::kMaxEntries + 6;
  for (size_t i = 0; i < total_distinct; ++i) {
    Rc<Buffer> b = new Buffer(4096 + (i + 1) * 256, dev);
    auto alloc = b->allocate(shared_buf_flags);
    obj_handle_t h = alloc->buffer().handle;
    distinct_handles.push_back(h);
    alloc->useResidencySet(set1.ptr(), alloc->buffer());
    set1->commit();
  }
  verify_pool_unlocked_on_remove = false;
  assert(GlobalBufferPool().size() == PoolType::kMaxEntries);

  unsigned evicted_count = 0;
  for (obj_handle_t h : distinct_handles) {
    size_t destroy_idx = find_trace_index(TraceEventKind::DestroyBuffer, h);
    if (destroy_idx != ~size_t(0)) {
      ++evicted_count;
      size_t remove_idx = find_trace_index(TraceEventKind::RemoveResidency, h);
      assert(remove_idx != ~size_t(0));
      assert(remove_idx < destroy_idx);
      assert(!staged_residency[kSet1Handle].contains(h));
    }
  }
  assert(evicted_count >= 6);

  // 5. Non-poolable allocations (Private, Managed, CpuPlaced, oversized, and non-linear Texture)
  //    must also unlink residency before their Metal objects / backing memory are freed.
  trace_events.clear();
  {
    Flags<BufferAllocationFlag> priv_flags;
    priv_flags.set(BufferAllocationFlag::CpuInvisible);
    auto priv_alloc = buf->allocate(priv_flags);
    obj_handle_t priv_h = priv_alloc->buffer().handle;
    priv_alloc->useResidencySet(set1.ptr(), priv_alloc->buffer());
    set1->commit();
    priv_alloc = nullptr;
    size_t r_idx = find_trace_index(TraceEventKind::RemoveResidency, priv_h);
    size_t d_idx = find_trace_index(TraceEventKind::DestroyBuffer, priv_h);
    assert(r_idx != ~size_t(0) && d_idx != ~size_t(0) && r_idx < d_idx);

    Flags<BufferAllocationFlag> placed_flags;
    placed_flags.set(BufferAllocationFlag::CpuPlaced);
    auto placed_alloc = buf->allocate(placed_flags);
    obj_handle_t placed_h = placed_alloc->buffer().handle;
    placed_alloc->useResidencySet(set1.ptr(), placed_alloc->buffer());
    set1->commit();
    assert(!live_placed_allocs.empty());
    placed_alloc = nullptr;
    assert(live_placed_allocs.empty());
    r_idx = find_trace_index(TraceEventKind::RemoveResidency, placed_h);
    d_idx = find_trace_index(TraceEventKind::DestroyBuffer, placed_h);
    assert(r_idx != ~size_t(0) && d_idx != ~size_t(0) && r_idx < d_idx);

    Rc<Buffer> big_buf = new Buffer(PoolType::kMaxEntryBytes + 4096, dev);
    auto big_alloc = big_buf->allocate(shared_buf_flags);
    obj_handle_t big_h = big_alloc->buffer().handle;
    big_alloc->useResidencySet(set1.ptr(), big_alloc->buffer());
    set1->commit();
    big_alloc = nullptr;
    r_idx = find_trace_index(TraceEventKind::RemoveResidency, big_h);
    d_idx = find_trace_index(TraceEventKind::DestroyBuffer, big_h);
    assert(r_idx != ~size_t(0) && d_idx != ~size_t(0) && r_idx < d_idx);

    Rc<Texture> gpu_tex = new Texture(tex_info, dev);
    Flags<TextureAllocationFlag> gpu_tex_flags;
    gpu_tex_flags.set(TextureAllocationFlag::GpuPrivate);
    auto tex_alloc = gpu_tex->allocate(gpu_tex_flags);
    obj_handle_t tex_h = tex_alloc->residencyObject().handle;
    tex_alloc->useResidencySet(set1.ptr(), tex_alloc->residencyObject());
    set1->commit();
    tex_alloc = nullptr;
    r_idx = find_trace_index(TraceEventKind::RemoveResidency, tex_h);
    d_idx = find_trace_index(TraceEventKind::DestroyTexture, tex_h);
    assert(r_idx != ~size_t(0) && d_idx != ~size_t(0) && r_idx < d_idx);
  }

  // 6. Local BufferPool destruction and legacy 6-arg acquire cleanly remove residency while
  //    the Metal buffer is still alive.
  trace_events.clear();
  {
    BufferPool<WMT::Reference<WMT::Buffer>, dxmt::mutex> local_pool(true, 4, 65536, 16384);
    WMTBufferInfo info1{};
    info1.length = 1024;
    info1.options = WMTResourceStorageModeShared;
    auto b1 = dev.newBuffer(info1);
    obj_handle_t h1 = b1.handle;
    set1->add(b1);
    set1->commit();
    local_pool.release(dev.handle, 1024, info1.options, std::move(b1), info1.gpu_address, info1.memory.get(), Rc(set1), WMT::Allocation(h1));
    assert(find_trace_index(TraceEventKind::RemoveResidency, h1) == ~size_t(0));

    // Legacy 6-arg acquire strips residency so caller doesn't leak set1 membership.
    WMT::Reference<WMT::Buffer> got;
    uint64_t gpu_addr = 0;
    void *mapped = nullptr;
    assert(local_pool.acquire(dev.handle, 1024, info1.options, got, gpu_addr, mapped));
    assert(find_trace_index(TraceEventKind::RemoveResidency, h1) != ~size_t(0));
    assert(!staged_residency[kSet1Handle].contains(h1));

    // Re-add and verify ~BufferPool() removes remaining entries before destroying buffer.
    WMTBufferInfo info2{};
    info2.length = 2048;
    info2.options = WMTResourceStorageModeShared;
    auto b2 = dev.newBuffer(info2);
    obj_handle_t h2 = b2.handle;
    set1->add(b2);
    set1->commit();
    local_pool.release(dev.handle, 2048, info2.options, std::move(b2), info2.gpu_address, info2.memory.get(), Rc(set1), WMT::Allocation(h2));
    assert(find_trace_index(TraceEventKind::RemoveResidency, h2) == ~size_t(0));
  }
  // b2 from local_pool should have had RemoveResidency strictly before DestroyBuffer.
  {
    size_t last_r = ~size_t(0), last_d = ~size_t(0);
    for (size_t i = 0; i < trace_events.size(); ++i) {
      if (trace_events[i].kind == TraceEventKind::RemoveResidency)
        last_r = i;
      if (trace_events[i].kind == TraceEventKind::DestroyBuffer)
        last_d = i;
    }
    assert(last_r != ~size_t(0) && last_d != ~size_t(0) && last_r < last_d);
  }

  return 0;
}
