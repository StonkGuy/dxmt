#include "../../src/dxmt/dxmt_tasks.hpp"
#include <cassert>
#include <chrono>
#include <future>
#include <thread>
#include <vector>

void dxmt::Logger::warn(const std::string &) {}

// Tasks that block until released, so every submit finds all workers busy and asks for another one.
struct Task {
  std::shared_future<void> release;
  bool done = false;
};
template <> struct dxmt::task_trait<Task *> {
  Task *run_task(Task *task) {
    task->release.wait();
    return task;
  }
  bool get_done(Task *task) { return task->done; }
  void set_done(Task *task) { task->done = true; }
};

static uint64_t workers_after_burst(uint64_t limit) {
  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  std::vector<Task> tasks(16);
  dxmt::task_scheduler<Task *> scheduler(limit);
  for (auto &task : tasks) {
    task.release = released;
    scheduler.submit(&task);
    std::this_thread::sleep_for(std::chrono::milliseconds(5)); // let a worker pick it up
  }
  uint64_t threads = scheduler.thread_count();
  release.set_value();
  scheduler.shutdown();
  return threads;
}

int main() {
  // a limit bounds the workers however many CPUs the process is told about
  assert(workers_after_burst(3) == 3);
  assert(workers_after_burst(1) == 1);
  // 0 keeps upstream's choice: twice the CPU count, so a burst grows past the small limits above
  assert(workers_after_burst(0) == std::min<uint64_t>(16, dxmt::thread::hardware_concurrency() * 2));
}
