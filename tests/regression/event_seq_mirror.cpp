#include "../../src/dxmt/dxmt_event_seq_mirror.hpp"
#include "../../src/dxmt/dxmt_command_buffer_finish.hpp"
#include <cassert>
#include <cstdint>
#include <vector>

// The queue's shared event as Metal has it, counting how often it is asked (each one is a wmtr round trip).
struct FakeEvent {
  uint64_t value = 0;
  unsigned queries = 0;
  uint64_t signaledValue() { ++queries; return value; }
};

struct Logs {
  explicit operator bool() const { return false; }
  std::vector<int> elements() { return {}; }
};
// A command buffer that signals the event with its chunk's id when it completes; when it fails it signals
// only if signal_on_error is set (Metal does not document which).
struct FakeCommandBuffer {
  FakeEvent &event;
  uint64_t chunk_event_id;
  WMTCommandBufferStatus result;
  bool signal_on_error = false;
  bool done = false;
  WMTCommandBufferStatus status() { return done ? result : WMTCommandBufferStatusScheduled; }
  void waitUntilCompleted() {
    done = true;
    if (result == WMTCommandBufferStatusCompleted || signal_on_error)
      event.value = chunk_event_id;
  }
  Logs logs() { return {}; }
};

// what CommandQueue::WaitForFinishThread does for one chunk
static void finishChunk(dxmt::EventSeqMirror &mirror, FakeEvent &event, uint64_t chunk_event_id,
                        WMTCommandBufferStatus result, bool signal_on_error = false) {
  FakeCommandBuffer cmdbuf{event, chunk_event_id, result, signal_on_error};
  bool failed = false;
  dxmt::FinishCommandBuffer(cmdbuf, false, [&](auto &) { failed = true; }, [](auto &) {});
  mirror.chunkFinished(chunk_event_id, failed, event);
}

int main() {
  dxmt::EventSeqMirror mirror;
  FakeEvent event;
  assert(mirror.signaledValue() == 0);

  // chunks finishing in order: the copy follows the event, and reading it asks Metal nothing
  for (uint64_t id : {1, 2, 5}) {
    finishChunk(mirror, event, id, WMTCommandBufferStatusCompleted);
    for (int poll = 0; poll < 4; poll++)
      assert(mirror.signaledValue() == event.value);
  }
  assert(event.queries == 0);

  // a failed command buffer may not have signalled: the copy must not run ahead of the event,
  // and only the error path asks Metal
  finishChunk(mirror, event, 6, WMTCommandBufferStatusError);
  assert(event.value == 5 && mirror.signaledValue() == 5);
  assert(event.queries == 1);
  // a failed command buffer that did signal: a query issued in it must not stay pending
  // when no later chunk follows
  finishChunk(mirror, event, 7, WMTCommandBufferStatusError, true);
  assert(event.value == 7 && mirror.signaledValue() == 7);
  assert(event.queries == 2);
  // the next chunk that completes brings both forward
  finishChunk(mirror, event, 8, WMTCommandBufferStatusCompleted);
  assert(event.value == 8 && mirror.signaledValue() == 8);

  // never backwards
  mirror.chunkFinished(3, false, event);
  assert(mirror.signaledValue() == 8);
}
