#pragma once

#include "Metal.hpp"
#include "rc/util_rc_ptr.hpp"
#include "thread.hpp"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <type_traits>
#include <utility>
#include <vector>

namespace dxmt {

class ResidencySetTracker;

namespace detail {

template <typename BufferRef> struct DefaultBufferPoolResidencyTracker {
  using type = void;
};

template <> struct DefaultBufferPoolResidencyTracker<WMT::Reference<WMT::Buffer>> {
  using type = ResidencySetTracker;
};

template <typename Tracker> struct BufferPoolResidency {
  Rc<Tracker> set;
  WMT::Allocation object;
  uint64_t bytes = 0;
};

template <> struct BufferPoolResidency<void> {};

} // namespace detail

/**
 * Bounded pool of reusable Metal buffers keyed by (device, length, options).
 *
 * When the Metal driver is remoted (wmtr), MTLDevice_newBuffer is a synchronous
 * round trip. Workloads that create and destroy transient staging buffers
 * every frame (VRChat creates one per frame) pay both a round trip and a Metal
 * buffer allocation/deallocation each frame. Reusing recently freed buffers
 * turns steady-state transient allocations into local hits with zero round
 * trips.
 *
 * Contents: MTLDevice newBuffer returns zero-filled storage and callers rely on
 * that (buffers created without initial data, staging reads before any write,
 * descriptor heaps), so a reused buffer is zero-filled on acquire. That is a
 * local memset, which needs CPU-visible memory: only Shared buffers with a
 * mapping are pooled (Managed would also need didModifyRange, Private has no
 * mapping), everything else is released as before.
 *
 * Lifetime safety: callers release a BufferAllocation or TextureAllocation
 * only after its GPU work has finished, transferring any ResidencySetTracker
 * membership into the pool so reused buffers skip remove/add churn when reused
 * on the same queue. Evicted entries remove residency outside the pool lock
 * before dropping their BufferRef.
 */
template <
    typename BufferRef, typename Mutex = std::mutex,
    typename ResidencyTracker = typename detail::DefaultBufferPoolResidencyTracker<BufferRef>::type>
class BufferPool {
public:
  static constexpr size_t kMaxEntries = 32;
  static constexpr size_t kMaxTotalBytes = 32 * 1024 * 1024;
  static constexpr size_t kMaxEntryBytes = 16 * 1024 * 1024;
  /* MTLResourceStorageMode bits of MTLResourceOptions (WMTResourceStorageModeShared == 0) */
  static constexpr uint64_t kStorageModeMask = 0xf0;

  static bool
  poolable(uint64_t options, const void *mapped) {
    return mapped != nullptr && (options & kStorageModeMask) == 0;
  }

  explicit BufferPool(
      bool enabled = true, size_t max_entries = kMaxEntries, size_t max_total_bytes = kMaxTotalBytes,
      size_t max_entry_bytes = kMaxEntryBytes
  ) :
      enabled_(enabled),
      max_entries_(max_entries),
      max_total_bytes_(max_total_bytes),
      max_entry_bytes_(max_entry_bytes) {}

  ~BufferPool() {
    if constexpr (!std::is_void_v<ResidencyTracker>) {
      for (auto &e : entries_) {
        if (e.residency.set.ptr()) {
          e.residency.set->remove(e.residency.object, e.residency.bytes);
          e.residency.set = nullptr;
        }
      }
    }
  }

  bool
  acquire(
      uint64_t device_key, uint64_t length, uint64_t options, BufferRef &out_buf, uint64_t &out_gpu_addr,
      void *&out_mapped, bool zero_fill = true, uint64_t *out_actual_length = nullptr
  ) {
    detail::BufferPoolResidency<ResidencyTracker> residency;
    if (!acquireImpl(
            device_key, length, options, out_buf, out_gpu_addr, out_mapped, residency, zero_fill, out_actual_length
        ))
      return false;
    if constexpr (!std::is_void_v<ResidencyTracker>) {
      if (residency.set.ptr()) {
        residency.set->remove(residency.object, residency.bytes);
        residency.set = nullptr;
      }
    }
    return true;
  }

  template <typename T = ResidencyTracker>
    requires(!std::is_void_v<T>)
  bool
  acquire(
      uint64_t device_key, uint64_t length, uint64_t options, BufferRef &out_buf, uint64_t &out_gpu_addr,
      void *&out_mapped, Rc<T> &out_residency_set, WMT::Allocation &out_residency_object,
      uint64_t *out_residency_bytes = nullptr, bool zero_fill = true, uint64_t *out_actual_length = nullptr
  ) {
    detail::BufferPoolResidency<ResidencyTracker> residency;
    if (!acquireImpl(
            device_key, length, options, out_buf, out_gpu_addr, out_mapped, residency, zero_fill, out_actual_length
        ))
      return false;
    out_residency_set = std::move(residency.set);
    out_residency_object = residency.object;
    if (out_residency_bytes)
      *out_residency_bytes = residency.bytes;
    return true;
  }

  template <typename T = ResidencyTracker>
    requires(!std::is_void_v<T>)
  void
  detachResidencySet(const T *target) {
    if (!target)
      return;
    struct Detached {
      BufferRef buffer;
      Rc<T> set;
      WMT::Allocation object;
      uint64_t bytes;
    };
    std::vector<Detached> detached;
    {
      std::lock_guard<Mutex> lock(mutex_);
      for (auto &e : entries_) {
        if (e.residency.set.ptr() == target) {
          BufferRef pinned{};
          if constexpr (std::is_copy_constructible_v<BufferRef>)
            pinned = e.buffer;
          detached.push_back(Detached{
              std::move(pinned), std::move(e.residency.set), e.residency.object, e.residency.bytes
          });
          e.residency.object = {};
          e.residency.bytes = 0;
        }
      }
    }
    for (auto &d : detached) {
      d.set->remove(d.object, d.bytes);
      d.set = nullptr;
    }
  }

  void
  release(
      uint64_t device_key, uint64_t length, uint64_t options, BufferRef &&buf, uint64_t gpu_addr, void *mapped
  ) {
    detail::BufferPoolResidency<ResidencyTracker> residency;
    releaseImpl(device_key, length, options, std::move(buf), gpu_addr, mapped, std::move(residency));
  }

  template <typename T = ResidencyTracker>
    requires(!std::is_void_v<T>)
  void
  release(
      uint64_t device_key, uint64_t length, uint64_t options, BufferRef &&buf, uint64_t gpu_addr, void *mapped,
      Rc<T> &&residency_set, WMT::Allocation residency_object, uint64_t residency_bytes = 0
  ) {
    detail::BufferPoolResidency<ResidencyTracker> residency{
        std::move(residency_set), residency_object, residency_bytes
    };
    releaseImpl(device_key, length, options, std::move(buf), gpu_addr, mapped, std::move(residency));
  }

  size_t
  size() const {
    std::lock_guard<Mutex> lock(mutex_);
    return entries_.size();
  }

  size_t
  totalBytes() const {
    std::lock_guard<Mutex> lock(mutex_);
    return total_bytes_;
  }

private:
  bool
  acquireImpl(
      uint64_t device_key, uint64_t length, uint64_t options, BufferRef &out_buf, uint64_t &out_gpu_addr,
      void *&out_mapped, detail::BufferPoolResidency<ResidencyTracker> &out_residency, bool zero_fill,
      uint64_t *out_actual_length
  ) {
    if (!enabled_ || length == 0 || length > max_entry_bytes_)
      return false;
    uint64_t actual_length = 0;
    {
      std::lock_guard<Mutex> lock(mutex_);
      const uint64_t max_slack_length =
          length <= (UINT64_MAX - (length >> 2)) ? (length + (length >> 2)) : UINT64_MAX;
      size_t best_idx = 0;
      uint64_t best_length = UINT64_MAX;
      for (size_t i = entries_.size(); i > 0; --i) {
        const auto &e = entries_[i - 1];
        if (e.device_key != device_key || e.options != options)
          continue;
        if (e.length == length) {
          best_idx = i;
          best_length = e.length;
          break;
        }
        if (e.length > length && e.length <= max_slack_length && e.length < best_length) {
          best_idx = i;
          best_length = e.length;
        }
      }
      if (best_idx == 0)
        return false;
      auto &e = entries_[best_idx - 1];
      actual_length = e.length;
      out_buf = std::move(e.buffer);
      out_gpu_addr = e.gpu_address;
      out_mapped = e.mapped_memory;
      out_residency = std::move(e.residency);
      if (out_actual_length)
        *out_actual_length = actual_length;
      total_bytes_ -= static_cast<size_t>(actual_length);
      entries_.erase(entries_.begin() + (best_idx - 1));
    }
    /* outside the lock: a large fill must not block other threads' allocations */
    if (zero_fill)
      std::memset(out_mapped, 0, static_cast<size_t>(actual_length));
    return true;
  }

  void
  releaseImpl(
      uint64_t device_key, uint64_t length, uint64_t options, BufferRef &&buf, uint64_t gpu_addr, void *mapped,
      detail::BufferPoolResidency<ResidencyTracker> &&residency
  ) {
    if (!enabled_ || !buf || !poolable(options, mapped) || length == 0 || length > max_entry_bytes_ ||
        max_entries_ == 0 || length > max_total_bytes_) {
      if constexpr (!std::is_void_v<ResidencyTracker>) {
        if (residency.set.ptr()) {
          residency.set->remove(residency.object, residency.bytes);
          residency.set = nullptr;
        }
      }
      return;
    }
    std::vector<Entry> evicted;
    {
      std::lock_guard<Mutex> lock(mutex_);
      while (!entries_.empty() && (entries_.size() >= max_entries_ || total_bytes_ + length > max_total_bytes_)) {
        total_bytes_ -= static_cast<size_t>(entries_.front().length);
        evicted.push_back(std::move(entries_.front()));
        entries_.erase(entries_.begin());
      }
      entries_.push_back(Entry{
          device_key, length, options, std::move(buf), gpu_addr, mapped, std::move(residency)
      });
      total_bytes_ += static_cast<size_t>(length);
    }
    if constexpr (!std::is_void_v<ResidencyTracker>) {
      for (auto &e : evicted) {
        if (e.residency.set.ptr()) {
          e.residency.set->remove(e.residency.object, e.residency.bytes);
          e.residency.set = nullptr;
        }
      }
    }
  }

  struct Entry {
    uint64_t device_key;
    uint64_t length;
    uint64_t options;
    BufferRef buffer;
    uint64_t gpu_address;
    void *mapped_memory;
    [[no_unique_address]] detail::BufferPoolResidency<ResidencyTracker> residency;
  };

  bool enabled_;
  size_t max_entries_;
  size_t max_total_bytes_;
  size_t max_entry_bytes_;
  mutable Mutex mutex_;
  std::vector<Entry> entries_;
  size_t total_bytes_ = 0;
};

BufferPool<WMT::Reference<WMT::Buffer>, dxmt::mutex> &GlobalBufferPool();

} // namespace dxmt
