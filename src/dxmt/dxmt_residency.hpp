#pragma once
#include "winemetal.h"
#include "Metal.hpp"
#include <cstdint>
#include "ftl.hpp"
#include "config/config.hpp"
#include "thread.hpp"
#include <algorithm>
#include <deque>
#include <list>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace dxmt {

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


class ResidencySetTracker {
public:
  ResidencySetTracker(WMT::Device device, WMT::CommandQueue queue) {
    uint64_t major = 0, minor = 0, patch = 0;
    WMTGetOSVersion(&major, &minor, &patch);
    if (major < 15)
      return;

    int32_t cfg_mib = Config::getInstance().getOption<int32_t>("dxmt.residencyMaxTotalMiB", 0);
    if (cfg_mib < 0)
      return;
    if (cfg_mib > 0) {
      budget_bytes_ = uint64_t(cfg_mib) * 1024ull * 1024ull;
    } else {
      uint64_t rec = device.recommendedMaxWorkingSetSize();
      budget_bytes_ = rec ? std::min(rec / 4, 2048ull * 1024 * 1024) : (1024ull * 1024 * 1024);
    }

    WMT::Reference<WMT::Error> err;
    set_ = device.newResidencySet(256, err);
    if (set_) {
      queue.addResidencySet(set_);
    }
  }

  ResidencySetTracker(uint64_t budget_bytes, bool dry_run)
      : budget_bytes_(budget_bytes), dry_run_(dry_run) {}

  ~ResidencySetTracker() {
    if (set_) {
      set_.removeAllAllocations();
      set_.commit();
    }
  }

  bool enabled() const {
    return static_cast<bool>(set_) || dry_run_;
  }

  uint64_t totalBytes() {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    return total_bytes_;
  }

  size_t entryCount() {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    return entries_.size();
  }

  void track(WMT::Allocation alloc, uint64_t bytes) {
    if ((!set_ && !dry_run_) || !alloc)
      return;
    obj_handle_t handle = alloc.handle;
    std::lock_guard<dxmt::mutex> lock(mutex_);
    auto it = entries_.find(handle);
    if (it != entries_.end()) {
      it->second.last_used_epoch = current_epoch_;
      lru_.splice(lru_.begin(), lru_, it->second.lru_it);
      return;
    }
    lru_.push_front(handle);
    entries_.emplace(handle, Entry{
        .ref = set_ ? WMT::Reference<WMT::Allocation>(alloc) : WMT::Reference<WMT::Allocation>(),
        .bytes = bytes,
        .last_used_epoch = current_epoch_,
        .lru_it = lru_.begin(),
    });
    total_bytes_ += bytes;
    if (set_)
      pending_add_.push_back(alloc);
    dirty_ = true;
  }

  void advanceEpochAndEvict(uint64_t current_seq, uint64_t coherent_seq) {
    if (!set_ && !dry_run_)
      return;
    std::vector<WMT::Reference<WMT::Allocation>> hold_until_commit;
    {
      std::lock_guard<dxmt::mutex> lock(mutex_);
      epoch_closing_seq_.push_back(current_seq);
      current_epoch_++;
      while (!epoch_closing_seq_.empty() && epoch_closing_seq_.front() <= coherent_seq) {
        epoch_closing_seq_.pop_front();
        coherent_cutoff_epoch_++;
      }

      std::vector<WMT::Allocation> to_remove;
      while (!lru_.empty()) {
        obj_handle_t handle = lru_.back();
        auto it = entries_.find(handle);
        if (it == entries_.end()) {
          lru_.pop_back();
          continue;
        }
        auto &entry = it->second;
        if (entry.last_used_epoch >= coherent_cutoff_epoch_)
          break;
        bool over_budget = total_bytes_ > budget_bytes_;
        bool expired = current_epoch_ > entry.last_used_epoch + kIdleEvictEpochs;
        if (!over_budget && !expired)
          break;
        if (set_) {
          to_remove.push_back(entry.ref);
          hold_until_commit.push_back(std::move(entry.ref));
        }
        total_bytes_ -= entry.bytes;
        lru_.pop_back();
        entries_.erase(it);
        dirty_ = true;
      }
      if (!dirty_)
        return;
      if (set_) {
        if (!pending_add_.empty()) {
          set_.addAllocations(pending_add_.data(), pending_add_.size());
          pending_add_.clear();
        }
        if (!to_remove.empty()) {
          set_.removeAllocations(to_remove.data(), to_remove.size());
        }
        set_.commit();
      } else {
        pending_add_.clear();
      }
      dirty_ = false;
    }
  }

private:
  static constexpr uint64_t kIdleEvictEpochs = 600;

  struct Entry {
    WMT::Reference<WMT::Allocation> ref;
    uint64_t bytes = 0;
    uint64_t last_used_epoch = 0;
    std::list<obj_handle_t>::iterator lru_it;
  };

  WMT::Reference<WMT::ResidencySet> set_;
  uint64_t budget_bytes_ = 0;
  uint64_t total_bytes_ = 0;
  uint64_t current_epoch_ = 1;
  uint64_t coherent_cutoff_epoch_ = 1;
  bool dirty_ = false;
  bool dry_run_ = false;
  dxmt::mutex mutex_;
  std::deque<uint64_t> epoch_closing_seq_;
  std::list<obj_handle_t> lru_;
  std::unordered_map<obj_handle_t, Entry> entries_;
  std::vector<WMT::Allocation> pending_add_;
};

} // namespace dxmt
