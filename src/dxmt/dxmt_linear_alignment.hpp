#pragma once

#include "winemetal.h"
#include <array>
#include <atomic>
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
  static constexpr size_t kFastFormatSlots = 256;

  LinearTextureAlignmentCache() {
    for (auto &slot : fast_table_)
      slot.store(0, std::memory_order_relaxed);
  }

  template <typename Device>
  uint64_t
  get(Device &device, WMTPixelFormat format) {
    const uint64_t dev = static_cast<uint64_t>(device.handle);
    const uint32_t fmt = static_cast<uint32_t>(format);

    if (fmt < kFastFormatSlots && dev != kUnassignedDevice) {
      uint64_t primary = primary_device_.load(std::memory_order_acquire);
      if (primary == dev) {
        if (uint64_t cached = fast_table_[fmt].load(std::memory_order_acquire))
          return cached;
      }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    uint64_t primary = primary_device_.load(std::memory_order_relaxed);
    if (primary == kUnassignedDevice && dev != kUnassignedDevice) {
      primary_device_.store(dev, std::memory_order_release);
      primary = dev;
    }

    std::pair<uint64_t, uint32_t> key{dev, fmt};
    auto found = values_.find(key);
    if (found != values_.end()) {
      if (primary == dev && fmt < kFastFormatSlots && found->second != 0)
        fast_table_[fmt].store(found->second, std::memory_order_release);
      return found->second;
    }

    auto value = device.minimumLinearTextureAlignmentForPixelFormat(format);
    values_.emplace(key, value);
    if (primary == dev && fmt < kFastFormatSlots && value != 0)
      fast_table_[fmt].store(value, std::memory_order_release);
    return value;
  }

private:
  static constexpr uint64_t kUnassignedDevice = ~0ull;

  std::atomic<uint64_t> primary_device_{kUnassignedDevice};
  std::array<std::atomic<uint64_t>, kFastFormatSlots> fast_table_;
  std::mutex mutex_;
  std::map<std::pair<uint64_t, uint32_t>, uint64_t> values_;
};

} // namespace dxmt
