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

#include "dxmt_texture.hpp"
#include "config/config.hpp"
#include "dxmt_buffer_pool.hpp"
#include "log/log.hpp"
#include "dxmt_residency.hpp"
#include "wsi_platform.hpp"
#include <atomic>
#include <cassert>

namespace dxmt {

namespace {

bool
PoolLinearTextureBuffers() {
  static const bool enabled = Config::getInstance().getOption<bool>("dxmt.poolLinearTextureBuffers", true);
  return enabled;
}

} // namespace

std::atomic_uint64_t global_texture_seq = {0};

uint64_t
EstimateTextureBytes(const WMTTextureInfo &info) {
  if ((info.options & 0xf0u) == WMTResourceStorageModeMemoryless)
    return 0;

  uint32_t fmt = ORIGINAL_FORMAT(info.pixel_format);
  bool is_bc = false;
  uint64_t unit_bytes = 4;
  switch (fmt) {
  case WMTPixelFormatInvalid:
    return 0;
  case WMTPixelFormatA8Unorm:
  case WMTPixelFormatR8Unorm:
  case WMTPixelFormatR8Unorm_sRGB:
  case WMTPixelFormatR8Snorm:
  case WMTPixelFormatR8Uint:
  case WMTPixelFormatR8Sint:
  case WMTPixelFormatStencil8:
    unit_bytes = 1;
    break;
  case WMTPixelFormatR16Unorm:
  case WMTPixelFormatR16Snorm:
  case WMTPixelFormatR16Uint:
  case WMTPixelFormatR16Sint:
  case WMTPixelFormatR16Float:
  case WMTPixelFormatRG8Unorm:
  case WMTPixelFormatRG8Unorm_sRGB:
  case WMTPixelFormatRG8Snorm:
  case WMTPixelFormatRG8Uint:
  case WMTPixelFormatRG8Sint:
  case WMTPixelFormatB5G6R5Unorm:
  case WMTPixelFormatA1BGR5Unorm:
  case WMTPixelFormatABGR4Unorm:
  case WMTPixelFormatBGR5A1Unorm:
  case WMTPixelFormatDepth16Unorm:
    unit_bytes = 2;
    break;
  case WMTPixelFormatR32Uint:
  case WMTPixelFormatR32Sint:
  case WMTPixelFormatR32Float:
  case WMTPixelFormatRG16Unorm:
  case WMTPixelFormatRG16Snorm:
  case WMTPixelFormatRG16Uint:
  case WMTPixelFormatRG16Sint:
  case WMTPixelFormatRG16Float:
  case WMTPixelFormatRGBA8Unorm:
  case WMTPixelFormatRGBA8Unorm_sRGB:
  case WMTPixelFormatRGBA8Snorm:
  case WMTPixelFormatRGBA8Uint:
  case WMTPixelFormatRGBA8Sint:
  case WMTPixelFormatBGRA8Unorm:
  case WMTPixelFormatBGRA8Unorm_sRGB:
  case WMTPixelFormatRGB10A2Unorm:
  case WMTPixelFormatRGB10A2Uint:
  case WMTPixelFormatRG11B10Float:
  case WMTPixelFormatRGB9E5Float:
  case WMTPixelFormatBGR10A2Unorm:
  case WMTPixelFormatBGR10_XR:
  case WMTPixelFormatBGR10_XR_sRGB:
  case WMTPixelFormatGBGR422:
  case WMTPixelFormatBGRG422:
  case WMTPixelFormatDepth32Float:
  case WMTPixelFormatDepth24Unorm_Stencil8:
  case WMTPixelFormatX24_Stencil8:
    unit_bytes = 4;
    break;
  case WMTPixelFormatRG32Uint:
  case WMTPixelFormatRG32Sint:
  case WMTPixelFormatRG32Float:
  case WMTPixelFormatRGBA16Unorm:
  case WMTPixelFormatRGBA16Snorm:
  case WMTPixelFormatRGBA16Uint:
  case WMTPixelFormatRGBA16Sint:
  case WMTPixelFormatRGBA16Float:
  case WMTPixelFormatBGRA10_XR:
  case WMTPixelFormatBGRA10_XR_sRGB:
  case WMTPixelFormatDepth32Float_Stencil8:
  case WMTPixelFormatX32_Stencil8:
    unit_bytes = 8;
    break;
  case WMTPixelFormatRGBA32Uint:
  case WMTPixelFormatRGBA32Sint:
  case WMTPixelFormatRGBA32Float:
    unit_bytes = 16;
    break;
  case WMTPixelFormatBC1_RGBA:
  case WMTPixelFormatBC1_RGBA_sRGB:
  case WMTPixelFormatBC4_RUnorm:
  case WMTPixelFormatBC4_RSnorm:
    is_bc = true;
    unit_bytes = 8;
    break;
  case WMTPixelFormatBC2_RGBA:
  case WMTPixelFormatBC2_RGBA_sRGB:
  case WMTPixelFormatBC3_RGBA:
  case WMTPixelFormatBC3_RGBA_sRGB:
  case WMTPixelFormatBC5_RGUnorm:
  case WMTPixelFormatBC5_RGSnorm:
  case WMTPixelFormatBC6H_RGBFloat:
  case WMTPixelFormatBC6H_RGBUfloat:
  case WMTPixelFormatBC7_RGBAUnorm:
  case WMTPixelFormatBC7_RGBAUnorm_sRGB:
    is_bc = true;
    unit_bytes = 16;
    break;
  default:
    unit_bytes = 4;
    break;
  }

  uint64_t width = std::max<uint64_t>(1, info.width);
  uint64_t height = std::max<uint64_t>(1, info.height);
  uint64_t depth = std::max<uint64_t>(1, info.depth);
  uint32_t mips = std::max<uint32_t>(1, info.mipmap_level_count);
  uint64_t slices = std::max<uint64_t>(1, info.array_length);
  if (info.type == WMTTextureTypeCube || info.type == WMTTextureTypeCubeArray)
    slices *= 6;
  uint64_t samples = std::max<uint64_t>(1, info.sample_count);

  uint64_t total_per_slice = 0;
  for (uint32_t mip = 0; mip < mips; ++mip) {
    uint64_t mw = std::max<uint64_t>(1, width >> mip);
    uint64_t mh = std::max<uint64_t>(1, height >> mip);
    uint64_t md = std::max<uint64_t>(1, depth >> mip);
    uint64_t slice_bytes = is_bc ? ((mw + 3) / 4) * ((mh + 3) / 4) * unit_bytes : mw * mh * unit_bytes;
    total_per_slice += slice_bytes * md;
  }
  return total_per_slice * slices * samples;
}

void
TextureView::incRef() {
  refcount_.fetch_add(1u, std::memory_order_relaxed);
};

void
TextureView::decRef() {
  if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u) {
    std::atomic_thread_fence(std::memory_order_acquire);
    delete this;
  }
};

TextureView::TextureView(TextureAllocation *allocation) :
    texture(allocation->texture()),
    gpuResourceID(allocation->gpuResourceID),
    allocation(allocation),
    key(allocation->descriptor->fullView) {}

TextureView::TextureView(TextureAllocation *allocation, unsigned index, TextureViewDescriptor descriptor) :
    gpuResourceID(0),
    allocation(allocation),
    key(descriptor, index, allocation->descriptor->miplevelCount()) {
  if (unlikely(
          allocation->descriptor->defersPixelFormatView() &&
          !(allocation->usage() & WMTTextureUsagePixelFormatView) &&
          TextureViewNeedsPixelFormatView(allocation->descriptor->pixelFormat(), descriptor.format)
      )) {
    // Deferred pixel-format-view texture: prepareAllocationViews() pre-creates all view slots eagerly;
    // leave this slot null on unpromoted allocations without logging until/unless actually bound.
    return;
  }
  auto parent = allocation->texture();
  texture = parent.newTextureView(
      descriptor.format, descriptor.type, descriptor.firstMiplevel, descriptor.miplevelCount,
      descriptor.firstArraySlice, descriptor.arraySize,
      {WMTTextureSwizzleRed, WMTTextureSwizzleGreen, WMTTextureSwizzleBlue, WMTTextureSwizzleAlpha}, gpuResourceID
  );
}

TextureAllocation::TextureAllocation(
    Texture *descriptor, WMT::Device device, WMT::Reference<WMT::Buffer> &&buffer, void *mapped_buffer,
    unsigned offset, uint64_t buffer_gpu_address, uint64_t buffer_length, uint64_t buffer_options,
    void *placed_buffer, bool external_buffer, const WMTTextureInfo &info, unsigned bytes_per_row,
    Flags<TextureAllocationFlag> flags
) :
    descriptor(descriptor),
    mappedMemory(mapped_buffer),
    buffer_(std::move(buffer)),
    device_(device),
    buffer_length_(buffer_length),
    buffer_options_(buffer_options),
    buffer_gpu_address_(buffer_gpu_address),
    placed_buffer_(placed_buffer),
    external_buffer_(external_buffer),
    flags_(flags),
    estimated_bytes_(buffer_length),
    usage_(info.usage) {
  if (flags_.test(TextureAllocationFlag::TransientUpload))
    setResidencyHint(ResidencyHint::TransientUpload);
  auto info_copy = info;
  obj_ = buffer_.newTexture(info_copy, offset, bytes_per_row);

  gpuResourceID = info_copy.gpu_resource_id;
  machPort = 0;
  fenceTrackers.resize(
      flags.test(TextureAllocationFlag::ShaderReadonly) ? 1 : descriptor->arrayLength() * descriptor->miplevelCount()
  );
  if (!flags.test(TextureAllocationFlag::GpuReadonly) && !flags.test(TextureAllocationFlag::ShaderReadonly))
    pendingStores.resize(fenceTrackers.size());
};

TextureAllocation::TextureAllocation(
    Texture *descriptor, WMT::Reference<WMT::Texture> &&texture, const WMTTextureInfo &textureDescriptor,
    Flags<TextureAllocationFlag> flags
) :
    descriptor(descriptor),
    obj_(std::move(texture)),
    flags_(flags),
    estimated_bytes_(EstimateTextureBytes(textureDescriptor)),
    usage_(textureDescriptor.usage) {
  if (flags_.test(TextureAllocationFlag::TransientUpload))
    setResidencyHint(ResidencyHint::TransientUpload);
  mappedMemory = nullptr;
  gpuResourceID = textureDescriptor.gpu_resource_id;
  machPort = textureDescriptor.mach_port;
  fenceTrackers.resize(
      flags.test(TextureAllocationFlag::ShaderReadonly) ? 1 : descriptor->arrayLength() * descriptor->miplevelCount()
  );
  if (!flags.test(TextureAllocationFlag::GpuReadonly) && !flags.test(TextureAllocationFlag::ShaderReadonly))
    pendingStores.resize(fenceTrackers.size());
};

void
TextureAllocation::free(){
  cached_view_.clear();
  if (!external_buffer_ && buffer_ && device_ &&
      LinearTextureBufferPoolable(flags_, placed_buffer_ != nullptr, PoolLinearTextureBuffers())) {
    obj_ = nullptr;
    auto [residency_set, residency_object, residency_bytes] = takeResidency();
    GlobalBufferPool().release(
        device_.handle, buffer_length_, buffer_options_, std::move(buffer_), buffer_gpu_address_, mappedMemory,
        std::move(residency_set), residency_object, residency_bytes
    );
  } else {
    releaseResidency();
    obj_ = nullptr;
  }
#ifdef __i386__
  if (placed_buffer_) {
    buffer_ = nullptr;
    wsi::aligned_free(placed_buffer_);
    placed_buffer_ = nullptr;
  }
#endif
  delete this;
};

static bool
matchesViewDescriptor(const TextureViewDescriptor &a, const TextureViewDescriptor &b) {
  return a.format == b.format && a.type == b.type && a.firstMiplevel == b.firstMiplevel &&
         a.miplevelCount == b.miplevelCount && a.firstArraySlice == b.firstArraySlice && a.arraySize == b.arraySize;
}

void
Texture::prepareAllocationViews(TextureAllocation *allocation) {
  if (allocation->version_ < 1) {
    allocation->cached_view_.push_back(new TextureView(allocation));
    allocation->version_ = 1;
  }
  std::shared_lock<dxmt::shared_mutex> lock(mutex_);
  const uint32_t target_version = version_.load(std::memory_order_acquire);
  for (unsigned version = allocation->version_; version < target_version; version++) {
    allocation->cached_view_.push_back(new TextureView(allocation, version, viewDescriptors_[version]));
  }
  allocation->version_ = target_version;
}

TextureViewKey
Texture::createView(TextureViewDescriptor const &descriptor) {
  if (likely(matchesViewDescriptor(full_view_desc_, descriptor)))
    return fullView;
  {
    std::shared_lock<dxmt::shared_mutex> lock(mutex_);
    const uint32_t count = version_.load(std::memory_order_acquire);
    for (unsigned i = 1; i < count; i++) {
      if (matchesViewDescriptor(viewDescriptors_[i], descriptor))
        return TextureViewKey(descriptor, i, info_.mipmap_level_count);
    }
  }
  std::unique_lock<dxmt::shared_mutex> lock(mutex_);
  const uint32_t count = version_.load(std::memory_order_relaxed);
  unsigned i = 1;
  for (; i < count; i++) {
    if (matchesViewDescriptor(viewDescriptors_[i], descriptor))
      return TextureViewKey(descriptor, i, info_.mipmap_level_count);
  }
  viewDescriptors_.push_back(descriptor);
  version_.store(count + 1, std::memory_order_release);
  if (unlikely(defer_pixel_format_view_))
    requirePixelFormatView(descriptor.format);
  return TextureViewKey(descriptor, i, info_.mipmap_level_count);
}

void
Texture::requirePixelFormatView(WMTPixelFormat format) {
  if (likely(!defer_pixel_format_view_))
    return;
  if (!TextureViewNeedsPixelFormatView(info_.pixel_format, format))
    return;
  uint8_t expected = kPixelFormatViewNone;
  pixel_format_view_state_.compare_exchange_strong(expected, kPixelFormatViewPending, std::memory_order_acq_rel);
}

Texture::Texture(const WMTTextureInfo &descriptor, WMT::Device device) :
    info_(descriptor),
    device_(device) {

  full_view_desc_ = {
      .format = ORIGINAL_FORMAT(info_.pixel_format),
      .type = info_.type,
      .firstMiplevel = 0,
      .miplevelCount = info_.mipmap_level_count,
      .firstArraySlice = 0,
      .arraySize = arrayLength(),
  };
  viewDescriptors_.push_back(full_view_desc_);
  version_.store(1, std::memory_order_release);
  fullView = TextureViewKey(full_view_desc_, 0, info_.mipmap_level_count);
}

Texture::Texture(
    unsigned bytes_per_image, unsigned bytes_per_row, const WMTTextureInfo &descriptor, WMT::Device device
) :
    info_(descriptor),
    bytes_per_image_(bytes_per_image),
    bytes_per_row_(bytes_per_row),
    device_(device) {

  assert(info_.type == WMTTextureType2D);
  assert(info_.mipmap_level_count == 1);
  assert(info_.array_length == 1);

  full_view_desc_ = {
      .format = ORIGINAL_FORMAT(info_.pixel_format),
      .type = info_.type,
      .firstMiplevel = 0,
      .miplevelCount = 1,
      .firstArraySlice = 0,
      .arraySize = 1,
  };
  viewDescriptors_.push_back(full_view_desc_);
  version_.store(1, std::memory_order_release);
  fullView = TextureViewKey(full_view_desc_, 0, info_.mipmap_level_count);
}

Rc<TextureAllocation>
Texture::allocate(Flags<TextureAllocationFlag> flags) {
  WMTResourceOptions options = WMTResourceHazardTrackingModeUntracked;
  WMTTextureInfo info = info_; // copy
  info.mach_port = 0;
  if (flags.test(TextureAllocationFlag::PixelFormatView)) {
    info.usage = WMTTextureUsage(info.usage | WMTTextureUsagePixelFormatView);
  }
  if (flags.test(TextureAllocationFlag::CpuWriteCombined)) {
    options |= WMTResourceOptionCPUCacheModeWriteCombined;
  }
  if (flags.test(TextureAllocationFlag::CpuInvisible)) {
    options |= WMTResourceStorageModePrivate;
  }
  if (flags.test(TextureAllocationFlag::GpuManaged)) {
    options |= WMTResourceStorageModeManaged;
  }
  info.options = options;
  if (bytes_per_image_) {
    WMTBufferInfo buffer_info;
    buffer_info.length = bytes_per_image_;
    buffer_info.options = options;
    buffer_info.memory.set(nullptr);
    void *placed_buffer = nullptr;
#ifdef __i386__
    placed_buffer = wsi::aligned_malloc(bytes_per_image_, DXMT_PAGE_SIZE);
    buffer_info.memory.set(placed_buffer);
#endif
    WMT::Reference<WMT::Buffer> buffer;
    uint64_t gpu_address = 0;
    void *mapped = nullptr;
    uint64_t buffer_length = buffer_info.length;
    Rc<ResidencySetTracker> residency_set;
    WMT::Allocation residency_object;
    uint64_t residency_bytes = 0;
    bool poolable = LinearTextureBufferPoolable(flags, placed_buffer != nullptr, PoolLinearTextureBuffers());
    if (!poolable ||
        !GlobalBufferPool().acquire(
            device_.handle, buffer_info.length, buffer_info.options, buffer, gpu_address, mapped, residency_set,
            residency_object, &residency_bytes, !flags.test(TextureAllocationFlag::NoZeroInit), &buffer_length
        )) {
      buffer = device_.newBuffer(buffer_info);
      gpu_address = buffer_info.gpu_address;
      mapped = buffer_info.memory.get_accessible_or_null();
    }
    auto *allocation = new TextureAllocation(
        this, device_, std::move(buffer), mapped, 0, gpu_address, buffer_length, buffer_info.options,
        placed_buffer, false, info, bytes_per_row_, flags
    );
    if (residency_set.ptr()) {
      if (allocation->residencyHint() == ResidencyHint::TransientUpload)
        residency_set->remove(residency_object, residency_bytes);
      else
        allocation->initResidency(std::move(residency_set), residency_object, residency_bytes);
    }
    return allocation;
  }
  auto texture = flags.test(TextureAllocationFlag::Shared) ? device_.newSharedTexture(info) : device_.newTexture(info);
  return new TextureAllocation(this, std::move(texture), info, flags);
}

Rc<TextureAllocation>
Texture::allocateFromBuffer(
    WMT::Reference<WMT::Buffer> &&buffer, void *mapped, unsigned offset, Flags<TextureAllocationFlag> flags
) {
  assert(bytes_per_image_ && "allocateFromBuffer requires the linear-texture ctor");
  WMTTextureInfo info = info_; // copy
  info.mach_port = 0;
  info.options = WMTResourceHazardTrackingModeUntracked; // StorageModeShared
  return new TextureAllocation(
      this, device_, std::move(buffer), mapped, offset, 0, bytes_per_image_, info.options, nullptr, true, info,
      bytes_per_row_, flags
  );
}

Rc<TextureAllocation>
Texture::allocateIOSurface(
    Flags<TextureAllocationFlag> flags, uint32_t iosurface_pixel_format, uint32_t bytes_per_element,
    uint32_t import_mach_port, uint32_t &out_iosurface_id, uint64_t &out_stride, uint64_t &out_alloc_size
) {
  WMTTextureInfo info = info_;
  info.mach_port = 0;
  info.options = WMTResourceHazardTrackingModeUntracked; // StorageModeShared
  auto tex = device_.newIOSurfaceTexture(
      info, iosurface_pixel_format, bytes_per_element, import_mach_port, &out_iosurface_id, &out_stride, &out_alloc_size
  );
  if (!tex)
    return {};
  return new TextureAllocation(this, std::move(tex), info, flags);
}

Rc<TextureAllocation>
Texture::allocate(Flags<TextureAllocationFlag> flags, WMT::Heap heap, uint64_t heap_offset) {
  WMTResourceOptions options = WMTResourceHazardTrackingModeUntracked;
  WMTTextureInfo info = info_; // copy
  info.mach_port = 0;
  if (flags.test(TextureAllocationFlag::CpuWriteCombined)) {
    options |= WMTResourceOptionCPUCacheModeWriteCombined;
  }
  if (flags.test(TextureAllocationFlag::CpuInvisible)) {
    options |= WMTResourceStorageModePrivate;
  }
  if (flags.test(TextureAllocationFlag::GpuManaged)) {
    options |= WMTResourceStorageModeManaged;
  }
  if (flags.test(TextureAllocationFlag::PixelFormatView)) {
    info.usage = WMTTextureUsage(info.usage | WMTTextureUsagePixelFormatView);
  }
  info.options = options;
  flags.set(TextureAllocationFlag::AllocatedOnHeap);
  return new TextureAllocation(this, heap.newTexture(info, heap_offset), info, flags);
}

Rc<TextureAllocation>
Texture::import(mach_port_t mach_port) {
  Flags<TextureAllocationFlag> flags;
  WMTTextureInfo info;
  info.mach_port = mach_port;
  auto texture = device_.newSharedTexture(info);
  // now allocation's info is populated
  // and we may check if it is consistent with texture's info (it should be)
  if (texture) {
    // doing some unnecessary checks for the sake of completeness
    if (info.options & WMTResourceStorageModeManaged) // should be always false
      flags.set(TextureAllocationFlag::GpuManaged);
    if (info.options & WMTResourceStorageModePrivate) // should be always true
      flags.set(TextureAllocationFlag::GpuPrivate);
    if (info.options & WMTResourceHazardTrackingModeUntracked)
      flags.set(TextureAllocationFlag::NoTracking);
    if ((info.usage & (WMTTextureUsageShaderWrite | WMTTextureUsageRenderTarget)) == 0)
      flags.set(TextureAllocationFlag::ShaderReadonly);
    flags.set(TextureAllocationFlag::Shared);
    return new TextureAllocation(this, std::move(texture), info, flags);
  }
  assert(texture && "failed to import shared texture");
  return nullptr;
}

TextureView &
Texture::viewSlow(TextureViewKey key, TextureAllocation *allocation) {
  prepareAllocationViews(allocation);
  auto &v = *allocation->cached_view_[key.index];
  if (unlikely(!v.texture && defer_pixel_format_view_ && !(allocation->usage() & WMTTextureUsagePixelFormatView))) {
    reportUnpromotedPixelFormatView();
  }
  return v;
}

void
Texture::reportUnpromotedPixelFormatView() {
  static std::atomic<bool> reported = false;
  if (!reported.exchange(true))
    ERR("Texture::view: format-reinterpreting view used before pixel-format-view promotion");
}

TextureViewKey Texture::checkViewUseArraySlow(TextureViewKey key, bool isArray) {
  std::shared_lock<dxmt::shared_mutex> shared_lock(mutex_);
  auto view = viewDescriptors_[key.index];
  shared_lock = {};
  static constexpr uint32_t ARRAY_TYPE_MASK = 0b0101001010;
  if (unlikely(bool((1 << uint32_t(view.type)) & ARRAY_TYPE_MASK) != isArray)) {
    // TODO: this process can be cached
    auto new_view_desc = view;
    switch (view.type) {
    case WMTTextureType1D:
      new_view_desc.type = WMTTextureType1DArray;
      new_view_desc.arraySize = 1;
      break;
    case WMTTextureType1DArray:
      new_view_desc.type = WMTTextureType1D;
      new_view_desc.arraySize = 1;
      break;
    case WMTTextureType2D:
      new_view_desc.type = WMTTextureType2DArray;
      new_view_desc.arraySize = 1;
      break;
    case WMTTextureType2DArray:
      new_view_desc.type = WMTTextureType2D;
      new_view_desc.arraySize = 1;
      break;
    case WMTTextureType2DMultisample:
      new_view_desc.type = WMTTextureType2DMultisampleArray;
      new_view_desc.arraySize = 1;
      break;
    case WMTTextureType2DMultisampleArray:
      new_view_desc.type = WMTTextureType2DMultisample;
      new_view_desc.arraySize = 1;
      break;
    case WMTTextureTypeCube:
      new_view_desc.type = WMTTextureTypeCubeArray;
      new_view_desc.arraySize = 6;
      break;
    case WMTTextureTypeCubeArray:
      new_view_desc.type = WMTTextureTypeCube;
      new_view_desc.arraySize = 6;
      break;
    default:
      return key; // should be unreachable
    }
    return createView(new_view_desc);
  }
  return key;
}

TextureViewKey Texture::checkViewUseFormat(TextureViewKey key, WMTPixelFormat format) {
  std::shared_lock<dxmt::shared_mutex> shared_lock(mutex_);
  auto view = viewDescriptors_[key.index];
  shared_lock = {};
  if (unlikely(view.format != format)) {
    auto new_view_desc = view;
    new_view_desc.format = format;
    return createView(new_view_desc);
  }
  return key;
}

Rc<TextureAllocation>
Texture::rename(Rc<TextureAllocation> &&newAllocation) {
  Rc<TextureAllocation> old = std::move(current_);
  current_ = std::move(newAllocation);
  return old;
}

void Texture::incRef(){
  refcount_.fetch_add(1u, std::memory_order_relaxed);
};

void Texture::decRef(){
  if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u) {
    std::atomic_thread_fence(std::memory_order_acquire);
    delete this;
  }
};

RenamableTexturePool::RenamableTexturePool(
    Texture *texture, size_t capacity, Flags<TextureAllocationFlag> allocation_flags
) :
    texture_(texture),
    allocations_(capacity, nullptr),
    last_used_frame_(capacity, 0),
    allocation_flags_(allocation_flags),
    capacity_(capacity) {}

void
RenamableTexturePool::incRef() {
  refcount_.fetch_add(1u, std::memory_order_relaxed);
};

void
RenamableTexturePool::decRef() {
  if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u) {
    std::atomic_thread_fence(std::memory_order_acquire);
    delete this;
  }
};

Rc<TextureAllocation>
RenamableTexturePool::getNext(uint64_t frame) {
  constexpr uint64_t kIdleTrimFrames = 120;
  if (frame > last_frame_) {
    for (unsigned i = 1; i < capacity_; ++i) {
      if (allocations_[i].ptr() && frame > last_used_frame_[i] &&
          (frame - last_used_frame_[i]) > kIdleTrimFrames) {
        allocations_[i] = nullptr;
        last_used_frame_[i] = 0;
      }
    }
    last_frame_ = frame;
    current_index_ = 0;
  }
  auto current_index = current_index_++ % capacity_;
  if (!allocations_[current_index].ptr())
    allocations_[current_index] = texture_->allocate(allocation_flags_);
  last_used_frame_[current_index] = frame;
  return allocations_[current_index];
}

} // namespace dxmt