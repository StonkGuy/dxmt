#pragma once

#include "winemetal.h"
#include <cstdint>
#include <map>
#include <mutex>
#include <utility>

namespace dxmt {

/**
 * minimumLinearTextureAlignmentForPixelFormat per device and format, asked once.
 *
 * The value is a property of the device and the format, but every staging, dynamic and linear
 * texture asks for it when it is created, and each question is a round trip to Metal when the
 * driver is remoted (wmtr). Games that create such a texture every frame (VRChat does) pay it
 * every frame.
 */
class LinearTextureAlignmentCache {
public:
  template <typename Device>
  uint64_t
  get(Device &device, WMTPixelFormat format) {
    std::pair<uint64_t, uint32_t> key{(uint64_t)device.handle, (uint32_t)format};
    {
      std::lock_guard<std::mutex> lock(mutex_);
      auto found = values_.find(key);
      if (found != values_.end())
        return found->second;
    }
    auto value = device.minimumLinearTextureAlignmentForPixelFormat(format);
    std::lock_guard<std::mutex> lock(mutex_);
    values_.emplace(key, value);
    return value;
  }

private:
  std::mutex mutex_;
  std::map<std::pair<uint64_t, uint32_t>, uint64_t> values_;
};

} // namespace dxmt
