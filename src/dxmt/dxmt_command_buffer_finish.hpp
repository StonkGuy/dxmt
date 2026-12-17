#pragma once

#include "winemetal.h"

namespace dxmt {

/**
 * Waits for a committed command buffer, then reports a device error and its logs.
 *
 * Each query is a round trip to Metal when the driver is remoted (wmtr), and this runs for every
 * command chunk, so the status is read once (twice when the buffer was still scheduled) and the
 * logs only when they can hold something worth printing: after an error, or when the log level
 * asks for debug output (Metal also attaches shader validation messages to buffers that completed).
 */
template <typename CommandBuffer, typename OnError, typename OnLog>
void
FinishCommandBuffer(CommandBuffer &cmdbuf, bool want_logs, OnError &&on_error, OnLog &&on_log) {
  auto status = cmdbuf.status();
  if (status <= WMTCommandBufferStatusScheduled) {
    cmdbuf.waitUntilCompleted();
    status = cmdbuf.status();
  }
  if (status == WMTCommandBufferStatusError)
    on_error(cmdbuf);
  else if (!want_logs)
    return;
  if (auto logs = cmdbuf.logs()) {
    for (auto &log : logs.elements())
      on_log(log);
  }
}

} // namespace dxmt
