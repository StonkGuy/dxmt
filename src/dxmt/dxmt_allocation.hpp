/*
 * Copyright 2026 Feifan He for CodeWeavers
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#pragma once

#include "dxmt_residency.hpp"
#include "rc/util_rc_ptr.hpp"
#include <atomic>
#include <cstdint>
#include <tuple>
#include <utility>

namespace dxmt {

enum class ResidencyHint : uint8_t {
  Persistent = 0,
  TransientUpload = 1,
};

class Allocation {
public:
  void incRef();
  void decRef();

  bool
  checkRetained(uint64_t seq_id) {
    // FIXME: is a compare-and-swap necessary?
    if (seq_id == last_retained_seq_id)
      return true;
    last_retained_seq_id = seq_id;
    return false;
  }

  void
  setResidencyHint(ResidencyHint hint) noexcept {
    residency_hint_ = hint;
  }

  ResidencyHint
  residencyHint() const noexcept {
    return residency_hint_;
  }

  bool
  isResidentIn(const ResidencySetTracker *residency_set) const noexcept {
    return residency_set_.ptr() == residency_set && residency_set != nullptr &&
           residency_epoch_ >= residency_set->minResidentEpoch();
  }

  bool
  isResidentInCurrentEpoch(const ResidencySetTracker *residency_set) const noexcept {
    return residency_set_.ptr() == residency_set && residency_set != nullptr &&
           residency_epoch_ >= residency_set->currentEpoch();
  }

  bool
  refreshResidencyEpoch(ResidencySetTracker *residency_set, uint64_t seq_id) {
    if (residency_set_.ptr() != residency_set || !residency_set)
      return false;
    uint64_t ep = residency_set->currentEpoch();
    if (residency_set->touch(residency_object_, ep, seq_id)) {
      residency_epoch_ = ep;
      return true;
    }
    residency_set_ = nullptr;
    residency_object_ = {};
    residency_bytes_ = 0;
    residency_epoch_ = 0;
    return false;
  }

  // only called by the encoder thread
  bool
  tryUseResidencySet(
      ResidencySetTracker *residency_set, WMT::Allocation object, uint64_t bytes = 0, uint64_t seq_id = 0
  ) {
    if (residency_set_.ptr() == residency_set && residency_object_ == object) {
      if (!residency_set)
        return false;
      if (residency_epoch_ >= residency_set->currentEpoch())
        return true;
      if (refreshResidencyEpoch(residency_set, seq_id))
        return true;
    }
    if (residency_hint_ == ResidencyHint::TransientUpload) {
      releaseResidency();
      return false;
    }
    if (!residency_set || !object) {
      releaseResidency();
      return false;
    }
    if (uint64_t max_alloc = residency_set->maxAllocBytes(); max_alloc && bytes > max_alloc) {
      releaseResidency();
      residency_hint_ = ResidencyHint::TransientUpload;
      return false;
    }
    if (residency_refused_set_ == residency_set && residency_refused_epoch_ != 0 &&
        residency_refused_epoch_ == residency_set->budgetEpoch()) {
      releaseResidency();
      return false;
    }
    releaseResidency();
    uint64_t refusal_epoch = residency_set->budgetEpoch();
    if (!residency_set->tryAdd(object, bytes, seq_id)) {
      residency_refused_set_ = residency_set;
      residency_refused_epoch_ = refusal_epoch;
      return false;
    }
    residency_refused_set_ = nullptr;
    residency_refused_epoch_ = 0;
    residency_set_ = residency_set;
    residency_object_ = object;
    residency_bytes_ = bytes;
    residency_epoch_ = residency_set->currentEpoch();
    return true;
  }

  void
  useResidencySet(
      ResidencySetTracker *residency_set, WMT::Allocation object, uint64_t bytes = 0, uint64_t seq_id = 0
  ) {
    (void)tryUseResidencySet(residency_set, object, bytes, seq_id);
  }

  void
  initResidency(Rc<ResidencySetTracker> &&residency_set, WMT::Allocation object, uint64_t bytes = 0) {
    residency_set_ = std::move(residency_set);
    residency_object_ = object;
    residency_bytes_ = bytes;
    residency_epoch_ = residency_set_.ptr() ? residency_set_->epochOf(object) : 0;
    residency_refused_set_ = nullptr;
    residency_refused_epoch_ = 0;
  }

protected:
  ~Allocation() {
    releaseResidency();
  }

  std::tuple<Rc<ResidencySetTracker>, WMT::Allocation, uint64_t>
  takeResidency() {
    auto ret = std::make_tuple(std::move(residency_set_), residency_object_, residency_bytes_);
    residency_object_ = {};
    residency_bytes_ = 0;
    residency_epoch_ = 0;
    residency_refused_set_ = nullptr;
    residency_refused_epoch_ = 0;
    return ret;
  }

  void
  releaseResidency() {
    if (residency_set_.ptr()) {
      residency_set_->remove(residency_object_, residency_bytes_);
      residency_set_ = nullptr;
      residency_object_ = {};
      residency_bytes_ = 0;
      residency_epoch_ = 0;
    }
  }

private:
  virtual void free() = 0;

  std::atomic<uint32_t> refcount_ = {0u};
  uint64_t last_retained_seq_id = 0;
  Rc<ResidencySetTracker> residency_set_;
  WMT::Allocation residency_object_;
  uint64_t residency_bytes_ = 0;
  uint64_t residency_epoch_ = 0;
  const ResidencySetTracker *residency_refused_set_ = nullptr;
  uint64_t residency_refused_epoch_ = 0;
  ResidencyHint residency_hint_ = ResidencyHint::Persistent;
};

class AllocationRefTracking {
public:
  AllocationRefTracking();

  bool track(Allocation *allocation);

  void addStorage(void *ptr, size_t length);

  void clear();

private:
  template <size_t Size = 1> struct RefAddChunk {
    RefAddChunk *next_chunk;
    size_t capacity;
    size_t size;
    Allocation *allocations[Size];
  };
  RefAddChunk<29> chunk_placed;
  RefAddChunk<> *chunk_last = nullptr;
};

} // namespace dxmt
