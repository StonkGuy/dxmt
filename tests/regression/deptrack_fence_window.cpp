// An exclusive access waits only for encoders a FenceSet can name.
//
// A FenceSet keeps encoder ids modulo kParityLane. A writer older than that must not be added to the waits: its bit
// stands for an unrelated, more recent encoder, and as a strong fence it hides the weak fence of the same lane.
#include "../../src/dxmt/dxmt_deptrack.hpp"
#include <cstdio>

using namespace dxmt;

static int failures;

template <typename Access>
static void
check(const char *name, Access &&access) {
  // One encoder back is the same render pass's vertex stage for a fragment access, which takes a barrier instead.
  for (EncoderId age : {2, 3, 63, 64, 65, 255, 256, 257, 300, 1000}) {
    constexpr EncoderId writer = 5000;
    const EncoderId id = writer + age;
    GenericAccessTracker tracker{};
    EncoderBarrierState barriers{};
    FenceSet first, waits;
    access(tracker, writer, first, barriers);
    access(tracker, id, waits, barriers);
    for (EncoderId offset = 1; offset < kParityLane; ++offset) {
      const bool expected = age < kLane && offset == age;
      if (waits.test(id - offset) != expected) {
        std::printf("%s: writer %llu encoders back, wait for the one %llu back: %d, expected %d\n", name,
                    (unsigned long long)age, (unsigned long long)offset, !expected, expected);
        ++failures;
      }
    }
  }
}

int
main() {
  check("fragment", [](auto &tracker, EncoderId id, FenceSet &waits, auto &barriers) {
    tracker.accessExclusiveFragment(id, waits, barriers, false);
  });
  check("pre-raster", [](auto &tracker, EncoderId id, FenceSet &waits, auto &barriers) {
    tracker.accessExclusivePreRaster(id, waits, barriers, false);
  });
  return failures != 0;
}
