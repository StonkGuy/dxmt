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

#pragma once
#include "Metal.hpp"
#include "dxmt_deptrack.hpp"
#include "dxmt_residency.hpp"
#include "dxmt_allocation.hpp"
#include "dxmt_format_view.hpp"
#include "rc/util_rc_ptr.hpp"
#include "thread.hpp"
#include "util_flags.hpp"
#include "util_likely.hpp"
#include "util_svector.hpp"

namespace dxmt {

enum class TextureAllocationFlag : uint32_t {
  GpuReadonly = 0,
  NoTracking = 0,
  GpuPrivate = 1,
  CpuInvisible = 1,
  CpuWriteCombined = 2,
  OwnedByCommandList = 3,
  GpuManaged = 4,
  Shared = 5,
  ShaderReadonly = 6,
  AllocatedOnHeap = 7,
  PixelFormatView = 8,
  TransientUpload = 9,
  NoZeroInit = 10,
};

uint64_t EstimateTextureBytes(const WMTTextureInfo &info);

inline bool
LinearTextureBufferPoolable(
    Flags<TextureAllocationFlag> flags, bool placed_buffer, bool pool_enabled
) {
  return pool_enabled && !placed_buffer && !flags.test(TextureAllocationFlag::GpuManaged) &&
         !flags.test(TextureAllocationFlag::AllocatedOnHeap) &&
         !flags.test(TextureAllocationFlag::CpuInvisible);
}

struct TextureViewDescriptor {
  WMTPixelFormat format    : 24;
  WMTTextureType type      : 8;
  uint32_t firstMiplevel   : 4 = 0;
  uint32_t miplevelCount   : 4 = 1;
  uint32_t firstArraySlice : 12 = 0;
  uint32_t arraySize       : 12 = 1;
};

struct TextureViewKey {
  static constexpr uint32_t kArrayTypeMask = 0b0101001010u;

  union {
    struct {
      uint64_t index        : 26;
      uint64_t is_array     : 1;
      uint64_t array_compat : 1;
      uint64_t mip_count    : 4;
      uint64_t mip_start    : 4;
      uint64_t array_start  : 12;
      uint64_t mip_end      : 4;
      uint64_t array_end    : 12;
    };
    uint64_t impl_;
  };

  TextureViewKey() {
    impl_ = 0;
  }
  TextureViewKey(const TextureViewDescriptor &descriptor, unsigned index, unsigned total_mip_count) {
    static constexpr uint32_t kArrayCompatMask = 0b0101111111u;
    impl_ = 0;
    mip_start = descriptor.firstMiplevel;
    array_start = descriptor.firstArraySlice;
    mip_end = descriptor.firstMiplevel + descriptor.miplevelCount;
    array_end = descriptor.firstArraySlice + descriptor.arraySize;
    mip_count = total_mip_count;
    this->index = index;
    this->is_array =
        (uint32_t(descriptor.type) < 32 && ((1u << uint32_t(descriptor.type)) & kArrayTypeMask)) ? 1u : 0u;
    this->array_compat =
        (uint32_t(descriptor.type) < 32 && ((1u << uint32_t(descriptor.type)) & kArrayCompatMask)) ? 1u : 0u;
  }
  TextureViewKey(uint64_t impl) {
    impl_ = impl;
  }
  operator uint64_t() const {
    return impl_;
  }
};

class Texture;
class TextureAllocation;
struct RenderEncoderData;
struct ResolveEncoderData;

struct PendingStoreSlot {
  uint64_t generation = 0;
  uint64_t requires_resolve_id = 0;
  RenderEncoderData *encoder = nullptr;
  TextureViewKey att_key{};
  uint16_t width = 0;
  uint16_t height = 0;
  uint16_t array_length = 0;
  uint8_t att_index = 0;
  uint8_t kind = 0; // 0 = color, 1 = depth, 2 = stencil
};

struct PendingResolveSlot {
  uint64_t generation = 0;
  ResolveEncoderData *encoder = nullptr;
  TextureViewKey src_key{};
  uint16_t width = 0;
  uint16_t height = 0;
};

struct SubresourcePendingStores {
  PendingStoreSlot planes[2];
  PendingResolveSlot resolve{};
};

class TextureView {
public:
  virtual ~TextureView() {};

  void incRef();
  void decRef();

  WMT::Reference<WMT::Texture> texture;
  uint64_t gpuResourceID;
  DXMT_RESOURCE_RESIDENCY_STATE residency{};
  TextureAllocation *allocation; // `TextureAllocation` holds strong reference to `TextureView`
  TextureViewKey key;

  TextureView(const TextureView &) = delete;
  TextureView(TextureView &&) = delete;
  TextureView &operator=(const TextureView &) = delete;
  TextureView &operator=(TextureView &&) = delete;
  TextureView(TextureAllocation *allocation);
  TextureView(TextureAllocation *allocation, unsigned index, TextureViewDescriptor descriptor);

private:
  std::atomic<uint32_t> refcount_ = {0u};
};

class TextureViewRef : public Rc<TextureView> {
public:
  using Rc<TextureView>::Rc;

  WMT::Texture
  texture() const {
    if (!*this)
      return {};
    return ptr()->texture;
  }

  TextureViewRef &
  operator=(TextureView &ref) {
    return (*this = &ref);
  }
};

class TextureAllocation final : public Allocation {
  friend class Texture;

  /**
   * notes on thread-safety:
   * all states in `TextureAllocation` is either immutable or only accessed by `dxmt-encode-thread`
   */

public:

  WMT::Texture texture() const {
    return obj_;
  }

  WMT::Buffer buffer() const {
    return buffer_;
  }

  Flags<TextureAllocationFlag>
  flags() const {
    return flags_;
  }

  WMTTextureUsage
  usage() const {
    return usage_;
  }

  // a linear texture is created from a buffer, which is the actual allocation
  WMT::Allocation
  residencyObject() const {
    if (buffer_ != nullptr)
      return buffer_;
    return obj_;
  }

  uint64_t
  estimatedBytes() const noexcept {
    return estimated_bytes_;
  }

  Texture *descriptor;
  void *mappedMemory;
  uint64_t gpuResourceID;
  mach_port_t machPort;
  small_vector<GenericAccessTracker, 1> fenceTrackers;
  small_vector<SubresourcePendingStores, 1> pendingStores;

private:
  TextureAllocation(
      Texture *descriptor, WMT::Device device, WMT::Reference<WMT::Buffer> &&buffer, void *mapped_buffer,
      unsigned offset, uint64_t buffer_gpu_address, uint64_t buffer_length, uint64_t buffer_options,
      void *placed_buffer, bool external_buffer, const WMTTextureInfo &info, unsigned bytes_per_row,
      Flags<TextureAllocationFlag> flags
  );
  TextureAllocation(
      Texture *descriptor, WMT::Reference<WMT::Texture> &&texture, const WMTTextureInfo &textureDescriptor,
      Flags<TextureAllocationFlag> flags
  );

  void free();

  TextureAllocation(const TextureAllocation &) = delete;
  TextureAllocation(TextureAllocation &&) = delete;

  WMT::Reference<WMT::Texture> obj_;
  WMT::Reference<WMT::Buffer> buffer_;
  WMT::Device device_;
  uint64_t buffer_length_ = 0;
  uint64_t buffer_options_ = 0;
  uint64_t buffer_gpu_address_ = 0;
  void *placed_buffer_ = nullptr;
  bool external_buffer_ = false;
  uint32_t version_ = 0;
  Flags<TextureAllocationFlag> flags_;
  uint64_t estimated_bytes_ = 0;
  WMTTextureUsage usage_;
  small_vector<TextureViewRef, 4> cached_view_;
};

class Texture {

public:
  void incRef();
  void decRef();

  TextureViewKey createView(TextureViewDescriptor const &descriptor);

  constexpr TextureAllocation *
  current() {
    return current_.ptr();
  }

  WMTTextureType
  textureType() const {
    return info_.type;
  }

  WMTPixelFormat
  pixelFormat() const {
    return info_.pixel_format;
  }

  WMTTextureType
  textureType(TextureViewKey view) {
    std::shared_lock<dxmt::shared_mutex> lock(mutex_);
    return viewDescriptors_[view.index].type;
  }

  WMTPixelFormat
  pixelFormat(TextureViewKey view) {
    std::shared_lock<dxmt::shared_mutex> lock(mutex_);
    return viewDescriptors_[view.index].format;
  }

  WMTTextureUsage
  usage() const {
    return info_.usage;
  }

  unsigned
  sampleCount() const {
    return info_.sample_count;
  }

  unsigned
  width() const {
    return info_.width;
  }

  unsigned
  height() const {
    return info_.height;
  }

  unsigned
  depth() const {
    return info_.depth;
  }

  unsigned
  width(TextureViewKey view) {
    return std::max(info_.width >> view.mip_start, 1u);
  }

  unsigned
  height(TextureViewKey view) {
    return std::max(info_.height >> view.mip_start, 1u);
  }

  unsigned
  depth(TextureViewKey view) const {
    return std::max(info_.depth >> view.mip_start, 1u);
  }

  /**
  \warning for cube texture, this would be multiple of 6.
  */
  unsigned
  arrayLength() const {
    switch (info_.type) {
    case WMTTextureTypeCubeArray:
    case WMTTextureTypeCube:
      return info_.array_length * 6;
    default:
      break;
    }
    return info_.array_length;
  }

  unsigned
  arrayLength(TextureViewKey view) {
    return view.array_end - view.array_start;
  }

  unsigned
  miplevelCount() const {
    return info_.mipmap_level_count;
  }

  TextureViewKey fullView;

  Rc<TextureAllocation> allocate(Flags<TextureAllocationFlag> flags);
  Rc<TextureAllocation> allocate(Flags<TextureAllocationFlag> flags, WMT::Heap heap, uint64_t heap_offset = 0);
  Rc<TextureAllocation> import(mach_port_t mach_port);
  /* Linear texture over a caller-provided buffer (must be constructed with
   * the (bytes_per_image, bytes_per_row, ...) ctor).  Used by the native
   * shm-backed shared-texture path. */
  Rc<TextureAllocation>
  allocateFromBuffer(
      WMT::Reference<WMT::Buffer> &&buffer, void *mapped, unsigned offset, Flags<TextureAllocationFlag> flags
  );
  Rc<TextureAllocation>
  allocateIOSurface(
      Flags<TextureAllocationFlag> flags, uint32_t iosurface_pixel_format, uint32_t bytes_per_element,
      uint32_t import_mach_port, uint32_t &out_iosurface_id, uint64_t &out_stride, uint64_t &out_alloc_size
  );

  inline TextureView &
  view(TextureViewKey key) {
    return view(key, current_.ptr());
  }

  inline TextureView &
  view(TextureViewKey key, TextureAllocation *allocation) {
    if (unlikely(allocation->version_ != version_.load(std::memory_order_acquire))) {
      return viewSlow(key, allocation);
    }
    TextureView *v = allocation->cached_view_[key.index].ptr();
    if (unlikely(!v->texture && defer_pixel_format_view_ && !(allocation->usage() & WMTTextureUsagePixelFormatView))) {
      reportUnpromotedPixelFormatView();
    }
    return *v;
  }

  TextureViewKey checkViewUseArraySlow(TextureViewKey key, bool isArray);

  inline TextureViewKey
  checkViewUseArray(TextureViewKey key, bool isArray) {
    if (unlikely(key.array_compat && bool(key.is_array) != isArray))
      return checkViewUseArraySlow(key, isArray);
    return key;
  }
  TextureViewKey checkViewUseFormat(TextureViewKey key, WMTPixelFormat format);

  Rc<TextureAllocation> rename(Rc<TextureAllocation> &&newAllocation);

  /**
   * Deferred pixel-format-view usage. Apple GPUs do not losslessly compress textures created with
   * WMTTextureUsagePixelFormatView, which costs a lot of bandwidth for multisampled render targets. A texture marked
   * with `deferPixelFormatView()` is allocated without that usage; the first view that needs it marks the texture
   * pending, and the context then emits `ArgumentEncodingContext::promotePixelFormatView()` (copy into a new
   * allocation that has the usage, then rename) before the view can be used.
   */
  void
  deferPixelFormatView() {
    defer_pixel_format_view_ = true;
  }

  bool
  defersPixelFormatView() const {
    return defer_pixel_format_view_;
  }

  bool
  pixelFormatViewPending() const {
    return pixel_format_view_state_.load(std::memory_order_acquire) == kPixelFormatViewPending;
  }

  bool
  pixelFormatViewPromoted() const {
    return pixel_format_view_state_.load(std::memory_order_acquire) == kPixelFormatViewPromoted;
  }

  void
  markPixelFormatViewPromoted() {
    pixel_format_view_state_.store(kPixelFormatViewPromoted, std::memory_order_release);
  }

  /** marks the texture pending if a view in `format` needs pixel-format-view usage it does not have yet */
  void requirePixelFormatView(WMTPixelFormat format);

  void
  markNonResolveRead() noexcept {
    ever_non_resolve_read_.store(true, std::memory_order_relaxed);
    clear_resolve_streak_.store(0u, std::memory_order_relaxed);
    last_clear_resolve_frame_.store(UINT64_MAX, std::memory_order_relaxed);
  }

  bool
  everNonResolveRead() const noexcept {
    return ever_non_resolve_read_.load(std::memory_order_relaxed);
  }

  uint32_t
  clearResolveStreak() const noexcept {
    return clear_resolve_streak_.load(std::memory_order_relaxed);
  }

  uint32_t
  incrementClearResolveStreak(uint64_t frame_id) noexcept {
    uint32_t cur = clear_resolve_streak_.load(std::memory_order_relaxed);
    if (last_clear_resolve_frame_.load(std::memory_order_relaxed) == frame_id)
      return cur;
    last_clear_resolve_frame_.store(frame_id, std::memory_order_relaxed);
    if (cur < UINT32_MAX)
      ++cur;
    clear_resolve_streak_.store(cur, std::memory_order_relaxed);
    return cur;
  }

  void
  resetClearResolveStreak() noexcept {
    clear_resolve_streak_.store(0u, std::memory_order_relaxed);
    last_clear_resolve_frame_.store(UINT64_MAX, std::memory_order_relaxed);
  }

  Texture(const WMTTextureInfo &info, WMT::Device device);

  Texture(unsigned bytes_per_image, unsigned bytes_per_row, const WMTTextureInfo &info, WMT::Device device);

private:
  void prepareAllocationViews(TextureAllocation* allocation);
  TextureView &viewSlow(TextureViewKey key, TextureAllocation *allocation);
  void reportUnpromotedPixelFormatView();

  WMTTextureInfo info_;
  unsigned bytes_per_image_ = 0;
  unsigned bytes_per_row_ = 0;

  Rc<TextureAllocation> current_;
  std::atomic<uint32_t> version_ = {0u};
  TextureViewDescriptor full_view_desc_{};
  std::atomic<uint32_t> refcount_ = {0u};

  static constexpr uint8_t kPixelFormatViewNone = 0;
  static constexpr uint8_t kPixelFormatViewPending = 1;
  static constexpr uint8_t kPixelFormatViewPromoted = 2;
  bool defer_pixel_format_view_ = false;
  std::atomic<uint8_t> pixel_format_view_state_ = {kPixelFormatViewNone};
  std::atomic<bool> ever_non_resolve_read_ = {false};
  std::atomic<uint32_t> clear_resolve_streak_ = {0u};
  std::atomic<uint64_t> last_clear_resolve_frame_ = {UINT64_MAX};

  small_vector<TextureViewDescriptor, 4> viewDescriptors_;
  dxmt::shared_mutex mutex_;
  WMT::Device device_;
};

class RenamableTexturePool {
public:
  void incRef();
  void decRef();
  Rc<TextureAllocation> getNext(uint64_t frame_);

  RenamableTexturePool(Texture *texture, size_t capacity,Flags<TextureAllocationFlag> allocation_flags);

private:
  Rc<Texture> texture_;
  std::vector<Rc<TextureAllocation>> allocations_;
  std::vector<uint64_t> last_used_frame_;
  uint64_t last_frame_ = 0;
  Flags<TextureAllocationFlag> allocation_flags_;
  unsigned capacity_;
  unsigned current_index_ = 0;
  std::atomic<uint32_t> refcount_ = {0u};
};

} // namespace dxmt