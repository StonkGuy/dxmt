#pragma once

#include "Metal.hpp"
#include "log/log.hpp"
#include "thread.hpp"
#include "util_math.hpp"
#include <deque>
#include <mutex>

namespace dxmt {

constexpr size_t kStagingBlockSize = 0x800000; // 8MB
constexpr size_t kStagingBlockSizeForDeferredContext = 0x200000; // 2MB
constexpr size_t kStagingBlockIdleChunks = 60;
constexpr size_t kStagingBlockLifetime = kStagingBlockIdleChunks;

template <typename Allocator, size_t BlockSize = kStagingBlockSize, class mutex = dxmt::mutex> class RingBumpState {

public:

  static constexpr size_t block_size = BlockSize;

  RingBumpState(Allocator &&allocator) : allocator_(std::move(allocator)) {}

  std::pair<typename Allocator::Snapshot, uint64_t>
  allocate(uint64_t seq_id, uint64_t coherent_id, size_t size, size_t alignment);

  void free_blocks(uint64_t coherent_id);

private:
  struct Allocation {
    size_t allocated_size;
    size_t total_size;
    uint64_t last_used_seq_id;
    uint64_t inc_time_to_live;
    Allocator::Block block;
  };

  Allocation &allocate_or_reuse_block(uint64_t seq_id, uint64_t coherent_id, size_t block_size);

  std::pair<typename Allocator::Snapshot, uint64_t>
  suballocate(Allocation &allocation, size_t size, size_t alignment) {
    auto offset = align(allocation.allocated_size, alignment);
    allocation.allocated_size = offset + size;
    return {allocation.block.snapshot(), offset};
  };

  std::deque<Allocation> blocks_;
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

  struct Snapshot {
    WMT::Buffer buffer;
    uint64_t gpu_address;
  };

  class Block {
  public:
    WMT::Reference<WMT::Buffer> buffer;
    uint64_t gpu_address;

    Snapshot
    snapshot() const {
      return {buffer, gpu_address};
    }

    Block() = default;
    Block(const Block &copy) = delete;
    Block &operator=(const Block &) = delete;
    Block(Block &&move) = default;
    Block &operator=(Block &&move) = default;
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

  struct Snapshot {
    WMT::Buffer buffer;
    uint64_t gpu_address;
    void *mapped_address;
  };

  class Block {
  public:
    WMT::Reference<WMT::Buffer> buffer;
    uint64_t gpu_address;
    void *mapped_address;

    Snapshot
    snapshot() const {
      return {buffer, gpu_address, mapped_address};
    }

    ~Block() {
      buffer = nullptr;
      if (mapped_address) {
        free(mapped_address);
        mapped_address = nullptr;
      }
    };

    Block() = default;

    Block(const Block &) = delete;
    Block &operator=(const Block &) = delete;
    Block(Block &&move) {
      buffer = std::move(move.buffer);
      gpu_address = move.gpu_address;
      mapped_address = move.mapped_address;
      move.mapped_address = nullptr;
    };
    Block &operator=(Block &&move) {
      if (this != &move) {
        buffer = std::move(move.buffer);
        if (mapped_address) {
          free(mapped_address);
        }
        gpu_address = move.gpu_address;
        mapped_address = move.mapped_address;
        move.mapped_address = nullptr;
      }
      return *this;
    };
  };

  Block
  allocate(size_t block_size) {
    Block block{};
    block.mapped_address = placed_buffer_ ? malloc(block_size) : nullptr;
    WMTBufferInfo info;
    info.options = buffer_info_;
    info.memory.set(block.mapped_address);
    info.length = block_size;
    block.buffer = device_.newBuffer(info);
    block.gpu_address = info.gpu_address;
    return block;
  };

private:
  WMT::Device device_;
  WMTResourceOptions buffer_info_;
  bool placed_buffer_;
};

class HostBufferBlockAllocator {
public:
  struct Snapshot {
    void *ptr;
  };

  class Block {
  public:
    void *ptr;

    Snapshot
    snapshot() const {
      return {ptr};
    }

    Block() = default;

    Block(const Block &) = delete;
    Block &operator=(const Block &) = delete;
    Block(Block &&move) {
      ptr = move.ptr;
      move.ptr = nullptr;
    };
    Block &operator=(Block &&move) {
      if (this != &move) {
        if (ptr) {
          free(ptr);
        }
        ptr = move.ptr;
        move.ptr = nullptr;
      }
      return *this;
    };

    ~Block() {
      if (ptr) {
        free(ptr);
        ptr = nullptr;
      }
    };
  };

  Block
  allocate(size_t block_size) {
    Block block{};
    block.ptr = malloc(block_size);
    return block;
  };
};

template <typename Allocator, size_t BlockSize, class mutex>
std::pair<typename Allocator::Snapshot, uint64_t>
RingBumpState<Allocator, BlockSize, mutex>::allocate(
    uint64_t seq_id, uint64_t coherent_id, size_t size, size_t alignment
) {
  std::lock_guard<mutex> lock(mutex_);
  if (!blocks_.empty()) {
    auto &latest = blocks_.back();
    if ((align(latest.allocated_size, alignment) + size) <= latest.total_size) {
      latest.last_used_seq_id = seq_id;
      return suballocate(latest, size, alignment);
    }
  }
  return suballocate(
      allocate_or_reuse_block(
          seq_id, coherent_id, std::max(size, BlockSize) // in case required size is larger than block size
      ),
      size, alignment
  );
};

template <typename Allocator, size_t BlockSize, class mutex>
void
RingBumpState<Allocator, BlockSize, mutex>::free_blocks(uint64_t coherent_id) {
  std::lock_guard<mutex> lock(mutex_);
  bool has_standard = false;
  if (coherent_id != ~0ull) {
    for (const auto &b : blocks_) {
      if (b.total_size == BlockSize &&
          (b.last_used_seq_id > coherent_id || (coherent_id - b.last_used_seq_id) <= kStagingBlockIdleChunks)) {
        has_standard = true;
        break;
      }
    }
  }
  for (size_t i = blocks_.size(); i > 0; --i) {
    auto &b = blocks_[i - 1];
    if (coherent_id != ~0ull && b.last_used_seq_id > coherent_id)
      continue;
    if (b.total_size != BlockSize || coherent_id == ~0ull) {
      blocks_.erase(blocks_.begin() + (i - 1));
      continue;
    }
    if ((coherent_id - b.last_used_seq_id) > kStagingBlockIdleChunks) {
      if (!has_standard) {
        has_standard = true;
      } else {
        blocks_.erase(blocks_.begin() + (i - 1));
      }
    }
  }
};

template <typename Allocator, size_t BlockSize, class mutex>
RingBumpState<Allocator, BlockSize, mutex>::Allocation &
RingBumpState<Allocator, BlockSize, mutex>::allocate_or_reuse_block(
    uint64_t seq_id, uint64_t coherent_id, size_t block_size
) {
  if (block_size == BlockSize) {
    for (size_t i = blocks_.size(); i > 0; --i) {
      auto idx = i - 1;
      if (blocks_[idx].total_size == BlockSize && blocks_[idx].last_used_seq_id <= coherent_id) {
        Allocation reused = std::move(blocks_[idx]);
        blocks_.erase(blocks_.begin() + idx);
        reused.last_used_seq_id = seq_id;
        reused.allocated_size = 0;
        reused.inc_time_to_live = 0;
        blocks_.push_back(std::move(reused));
        return blocks_.back();
      }
    }
  }
  blocks_.push_back({
      .allocated_size = 0,
      .total_size = block_size,
      .last_used_seq_id = seq_id,
      .inc_time_to_live = 0,
      .block = allocator_.allocate(block_size),
  });
  return blocks_.back();
};

} // namespace dxmt