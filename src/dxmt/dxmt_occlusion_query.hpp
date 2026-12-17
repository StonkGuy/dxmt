#pragma once

#include "Metal.hpp"
#include "rc/util_rc_ptr.hpp"
#include "thread.hpp"
#include "util_math.hpp"
#include "wsi_platform.hpp"
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace dxmt {
class VisibilityResultOffsetBumpState {
public:
  void
  beginEncoder() {
    assert(!within_encoder);
    assert(!current_data_is_dirty);
    assert(!~previous_offset);
    within_encoder = true;
  }

  bool
  tryGetNextWriteOffset(bool has_active_occlusion_queries, uint64_t &offset) {
    assert(within_encoder);
    offset = getNextWriteOffset(has_active_occlusion_queries);
    if (offset == previous_offset) {
      return false;
    }
    previous_offset = offset;
    return true;
  }

  uint64_t
  getNextReadOffset() {
    if (within_encoder) {
      if (current_data_is_dirty) {
        current_data_is_dirty = false;
        return ++next_offset;
      }
    }
    assert(!current_data_is_dirty);
    return next_offset;
  }

  void
  endEncoder() {
    assert(within_encoder);
    within_encoder = false;
    previous_offset = ~0uLL;
    if (current_data_is_dirty) {
      next_offset++;
      current_data_is_dirty = false;
    }
  }

  uint64_t
  reset() {
    assert(!within_encoder && "encoder still active");
    assert(!current_data_is_dirty && "encoder still active");
    auto ret = next_offset;
    next_offset = 0;
    return ret;
  }

private:
  uint64_t
  getNextWriteOffset(bool has_active_occlusion_queries) {
    if (has_active_occlusion_queries) {
      current_data_is_dirty = true;
      return next_offset;
    }
    return ~0uLL;
  };

  bool within_encoder = false;
  bool current_data_is_dirty = false;
  uint64_t previous_offset = ~0uLL;
  uint64_t next_offset = 0;
};

class VisibilityResultQuery {
public:
  void
  incRef() {
    refcount_.fetch_add(1u, std::memory_order_relaxed);
  }
  void
  decRef() {
    if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u) {
      std::atomic_thread_fence(std::memory_order_acquire);
      delete this;
    }
  }

  void
  begin(uint64_t seqId, unsigned offset) {
    accumulated_value_ = 0;
    seq_id_begin = seqId;
    occlusion_counter_begin = offset;
    seq_id_end = ~0uLL;
    occlusion_counter_end = ~0uLL;
  }

  void
  end(uint64_t seqId, unsigned offset) {
    seq_id_end = seqId;
    occlusion_counter_end = offset;
    if (seq_id_begin == seq_id_end && occlusion_counter_begin == occlusion_counter_end) {
      seq_id_issued = seq_id_end;
    }
  }

  uint64_t queryEndAt() {
    return seq_id_end;
  };

  void
  issue(uint64_t seqId, uint64_t const *readbackBuffer, unsigned numResults) {
    assert(seqId >= seq_id_begin);
    assert(seqId <= seq_id_end);

    /*
     * A query may span multiple command chunks and end in a chunk with
     * no visibility-result samples. The completion-only chunk must still
     * advance seq_id_issued once that command buffer has completed.
     */
    if (numResults == 0 || !readbackBuffer) {
      seq_id_issued = seqId;
      return;
    }

    uint64_t const *start = seqId == seq_id_begin ? readbackBuffer + occlusion_counter_begin : readbackBuffer;
    uint64_t const *end = seqId == seq_id_end ? readbackBuffer + occlusion_counter_end : readbackBuffer + numResults;
    assert(start <= end);
    while (start != end) {
      accumulated_value_ += *start;
      start++;
    }
    seq_id_issued = seqId;
  }

  bool
  getValue(uint64_t *value) {
    if (seq_id_end <= seq_id_issued) {
      *value = accumulated_value_;
      return true;
    }
    return false;
  }

  void
  reset() {
    accumulated_value_ = 0;
    seq_id_begin = ~0uLL;
    occlusion_counter_begin = ~0uLL;
    seq_id_end = ~0uLL;
    occlusion_counter_end = ~0uLL;
    seq_id_issued = 0;
  };

private:
  uint64_t accumulated_value_ = 0;
  uint64_t seq_id_begin = ~0uLL;
  uint64_t occlusion_counter_begin = ~0uLL;
  uint64_t seq_id_end = ~0uLL;
  uint64_t occlusion_counter_end = ~0uLL;
  uint64_t seq_id_issued = 0;
  std::atomic<uint32_t> refcount_ = {0u};
};

/**
 * Pool of zero-initialized shared visibility-result buffers for occlusion
 * query readbacks. Reusing buffers across command chunks eliminates one
 * synchronous MTLDevice_newBuffer round trip per chunk with occlusion queries.
 */
template <typename BufferRef>
class VisibilityBufferPoolT {
public:
  static constexpr uint64_t kPageSize = 16384;
  static constexpr uint64_t kMaxPooledBytes = 4ull << 20;
  static constexpr size_t kMaxPooledCount = 32;

  struct Entry {
    BufferRef buffer{};
    void *mapped_memory = nullptr;
    void *placed_memory = nullptr;
    uint64_t capacity = 0;
  };

  explicit VisibilityBufferPoolT(void (*free_placed)(void *) = nullptr) : free_placed_(free_placed) {}

  ~VisibilityBufferPoolT() {
    shutdown();
  }

  VisibilityBufferPoolT(const VisibilityBufferPoolT &) = delete;
  VisibilityBufferPoolT &operator=(const VisibilityBufferPoolT &) = delete;

  void
  incRef() {
    refcount_.fetch_add(1u, std::memory_order_relaxed);
  }

  void
  decRef() {
    if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u) {
      std::atomic_thread_fence(std::memory_order_acquire);
      delete this;
    }
  }

  static uint64_t
  bucketSize(uint64_t min_bytes) noexcept {
    if (min_bytes <= kPageSize)
      return kPageSize;
    uint64_t b = kPageSize;
    while (b < min_bytes && b < kMaxPooledBytes)
      b <<= 1;
    return b >= min_bytes ? b : align(min_bytes, kPageSize);
  }

  bool
  acquire(uint64_t min_bytes, Entry &out) {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    if (!open_.load(std::memory_order_acquire))
      return false;
    // Prefer the smallest cached buffer that fits min_bytes.
    size_t best = entries_.size();
    for (size_t i = 0; i < entries_.size(); i++) {
      if (entries_[i].capacity >= min_bytes) {
        if (best == entries_.size() || entries_[i].capacity < entries_[best].capacity)
          best = i;
      }
    }
    if (best == entries_.size())
      return false;
    out = std::move(entries_[best]);
    if (best + 1 < entries_.size())
      entries_[best] = std::move(entries_.back());
    entries_.pop_back();
    total_bytes_ -= out.capacity;
    return true;
  }

  void
  recycle(Entry &&entry, uint64_t used_bytes) {
    if (!open_.load(std::memory_order_acquire) || entry.capacity == 0 || entry.capacity > kMaxPooledBytes) {
      destroyEntry(entry);
      return;
    }
    if (entry.mapped_memory && used_bytes > 0) {
      std::memset(entry.mapped_memory, 0, used_bytes < entry.capacity ? used_bytes : entry.capacity);
    }
    std::vector<Entry> dropped;
    {
      std::lock_guard<dxmt::mutex> lock(mutex_);
      if (!open_.load(std::memory_order_acquire)) {
        dropped.push_back(std::move(entry));
      } else {
        total_bytes_ += entry.capacity;
        entries_.push_back(std::move(entry));
        while (entries_.size() > kMaxPooledCount || total_bytes_ > kMaxPooledBytes) {
          total_bytes_ -= entries_.front().capacity;
          dropped.push_back(std::move(entries_.front()));
          entries_.erase(entries_.begin());
        }
      }
    }
    for (auto &e : dropped)
      destroyEntry(e);
  }

  void
  shutdown() {
    std::vector<Entry> drained;
    {
      std::lock_guard<dxmt::mutex> lock(mutex_);
      open_.store(false, std::memory_order_release);
      drained.swap(entries_);
      total_bytes_ = 0;
    }
    for (auto &e : drained)
      destroyEntry(e);
  }

private:
  void
  destroyEntry(Entry &e) {
    e.buffer = nullptr;
    if (e.placed_memory && free_placed_) {
      free_placed_(e.placed_memory);
      e.placed_memory = nullptr;
    }
    e.mapped_memory = nullptr;
  }

  std::atomic<uint32_t> refcount_ = {0u};
  dxmt::mutex mutex_;
  std::atomic<bool> open_{true};
  uint64_t total_bytes_ = 0;
  std::vector<Entry> entries_;
  void (*free_placed_)(void *);
};

using VisibilityBufferPool = VisibilityBufferPoolT<WMT::Reference<WMT::Buffer>>;

class VisibilityResultReadback {
public:
  VisibilityResultReadback(
      WMT::Device device, uint64_t seq_id, uint64_t num_results, std::vector<Rc<VisibilityResultQuery>> &queries,
      Rc<VisibilityBufferPool> pool = {}
  ) :
      seq_id(seq_id),
      num_results(num_results),
      queries(queries),
      pool_(std::move(pool)) {
        visibility_result_heap_info.options = WMTResourceHazardTrackingModeUntracked;
        visibility_result_heap_info.memory.set(nullptr);
        uint64_t needed = num_results * sizeof(uint64_t);
        visibility_result_heap_info.length = needed;
        if (num_results) {
          VisibilityBufferPool::Entry recycled;
          if (pool_.ptr() && pool_->acquire(needed, recycled)) {
            visibility_result_heap = std::move(recycled.buffer);
            visibility_result_heap_info.memory.set(recycled.mapped_memory);
            placed_memory_ = recycled.placed_memory;
            pooled_capacity_ = recycled.capacity;
          } else {
            uint64_t alloc_len = pool_.ptr() ? VisibilityBufferPool::bucketSize(needed) : needed;
            visibility_result_heap_info.length = alloc_len;
#ifdef __i386__
            placed_memory_ = wsi::aligned_malloc(alloc_len, DXMT_PAGE_SIZE);
            if (placed_memory_)
              std::memset(placed_memory_, 0, alloc_len);
            visibility_result_heap_info.memory.set(placed_memory_);
#endif
            visibility_result_heap = device.newBuffer(visibility_result_heap_info);
            pooled_capacity_ = alloc_len;
          }
        }
      }
  ~VisibilityResultReadback() {
    void *mapped = visibility_result_heap_info.memory.get_accessible_or_null();
    const uint64_t effective_results = mapped ? num_results : 0;
    for (auto query : queries) {
      query->issue(seq_id, static_cast<uint64_t *>(mapped), effective_results);
    }
    if (pool_.ptr() && visibility_result_heap && mapped) {
      VisibilityBufferPool::Entry entry;
      entry.buffer = std::move(visibility_result_heap);
      entry.mapped_memory = mapped;
      entry.placed_memory = placed_memory_;
      entry.capacity = pooled_capacity_;
      placed_memory_ = nullptr;
      pool_->recycle(std::move(entry), num_results * sizeof(uint64_t));
    } else {
      visibility_result_heap = nullptr;
#ifdef __i386__
      if (placed_memory_) {
        wsi::aligned_free(placed_memory_);
        placed_memory_ = nullptr;
      }
#endif
    }
  }

  VisibilityResultReadback(const VisibilityResultReadback &) = delete;
  VisibilityResultReadback(VisibilityResultReadback &&) = delete;

  uint64_t seq_id;
  uint64_t num_results;
  std::vector<Rc<VisibilityResultQuery>> queries;
  WMTBufferInfo visibility_result_heap_info;
  WMT::Reference<WMT::Buffer> visibility_result_heap;

private:
  Rc<VisibilityBufferPool> pool_;
  void *placed_memory_ = nullptr;
  uint64_t pooled_capacity_ = 0;
};

/**
 * TODO: rename the whole file to dxmt_query.hpp
 */

class TimestampQuery {
public:
  void
  incRef() {
    refcount_.fetch_add(1u, std::memory_order_relaxed);
  }
  void
  decRef() {
    if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u) {
      std::atomic_thread_fence(std::memory_order_acquire);
      delete this;
    }
  }

  bool
  getValue(uint64_t *value) {
    if (cached_value_ == ~0ull)
      return false;

    *value = cached_value_;
    return true;
  }

  void
  issue(uint64_t sampled_data) {
    cached_value_ = sampled_data;
  }

private:
  uint64_t cached_value_ = ~0ull;
  std::atomic<uint32_t> refcount_ = {0u};
};

using TimestampQueryList = std::vector<std::pair<Rc<TimestampQuery>, uint64_t>>;

class TimestampReadbackSBuf {
public:
  TimestampReadbackSBuf(
      WMT::Device device, WMT::CommandBuffer cmdbuf, uint64_t num_samples, TimestampQueryList &&queries
  ) :
      queries_(std::move(queries)),
      num_samples_(num_samples) {
    sample_buffer_ = device.newCounterSampleBuffer(num_samples, true);
  }

  ~TimestampReadbackSBuf() {
    // TODO: small_vector opt
    std::vector<uint64_t> results(num_samples_);
    sample_buffer_.resolveCounterRange(0, num_samples_, results.data(), num_samples_ * sizeof(uint64_t));
    for (const auto &[query, sample_index] : queries_) {
      query->issue(results[sample_index]);
    }
  }

  TimestampReadbackSBuf(const TimestampReadbackSBuf &) = delete;
  TimestampReadbackSBuf(TimestampReadbackSBuf &&) = delete;

  WMT::CounterSampleBuffer
  sampleBuffer() {
    return sample_buffer_;
  };

private:
  TimestampQueryList queries_;
  WMT::Reference<WMT::CounterSampleBuffer> sample_buffer_;
  uint64_t num_samples_;
};

class TimestampReadbackCBuf {
public:
  TimestampReadbackCBuf(
      WMT::Device device, WMT::CommandBuffer cmdbuf, uint64_t num_samples, TimestampQueryList &&queries
  ) :
      queries_(std::move(queries)),
      num_samples_(num_samples),
      cmdbuf_(cmdbuf) {}

  ~TimestampReadbackCBuf() {
    // TODO: small_vector opt
    std::vector<uint64_t> results(num_samples_);
    /**
    There is no implicit relationship between `gpuEndTime` and order of commit, but we still want a later issued query
    to return a timestamp greater or equal to previous ones, so check and use maximum.

    `thread_local` makes sense because this destructor is only called on 1. finishing thread 2. (abnormal) device
    destruction
    */
    thread_local uint64_t latest_ts_on_finish_thread = 0;
    latest_ts_on_finish_thread = std::max(cmdbuf_.gpuEndTime(), latest_ts_on_finish_thread);
    std::fill(results.begin(), results.end(), latest_ts_on_finish_thread);
    for (const auto &[query, sample_index] : queries_) {
      query->issue(results[sample_index]);
    }
  }

  TimestampReadbackCBuf(const TimestampReadbackCBuf &) = delete;
  TimestampReadbackCBuf(TimestampReadbackCBuf &&) = delete;

  WMT::CounterSampleBuffer
  sampleBuffer() {
    return {};
  };

private:
  TimestampQueryList queries_;
  uint64_t num_samples_;
  WMT::CommandBuffer cmdbuf_;
};

// compile-time: choose a timestamp impl: SBuf (sample buffer) or CBuf (command buffer `gpuEndTime`)
using TimestampReadback = TimestampReadbackCBuf;

class TimestampQueryState {
public:
  TimestampQueryState(WMT::Device device) : device_(device) {}

  uint64_t
  addQuery(TimestampQuery *query) {
    queries_.push_back({query, num_samples_});
    return num_samples_++;
  }

  void
  coalesceQuery(TimestampQuery *query) {
    assert(num_samples_);
    queries_.push_back({query, num_samples_ - 1});
  }

  std::unique_ptr<TimestampReadback>
  flush(WMT::CommandBuffer cmdbuf) {
    if (num_samples_ == 0)
      return {};

    auto ret = std::make_unique<TimestampReadback>(device_, cmdbuf, num_samples_, std::move(queries_));
    num_samples_ = 0;
    queries_ = {};
    return ret;
  }

private:
  uint64_t num_samples_ = 0;
  TimestampQueryList queries_;
  WMT::Device device_;
};

struct QueryReadbacks {
  std::unique_ptr<VisibilityResultReadback> visibility;
  std::unique_ptr<TimestampReadback> timestamp;
};

} // namespace dxmt
