#pragma once
#include <cstdint>

namespace dxmt {

/**
Whether a look at an event query that keeps failing has to commit the chunk being recorded.

A caller that only polls with D3D11_ASYNC_GETDATA_DONOTFLUSH would wait forever if the chunk that signals its event
was never committed, so a stalled look commits it. Once that chunk is committed the event is on its way to the GPU:
committing whatever was recorded since brings it no closer and only splits the frame's render passes.

\param event_id the event the query was issued with
\param pending_chunk_event_id the event of the chunk being recorded, 0 if no query asked for it yet
*/
constexpr bool
StalledEventNeedsCommit(uint64_t event_id, uint64_t pending_chunk_event_id) {
  return pending_chunk_event_id != 0 && event_id >= pending_chunk_event_id;
}

} // namespace dxmt
