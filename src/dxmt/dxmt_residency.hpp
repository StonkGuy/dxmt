#pragma once
#include "winemetal.h"
#include "Metal.hpp"
#include "thread.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>
#include "ftl.hpp"

namespace dxmt {

/**
An `MTLResidencySet` attached to the command queue, which replaces per-encoder
`useResource`. Allocations are batched and added right before the command buffer
that uses them; removals unlink immediately (while the Metal object is still live)
and defer `commit()` until the next command buffer or batch threshold.
*/
struct ResidencyBudget {
  uint64_t max_alloc_bytes = 0;
  uint64_t max_total_bytes = 0;
  uint64_t max_pending_removal_bytes = 0;
};

class ResidencySetTracker {
public:
  static constexpr uint32_t kMaxDeferredRemovals = 64;
  static constexpr uint32_t kIdleFlushInterval = 8;

  explicit ResidencySetTracker(WMT::Reference<WMT::ResidencySet> &&set) :
      ResidencySetTracker(std::move(set), ResidencyBudget{}) {}

  ResidencySetTracker(WMT::Reference<WMT::ResidencySet> &&set, ResidencyBudget budget) :
      set_(std::move(set)),
      budget_(budget) {}

  ~ResidencySetTracker() {
    std::lock_guard<dxmt::mutex> commit_lock(commit_mutex_);
    {
      std::lock_guard<dxmt::mutex> lock(mutex_);
      pending_add_.clear();
      tracked_.clear();
      epoch_closing_seq_.clear();
      evicting_ = false;
      pending_removals_ = 0;
      pending_removal_bytes_ = 0;
      idle_ticks_ = 0;
      cb_ticks_without_flush_ = 0;
      resident_bytes_ = 0;
    }
    if (set_) {
      set_.removeAllAllocations();
      set_.commit();
    }
  }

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

  uint64_t
  currentEpoch() const noexcept {
    return current_epoch_.load(std::memory_order_acquire);
  }

  uint64_t
  minResidentEpoch() const noexcept {
    return min_resident_epoch_.load(std::memory_order_acquire);
  }

  uint64_t
  maxAllocBytes() const noexcept {
    return budget_.max_alloc_bytes;
  }

  uint64_t
  budgetEpoch() const noexcept {
    return budget_epoch_.load(std::memory_order_relaxed);
  }

  uint64_t
  epochOf(WMT::Allocation allocation) const {
    if (!allocation)
      return 0;
    std::lock_guard<dxmt::mutex> lock(mutex_);
    auto it = tracked_.find(allocation.handle);
    return it != tracked_.end() ? it->second.last_used_epoch : 0;
  }

  bool
  touch(WMT::Allocation allocation, uint64_t epoch, uint64_t seq_id) {
    if (!allocation)
      return false;
    std::lock_guard<dxmt::mutex> lock(mutex_);
    auto it = tracked_.find(allocation.handle);
    if (it == tracked_.end())
      return false;
    it->second.last_used_epoch = std::max(it->second.last_used_epoch, epoch);
    it->second.last_used_seq = std::max(it->second.last_used_seq, seq_id);
    return true;
  }

  bool
  tryAdd(WMT::Allocation allocation, uint64_t bytes, uint64_t seq_id = 0) {
    if (!allocation)
      return false;
    std::lock_guard<dxmt::mutex> lock(mutex_);
    uint64_t ep = current_epoch_.load(std::memory_order_relaxed);
    if (auto it = tracked_.find(allocation.handle); it != tracked_.end()) {
      it->second.last_used_epoch = std::max(it->second.last_used_epoch, ep);
      it->second.last_used_seq = std::max(it->second.last_used_seq, seq_id);
      return true;
    }
    if (budget_.max_alloc_bytes && bytes > budget_.max_alloc_bytes)
      return false;
    if (budget_.max_total_bytes &&
        (bytes > budget_.max_total_bytes || resident_bytes_ > budget_.max_total_bytes - bytes))
      return false;
    tracked_.emplace(allocation.handle, TrackedEntry{bytes, ep, seq_id, false});
    pending_add_.push_back(allocation);
    resident_bytes_ = satAdd(resident_bytes_, bytes);
    return true;
  }

  void
  add(WMT::Allocation allocation, uint64_t bytes = 0, uint64_t seq_id = 0) {
    if (!allocation)
      return;
    std::lock_guard<dxmt::mutex> lock(mutex_);
    uint64_t ep = current_epoch_.load(std::memory_order_relaxed);
    auto [it, inserted] = tracked_.emplace(allocation.handle, TrackedEntry{bytes, ep, seq_id, true});
    if (!inserted) {
      it->second.pinned = true;
      it->second.last_used_epoch = std::max(it->second.last_used_epoch, ep);
      it->second.last_used_seq = std::max(it->second.last_used_seq, seq_id);
      return;
    }
    pending_add_.push_back(allocation);
    resident_bytes_ = satAdd(resident_bytes_, bytes);
  }

  void
  remove(WMT::Allocation allocation, uint64_t bytes = 0) {
    if (!allocation)
      return;
    bool wait_evict = false;
    {
      std::lock_guard<dxmt::mutex> lock(mutex_);
      for (size_t i = pending_add_.size(); i > 0; i--) {
        if (pending_add_[i - 1] == allocation) {
          pending_add_[i - 1] = pending_add_.back();
          pending_add_.pop_back();
          uint64_t remove_bytes = bytes;
          if (auto it = tracked_.find(allocation.handle); it != tracked_.end()) {
            if (it->second.bytes)
              remove_bytes = it->second.bytes;
            tracked_.erase(it);
          }
            decreaseResidentBytesLocked(remove_bytes);
            return;
          }
        }
        if (tracked_.find(allocation.handle) == tracked_.end()) {
          if (!evicting_)
            return;
          wait_evict = true;
        }
      }
      if (wait_evict) {
        std::lock_guard<dxmt::mutex> commit_lock(commit_mutex_);
        return;
      }

      std::lock_guard<dxmt::mutex> commit_lock(commit_mutex_);
      std::vector<WMT::Allocation> adds;
      bool should_commit = false;
      {
        std::lock_guard<dxmt::mutex> lock(mutex_);
        for (size_t i = pending_add_.size(); i > 0; i--) {
          if (pending_add_[i - 1] == allocation) {
            pending_add_[i - 1] = pending_add_.back();
            pending_add_.pop_back();
            uint64_t remove_bytes = bytes;
            if (auto it = tracked_.find(allocation.handle); it != tracked_.end()) {
              if (it->second.bytes)
                remove_bytes = it->second.bytes;
              tracked_.erase(it);
            }
            decreaseResidentBytesLocked(remove_bytes);
            return;
          }
        }
        auto it = tracked_.find(allocation.handle);
        if (it == tracked_.end())
          return;
        uint64_t remove_bytes = it->second.bytes ? it->second.bytes : bytes;
        tracked_.erase(it);
        decreaseResidentBytesLocked(remove_bytes);
      ++pending_removals_;
      pending_removal_bytes_ = satAdd(pending_removal_bytes_, remove_bytes);
      should_commit =
          pending_removals_ >= kMaxDeferredRemovals ||
          (budget_.max_pending_removal_bytes && pending_removal_bytes_ >= budget_.max_pending_removal_bytes);
      if (should_commit) {
        adds.swap(pending_add_);
        pending_removals_ = 0;
        pending_removal_bytes_ = 0;
        idle_ticks_ = 0;
        cb_ticks_without_flush_ = 0;
      }
    }
    // Unlink synchronously while the Metal object is still alive, outside mutex_.
    set_.removeAllocations(&allocation, 1);
    if (should_commit) {
      if (!adds.empty())
        set_.addAllocations(adds.data(), adds.size());
      set_.commit();
    }
  }

  size_t
  advanceEpochAndEvict(uint64_t coherent_seq, uint64_t current_seq) {
    std::lock_guard<dxmt::mutex> commit_lock(commit_mutex_);
    std::vector<WMT::Allocation> evict_list;
    std::vector<WMT::Allocation> adds;
    {
      std::lock_guard<dxmt::mutex> lock(mutex_);
      uint64_t old_epoch = current_epoch_.fetch_add(1, std::memory_order_acq_rel);
      uint64_t new_epoch = old_epoch + 1;
      epoch_closing_seq_[old_epoch] = current_seq;
      if (new_epoch < 3)
        return 0;
      uint64_t cutoff_epoch = new_epoch - 1;
      auto closing_it = epoch_closing_seq_.find(cutoff_epoch - 1);
      if (closing_it == epoch_closing_seq_.end() || closing_it->second > coherent_seq)
        return 0;
      auto is_pending_add = [this](obj_handle_t handle) {
        for (const auto &pending : pending_add_) {
          if (pending.handle == handle)
            return true;
        }
        return false;
      };
      uint64_t old_resident = resident_bytes_;
      for (auto it = tracked_.begin(); it != tracked_.end();) {
        const auto &entry = it->second;
        if (!entry.pinned && entry.last_used_epoch < cutoff_epoch && entry.last_used_seq <= coherent_seq &&
            (pending_add_.empty() || !is_pending_add(it->first))) {
          evict_list.push_back(WMT::Allocation(it->first));
          resident_bytes_ = resident_bytes_ >= entry.bytes ? resident_bytes_ - entry.bytes : 0;
          it = tracked_.erase(it);
        } else {
          ++it;
        }
      }
      if (resident_bytes_ < old_resident)
        budget_epoch_.fetch_add(1, std::memory_order_relaxed);
      min_resident_epoch_.store(cutoff_epoch, std::memory_order_release);
      for (auto eit = epoch_closing_seq_.begin(); eit != epoch_closing_seq_.end();) {
        if (eit->first < cutoff_epoch - 1)
          eit = epoch_closing_seq_.erase(eit);
        else
          ++eit;
      }
      if (evict_list.empty())
        return 0;
      evicting_ = true;
      adds.swap(pending_add_);
      pending_removals_ = 0;
      pending_removal_bytes_ = 0;
      idle_ticks_ = 0;
      cb_ticks_without_flush_ = 0;
    }
    set_.removeAllocations(evict_list.data(), evict_list.size());
    if (!adds.empty())
      set_.addAllocations(adds.data(), adds.size());
    set_.commit();
    {
      std::lock_guard<dxmt::mutex> lock(mutex_);
      evicting_ = false;
    }
    return evict_list.size();
  }

  void
  commit() {
    std::lock_guard<dxmt::mutex> commit_lock(commit_mutex_);
    std::vector<WMT::Allocation> adds;
    {
      std::lock_guard<dxmt::mutex> lock(mutex_);
      if (pending_add_.empty() && pending_removals_ == 0) {
        cb_ticks_without_flush_ = 0;
        return;
      }
      adds.swap(pending_add_);
      pending_removals_ = 0;
      pending_removal_bytes_ = 0;
      idle_ticks_ = 0;
      cb_ticks_without_flush_ = 0;
    }
    if (!adds.empty())
      set_.addAllocations(adds.data(), adds.size());
    set_.commit();
  }

  // Commit before command buffer submission: always commits if any new allocations
  // are pending (required for GPU visibility) or removals reached a batch threshold.
  void
  commitBeforeCommandBuffer() {
    std::lock_guard<dxmt::mutex> commit_lock(commit_mutex_);
    std::vector<WMT::Allocation> adds;
    {
      std::lock_guard<dxmt::mutex> lock(mutex_);
      if (pending_removals_ == 0)
        cb_ticks_without_flush_ = 0;
      bool removal_flush =
          pending_removals_ >= kMaxDeferredRemovals ||
          (budget_.max_pending_removal_bytes && pending_removal_bytes_ >= budget_.max_pending_removal_bytes) ||
          (pending_removals_ > 0 && ++cb_ticks_without_flush_ >= kMaxDeferredRemovals);
      if (pending_add_.empty() && !removal_flush)
        return;
      adds.swap(pending_add_);
      pending_removals_ = 0;
      pending_removal_bytes_ = 0;
      idle_ticks_ = 0;
      cb_ticks_without_flush_ = 0;
    }
    if (!adds.empty())
      set_.addAllocations(adds.data(), adds.size());
    set_.commit();
  }

  // Called when the command queue drains to idle: avoid committing on every single
  // frame after a lone removal, while still reclaiming periodically.
  void
  commitOnIdle() {
    std::lock_guard<dxmt::mutex> commit_lock(commit_mutex_);
    std::vector<WMT::Allocation> adds;
    {
      std::lock_guard<dxmt::mutex> lock(mutex_);
      if (pending_add_.empty() && pending_removals_ == 0) {
        idle_ticks_ = 0;
        cb_ticks_without_flush_ = 0;
        return;
      }
      bool removal_flush =
          pending_removals_ >= kMaxDeferredRemovals ||
          (budget_.max_pending_removal_bytes && pending_removal_bytes_ >= budget_.max_pending_removal_bytes) ||
          (pending_removals_ > 0 && ++idle_ticks_ >= kIdleFlushInterval);
      if (pending_add_.empty() && !removal_flush)
        return;
      adds.swap(pending_add_);
      pending_removals_ = 0;
      pending_removal_bytes_ = 0;
      idle_ticks_ = 0;
      cb_ticks_without_flush_ = 0;
    }
    if (!adds.empty())
      set_.addAllocations(adds.data(), adds.size());
    set_.commit();
  }

  uint64_t
  residentBytes() const {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    return resident_bytes_;
  }

  uint64_t
  pendingRemovalBytes() const {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    return pending_removal_bytes_;
  }

  const ResidencyBudget &
  budget() const {
    return budget_;
  }

private:
  struct TrackedEntry {
    uint64_t bytes = 0;
    uint64_t last_used_epoch = 0;
    uint64_t last_used_seq = 0;
    bool pinned = false;
  };

  std::atomic<uint32_t> refcount_ = {0u};
  // Strict lock hierarchy: commit_mutex_ -> mutex_. Never hold mutex_ across Metal IPC.
  dxmt::mutex commit_mutex_;
  mutable dxmt::mutex mutex_;
  WMT::Reference<WMT::ResidencySet> set_;
  ResidencyBudget budget_{};
  std::vector<WMT::Allocation> pending_add_;
  std::unordered_map<obj_handle_t, TrackedEntry> tracked_;
  std::unordered_map<uint64_t, uint64_t> epoch_closing_seq_;
  std::atomic<uint64_t> current_epoch_{1};
  std::atomic<uint64_t> min_resident_epoch_{1};
  std::atomic<uint64_t> budget_epoch_{1};
  bool evicting_ = false;
  uint32_t pending_removals_ = 0;
  uint64_t pending_removal_bytes_ = 0;
  uint64_t resident_bytes_ = 0;
  void
  decreaseResidentBytesLocked(uint64_t bytes) noexcept {
    if (bytes == 0 || resident_bytes_ == 0)
      return;
    resident_bytes_ = resident_bytes_ >= bytes ? resident_bytes_ - bytes : 0;
    budget_epoch_.fetch_add(1, std::memory_order_relaxed);
  }
  static uint64_t
  satAdd(uint64_t a, uint64_t b) noexcept {
    return (UINT64_MAX - a < b) ? UINT64_MAX : (a + b);
  }

  uint32_t idle_ticks_ = 0;
  uint32_t cb_ticks_without_flush_ = 0;
};

enum DXMT_RESOURCE_RESIDENCY : uint32_t {
  DXMT_RESOURCE_RESIDENCY_NULL = 0,
  DXMT_RESOURCE_RESIDENCY_VERTEX_READ = 1 << 0,
  DXMT_RESOURCE_RESIDENCY_VERTEX_WRITE = 1 << 1,
  DXMT_RESOURCE_RESIDENCY_FRAGMENT_READ = 1 << 2,
  DXMT_RESOURCE_RESIDENCY_FRAGMENT_WRITE = 1 << 3,
  DXMT_RESOURCE_RESIDENCY_OBJECT_READ = 1 << 4,
  DXMT_RESOURCE_RESIDENCY_OBJECT_WRITE = 1 << 5,
  DXMT_RESOURCE_RESIDENCY_MESH_READ = 1 << 6,
  DXMT_RESOURCE_RESIDENCY_MESH_WRITE = 1 << 7,
  DXMT_RESOURCE_RESIDENCY_MESH_GS_READ = 1 << 8,
  DXMT_RESOURCE_RESIDENCY_MESH_GS_WRITE = 1 << 9,
  DXMT_RESOURCE_RESIDENCY_OBJECT_GS_READ = 1 << 10,
  DXMT_RESOURCE_RESIDENCY_OBJECT_GS_WRITE = 1 << 11,
  DXMT_RESOURCE_RESIDENCY_READ = DXMT_RESOURCE_RESIDENCY_VERTEX_READ | DXMT_RESOURCE_RESIDENCY_FRAGMENT_READ |
                                 DXMT_RESOURCE_RESIDENCY_OBJECT_READ | DXMT_RESOURCE_RESIDENCY_MESH_READ |
                                 DXMT_RESOURCE_RESIDENCY_MESH_GS_READ | DXMT_RESOURCE_RESIDENCY_OBJECT_GS_READ,
  DXMT_RESOURCE_RESIDENCY_WRITE = DXMT_RESOURCE_RESIDENCY_VERTEX_WRITE | DXMT_RESOURCE_RESIDENCY_FRAGMENT_WRITE |
                                  DXMT_RESOURCE_RESIDENCY_OBJECT_WRITE | DXMT_RESOURCE_RESIDENCY_MESH_WRITE |
                                  DXMT_RESOURCE_RESIDENCY_MESH_GS_WRITE | DXMT_RESOURCE_RESIDENCY_OBJECT_GS_WRITE,
};

struct DXMT_RESOURCE_RESIDENCY_STATE {
  uint64_t last_encoder_id = 0;
  DXMT_RESOURCE_RESIDENCY last_residency_mask = DXMT_RESOURCE_RESIDENCY_NULL;
};

constexpr bool
CheckResourceResidency(DXMT_RESOURCE_RESIDENCY_STATE &state, uint64_t encoder_id, DXMT_RESOURCE_RESIDENCY &requested) {
  if (encoder_id > state.last_encoder_id) {
    state.last_residency_mask = requested;
    state.last_encoder_id = encoder_id;
    requested = state.last_residency_mask;
    return true;
  }
  if (encoder_id == state.last_encoder_id) {
    if ((state.last_residency_mask & requested) == requested) {
      // it's already resident
      return false;
    }
    state.last_residency_mask = requested | state.last_residency_mask;
    requested = state.last_residency_mask;
    return true;
  }
  // invalid
  return false;
};

constexpr WMTResourceUsage
GetUsageFromResidencyMask(DXMT_RESOURCE_RESIDENCY mask) {
  return ((mask & DXMT_RESOURCE_RESIDENCY_READ) ? WMTResourceUsageRead : WMTResourceUsage(0)) |
         ((mask & DXMT_RESOURCE_RESIDENCY_WRITE) ? WMTResourceUsageWrite : WMTResourceUsage(0));
}

constexpr WMTRenderStages
GetStagesFromResidencyMask(DXMT_RESOURCE_RESIDENCY mask) {
  return ((mask & (DXMT_RESOURCE_RESIDENCY_FRAGMENT_READ | DXMT_RESOURCE_RESIDENCY_FRAGMENT_WRITE))
              ? WMTRenderStageFragment
              : WMTRenderStages(0)) |
         ((mask & (DXMT_RESOURCE_RESIDENCY_VERTEX_READ | DXMT_RESOURCE_RESIDENCY_VERTEX_WRITE))
              ? WMTRenderStageVertex
              : WMTRenderStages(0)) |
         ((mask & (DXMT_RESOURCE_RESIDENCY_OBJECT_READ | DXMT_RESOURCE_RESIDENCY_OBJECT_WRITE |
                   DXMT_RESOURCE_RESIDENCY_OBJECT_GS_READ | DXMT_RESOURCE_RESIDENCY_OBJECT_GS_WRITE))
              ? WMTRenderStageObject
              : WMTRenderStages(0)) |
         ((mask & (DXMT_RESOURCE_RESIDENCY_MESH_READ | DXMT_RESOURCE_RESIDENCY_MESH_WRITE |
                   DXMT_RESOURCE_RESIDENCY_MESH_GS_READ | DXMT_RESOURCE_RESIDENCY_MESH_GS_WRITE))
              ? WMTRenderStageMesh
              : WMTRenderStages(0));
}

} // namespace dxmt
