#pragma once

#include "Metal.hpp"
#include "config/config.hpp"
#include "log/log.hpp"
#include "thread.hpp"
#include "util_math.hpp"
#include "wsi_platform.hpp"
#include <algorithm>
#include <cstring>
#include <mutex>
#include <queue>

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

constexpr size_t kStagingBlockSize = 0x2000000; // 32MB
constexpr size_t kStagingBlockSizeForDeferredContext = 0x200000; // 2MB
constexpr size_t kStagingBlockLifetime = 300;

template <typename Allocator, size_t BlockSize = kStagingBlockSize, class mutex = dxmt::mutex> class RingBumpState {

public:

  static constexpr size_t block_size = BlockSize;

  RingBumpState(Allocator &&allocator) : allocator_(std::move(allocator)) {}

  std::pair<typename Allocator::Block &, uint64_t>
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
    bool kept = false;
    std::queue<Allocation> next;
    while (!fifo.empty()) {
      auto entry = std::move(fifo.front());
      fifo.pop();
      if (!kept && entry.total_size == BlockSize) {
        entry.allocated_size = 0;
        entry.last_used_seq_id = 0;
        entry.inc_time_to_live = 0;
        next.push(std::move(entry));
        kept = true;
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

  std::pair<typename Allocator::Block &, uint64_t>
  suballocate(Allocation &allocation, size_t size, size_t alignment) {
    auto offset = align(allocation.allocated_size, alignment);
    allocation.allocated_size = offset + size;
    return {allocation.block, offset};
  };

  std::queue<Allocation> fifo;
  mutex mutex_;
  Allocator allocator_;
  typename Allocator::Block invalid_block_{};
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
    uint64_t gpu_address;

    Block() = default;
    Block(const Block &copy) = delete;
    Block(Block &&move) = default;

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
    uint64_t gpu_address;
    void *mapped_address;
    /* the memory placed under the buffer (freed with the block); mapped_address is what newBuffer
       returned for CPU access, which a unix side may back with other memory than the placed one */
    void *placed_address;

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
    Block(Block &&move) {
      buffer = std::move(move.buffer);
      gpu_address = move.gpu_address;
      mapped_address = move.mapped_address;
      placed_address = move.placed_address;
      move.mapped_address = nullptr;
      move.placed_address = nullptr;
    };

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
    void *ptr;

    Block() = default;

    Block(const Block &) = delete;
    Block(Block &&move) {
      ptr = move.ptr;
      move.ptr = nullptr;
    };

    ~Block() {
      if (ptr) {
        free(ptr);
        ptr = nullptr;
      }
    };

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
std::pair<typename Allocator::Block &, uint64_t>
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
  return {invalid_block_, 0};
};

template <typename Allocator, size_t BlockSize, class mutex>
void
RingBumpState<Allocator, BlockSize, mutex>::free_blocks(uint64_t coherent_id) {
  std::lock_guard<mutex> lock(mutex_);
  while (!fifo.empty()) {
    auto &front = fifo.front();
    if (front.last_used_seq_id > coherent_id)
      break;
    auto expired = (coherent_id - front.last_used_seq_id) > kStagingBlockLifetime ||
                   front.inc_time_to_live > kStagingBlockLifetime || coherent_id == -1ull;
    auto adhoc = front.total_size != BlockSize;
    if (expired || adhoc) {
      // can be deallocated
      fifo.pop();
      continue;
    }
    front.inc_time_to_live++;
    break;
  }
};

template <typename Allocator, size_t BlockSize, class mutex>
RingBumpState<Allocator, BlockSize, mutex>::Allocation *
RingBumpState<Allocator, BlockSize, mutex>::allocate_or_reuse_block(
    uint64_t seq_id, uint64_t coherent_id, size_t block_size
) {
  while (!fifo.empty()) {
    auto &front = fifo.front();
    if (front.last_used_seq_id <= coherent_id) {
      if (front.total_size != BlockSize) {
        fifo.pop();
        continue;
      } else if (front.total_size >= block_size) {
        front.last_used_seq_id = seq_id;
        front.allocated_size = 0;
        front.inc_time_to_live = 0;
        fifo.push(std::move(front));
        fifo.pop();
        return &fifo.back();
      }
      WARN("forced to allocate new block of size ", block_size);
    }
    break;
  }
  auto block = allocator_.allocate(block_size);
  if (!block.is_valid())
    return nullptr;
  fifo.push({
      .allocated_size = 0,
      .total_size = block_size,
      .last_used_seq_id = seq_id,
      .inc_time_to_live = 0,
      .block = std::move(block),
  });
  return &fifo.back();
};

} // namespace dxmt