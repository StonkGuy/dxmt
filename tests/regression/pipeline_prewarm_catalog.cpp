#include "../../src/dxmt/dxmt_pipeline_catalog.hpp"
#include "../../src/dxmt/dxmt_tasks.hpp"
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace dxmt {
void Logger::warn(const std::string &) {}
} // namespace dxmt

struct PriorityTask {
  int id = 0;
  std::atomic<bool> done{false};
  std::atomic<bool> *gate = nullptr;
  std::vector<int> *order = nullptr;
  dxmt::mutex *order_mu = nullptr;
};

namespace dxmt {
template <> struct task_trait<PriorityTask *> {
  PriorityTask *run_task(PriorityTask *t) {
    if (t->gate) {
      while (!t->gate->load(std::memory_order_acquire))
        std::this_thread::yield();
    }
    if (t->order && t->order_mu) {
      std::lock_guard<dxmt::mutex> lock(*t->order_mu);
      t->order->push_back(t->id);
    }
    return t;
  }
  bool get_done(PriorityTask *t) { return t->done.load(std::memory_order_acquire); }
  void set_done(PriorityTask *t) { t->done.store(true, std::memory_order_release); }
};
} // namespace dxmt

static dxmt::Sha1Digest make_digest(uint8_t tag) {
  dxmt::Sha1Digest d{};
  for (size_t i = 0; i < sizeof(d.data); ++i)
    d.data[i] = static_cast<uint8_t>(tag + i);
  return d;
}

int main() {
  // 1. High-priority on-demand tasks run ahead of queued low-priority prewarm tasks.
  {
    dxmt::task_scheduler<PriorityTask *> sched(/*thread_limit=*/1);
    std::atomic<bool> gate{false};
    std::vector<int> order;
    dxmt::mutex order_mu;

    PriorityTask blocker{0, {false}, &gate, &order, &order_mu};
    PriorityTask low1{10, {false}, nullptr, &order, &order_mu};
    PriorityTask low2{11, {false}, nullptr, &order, &order_mu};
    PriorityTask high1{1, {false}, nullptr, &order, &order_mu};
    PriorityTask high2{2, {false}, nullptr, &order, &order_mu};

    sched.submit(&blocker);
    // Wait until the single worker picks up blocker.
    auto t0 = std::chrono::steady_clock::now();
    while (sched.get_running_threads() == 0) {
      assert(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
      std::this_thread::yield();
    }
    sched.submit_low_priority(&low1);
    sched.submit_low_priority(&low2);
    sched.submit(&high1);
    sched.submit(&high2);
    gate.store(true, std::memory_order_release);

    while (!low2.done.load(std::memory_order_acquire))
      std::this_thread::yield();
    sched.shutdown();

    assert(order.size() == 5);
    assert(order[0] == 0);
    assert(order[1] == 1);
    assert(order[2] == 2);
    assert(order[3] == 10);
    assert(order[4] == 11);
  }

  // 2. Persistent catalog save/load, dedup, corruption/version rejection, and ingredient triggers.
  std::string path = "/tmp/dxmt_pipeline_catalog_test_" + std::to_string(reinterpret_cast<uintptr_t>(&path)) + ".bin";
  std::remove(path.c_str());

  dxmt::PipelineRecipe r1{};
  r1.vs_sha1 = make_digest(0x10);
  r1.ps_sha1 = make_digest(0x20);
  r1.il_sha1 = make_digest(0x30);
  r1.has_ps = 1;
  r1.has_il = 1;
  r1.num_color_attachments = 1;
  r1.color_formats[0] = 115; // RGBA16Float
  r1.depth_stencil_format = 260;
  r1.sample_count = 4;
  r1.sample_mask = ~0u;
  r1.blend_targets[0].write_mask = 0xF;

  dxmt::PipelineRecipe r2{};
  r2.vs_sha1 = make_digest(0x10); // shares VS with r1, depth-only (no PS, no IL)
  r2.has_ps = 0;
  r2.has_il = 0;
  r2.num_color_attachments = 0;
  r2.depth_stencil_format = 252;
  r2.sample_count = 1;

  {
    dxmt::PipelineCatalog writer(42, 320);
    writer.setPath(path);
    assert(writer.record(r1));
    assert(!writer.record(r1)); // duplicate rejected
    assert(writer.record(r2));
    assert(writer.size() == 2);
    assert(writer.flush());
  }

  // Version mismatch must reject cleanly.
  {
    dxmt::PipelineCatalog bad_ver(99, 320);
    assert(!bad_ver.loadFromFile(path));
    assert(bad_ver.size() == 0);
  }

  // Reloading in next run triggers prewarm the moment all ingredients are loaded.
  {
    dxmt::PipelineCatalog reader(42, 320);
    assert(reader.loadFromFile(path));
    assert(reader.size() == 2);

    // Loading PS alone triggers nothing.
    auto ready = reader.onPixelShaderLoaded(r1.ps_sha1);
    assert(ready.empty());

    // Loading VS immediately triggers r2 (which has no PS/IL), but not r1 yet (missing IL).
    ready = reader.onVertexShaderLoaded(r1.vs_sha1);
    assert(ready.size() == 1 && ready[0] == r2);

    // Loading IL now completes r1's ingredients and triggers r1 exactly once.
    ready = reader.onInputLayoutLoaded(r1.il_sha1);
    assert(ready.size() == 1 && ready[0] == r1);

    // Re-notifying must not trigger duplicates.
    assert(reader.onVertexShaderLoaded(r1.vs_sha1).empty());
    assert(reader.onInputLayoutLoaded(r1.il_sha1).empty());
  }

  // Corrupted payload must fail checksum validation cleanly.
  {
    FILE *f = std::fopen(path.c_str(), "r+b");
    assert(f != nullptr);
    std::fseek(f, -1, SEEK_END);
    int b = std::fgetc(f);
    std::fseek(f, -1, SEEK_END);
    std::fputc(b ^ 0xFF, f);
    std::fclose(f);

    dxmt::PipelineCatalog corrupt(42, 320);
    assert(!corrupt.loadFromFile(path));
    assert(corrupt.size() == 0);
  }

  std::remove(path.c_str());
}
