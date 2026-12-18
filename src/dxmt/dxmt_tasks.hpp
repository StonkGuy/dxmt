#pragma once
#include <algorithm>

#include "thread.hpp"
#include "util_win32_compat.h"
#include <atomic>
#include <deque>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace dxmt {

using LowPriorityCompileHook = void (*)(bool);

inline std::atomic<LowPriorityCompileHook> g_low_priority_compile_hook{nullptr};
inline thread_local bool g_low_priority_compile_thread = false;

inline void
SetLowPriorityCompileHook(LowPriorityCompileHook hook) noexcept {
  g_low_priority_compile_hook.store(hook, std::memory_order_release);
}

inline bool
IsLowPriorityCompileThread() noexcept {
  return g_low_priority_compile_thread;
}

class ScopedLowPriorityCompile {
public:
  explicit ScopedLowPriorityCompile(bool low_priority) :
      prev_(g_low_priority_compile_thread),
      hook_(g_low_priority_compile_hook.load(std::memory_order_acquire)) {
    g_low_priority_compile_thread = low_priority;
    if (hook_ && low_priority != prev_)
      hook_(low_priority);
  }
  ~ScopedLowPriorityCompile() {
    bool cur = g_low_priority_compile_thread;
    g_low_priority_compile_thread = prev_;
    if (hook_ && prev_ != cur)
      hook_(prev_);
  }
  ScopedLowPriorityCompile(const ScopedLowPriorityCompile &) = delete;
  ScopedLowPriorityCompile &operator=(const ScopedLowPriorityCompile &) = delete;

private:
  bool prev_;
  LowPriorityCompileHook hook_;
};

template <typename Task> struct task_trait {
  Task run_task(Task task);
  bool get_done(Task task);
  void set_done(Task task);
};

template <typename Task> class task_scheduler {
public:
  static constexpr uint64_t kMaxPrewarmInFlight = 3;

  void submit(Task task);
  void submit_low_priority(Task task);
  void promote(Task task);

  /* thread_limit: most compile workers; 0 = auto (clamped to [2, 6] on macOS / <=12-core CPUs) */

  explicit task_scheduler(uint64_t thread_limit = 0, uint64_t max_low_priority_inflight = kMaxPrewarmInFlight);

  uint64_t thread_count();
  ~task_scheduler();
  // Called by the owner before destroying the objects referenced by tasks.
  // Queued work may be abandoned; running work is joined before returning.
  void shutdown();

  uint64_t
  get_running_threads() {
    return running.load(std::memory_order_relaxed);
  }

  bool
  has_active_high_priority_work() {
    std::lock_guard<dxmt::mutex> lock(worker_mutex_);
    return (running.load(std::memory_order_relaxed) > low_priority_running_) || !task_queue_.empty() ||
           !task_continuation_queue_.empty();
  }

  size_t
  promoted_task_count() {
    std::lock_guard<dxmt::mutex> lock(worker_mutex_);
    return promoted_tasks_.size();
  }

private:
  void worker_func();
  void maybe_spawn_worker_locked(uint64_t limit, uint64_t desired_threads);

  dxmt::mutex worker_mutex_;
  dxmt::condition_variable worker_cond_;
  std::queue<Task> task_queue_;
  std::queue<Task> task_continuation_queue_;
  std::deque<Task> low_priority_queue_;

  // Lock order: deps_mutex_ -> worker_mutex_ (never the reverse).
  std::unordered_set<Task> promoted_tasks_;

  dxmt::mutex deps_mutex_;
  std::unordered_multimap<Task, std::pair<Task, bool>> task_continuation_;

  std::vector<dxmt::thread> workers_;

  std::atomic_bool destroyed = false;
  std::atomic_uint64_t running = 0;
  uint64_t low_priority_running_ = 0;
  uint64_t threads;
  uint64_t max_threads;
  uint64_t max_low_priority_inflight_;
};

template <typename Task>
task_scheduler<Task>::task_scheduler(uint64_t thread_limit, uint64_t max_low_priority_inflight) {
  const uint64_t hw = std::max<uint64_t>(dxmt::thread::hardware_concurrency(), 1u);
#ifdef __APPLE__
  const uint64_t default_threads = std::clamp<uint64_t>(hw / 2, 2u, 6u);
#else
  const uint64_t default_threads = hw <= 12 ? std::clamp<uint64_t>(hw / 2, 2u, 6u) : hw * 2;
#endif
  max_threads = thread_limit ? thread_limit : default_threads;
  max_low_priority_inflight_ =
      std::min<uint64_t>(max_low_priority_inflight ? max_low_priority_inflight : max_threads, max_threads);
  workers_.reserve(max_threads);
  threads = std::min<uint64_t>(2, max_threads);

  for (unsigned i = 0; i < threads; i++) {
    workers_.emplace_back([this]() { worker_func(); });
  }
}

template <typename Task> uint64_t task_scheduler<Task>::thread_count() {
  std::lock_guard<dxmt::mutex> lock(worker_mutex_);
  return threads;
}

template <typename Task> task_scheduler<Task>::~task_scheduler() {
  shutdown();
}

template <typename Task> void task_scheduler<Task>::shutdown() {
  {
    std::lock_guard<dxmt::mutex> lock(worker_mutex_);
    destroyed.store(true);
  }
  worker_cond_.notify_all();

  for (auto &worker : workers_) {
    if (worker.joinable())
      worker.join();
  }

  workers_.clear();
}

template <typename Task>
void
task_scheduler<Task>::worker_func() {
  struct task_trait<Task> task_trait;
  std::vector<std::pair<Task, bool>> continuation_buffer;
  int current_priority = THREAD_PRIORITY_NORMAL;
  while (!destroyed.load()) {
    Task task;
    bool is_low_priority = false;
    {
      std::unique_lock<dxmt::mutex> lock(worker_mutex_);

      auto has_work = [this]() {
        return destroyed.load() || !task_continuation_queue_.empty() || !task_queue_.empty() ||
               (!low_priority_queue_.empty() && low_priority_running_ < max_low_priority_inflight_);
      };
      if (!has_work()) {
        worker_cond_.wait(lock, has_work);
      }

      if (destroyed.load())
        break;

      if (!task_continuation_queue_.empty()) {
        task = task_continuation_queue_.front();
        task_continuation_queue_.pop();
      } else if (!task_queue_.empty()) {
        task = task_queue_.front();
        task_queue_.pop();
      } else if (!low_priority_queue_.empty() && low_priority_running_ < max_low_priority_inflight_) {
        task = low_priority_queue_.front();
        low_priority_queue_.pop_front();
        is_low_priority = true;
        ++low_priority_running_;
      } else {
        continue;
      }
      running.fetch_add(1, std::memory_order_relaxed);
    }
    int desired_priority = is_low_priority ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_ABOVE_NORMAL;
    if (desired_priority != current_priority) {
      SetThreadPriority(GetCurrentThread(), desired_priority);
      current_priority = desired_priority;
    }
    bool accounted_done = false;
    {
      ScopedLowPriorityCompile low_prio_scope(is_low_priority);
      while (true) {
        Task continuation = task_trait.run_task(task);
        if (continuation == task) {
          std::unique_lock<dxmt::mutex> deps_lock(deps_mutex_);
          auto range = task_continuation_.equal_range(continuation);
          for (auto itr = range.first; itr != range.second; ++itr) {
            continuation_buffer.push_back(itr->second);
          }
          task_continuation_.erase(range.first, range.second);
          task_trait.set_done(continuation);

          std::unique_lock<dxmt::mutex> worker_lock(worker_mutex_);
          promoted_tasks_.erase(continuation);
          for (auto &[cont_task, cont_low_prio] : continuation_buffer) {
            if (promoted_tasks_.erase(cont_task) > 0)
              cont_low_prio = false;
          }
          deps_lock.unlock();

          if (is_low_priority) {
            --low_priority_running_;
            is_low_priority = false;
          }
          const uint64_t cur_running = running.fetch_sub(1, std::memory_order_relaxed) - 1;
          accounted_done = true;

          size_t pushed_high = 0;
          size_t pushed_low = 0;
          if (!continuation_buffer.empty()) {
            for (auto &[cont_task, cont_low_prio] : continuation_buffer) {
              if (cont_low_prio) {
                low_priority_queue_.push_back(cont_task);
                ++pushed_low;
              } else {
                task_continuation_queue_.push(cont_task);
                ++pushed_high;
              }
            }
            continuation_buffer.clear();
            if (pushed_high > 0) {
              maybe_spawn_worker_locked(
                  max_threads, cur_running + task_continuation_queue_.size() + task_queue_.size()
              );
            } else if (pushed_low > 0) {
              const uint64_t low_avail =
                  low_priority_running_ < max_low_priority_inflight_
                      ? (max_low_priority_inflight_ - low_priority_running_)
                      : 0;
              const uint64_t pending_low = std::min<uint64_t>(low_priority_queue_.size(), low_avail);
              maybe_spawn_worker_locked(
                  std::min(max_threads, max_low_priority_inflight_), cur_running + pending_low
              );
            }
          }
          const size_t total_wake = pushed_high + pushed_low + (!low_priority_queue_.empty() ? 1u : 0u);
          worker_lock.unlock();
          if (total_wake == 1)
            worker_cond_.notify_one();
          else if (total_wake > 1)
            worker_cond_.notify_all();
        } else {
          std::unique_lock<dxmt::mutex> lock(deps_mutex_);
          // spurious dependency
          if (task_trait.get_done(continuation)) {
            continue;
          }
          task_continuation_.insert({continuation, {task, is_low_priority}});
        }
        break;
      }
    }
    if (!accounted_done) {
      bool notify_low = false;
      {
        std::lock_guard<dxmt::mutex> lock(worker_mutex_);
        if (is_low_priority) {
          --low_priority_running_;
          notify_low = !low_priority_queue_.empty();
        }
        running.fetch_sub(1, std::memory_order_relaxed);
      }
      if (notify_low)
        worker_cond_.notify_one();
    }
  }
};

template <typename Task>
void
task_scheduler<Task>::maybe_spawn_worker_locked(uint64_t limit, uint64_t desired_threads) {
  if (destroyed.load())
    return;
  const uint64_t target = std::min(limit, desired_threads);
  while (threads < target) {
    workers_.emplace_back([this]() { worker_func(); });
    threads++;
  }
}

template <typename Task>
void
task_scheduler<Task>::submit(Task task) {
  std::unique_lock<dxmt::mutex> lock(worker_mutex_);
  if (destroyed.load())
    return;
  task_queue_.push(task);

  if (running.load(std::memory_order_relaxed) == threads && threads < max_threads) {
    maybe_spawn_worker_locked(max_threads, threads + 1);
  }

  worker_cond_.notify_one();
}

template <typename Task>
void
task_scheduler<Task>::submit_low_priority(Task task) {
  std::unique_lock<dxmt::mutex> lock(worker_mutex_);
  if (destroyed.load())
    return;
  low_priority_queue_.push_back(task);

  const uint64_t limit = std::min(max_threads, max_low_priority_inflight_);
  if (running.load(std::memory_order_relaxed) == threads && threads < limit) {
    maybe_spawn_worker_locked(limit, threads + 1);
  }

  worker_cond_.notify_one();
}

template <typename Task>
void
task_scheduler<Task>::promote(Task task) {
  struct task_trait<Task> task_trait;
  std::unique_lock<dxmt::mutex> deps_lock(deps_mutex_);
  if (task_trait.get_done(task))
    return;
  std::unique_lock<dxmt::mutex> worker_lock(worker_mutex_);
  if (destroyed.load())
    return;
  for (auto it = low_priority_queue_.begin(); it != low_priority_queue_.end(); ++it) {
    if (*it == task) {
      low_priority_queue_.erase(it);
      task_queue_.push(task);
      if (running.load(std::memory_order_relaxed) == threads && threads < max_threads) {
        maybe_spawn_worker_locked(max_threads, threads + 1);
      }
      worker_cond_.notify_one();
      return;
    }
  }
  promoted_tasks_.insert(task);
  for (auto &[dep, waiting] : task_continuation_) {
    if (waiting.first == task)
      waiting.second = false;
  }
}

}; // namespace dxmt
