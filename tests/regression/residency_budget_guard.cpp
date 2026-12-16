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

static uint64_t next_handle = 100;
static std::unordered_map<obj_handle_t, MockObj> mock_objects;
static std::unordered_map<obj_handle_t, std::unordered_set<obj_handle_t>> staged_residency;
static std::unordered_map<obj_handle_t, std::unordered_set<obj_handle_t>> committed_residency;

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
  if (--it->second.refcount == 0)
    mock_objects.erase(it);
}

extern "C" obj_handle_t
MTLDevice_newBuffer(obj_handle_t, struct WMTBufferInfo *info) {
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
MTLHeap_newTexture(obj_handle_t device, struct WMTTextureInfo *info, uint64_t) {
  return MTLDevice_newTexture(device, info);
}

extern "C" void
MTLResidencySet_addAllocations(obj_handle_t set, const obj_handle_t *allocations, uint64_t count) {
  for (uint64_t i = 0; i < count; ++i) {
    assert(mock_objects.contains(allocations[i]));
    staged_residency[set].insert(allocations[i]);
  }
}

extern "C" void
MTLResidencySet_removeAllocations(obj_handle_t set, const obj_handle_t *allocations, uint64_t count) {
  for (uint64_t i = 0; i < count; ++i)
    staged_residency[set].erase(allocations[i]);
}

extern "C" void
MTLResidencySet_removeAllAllocations(obj_handle_t set) {
  staged_residency[set].clear();
}

extern "C" void
MTLResidencySet_commit(obj_handle_t set) {
  committed_residency[set] = staged_residency[set];
}

int
main() {
  using namespace dxmt;

  // 1. EstimateTextureBytes coverage across Memoryless, RGBA8, mips, Cube, MSAA, BC1/BC7, and Depth/Stencil.
  {
    WMTTextureInfo info{};
    info.type = WMTTextureType2D;
    info.pixel_format = WMTPixelFormatRGBA8Unorm;
    info.width = 256;
    info.height = 256;
    info.depth = 1;
    info.array_length = 1;
    info.mipmap_level_count = 1;
    info.sample_count = 1;
    info.options = WMTResourceStorageModePrivate;
    assert(EstimateTextureBytes(info) == 256ull * 256ull * 4ull);

    info.mipmap_level_count = 3; // 256^2 + 128^2 + 64^2 = 86016 texels
    assert(EstimateTextureBytes(info) == (256ull * 256 + 128ull * 128 + 64ull * 64) * 4ull);

    info.mipmap_level_count = 1;
    info.type = WMTTextureTypeCube;
    assert(EstimateTextureBytes(info) == 256ull * 256ull * 4ull * 6ull);

    info.type = WMTTextureType2DMultisample;
    info.sample_count = 4;
    assert(EstimateTextureBytes(info) == 256ull * 256ull * 4ull * 4ull);

    info.options = WMTResourceStorageModeMemoryless;
    assert(EstimateTextureBytes(info) == 0);

    info.options = WMTResourceStorageModePrivate;
    info.sample_count = 1;
    info.type = WMTTextureType2D;
    info.pixel_format = WMTPixelFormatBC1_RGBA;
    info.width = 5;
    info.height = 5;
    assert(EstimateTextureBytes(info) == 2ull * 2ull * 8ull);

    info.pixel_format = WMTPixelFormatBC7_RGBAUnorm;
    info.mipmap_level_count = 3; // mips: 5x5 -> 2x2 blocks, 2x2 -> 1x1 block, 1x1 -> 1x1 block
    assert(EstimateTextureBytes(info) == (4ull + 1ull + 1ull) * 16ull);

    info.mipmap_level_count = 1;
    info.pixel_format = WMTPixelFormatDepth32Float_Stencil8;
    info.width = 16;
    info.height = 16;
    assert(EstimateTextureBytes(info) == 16ull * 16ull * 8ull);

    info.pixel_format = WMTPixelFormatDepth24Unorm_Stencil8;
    assert(EstimateTextureBytes(info) == 16ull * 16ull * 4ull);

    info.pixel_format = WMTPixelFormatInvalid;
    assert(EstimateTextureBytes(info) == 0);
  }

  // 2. TransientUpload buffers and textures must skip ResidencySetTracker without consuming budget,
  //    while Persistent allocations obey budget caps and release budget on destruction.
  WMT::Device dev(obj_handle_t(1));
  ResidencyBudget budget{
      .max_alloc_bytes = 8192,
      .max_total_bytes = 12288,
      .max_pending_removal_bytes = 4096,
  };
  Rc<ResidencySetTracker> tracker =
      new ResidencySetTracker(WMT::Reference<WMT::ResidencySet>(obj_handle_t(2001)), budget);

  Rc<Buffer> buf = new Buffer(4096, dev);
  {
    Flags<BufferAllocationFlag> transient_flags;
    transient_flags.set(BufferAllocationFlag::TransientUpload);
    auto transient_buf = buf->allocate(transient_flags);
    assert(transient_buf->residencyHint() == ResidencyHint::TransientUpload);
    assert(!transient_buf->tryUseResidencySet(tracker.ptr(), transient_buf->buffer(), transient_buf->length()));
    assert(tracker->residentBytes() == 0);
  }

  WMTTextureInfo tex_info{};
  tex_info.type = WMTTextureType2D;
  tex_info.pixel_format = WMTPixelFormatRGBA8Unorm;
  tex_info.width = 32;
  tex_info.height = 32;
  tex_info.depth = 1;
  tex_info.array_length = 1;
  tex_info.mipmap_level_count = 1;
  tex_info.sample_count = 1;
  tex_info.usage = WMTTextureUsageShaderRead;
  tex_info.options = WMTResourceStorageModeShared;
  Rc<Texture> tex = new Texture(tex_info, dev);
  {
    Flags<TextureAllocationFlag> transient_tex_flags;
    transient_tex_flags.set(TextureAllocationFlag::TransientUpload);
    auto transient_tex = tex->allocate(transient_tex_flags);
    assert(transient_tex->residencyHint() == ResidencyHint::TransientUpload);
    assert(transient_tex->estimatedBytes() == 32ull * 32ull * 4ull);
    assert(!transient_tex->tryUseResidencySet(tracker.ptr(), transient_tex->residencyObject(),
                                              transient_tex->estimatedBytes()));
    assert(tracker->residentBytes() == 0);
  }

  {
    Flags<BufferAllocationFlag> persistent_flags;
    auto b1 = buf->allocate(persistent_flags); // 4096 bytes
    auto t1 = tex->allocate(Flags<TextureAllocationFlag>{}); // 4096 bytes
    assert(b1->tryUseResidencySet(tracker.ptr(), b1->buffer(), b1->length()));
    assert(t1->tryUseResidencySet(tracker.ptr(), t1->residencyObject(), t1->estimatedBytes()));
    assert(tracker->residentBytes() == 8192);

    // Next 8192 buffer exceeds max_total_bytes (12288) so tryUseResidencySet returns false.
    Rc<Buffer> big_buf = new Buffer(8192, dev);
    auto b2 = big_buf->allocate(persistent_flags);
    assert(!b2->tryUseResidencySet(tracker.ptr(), b2->buffer(), b2->length()));
    assert(tracker->residentBytes() == 8192);
  }
  // Once allocations drop and leave GlobalBufferPool/refcount, b1 is cached in GlobalBufferPool,
  // while t1 (non-linear texture) immediately removed its 4096 bytes.
  assert(tracker->residentBytes() <= 4096);

  // 3. BufferPoolResidency tracks bytes cleanly across release, reacquire, eviction, and ~BufferPool().
  {
    ResidencyBudget pool_budget{
        .max_alloc_bytes = 65536,
        .max_total_bytes = 65536,
        .max_pending_removal_bytes = 65536,
    };
    Rc<ResidencySetTracker> pool_tracker =
        new ResidencySetTracker(WMT::Reference<WMT::ResidencySet>(obj_handle_t(2002)), pool_budget);

    {
      dxmt::BufferPool<WMT::Reference<WMT::Buffer>, dxmt::mutex, dxmt::ResidencySetTracker> pool(
          true, /*max_entries=*/1, /*max_total_bytes=*/65536, /*max_entry_bytes=*/65536
      );

      auto make_native_buf = [&](uint64_t len) {
        WMTBufferInfo bi{};
        bi.length = len;
        bi.options = WMTResourceStorageModeShared;
        WMT::Reference<WMT::Buffer> ref = dev.newBuffer(bi);
        return std::make_tuple(std::move(ref), bi.gpu_address, bi.memory.get_accessible_or_null());
      };

      auto [ref1, gpu1, map1] = make_native_buf(4096);
      assert(pool_tracker->tryAdd(ref1, 4096));
      assert(pool_tracker->residentBytes() == 4096);
      WMT::Allocation raw1 = ref1;
      pool.release(dev.handle, 4096, WMTResourceStorageModeShared, std::move(ref1), gpu1, map1,
                   Rc(pool_tracker), raw1, 4096);
      assert(pool_tracker->residentBytes() == 4096);

      WMT::Reference<WMT::Buffer> got_ref;
      uint64_t got_gpu = 0;
      void *got_map = nullptr;
      Rc<ResidencySetTracker> out_set;
      WMT::Allocation out_obj;
      uint64_t out_bytes = 0;
      assert(pool.acquire(dev.handle, 4096, WMTResourceStorageModeShared, got_ref, got_gpu, got_map,
                          out_set, out_obj, &out_bytes, /*zero_fill=*/false));
      assert(out_set.ptr() == pool_tracker.ptr() && out_obj == raw1 && out_bytes == 4096);
      assert(pool_tracker->residentBytes() == 4096);

      // Re-release 4096, then release a 2048 buffer that evicts the 4096 entry from the 1-entry pool.
      pool.release(dev.handle, 4096, WMTResourceStorageModeShared, std::move(got_ref), got_gpu, got_map,
                   std::move(out_set), out_obj, out_bytes);
      auto [ref2, gpu2, map2] = make_native_buf(2048);
      assert(pool_tracker->tryAdd(ref2, 2048));
      assert(pool_tracker->residentBytes() == 6144);
      WMT::Allocation raw2 = ref2;
      pool.release(dev.handle, 2048, WMTResourceStorageModeShared, std::move(ref2), gpu2, map2,
                   Rc(pool_tracker), raw2, 2048);
      // 4096 was evicted and removed synchronously!
      assert(pool_tracker->residentBytes() == 2048);
    }
    // ~BufferPool() removed the remaining 2048 entry.
    assert(pool_tracker->residentBytes() == 0);
  }

  // 4. Pooled TransientUpload buffer & linear texture bypass guard (H1):
  //    Reacquiring a previously-resident pooled buffer as TransientUpload must remove it
  //    from the old ResidencySetTracker and never carry residency into TransientUpload.
  {
    WMT::Device h1_buf_dev{obj_handle_t(9001)};
    WMT::Device h1_tex_dev{obj_handle_t(9002)};
    ResidencyBudget h1_budget{
        .max_alloc_bytes = 65536,
        .max_total_bytes = 65536,
        .max_pending_removal_bytes = 65536,
    };
    Rc<ResidencySetTracker> h1_tracker =
        new ResidencySetTracker(WMT::Reference<WMT::ResidencySet>(obj_handle_t(2003)), h1_budget);

    Rc<Buffer> pool_buf = new Buffer(4096, h1_buf_dev);
    {
      auto persistent = pool_buf->allocate(Flags<BufferAllocationFlag>{});
      assert(persistent->tryUseResidencySet(h1_tracker.ptr(), persistent->buffer(), persistent->length()));
      assert(h1_tracker->residentBytes() == 4096);
    }
    // Persistent buffer is now sitting in GlobalBufferPool while still resident in h1_tracker.
    assert(h1_tracker->residentBytes() == 4096);

    Flags<BufferAllocationFlag> transient_flags;
    transient_flags.set(BufferAllocationFlag::TransientUpload);
    auto reacquired_transient = pool_buf->allocate(transient_flags);
    assert(reacquired_transient->residencyHint() == ResidencyHint::TransientUpload);
    assert(!reacquired_transient->isResidentIn(h1_tracker.ptr()));
    assert(h1_tracker->residentBytes() == 0);
    assert(!reacquired_transient->tryUseResidencySet(
        h1_tracker.ptr(), reacquired_transient->buffer(), reacquired_transient->length()
    ));
    assert(h1_tracker->residentBytes() == 0);
    reacquired_transient = nullptr;

    // Same pooled TransientUpload check for linear TextureAllocation.
    WMTTextureInfo lin_info{};
    lin_info.type = WMTTextureType2D;
    lin_info.pixel_format = WMTPixelFormatRGBA8Unorm;
    lin_info.width = 32;
    lin_info.height = 32;
    lin_info.depth = 1;
    lin_info.array_length = 1;
    lin_info.mipmap_level_count = 1;
    lin_info.sample_count = 1;
    lin_info.usage = WMTTextureUsageShaderRead;
    lin_info.options = WMTResourceStorageModeShared;
    Rc<Texture> lin_tex = new Texture(4096, 128, lin_info, h1_tex_dev);
    {
      auto persistent_lin = lin_tex->allocate(Flags<TextureAllocationFlag>{});
      assert(persistent_lin->tryUseResidencySet(
          h1_tracker.ptr(), persistent_lin->residencyObject(), persistent_lin->estimatedBytes()
      ));
      assert(h1_tracker->residentBytes() == 4096);
    }
    assert(h1_tracker->residentBytes() == 4096);

    Flags<TextureAllocationFlag> lin_transient_flags;
    lin_transient_flags.set(TextureAllocationFlag::TransientUpload);
    auto reacquired_lin = lin_tex->allocate(lin_transient_flags);
    assert(reacquired_lin->residencyHint() == ResidencyHint::TransientUpload);
    assert(!reacquired_lin->isResidentIn(h1_tracker.ptr()));
    assert(h1_tracker->residentBytes() == 0);
    assert(!reacquired_lin->tryUseResidencySet(
        h1_tracker.ptr(), reacquired_lin->residencyObject(), reacquired_lin->estimatedBytes()
    ));
    assert(h1_tracker->residentBytes() == 0);
    reacquired_lin = nullptr;
  }

  // 5. Cross-queue tryUseResidencySet() budget failure must detach the old tracker (H1).
  {
    ResidencyBudget big_budget{.max_alloc_bytes = 65536, .max_total_bytes = 65536, .max_pending_removal_bytes = 65536};
    ResidencyBudget tiny_budget{.max_alloc_bytes = 1024, .max_total_bytes = 1024, .max_pending_removal_bytes = 1024};
    Rc<ResidencySetTracker> tracker_a =
        new ResidencySetTracker(WMT::Reference<WMT::ResidencySet>(obj_handle_t(2004)), big_budget);
    Rc<ResidencySetTracker> tracker_b =
        new ResidencySetTracker(WMT::Reference<WMT::ResidencySet>(obj_handle_t(2005)), tiny_budget);

    Rc<Buffer> xq_buf = new Buffer(4096, dev);
    auto alloc = xq_buf->allocate(Flags<BufferAllocationFlag>{});
    assert(alloc->tryUseResidencySet(tracker_a.ptr(), alloc->buffer(), alloc->length()));
    assert(tracker_a->residentBytes() == 4096);
    assert(alloc->isResidentIn(tracker_a.ptr()));

    // Moving to tracker_b fails budget, but must detach tracker_a immediately.
    assert(!alloc->tryUseResidencySet(tracker_b.ptr(), alloc->buffer(), alloc->length()));
    assert(!alloc->isResidentIn(tracker_a.ptr()));
    assert(!alloc->isResidentIn(tracker_b.ptr()));
    assert(tracker_a->residentBytes() == 0);
    assert(tracker_b->residentBytes() == 0);
  }

  return 0;
}
