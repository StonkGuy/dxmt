#include "../../src/dxmt/dxmt_event_rescue.hpp"
#include <cassert>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>

// The event ids of CommandQueue: one per chunk, taken early when a query is ended in it.
struct Queue {
  uint64_t current = 0, pending = 0, commits = 0;
  uint64_t end() { return pending ? pending : pending = ++current; }
  uint64_t commit() {
    const uint64_t id = pending ? pending : ++current;
    pending = 0;
    commits++;
    return id;
  }
};

// A caller polls with DONOTFLUSH while it keeps drawing; the GPU signals the event `latency` looks after its chunk was
// committed. Returns the commits the looks made.
template <typename Policy>
static uint64_t poll(unsigned latency, bool committed_by_app, Policy needs_commit) {
  Queue queue;
  const uint64_t event = queue.end();
  uint64_t signaled = 0, by_app = 0;
  unsigned age = 0;
  bool submitted = false;
  if (committed_by_app) {
    submitted = queue.commit() == event;
    by_app = 1;
  }
  for (unsigned look = 0; signaled < event; look++) {
    assert(look < 1000 && "a caller that only polls must get its event");
    if (submitted && ++age > latency)
      signaled = event;
    else if (needs_commit(event, queue.pending))
      submitted |= queue.commit() >= event;
  }
  return queue.commits - by_app;
}

static std::string read(const char *path) {
  std::ifstream file(path);
  assert(file);
  return {std::istreambuf_iterator<char>(file), {}};
}

int main(int argc, char **argv) {
  using dxmt::StalledEventNeedsCommit;
  const auto always = [](uint64_t, uint64_t) { return true; };

  // committed once if nobody else does, never if the application already did, however long the GPU takes
  assert(poll(100, false, StalledEventNeedsCommit) == 1);
  assert(poll(100, true, StalledEventNeedsCommit) == 0);
  assert(poll(0, false, StalledEventNeedsCommit) == 1);
  // what a commit at every stalled look costs: one per look
  assert(poll(100, true, always) == 100);

  // an older event stays committed while a later query is ended in the chunk being recorded
  Queue queue;
  const uint64_t first = queue.end();
  assert(queue.end() == first);
  queue.commit();
  assert(!StalledEventNeedsCommit(first, queue.pending));
  const uint64_t second = queue.end();
  assert(second > first);
  assert(!StalledEventNeedsCommit(first, queue.pending));
  assert(StalledEventNeedsCommit(second, queue.pending));

  // GetData asks before it drops DONOTFLUSH for an event query
  assert(argc == 2);
  const auto source = read(argv[1]);
  const auto stall = source.find("case EventState::Stall:");
  assert(stall != std::string::npos);
  const auto body = source.substr(stall, source.find("case EventState::Signaled:", stall) - stall);
  const auto ask = body.find("cmd_queue.StalledEventNeedsCommit(");
  assert(ask != std::string::npos && ask < body.find("GetDataFlags &= ~D3D11_ASYNC_GETDATA_DONOTFLUSH"));
}
