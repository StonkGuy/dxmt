#include "../../src/dxmt/dxmt_format_view.hpp"
#include <cassert>
#include <cstdio>

using namespace dxmt;

int main() {
  // Same format and sRGB <-> linear views are legal on a texture without pixel-format-view usage.
  assert(!TextureViewNeedsPixelFormatView(WMTPixelFormatRGBA16Float, WMTPixelFormatRGBA16Float));
  assert(!TextureViewNeedsPixelFormatView(WMTPixelFormatRGBA8Unorm, WMTPixelFormatRGBA8Unorm_sRGB));
  assert(!TextureViewNeedsPixelFormatView(WMTPixelFormatRGBA8Unorm_sRGB, WMTPixelFormatRGBA8Unorm));
  assert(!TextureViewNeedsPixelFormatView(WMTPixelFormatBGRA8Unorm, WMTPixelFormatBGRA8Unorm_sRGB));
  assert(!TextureViewNeedsPixelFormatView(WMTPixelFormatBC7_RGBAUnorm, WMTPixelFormatBC7_RGBAUnorm_sRGB));
  // DXMT's custom-swizzle bits are not part of the Metal format.
  assert(!TextureViewNeedsPixelFormatView(WMTPixelFormatBGRA8Unorm_sRGB, WMTPixelFormatBGRX8Unorm_sRGB));

  // Reinterpreting views need it.
  assert(TextureViewNeedsPixelFormatView(WMTPixelFormatRGBA16Float, WMTPixelFormatRGBA16Uint));
  assert(TextureViewNeedsPixelFormatView(WMTPixelFormatRGBA16Float, WMTPixelFormatRGBA16Unorm));
  assert(TextureViewNeedsPixelFormatView(WMTPixelFormatRGBA8Unorm, WMTPixelFormatRGBA8Uint));
  assert(TextureViewNeedsPixelFormatView(WMTPixelFormatRGBA8Unorm_sRGB, WMTPixelFormatRGBA8Snorm));
  assert(TextureViewNeedsPixelFormatView(WMTPixelFormatRGBA8Unorm, WMTPixelFormatBGRA8Unorm));

  // Deferral: only multisampled typeless colour targets with default usage.
  DeferPixelFormatViewQuery q{
      .sample_count = 4,
      .pixel_format = WMTPixelFormatRGBA16Float,
      .has_pixel_format_view_usage = true,
      .typeless = true,
      .depth_or_stencil = false,
      .default_usage = true,
      .cpu_access = false,
      .unordered_access = false,
      .shared = false,
  };
  assert(ShouldDeferPixelFormatView(q));
  auto with = [&](auto mutate) {
    auto c = q;
    mutate(c);
    return ShouldDeferPixelFormatView(c);
  };
  assert(!with([](auto &c) { c.sample_count = 1; }));
  assert(with([](auto &c) { c.pixel_format = WMTPixelFormatRGBA8Unorm; }));
  assert(with([](auto &c) { c.pixel_format = WMTPixelFormatBGRA8Unorm; }));
  // integer-base typeless families are viewed as UNORM/FLOAT and would always be promoted
  assert(!with([](auto &c) { c.pixel_format = WMTPixelFormatRGBA32Uint; }));
  assert(!with([](auto &c) { c.pixel_format = WMTPixelFormatRGB10A2Uint; }));
  assert(!with([](auto &c) { c.pixel_format = WMTPixelFormatR32Uint; }));
  // depth formats are never deferred (R32_TYPELESS depth targets carry no depth flag; the caller also checks the bind)
  assert(!with([](auto &c) { c.pixel_format = WMTPixelFormatDepth32Float; }));
  assert(!with([](auto &c) { c.has_pixel_format_view_usage = false; }));
  assert(!with([](auto &c) { c.typeless = false; }));
  assert(!with([](auto &c) { c.depth_or_stencil = true; }));
  assert(!with([](auto &c) { c.default_usage = false; }));
  assert(!with([](auto &c) { c.cpu_access = true; }));
  assert(!with([](auto &c) { c.unordered_access = true; }));
  assert(!with([](auto &c) { c.shared = true; }));

  // Clear-skip on deferred PFV: only allowed when the view covers mip 0..mipCount AND array 0..arrayLength.
  static_assert(CanSkipCopyOnClearDeferredPFV(0, 1, 1, 0, 1, 1));
  static_assert(CanSkipCopyOnClearDeferredPFV(0, 4, 4, 0, 6, 6));
  static_assert(!CanSkipCopyOnClearDeferredPFV(0, 1, 4, 0, 1, 1));
  static_assert(!CanSkipCopyOnClearDeferredPFV(1, 2, 4, 0, 1, 1));
  static_assert(!CanSkipCopyOnClearDeferredPFV(0, 1, 1, 0, 1, 4));
  static_assert(!CanSkipCopyOnClearDeferredPFV(0, 1, 1, 2, 3, 4));
  static_assert(!CanSkipCopyOnClearDeferredPFV(0, 1, 1, 1, 3, 4));
  static_assert(!CanSkipCopyOnClearDeferredPFV(0, 0, 0, 0, 0, 0));

  assert(CanSkipCopyOnClearDeferredPFV(0, 1, 1, 0, 1, 1));
  assert(CanSkipCopyOnClearDeferredPFV(0, 2, 2, 0, 4, 4));
  assert(!CanSkipCopyOnClearDeferredPFV(0, 1, 2, 0, 4, 4));
  assert(!CanSkipCopyOnClearDeferredPFV(0, 2, 2, 0, 2, 4));

  std::puts("pixel-format-view-defer: ok");
  return 0;
}
