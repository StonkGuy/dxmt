#pragma once
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include "util_bit.hpp"

namespace dxmt {

namespace ResourceAccess {
constexpr int Read = 1 << 0;
constexpr int Write = 1 << 1;
constexpr int ReadWrite = Read | Write;
constexpr int UAV = 1 << 2;
constexpr int All = ReadWrite | UAV;
}; // namespace ResourceAccess

constexpr auto kLog2Lane = 6ull;
constexpr auto kLane = 1 << kLog2Lane;
constexpr auto kLaneMask = kLane - 1;
constexpr auto kAllLaneMask = ~0ull >> (64 /* uint64_t */ - kLane);
constexpr auto kParity = 4; // can also use 3, although power of 2 is nice
constexpr auto kParityLane = kParity * kLane;

static_assert(kLog2Lane <= 6);
static_assert(kLane > 1);

using LaneStorage = uint64_t;
using EncoderId = uint64_t;

constexpr auto
PARITY(EncoderId id) {
  return (id >> kLog2Lane) % kParity;
}

constexpr auto
LANE(EncoderId id) {
  return id & kLaneMask;
}

class FenceSet {
public:
  constexpr FenceSet() {
    for (int i = 0; i < kParity; i++) {
      storage_[i] = 0;
    }
  }

  constexpr FenceSet(EncoderId id) {
    for (int i = 0; i < kParity; i++) {
      storage_[i] = 0;
    }
    set(id);
  }

  FenceSet(const FenceSet &copy) {
    memcpy(&storage_, &copy.storage_, sizeof(storage_));
  }

  FenceSet &
  operator=(const dxmt::FenceSet &copy) {
    memcpy(&storage_, &copy.storage_, sizeof(storage_));
    return *this;
  }

  ~FenceSet() = default;

  constexpr void
  set(EncoderId id) {
    storage_[PARITY(id)] |= (1ull << LANE(id));
  }

  constexpr void
  unset(EncoderId id) {
    storage_[PARITY(id)] &= (kAllLaneMask & ~(1ull << LANE(id)));
  }

  constexpr void
  fillGenerationBefore(int parity, int lane) {
    const int idx = (parity + kParity + (kParity - 1)) * kLane + lane;
    for (int offset = 0; offset < kLane; ++offset) {
      set(idx - offset);
    }
  }

  constexpr bool
  test(EncoderId id) const {
    return storage_[PARITY(id)] & (1ull << LANE(id));
  }

  constexpr bool
  testAndSet(EncoderId id) {
    auto P = PARITY(id);
    auto LM = 1ull << LANE(id);
    if (storage_[P] & LM)
      return true;
    storage_[P] |= LM;
    return false;
  }

  constexpr bool
  intersectedWith(const FenceSet &set) const {
    for (int i = 0; i < kParity; i++) {
      if (storage_[i] & set.storage_[i])
        return true;
    }
    return false;
  }

  constexpr bool
  contains(const FenceSet &set) const {
    for (int i = 0; i < kParity; i++) {
      if ((storage_[i] & set.storage_[i]) != set.storage_[i])
        return false;
    }
    return true;
  }

  FenceSet &
  merge(const FenceSet &set) {
    for (int i = 0; i < kParity; i++) {
      storage_[i] |= set.storage_[i];
    }
    return *this;
  }

  FenceSet
  unionOf(const FenceSet &set) const {
    FenceSet ret{};
    for (int i = 0; i < kParity; i++) {
      ret.storage_[i] = storage_[i] | set.storage_[i];
    }
    return ret;
  }

  FenceSet &
  subtract(const FenceSet &set) {
    for (int i = 0; i < kParity; i++) {
      storage_[i] &= (kAllLaneMask & ~set.storage_[i]);
    }
    return *this;
  }

  FenceSet &
  mergeWithLaneMaskOff(const FenceSet &set, const LaneStorage &mask) {
    for (int i = 0; i < kParity; i++) {
      storage_[i] |= (set.storage_[i] & (kAllLaneMask & ~mask));
    }
    return *this;
  }

  LaneStorage
  laneMask() const {
    LaneStorage ret = 0;
    for (int i = 0; i < kParity; i++) {
      ret |= storage_[i];
    }
    return ret;
  }

  bool
  empty() const {
    return laneMask() == 0;
  }

  template <typename Fn>
  void
  forEach(Fn &&fn) {
    for (int P = 0; P < kParity; P++) {
      auto lanes = storage_[P];
      while (lanes) {
        auto lane = bit::tzcnt(lanes);
        fn(P * kLane + lane);
        lanes &= ~(1ull << lane);
      }
    }
  }

  template <typename Fn, typename FnPrior>
  void
  forEach(const FenceSet &prior, FnPrior &&fnPrior, Fn &&fn) {
    for (int P = 0; P < kParity; P++) {
      auto lanes = storage_[P];
      auto lanes_prior = prior.storage_[P];
      while (auto lanes_combine = lanes | lanes_prior) {
        auto lane = bit::tzcnt(lanes_combine);
        if (lanes_prior & (1ull << lane))
          fnPrior(P * kLane + lane);
        else
          fn(P * kLane + lane);
        lanes &= ~(1ull << lane);
        lanes_prior &= ~(1ull << lane);
      }
    }
  }

private:
  friend class FenceLocalityCheck;
  LaneStorage storage_[kParity];
};

template <size_t Sz = kLane, size_t Forward = 1> class TrackingSet {
  static_assert(Sz + Forward <= 128);

public:
  TrackingSet() {
    clear();
  };

  bool
  add(EncoderId id) {
    assert(max_id_ <= id);
    if (max_id_ == id)
      return false;
    if (max_id_ == 0) {
      max_id_ = id;
      mask_[0] = 1ull;
      mask_[1] = 0ull;
      return true;
    }
    const uint64_t shift = id - max_id_;
    if (shift >= 128) {
      mask_[0] = 1ull;
      mask_[1] = 0ull;
    } else if (shift >= 64) {
      mask_[1] = mask_[0] << (shift - 64);
      mask_[0] = 1ull;
    } else {
      mask_[1] = (mask_[1] << shift) | (mask_[0] >> (64 - shift));
      mask_[0] = (mask_[0] << shift) | 1ull;
    }
    max_id_ = id;
    return true;
  };

  bool
  isLastAccess(EncoderId id) const noexcept {
    return max_id_ == id;
  }

  EncoderId
  lastAccess() const noexcept {
    return max_id_;
  }

  void
  clear() noexcept {
    max_id_ = 0;
    mask_[0] = 0;
    mask_[1] = 0;
  };

  template <typename Fn>
  size_t
  enumerate(EncoderId id_before, Fn &&fn) const {
    assert(id_before > Sz);
    if (max_id_ == 0)
      return 0;
    const EncoderId min_exclusive = id_before - Sz;
    if (max_id_ <= min_exclusive)
      return 0;
    size_t k_min = 0;
    if (max_id_ >= id_before) {
      assert(max_id_ - id_before <= Forward);
      k_min = static_cast<size_t>(max_id_ - id_before) + 1;
    }
    size_t k_end = static_cast<size_t>(max_id_ - min_exclusive);
    if (k_end > 128)
      k_end = 128;

    size_t count = 0;
    for (size_t w = 0; w < 2; ++w) {
      const size_t base = w * 64;
      if (k_end <= base || k_min >= base + 64)
        continue;
      const size_t lo = k_min > base ? (k_min - base) : 0;
      const size_t hi = k_end < base + 64 ? (k_end - base) : 64;
      uint64_t m = mask_[w];
      if (lo > 0)
        m &= (~0ull << lo);
      if (hi < 64)
        m &= ((1ull << hi) - 1ull);
      while (m) {
        unsigned b = bit::tzcnt(m);
        fn(max_id_ - (base + b));
        ++count;
        m &= m - 1;
      }
    }
    return count;
  }

private:
  EncoderId max_id_ = 0;
  uint64_t mask_[2] = {0, 0};
};

constexpr auto kBarrierTypeRW = 1 << 0;
constexpr auto kBarrierTypeWaW = 1 << 1;

struct EncoderBarrierState {
  uint64_t barrierSet                       : 2 = 0;
  uint64_t barrierPreRasterSet              : 2 = 0;
  uint64_t barrierFragmentAfterPreRasterSet : 2 = 0;
  uint64_t barrierPreRasterAfterFragmentSet : 2 = 0;
  uint64_t reserved                         : 56;
};

class GenericAccessTracker {
public:
  void accessShared(EncoderId id, FenceSet &wait_fences, EncoderBarrierState &barrier_state);
  void accessExclusive(EncoderId id, FenceSet &wait_fences, EncoderBarrierState &barrier_state, bool uav);

  void accessSharedPreRaster(EncoderId id, FenceSet &wait_fences, EncoderBarrierState &barrier_state);
  void accessExclusivePreRaster(EncoderId id, FenceSet &wait_fences, EncoderBarrierState &barrier_state, bool uav);
  void accessSharedFragment(EncoderId id, FenceSet &wait_fences, EncoderBarrierState &barrier_state);
  void accessExclusiveFragment(EncoderId id, FenceSet &wait_fences, EncoderBarrierState &barrier_state, bool uav);

  void
  markDiscarded(uint32_t planes) {
    discardedMask |= planes & 3u;
  }

  bool
  isDiscarded(uint32_t planes) const {
    uint32_t mask = planes & 3u;
    return mask != 0 && (discardedMask & mask) == mask;
  }

  uint8_t
  discardedPlanes() const noexcept {
    return static_cast<uint8_t>(discardedMask);
  }

  void
  clearDiscarded() {
    discardedMask = 0;
  }

  bool
  hasSharedSince(EncoderId min_id) const noexcept {
    return shared_.lastAccess() >= min_id;
  }

private:
  /**
   * Previous shared access
   */
  TrackingSet<> shared_;
  /**
   * Last exclusive access
   */
  EncoderId exclusive_{};
  uint64_t isShared               : 1 = 0;
  uint64_t isSharedPreRaster      : 1 = 0;
  uint64_t lastWriteFromPreRaster : 1 = 0;
  uint64_t discardedMask          : 2 = 0;
};

static_assert(sizeof(GenericAccessTracker) <= 48);

class FenceLocalityCheck {
public:
  FenceSet collectAndSimplifyWaits(FenceSet strong_fences, EncoderId id, bool implicit_pre_raster_wait = false);

private:
  std::array<FenceSet, kParityLane> summary_;
};

} // namespace dxmt
