#pragma once

#include <atomic>
#include <cstdint>

namespace dxmt {

/**
 * CPU-side copy of the value a command queue's shared event has reached.
 *
 * Every command chunk signals the queue's event with its own id as the last thing its command buffer
 * does (event queries signal smaller ids earlier in the same buffer), and the finishing thread sees
 * each buffer complete, in order. So once a chunk has finished without a device error the event is
 * known to be at least at that chunk's id, and D3D11 event queries can be answered from here instead
 * of asking Metal, which is a round trip for every GetData when the driver is remoted (wmtr): Unity
 * polls its frame queries several times a frame.
 *
 * The copy never runs ahead of the event: a chunk whose command buffer failed may or may not have
 * signalled, so for that chunk the event itself is asked once (error path only). Otherwise a query
 * issued in a failed chunk with no later work would stay pending forever.
 */
class EventSeqMirror {
public:
  template <typename Event>
  void
  chunkFinished(uint64_t chunk_event_id, bool failed, Event &event) {
    advance(failed ? event.signaledValue() : chunk_event_id);
  }

  uint64_t
  signaledValue() const {
    return value_.load(std::memory_order_acquire);
  }

private:
  void
  advance(uint64_t value) {
    if (value > value_.load(std::memory_order_relaxed))
      value_.store(value, std::memory_order_release);
  }

  /* written by the finishing thread only */
  std::atomic<uint64_t> value_ = 0;
};

} // namespace dxmt
