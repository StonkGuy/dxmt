#include "airconv_public.h"
#include <cassert>

// The fork's shader cache version stays out of upstream's range (upstream numbers AIRCONV_VERSION from 1 upwards),
// keeps upstream's number in its low bits, and changes with either input.
#define CACHE_VERSION(version, revision) ((version) | ((revision) << 16))
static_assert(AIRCONV_CACHE_VERSION == CACHE_VERSION(AIRCONV_VERSION, AIRCONV_FORK_REVISION));
static_assert(AIRCONV_FORK_REVISION > 0 && AIRCONV_VERSION < (1 << 16));

int main() {
  for (int upstream = 1; upstream < 1 << 16; ++upstream)
    assert(AIRCONV_CACHE_VERSION != upstream);
  assert(CACHE_VERSION(AIRCONV_VERSION + 1, AIRCONV_FORK_REVISION) != AIRCONV_CACHE_VERSION);
  assert(CACHE_VERSION(AIRCONV_VERSION, AIRCONV_FORK_REVISION + 1) != AIRCONV_CACHE_VERSION);
}
