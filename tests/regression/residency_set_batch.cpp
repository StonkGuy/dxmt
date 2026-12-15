#include "../../src/dxmt/dxmt_residency.hpp"
#include <cassert>
#include <unordered_set>
#include <vector>

static unsigned add_calls = 0;
static unsigned remove_calls = 0;
static unsigned commit_calls = 0;
static std::unordered_set<obj_handle_t> staged_set;
static std::unordered_set<obj_handle_t> committed_set;

extern "C" void NSObject_retain(obj_handle_t) {}
extern "C" void NSObject_release(obj_handle_t) {}

extern "C" void
MTLResidencySet_addAllocations(obj_handle_t, const obj_handle_t *allocations, uint64_t count) {
  ++add_calls;
  assert(count > 0);
  for (uint64_t i = 0; i < count; ++i)
    staged_set.insert(allocations[i]);
}

extern "C" void
MTLResidencySet_removeAllocations(obj_handle_t, const obj_handle_t *allocations, uint64_t count) {
  ++remove_calls;
  assert(count > 0);
  for (uint64_t i = 0; i < count; ++i)
    staged_set.erase(allocations[i]);
}

extern "C" void
MTLResidencySet_removeAllAllocations(obj_handle_t) {
  staged_set.clear();
}

extern "C" void
MTLResidencySet_commit(obj_handle_t) {
  ++commit_calls;
  committed_set = staged_set;
}

int main() {
  dxmt::ResidencySetTracker tracker(WMT::Reference<WMT::ResidencySet>(obj_handle_t(1)));

  // Batch multiple adds into a single addAllocations + commit.
  for (obj_handle_t h = 10; h < 20; ++h)
    tracker.add(WMT::Allocation(h));
  assert(add_calls == 0 && commit_calls == 0);

  tracker.commit();
  assert(add_calls == 1 && commit_calls == 1);
  assert(committed_set.size() == 10);

  // Repeated commit when clean is a no-op.
  tracker.commit();
  assert(commit_calls == 1);

  // Removing a burst of committed allocations removes immediately (before object release)
  // but defers commit until the next commit() call instead of committing on every removal.
  for (obj_handle_t h = 10; h < 18; ++h)
    tracker.remove(WMT::Allocation(h));
  assert(remove_calls == 8);
  assert(commit_calls == 1);
  assert(staged_set.size() == 2);

  tracker.commit();
  assert(commit_calls == 2);
  assert(committed_set.size() == 2 && committed_set.contains(18) && committed_set.contains(19));

  // Adding then removing before commit cancels out without touching Metal.
  tracker.add(WMT::Allocation(99));
  tracker.remove(WMT::Allocation(99));
  tracker.commit();
  assert(add_calls == 1 && remove_calls == 8 && commit_calls == 2);

  // Large bursts of removals while idle still flush periodically to bound retained memory.
  for (obj_handle_t h = 100; h < 200; ++h)
    tracker.add(WMT::Allocation(h));
  tracker.commit();
  assert(add_calls == 2 && commit_calls == 3);
  for (obj_handle_t h = 100; h < 200; ++h)
    tracker.remove(WMT::Allocation(h));
  assert(commit_calls >= 4 && commit_calls <= 5);
  tracker.commit();
  assert(committed_set.size() == 2);

  // Single removals on idle must not force a commit on every frame; commitBeforeCommandBuffer
  // skips removal-only commits below threshold, while commitOnIdle flushes periodically.
  unsigned c_before = commit_calls;
  tracker.remove(WMT::Allocation(18));
  tracker.commitBeforeCommandBuffer();
  assert(commit_calls == c_before);
  for (unsigned i = 0; i < dxmt::ResidencySetTracker::kIdleFlushInterval - 1; ++i) {
    tracker.commitOnIdle();
    assert(commit_calls == c_before);
  }
  tracker.commitOnIdle();
  assert(commit_calls == c_before + 1);
  assert(committed_set.size() == 1 && committed_set.contains(19));
}
