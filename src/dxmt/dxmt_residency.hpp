#pragma once
#include "winemetal.h"
#include "Metal.hpp"
#include "thread.hpp"
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>
#include "ftl.hpp"

namespace dxmt {

/**
An `MTLResidencySet` attached to the command queue, which replaces per-encoder
`useResource`. Allocations are batched and added right before the command buffer
that uses them; removals unlink immediately (while the Metal object is still live)
and defer `commit()` until the next command buffer or batch threshold.
*/
class ResidencySetTracker {
public:
  static constexpr uint32_t kMaxDeferredRemovals = 64;
  static constexpr uint32_t kIdleFlushInterval = 64;

  ResidencySetTracker(WMT::Reference<WMT::ResidencySet> &&set) : set_(std::move(set)) {}

  void
  incRef() {
    refcount_.fetch_add(1u, std::memory_order_acquire);
  }

  void
  decRef() {
    if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u)
      delete this;
  }

  void
  add(WMT::Allocation allocation) {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    pending_add_.push_back(allocation);
  }

  void
  remove(WMT::Allocation allocation) {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    for (size_t i = pending_add_.size(); i > 0; i--) {
      if (pending_add_[i - 1] == allocation) {
        pending_add_[i - 1] = pending_add_.back();
        pending_add_.pop_back();
        return;
      }
    }
    set_.removeAllocations(&allocation, 1);
    if (++pending_removals_ >= kMaxDeferredRemovals)
      commitLocked();
  }

  void
  commit() {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    commitLocked();
  }

  // Commit before command buffer submission: always commits if any new allocations
  // are pending (required for GPU visibility) or removals reached the batch threshold.
  void
  commitBeforeCommandBuffer() {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    if (pending_add_.empty() && pending_removals_ < kMaxDeferredRemovals)
      return;
    commitLocked();
  }

  // Called when the command queue drains to idle: avoid committing on every single
  // frame after a lone removal, while still reclaiming periodically.
  void
  commitOnIdle() {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    if (pending_add_.empty() && pending_removals_ == 0) {
      idle_ticks_ = 0;
      return;
    }
    if (!pending_add_.empty() || pending_removals_ >= kMaxDeferredRemovals ||
        ++idle_ticks_ >= kIdleFlushInterval) {
      commitLocked();
    }
  }

private:
  void
  commitLocked() {
    if (pending_add_.empty() && pending_removals_ == 0)
      return;
    if (!pending_add_.empty()) {
      set_.addAllocations(pending_add_.data(), pending_add_.size());
      pending_add_.clear();
    }
    set_.commit();
    pending_removals_ = 0;
    idle_ticks_ = 0;
  }

  std::atomic<uint32_t> refcount_ = {0u};
  dxmt::mutex mutex_;
  WMT::Reference<WMT::ResidencySet> set_;
  std::vector<WMT::Allocation> pending_add_;
  uint32_t pending_removals_ = 0;
  uint32_t idle_ticks_ = 0;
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
