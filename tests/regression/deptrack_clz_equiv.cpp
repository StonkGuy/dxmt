#include "../../src/dxmt/dxmt_deptrack.hpp"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

namespace dxmt {

namespace {

class ReferenceFenceLocalityCheck {
public:
  FenceSet
  collectAndSimplifyWaits(FenceSet strong_fences, EncoderId id, bool implicit_pre_raster_wait = false) {
    if (implicit_pre_raster_wait)
      strong_fences.set(id - 1);

    FenceSet full_fences(strong_fences);
    full_fences.mergeWithLaneMaskOff(weak_mask(id), strong_fences.laneMask());

    FenceSet minimal_fences;
    FenceSet accessible_fences;

    constexpr auto start_offset = kParityLane == 1 ? 0 : 1;

    for (auto offset = start_offset; offset < kParityLane; offset++) {
      EncoderId prev_encoder_id = id - offset;

      if (full_fences.test(prev_encoder_id) && !accessible_fences.testAndSet(prev_encoder_id))
        minimal_fences.set(prev_encoder_id);
      if (accessible_fences.test(prev_encoder_id))
        accessible_fences.merge(summary_[prev_encoder_id % kParityLane]);
      if (accessible_fences.contains(full_fences))
        break;
    }

    summary_[id % kParityLane] = full_fences;

    if (implicit_pre_raster_wait)
      minimal_fences.unset(id - 1);

    return minimal_fences;
  }

  static const FenceSet &
  weak_mask(EncoderId i) {
    static const struct Table {
      FenceSet masks[kParityLane];
      Table() {
        int idx = 0;
        for (int p = 0; p < kParity; ++p) {
          for (int l = 0; l < kLane; ++l) {
            masks[idx++].fillGenerationBefore(p, l);
          }
        }
      }
    } table;
    return table.masks[i % kParityLane];
  }

private:
  FenceSet summary_[kParityLane];
};

bool
fence_set_equal(const FenceSet &a, const FenceSet &b) {
  return std::memcmp(&a, &b, sizeof(FenceSet)) == 0;
}

FenceSet
make_random_fence_set(std::mt19937_64 &rng, unsigned max_bits, EncoderId id) {
  FenceSet s;
  std::uniform_int_distribution<unsigned> count_dist(0, max_bits);
  std::uniform_int_distribution<unsigned> off_dist(1, kParityLane - 1);
  const unsigned n = count_dist(rng);
  for (unsigned i = 0; i < n; ++i) {
    s.set(id - off_dist(rng));
  }
  return s;
}

} // namespace

} // namespace dxmt

int
main() {
  using namespace dxmt;

  // 1. Boundary / wraparound id values (including 0, 1, 63, 64, 127, 255, 256)
  {
    const EncoderId boundary_ids[] = {0, 1, 2, 62, 63, 64, 65, 127, 128, 191, 192, 254, 255, 256, 511, 1024};
    FenceLocalityCheck fast;
    ReferenceFenceLocalityCheck ref;

    for (EncoderId id : boundary_ids) {
      for (bool implicit_pre_raster : {false, true}) {
        // Empty input
        {
          FenceSet s;
          FenceSet f = fast.collectAndSimplifyWaits(s, id, implicit_pre_raster);
          FenceSet r = ref.collectAndSimplifyWaits(s, id, implicit_pre_raster);
          assert(fence_set_equal(f, r));
        }
        // Single bit at every edge offset
        const unsigned offsets[] = {1, 2, 62, 63, 64, 65, 127, 128, 191, 192, 254, 255};
        for (unsigned off : offsets) {
          FenceSet s;
          s.set(id - off);
          FenceSet f = fast.collectAndSimplifyWaits(s, id, implicit_pre_raster);
          FenceSet r = ref.collectAndSimplifyWaits(s, id, implicit_pre_raster);
          assert(fence_set_equal(f, r));
        }
      }
    }
  }

  // 2. Randomized sparse and dense FenceSet chains across full 256-slot wraparound
  {
    std::mt19937_64 rng(0x7a1e5eed12345678ull);
    FenceLocalityCheck fast;
    ReferenceFenceLocalityCheck ref;

    for (uint64_t step = 0; step < 5000; ++step) {
      const EncoderId id = kParityLane + step;
      const unsigned max_bits = (step % 7 == 0) ? 48u : ((step % 3 == 0) ? 12u : 4u);
      FenceSet s = make_random_fence_set(rng, max_bits, id);
      const bool implicit = (step & 1u) != 0;

      FenceSet f = fast.collectAndSimplifyWaits(s, id, implicit);
      FenceSet r = ref.collectAndSimplifyWaits(s, id, implicit);
      assert(fence_set_equal(f, r));
    }
  }

  // 3. Explicit wraparound chain where summary_[id] carries bits both before and after (id & 63)
  {
    FenceLocalityCheck fast;
    ReferenceFenceLocalityCheck ref;
    for (EncoderId base = 250; base < 530; ++base) {
      FenceSet s;
      if (base > 250)
        s.set(base - 1);
      if (base > 260)
        s.set(base - 63);
      if (base > 320)
        s.set(base - 65);
      if (base > 400)
        s.set(base - 130);
      if (base > 480)
        s.set(base - 200);
      const bool implicit = (base % 3 == 0);
      FenceSet f = fast.collectAndSimplifyWaits(s, base, implicit);
      FenceSet r = ref.collectAndSimplifyWaits(s, base, implicit);
      assert(fence_set_equal(f, r));
    }
  }

  std::puts("deptrack-clz-equiv: ok");
  return 0;
}
