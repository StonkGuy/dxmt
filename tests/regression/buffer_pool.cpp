#include "../../src/dxmt/dxmt_buffer_pool.hpp"
#include <cassert>
#include <cstdint>
#include <utility>

struct FakeBuffer {
  static inline unsigned live = 0;
  static inline unsigned created = 0;
  static inline unsigned released = 0;

  uint64_t id = 0;

  FakeBuffer() = default;
  explicit FakeBuffer(uint64_t id) : id(id) {
    ++live;
    ++created;
  }
  FakeBuffer(const FakeBuffer &) = delete;
  FakeBuffer &operator=(const FakeBuffer &) = delete;
  FakeBuffer(FakeBuffer &&other) noexcept : id(other.id) { other.id = 0; }
  FakeBuffer &operator=(FakeBuffer &&other) noexcept {
    if (this != &other) {
      reset();
      id = other.id;
      other.id = 0;
    }
    return *this;
  }
  ~FakeBuffer() { reset(); }

  void reset() {
    if (id) {
      id = 0;
      --live;
      ++released;
    }
  }
  explicit operator bool() const { return id != 0; }
};

static uint64_t next_id = 1;

static void alloc_and_free(dxmt::BufferPool<FakeBuffer> &pool, uint64_t dev, uint64_t len, uint64_t opt) {
  FakeBuffer buf;
  uint64_t gpu = 0;
  void *mapped = nullptr;
  if (!pool.acquire(dev, len, opt, buf, gpu, mapped)) {
    buf = FakeBuffer(next_id++);
    gpu = buf.id * 0x1000;
    mapped = reinterpret_cast<void *>(static_cast<uintptr_t>(buf.id * 0x100));
  }
  assert(buf);
  assert(gpu != 0);
  assert(mapped != nullptr);
  pool.release(dev, len, opt, std::move(buf), gpu, mapped);
}

int main() {
  {
    FakeBuffer::live = FakeBuffer::created = FakeBuffer::released = 0;
    dxmt::BufferPool<FakeBuffer> pool(true, 4, 4096, 2048);

    // Steady-state alloc/free of the same (device, length, options) hits the pool with 0 extra creations.
    for (int frame = 0; frame < 50; ++frame)
      alloc_and_free(pool, 1, 1024, 0x10);
    assert(FakeBuffer::created == 1);
    assert(FakeBuffer::released == 0);
    assert(pool.size() == 1);
    assert(pool.totalBytes() == 1024);

    // Returned metadata (gpu_address, mapped_memory) matches the pooled buffer.
    FakeBuffer got;
    uint64_t gpu = 0;
    void *mapped = nullptr;
    assert(pool.acquire(1, 1024, 0x10, got, gpu, mapped));
    assert(got.id == 1 && gpu == 0x1000 && mapped == reinterpret_cast<void *>(0x100));
    assert(pool.size() == 0 && pool.totalBytes() == 0);
    pool.release(1, 1024, 0x10, std::move(got), gpu, mapped);

    // Mismatched length, options, or device must miss and allocate distinct buffers.
    alloc_and_free(pool, 1, 512, 0x10);
    alloc_and_free(pool, 1, 1024, 0x20);
    alloc_and_free(pool, 2, 1024, 0x10);
    assert(FakeBuffer::created == 4);
    assert(pool.size() == 4);
    assert(pool.totalBytes() == 1024 + 512 + 1024 + 1024);

    // Exceeding max_entries (4) or max_total_bytes (4096) evicts oldest entries.
    alloc_and_free(pool, 1, 2048, 0x10);
    assert(FakeBuffer::created == 5);
    assert(FakeBuffer::released >= 2);
    assert(pool.size() <= 4);
    assert(pool.totalBytes() <= 4096);

    // Oversized (> max_entry_bytes = 2048) bypasses pool and drops immediately.
    unsigned rel_before = FakeBuffer::released;
    alloc_and_free(pool, 1, 4096, 0x10);
    assert(FakeBuffer::created == 6);
    assert(FakeBuffer::released == rel_before + 1);
  }
  assert(FakeBuffer::live == 0);

  // Disabled pool always misses and releases immediately.
  {
    FakeBuffer::live = FakeBuffer::created = FakeBuffer::released = 0;
    dxmt::BufferPool<FakeBuffer> off(false);
    for (int i = 0; i < 5; ++i)
      alloc_and_free(off, 1, 1024, 0);
    assert(FakeBuffer::created == 5);
    assert(FakeBuffer::released == 5);
    assert(off.size() == 0);
  }
  assert(FakeBuffer::live == 0);
  return 0;
}
