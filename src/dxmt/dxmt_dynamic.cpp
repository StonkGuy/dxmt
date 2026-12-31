#include "dxmt_dynamic.hpp"
#include "dxmt_texture.hpp"

namespace dxmt {
DynamicBuffer::DynamicBuffer(Buffer *buffer, Flags<BufferAllocationFlag> flags) :
    buffer(buffer),
    flags_(flags),
    name_(buffer->current()) {}

void
DynamicBuffer::incRef() {
  refcount_.fetch_add(1u, std::memory_order_relaxed);
};

void
DynamicBuffer::decRef() {
  if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u) {
    std::atomic_thread_fence(std::memory_order_acquire);
    delete this;
  }
};

Rc<BufferAllocation>
DynamicBuffer::allocate(uint64_t coherent_seq_id) {
  std::lock_guard<dxmt::mutex> lock(mutex_);
  constexpr uint64_t kIdleTrimChunks = 120;
  Rc<BufferAllocation> ret;
  for (size_t i = fifo.size(); i > 0; i--) {
    size_t idx = i - 1;
    if (fifo[idx].will_free_at <= coherent_seq_id) {
      ret = std::move(fifo[idx].allocation);
      fifo.erase(fifo.begin() + static_cast<std::ptrdiff_t>(idx));
      break;
    }
  }
  while (fifo.size() > 2 && fifo.front().will_free_at <= coherent_seq_id &&
         (coherent_seq_id - fifo.front().will_free_at) > kIdleTrimChunks) {
    fifo.pop_front();
  }
  if (!ret.ptr()) {
    auto alloc_flags = flags_;
    alloc_flags.set(BufferAllocationFlag::NoZeroInit);
    if (alloc_flags.test(BufferAllocationFlag::SuballocateFromOnePage) && buffer->length() <= 16384)
      alloc_flags.set(BufferAllocationFlag::SuballocLargeSlab);
    ret = buffer->allocate(alloc_flags);
  }
  return ret;
}

void
DynamicBuffer::updateImmediateName(uint64_t current_seq_id, Rc<BufferAllocation> &&allocation, uint32_t suballocation, bool owned_by_command_list) {
  std::lock_guard<dxmt::mutex> lock(mutex_);
  if (!owned_by_command_list_)
    fifo.push_back(QueueEntry{.allocation = std::move(name_), .will_free_at = current_seq_id});
  name_ = std::move(allocation);
  name_suballocation_ = suballocation;
  owned_by_command_list_ = owned_by_command_list;
}

void
DynamicBuffer::recycle(uint64_t current_seq_id, Rc<BufferAllocation> &&allocation) {
  std::lock_guard<dxmt::mutex> lock(mutex_);
  if (owned_by_command_list_) {
    if (name_.ptr() == allocation.ptr()) {
      owned_by_command_list_ = false;
      auto _ = std::move(allocation);
      return;
    }
  }
  fifo.push_back(QueueEntry{.allocation = std::move(allocation), .will_free_at = current_seq_id});
}

uint32_t
DynamicBuffer::nextSuballocation() {
  // Replaying a command list restores its recorded cursor. Its later slots may
  // still be in use by earlier immediate updates, so obtain a separate page.
  if (owned_by_command_list_)
    return 0;
  if (name_->hasSuballocatoin(name_suballocation_ + 1)) {
    return ++name_suballocation_;
  }
  return 0;
}

DynamicLinearTexture::DynamicLinearTexture(Texture *texture, Flags<TextureAllocationFlag> flags) :
    texture(texture),
    flags_(flags),
    name_(texture->current()) {}

void
DynamicLinearTexture::incRef() {
  refcount_.fetch_add(1u, std::memory_order_relaxed);
};

void
DynamicLinearTexture::decRef() {
  if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u) {
    std::atomic_thread_fence(std::memory_order_acquire);
    delete this;
  }
};

Rc<TextureAllocation>
DynamicLinearTexture::allocate(uint64_t coherent_seq_id) {
  std::lock_guard<dxmt::mutex> lock(mutex_);
  constexpr uint64_t kIdleTrimChunks = 120;
  Rc<TextureAllocation> ret;
  for (size_t i = fifo.size(); i > 0; i--) {
    size_t idx = i - 1;
    if (fifo[idx].will_free_at <= coherent_seq_id) {
      ret = std::move(fifo[idx].allocation);
      fifo.erase(fifo.begin() + static_cast<std::ptrdiff_t>(idx));
      break;
    }
  }
  while (fifo.size() > 2 && fifo.front().will_free_at <= coherent_seq_id &&
         (coherent_seq_id - fifo.front().will_free_at) > kIdleTrimChunks) {
    fifo.pop_front();
  }
  if (!ret.ptr()) {
    auto alloc_flags = flags_;
    alloc_flags.set(TextureAllocationFlag::NoZeroInit);
    ret = texture->allocate(alloc_flags);
  }
  return ret;
}

void
DynamicLinearTexture::updateImmediateName(uint64_t current_seq_id, Rc<TextureAllocation> &&allocation, bool owned_by_command_list) {
  std::lock_guard<dxmt::mutex> lock(mutex_);
  if (!owned_by_command_list_)
    fifo.push_back(QueueEntry{.allocation = std::move(name_), .will_free_at = current_seq_id});
  name_ = std::move(allocation);
  owned_by_command_list_ = owned_by_command_list;
}

void
DynamicLinearTexture::recycle(uint64_t current_seq_id, Rc<TextureAllocation> &&allocation) {
  std::lock_guard<dxmt::mutex> lock(mutex_);
  if (owned_by_command_list_) {
    if (name_.ptr() == allocation.ptr()) {
      owned_by_command_list_ = false;
      auto _ = std::move(allocation);
      return;
    }
  }
  fifo.push_back(QueueEntry{.allocation = std::move(allocation), .will_free_at = current_seq_id});
}

} // namespace dxmt
