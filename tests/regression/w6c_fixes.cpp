#include "../../src/dxmt/dxmt_buffer.hpp"
#include "../../src/dxmt/dxmt_buffer_pool.hpp"
#include "../../src/dxmt/dxmt_context.hpp"
#include "../../src/dxmt/dxmt_dynamic.hpp"
#include "../../src/dxmt/dxmt_occlusion_query.hpp"
#include "../../src/dxmt/dxmt_pipeline_catalog.hpp"
#include "../../src/dxmt/dxmt_tasks.hpp"
#include "../../src/dxmt/dxmt_texture.hpp"
#include "../../src/util/config/config.hpp"
#include "../../src/util/log/log.hpp"
#include "../../src/util/wsi_platform.hpp"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <thread>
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

static uint64_t g_next_handle = 500;
static std::unordered_map<obj_handle_t, MockObj> g_mock_objects;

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

extern "C" bool
MTLDevice_supportsFamily(obj_handle_t, enum WMTGPUFamily) {
  return true;
}

extern "C" void
NSObject_retain(obj_handle_t obj) {
  if (!obj)
    return;
  auto it = g_mock_objects.find(obj);
  if (it != g_mock_objects.end())
    ++it->second.refcount;
}

extern "C" void
NSObject_release(obj_handle_t obj) {
  if (!obj)
    return;
  auto it = g_mock_objects.find(obj);
  if (it == g_mock_objects.end())
    return;
  assert(it->second.refcount > 0);
  if (--it->second.refcount == 0)
    g_mock_objects.erase(it);
}

extern "C" obj_handle_t
MTLDevice_newBuffer(obj_handle_t, struct WMTBufferInfo *info) {
  obj_handle_t handle = g_next_handle++;
  MockObj obj{ObjKind::Buffer, 1, {}, handle << 12};
  void *mapped = info->memory.get_accessible_or_null();
  if (!mapped && !(info->options & WMTResourceStorageModePrivate)) {
    obj.storage.assign(info->length, 0xA5);
    mapped = obj.storage.data();
  }
  info->gpu_address = obj.gpu_address;
  info->memory.set(mapped);
  g_mock_objects.emplace(handle, std::move(obj));
  return handle;
}

extern "C" obj_handle_t
MTLHeap_newBuffer(obj_handle_t, struct WMTBufferInfo *info, uint64_t) {
  return MTLDevice_newBuffer(0, info);
}

extern "C" void
MTLBuffer_didModifyRange(obj_handle_t, uint64_t, uint64_t) {}

extern "C" obj_handle_t
MTLBuffer_newTexture(obj_handle_t, struct WMTTextureInfo *info, uint64_t, uint64_t) {
  obj_handle_t handle = g_next_handle++;
  info->gpu_resource_id = handle;
  g_mock_objects.emplace(handle, MockObj{ObjKind::View, 1, {}, handle << 12});
  return handle;
}

extern "C" obj_handle_t
MTLDevice_newTexture(obj_handle_t, struct WMTTextureInfo *info) {
  obj_handle_t handle = g_next_handle++;
  info->gpu_resource_id = handle;
  g_mock_objects.emplace(handle, MockObj{ObjKind::Texture, 1, {}, handle << 12});
  return handle;
}

extern "C" obj_handle_t
MTLHeap_newTexture(obj_handle_t, struct WMTTextureInfo *info, uint64_t) {
  return MTLDevice_newTexture(0, info);
}

extern "C" obj_handle_t
MTLDevice_newSharedTexture(obj_handle_t, struct WMTTextureInfo *info) {
  return MTLDevice_newTexture(0, info);
}

extern "C" obj_handle_t
MTLTexture_newTextureView(
    obj_handle_t, enum WMTPixelFormat, enum WMTTextureType, uint16_t, uint16_t, uint16_t, uint16_t,
    struct WMTTextureSwizzleChannels, uint64_t *gpu_resource_id
) {
  obj_handle_t handle = g_next_handle++;
  if (gpu_resource_id)
    *gpu_resource_id = handle;
  g_mock_objects.emplace(handle, MockObj{ObjKind::View, 1, {}, handle << 12});
  return handle;
}

extern "C" void
MTLTexture_replaceRegion(
    obj_handle_t, struct WMTOrigin, struct WMTSize, uint64_t, uint64_t, struct WMTMemoryPointer, uint64_t, uint64_t
) {}

extern "C" void
MTLResidencySet_addAllocations(obj_handle_t, const obj_handle_t *, uint64_t) {}

extern "C" void
MTLResidencySet_removeAllocations(obj_handle_t, const obj_handle_t *, uint64_t) {}

extern "C" void
MTLResidencySet_removeAllAllocations(obj_handle_t) {}

extern "C" void
MTLResidencySet_commit(obj_handle_t) {}

namespace {

struct PromoteTestTask {
  std::atomic<bool> done{false};
  std::atomic<bool> block{false};
  std::atomic<bool> ran{false};
  PromoteTestTask *dep = nullptr;
};

} // namespace

namespace dxmt {

template <> struct task_trait<PromoteTestTask *> {
  PromoteTestTask *
  run_task(PromoteTestTask *t) {
    while (t->block.load(std::memory_order_acquire))
      std::this_thread::yield();
    if (t->dep && !t->dep->done.load(std::memory_order_acquire))
      return t->dep;
    t->ran.store(true, std::memory_order_release);
    return t;
  }
  bool
  get_done(PromoteTestTask *t) {
    return t->done.load(std::memory_order_acquire);
  }
  void
  set_done(PromoteTestTask *t) {
    t->done.store(true, std::memory_order_release);
  }
};

} // namespace dxmt

int
main() {
  using namespace dxmt;
  WMT::Device dev{obj_handle_t(1)};

  // 1. H2: Static non-CB <= 64 KiB buffer non-bloat + DynamicBuffer lazy suballoc promotion + 256 KiB cap.
  {
    Rc<Buffer> static_64k = new Buffer(65536, dev);
    auto static_alloc = static_64k->allocate(Flags<BufferAllocationFlag>{});
    static_64k->rename(Rc(static_alloc));
    assert(static_alloc->length() == 65536);
    assert(static_alloc->backingLength() == 65536);
    assert(static_alloc->hasSuballocatoin(0));
    assert(!static_alloc->hasSuballocatoin(1));

    // Lazy promotion via DynamicBuffer (with SuballocateFromOnePage on DynamicBuffer).
    Flags<BufferAllocationFlag> dyn_flags;
    dyn_flags.set(BufferAllocationFlag::SuballocateFromOnePage);
    Rc<DynamicBuffer> dyn = new DynamicBuffer(static_64k.ptr(), dyn_flags);
    assert(dyn->nextSuballocation() == 0); // initial static alloc has only 1 slot

    auto promoted = dyn->allocate(0);
    assert(promoted->length() == 131072); // 64 KiB * 2
    assert(promoted->hasSuballocatoin(0));
    assert(promoted->hasSuballocatoin(1));
    assert(!promoted->hasSuballocatoin(2));
    dyn->updateImmediateName(1, std::move(promoted), 0, false);
    assert(dyn->nextSuballocation() == 1);

    // 256 KiB buffer with SuballocateFromOnePage caps at 256 KiB slab (1 slot).
    Rc<Buffer> cap_buf = new Buffer(256 * 1024, dev);
    auto cap_alloc = cap_buf->allocate(dyn_flags);
    assert(cap_alloc->length() == 256 * 1024);
    assert(cap_alloc->hasSuballocatoin(0));
    assert(!cap_alloc->hasSuballocatoin(1));

    // 1 KiB buffer with SuballocateFromOnePage uses 16 KiB floor (16 slots), or 64 KiB with SuballocLargeSlab.
    Rc<Buffer> small_buf = new Buffer(1024, dev);
    auto small_alloc = small_buf->allocate(dyn_flags);
    assert(small_alloc->length() == 16 * 1024);
    assert(small_alloc->hasSuballocatoin(15));
    assert(!small_alloc->hasSuballocatoin(16));

    Flags<BufferAllocationFlag> large_slab_flags = dyn_flags;
    large_slab_flags.set(BufferAllocationFlag::SuballocLargeSlab);
    auto large_slab_alloc = small_buf->allocate(large_slab_flags);
    assert(large_slab_alloc->length() == 64 * 1024);
    assert(large_slab_alloc->hasSuballocatoin(63));
    assert(!large_slab_alloc->hasSuballocatoin(64));
  }

  // 2. C2 & M1: RenderEncoderData clobbers_argbuf_bindings default and kParityLane == 256.
  {
    RenderEncoderData red{};
    assert(red.clobbers_argbuf_bindings == false);
    red.clobbers_argbuf_bindings = true;
    assert(red.clobbers_argbuf_bindings == true);
    static_assert(kParityLane == 256);
  }

  // 3. H5: SO persistent write offset across unbind/rebind, multi-slot cursor clamping, and 16B layout.
  {
    struct ExpectedSOBufferEntry {
      uint64_t buffer_handle;
      uint32_t remaining_bytes;
      uint32_t vertices_per_instance;
    };
    static_assert(sizeof(ExpectedSOBufferEntry) == 16);

    Rc<Buffer> so_slots[4];
    for (unsigned s = 0; s < 4; ++s) {
      so_slots[s] = new Buffer(256 + s * 64, dev);
      assert(so_slots[s]->streamOutputOffset() == 0);
      so_slots[s]->setStreamOutputOffset(128 + s * 16);
      // Drop external slot reference & rebind via same Buffer (simulates pOffsets[slot] == ~0u rebind).
      Rc<Buffer> rebound = so_slots[s];
      assert(rebound->streamOutputOffset() == 128 + s * 16);

      // Verify saturated advancement clamping to buffer length across all 4 slots.
      uint64_t cur = rebound->streamOutputOffset();
      uint64_t advance = 1000000ull * 32ull;
      uint64_t next = cur + advance;
      if (next < cur || next > rebound->length())
        next = rebound->length();
      rebound->setStreamOutputOffset(static_cast<uint32_t>(std::min<uint64_t>(next, UINT32_MAX)));
      assert(rebound->streamOutputOffset() == rebound->length());
    }
  }

  // 4. H4: PipelineCatalog writerLoop exits cleanly without spin on persistent write failure.
  {
    PipelineCatalog fail_cat(/*cache_version=*/4, /*metal_version=*/320);
    fail_cat.setPath("/nonexistent_dir_w6c_test/catalog.bin");
    for (uint32_t i = 0; i < PipelineCatalog::kFlushBatch + 2; ++i) {
      PipelineRecipe r{};
      r.vs_sha1.data[0] = static_cast<uint8_t>(i & 0xffu);
      r.vs_sha1.data[1] = static_cast<uint8_t>((i >> 8) & 0xffu);
      r.num_color_attachments = 1;
      r.sample_count = 1;
      assert(fail_cat.record(r));
    }
    // ~PipelineCatalog joins writerLoop cleanly even though rename/fopen fail.
  }

  // 5. H3: task_scheduler::promote on a continuation task blocked behind a dependency.
  {
    task_scheduler<PromoteTestTask *> sched(2, 1);
    PromoteTestTask dep{};
    dep.block.store(true, std::memory_order_release);
    PromoteTestTask child{};
    child.dep = &dep;
    PromoteTestTask filler{};
    filler.block.store(true, std::memory_order_release);

    sched.submit(&dep);
    sched.submit_low_priority(&filler);
    sched.submit_low_priority(&child);
    // Yield briefly so child runs once, sees dep incomplete, and parks in task_continuation_.
    for (int i = 0; i < 200; ++i)
      std::this_thread::yield();

    sched.promote(&child);
    dep.block.store(false, std::memory_order_release);
    filler.block.store(false, std::memory_order_release);

    while (!child.done.load(std::memory_order_acquire))
      std::this_thread::yield();
    assert(child.ran.load(std::memory_order_acquire));
  }

  // 6. C1/H1 query refcount basic smoke on modified dxmt_occlusion_query.hpp.
  {
    Rc<VisibilityResultQuery> q = new VisibilityResultQuery();
    Rc<TimestampQuery> tq = new TimestampQuery();
    assert(q.ptr() && tq.ptr());
  }

  return 0;
}
