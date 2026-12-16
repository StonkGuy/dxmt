#include "../../src/dxmt/dxmt_residency.hpp"
#include <cassert>
#include <unordered_set>
#include <vector>

static unsigned add_calls = 0;
static unsigned remove_calls = 0;
static unsigned commit_calls = 0;
static std::unordered_set<obj_handle_t> staged_set;
static std::unordered_set<obj_handle_t> committed_set;
static void (*reentrant_hook)() = nullptr;

extern "C" void NSObject_retain(obj_handle_t) {}
extern "C" void NSObject_release(obj_handle_t) {}

extern "C" void
MTLResidencySet_addAllocations(obj_handle_t, const obj_handle_t *allocations, uint64_t count) {
  ++add_calls;
  assert(count > 0);
  for (uint64_t i = 0; i < count; ++i)
    staged_set.insert(allocations[i]);
  if (reentrant_hook)
    reentrant_hook();
}

extern "C" void
MTLResidencySet_removeAllocations(obj_handle_t, const obj_handle_t *allocations, uint64_t count) {
  ++remove_calls;
  assert(count > 0);
  for (uint64_t i = 0; i < count; ++i)
    staged_set.erase(allocations[i]);
  if (reentrant_hook)
    reentrant_hook();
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

  // ResidencyBudget enforcement: per-alloc cap, total cap, pending-removal bytes threshold,
  // and unlock-before-IPC reentrancy without deadlocking.
  {
    dxmt::ResidencyBudget budget{
        .max_alloc_bytes = 2048,
        .max_total_bytes = 4096,
        .max_pending_removal_bytes = 3072,
    };
    dxmt::ResidencySetTracker bounded(WMT::Reference<WMT::ResidencySet>(obj_handle_t(2)), budget);
    assert(!bounded.tryAdd(WMT::Allocation(300), 4096));
    assert(bounded.residentBytes() == 0);
    assert(bounded.tryAdd(WMT::Allocation(301), 2048));
    assert(bounded.tryAdd(WMT::Allocation(302), 2048));
    assert(bounded.residentBytes() == 4096);
    assert(!bounded.tryAdd(WMT::Allocation(303), 1));

    bounded.commit();
    unsigned commits_after_add = commit_calls;

    // First 2048 removal stays below 3072 pending-removal-bytes threshold, freeing budget immediately.
    bounded.remove(WMT::Allocation(301), 2048);
    assert(bounded.residentBytes() == 2048);
    assert(bounded.pendingRemovalBytes() == 2048);
    assert(commit_calls == commits_after_add);
    assert(bounded.tryAdd(WMT::Allocation(304), 1024));
    assert(bounded.residentBytes() == 3072);

    // Second 2048 removal reaches 4096 >= 3072 and triggers an immediate commit.
    bounded.remove(WMT::Allocation(302), 2048);
    assert(bounded.pendingRemovalBytes() == 0);
    assert(commit_calls == commits_after_add + 1);
    assert(bounded.residentBytes() == 1024);

    // Unlock-before-IPC check: callbacks during add/remove may query & tryAdd on the same tracker.
    static dxmt::ResidencySetTracker *active_tracker = nullptr;
    static unsigned hook_invocations = 0;
    active_tracker = &bounded;
    hook_invocations = 0;
    reentrant_hook = []() {
      ++hook_invocations;
      if (active_tracker && hook_invocations == 1) {
        assert(active_tracker->residentBytes() >= 1024);
        assert(active_tracker->tryAdd(WMT::Allocation(305), 512));
      }
    };
    assert(bounded.tryAdd(WMT::Allocation(306), 256));
    bounded.commit();
    assert(hook_invocations >= 1);
    reentrant_hook = nullptr;
    active_tracker = nullptr;
  }

  // M3: tryAdd unsigned overflow protection, saturated pendingRemovalBytes, and
  // periodic flush under continuous commitBeforeCommandBuffer() without idle drains.
  {
    dxmt::ResidencyBudget ovf_budget{
        .max_alloc_bytes = 0,
        .max_total_bytes = 4096,
        .max_pending_removal_bytes = 0,
    };
    dxmt::ResidencySetTracker ovf(WMT::Reference<WMT::ResidencySet>(obj_handle_t(3)), ovf_budget);
    assert(ovf.tryAdd(WMT::Allocation(400), 2048));
    assert(!ovf.tryAdd(WMT::Allocation(401), UINT64_MAX - 512));
    assert(!ovf.tryAdd(WMT::Allocation(402), UINT64_MAX));
    assert(ovf.residentBytes() == 2048);

    ovf.commit();
    unsigned commits_before_remove = commit_calls;
    ovf.remove(WMT::Allocation(400), 2048);
    assert(commit_calls == commits_before_remove);
    for (unsigned i = 0; i < dxmt::ResidencySetTracker::kMaxDeferredRemovals - 1; ++i) {
      ovf.commitBeforeCommandBuffer();
      assert(commit_calls == commits_before_remove);
    }
    ovf.commitBeforeCommandBuffer();
    assert(commit_calls == commits_before_remove + 1);
  }
}
