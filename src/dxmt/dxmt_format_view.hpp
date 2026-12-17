#pragma once

#include "winemetal.h"
#include <cstdint>

namespace dxmt {

inline WMTPixelFormat
PixelFormatLinearVariant(WMTPixelFormat format) {
  switch (format) {
  case WMTPixelFormatRGBA8Unorm_sRGB:
    return WMTPixelFormatRGBA8Unorm;
  case WMTPixelFormatBGRA8Unorm_sRGB:
    return WMTPixelFormatBGRA8Unorm;
  case WMTPixelFormatBC1_RGBA_sRGB:
    return WMTPixelFormatBC1_RGBA;
  case WMTPixelFormatBC2_RGBA_sRGB:
    return WMTPixelFormatBC2_RGBA;
  case WMTPixelFormatBC3_RGBA_sRGB:
    return WMTPixelFormatBC3_RGBA;
  case WMTPixelFormatBC7_RGBAUnorm_sRGB:
    return WMTPixelFormatBC7_RGBAUnorm;
  default:
    return format;
  }
}

/**
 * Whether a view in `view` format of a texture whose pixel format is `base` needs the texture to be created with
 * WMTTextureUsagePixelFormatView. Metal allows same-format views and sRGB <-> linear views without it.
 */
inline bool
TextureViewNeedsPixelFormatView(WMTPixelFormat base, WMTPixelFormat view) {
  base = WMTPixelFormat(ORIGINAL_FORMAT(base));
  view = WMTPixelFormat(ORIGINAL_FORMAT(view));
  if (base == view)
    return false;
  return PixelFormatLinearVariant(base) != PixelFormatLinearVariant(view);
}

struct DeferPixelFormatViewQuery {
  unsigned sample_count;
  WMTPixelFormat pixel_format;
  bool has_pixel_format_view_usage;
  bool typeless;
  bool depth_or_stencil;
  bool default_usage;
  bool cpu_access;
  bool unordered_access;
  bool shared;
};

/**
 * Whether apps usually view a typeless texture in its base format (or the sRGB variant), so that deferring the
 * pixel-format-view usage pays off. Typeless families whose base is an integer format (RGBA32, RGB10A2, RG16, R32,
 * R8, ...) are viewed as UNORM/FLOAT and would always be promoted.
 */
inline bool
PixelFormatViewedAsBase(WMTPixelFormat format) {
  switch (format) {
  case WMTPixelFormatRGBA16Float:
  case WMTPixelFormatRGBA8Unorm:
  case WMTPixelFormatBGRA8Unorm:
    return true;
  default:
    return false;
  }
}

/**
 * Apple GPUs don't losslessly compress textures with pixel-format-view usage. Multisampled typeless colour targets
 * are created without it and promoted on the first view that needs it (Texture::deferPixelFormatView()).
 */
inline bool
ShouldDeferPixelFormatView(const DeferPixelFormatViewQuery &q) {
  return q.sample_count > 1 && PixelFormatViewedAsBase(q.pixel_format) && q.has_pixel_format_view_usage && q.typeless &&
         !q.depth_or_stencil &&
         q.default_usage && !q.cpu_access && !q.unordered_access && !q.shared;
}

/**
 * Whether a full-subresource clear or discard on a view of a deferred-PFV texture covers all mip levels and array
 * slices, so promoting the texture can skip copying the old allocation's contents. Partial mip/slice views must
 * still copy to preserve untouched subresources.
 */
constexpr bool
CanSkipCopyOnClearDeferredPFV(
    uint32_t mip_start, uint32_t mip_end, uint32_t total_mip_count,
    uint32_t array_start, uint32_t array_end, uint32_t total_array_length
) {
  return total_mip_count > 0 && total_array_length > 0 &&
         mip_start == 0 && mip_end == total_mip_count &&
         array_start == 0 && array_end == total_array_length;
}

} // namespace dxmt
