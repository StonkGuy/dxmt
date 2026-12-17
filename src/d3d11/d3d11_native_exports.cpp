#ifndef _WIN32

#include "../dxmt-native/dxmt_native.h"
#include "d3d11_device.hpp"
#include "d3d11_fence.hpp"
#include "d3d11_resource.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>

using namespace dxmt;

namespace {

uint64_t
GetDeviceMaxTextureBufferAlignment(WMT::Device mtl) {
  static std::atomic<obj_handle_t> cached_dev{NULL_OBJECT_HANDLE};
  static std::atomic<uint64_t> cached_align{0};
  const obj_handle_t handle = mtl.handle;
  if (handle == NULL_OBJECT_HANDLE)
    return 16ull;
  if (cached_dev.load(std::memory_order_acquire) == handle)
    return cached_align.load(std::memory_order_relaxed);

  static dxmt::mutex cache_mutex;
  static std::unordered_map<obj_handle_t, uint64_t> cache_map;
  std::lock_guard<dxmt::mutex> lock(cache_mutex);
  auto it = cache_map.find(handle);
  if (it != cache_map.end())
    return it->second;

  uint64_t align_req = std::max<uint64_t>({
      mtl.minimumTextureBufferAlignmentForPixelFormat(WMTPixelFormatR8Uint),
      mtl.minimumTextureBufferAlignmentForPixelFormat(WMTPixelFormatR16Uint),
      mtl.minimumTextureBufferAlignmentForPixelFormat(WMTPixelFormatR32Uint),
      mtl.minimumTextureBufferAlignmentForPixelFormat(WMTPixelFormatRG32Uint),
      mtl.minimumTextureBufferAlignmentForPixelFormat(WMTPixelFormatRGBA32Float),
      16ull,
  });
  cache_map.emplace(handle, align_req);
  if (cached_dev.load(std::memory_order_relaxed) == NULL_OBJECT_HANDLE) {
    cached_align.store(align_req, std::memory_order_relaxed);
    cached_dev.store(handle, std::memory_order_release);
  }
  return align_req;
}

} // namespace

extern "C" {

uint32_t
dxmt_texture_iosurface_id(void *texture) {
  if (!texture)
    return 0;
  Com<ID3D11Texture2D> tex2d;
  if (FAILED(static_cast<IUnknown *>(texture)->QueryInterface(IID_PPV_ARGS(&tex2d))) || !tex2d)
    return 0;
  auto tex = GetResourceCommon(tex2d.ptr())->texture();
  if (!tex)
    return 0;
  auto *alloc = tex->current();
  if (!alloc || !alloc->texture())
    return 0;
  return alloc->texture().iosurfaceID();
}

uint32_t
dxmt_texture_create_iosurface_mach_port(void *texture) {
  if (!texture)
    return 0;
  Com<ID3D11Texture2D> tex2d;
  if (FAILED(static_cast<IUnknown *>(texture)->QueryInterface(IID_PPV_ARGS(&tex2d))) || !tex2d)
    return 0;
  auto tex = GetResourceCommon(tex2d.ptr())->texture();
  if (!tex)
    return 0;
  auto *alloc = tex->current();
  if (!alloc || !alloc->texture())
    return 0;
  return static_cast<uint32_t>(alloc->texture().createIOSurfaceMachPort());
}

uint32_t
dxmt_fence_create_shared_event_mach_port(void *fence) {
  if (!fence)
    return 0;
  Com<ID3D11Fence> f;
  if (FAILED(static_cast<IUnknown *>(fence)->QueryInterface(IID_PPV_ARGS(&f))) || !f)
    return 0;
  auto *mtl_fence = static_cast<MTLD3D11Fence *>(f.ptr());
  if (!mtl_fence->event)
    return 0;
  return static_cast<uint32_t>(mtl_fence->event.createMachPort());
}

int32_t
dxmt_buffer_import_shm(void *device, void *resource, int fd, uint64_t offset, uint64_t size) {
  if (!device || !resource || fd < 0 || size == 0)
    return E_INVALIDARG;

  Com<ID3D11Device> dev11;
  if (FAILED(static_cast<IUnknown *>(device)->QueryInterface(IID_PPV_ARGS(&dev11))) || !dev11)
    return E_INVALIDARG;
  auto *mtl_dev = static_cast<MTLD3D11Device *>(dev11.ptr());

  Com<ID3D11Buffer> buf11;
  if (FAILED(static_cast<IUnknown *>(resource)->QueryInterface(IID_PPV_ARGS(&buf11))) || !buf11)
    return E_INVALIDARG;
  auto *common = GetResourceCommon(buf11.ptr());
  auto buffer = common->buffer();
  if (!buffer || size < buffer->length())
    return E_INVALIDARG;

  D3D11_BUFFER_DESC desc{};
  buf11->GetDesc(&desc);

  int page_sz = getpagesize();
  if (page_sz <= 0)
    return E_FAIL;
  const uint64_t page = static_cast<uint64_t>(page_sz);
  const uint64_t map_floor = offset & ~(page - 1);
  const uint64_t delta = offset - map_floor;

  if (desc.BindFlags & (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS)) {
    uint64_t align_req = GetDeviceMaxTextureBufferAlignment(mtl_dev->GetMTLDevice());
    if ((delta % align_req) != 0)
      return E_INVALIDARG;
  }

  const uint64_t effective_size = std::max<uint64_t>(size, 256ull);
  if (effective_size > UINT64_MAX - delta)
    return E_INVALIDARG;
  const uint64_t span = delta + effective_size;
  if (span > UINT64_MAX - (page - 1))
    return E_INVALIDARG;
  const uint64_t mapped_size = (span + page - 1) & ~(page - 1);
  if (map_floor > UINT64_MAX - mapped_size)
    return E_INVALIDARG;

  struct stat st {};
  if (fstat(fd, &st) != 0 || st.st_size < 0 || static_cast<uint64_t>(st.st_size) < map_floor + mapped_size)
    return E_INVALIDARG;

  void *mapped = mmap(nullptr, mapped_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, static_cast<off_t>(map_floor));
  if (mapped == MAP_FAILED)
    return E_FAIL;

  WMTBufferInfo binfo{};
  binfo.length = mapped_size;
  binfo.options = WMTResourceHazardTrackingModeUntracked;
  binfo.memory.set(mapped);

  auto mtl_buf = mtl_dev->GetMTLDevice().newBufferMapped(binfo);
  if (!mtl_buf) {
    munmap(mapped, mapped_size);
    return E_FAIL;
  }

  Flags<BufferAllocationFlag> flags;
  flags.set(BufferAllocationFlag::ExternalShm);
  if (desc.Usage == D3D11_USAGE_IMMUTABLE)
    flags.set(BufferAllocationFlag::GpuReadonly);

  auto alloc = buffer->allocateFromBuffer(
      std::move(mtl_buf), binfo, static_cast<uint8_t *>(mapped) + delta, delta, flags
  );
  if (!alloc)
    return E_FAIL;

  return mtl_dev->GetImmediateContextPrivate()->ImportBufferShm(buf11.ptr(), std::move(alloc));
}

} // extern "C"

#endif /* !_WIN32 */
