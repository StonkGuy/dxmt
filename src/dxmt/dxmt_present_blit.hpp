#pragma once

#include <cstdint>

namespace dxmt {

/**
 * Whether a backbuffer covers the drawable exactly, so that presenting it is a plain copy and not
 * a scaled one. Takes the size the backbuffer was created with: reading it back from the MTLTexture
 * is two round trips per presented frame when the driver is remoted (wmtr).
 */
constexpr bool
PresentIsUnscaled(uint32_t backbuffer_width, uint32_t backbuffer_height, double drawable_width, double drawable_height) {
  return backbuffer_width == (uint64_t)drawable_width && backbuffer_height == (uint64_t)drawable_height;
}

} // namespace dxmt
