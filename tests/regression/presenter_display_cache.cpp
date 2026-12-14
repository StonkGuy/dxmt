#include "../../src/dxmt/dxmt_display_setting_cache.hpp"
#include <cassert>

int main() {
  // Default 1000 ms interval: first frame queries, 60 fps steady frames reuse cache.
  dxmt::DisplaySettingPollThrottle throttle(1000);
  unsigned queries = 0;
  for (uint64_t frame = 0; frame < 600; ++frame) {
    uint64_t now_ms = frame * 16; // ~62.5 fps over 9.6 s
    if (throttle.shouldQuery(now_ms)) {
      ++queries;
      throttle.markQueried(now_ms);
    }
  }
  // Expected: t=0, 1008, 2016, ..., 9072 => 10 queries across 600 frames (~60x reduction).
  assert(queries == 10);

  // Layer/HDR property invalidation forces an immediate query on the next frame.
  uint64_t last_ms = 599 * 16;
  assert(!throttle.shouldQuery(last_ms + 16));
  throttle.invalidate();
  assert(throttle.shouldQuery(last_ms + 16));
  throttle.markQueried(last_ms + 16);
  assert(!throttle.shouldQuery(last_ms + 32));

  // Interval 0 disables throttling (queries every frame).
  dxmt::DisplaySettingPollThrottle unthrottled(0);
  for (uint64_t t = 0; t < 10; ++t) {
    assert(unthrottled.shouldQuery(t));
    unthrottled.markQueried(t);
  }
}
