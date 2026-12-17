/*
 * Copyright 2026 Feifan He for CodeWeavers
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include "dxmt_buffer.hpp"
#include "dxmt_buffer_pool.hpp"
#include "dxmt_format.hpp"
#include "thread.hpp"
#include "util_likely.hpp"
#include "util_math.hpp"
#include "wsi_platform.hpp"
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace dxmt {

namespace {

bool
BufferPoolEnabled() {
  const char *env = std::getenv("DXMT_BUFFER_POOL");
  return !env || std::strcmp(env, "0") != 0;
}

} // namespace

/* Immortal singleton: BufferAllocation::free() and TextureAllocation::free() can run during process teardown
 * after winemetal has shut down, so never destroy pooled Metal buffers at exit. */
BufferPool<WMT::Reference<WMT::Buffer>, dxmt::mutex> &
GlobalBufferPool() {
  static auto *pool = new BufferPool<WMT::Reference<WMT::Buffer>, dxmt::mutex>(BufferPoolEnabled());
  return *pool;
}

std::atomic_uint64_t global_buffer_seq = {0};

BufferAllocation::BufferAllocation(WMT::Device device, const WMTBufferInfo &info, Flags<BufferAllocationFlag> flags) :
    device_(device),
    info_(info),
    flags_(flags) {
  // (sub)allocate a minimum of 256B buffer so that texture can be created
  info_.length = std::max(info_.length, 256ull);
  suballocation_size_ = info_.length;
  constexpr uint64_t kMaxSuballocBufferBytes = 256 * 1024;
  constexpr uint64_t kMaxSuballocSlabBytes = 256 * 1024;
  if (flags_.test(BufferAllocationFlag::SuballocateFromOnePage) && suballocation_size_ <= kMaxSuballocBufferBytes) {
    suballocation_size_ = align(info_.length, 16);
    const uint64_t min_slab =
        flags_.test(BufferAllocationFlag::SuballocLargeSlab) ? (64ull * 1024) : (16ull * 1024);
    const uint64_t multiplier = (suballocation_size_ <= 16ull * 1024) ? 4u : 2u;
    uint64_t slab_bytes = std::max<uint64_t>(min_slab, align(suballocation_size_ * multiplier, DXMT_PAGE_SIZE));
    slab_bytes = std::max<uint64_t>(
        std::min<uint64_t>(slab_bytes, kMaxSuballocSlabBytes),
        align(suballocation_size_, DXMT_PAGE_SIZE)
    );
    suballocation_count_ = slab_bytes / suballocation_size_;
    info_.length = slab_bytes;
  }
  fenceTrackers.resize(suballocation_count_);
  if (flags_.test(BufferAllocationFlag::TransientUpload))
    setResidencyHint(ResidencyHint::TransientUpload);
  if (flags_.test(BufferAllocationFlag::CpuPlaced)) {
    placed_buffer = wsi::aligned_malloc(info_.length, DXMT_PAGE_SIZE);
    info_.memory.set(placed_buffer);
  }
  backing_length_ = info_.length;
  Rc<ResidencySetTracker> residency_set;
  WMT::Allocation residency_object;
  uint64_t residency_bytes = 0;
  if (flags_.test(BufferAllocationFlag::CpuPlaced) ||
      !GlobalBufferPool().acquire(
          device_.handle, info_.length, info_.options, obj_, gpuAddress_, mappedMemory_, residency_set,
          residency_object, &residency_bytes, !flags_.test(BufferAllocationFlag::NoZeroInit), &backing_length_
      )) {
    obj_ = device.newBuffer(info_);
    gpuAddress_ = info_.gpu_address;
    mappedMemory_ = info_.memory.get_accessible_or_null();
  } else if (residency_set.ptr()) {
    if (residencyHint() == ResidencyHint::TransientUpload)
      residency_set->remove(residency_object, residency_bytes);
    else
      initResidency(std::move(residency_set), residency_object, residency_bytes);
  }
};

BufferAllocation::BufferAllocation(
    WMT::Device device, const WMTBufferInfo &info, Flags<BufferAllocationFlag> flags, WMT::Heap heap,
    uint64_t heap_offset
) :
    info_(info),
    backing_length_(info.length),
    flags_(flags) {
  info_.length = info_.length;
  suballocation_size_ = info_.length;
  if (flags_.test(BufferAllocationFlag::SuballocateFromOnePage)) {
    assert(0 && "heap-backed buffer doesn't support suballocation");
  }
  fenceTrackers.resize(suballocation_count_);
  if (flags_.test(BufferAllocationFlag::CpuPlaced)) {
    assert(0 && "heap doesn't support placed buffer");
  }
  obj_ = heap.newBuffer(info_, heap_offset);
  gpuAddress_ = info_.gpu_address;
  mappedMemory_ = info_.memory.get_accessible_or_null();
}

BufferAllocation::BufferAllocation(
    WMT::Reference<WMT::Buffer> &&buffer, const WMTBufferInfo &info, void *mapped_memory, uint64_t base_offset,
    uint64_t logical_length, Flags<BufferAllocationFlag> flags
) :
    obj_(std::move(buffer)),
    info_(info),
    backing_length_(info.length),
    flags_(flags),
    mappedMemory_(mapped_memory),
    gpuAddress_(info.gpu_address),
    suballocation_size_(std::max<uint64_t>(logical_length, 256ull)),
    suballocation_count_(1),
    base_offset_(base_offset) {
  fenceTrackers.resize(1);
}

void
BufferAllocation::free() {
  if (obj_ && device_ && !placed_buffer && !flags_.test(BufferAllocationFlag::AllocatedOnHeap) &&
      !flags_.test(BufferAllocationFlag::ExternalShm)) {
    cached_view_.clear();
    auto [residency_set, residency_object, residency_bytes] = takeResidency();
    GlobalBufferPool().release(
        device_.handle, backing_length_, info_.options, std::move(obj_), gpuAddress_, mappedMemory_,
        std::move(residency_set), residency_object, residency_bytes
    );
  } else {
    releaseResidency();
  }
  if (placed_buffer) {
    cached_view_.clear();
    obj_ = nullptr;
    wsi::aligned_free(placed_buffer);
    placed_buffer = nullptr;
  }
  delete this;
}

WMT::Texture
Buffer::view(BufferViewKey key) {
  return view(key, current_.ptr());
};

WMT::Texture
Buffer::view(BufferViewKey key, BufferAllocation *allocation) {
  return view_(key, allocation).texture;
};

BufferView const &
Buffer::view_(BufferViewKey key) {
  return view_(key, current_.ptr());
};

BufferView const &
Buffer::view_(BufferViewKey key, BufferAllocation *allocation) {
  if (unlikely(allocation->version_ != version_)) {
    prepareAllocationViews(allocation);
  }
  return *allocation->cached_view_[key.index];
};

DXMT_RESOURCE_RESIDENCY_STATE &
Buffer::residency(BufferViewKey key) {
  return residency(key, current_.ptr());
}

DXMT_RESOURCE_RESIDENCY_STATE &
Buffer::residency(BufferViewKey key, BufferAllocation *allocation) {
  if (unlikely(allocation->version_ != version_)) {
    prepareAllocationViews(allocation);
  }
  return allocation->cached_view_[key.index]->residency;
}

void
Buffer::prepareAllocationViews(BufferAllocation *allocation) {
  std::unique_lock<dxmt::mutex> lock(mutex_);
  for (unsigned version = allocation->version_; version < version_; version++) {
    auto format = viewDescriptors_[version].format;
    auto texel_size = MTLGetTexelSize(format);
    assert(texel_size);
    assert(!(allocation->suballocation_size_ & (texel_size - 1)));
    auto total_length = allocation->suballocation_size_ * allocation->suballocation_count_;
    WMTTextureInfo info;
    info.type = WMTTextureTypeTextureBuffer;
    info.width = total_length / (uint64_t)texel_size;
    info.height = 1;
    info.depth = 1;
    info.array_length = 1;
    info.mipmap_level_count = 1;
    info.sample_count = 1;
    info.pixel_format = format;
    info.options = allocation->info_.options;
    auto usage = WMTTextureUsageShaderRead;
    if (!allocation->flags().test(BufferAllocationFlag::GpuReadonly) &&
        (allocation->flags().test(BufferAllocationFlag::GpuManaged) ||
         allocation->flags().test(BufferAllocationFlag::GpuPrivate) ||
         allocation->flags().test(BufferAllocationFlag::ExternalShm))) {
      usage |= WMTTextureUsageShaderWrite;
      if (format == WMTPixelFormatR32Uint || format == WMTPixelFormatR32Sint ||
          (format == WMTPixelFormatRG32Uint && device_.supportsFamily(WMTGPUFamilyApple8))) {
        usage |= WMTTextureUsageShaderAtomic;
      }
    }
    info.usage = usage;

    auto view = allocation->obj_.newTexture(info, allocation->base_offset_, total_length);

    allocation->cached_view_.push_back(std::make_unique<BufferView>(
        std::move(view), info.gpu_resource_id, allocation->suballocation_size_ / texel_size
    ));
  }
  allocation->version_ = version_;
};

BufferViewKey
Buffer::createView(BufferViewDescriptor const &descriptor) {
  std::unique_lock<dxmt::mutex> lock(mutex_);
  unsigned i = 0;
  for (; i < version_; i++) {
    if (viewDescriptors_[i].format == descriptor.format) {
      return BufferViewKey(i, std::nullopt);
    }
  }
  viewDescriptors_.push_back(descriptor);
  version_ = version_ + 1;
  return BufferViewKey(i, std::nullopt);;
}

Rc<BufferAllocation>
Buffer::allocate(Flags<BufferAllocationFlag> flags) {
  WMTResourceOptions options = WMTResourceHazardTrackingModeUntracked;
  if (flags.test(BufferAllocationFlag::CpuWriteCombined)) {
    options |= WMTResourceOptionCPUCacheModeWriteCombined;
  }
  if (flags.test(BufferAllocationFlag::CpuInvisible)) {
    options |= WMTResourceStorageModePrivate;
  }
  if (flags.test(BufferAllocationFlag::GpuManaged)) {
    options |= WMTResourceStorageModeManaged;
  }
  WMTBufferInfo info;
  info.memory.set(0);
  info.length = length_;
  info.options = options;
  return new BufferAllocation(device_, info, flags);
};

Rc<BufferAllocation>
Buffer::allocate(Flags<BufferAllocationFlag> flags, WMT::Heap heap, uint64_t heap_offset) {
  WMTResourceOptions options = WMTResourceHazardTrackingModeUntracked;
  if (flags.test(BufferAllocationFlag::CpuWriteCombined)) {
    options |= WMTResourceOptionCPUCacheModeWriteCombined;
  }
  if (flags.test(BufferAllocationFlag::CpuInvisible)) {
    options |= WMTResourceStorageModePrivate;
  }
  if (flags.test(BufferAllocationFlag::GpuManaged)) {
    options |= WMTResourceStorageModeManaged;
  }
  WMTBufferInfo info;
  info.memory.set(0);
  info.length = length_;
  info.options = options;
  flags.set(BufferAllocationFlag::AllocatedOnHeap);
  return new BufferAllocation(device_, info, flags, heap, heap_offset);
};

Rc<BufferAllocation>
Buffer::allocateFromBuffer(
    WMT::Reference<WMT::Buffer> &&buffer, const WMTBufferInfo &info, void *mapped_memory, uint64_t base_offset,
    Flags<BufferAllocationFlag> flags
) {
  return new BufferAllocation(std::move(buffer), info, mapped_memory, base_offset, length_, flags);
}

Rc<BufferAllocation>
Buffer::rename(Rc<BufferAllocation> &&newAllocation) {
  Rc<BufferAllocation> old = std::move(current_);
  current_ = std::move(newAllocation);
  return old;
}

void
Buffer::incRef() {
  refcount_.fetch_add(1u, std::memory_order_relaxed);
};

void
Buffer::decRef() {
  if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u) {
    std::atomic_thread_fence(std::memory_order_acquire);
    delete this;
  }
};

} // namespace dxmt