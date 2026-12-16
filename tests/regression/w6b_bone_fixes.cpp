#include "../../src/dxmt/dxmt_buffer_pool.hpp"
#include "../../src/dxmt/dxmt_display_setting_cache.hpp"
#include "../../src/dxmt/dxmt_linear_alignment.hpp"
#include "../../src/dxmt/dxmt_pipeline_catalog.hpp"
#include "../../src/dxmt/dxmt_ring_bump_allocator.hpp"
#include "../../src/dxmt/dxmt_tasks.hpp"
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <future>
#include <thread>
#include <unistd.h>
#include <vector>

void dxmt::Logger::warn(const std::string &) {}

struct PromoTask {
  std::promise<void> started;
  std::shared_future<void> gate;
  std::atomic<bool> done{false};
  int order = -1;
  std::atomic<int> *seq = nullptr;
};

template <> struct dxmt::task_trait<PromoTask *> {
  PromoTask *run_task(PromoTask *t) {
    t->started.set_value();
    if (t->seq)
      t->order = t->seq->fetch_add(1, std::memory_order_relaxed);
    if (t->gate.valid())
      t->gate.wait();
    return t;
  }
  bool get_done(PromoTask *t) { return t->done.load(std::memory_order_acquire); }
  void set_done(PromoTask *t) {
    t->done.store(true, std::memory_order_release);
    t->done.notify_all();
  }
};

struct NullResidencyTracker {
  void incRef() {}
  void decRef() {}
  int removed = 0;
  void remove(WMT::Allocation, uint64_t) { ++removed; }
};

struct PoolFakeBuf {
  uint64_t id = 0;
  PoolFakeBuf() = default;
  explicit PoolFakeBuf(uint64_t i) : id(i) {}
  explicit operator bool() const { return id != 0; }
};

struct FakeRingAllocator {
  struct Block {
    int token = 0;
    bool is_valid() const noexcept { return token != 0; }
  };
  bool fail_next = false;
  int next_token = 1;
  Block allocate(size_t) {
    if (fail_next)
      return Block{0};
    return Block{next_token++};
  }
};

struct FakeAlignDevice {
  uint64_t handle;
  uint64_t align;
  std::atomic<uint64_t> queries{0};
  uint64_t minimumLinearTextureAlignmentForPixelFormat(WMTPixelFormat f) {
    queries.fetch_add(1, std::memory_order_relaxed);
    return align + static_cast<uint64_t>(f);
  }
};

int main() {
  // 1. BufferPool slack-bucket reuse (<= 1.25x), out_actual_length, and detachResidencySet.
  {
    dxmt::BufferPool<PoolFakeBuf, std::mutex, NullResidencyTracker> pool(true, 8, 1 << 20, 1 << 20);
    std::vector<uint8_t> mem(4096, 0xaa);
    NullResidencyTracker tracker_a, tracker_b;
    pool.release(1, 2560, 0, PoolFakeBuf(1), 0x1000, mem.data(), dxmt::Rc<NullResidencyTracker>(&tracker_a), {}, 2560);
    pool.release(1, 4096, 0, PoolFakeBuf(2), 0x2000, mem.data(), dxmt::Rc<NullResidencyTracker>(&tracker_b), {}, 4096);

    // 2048 + 2048/4 = 2560 matches buf 1 via slack bucket and zero-fills full actual_length = 2560.
    PoolFakeBuf out_buf;
    uint64_t gpu = 0, actual = 0, res_bytes = 0;
    void *mapped = nullptr;
    dxmt::Rc<NullResidencyTracker> out_set;
    WMT::Allocation out_alloc{};
    assert(pool.acquire(1, 2048, 0, out_buf, gpu, mapped, out_set, out_alloc, &res_bytes, true, &actual));
    assert(out_buf.id == 1 && actual == 2560 && res_bytes == 2560);
    assert(mem[0] == 0 && mem[2047] == 0 && mem[2048] == 0 && mem[2559] == 0 && mem[2560] == 0xaa);
    out_set = nullptr;

    // detaching tracker_b removes residency from buf 2 while keeping buf 2 in the pool for reuse.
    pool.detachResidencySet(&tracker_b);
    assert(tracker_b.removed == 1);
    assert(pool.size() == 1);
    assert(pool.acquire(1, 4096, 0, out_buf, gpu, mapped, out_set, out_alloc, &res_bytes, false, &actual));
    assert(out_buf.id == 2 && out_set.ptr() == nullptr);
  }

  // 2. DisplaySettingPollThrottle concurrent invalidate during in-flight query.
  {
    dxmt::DisplaySettingPollThrottle throttle(1000);
    uint64_t gen = 0;
    assert(throttle.shouldQuery(100, &gen));
    throttle.invalidate(); // bumped while query is in flight
    throttle.markQueried(100, gen);
    // Must STILL require a query because invalidation occurred after gen snapshot.
    uint64_t gen2 = 0;
    assert(throttle.shouldQuery(116, &gen2));
    throttle.markQueried(116, gen2);
    assert(!throttle.shouldQuery(200));
  }

  // 3. RingBumpState invalid/null block does not poison FIFO.
  {
    dxmt::RingBumpState<FakeRingAllocator, 64> ring{FakeRingAllocator{}};
    // Normally works.
    auto [b0, o0] = ring.allocate(1, 0, 32, 16);
    assert(b0.is_valid() && o0 == 0);
    // Force an oversized allocation failure (wait: const accessor doesn't mutate allocator_; construct a failing ring).
    FakeRingAllocator fail_alloc;
    fail_alloc.fail_next = true;
    dxmt::RingBumpState<FakeRingAllocator, 64> fail_ring{std::move(fail_alloc)};
    auto [bf, of] = fail_ring.allocate(1, 0, 32, 16);
    assert(!bf.is_valid() && of == 0);
  }

  // 4. task_scheduler::promote moves queued low-priority work into urgent queue ahead of peers.
  {
    std::promise<void> block_worker;
    auto gate = block_worker.get_future().share();
    std::atomic<int> seq{0};
    dxmt::task_scheduler<PromoTask *> sched(/*thread_limit=*/2, /*max_low_priority_inflight=*/1);
    PromoTask blocker{{}, gate, false, -1, &seq};
    PromoTask queued_low_1{{}, {}, false, -1, &seq};
    PromoTask promoted_low_2{{}, {}, false, -1, &seq};

    sched.submit_low_priority(&blocker);
    assert(blocker.started.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    sched.submit_low_priority(&queued_low_1);
    sched.submit_low_priority(&promoted_low_2);
    sched.promote(&promoted_low_2);

    // Wait for promoted_low_2 to finish even while low-priority blocker is still blocked!
    while (!promoted_low_2.done.load(std::memory_order_acquire))
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    assert(!queued_low_1.done.load(std::memory_order_acquire));

    block_worker.set_value();
    while (!queued_low_1.done.load(std::memory_order_acquire))
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    sched.shutdown();
  }

  // 5. LinearTextureAlignmentCache lock-free primary table + multi-device + concurrent reads.
  {
    dxmt::LinearTextureAlignmentCache cache;
    FakeAlignDevice dev1{10, 64}, dev2{20, 128};
    assert(cache.get(dev1, WMTPixelFormatRGBA8Unorm) == 64 + WMTPixelFormatRGBA8Unorm);
    assert(cache.get(dev2, WMTPixelFormatRGBA8Unorm) == 128 + WMTPixelFormatRGBA8Unorm);
    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t) {
      readers.emplace_back([&]() {
        for (int i = 0; i < 500; ++i) {
          assert(cache.get(dev1, WMTPixelFormatRGBA8Unorm) == 64 + WMTPixelFormatRGBA8Unorm);
          assert(cache.get(dev2, WMTPixelFormatRGBA8Unorm) == 128 + WMTPixelFormatRGBA8Unorm);
        }
      });
    }
    for (auto &th : readers)
      th.join();
    assert(dev1.queries == 1 && dev2.queries == 1);
  }

  return 0;
}
