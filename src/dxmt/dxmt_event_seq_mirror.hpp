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
 * The copy never runs ahead of the event: a chunk whose command buffer failed may not have signalled,
 * so it does not advance the copy; the next chunk that completes does.
 */
class EventSeqMirror {
public:
  void
  chunkFinished(uint64_t chunk_event_id, bool failed) {
    if (failed)
      return;
    if (chunk_event_id > value_.load(std::memory_order_relaxed))
      value_.store(chunk_event_id, std::memory_order_release);
  }

  uint64_t
  signaledValue() const {
    return value_.load(std::memory_order_acquire);
  }

private:
  /* written by the finishing thread only */
  std::atomic<uint64_t> value_ = 0;
};

} // namespace dxmt
