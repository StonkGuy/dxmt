#include "../../src/dxmt/dxmt_buffer_pool.hpp"
#include <cassert>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

// Option values as MTLResourceOptions encodes them (storage mode in bits 4-7).
static constexpr uint64_t kShared = 0x00, kSharedWC = 0x01, kManaged = 0x10, kPrivate = 0x20;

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
// the CPU mapping of each fake buffer (newBuffer hands out zero-filled storage)
static std::map<uint64_t, std::vector<uint8_t>> storage;

// what BufferAllocation does: take a pooled buffer or create one; the owner then scribbles over it
static void alloc_and_free(dxmt::BufferPool<FakeBuffer> &pool, uint64_t dev, uint64_t len, uint64_t opt,
                           bool cpu_visible = true) {
  FakeBuffer buf;
  uint64_t gpu = 0;
  void *mapped = nullptr;
  if (!pool.acquire(dev, len, opt, buf, gpu, mapped)) {
    buf = FakeBuffer(next_id++);
    gpu = buf.id * 0x1000;
    mapped = cpu_visible ? storage[buf.id].assign(len, 0), storage[buf.id].data() : nullptr;
  }
  assert(buf);
  assert(gpu != 0);
  if (mapped) {
    auto *bytes = static_cast<uint8_t *>(mapped);
    for (uint64_t i = 0; i < len; i++)
      assert(bytes[i] == 0); // fresh or reused, the caller sees zeros
    for (uint64_t i = 0; i < len; i++)
      bytes[i] = 0xa5;
  }
  pool.release(dev, len, opt, std::move(buf), gpu, mapped);
}

int main() {
  {
    FakeBuffer::live = FakeBuffer::created = FakeBuffer::released = 0;
    dxmt::BufferPool<FakeBuffer> pool(true, 4, 4096, 2048);

    // Steady-state alloc/free of the same (device, length, options) hits the pool with 0 extra creations,
    // and every reuse is zero-filled again.
    for (int frame = 0; frame < 50; ++frame)
      alloc_and_free(pool, 1, 1024, kShared);
    assert(FakeBuffer::created == 1);
    assert(FakeBuffer::released == 0);
    assert(pool.size() == 1);
    assert(pool.totalBytes() == 1024);

    // Returned metadata (gpu_address, mapped_memory) matches the pooled buffer.
    FakeBuffer got;
    uint64_t gpu = 0;
    void *mapped = nullptr;
    assert(pool.acquire(1, 1024, kShared, got, gpu, mapped));
    assert(got.id == 1 && gpu == 0x1000 && mapped == storage[1].data());
    assert(pool.size() == 0 && pool.totalBytes() == 0);
    pool.release(1, 1024, kShared, std::move(got), gpu, mapped);

    // Mismatched length, options, or device must miss and allocate distinct buffers.
    alloc_and_free(pool, 1, 512, kShared);
    alloc_and_free(pool, 1, 1024, kSharedWC);
    alloc_and_free(pool, 2, 1024, kShared);
    assert(FakeBuffer::created == 4);
    assert(pool.size() == 4);
    assert(pool.totalBytes() == 1024 + 512 + 1024 + 1024);

    // Exceeding max_entries (4) or max_total_bytes (4096) evicts oldest entries.
    alloc_and_free(pool, 1, 2048, kShared);
    assert(FakeBuffer::created == 5);
    assert(FakeBuffer::released >= 2);
    assert(pool.size() <= 4);
    assert(pool.totalBytes() <= 4096);

    // Oversized (> max_entry_bytes = 2048) bypasses pool and drops immediately.
    unsigned rel_before = FakeBuffer::released;
    alloc_and_free(pool, 1, 4096, kShared);
    assert(FakeBuffer::created == 6);
    assert(FakeBuffer::released == rel_before + 1);

    // Buffers whose reuse cannot be zero-filled locally are never pooled: Managed and Private storage,
    // and anything without a CPU mapping.
    size_t size_before = pool.size();
    for (uint64_t opt : {kManaged, kPrivate}) {
      rel_before = FakeBuffer::released;
      unsigned created_before = FakeBuffer::created;
      alloc_and_free(pool, 1, 256, opt);
      alloc_and_free(pool, 1, 256, opt);
      assert(FakeBuffer::created == created_before + 2);
      assert(FakeBuffer::released == rel_before + 2);
    }
    rel_before = FakeBuffer::released;
    alloc_and_free(pool, 1, 256, kShared, false);
    assert(FakeBuffer::released == rel_before + 1);
    assert(pool.size() == size_before);

    // Reacquire with zero_fill=false skips memset(0) and preserves previous bytes,
    // while default acquire(zero_fill=true) still zero-fills.
    {
      FakeBuffer b(next_id++);
      uint64_t gpu = b.id * 0x1000;
      storage[b.id].assign(512, 0xa5);
      void *mapped = storage[b.id].data();
      pool.release(3, 512, kShared, std::move(b), gpu, mapped);

      FakeBuffer out;
      uint64_t out_gpu = 0;
      void *out_mapped = nullptr;
      assert(pool.acquire(3, 512, kShared, out, out_gpu, out_mapped, /*zero_fill=*/false));
      auto *bytes = static_cast<uint8_t *>(out_mapped);
      for (uint64_t i = 0; i < 512; ++i)
        assert(bytes[i] == 0xa5);

      pool.release(3, 512, kShared, std::move(out), out_gpu, out_mapped);
      assert(pool.acquire(3, 512, kShared, out, out_gpu, out_mapped));
      bytes = static_cast<uint8_t *>(out_mapped);
      for (uint64_t i = 0; i < 512; ++i)
        assert(bytes[i] == 0);
      pool.release(3, 512, kShared, std::move(out), out_gpu, out_mapped);
    }
  }
  assert(FakeBuffer::live == 0);

  // Disabled pool always misses and releases immediately.
  {
    FakeBuffer::live = FakeBuffer::created = FakeBuffer::released = 0;
    dxmt::BufferPool<FakeBuffer> off(false);
    for (int i = 0; i < 5; ++i)
      alloc_and_free(off, 1, 1024, kShared);
    assert(FakeBuffer::created == 5);
    assert(FakeBuffer::released == 5);
    assert(off.size() == 0);
  }
  assert(FakeBuffer::live == 0);
  return 0;
}
