#include "../../src/dxmt/dxmt_linear_alignment.hpp"
#include <cassert>

// A device that counts the alignment queries it gets (each one is a wmtr round trip).
struct FakeDevice {
  uint64_t handle;
  uint64_t base;
  unsigned queries = 0;
  uint64_t minimumLinearTextureAlignmentForPixelFormat(WMTPixelFormat format) {
    ++queries;
    return base + (uint64_t)format;
  }
};

int main() {
  dxmt::LinearTextureAlignmentCache cache;
  FakeDevice a{1, 16}, b{2, 256};
  // the first texture of a format asks the device, the following ones do not
  assert(cache.get(a, WMTPixelFormatRGBA8Unorm) == 16 + WMTPixelFormatRGBA8Unorm);
  for (int frame = 0; frame < 1000; frame++)
    assert(cache.get(a, WMTPixelFormatRGBA8Unorm) == 16 + WMTPixelFormatRGBA8Unorm);
  assert(a.queries == 1);
  // another format is another question
  assert(cache.get(a, WMTPixelFormatR8Unorm) == 16 + WMTPixelFormatR8Unorm);
  assert(cache.get(a, WMTPixelFormatR8Unorm) == 16 + WMTPixelFormatR8Unorm);
  assert(a.queries == 2);
  // and so is another device: its answer is not the first device's
  assert(cache.get(b, WMTPixelFormatRGBA8Unorm) == 256 + WMTPixelFormatRGBA8Unorm);
  assert(cache.get(b, WMTPixelFormatRGBA8Unorm) == 256 + WMTPixelFormatRGBA8Unorm);
  assert(b.queries == 1 && a.queries == 2);
  assert(cache.get(a, WMTPixelFormatRGBA8Unorm) == 16 + WMTPixelFormatRGBA8Unorm);
  assert(a.queries == 2);
  return 0;
}
