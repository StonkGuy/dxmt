#pragma once
#include "Metal.hpp"
#include "thread.hpp"
#include "airconv_public.h"

namespace dxmt {

constexpr int kDXMTShaderCacheVersion = AIRCONV_CACHE_VERSION;

class ShaderCache {
public:
  template <typename T> class LockProtected {
  public:
    [[nodiscard]] LockProtected(dxmt::mutex &mutex, T object) : object(object), mutex_(&mutex) {
      mutex_->lock();
    }
    [[nodiscard]] LockProtected() : object({}), mutex_(nullptr) {}
    ~LockProtected() {
      if (mutex_) {
        mutex_->unlock();
        mutex_ = nullptr;
      }
      object = {};
    }
    T object;
    LockProtected(const LockProtected &copy) = delete;
    LockProtected(LockProtected &&move) = default;

    operator bool() const {
      return mutex_ != nullptr;
    }

    T *
    operator->() {
      return &object;
    }

  private:
    dxmt::mutex *mutex_;
  };

  template <typename T> class ReaderHandle {
  public:
    ReaderHandle(T object, bool valid) : object(object), valid_(valid) {}
    ReaderHandle() : object({}), valid_(false) {}
    T object;

    operator bool() const {
      return valid_;
    }

    T *
    operator->() {
      return &object;
    }

  private:
    bool valid_;
  };

  static ShaderCache &getInstance(WMTMetalVersion version);

  LockProtected<WMT::CacheWriter>
  getWriter() {
    if (!scache_writer_)
      return {};
    return {scache_writer_mutex_, scache_writer_};
  }

  // Concurrent read handle: CacheReader is thread-safe on the host/unix side
  // (wmtr's shader-store uses a concurrent reader pool, unix/cache.c guards sqlite3).
  ReaderHandle<WMT::CacheReader>
  getReader() {
    if (!scache_reader_)
      return {};
    return {scache_reader_, true};
  }

  ShaderCache(WMTMetalVersion metal_version);
  ShaderCache(const ShaderCache &copy) = delete;

private:
  WMT::Reference<WMT::CacheWriter> scache_writer_;
  dxmt::mutex scache_writer_mutex_;

  WMT::Reference<WMT::CacheReader> scache_reader_;
};

} // namespace dxmt