#ifndef _WIN32

#include "d3d11_texture_shared_native.hpp"
#include "d3d11_resource.hpp"
#include "dxmt_format.hpp"
#include "util_env.hpp"

#include <cstdint>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dxmt {

static uint64_t
page_align(uint64_t n) {
  const uint64_t page = (uint64_t)getpagesize();
  return (n + page - 1) & ~(page - 1);
}

/* Anonymous shm: exclusively-created then immediately unlinked, so the fd is
 * the only name. */
static int
anon_shm_file(uint64_t size) {
  for (int attempt = 0; attempt < 64; attempt++) {
    /* macOS PSHMNAMLEN caps shm names at 31 chars. */
    char name[32];
    snprintf(name, sizeof(name), "/dxmt-%x-%08x", getpid(), arc4random());
    int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) {
      if (errno == EEXIST)
        continue;
      return -1;
    }
    shm_unlink(name);
    if (ftruncate(fd, (off_t)size) != 0) {
      close(fd);
      return -1;
    }
    int fdflags = fcntl(fd, F_GETFD);
    if (fdflags >= 0)
      fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC);
    return fd;
  }
  return -1;
}

HRESULT
AllocateShmLinearTexture2D(
    MTLD3D11Device *pDevice, const D3D11_TEXTURE2D_DESC1 &finalDesc, const WMTTextureInfo &info, int import_fd,
    uint64_t import_stride, uint64_t import_size, uint64_t import_offset, Rc<Texture> &out_texture,
    Rc<TextureAllocation> &out_allocation, shm_texture_pod &out_pod
) {
  /* Metal linear (buffer-backed) textures: 2D, single subresource, no
   * compressed/depth formats, no MSAA.  Real shared-texture traffic is
   * BGRA8-family render targets, which all fit. */
  if (finalDesc.MipLevels != 1 || finalDesc.ArraySize != 1 || finalDesc.SampleDesc.Count > 1 ||
      (finalDesc.MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE)) {
    ERR("shm texture: unsupported layout (mips=", finalDesc.MipLevels, " array=", finalDesc.ArraySize,
        " samples=", finalDesc.SampleDesc.Count, ")");
    return E_FAIL;
  }

  MTL_DXGI_FORMAT_DESC format_desc;
  if (FAILED(MTLQueryDXGIFormat(pDevice->GetMTLDevice(), finalDesc.Format, format_desc)) ||
      format_desc.PixelFormat == WMTPixelFormatInvalid || format_desc.BytesPerTexel == 0 ||
      (format_desc.Flag & (MTL_DXGI_FORMAT_BC | MTL_DXGI_FORMAT_DEPTH_PLANER | MTL_DXGI_FORMAT_STENCIL_PLANER))) {
    ERR("shm texture: format ", finalDesc.Format, " cannot back a linear texture");
    return E_FAIL;
  }

  uint64_t stride, logical_size;
  if (import_fd >= 0) {
    /* Consumer: the producer's layout is the contract; never recompute.
     * Every descriptor field is untrusted: validate without overflowing
     * (stride * Height can wrap in 64 bits) and within the unsigned range
     * the Texture constructor truncates to. */
    stride = import_stride;
    logical_size = import_size;
    if (!stride || !finalDesc.Height || stride > UINT32_MAX || logical_size > UINT32_MAX ||
        stride < (uint64_t)finalDesc.Width * format_desc.BytesPerTexel ||
        logical_size / stride < finalDesc.Height) {
      ERR("shm texture: import descriptor stride/size inconsistent");
      return E_INVALIDARG;
    }
  } else {
    uint32_t bytes_per_row, bytes_per_image, bytes_per_slice;
    if (FAILED(GetLinearTextureLayout(pDevice, finalDesc, 0, bytes_per_row, bytes_per_image, bytes_per_slice, true))) {
      ERR("shm texture: no linear layout for format ", finalDesc.Format);
      return E_FAIL;
    }
    stride = bytes_per_row;
    logical_size = bytes_per_image;
  }

  /* The surface may start part-way into the object (a texture placed in a
   * shared heap); mmap needs a page-aligned file offset, so map from the page
   * floor and place the texture at the delta inside the buffer. */
  const uint64_t offset = import_fd >= 0 ? import_offset : 0;
  const uint64_t map_floor = offset & ~(page_align(1) - 1);
  const uint64_t delta = offset - map_floor;
  if (delta > UINT32_MAX || logical_size > UINT64_MAX - delta) {
    ERR("shm texture: import offset out of range");
    return E_INVALIDARG;
  }
  const uint64_t mapped_size = page_align(delta + logical_size);

  int fd = import_fd >= 0 ? import_fd : anon_shm_file(mapped_size);
  if (fd < 0) {
    ERR("shm texture: shm_open failed: ", errno);
    return E_FAIL;
  }

  if (import_fd >= 0) {
    /* Accessing pages past the shm object's actual size raises SIGBUS, so
     * the mapping must be backed in full. */
    struct stat st;
    if (fstat(fd, &st) != 0 || (uint64_t)st.st_size < map_floor + mapped_size) {
      ERR("shm texture: shm object smaller than descriptor size");
      return E_INVALIDARG;
    }
  }

  void *mapped = mmap(nullptr, mapped_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)map_floor);
  if (mapped == MAP_FAILED) {
    ERR("shm texture: mmap failed: ", errno);
    if (import_fd < 0)
      close(fd);
    return E_FAIL;
  }

  /* Buffer over the mapping; its deallocator munmaps, so the memory lives
   * exactly as long as the last Metal reference (in-flight command buffers
   * included). */
  WMTBufferInfo buffer_info;
  buffer_info.length = mapped_size;
  buffer_info.options = WMTResourceHazardTrackingModeUntracked; /* StorageModeShared */
  buffer_info.memory.set(mapped);
  buffer_info.gpu_address = 0;
  auto buffer = pDevice->GetMTLDevice().newBufferMapped(buffer_info);
  if (!buffer) {
    ERR("shm texture: newBufferWithBytesNoCopy failed");
    munmap(mapped, mapped_size);
    if (import_fd < 0)
      close(fd);
    return E_FAIL;
  }

  WMTTextureInfo linear_info = info;
  linear_info.mach_port = 0;
  linear_info.options = WMTResourceHazardTrackingModeUntracked;

  Flags<TextureAllocationFlag> flags;
  flags.set(TextureAllocationFlag::Shared);
  if (finalDesc.Usage == D3D11_USAGE_IMMUTABLE)
    flags.set(TextureAllocationFlag::GpuReadonly);
  if (!(finalDesc.BindFlags & (D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL)))
    flags.set(TextureAllocationFlag::ShaderReadonly);

  Rc<Texture> texture = new Texture((unsigned)logical_size, (unsigned)stride, linear_info, pDevice->GetMTLDevice());
  Rc<TextureAllocation> allocation =
      texture->allocateFromBuffer(std::move(buffer), (uint8_t *)mapped + delta, (unsigned)delta, flags);
  if (!allocation->texture()) {
    ERR("shm texture: linear texture creation failed (stride=", stride, ")");
    /* buffer reference died with `allocation`; its deallocator munmaps. */
    if (import_fd < 0)
      close(fd);
    return E_FAIL;
  }

  /* The POD owns a fresh fd in both directions so an opened texture can be
   * re-exported and outlive the descriptor it was opened from. */
  int pod_fd = import_fd >= 0 ? dup(fd) : fd;
  if (pod_fd < 0) {
    ERR("shm texture: dup failed: ", errno);
    return E_FAIL;
  }

  out_pod.magic = DXMT_SHARED_TEXTURE_MAGIC;
  out_pod.version = DXMT_SHARED_HANDLE_VERSION;
  out_pod.fd = pod_fd;
  out_pod.width = finalDesc.Width;
  out_pod.height = finalDesc.Height;
  out_pod.dxgi_format = finalDesc.Format;
  out_pod.mip_levels = finalDesc.MipLevels;
  out_pod.array_size = finalDesc.ArraySize;
  out_pod.sample_count = finalDesc.SampleDesc.Count;
  out_pod.bind_flags = finalDesc.BindFlags;
  out_pod.misc_flags = finalDesc.MiscFlags;
  out_pod.cpu_access = finalDesc.CPUAccessFlags;
  out_pod.stride = stride;
  out_pod.size = logical_size;
  out_pod.offset = offset;

  out_texture = std::move(texture);
  out_allocation = std::move(allocation);
  return S_OK;
}

static bool
GetIOSurfaceFormatInfo(WMTPixelFormat fmt, uint32_t &out_fourcc, uint32_t &out_bpe) {
  switch (ORIGINAL_FORMAT(fmt)) {
  case WMTPixelFormatBGRA8Unorm:
  case WMTPixelFormatBGRA8Unorm_sRGB:
    out_fourcc = 0x42475241u; /* 'BGRA' */
    out_bpe = 4;
    return true;
  case WMTPixelFormatRGBA8Unorm:
  case WMTPixelFormatRGBA8Unorm_sRGB:
    out_fourcc = 0x52474241u; /* 'RGBA' */
    out_bpe = 4;
    return true;
  case WMTPixelFormatRGBA16Float:
    out_fourcc = 0x52476841u; /* 'RGhA' */
    out_bpe = 8;
    return true;
  case WMTPixelFormatRGBA32Float:
    out_fourcc = 0x52476641u; /* 'RGfA' */
    out_bpe = 16;
    return true;
  case WMTPixelFormatR8Unorm:
    out_fourcc = 0x4C303038u; /* 'L008' */
    out_bpe = 1;
    return true;
  case WMTPixelFormatRG8Unorm:
    out_fourcc = 0x32433038u; /* '2C08' */
    out_bpe = 2;
    return true;
  case WMTPixelFormatR16Float:
    out_fourcc = 0x4C303068u; /* 'L00h' */
    out_bpe = 2;
    return true;
  case WMTPixelFormatRG16Float:
    out_fourcc = 0x32433068u; /* '2C0h' */
    out_bpe = 4;
    return true;
  case WMTPixelFormatBGR10A2Unorm:
    out_fourcc = 0x6C313072u; /* 'l10r' */
    out_bpe = 4;
    return true;
  default:
    return false;
  }
}

HRESULT
AllocateIOSurfaceTexture2D(
    MTLD3D11Device *pDevice, const D3D11_TEXTURE2D_DESC1 &finalDesc, const WMTTextureInfo &info,
    uint32_t import_mach_port, Rc<Texture> &out_texture, Rc<TextureAllocation> &out_allocation,
    shm_texture_pod_v3 &out_pod
) {
  if (finalDesc.MipLevels != 1 || finalDesc.ArraySize != 1 || finalDesc.SampleDesc.Count > 1 ||
      (finalDesc.MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE)) {
    return E_FAIL;
  }

  uint32_t fourcc = 0;
  uint32_t bpe = 0;
  if (!GetIOSurfaceFormatInfo(info.pixel_format, fourcc, bpe)) {
    return E_FAIL;
  }

  WMTTextureInfo iosurf_info = info;
  iosurf_info.mach_port = 0;
  iosurf_info.options = WMTResourceHazardTrackingModeUntracked;

  Flags<TextureAllocationFlag> flags;
  flags.set(TextureAllocationFlag::Shared);
  if (finalDesc.Usage == D3D11_USAGE_IMMUTABLE)
    flags.set(TextureAllocationFlag::GpuReadonly);
  if (!(finalDesc.BindFlags & (D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL)))
    flags.set(TextureAllocationFlag::ShaderReadonly);

  Rc<Texture> texture = new Texture(iosurf_info, pDevice->GetMTLDevice());
  uint32_t iosurf_id = 0;
  uint64_t stride = 0;
  uint64_t alloc_size = 0;
  Rc<TextureAllocation> allocation = texture->allocateIOSurface(
      flags, fourcc, bpe, import_mach_port, iosurf_id, stride, alloc_size
  );
  if (!allocation || !allocation->texture()) {
    return E_FAIL;
  }

  out_pod = {};
  out_pod.base.magic = DXMT_SHARED_TEXTURE_MAGIC;
  out_pod.base.version = DXMT_SHARED_HANDLE_VERSION_V3;
  out_pod.base.fd = -1;
  out_pod.base.width = finalDesc.Width;
  out_pod.base.height = finalDesc.Height;
  out_pod.base.dxgi_format = finalDesc.Format;
  out_pod.base.mip_levels = finalDesc.MipLevels;
  out_pod.base.array_size = finalDesc.ArraySize;
  out_pod.base.sample_count = finalDesc.SampleDesc.Count;
  out_pod.base.bind_flags = finalDesc.BindFlags;
  out_pod.base.misc_flags = finalDesc.MiscFlags;
  out_pod.base.cpu_access = finalDesc.CPUAccessFlags;
  out_pod.base.stride = stride;
  out_pod.base.size = alloc_size;
  out_pod.base.offset = 0;
  out_pod.iosurface_id = iosurf_id;
  out_pod.iosurface_mach_port = static_cast<uint32_t>(allocation->machPort);
  out_pod.shared_event_mach_port = 0;
  out_pod.flags = DXMT_SHARED_FLAG_IOSURFACE;

  out_texture = std::move(texture);
  out_allocation = std::move(allocation);
  return S_OK;
}

static bool
ForceIOSurfaceSharedTextures() {
  static const bool force = env::getEnvVar("DXMT_SHARED_FORCE_IOSURFACE") == "1";
  return force;
}

HRESULT
AllocateSharedTexture2D(
    MTLD3D11Device *pDevice, const D3D11_TEXTURE2D_DESC1 &finalDesc, const WMTTextureInfo &info,
    uint32_t import_mach_port, Rc<Texture> &out_texture, Rc<TextureAllocation> &out_allocation,
    shm_texture_pod_v3 &out_pod
) {
  if (finalDesc.MipLevels != 1 || finalDesc.ArraySize != 1 || finalDesc.SampleDesc.Count != 1 ||
      (finalDesc.MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE) || finalDesc.CPUAccessFlags != 0 ||
      (finalDesc.BindFlags & D3D11_BIND_DEPTH_STENCIL)) {
    return E_FAIL;
  }
  MTL_DXGI_FORMAT_DESC format_desc;
  if (FAILED(MTLQueryDXGIFormat(pDevice->GetMTLDevice(), finalDesc.Format, format_desc)) ||
      format_desc.PixelFormat == WMTPixelFormatInvalid ||
      (format_desc.Flag & (MTL_DXGI_FORMAT_BC | MTL_DXGI_FORMAT_DEPTH_PLANER | MTL_DXGI_FORMAT_STENCIL_PLANER))) {
    return E_FAIL;
  }
  if (import_mach_port == 0 && ForceIOSurfaceSharedTextures()) {
    return E_FAIL;
  }

  WMTTextureInfo shared_info = info;
  shared_info.mach_port = 0;

  Rc<Texture> texture = new Texture(shared_info, pDevice->GetMTLDevice());
  Rc<TextureAllocation> allocation;
  uint32_t owned_mach_port = 0;

  if (import_mach_port != 0) {
    allocation = texture->import(static_cast<mach_port_t>(import_mach_port));
    if (!allocation || !allocation->texture()) {
      return E_FAIL;
    }
    mach_port_t port = static_cast<mach_port_t>(import_mach_port);
    if (mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_SEND, 1) != KERN_SUCCESS) {
      return E_FAIL;
    }
    owned_mach_port = import_mach_port;
    allocation->machPort = static_cast<mach_port_t>(owned_mach_port);
  } else {
    Flags<TextureAllocationFlag> flags;
    flags.set(TextureAllocationFlag::Shared);
    flags.set(TextureAllocationFlag::GpuPrivate);
    if (finalDesc.Usage == D3D11_USAGE_IMMUTABLE)
      flags.set(TextureAllocationFlag::GpuReadonly);
    if (!(finalDesc.BindFlags & (D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL)))
      flags.set(TextureAllocationFlag::ShaderReadonly);

    allocation = texture->allocate(flags);
    if (!allocation || !allocation->texture() || allocation->machPort == 0) {
      return E_FAIL;
    }
    owned_mach_port = static_cast<uint32_t>(allocation->machPort);
  }

  out_pod = {};
  out_pod.base.magic = DXMT_SHARED_TEXTURE_MAGIC;
  out_pod.base.version = DXMT_SHARED_HANDLE_VERSION_V3;
  out_pod.base.fd = -1;
  out_pod.base.width = finalDesc.Width;
  out_pod.base.height = finalDesc.Height;
  out_pod.base.dxgi_format = finalDesc.Format;
  out_pod.base.mip_levels = finalDesc.MipLevels;
  out_pod.base.array_size = finalDesc.ArraySize;
  out_pod.base.sample_count = finalDesc.SampleDesc.Count;
  out_pod.base.bind_flags = finalDesc.BindFlags;
  out_pod.base.misc_flags = finalDesc.MiscFlags;
  out_pod.base.cpu_access = finalDesc.CPUAccessFlags;
  out_pod.base.stride = 0;
  out_pod.base.size = allocation->estimatedBytes();
  out_pod.base.offset = 0;
  out_pod.iosurface_id = 0;
  out_pod.iosurface_mach_port = owned_mach_port;
  out_pod.shared_event_mach_port = 0;
  out_pod.flags = DXMT_SHARED_FLAG_SHARED_TEXTURE_HANDLE;

  out_texture = std::move(texture);
  out_allocation = std::move(allocation);
  return S_OK;
}

} // namespace dxmt

#endif /* !_WIN32 */
