/*
 * Copyright 2026 Feifan He for CodeWeavers
 * Copyright 2026 Marc-Aurel Zent for CodeWeavers
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include "dxmt_command_queue.hpp"
#include "dxmt_buffer_pool.hpp"
#include "dxmt_command_buffer_finish.hpp"
#include "Metal.hpp"
#include "config/config.hpp"
#include "dxgi.h"
#include "dxmt_statistics.hpp"
#include <algorithm>
#include "util_env.hpp"
#include "util_win32_compat.h"
#include <atomic>

#define ASYNC_ENCODING 1

namespace dxmt {

void *
CommandChunk::allocate_cpu_heap_slow(size_t size, size_t alignment) {
  constexpr size_t kChunkSliceSize = 65536;
  constexpr size_t kChunkSliceAlign = 64;
  if (unlikely(size > 32768 || alignment > kChunkSliceAlign))
    return queue->AllocateCommandData(size, alignment);
  void *slice = queue->AllocateCommandData(kChunkSliceSize, kChunkSliceAlign);
  if (unlikely(!slice))
    return nullptr;
  cpu_cursor_ = static_cast<char *>(slice);
  cpu_end_ = cpu_cursor_ + kChunkSliceSize;
  const uintptr_t cur = reinterpret_cast<uintptr_t>(cpu_cursor_);
  const uintptr_t mask = alignment - 1;
  const uintptr_t aligned = (cur + mask) & ~mask;
  cpu_cursor_ = reinterpret_cast<char *>(aligned + size);
  return reinterpret_cast<void *>(aligned);
}

CommandQueue::CommandQueue(WMT::Device device) :
    encodeThread([this]() { this->EncodingThread(); }),
    finishThread([this]() { this->WaitForFinishThread(); }),
    device(device),
    commandQueue(device.newCommandQueue(kCommandChunkCount)),
    shared_event_listener(SharedEventListener_create()),
    event_listener_thread([this]() { SharedEventListener_start(this->shared_event_listener); }),
    staging_allocator({
        device,
        StagingBufferResourceOptions(device, WMTResourceOptionCPUCacheModeWriteCombined),
        kStagingBufferPlaced
    }),
    copy_temp_allocator({device, WMTResourceHazardTrackingModeUntracked | WMTResourceStorageModePrivate}),
    argbuf_allocator({
        device,
        WMTResourceHazardTrackingModeUntracked | WMTResourceCPUCacheModeWriteCombined | WMTResourceStorageModeShared,
        kStagingBufferPlaced
    }),
    cpu_command_allocator({}),
    reftracker_storage_allocator({}),
    cmd_library(device),
    argument_encoding_ctx(*this, device, cmd_library),
    initializer(device),
    counter_pool(device) {
  uint64_t os_major = 0, os_minor = 0, os_patch = 0;
  WMTGetOSVersion(&os_major, &os_minor, &os_patch);
  if (os_major >= 15 && env::getEnvVar("DXMT_RESIDENCY_SET") != "0") {
    WMT::Reference<WMT::Error> err;
    auto set = device.newResidencySet(0, err);
    if (set != nullptr) {
      auto mib_to_bytes = [](int32_t mib) -> uint64_t {
        return mib > 0 ? (static_cast<uint64_t>(mib) << 20) : 0ull;
      };
      ResidencyBudget budget;
      int32_t max_alloc_mib = Config::getInstance().getOption<int32_t>("dxmt.residencyMaxAllocMiB", 32);
      budget.max_alloc_bytes = mib_to_bytes(max_alloc_mib);

      int32_t max_total_mib = Config::getInstance().getOption<int32_t>("dxmt.residencyMaxTotalMiB", 0);
      if (max_total_mib == 0) {
        uint64_t rec_bytes = device.recommendedMaxWorkingSetSize();
        budget.max_total_bytes =
            rec_bytes > 0
                ? std::max<uint64_t>(512ull << 20, std::min<uint64_t>(rec_bytes / 4, 2ull << 30))
                : (1536ull << 20);
      } else {
        budget.max_total_bytes = mib_to_bytes(max_total_mib);
      }

      int32_t max_pending_removal_mib =
          Config::getInstance().getOption<int32_t>("dxmt.residencyMaxPendingRemovalMiB", 16);
      budget.max_pending_removal_bytes = mib_to_bytes(max_pending_removal_mib);

      commandQueue.addResidencySet(set);
      residency_set = new ResidencySetTracker(std::move(set), budget);
      argument_encoding_ctx.setResidencySet(residency_set.ptr());
    } else {
      WARN("Failed to create MTLResidencySet: ", err.description().getUTF8String());
    }
  }

  visibility_pool_ = new VisibilityBufferPool(
#ifdef __i386__
      [](void *p) { wsi::aligned_free(p); }
#else
      nullptr
#endif
  );

  for (unsigned i = 0; i < kCommandChunkCount; i++) {
    auto &chunk = chunks[i];
    chunk.queue = this;
    chunk.reset();
  };
  event = device.newSharedEvent();

  int32_t latency_cap = Config::getInstance().getOption<int32_t>("dxgi.maxFrameLatency", 0);
  if (latency_cap >= 1 && latency_cap <= DXGI_MAX_SWAP_CHAIN_BUFFERS)
    max_latency_cap_ = latency_cap;

  std::string env = env::getEnvVar("DXMT_CAPTURE_FRAME");

  if (!env.empty()) {
    try {
      capture_state.scheduleNextFrameCapture(std::stoull(env));
    } catch (const std::invalid_argument &) {
    }
  }
}

CommandQueue::~CommandQueue() {
  TRACE("Destructing command queue");
  stopped.store(true);
  ready_for_encode++;
  ready_for_commit++;
  SharedEventListener_destroy(shared_event_listener);
  /* Wake both threads until they have left their loops, not once: a wakeup can be lost. */
  while (!encode_exited.load() || !finish_exited.load()) {
    ready_for_encode.notify_all();
    ready_for_commit.notify_all();
    if (!encode_exited.load() || !finish_exited.load())
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  encodeThread.join();
  finishThread.join();
  for (unsigned i = 0; i < kCommandChunkCount; i++) {
    auto &chunk = chunks[i];
    initializer.retireBatch(chunk.init_batch);
    chunk.reset();
  };
  argument_encoding_ctx.clearState(true);
  if (visibility_pool_.ptr())
    visibility_pool_->shutdown();
  counter_pool.clear();
  argument_encoding_ctx.setResidencySet(nullptr);
  if (residency_set.ptr()) {
    GlobalBufferPool().detachResidencySet(residency_set.ptr());
    residency_set->commit();
  }
  event_listener_thread.join();
  TRACE("Destructed command queue");
}

void
CommandQueue::CommitCurrentChunk() {
  auto& statistics = CurrentFrameStatistics();
#if ASYNC_ENCODING
  auto t0 = clock::now();
  for (;;) {
    auto ongoing = chunk_ongoing.load(std::memory_order_acquire);
    while (ongoing >= kCommandChunkCount - 1) {
      chunk_ongoing.wait(ongoing, std::memory_order_acquire);
      ongoing = chunk_ongoing.load(std::memory_order_acquire);
    }
    if (chunk_ongoing.compare_exchange_weak(
            ongoing, ongoing + 1, std::memory_order_acq_rel,
            std::memory_order_acquire))
      break;
  }
  auto t1 = clock::now();
  statistics.commit_interval += (t1 - t0);
#endif

  auto chunk_id = ready_for_encode.load(std::memory_order_relaxed);
  auto &chunk = chunks[chunk_id % kCommandChunkCount];
  chunk.chunk_id = chunk_id;
  chunk.chunk_event_id = pending_chunk_event_id_ ? pending_chunk_event_id_ : GetNextEventSeqId();
  pending_chunk_event_id_ = 0;
  chunk.frame_ = frame_count;
  chunk.init_batch = initializer.takePendingBatch();
  statistics.command_buffer_count++;
#if ASYNC_ENCODING
  ready_for_encode.fetch_add(1, std::memory_order_release);
  ready_for_encode.notify_one();

#else
  CommitChunkInternal(chunk, ready_for_encode.fetch_add(1, std::memory_order_relaxed));
#endif

  cpu_command_allocator.free_blocks(cpu_coherent.signaledValue());
}

void
CommandQueue::CommitChunkInternal(CommandChunk &chunk, uint64_t seq) {

  auto pool = WMT::MakeAutoreleasePool();

  switch (capture_state.getNextAction(chunk.frame_)) {
  case CaptureState::NextAction::StartCapture: {
    WMTCaptureInfo info;
    auto capture_mgr = WMT::CaptureManager::sharedCaptureManager();
    info.capture_object = device;
    info.destination = WMTCaptureDestinationGPUTraceDocument;
    char filename[1024];
    std::time_t now;
    std::time(&now);
    std::strftime(filename, 1024, "_%H'%M'%S_%m-%d-%y.gputrace", std::localtime(&now));
    std::string capture_dir = env::getEnvVar("DXMT_CAPTURE_DIR");
    std::string capture_base = env::getExeBaseName() + "_F." + std::to_string(chunk.frame_) + filename;
    std::string fileUrl =
        !capture_dir.empty() ? (capture_dir + "/" + capture_base) : env::getUnixPath(capture_base);
    WARN("A new capture will be saved to ", fileUrl);
    info.output_url.set(fileUrl.c_str());

    capture_mgr.startCapture(info);
    break;
  }
  case CaptureState::NextAction::StopCapture: {
    auto capture_mgr = WMT::CaptureManager::sharedCaptureManager();
    capture_mgr.stopCapture();
    break;
  }
  case CaptureState::NextAction::Nothing: {
    if (capture_state.shouldCaptureNextFrame()) {
      capture_state.scheduleNextFrameCapture(chunk.frame_ + 1);
    }
    break;
  }
  }

  auto cmdbuf = commandQueue.commandBuffer();
  chunk.attached_cmdbuf = cmdbuf;
  if (chunk.init_batch.upload_queue_wait_seq_id) {
    cmdbuf.encodeWaitForEvent(initializer.event(), chunk.init_batch.upload_queue_wait_seq_id);
  }
  if (!chunk.init_batch.empty()) {
    initializer.encodeBatch(chunk.init_batch, cmdbuf);
    this->argument_encoding_ctx.barrierOnQueue(cmdbuf);
  }
  chunk.encode(chunk.attached_cmdbuf, this->argument_encoding_ctx);
  if (residency_set.ptr()) {
    if ((seq % 300) == 0)
      residency_set->advanceEpochAndEvict(cpu_coherent.signaledValue(), seq);
    residency_set->commitBeforeCommandBuffer();
  }
  cmdbuf.commit();

  ready_for_commit.fetch_add(1, std::memory_order_release);
  ready_for_commit.notify_one();
}

uint32_t
CommandQueue::EncodingThread() {
#if ASYNC_ENCODING
  env::setThreadName("dxmt-encode-thread");
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
  uint64_t internal_seq = 1;
  while (!stopped.load()) {
    ready_for_encode.wait(internal_seq, std::memory_order_acquire);
    if (stopped.load())
      break;
    // perform...
    auto &chunk = chunks[internal_seq % kCommandChunkCount];
    CommitChunkInternal(chunk, internal_seq);
    internal_seq++;
  }
  TRACE("encoder thread gracefully terminates");
#endif
  encode_exited.store(true);
  return 0;
}

uint32_t
CommandQueue::WaitForFinishThread() {
  env::setThreadName("dxmt-finish-thread");
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
  uint64_t internal_seq = 1;
  while (!stopped.load()) {
    ready_for_commit.wait(internal_seq, std::memory_order_acquire);
    if (stopped.load())
      break;
    auto &chunk = chunks[internal_seq % kCommandChunkCount];
    bool failed = false;
    FinishCommandBuffer(
        chunk.attached_cmdbuf, Logger::logLevel() <= LogLevel::Debug,
        [&](auto &cmdbuf) {
          failed = true;
          ERR("Device error at frame ", chunk.frame_, ": ", cmdbuf.error().description().getUTF8String());
        },
        [&](auto &log) { ERR("Frame ", chunk.frame_, ": ", log.description().getUTF8String()); });
    signaled_event_seq.chunkFinished(chunk.chunk_event_id, failed, event);

    if (chunk.signal_frame_latency_fence_ != ~0ull)
      frame_latency_fence_.signal(chunk.signal_frame_latency_fence_);

    initializer.retireBatch(chunk.init_batch);
    chunk.reset();
    cpu_coherent.signal(internal_seq);
    auto remaining = chunk_ongoing.fetch_sub(1, std::memory_order_release) - 1;
    chunk_ongoing.notify_one();
    if (remaining == 0 && residency_set.ptr())
      residency_set->commitOnIdle();

    staging_allocator.free_blocks(internal_seq);
    copy_temp_allocator.free_blocks(internal_seq);
    argbuf_allocator.free_blocks(internal_seq);

    internal_seq++;
  }
  TRACE("finishing thread gracefully terminates");
  finish_exited.store(true);
  return 0;
}

void
CommandQueue::RetainSlow(uint64_t seq, Allocation *allocation) {
  auto &chunk = chunks[seq % kCommandChunkCount];
  auto &tracker = chunk.ref_tracker;
  constexpr size_t block_size = decltype(reftracker_storage_allocator)::block_size;
  while (unlikely(!tracker.track(allocation))) {
    auto [temp_buffer, _] = reftracker_storage_allocator.allocate(seq, cpu_coherent.signaledValue(), block_size, 1);
    if (unlikely(!temp_buffer.ptr)) {
      ERR("CommandQueue::Retain: failed to allocate reftracker storage");
      break;
    }
    tracker.addStorage(temp_buffer.ptr, block_size);
  }
}

} // namespace dxmt
