#pragma once

#include "Metal.hpp"
#include "config/config.hpp"
#include "log/log.hpp"
#include "thread.hpp"
#include "util_math.hpp"
#include "wsi_platform.hpp"
#include <algorithm>
#include <cstring>
#include <deque>
#include <mutex>

#ifndef DXMT_PAGE_SIZE
#define DXMT_PAGE_SIZE 4096
#endif

namespace dxmt {

#ifdef __i386__
inline constexpr bool kStagingBufferPlaced = true;
#else
inline constexpr bool kStagingBufferPlaced = false;
#endif

/** Returns true when temporary staging allocations should use MTLStorageModeShared. */
inline bool
UseSharedStagingBuffers(WMT::Device device) {
  return Config::getInstance().getOption<bool>("dxmt.sharedStagingBuffers", true) && device.hasUnifiedMemory();
}

/** Computes Metal resource options for temporary CPU->GPU staging buffers. */
inline WMTResourceOptions
StagingBufferResourceOptions(
    WMT::Device device, WMTResourceOptions extra_options = WMTResourceOptionCPUCacheModeDefault
) {
  return static_cast<WMTResourceOptions>(
      extra_options | WMTResourceHazardTrackingModeUntracked |
      (UseSharedStagingBuffers(device) ? WMTResourceStorageModeShared : WMTResourceStorageModeManaged)
  );
}

/** Writes a contiguous staging slice via direct memcpy when mapped, or updateContents fallback. */
inline void
WriteStagingData(
    WMT::Buffer buffer, uint64_t offset, void *mapped, bool is_managed, const void *src, size_t length
) {
  if (!length)
    return;
  if (mapped) {
    std::memcpy(mapped, src, length);
    if (is_managed)
      buffer.didModifyRange(offset, length);
    return;
  }
  buffer.updateContents(offset, src, length);
}

/** Writes a 2D/3D strided staging upload via direct memcpy and a single didModifyRange if managed. */
inline void
WriteStagingData3D(
    WMT::Buffer buffer, uint64_t offset, void *mapped, bool is_managed, const void *src,
    size_t depth_count, size_t row_count, size_t dst_row_pitch, size_t dst_depth_pitch,
    size_t src_row_pitch, size_t src_depth_pitch, size_t copy_row_bytes, size_t copy_slice_bytes,
    size_t total_bytes
) {
  if (!total_bytes)
    return;
  const auto *src_bytes = static_cast<const char *>(src);
  if (mapped) {
    auto *dst_bytes = static_cast<char *>(mapped);
    if (src_row_pitch == dst_row_pitch &&
        (depth_count <= 1 || (src_depth_pitch == dst_depth_pitch && copy_slice_bytes == dst_depth_pitch))) {
      size_t contiguous_bytes = depth_count <= 1 ? copy_slice_bytes : total_bytes;
      if (contiguous_bytes)
        std::memcpy(dst_bytes, src_bytes, contiguous_bytes);
    } else if (src_row_pitch == dst_row_pitch) {
      if (copy_slice_bytes) {
        for (size_t z = 0; z < depth_count; z++) {
          std::memcpy(dst_bytes + z * dst_depth_pitch, src_bytes + z * src_depth_pitch, copy_slice_bytes);
        }
      }
    } else if (copy_row_bytes) {
      for (size_t z = 0; z < depth_count; z++) {
        const char *src_slice = src_bytes + z * src_depth_pitch;
        char *dst_slice = dst_bytes + z * dst_depth_pitch;
        for (size_t row = 0; row < row_count; row++) {
          std::memcpy(dst_slice + row * dst_row_pitch, src_slice + row * src_row_pitch, copy_row_bytes);
        }
      }
    }
    if (is_managed)
      buffer.didModifyRange(offset, total_bytes);
    return;
  }

  for (size_t z = 0; z < depth_count; z++) {
    if (src_row_pitch == dst_row_pitch) {
      if (copy_slice_bytes)
        buffer.updateContents(offset + z * dst_depth_pitch, src_bytes + z * src_depth_pitch, copy_slice_bytes);
    } else if (copy_row_bytes) {
      for (size_t row = 0; row < row_count; row++) {
        buffer.updateContents(
            offset + z * dst_depth_pitch + row * dst_row_pitch,
            src_bytes + z * src_depth_pitch + row * src_row_pitch,
            copy_row_bytes
        );
      }
    }
  }
}

constexpr size_t kStagingBlockSize = 0x800000; // 8MB
constexpr size_t kStagingBlockSizeForDeferredContext = 0x200000; // 2MB
constexpr size_t kStagingBlockLifetime = 60;

template <typename Allocator, size_t BlockSize = kStagingBlockSize, class mutex = dxmt::mutex> class RingBumpState {
  template <typename B>
  static auto
  make_snapshot(const B &block) noexcept {
    if constexpr (requires { block.snapshot(); }) {
      return block.snapshot();
    } else {
      return block;
    }
  }

public:
  using BlockResult = decltype(make_snapshot(std::declval<const typename Allocator::Block &>()));

  static constexpr size_t block_size = BlockSize;

  RingBumpState(Allocator &&allocator) : allocator_(std::move(allocator)) {}

  std::pair<BlockResult, uint64_t>
  allocate(uint64_t seq_id, uint64_t coherent_id, size_t size, size_t alignment);

  void free_blocks(uint64_t coherent_id);

  const Allocator &
  allocator() const noexcept {
    return allocator_;
  }

  // Retain one standard-sized warm block (resetting its bump cursor) and release
  // any extra or ad-hoc blocks. Used when recycling a GPU-finished command list.
  void
  reset_for_reuse() {
    std::lock_guard<mutex> lock(mutex_);
    std::deque<Allocation> next;
    for (auto &entry : fifo) {
      if (entry.total_size == BlockSize) {
        entry.allocated_size = 0;
        entry.last_used_seq_id = 0;
        entry.inc_time_to_live = 0;
        next.push_back(std::move(entry));
        break;
      }
    }
    fifo = std::move(next);
  }

private:
  struct Allocation {
    size_t allocated_size;
    size_t total_size;
    uint64_t last_used_seq_id;
    uint64_t inc_time_to_live;
    Allocator::Block block;
  };

  Allocation *allocate_or_reuse_block(uint64_t seq_id, uint64_t coherent_id, size_t block_size);

  std::pair<BlockResult, uint64_t>
  suballocate(Allocation &allocation, size_t size, size_t alignment) {
    auto offset = align(allocation.allocated_size, alignment);
    allocation.allocated_size = offset + size;
    return {make_snapshot(allocation.block), offset};
  };

  std::deque<Allocation> fifo;
  mutex mutex_;
  Allocator allocator_;
};

class GpuPrivateBufferBlockAllocator {
public:
  GpuPrivateBufferBlockAllocator(WMT::Device device, WMTResourceOptions block_options) {
    device_ = device;
    buffer_info_.memory.set(nullptr);
    buffer_info_.options = block_options;
  }

  class Block {
  public:
    WMT::Reference<WMT::Buffer> buffer;
    uint64_t gpu_address = 0;

    struct BlockView {
      WMT::Buffer buffer{};
      uint64_t gpu_address = 0;

      bool
      is_valid() const noexcept {
        return bool(buffer);
      }
    };

    Block() = default;
    Block(const Block &copy) = delete;
    Block(Block &&move) = default;
    Block &operator=(const Block &) = delete;
    Block &operator=(Block &&move) = default;

    BlockView
    snapshot() const noexcept {
      return {buffer, gpu_address};
    }

    bool
    is_valid() const noexcept {
      return bool(buffer);
    }
  };

  Block
  allocate(size_t block_size) {
    Block block{};
    buffer_info_.length = block_size;
    block.buffer = device_.newBuffer(buffer_info_);
    block.gpu_address = buffer_info_.gpu_address;
    return block;
  };

private:
  WMT::Device device_;
  WMTBufferInfo buffer_info_;
};

class StagingBufferBlockAllocator {
public:
  StagingBufferBlockAllocator(WMT::Device device, WMTResourceOptions block_options, bool placed_buffer = true) {
    device_ = device;
    buffer_info_ = block_options;
    placed_buffer_ = placed_buffer;
  }

  class Block {
  public:
    WMT::Reference<WMT::Buffer> buffer;
    uint64_t gpu_address = 0;
    void *mapped_address = nullptr;
    /* the memory placed under the buffer (freed with the block); mapped_address is what newBuffer
       returned for CPU access, which a unix side may back with other memory than the placed one */
    void *placed_address = nullptr;

    struct BlockView {
      WMT::Buffer buffer{};
      uint64_t gpu_address = 0;
      void *mapped_address = nullptr;
      void *placed_address = nullptr;

      bool
      is_valid() const noexcept {
        return bool(buffer);
      }
    };

    ~Block() {
      buffer = nullptr;
      if (placed_address) {
        wsi::aligned_free(placed_address);
        placed_address = nullptr;
      }
      mapped_address = nullptr;
    };

    Block() = default;

    Block(const Block &) = delete;
    Block &operator=(const Block &) = delete;
    Block(Block &&move) noexcept {
      buffer = std::move(move.buffer);
      gpu_address = move.gpu_address;
      mapped_address = move.mapped_address;
      placed_address = move.placed_address;
      move.gpu_address = 0;
      move.mapped_address = nullptr;
      move.placed_address = nullptr;
    };
    Block &
    operator=(Block &&move) noexcept {
      if (this == &move)
        return *this;
      buffer = nullptr;
      if (placed_address) {
        wsi::aligned_free(placed_address);
        placed_address = nullptr;
      }
      buffer = std::move(move.buffer);
      gpu_address = move.gpu_address;
      mapped_address = move.mapped_address;
      placed_address = move.placed_address;
      move.gpu_address = 0;
      move.mapped_address = nullptr;
      move.placed_address = nullptr;
      return *this;
    };

    BlockView
    snapshot() const noexcept {
      return {buffer, gpu_address, mapped_address, placed_address};
    }

    bool
    is_valid() const noexcept {
      return bool(buffer);
    }
  };

  bool
  is_managed() const noexcept {
    return (buffer_info_ & 0xf0) == WMTResourceStorageModeManaged;
  }

  Block
  allocate(size_t block_size) {
    Block block{};
    constexpr size_t kPlacedAlignment = std::max<size_t>(DXMT_PAGE_SIZE, 16384);
    size_t alloc_size =
        placed_buffer_ ? std::max(align(block_size, kPlacedAlignment), kPlacedAlignment) : block_size;
    block.placed_address = placed_buffer_ ? wsi::aligned_malloc(alloc_size, kPlacedAlignment) : nullptr;
    WMTBufferInfo info;
    info.options = buffer_info_;
    info.memory.set(block.placed_address);
    info.length = alloc_size;
    block.buffer = device_.newBuffer(info);
    if (!block.buffer && block.placed_address) {
      wsi::aligned_free(block.placed_address);
      block.placed_address = nullptr;
      info.length = block_size;
      info.memory.set(nullptr);
      block.buffer = device_.newBuffer(info);
    }
    if (block.buffer) {
      block.gpu_address = info.gpu_address;
      /* CPU writes go where newBuffer says the contents are (like BufferAllocation does);
         get_accessible_or_null() returns nullptr on __i386__ when high_part != 0 */
      block.mapped_address = info.memory.get_accessible_or_null();
    } else {
      block.gpu_address = 0;
      block.mapped_address = nullptr;
    }
    return block;
  };

private:
  WMT::Device device_;
  WMTResourceOptions buffer_info_;
  bool placed_buffer_;
};

class HostBufferBlockAllocator {
public:
  class Block {
  public:
    void *ptr = nullptr;

    struct BlockView {
      void *ptr = nullptr;

      bool
      is_valid() const noexcept {
        return ptr != nullptr;
      }
    };

    Block() = default;

    Block(const Block &) = delete;
    Block &operator=(const Block &) = delete;
    Block(Block &&move) noexcept {
      ptr = move.ptr;
      move.ptr = nullptr;
    };
    Block &
    operator=(Block &&move) noexcept {
      if (this == &move)
        return *this;
      if (ptr)
        free(ptr);
      ptr = move.ptr;
      move.ptr = nullptr;
      return *this;
    };

    ~Block() {
      if (ptr) {
        free(ptr);
        ptr = nullptr;
      }
    };

    BlockView
    snapshot() const noexcept {
      return {ptr};
    }

    bool
    is_valid() const noexcept {
      return ptr != nullptr;
    }
  };

  Block
  allocate(size_t block_size) {
    Block block{};
    block.ptr = malloc(block_size);
    return block;
  };
};

template <typename Allocator, size_t BlockSize, class mutex>
std::pair<typename RingBumpState<Allocator, BlockSize, mutex>::BlockResult, uint64_t>
RingBumpState<Allocator, BlockSize, mutex>::allocate(
    uint64_t seq_id, uint64_t coherent_id, size_t size, size_t alignment
) {
  std::lock_guard<mutex> lock(mutex_);
  while (!fifo.empty()) {
    auto &latest = fifo.back();
    if ((align(latest.allocated_size, alignment) + size) > latest.total_size) {
      break;
    }
    latest.last_used_seq_id = seq_id;
    return suballocate(latest, size, alignment);
  }
  if (Allocation *alloc = allocate_or_reuse_block(
          seq_id, coherent_id, std::max(size, BlockSize) // in case required size is larger than block size
      )) {
    return suballocate(*alloc, size, alignment);
  }
  return {BlockResult{}, 0};
};

template <typename Allocator, size_t BlockSize, class mutex>
void
RingBumpState<Allocator, BlockSize, mutex>::free_blocks(uint64_t coherent_id) {
  std::lock_guard<mutex> lock(mutex_);
  if (coherent_id == -1ull) {
    fifo.clear();
    return;
  }
  // Keep at most 1 warm standard-sized block across idle periods; sweep all other
  // expired or oversized blocks in a single pass instead of rotating FIFO entries.
  bool kept_warm_block = false;
  for (size_t i = fifo.size(); i > 0; i--) {
    size_t idx = i - 1;
    auto &entry = fifo[idx];
    if (entry.last_used_seq_id > coherent_id)
      continue;
    if (entry.total_size != BlockSize) {
      fifo.erase(fifo.begin() + static_cast<std::ptrdiff_t>(idx));
      continue;
    }
    bool expired = (coherent_id - entry.last_used_seq_id) > kStagingBlockLifetime ||
                   entry.inc_time_to_live > kStagingBlockLifetime;
    if (expired) {
      if (!kept_warm_block) {
        kept_warm_block = true;
        entry.inc_time_to_live++;
      } else {
        fifo.erase(fifo.begin() + static_cast<std::ptrdiff_t>(idx));
      }
      continue;
    }
    kept_warm_block = true;
    entry.inc_time_to_live++;
  }
};

template <typename Allocator, size_t BlockSize, class mutex>
RingBumpState<Allocator, BlockSize, mutex>::Allocation *
RingBumpState<Allocator, BlockSize, mutex>::allocate_or_reuse_block(
    uint64_t seq_id, uint64_t coherent_id, size_t block_size
) {
  // Drop any coherent oversized ad-hoc blocks immediately.
  for (size_t i = fifo.size(); i > 0; i--) {
    size_t idx = i - 1;
    if (fifo[idx].total_size != BlockSize && fifo[idx].last_used_seq_id <= coherent_id)
      fifo.erase(fifo.begin() + static_cast<std::ptrdiff_t>(idx));
  }
  // MRU reuse: pick the most recently retired coherent block from the back so hot
  // frames keep reusing one warm block while older load-spike blocks stay cold at the front.
  for (size_t i = fifo.size(); i > 0; i--) {
    size_t idx = i - 1;
    auto &entry = fifo[idx];
    if (entry.last_used_seq_id <= coherent_id && entry.total_size == BlockSize && entry.total_size >= block_size) {
      entry.last_used_seq_id = seq_id;
      entry.allocated_size = 0;
      entry.inc_time_to_live = 0;
      if (idx != fifo.size() - 1) {
        Allocation reused = std::move(entry);
        fifo.erase(fifo.begin() + static_cast<std::ptrdiff_t>(idx));
        fifo.push_back(std::move(reused));
      }
      return &fifo.back();
    }
  }
  auto block = allocator_.allocate(block_size);
  if (!block.is_valid())
    return nullptr;
  fifo.push_back({
      .allocated_size = 0,
      .total_size = block_size,
      .last_used_seq_id = seq_id,
      .inc_time_to_live = 0,
      .block = std::move(block),
  });
  return &fifo.back();
};

} // namespace dxmt