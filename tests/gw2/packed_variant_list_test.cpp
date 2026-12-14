// gw2-test: pure
// gw2-build: clang++ -std=c++20 -fno-exceptions -Isrc/airconv tests/gw2/packed_variant_list_test.cpp -o $OUT

#include <cassert>
#include <cstdint>
#include <cstdlib>
#include "packed_variant_list.hpp"

using List = dxmt::PackedVariantList<uint32_t, uint64_t>;

int
main() {
  List target;
  target.push_back(1u);
  {
    List source;
    source.push_back(42u);
    source.push_back(uint64_t{1} << 40);
    target = source;
  }
  const auto &alias = target;
  target = alias;
  unsigned count = 0;
  target.for_each([&](auto value) {
    assert(value == (count == 0 ? 42u : uint64_t{1} << 40));
    ++count;
  });
  assert(count == 2);

  target = List{};
  assert(!target.any([](auto) { return true; }));
  target.push_back(9u);
  assert(target.any([](auto value) { return value == 9; }));
}
