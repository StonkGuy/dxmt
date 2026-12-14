#pragma once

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
  shouldQuery(uint64_t now_ms) const noexcept {
    if (!queried_ || dirty_ || interval_ms_ == 0)
      return true;
    return now_ms >= last_query_ms_ && (now_ms - last_query_ms_) >= interval_ms_;
  }

  void
  markQueried(uint64_t now_ms) noexcept {
    queried_ = true;
    dirty_ = false;
    last_query_ms_ = now_ms;
  }

  void
  invalidate() noexcept {
    dirty_ = true;
  }

  uint64_t
  intervalMs() const noexcept {
    return interval_ms_;
  }

private:
  uint64_t interval_ms_;
  uint64_t last_query_ms_ = 0;
  bool queried_ = false;
  bool dirty_ = false;
};

} // namespace dxmt
