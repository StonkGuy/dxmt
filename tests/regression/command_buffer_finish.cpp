#include "../../src/dxmt/dxmt_command_buffer_finish.hpp"
#include <cassert>
#include <vector>

// A command buffer that counts the queries FinishCommandBuffer makes (each one is a wmtr round trip).
struct Log {};
struct Logs {
  std::vector<Log> entries;
  explicit operator bool() const { return !entries.empty(); }
  std::vector<Log> &elements() { return entries; }
};
struct FakeCommandBuffer {
  WMTCommandBufferStatus initial, completed;
  unsigned status_calls = 0, waits = 0, log_calls = 0;
  WMTCommandBufferStatus status() { return ++status_calls == 1 && !waits ? initial : completed; }
  void waitUntilCompleted() { ++waits; }
  Logs logs() { ++log_calls; return Logs{{Log{}, Log{}}}; }
};

static FakeCommandBuffer finish(WMTCommandBufferStatus initial, WMTCommandBufferStatus completed, bool want_logs,
                                unsigned &errors, unsigned &logs) {
  FakeCommandBuffer cmdbuf{initial, completed};
  dxmt::FinishCommandBuffer(cmdbuf, want_logs, [&](auto &) { ++errors; }, [&](auto &) { ++logs; });
  return cmdbuf;
}

int main() {
  unsigned errors = 0, logs = 0;
  // a completed buffer at the default log level: one status query, no log queries
  auto c = finish(WMTCommandBufferStatusCompleted, WMTCommandBufferStatusCompleted, false, errors, logs);
  assert(c.status_calls == 1 && c.waits == 0 && c.log_calls == 0 && errors == 0 && logs == 0);
  // still scheduled: waits, then reads the final status once more
  c = finish(WMTCommandBufferStatusScheduled, WMTCommandBufferStatusCompleted, false, errors, logs);
  assert(c.status_calls == 2 && c.waits == 1 && c.log_calls == 0 && errors == 0);
  // an error is reported with its logs at any log level
  c = finish(WMTCommandBufferStatusScheduled, WMTCommandBufferStatusError, false, errors, logs);
  assert(c.waits == 1 && c.log_calls == 1 && errors == 1 && logs == 2);
  // debug logging: logs of a completed buffer are read too (shader validation messages)
  c = finish(WMTCommandBufferStatusCompleted, WMTCommandBufferStatusCompleted, true, errors, logs);
  assert(c.status_calls == 1 && c.log_calls == 1 && errors == 1 && logs == 4);
}
