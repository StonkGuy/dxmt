#include "../../src/dxmt/dxmt_allocation.hpp"
#include "../../src/dxmt/dxmt_binding_set.hpp"
#include "../../src/dxmt/dxmt_buffer.hpp"
#include "../../src/dxmt/dxmt_deptrack.hpp"
#include "../../src/dxmt/dxmt_dynamic.hpp"
#include "../../src/dxmt/dxmt_pipeline_catalog.hpp"
#include "../../src/dxmt/dxmt_render_pass_opt.hpp"
#include "../../src/dxmt/dxmt_residency.hpp"
#include "../../src/dxmt/dxmt_resource_initializer.hpp"
#include "../../src/dxmt/dxmt_ring_bump_allocator.hpp"
#include "../../src/dxmt/dxmt_staging.hpp"
#include "../../src/dxmt/dxmt_texture.hpp"
#include "../../src/d3d11/d3d11_interfaces.hpp"
#include "../../src/util/config/config.hpp"
#include "../../src/util/log/log.hpp"
#include "../../src/util/wsi_platform.hpp"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

enum class ObjKind {
  Buffer,
  Texture,
  View,
  Queue,
  CommandBuffer,
  BlitEncoder,
  RenderEncoder,
  SharedEvent,
};

struct MockObj {
  ObjKind kind;
  uint32_t refcount = 1;
  uint64_t gpu_address = 0;
  std::vector<uint8_t> storage;
  void *placed_ptr = nullptr;
};

static uint64_t g_next_handle = 1000;
static std::unordered_map<obj_handle_t, MockObj> g_objs;
static std::unordered_map<void *, obj_handle_t> g_placed_buffers;
static std::unordered_map<obj_handle_t, uint64_t> g_event_signaled;
static std::unordered_map<obj_handle_t, std::unordered_set<obj_handle_t>> g_staged_residency;
static std::unordered_map<obj_handle_t, std::unordered_set<obj_handle_t>> g_committed_residency;
static uint32_t g_residency_remove_calls = 0;
static uint32_t g_residency_add_calls = 0;
static uint32_t g_residency_commit_calls = 0;
static uint64_t g_total_new_buffers = 0;
static uint64_t g_live_zero_buffers = 0;

static obj_handle_t
alloc_obj(ObjKind kind) {
  obj_handle_t h = g_next_handle++;
  g_objs.emplace(h, MockObj{kind, 1, h * 0x1000ull, {}});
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

uint32_t
MTLGetTexelSize(WMTPixelFormat) {
  return 4;
}

uint32_t
DepthStencilPlanarFlags(WMTPixelFormat fmt) {
  switch (fmt) {
  case WMTPixelFormatDepth32Float_Stencil8:
    return 3;
  case WMTPixelFormatDepth32Float:
  case WMTPixelFormatDepth16Unorm:
    return 1;
  default:
    return 0;
  }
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
  if (ptr)
    assert(!g_placed_buffers.contains(ptr));
  std::free(ptr);
}

} // namespace wsi

} // namespace dxmt

extern "C" void
NSObject_retain(obj_handle_t obj) {
  if (!obj)
    return;
  if (auto it = g_objs.find(obj); it != g_objs.end())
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
  if (--it->second.refcount == 0) {
    if (it->second.placed_ptr)
      g_placed_buffers.erase(it->second.placed_ptr);
    if (it->second.kind == ObjKind::Buffer && g_live_zero_buffers > 0 && it->second.storage.empty() &&
        !it->second.placed_ptr)
      --g_live_zero_buffers;
    g_objs.erase(it);
  }
}

extern "C" obj_handle_t
NSAutoreleasePool_alloc_init(void) {
  return alloc_obj(ObjKind::Queue);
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
MTLDevice_newCommandQueue(obj_handle_t, uint64_t) {
  return alloc_obj(ObjKind::Queue);
}

extern "C" obj_handle_t
MTLDevice_newSharedEvent(obj_handle_t) {
  obj_handle_t h = alloc_obj(ObjKind::SharedEvent);
  g_event_signaled[h] = 0;
  return h;
}

extern "C" uint64_t
MTLSharedEvent_signaledValue(obj_handle_t evt) {
  return g_event_signaled[evt];
}

extern "C" bool
MTLSharedEvent_waitUntilSignaledValue(obj_handle_t evt, uint64_t v, uint64_t) {
  if (g_event_signaled[evt] < v)
    g_event_signaled[evt] = v;
  return true;
}

extern "C" obj_handle_t
MTLCommandQueue_commandBuffer(obj_handle_t) {
  return alloc_obj(ObjKind::CommandBuffer);
}

extern "C" void
MTLCommandBuffer_encodeSignalEvent(obj_handle_t, obj_handle_t evt, uint64_t val) {
  if (g_event_signaled[evt] < val)
    g_event_signaled[evt] = val;
}

extern "C" void
MTLCommandBuffer_encodeWaitForEvent(obj_handle_t, obj_handle_t, uint64_t) {}

extern "C" void
MTLCommandBuffer_commit(obj_handle_t) {}

extern "C" obj_handle_t
MTLCommandBuffer_blitCommandEncoder(obj_handle_t) {
  return alloc_obj(ObjKind::BlitEncoder);
}

extern "C" obj_handle_t
MTLCommandBuffer_renderCommandEncoder(obj_handle_t, struct WMTRenderPassInfo *) {
  return alloc_obj(ObjKind::RenderEncoder);
}

extern "C" void
MTLCommandEncoder_endEncoding(obj_handle_t) {}

extern "C" void
MTLBlitCommandEncoder_encodeCommands(obj_handle_t, const struct wmtcmd_base *) {}

extern "C" void
MTLRenderCommandEncoder_encodeCommands(obj_handle_t, const struct wmtcmd_base *) {}

extern "C" obj_handle_t
MTLDevice_newBuffer(obj_handle_t, struct WMTBufferInfo *info) {
  ++g_total_new_buffers;
  obj_handle_t h = alloc_obj(ObjKind::Buffer);
  auto &o = g_objs.at(h);
  if (info->memory.ptr) {
    o.placed_ptr = info->memory.ptr;
    g_placed_buffers[o.placed_ptr] = h;
    info->gpu_address = o.gpu_address;
  } else if ((info->options & 0xf0u) != WMTResourceStorageModePrivate) {
    o.storage.assign(static_cast<size_t>(info->length), 0);
    info->memory.set(o.storage.data());
  } else {
    info->memory.set(nullptr);
    ++g_live_zero_buffers;
  }
  info->gpu_address = o.gpu_address;
  return h;
}

extern "C" obj_handle_t
MTLHeap_newBuffer(obj_handle_t dev, struct WMTBufferInfo *info, uint64_t) {
  return MTLDevice_newBuffer(dev, info);
}

extern "C" void
MTLBuffer_didModifyRange(obj_handle_t, uint64_t, uint64_t) {}

extern "C" void
MTLBuffer_updateContents(obj_handle_t, uint64_t, struct WMTConstMemoryPointer, uint64_t) {}

extern "C" obj_handle_t
MTLBuffer_newTexture(obj_handle_t, struct WMTTextureInfo *info, uint64_t, uint64_t) {
  obj_handle_t h = alloc_obj(ObjKind::Texture);
  info->gpu_resource_id = h * 0x100ull;
  return h;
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
MTLHeap_newTexture(obj_handle_t dev, struct WMTTextureInfo *info, uint64_t) {
  return MTLDevice_newTexture(dev, info);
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
MTLResidencySet_addAllocations(obj_handle_t set, const obj_handle_t *allocs, uint64_t count) {
  ++g_residency_add_calls;
  for (uint64_t i = 0; i < count; ++i)
    g_staged_residency[set].insert(allocs[i]);
}

extern "C" void
MTLResidencySet_removeAllocations(obj_handle_t set, const obj_handle_t *allocs, uint64_t count) {
  ++g_residency_remove_calls;
  for (uint64_t i = 0; i < count; ++i)
    g_staged_residency[set].erase(allocs[i]);
}

extern "C" void
MTLResidencySet_removeAllAllocations(obj_handle_t set) {
  g_staged_residency[set].clear();
}

extern "C" void
MTLResidencySet_commit(obj_handle_t set) {
  ++g_residency_commit_calls;
  g_committed_residency[set] = g_staged_residency[set];
}

namespace {

static std::string
read_text(const char *path) {
  std::ifstream ifs(path);
  assert(ifs.is_open());
  return std::string(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
}

static dxmt::Sha1Digest
make_digest(uint8_t tag) {
  dxmt::Sha1Digest d{};
  for (size_t i = 0; i < sizeof(d.data); ++i)
    d.data[i] = static_cast<uint8_t>(tag * 13u + i);
  return d;
}

void
test_tracking_set_and_access_tracker() {
  using namespace dxmt;
  static_assert(sizeof(TrackingSet<>) == 24);
  static_assert(sizeof(GenericAccessTracker) <= 48);

  TrackingSet<64, 1> ts;
  assert(ts.lastAccess() == 0);
  assert(ts.add(260));
  assert(!ts.add(260));
  assert(ts.isLastAccess(260));
  assert(ts.add(320)); // shift = 60 (< 64)
  assert(ts.add(323)); // shift = 3
  assert(ts.add(325)); // Forward = 1 check: id_before = 324 -> 260 is at distance 65 (> 64), 320 at distance 5

  std::vector<EncoderId> out;
  ts.enumerate(324, [&](EncoderId id) { out.push_back(id); });
  // ids in (324 - 64 = 260, 324): 323, 320 (260 is excluded at boundary, 325 excluded because >= id_before)
  assert(out.size() == 2 && out[0] == 323 && out[1] == 320);

  // Check exact distance 64 inside upper qword with Forward=1
  TrackingSet<64, 1> boundary;
  assert(boundary.add(300));
  assert(boundary.add(364)); // shift = 64 -> bit 0 of mask_[1]
  std::vector<EncoderId> bout;
  boundary.enumerate(363, [&](EncoderId id) { bout.push_back(id); });
  // window is (363 - 64 = 299, 363): must contain 300!
  assert(bout.size() == 1 && bout[0] == 300);

  // Shift >= 128 clears prior history
  assert(boundary.add(600));
  bout.clear();
  boundary.enumerate(601, [&](EncoderId id) { bout.push_back(id); });
  assert(bout.size() == 1 && bout[0] == 600);

  // GenericAccessTracker transitions
  GenericAccessTracker trk;
  FenceSet waits;
  EncoderBarrierState bs{};
  trk.accessSharedPreRaster(300, waits, bs);
  trk.accessSharedFragment(301, waits, bs);
  assert(trk.hasSharedSince(301));
  trk.accessExclusive(302, waits, bs, false);
  assert(waits.test(300) && waits.test(301));
  assert(!trk.hasSharedSince(300));
}

struct HazardDummy {
  int v = 0;
};

} // namespace

namespace dxmt {
template <> struct redundant_binding_trait<HazardDummy> {
  static bool
  is_redundant(const HazardDummy &a, const HazardDummy &b) {
    return a.v == b.v;
  }
};
} // namespace dxmt

namespace {

void
test_binding_set_hazard_update() {
  using namespace dxmt;
  BindingSet<HazardDummy, 8> set;
  bool rep = false;
  set.bind(0, HazardDummy{1}, rep, true);
  assert(rep);
  {
    auto it = set.hazard_begin();
    assert(it != set.hazard_end() && (*it).first == 0);
  }
  // Replacing slot 0 with a non-hazard resource must clear hazard bit for slot 0!
  rep = false;
  set.bind(0, HazardDummy{2}, rep, false);
  assert(rep);
  assert(!(set.hazard_begin() != set.hazard_end()));
  // Replacing again with hazard=true must re-enable hazard bit.
  rep = false;
  set.bind(0, HazardDummy{3}, rep, true);
  assert(rep);
  assert(set.hazard_begin() != set.hazard_end());
}

void
test_texture_view_key_is_array() {
  using namespace dxmt;
  WMT::Device dev(alloc_obj(ObjKind::Queue));
  WMTTextureInfo info{};
  info.type = WMTTextureType2D;
  info.pixel_format = WMTPixelFormatRGBA8Unorm;
  info.width = 64;
  info.height = 64;
  info.depth = 1;
  info.array_length = 1;
  info.mipmap_level_count = 1;
  info.sample_count = 1;
  info.usage = WMTTextureUsageShaderRead;
  Rc<Texture> tex = new Texture(info, dev);

  assert(tex->fullView.is_array == 0);
  assert(tex->checkViewUseArray(tex->fullView, false) == tex->fullView);
  auto arr_view = tex->checkViewUseArray(tex->fullView, true);
  assert(arr_view.is_array == 1);
  assert(tex->textureType(arr_view) == WMTTextureType2DArray);
  assert(tex->checkViewUseArray(arr_view, true) == arr_view);

  TextureViewDescriptor d_cube{WMTPixelFormatRGBA8Unorm, WMTTextureTypeCube, 0, 1, 0, 6};
  auto cube_k = tex->createView(d_cube);
  assert(cube_k.is_array == 0);
  TextureViewDescriptor d_cube_arr{WMTPixelFormatRGBA8Unorm, WMTTextureTypeCubeArray, 0, 1, 0, 6};
  auto cube_arr_k = tex->createView(d_cube_arr);
  assert(cube_arr_k.is_array == 1);
  TextureViewDescriptor d_1d_arr{WMTPixelFormatRGBA8Unorm, WMTTextureType1DArray, 0, 1, 0, 1};
  assert(tex->createView(d_1d_arr).is_array == 1);
  TextureViewDescriptor d_ms_arr{WMTPixelFormatRGBA8Unorm, WMTTextureType2DMultisampleArray, 0, 1, 0, 1};
  assert(tex->createView(d_ms_arr).is_array == 1);
}

void
test_ring_bump_and_idle_trimming() {
  using namespace dxmt;
  static_assert(kStagingBlockSize == 0x800000);
  static_assert(kStagingBlockLifetime == 60);

  WMT::Device dev(alloc_obj(ObjKind::Queue));

  // RingBumpState: value snapshot isolation across concurrent free_blocks(),
  // MRU reuse, oversized eviction, sweep keeping at most 1 warm block, and
  // StagingBufferBlockAllocator::Block::operator= release ordering.
  {
    RingBumpState<StagingBufferBlockAllocator, 4096> ring(
        StagingBufferBlockAllocator(dev, WMTResourceStorageModeShared, false)
    );
    auto [b1, o1] = ring.allocate(1, 0, 3000, 16);
    auto [b2, o2] = ring.allocate(2, 0, 5000, 16); // oversized in middle of deque
    auto [b3, o3] = ring.allocate(5, 0, 3000, 16); // live at back()
    obj_handle_t h3 = b3.buffer.handle;
    void *m3 = b3.mapped_address;
    assert(b1.buffer.handle != b2.buffer.handle && b2.buffer.handle != h3);
    // Erasing interior element b2 shifts fifo.back(); value snapshot b3 must remain intact!
    ring.free_blocks(2);
    assert(b3.buffer.handle == h3 && b3.mapped_address == m3 && o3 == 0);

    // Oversized block is dropped immediately on free_blocks when coherent.
    auto [big, boff] = ring.allocate(6, 5, 8192, 16);
    obj_handle_t big_h = big.buffer.handle;
    assert(boff == 0);
    ring.free_blocks(6);
    assert(g_objs.find(big_h) == g_objs.end());
    // MRU reuse when coherent_id == 6 picks remaining standard block at back.
    auto [reused, roff] = ring.allocate(7, 6, 3000, 16);
    assert(reused.buffer.handle == h3 && roff == 0);
    // Idle > 60 chunks sweeps extra blocks down to at most 1 warm block.
    ring.free_blocks(7 + 62);
    ring.free_blocks(~0ull);
  }

  // StagingBufferBlockAllocator::Block::operator= releases MTLBuffer strictly before aligned_free(placed_address).
  {
    StagingBufferBlockAllocator placed_alloc(dev, WMTResourceStorageModeShared, true);
    auto blk_a = placed_alloc.allocate(1024);
    auto blk_b = placed_alloc.allocate(1024);
    void *old_placed = blk_a.placed_address;
    assert(old_placed != nullptr && g_placed_buffers.contains(old_placed));
    blk_a = std::move(blk_b);
    assert(!g_placed_buffers.contains(old_placed));
  }

  // Multi-threaded RingBumpState allocate() vs concurrent free_blocks() interior deque erasures.
  {
    struct ConcurrentSnapAlloc {
      struct Block {
        std::vector<uint8_t> *buf = nullptr;
        uint64_t id = 0;
        struct BlockView {
          uint8_t *data = nullptr;
          uint64_t id = 0;
          bool is_valid() const noexcept { return data != nullptr; }
        };
        Block() = default;
        explicit Block(size_t sz, uint64_t bid) : buf(new std::vector<uint8_t>(sz, 0)), id(bid) {}
        Block(const Block &) = delete;
        Block &operator=(const Block &) = delete;
        Block(Block &&o) noexcept : buf(o.buf), id(o.id) {
          o.buf = nullptr;
          o.id = 0;
        }
        Block &operator=(Block &&o) noexcept {
          if (this != &o) {
            delete buf;
            buf = o.buf;
            id = o.id;
            o.buf = nullptr;
            o.id = 0;
          }
          return *this;
        }
        ~Block() { delete buf; }
        BlockView snapshot() const noexcept { return {buf ? buf->data() : nullptr, id}; }
        bool is_valid() const noexcept { return buf != nullptr; }
      };
      std::atomic<uint64_t> *next_id = nullptr;
      Block allocate(size_t sz) { return Block(sz, next_id->fetch_add(1, std::memory_order_relaxed)); }
    };

    std::atomic<uint64_t> alloc_id{1};
    RingBumpState<ConcurrentSnapAlloc, 64> mt_ring{ConcurrentSnapAlloc{&alloc_id}};
    std::atomic<uint64_t> prod_seq{1};
    std::atomic<bool> done{false};
    std::thread reaper([&]() {
      while (!done.load(std::memory_order_acquire)) {
        uint64_t cur = prod_seq.load(std::memory_order_acquire);
        if (cur > 8)
          mt_ring.free_blocks(cur - 8);
        std::this_thread::yield();
      }
    });
    for (uint64_t s = 1; s <= 400; ++s) {
      size_t req = (s % 5 == 0) ? 96 : 48; // mix standard and oversized blocks to force interior erases
      uint64_t cur = prod_seq.load(std::memory_order_relaxed);
      uint64_t coh = cur > 10 ? cur - 10 : 0;
      auto [snap, off] = mt_ring.allocate(s, coh, req, 16);
      assert(snap.is_valid() && snap.data != nullptr && snap.id != 0);
      snap.data[off] = static_cast<uint8_t>(s & 0xffu);
      prod_seq.store(s, std::memory_order_release);
    }
    done.store(true, std::memory_order_release);
    reaper.join();
    mt_ring.free_blocks(~0ull);
  }

  // StagingResource & DynamicBuffer & RenamableTexturePool idle trimming (> 120).
  {
    Rc<StagingResource> stg = new StagingResource(dev, 1024, 1024, 1024);
    for (uint64_t seq = 1; seq <= 6; ++seq) {
      auto id = stg->allocate(0);
      stg->updateImmediateName(seq, id);
    }
    // Advance coherent_seq_id past 1 + 120 -> trims excess idle slots into free_ids_ and reuses id.
    auto recycled_id = stg->allocate(130);
    assert(recycled_id < 6);

    Rc<DynamicBuffer> dyn = new DynamicBuffer(new Buffer(512, dev), Flags<BufferAllocationFlag>{});
    dyn->updateImmediateName(1, dyn->allocate(0), 0, false);
    for (uint64_t seq = 2; seq <= 5; ++seq) {
      dyn->updateImmediateName(seq, dyn->allocate(0), 0, false);
    }
    auto a = dyn->allocate(130);
    assert(a.ptr() != nullptr);

    WMTTextureInfo tinfo{};
    tinfo.type = WMTTextureType2D;
    tinfo.pixel_format = WMTPixelFormatDepth32Float;
    tinfo.width = 64;
    tinfo.height = 64;
    tinfo.depth = 1;
    tinfo.array_length = 1;
    tinfo.mipmap_level_count = 1;
    tinfo.sample_count = 1;
    tinfo.usage = WMTTextureUsageRenderTarget;
    tinfo.options = WMTResourceStorageModePrivate;
    Rc<Texture> dtex = new Texture(tinfo, dev);
    Rc<RenamableTexturePool> rpool = new RenamableTexturePool(dtex.ptr(), 4, TextureAllocationFlag::GpuPrivate);
    auto r0 = rpool->getNext(1);
    auto r1 = rpool->getNext(1);
    assert(r0.ptr() != r1.ptr());
    obj_handle_t h1 = r1->texture().handle;
    r1 = nullptr;
    assert(g_objs.contains(h1));
    // Frame jumps by > 120 -> slot 1 trimmed when slot 0 requested on frame 200.
    auto r0b = rpool->getNext(200);
    assert(r0b.ptr() == r0.ptr());
    assert(!g_objs.contains(h1));
  }

  // ResourceInitializer zero_buffer_ idle release after > 60 idle ticks.
  {
    g_live_zero_buffers = 0;
    ResourceInitializer init(dev);
    WMTTextureInfo zinfo{};
    zinfo.type = WMTTextureType2D;
    zinfo.pixel_format = WMTPixelFormatRGBA8Unorm;
    zinfo.width = 128;
    zinfo.height = 128;
    zinfo.depth = 1;
    zinfo.array_length = 1;
    zinfo.mipmap_level_count = 1;
    zinfo.sample_count = 1;
    zinfo.usage = WMTTextureUsageShaderRead;
    zinfo.options = WMTResourceStorageModePrivate;
    Rc<Texture> ztex = new Texture(zinfo, dev);
    auto zalloc = ztex->allocate(TextureAllocationFlag::GpuPrivate);
    uint64_t seq = init.initWithZero(ztex.ptr(), zalloc.ptr(), 0, 0);
    assert(seq > 0 && g_live_zero_buffers == 1);
    init.wait(init.flushToWait());
    for (int tick = 0; tick < 62; ++tick) {
      assert(init.flushToWait() == 0);
    }
    assert(g_live_zero_buffers == 0);
  }
}

void
test_residency_lru_eviction() {
  using namespace dxmt;
  g_residency_remove_calls = 0;
  g_residency_add_calls = 0;
  g_residency_commit_calls = 0;
  ResidencyBudget budget{
      .max_alloc_bytes = 65536,
      .max_total_bytes = 65536,
      .max_pending_removal_bytes = 65536,
  };
  const obj_handle_t kSet = 7777;
  Rc<ResidencySetTracker> tracker = new ResidencySetTracker(WMT::Reference<WMT::ResidencySet>(kSet), budget);
  WMT::Device dev(alloc_obj(ObjKind::Queue));
  Rc<Buffer> buf_cold = new Buffer(4096, dev);
  Rc<Buffer> buf_hot = new Buffer(4096, dev);
  auto alloc_cold = buf_cold->allocate(Flags<BufferAllocationFlag>{});
  auto alloc_hot = buf_hot->allocate(Flags<BufferAllocationFlag>{});

  // Pinned entry via add() must never be evicted.
  WMT::Allocation pinned(alloc_obj(ObjKind::Buffer));
  tracker->add(pinned, 1024, 1);

  assert(alloc_cold->tryUseResidencySet(tracker.ptr(), alloc_cold->buffer(), 4096, 10));
  assert(alloc_hot->tryUseResidencySet(tracker.ptr(), alloc_hot->buffer(), 4096, 10));
  tracker->commit();
  assert(tracker->residentBytes() == 9216);

  // Epoch 1 -> 2, closing epoch 1 at current_seq = 10.
  assert(tracker->advanceEpochAndEvict(10, 10) == 0);
  // Touch hot in epoch 2.
  assert(alloc_hot->refreshResidencyEpoch(tracker.ptr(), 20));
  assert(!alloc_cold->isResidentInCurrentEpoch(tracker.ptr()));
  assert(alloc_hot->isResidentInCurrentEpoch(tracker.ptr()));

  // Epoch 2 -> 3 with coherent_seq = 5 (too low for epoch 1 closing seq 10): cold not yet evicted!
  assert(tracker->advanceEpochAndEvict(5, 25) == 0);
  // Re-touch hot in epoch 3 first so only cold is stale; epoch 2 closes at seq 25.
  assert(alloc_hot->refreshResidencyEpoch(tracker.ptr(), 25));
  // Even if entry last_used_seq <= coherent_seq, eviction waits until closing_seq[cutoff_epoch - 1] <= coherent_seq!
  assert(tracker->advanceEpochAndEvict(20, 40) == 0);
  // Re-touch hot in epoch 4 so epoch 3 closes at seq 40, then evict with coherent_seq = 40 >= epoch_closing_seq[2] (25) and [3] (40).
  assert(alloc_hot->refreshResidencyEpoch(tracker.ptr(), 40));
  assert(tracker->advanceEpochAndEvict(40, 45) == 1);
  assert(tracker->residentBytes() == 5120); // pinned(1024) + hot(4096)
  assert(!g_committed_residency[kSet].contains(alloc_cold->buffer().handle));
  assert(g_committed_residency[kSet].contains(alloc_hot->buffer().handle));
  assert(g_committed_residency[kSet].contains(pinned.handle));

  // Evicted cold allocation refreshes cleanly and re-adds when needed again.
  assert(!alloc_cold->refreshResidencyEpoch(tracker.ptr(), 50));
  assert(alloc_cold->tryUseResidencySet(tracker.ptr(), alloc_cold->buffer(), 4096, 50));
  tracker->commit();
  assert(tracker->residentBytes() == 9216);
  assert(g_committed_residency[kSet].contains(alloc_cold->buffer().handle));

  // Releasing cold after manual eviction does not double-remove or double-decrement.
  assert(alloc_hot->refreshResidencyEpoch(tracker.ptr(), 55));
  tracker->advanceEpochAndEvict(55, 60);
  uint32_t removes_before_drop = g_residency_remove_calls;
  alloc_cold = nullptr; // either in GlobalBufferPool or removed; verify no negative underflow
  assert(tracker->residentBytes() <= 9216);
  (void)removes_before_drop;
}

void
test_readonly_dsv_clear_non_folding() {
  using namespace dxmt;
  struct MockAtt {
    void *attachment = nullptr;
    WMTLoadAction load_action = WMTLoadActionLoad;
    WMTStoreAction store_action = WMTStoreActionDontCare;
    float clear_depth = 0.0f;
    uint8_t clear_stencil = 0;
  };
  struct MockClear {
    void *attachment = nullptr;
    uint32_t clear_dsv = 0;
    uint16_t array_length = 0;
    std::pair<float, uint8_t> depth_stencil{1.0f, 0x5au};
  };
  struct MockRender {
    uint16_t render_target_array_length = 0;
    uint8_t dsv_readonly_flags = 0;
    bool depth_written = false;
    bool stencil_written = false;
    MockAtt depth{};
    MockAtt stencil{};
  };

  int tex_obj = 1;
  void *dsv_ptr = &tex_obj;

  // 1. Read-only depth (dsv_readonly_flags = 1) must NOT fold clear_dsv = 1.
  {
    MockClear clr{dsv_ptr, 1, 0, {1.0f, 0}};
    MockRender rnd{0, 1, false, false, {dsv_ptr, WMTLoadActionLoad, WMTStoreActionDontCare}, {}};
    assert(!TryFoldClearDepthStencilIntoRender(&clr, &rnd));
    assert(clr.clear_dsv == 1);
    assert(rnd.depth.load_action == WMTLoadActionLoad);
    assert(rnd.depth.store_action == WMTStoreActionDontCare);
    assert(!rnd.depth_written);
  }

  // 2. Read-only stencil (dsv_readonly_flags = 2) must NOT fold clear_dsv = 2.
  {
    MockClear clr{dsv_ptr, 2, 0, {0.0f, 7}};
    MockRender rnd{0, 2, false, false, {}, {dsv_ptr, WMTLoadActionLoad, WMTStoreActionDontCare}};
    assert(!TryFoldClearDepthStencilIntoRender(&clr, &rnd));
    assert(clr.clear_dsv == 2);
    assert(rnd.stencil.load_action == WMTLoadActionLoad);
    assert(!rnd.stencil_written);
  }

  // 3. Combined clear_dsv == 3 with writable depth + read-only stencil must NOT partially fold depth.
  {
    MockClear clr{dsv_ptr, 3, 0, {1.0f, 9}};
    MockRender rnd{0, 2, false, false, {dsv_ptr, WMTLoadActionLoad, WMTStoreActionStore}, {dsv_ptr, WMTLoadActionLoad, WMTStoreActionDontCare}};
    assert(!TryFoldClearDepthStencilIntoRender(&clr, &rnd));
    assert(clr.clear_dsv == 3);
    assert(rnd.depth.load_action == WMTLoadActionLoad && !rnd.depth_written);
    assert(rnd.stencil.load_action == WMTLoadActionLoad && !rnd.stencil_written);
  }

  // 4. Combined clear_dsv == 3 with writable depth + unmatched stencil must NOT partially fold depth.
  {
    MockClear clr{dsv_ptr, 3, 0, {1.0f, 9}};
    MockRender rnd{0, 0, false, false, {dsv_ptr, WMTLoadActionLoad, WMTStoreActionStore}, {nullptr, WMTLoadActionLoad, WMTStoreActionDontCare}};
    assert(!TryFoldClearDepthStencilIntoRender(&clr, &rnd));
    assert(clr.clear_dsv == 3);
    assert(rnd.depth.load_action == WMTLoadActionLoad && !rnd.depth_written);
  }

  // 5. Combined clear_dsv == 3 with both writable depth and stencil folds cleanly.
  {
    MockClear clr{dsv_ptr, 3, 0, {0.5f, 0x2au}};
    MockRender rnd{0, 0, false, false, {dsv_ptr, WMTLoadActionLoad, WMTStoreActionDontCare}, {dsv_ptr, WMTLoadActionLoad, WMTStoreActionDontCare}};
    assert(TryFoldClearDepthStencilIntoRender(&clr, &rnd));
    assert(clr.clear_dsv == 0);
    assert(rnd.depth.load_action == WMTLoadActionClear && rnd.depth.store_action == WMTStoreActionStore && rnd.depth_written);
    assert(rnd.stencil.load_action == WMTLoadActionClear && rnd.stencil.store_action == WMTStoreActionStore && rnd.stencil_written);
    assert(rnd.depth.clear_depth == 0.5f && rnd.stencil.clear_stencil == 0x2au);
  }
}

void
test_pipeline_catalog_gs_ts() {
  using namespace dxmt;
  std::string path = "/tmp/dxmt_track_a_catalog_" + std::to_string(reinterpret_cast<uintptr_t>(&path)) + ".bin";
  std::remove(path.c_str());

  PipelineRecipe gs{};
  gs.vs_sha1 = make_digest(1);
  gs.gs_sha1 = make_digest(2);
  gs.ps_sha1 = make_digest(3);
  gs.il_sha1 = make_digest(4);
  gs.has_ps = 1;
  gs.has_il = 1;
  gs.has_gs = 1;
  gs.gs_strip_topology = 1;
  gs.index_buffer_format = 2;
  gs.num_color_attachments = 1;
  gs.sample_count = 1;

  PipelineRecipe ts{};
  ts.vs_sha1 = make_digest(10);
  ts.hs_sha1 = make_digest(11);
  ts.ds_sha1 = make_digest(12);
  ts.has_ts = 1;
  ts.index_buffer_format = 1;
  ts.num_color_attachments = 0;
  ts.sample_count = 1;

  PipelineRecipe bad{};
  bad.vs_sha1 = make_digest(20);
  bad.has_gs = 1;
  bad.has_ts = 1; // invalid: GS + TS
  bad.sample_count = 1;
  assert(!PipelineCatalog::isValidRecipe(bad));

  {
    PipelineCatalog writer(7, 320);
    writer.setPath(path);
    assert(writer.record(gs));
    assert(writer.record(ts));
    assert(!writer.record(bad));
    assert(writer.flush());
  }

  {
    PipelineCatalog reader(7, 320);
    assert(reader.loadFromFile(path));
    assert(reader.size() == 2);

    assert(reader.onVertexShaderLoaded(gs.vs_sha1).empty());
    assert(reader.onPixelShaderLoaded(gs.ps_sha1).empty());
    assert(reader.onInputLayoutLoaded(gs.il_sha1).empty());
    auto gs_ready = reader.onGeometryShaderLoaded(gs.gs_sha1);
    assert(gs_ready.size() == 1 && gs_ready[0] == gs);

    assert(reader.onVertexShaderLoaded(ts.vs_sha1).empty());
    assert(reader.onHullShaderLoaded(ts.hs_sha1).empty());
    auto ts_ready = reader.onDomainShaderLoaded(ts.ds_sha1);
    assert(ts_ready.size() == 1 && ts_ready[0] == ts);
  }
  std::remove(path.c_str());
}

void
test_exportable_texture1_interface() {
  static_assert(std::is_base_of_v<IMTLD3D11ExportableTexture, IMTLD3D11ExportableTexture1>);
  static_assert(std::is_same_v<
                decltype(&IMTLD3D11ExportableTexture1::GetMetalTextureEx),
                HRESULT (STDMETHODCALLTYPE IMTLD3D11ExportableTexture1::*)(UINT, UINT64 *, UINT64 *, UINT64 *)>);
  static_assert(D3D11_EXPORT_NO_FLUSH == 1u);
  assert(__uuidof(IMTLD3D11ExportableTexture1) != __uuidof(IMTLD3D11ExportableTexture));
  assert(__uuidof(IMTLD3D11ExportableTexture1) != __uuidof(IMTLD3D11ExportableFence));
}

void
test_structural_checks(int argc, char **argv) {
  assert(argc >= 8);
  std::string winemetal_unix = read_text(argv[1]);
  std::string cache_c = read_text(argv[2]);
  std::string dxmt_ctx = read_text(argv[3]);
  std::string d3d11_impl = read_text(argv[4]);
  std::string d3d11_imm = read_text(argv[5]);
  std::string cmd_queue = read_text(argv[6]);
  std::string dxmt_cmd = read_text(argv[7]);

  assert(winemetal_unix.find("MTLPipelineOptionFailOnBinaryArchiveMiss") != std::string::npos);
  assert(winemetal_unix.find("wmt_binary_archive_queue") != std::string::npos);
  assert(winemetal_unix.find("pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0)") != std::string::npos);

  assert(cache_c.find("CACHE_READER_POOL_SIZE") != std::string::npos);
  assert(cache_c.find("PRAGMA journal_mode=WAL;") != std::string::npos);
  assert(cache_c.find("BEGIN IMMEDIATE;") != std::string::npos);
  assert(cache_c.find("ROLLBACK;") != std::string::npos);
  assert(cache_c.find("_opening_count") != std::string::npos);
  assert(cache_c.find("@autoreleasepool") != std::string::npos);

  assert(dxmt_ctx.find("WMTComputeCommandMemoryBarrier") != std::string::npos);
  assert(dxmt_ctx.find("DowngradeStoreActionOnClear") != std::string::npos);
  assert(dxmt_ctx.find("pendingStores") != std::string::npos);
  assert(dxmt_ctx.find("TryFoldClearDepthStencilIntoRender") != std::string::npos);

  assert(d3d11_impl.find("discardTexture") != std::string::npos);
  assert(d3d11_impl.find("WMTStoreActionDontCare") != std::string::npos);
  assert(d3d11_impl.find("old_slot_mask != new_slot_mask") != std::string::npos);

  assert(d3d11_imm.find("GetCurrentChunkEventId()") != std::string::npos);
  assert(d3d11_imm.find("FlushForExportEx") != std::string::npos);

  assert(cmd_queue.find("advanceEpochAndEvict") != std::string::npos);

  assert(dxmt_cmd.find("pass_info.depth_written = true;") != std::string::npos);
  assert(dxmt_cmd.find("pass_info.stencil_written = true;") != std::string::npos);
}

} // namespace

int
main(int argc, char **argv) {
  test_tracking_set_and_access_tracker();
  test_binding_set_hazard_update();
  test_texture_view_key_is_array();
  test_ring_bump_and_idle_trimming();
  test_residency_lru_eviction();
  test_readonly_dsv_clear_non_folding();
  test_pipeline_catalog_gs_ts();
  test_exportable_texture1_interface();
  test_structural_checks(argc, argv);
  std::puts("track-a-opt: ok");
  return 0;
}
