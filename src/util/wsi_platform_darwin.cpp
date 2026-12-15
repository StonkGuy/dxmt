#include "wsi_platform.hpp"
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <limits>

namespace dxmt::wsi {

void *aligned_malloc(size_t size, size_t alignment) {
  alignment = std::max(alignment, sizeof(void *));
  if (!std::has_single_bit(alignment))
    alignment = std::bit_ceil(alignment);
  if (size > std::numeric_limits<size_t>::max() - alignment + 1)
    return nullptr;
  size_t aligned_size = size == 0 ? alignment : (size + alignment - 1) & ~(alignment - 1);
  return std::aligned_alloc(alignment, aligned_size);
}

void aligned_free(void *ptr) { std::free(ptr); }

} // namespace dxmt::wsi