#pragma once

#include "sha1/sha1_util.hpp"
#include "thread.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace dxmt {

/**
 * Compact, versioned, checksummed persistent catalog of D3D11 graphics
 * pipeline recipes (keyed by VS/PS/InputLayout SHA-1 + POD pipeline state).
 *
 * On launch, loaded recipes are indexed by their shader and input-layout
 * digests. As soon as a title creates the shaders and input layouts during
 * level/world load (often tens of seconds before the camera rotates to view
 * the objects), any recipe whose ingredients are now present is returned for
 * low-priority background prewarming — eliminating first-rotation shader and
 * Metal PSO compile hitches without skipping draws or compromising correctness.
 */
struct BlendTargetRecipe {
  uint8_t blend_enable = 0;
  uint8_t logic_op_enable = 0;
  uint8_t src_blend = 0;
  uint8_t dest_blend = 0;
  uint8_t blend_op = 0;
  uint8_t src_blend_alpha = 0;
  uint8_t dest_blend_alpha = 0;
  uint8_t blend_op_alpha = 0;
  uint8_t logic_op = 0;
  uint8_t write_mask = 0;

  bool operator==(const BlendTargetRecipe &o) const noexcept = default;
};

struct PipelineRecipe {
  Sha1Digest vs_sha1{};
  Sha1Digest ps_sha1{};
  Sha1Digest il_sha1{};
  Sha1Digest gs_sha1{};
  Sha1Digest hs_sha1{};
  Sha1Digest ds_sha1{};
  uint8_t has_ps = 0;
  uint8_t has_il = 0;
  uint8_t has_gs = 0;
  uint8_t has_ts = 0;
  uint8_t num_color_attachments = 0;
  uint8_t sample_count = 1;
  uint8_t rasterization_enabled = 1;
  uint8_t independent_blend_enable = 0;
  uint8_t alpha_to_coverage_enable = 0;
  uint8_t gs_strip_topology = 0;
  uint8_t index_buffer_format = 0;
  uint8_t reserved0 = 0;
  uint32_t color_formats[8] = {};
  uint32_t depth_stencil_format = 0;
  uint32_t topology_class = 0;
  uint32_t sample_mask = ~0u;
  uint32_t gs_passthrough = 0;
  BlendTargetRecipe blend_targets[8] = {};

  bool operator==(const PipelineRecipe &o) const noexcept {
    return std::memcmp(this, &o, sizeof(*this)) == 0;
  }
};

static_assert(
    sizeof(PipelineRecipe) ==
    6 * sizeof(Sha1Digest) + 12 + 12 * sizeof(uint32_t) + 8 * sizeof(BlendTargetRecipe)
);

struct PipelineRecipeHash {
  size_t operator()(const PipelineRecipe &r) const noexcept {
    const auto *p = reinterpret_cast<const uint8_t *>(&r);
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < sizeof(r); ++i) {
      h ^= p[i];
      h *= 1099511628211ull;
    }
    return static_cast<size_t>(h);
  }
};

class PipelineCatalog {
public:
  static constexpr uint32_t kMagic = 0x314F5350u; // "PSO1"
  static constexpr uint32_t kFormatVersion = 2;
  static constexpr uint32_t kMaxRecipes = 16384;
  static constexpr uint32_t kFlushBatch = 32;

  struct FileHeader {
    uint32_t magic;
    uint32_t format_version;
    uint32_t cache_version;
    uint32_t metal_version;
    uint32_t recipe_size;
    uint32_t recipe_count;
    uint64_t checksum;
  };

  static bool
  isValidRecipe(const PipelineRecipe &r) noexcept {
    if (r.num_color_attachments > 8 || r.sample_count == 0)
      return false;
    if (r.has_gs && r.has_ts)
      return false;
    if (r.index_buffer_format > 3)
      return false;
    const unsigned n_rt = r.independent_blend_enable ? 8u : 1u;
    for (unsigned i = 0; i < n_rt; ++i) {
      const auto &bt = r.blend_targets[i];
      if (bt.write_mask > 0xFu)
        return false;
      if (bt.blend_enable && bt.logic_op_enable)
        return false;
      if (bt.blend_enable) {
        if (bt.src_blend < 1 || bt.src_blend > 19 ||
            bt.dest_blend < 1 || bt.dest_blend > 19 ||
            bt.src_blend_alpha < 1 || bt.src_blend_alpha > 19 ||
            bt.dest_blend_alpha < 1 || bt.dest_blend_alpha > 19 ||
            bt.blend_op < 1 || bt.blend_op > 5 ||
            bt.blend_op_alpha < 1 || bt.blend_op_alpha > 5)
          return false;
      }
      if (bt.logic_op_enable && bt.logic_op > 15)
        return false;
    }
    return true;
  }

  explicit PipelineCatalog(uint32_t cache_version = 0, uint32_t metal_version = 0) :
      cache_version_(cache_version),
      metal_version_(metal_version) {}

  ~PipelineCatalog() {
    if (writer_started_) {
      {
        std::lock_guard<dxmt::mutex> lock(mutex_);
        stop_writer_ = true;
      }
      writer_cv_.notify_one();
      if (writer_thread_.joinable())
        writer_thread_.join();
    }
    flush();
  }

  bool
  loadFromFile(const std::string &path) {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    path_ = path;
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f)
      return false;

    FileHeader hdr{};
    if (std::fread(&hdr, sizeof(hdr), 1, f) != 1) {
      std::fclose(f);
      return false;
    }
    if (hdr.magic != kMagic || hdr.format_version != kFormatVersion ||
        hdr.cache_version != cache_version_ || hdr.metal_version != metal_version_ ||
        hdr.recipe_size != sizeof(PipelineRecipe) || hdr.recipe_count > kMaxRecipes) {
      std::fclose(f);
      return false;
    }

    std::vector<PipelineRecipe> loaded(hdr.recipe_count);
    if (hdr.recipe_count > 0 &&
        std::fread(loaded.data(), sizeof(PipelineRecipe), hdr.recipe_count, f) != hdr.recipe_count) {
      std::fclose(f);
      return false;
    }
    std::fclose(f);

    if (computeChecksum(loaded.data(), loaded.size()) != hdr.checksum)
      return false;

    for (const auto &r : loaded) {
      if (!isValidRecipe(r))
        return false;
    }

    for (const auto &r : loaded)
      addRecipeLocked(r, /*from_disk=*/true);
    return true;
  }

  void
  setPath(const std::string &path) {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    path_ = path;
  }

  // Record a newly observed runtime graphics pipeline recipe. Returns true if
  // new (not previously in the catalog). Automatically flushes every kFlushBatch
  // new recipes when a path is set.
  bool
  record(const PipelineRecipe &recipe) {
    bool added = false;
    bool notify_writer = false;
    {
      std::lock_guard<dxmt::mutex> lock(mutex_);
      if (recipes_.size() >= kMaxRecipes)
        return false;
      added = addRecipeLocked(recipe, /*from_disk=*/false);
      if (added) {
        ++dirty_count_;
        if (!path_.empty() && dirty_count_ >= kFlushBatch) {
          if (!writer_started_) {
            writer_started_ = true;
            writer_thread_ = dxmt::thread([this]() { writerLoop(); });
          }
          flush_requested_ = true;
          notify_writer = true;
        }
      }
    }
    if (notify_writer)
      writer_cv_.notify_one();
    return added;
  }

  // Notify that a vertex shader, pixel shader, or input layout has been loaded
  // into the current device. Returns any persisted recipes whose ingredients
  // are now all loaded and have not yet been triggered for prewarm.
  std::vector<PipelineRecipe>
  onVertexShaderLoaded(const Sha1Digest &sha1) {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    loaded_vs_.insert(sha1);
    return collectReadyLocked(by_vs_, sha1);
  }

  std::vector<PipelineRecipe>
  onPixelShaderLoaded(const Sha1Digest &sha1) {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    loaded_ps_.insert(sha1);
    return collectReadyLocked(by_ps_, sha1);
  }

  std::vector<PipelineRecipe>
  onInputLayoutLoaded(const Sha1Digest &sha1) {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    loaded_il_.insert(sha1);
    return collectReadyLocked(by_il_, sha1);
  }

  std::vector<PipelineRecipe>
  onGeometryShaderLoaded(const Sha1Digest &sha1) {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    loaded_gs_.insert(sha1);
    return collectReadyLocked(by_gs_, sha1);
  }

  std::vector<PipelineRecipe>
  onHullShaderLoaded(const Sha1Digest &sha1) {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    loaded_hs_.insert(sha1);
    return collectReadyLocked(by_hs_, sha1);
  }

  std::vector<PipelineRecipe>
  onDomainShaderLoaded(const Sha1Digest &sha1) {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    loaded_ds_.insert(sha1);
    return collectReadyLocked(by_ds_, sha1);
  }

  bool
  flush() {
    std::lock_guard<dxmt::mutex> write_lock(write_mutex_);
    std::string path;
    std::vector<PipelineRecipe> snapshot;
    uint32_t flushed_dirty = 0;
    {
      std::lock_guard<dxmt::mutex> lock(mutex_);
      if (path_.empty() || dirty_count_ == 0)
        return false;
      path = path_;
      snapshot = recipes_;
      flushed_dirty = dirty_count_;
      dirty_count_ = 0;
      flush_requested_ = false;
    }
    if (!writeSnapshot(path, snapshot)) {
      std::lock_guard<dxmt::mutex> lock(mutex_);
      dirty_count_ += flushed_dirty;
      return false;
    }
    return true;
  }

  size_t
  size() {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    return recipes_.size();
  }

private:
  void
  writerLoop() {
    for (;;) {
      {
        std::unique_lock<dxmt::mutex> lock(mutex_);
        writer_cv_.wait(lock, [this]() { return stop_writer_ || flush_requested_; });
        if (stop_writer_ && dirty_count_ == 0)
          break;
      }
      // Match flush()'s lock order (write_mutex_ -> mutex_) so concurrent
      // flush() calls never interleave and get overwritten by an older snapshot.
      std::lock_guard<dxmt::mutex> write_lock(write_mutex_);
      std::string path;
      std::vector<PipelineRecipe> snapshot;
      uint32_t flushed_dirty = 0;
      bool stopping = false;
      {
        std::lock_guard<dxmt::mutex> lock(mutex_);
        stopping = stop_writer_;
        flush_requested_ = false;
        if (!path_.empty() && dirty_count_ > 0) {
          path = path_;
          snapshot = recipes_;
          flushed_dirty = dirty_count_;
          dirty_count_ = 0;
        }
      }
      if (!path.empty() && !writeSnapshot(path, snapshot)) {
        std::lock_guard<dxmt::mutex> lock(mutex_);
        dirty_count_ += flushed_dirty;
      }
      if (stopping)
        break;
    }
  }

  bool
  writeSnapshot(const std::string &path, const std::vector<PipelineRecipe> &snapshot) {
    FileHeader hdr{};
    hdr.magic = kMagic;
    hdr.format_version = kFormatVersion;
    hdr.cache_version = cache_version_;
    hdr.metal_version = metal_version_;
    hdr.recipe_size = sizeof(PipelineRecipe);
    hdr.recipe_count = static_cast<uint32_t>(snapshot.size());
    hdr.checksum = computeChecksum(snapshot.data(), snapshot.size());

    static std::atomic<uint64_t> s_tmp_seq{0};
#ifdef _WIN32
    uint32_t pid = GetCurrentProcessId();
#else
    uint32_t pid = static_cast<uint32_t>(::getpid());
#endif
    std::string tmp = path + ".tmp." + std::to_string(pid) + "." +
                      std::to_string(s_tmp_seq.fetch_add(1, std::memory_order_relaxed));
    FILE *f = std::fopen(tmp.c_str(), "wb");
    if (!f)
      return false;
    bool ok = std::fwrite(&hdr, sizeof(hdr), 1, f) == 1;
    if (ok && !snapshot.empty())
      ok = std::fwrite(snapshot.data(), sizeof(PipelineRecipe), snapshot.size(), f) == snapshot.size();
    if (std::fclose(f) != 0)
      ok = false;
    if (!ok) {
      std::remove(tmp.c_str());
      return false;
    }
#ifdef _WIN32
    if (!MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
      std::remove(tmp.c_str());
      return false;
    }
#else
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
      std::remove(tmp.c_str());
      return false;
    }
#endif
    return true;
  }

  static uint64_t
  computeChecksum(const PipelineRecipe *data, size_t count) noexcept {
    const auto *p = reinterpret_cast<const uint8_t *>(data);
    size_t len = count * sizeof(PipelineRecipe);
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < len; ++i) {
      h ^= p[i];
      h *= 1099511628211ull;
    }
    return h;
  }

  bool
  addRecipeLocked(const PipelineRecipe &r, bool from_disk) {
    if (!isValidRecipe(r))
      return false;
    if (!seen_.insert(r).second)
      return false;
    size_t idx = recipes_.size();
    recipes_.push_back(r);
    // Recipes recorded live at runtime were already requested; only disk-loaded
    // recipes need prewarm triggering on this run.
    triggered_.push_back(from_disk ? 0 : 1);
    if (from_disk) {
      by_vs_[r.vs_sha1].push_back(idx);
      if (r.has_ps)
        by_ps_[r.ps_sha1].push_back(idx);
      if (r.has_il)
        by_il_[r.il_sha1].push_back(idx);
      if (r.has_gs)
        by_gs_[r.gs_sha1].push_back(idx);
      if (r.has_ts) {
        by_hs_[r.hs_sha1].push_back(idx);
        by_ds_[r.ds_sha1].push_back(idx);
      }
    }
    return true;
  }

  std::vector<PipelineRecipe>
  collectReadyLocked(
      const std::unordered_map<Sha1Digest, std::vector<size_t>> &index,
      const Sha1Digest &key
  ) {
    std::vector<PipelineRecipe> ready;
    auto it = index.find(key);
    if (it == index.end())
      return ready;
    for (size_t idx : it->second) {
      if (triggered_[idx])
        continue;
      const auto &r = recipes_[idx];
      if (!loaded_vs_.contains(r.vs_sha1))
        continue;
      if (r.has_ps && !loaded_ps_.contains(r.ps_sha1))
        continue;
      if (r.has_il && !loaded_il_.contains(r.il_sha1))
        continue;
      if (r.has_gs && !loaded_gs_.contains(r.gs_sha1))
        continue;
      if (r.has_ts && (!loaded_hs_.contains(r.hs_sha1) || !loaded_ds_.contains(r.ds_sha1)))
        continue;
      triggered_[idx] = 1;
      ready.push_back(r);
    }
    return ready;
  }

  uint32_t cache_version_;
  uint32_t metal_version_;
  dxmt::mutex mutex_;
  std::string path_;
  std::vector<PipelineRecipe> recipes_;
  std::vector<uint8_t> triggered_;
  std::unordered_set<PipelineRecipe, PipelineRecipeHash> seen_;
  std::unordered_map<Sha1Digest, std::vector<size_t>> by_vs_;
  std::unordered_map<Sha1Digest, std::vector<size_t>> by_ps_;
  std::unordered_map<Sha1Digest, std::vector<size_t>> by_il_;
  std::unordered_map<Sha1Digest, std::vector<size_t>> by_gs_;
  std::unordered_map<Sha1Digest, std::vector<size_t>> by_hs_;
  std::unordered_map<Sha1Digest, std::vector<size_t>> by_ds_;
  std::unordered_set<Sha1Digest> loaded_vs_;
  std::unordered_set<Sha1Digest> loaded_ps_;
  std::unordered_set<Sha1Digest> loaded_il_;
  std::unordered_set<Sha1Digest> loaded_gs_;
  std::unordered_set<Sha1Digest> loaded_hs_;
  std::unordered_set<Sha1Digest> loaded_ds_;
  uint32_t dirty_count_ = 0;
  dxmt::mutex write_mutex_;
  dxmt::condition_variable writer_cv_;
  dxmt::thread writer_thread_;
  bool flush_requested_ = false;
  bool stop_writer_ = false;
  bool writer_started_ = false;
};

} // namespace dxmt
