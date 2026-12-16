#pragma once

#include <atomic>
#include <cstdint>

namespace dxmt {

/**
 * Throttles per-frame WMTQueryDisplaySettingForLayer polling in Presenter.
 *
 * Display HDR/EDR metadata changes only on display reconfiguration, window
 * moves across screens, or explicit layer/colorspace updates. Polling once per
 * refresh interval (default 1000 ms, immediate on first frame or layer change)
 * removes ~98%+ of per-frame sync round trips on WMTQueryDisplaySettingForLayer
 * while still reflecting macOS EDR/brightness updates within a second.
 * Setting interval_ms to 0 restores querying on every frame.
 */
class DisplaySettingPollThrottle {
public:
  explicit DisplaySettingPollThrottle(uint64_t interval_ms = 1000) noexcept : interval_ms_(interval_ms) {}

  bool
  shouldQuery(uint64_t now_ms, uint64_t *out_query_gen = nullptr) const noexcept {
    uint64_t dg = dirty_gen_.load(std::memory_order_acquire);
    if (out_query_gen)
      *out_query_gen = dg;
    uint64_t qg = queried_gen_.load(std::memory_order_acquire);
    if (qg != dg || interval_ms_ == 0)
      return true;
    uint64_t last_ms = last_query_ms_.load(std::memory_order_relaxed);
    return now_ms >= last_ms && (now_ms - last_ms) >= interval_ms_;
  }

  void
  markQueried(uint64_t now_ms, uint64_t query_gen) noexcept {
    last_query_ms_.store(now_ms, std::memory_order_relaxed);
    uint64_t cur = queried_gen_.load(std::memory_order_acquire);
    while (cur < query_gen &&
           !queried_gen_.compare_exchange_weak(cur, query_gen, std::memory_order_release, std::memory_order_relaxed)) {
    }
  }

  void
  markQueried(uint64_t now_ms) noexcept {
    markQueried(now_ms, dirty_gen_.load(std::memory_order_acquire));
  }

  void
  invalidate() noexcept {
    dirty_gen_.fetch_add(1u, std::memory_order_acq_rel);
  }

  uint64_t
  intervalMs() const noexcept {
    return interval_ms_;
  }

private:
  uint64_t interval_ms_;
  std::atomic<uint64_t> last_query_ms_{0};
  std::atomic<uint64_t> dirty_gen_{1};
  std::atomic<uint64_t> queried_gen_{0};
};

} // namespace dxmt
