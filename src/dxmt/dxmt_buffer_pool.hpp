#pragma once

#include "Metal.hpp"
#include "thread.hpp"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

namespace dxmt {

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
 * Lifetime safety: callers release a BufferAllocation only after its GPU work
 * has finished and Allocation::decRef has removed it from any residency set.
 * Evicted entries are dropped outside the pool lock.
 */
template <typename BufferRef, typename Mutex = std::mutex> class BufferPool {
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

  bool
  acquire(
      uint64_t device_key, uint64_t length, uint64_t options, BufferRef &out_buf, uint64_t &out_gpu_addr,
      void *&out_mapped
  ) {
    if (!enabled_ || length == 0 || length > max_entry_bytes_)
      return false;
    {
      std::lock_guard<Mutex> lock(mutex_);
      size_t i = entries_.size();
      for (; i > 0; --i) {
        auto &e = entries_[i - 1];
        if (e.device_key == device_key && e.length == length && e.options == options)
          break;
      }
      if (i == 0)
        return false;
      auto &e = entries_[i - 1];
      out_buf = std::move(e.buffer);
      out_gpu_addr = e.gpu_address;
      out_mapped = e.mapped_memory;
      total_bytes_ -= static_cast<size_t>(e.length);
      entries_.erase(entries_.begin() + (i - 1));
    }
    /* outside the lock: a large fill must not block other threads' allocations */
    std::memset(out_mapped, 0, static_cast<size_t>(length));
    return true;
  }

  void
  release(
      uint64_t device_key, uint64_t length, uint64_t options, BufferRef &&buf, uint64_t gpu_addr, void *mapped
  ) {
    if (!enabled_ || !buf || !poolable(options, mapped) || length == 0 || length > max_entry_bytes_ ||
        max_entries_ == 0 || length > max_total_bytes_)
      return;
    std::vector<BufferRef> evicted;
    {
      std::lock_guard<Mutex> lock(mutex_);
      while (!entries_.empty() && (entries_.size() >= max_entries_ || total_bytes_ + length > max_total_bytes_)) {
        total_bytes_ -= static_cast<size_t>(entries_.front().length);
        evicted.push_back(std::move(entries_.front().buffer));
        entries_.erase(entries_.begin());
      }
      entries_.push_back(Entry{device_key, length, options, std::move(buf), gpu_addr, mapped});
      total_bytes_ += static_cast<size_t>(length);
    }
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
  struct Entry {
    uint64_t device_key;
    uint64_t length;
    uint64_t options;
    BufferRef buffer;
    uint64_t gpu_address;
    void *mapped_memory;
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
