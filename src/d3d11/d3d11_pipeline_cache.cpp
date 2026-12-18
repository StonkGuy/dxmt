#include "d3d11_pipeline_cache.hpp"
#include "config/config.hpp"
#include "airconv_public.h"
#include "d3d11_device.hpp"
#include "d3d11_shader.hpp"
#include "d3d11_pipeline.hpp"
#include "dxmt_pipeline_catalog.hpp"
#include "dxmt_shader_cache.hpp"
#include "dxmt_tasks.hpp"
#include "log/log.hpp"
#include "sha1/sha1_util.hpp"
#include "util_env.hpp"
#include "util_string.hpp"
#include "../d3d10/d3d10_shader.hpp"
#include "../d3d10/d3d10_input_layout.hpp"
#include <chrono>
#include <cstring>
#include <shared_mutex>

namespace dxmt {

class MTLD3D11InputLayout final
    : public MTLD3D11DeviceChild<IMTLD3D11InputLayout> {
public:
  MTLD3D11InputLayout(MTLD3D11Device *device, ManagedInputLayout input_layout)
      : MTLD3D11DeviceChild<IMTLD3D11InputLayout>(device),
        input_layout(input_layout), d3d10(this) {}

  ~MTLD3D11InputLayout() {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid,
                                           void **ppvObject) final {
    if (ppvObject == nullptr)
      return E_POINTER;

    *ppvObject = nullptr;

    if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D11DeviceChild) ||
        riid == __uuidof(ID3D11InputLayout) ||
        riid == __uuidof(IMTLD3D11InputLayout)) {
      *ppvObject = ref(this);
      return S_OK;
    }

    if (riid == __uuidof(ID3D10DeviceChild) ||
        riid == __uuidof(ID3D10InputLayout)) {
      *ppvObject = ref(&d3d10);
      return S_OK;
    }

    if (logQueryInterfaceError(__uuidof(ID3D11InputLayout), riid)) {
      WARN("D3D311InputLayout: Unknown interface query ", str::format(riid));
    }

    return E_NOINTERFACE;
  };

  ManagedInputLayout GetManagedInputLayout() override { return input_layout; }

private:
  ManagedInputLayout input_layout;
  MTLD3D10InputLayout d3d10;
};

template <> struct task_trait<ThreadpoolWork *> {
  ThreadpoolWork *run_task(ThreadpoolWork *task) {
    return task->RunThreadpoolWork();
  }
  bool get_done(ThreadpoolWork *task) { return task->GetIsDone(); }
  void set_done(ThreadpoolWork *task) { task->SetIsDone(true); }
};

class PipelineCache : public MTLD3D11PipelineCacheBase {

  class CachedSM50Shader final : public Shader {
    PipelineCache *cache;
    dxmt::mutex sm50_mutex_;
    sm50_shader_t shader = nullptr;
    uint32_t sm50_refcount_ = 0;
    std::vector<uint8_t> bytecode_;
    Sha1Digest sha1_;
    MTL_SHADER_REFLECTION reflection_;
    MTL_SM50_SHADER_ARGUMENT *arguments_info_buffer;
    dxmt::shared_mutex variants_mutex_;
    std::unordered_map<ShaderVariant, std::unique_ptr<CompiledShader>> variants;

  public:
    CachedSM50Shader(
        PipelineCache *cache, sm50_shader_t shader_transferred, const void *pBytecode, uint32_t BytecodeLength,
        const Sha1Digest &hash, MTL_SHADER_REFLECTION &reflection
    ) :
        cache(cache),
        bytecode_(
            static_cast<const uint8_t *>(pBytecode), static_cast<const uint8_t *>(pBytecode) + BytecodeLength
        ),
        sha1_(hash),
        reflection_(reflection) {
      if (reflection_.NumConstantBuffers + reflection_.NumArguments) {
        arguments_info_buffer = (MTL_SM50_SHADER_ARGUMENT *)calloc(
            reflection_.NumConstantBuffers + reflection_.NumArguments, sizeof(MTL_SM50_SHADER_ARGUMENT)
        );
        SM50GetArgumentsInfo(
            shader_transferred, arguments_info_buffer, arguments_info_buffer + reflection_.NumConstantBuffers
        );
      } else {
        arguments_info_buffer = nullptr;
      }
      if (shader_transferred)
        SM50Destroy(shader_transferred);
    }

    ~CachedSM50Shader() {
      if (shader) {
        SM50Destroy(shader);
        shader = nullptr;
      }
      if (arguments_info_buffer) {
        free(arguments_info_buffer);
        arguments_info_buffer = nullptr;
      }
    };

    CachedSM50Shader(CachedSM50Shader &&moved) = delete;
    CachedSM50Shader(const CachedSM50Shader &copy) = delete;

    virtual ScopedSM50Handle
    acquire_sm50() override {
      std::lock_guard<dxmt::mutex> lock(sm50_mutex_);
      if (!shader) {
        sm50_error_t err = nullptr;
        MTL_SHADER_REFLECTION dummy_refl{};
        if (SM50Initialize(bytecode_.data(), bytecode_.size(), &shader, &dummy_refl, &err)) {
          ERR("Failed to re-initialize shader: ", err ? SM50GetErrorMessageString(err) : "<null>");
          if (err)
            SM50FreeError(err);
          return {};
        }
      }
      ++sm50_refcount_;
      return ScopedSM50Handle(this, shader);
    }

    virtual void
    release_sm50() override {
      sm50_shader_t to_destroy = nullptr;
      {
        std::lock_guard<dxmt::mutex> lock(sm50_mutex_);
        if (sm50_refcount_ == 0 || --sm50_refcount_ > 0)
          return;
        to_destroy = shader;
        shader = nullptr;
      }
      if (to_destroy)
        SM50Destroy(to_destroy);
    }
    virtual MTL_SHADER_REFLECTION &reflection() { return reflection_; }
    virtual MTL_SM50_SHADER_ARGUMENT *constant_buffers_info() {
      return arguments_info_buffer;
    };
    virtual MTL_SM50_SHADER_ARGUMENT *arguments_info() {
      return arguments_info_buffer + reflection_.NumConstantBuffers;
    };
    virtual CompiledShader *get_shader(ShaderVariant variant, bool low_priority = false) {
      CompiledShader *hit = nullptr;
      {
        std::shared_lock<dxmt::shared_mutex> shared_lock(variants_mutex_);
        if (auto it = variants.find(variant); it != variants.end()) {
          hit = it->second.get();
        }
      }
      if (hit) {
        if (!low_priority && !hit->GetIsDone())
          cache->scheduler_.promote(hit);
        return hit;
      }
      bool promote_hit = false;
      {
        std::unique_lock<dxmt::shared_mutex> lock(variants_mutex_);
        auto c = variants.insert({variant, nullptr});
        if (c.second) {
          c.first->second = std::visit(
              [=, this](auto var) {
                return CreateVariantShader(cache->device, this, var);
              },
              variant);
          if (low_priority)
            cache->scheduler_.submit_low_priority(c.first->second.get());
          else
            cache->scheduler_.submit(c.first->second.get());
        } else if (!low_priority && !c.first->second->GetIsDone()) {
          promote_hit = true;
        }
        hit = c.first->second.get();
      }
      if (promote_hit)
        cache->scheduler_.promote(hit);
      return hit;
    }
    virtual const Sha1Digest &sha1() { return sha1_; };

#ifdef DXMT_DEBUG
    virtual void dump() {
      std::fstream dump_out;
      dump_out.open("shader_dump_" + sha1_.string() + ".cso",
                    std::ios::out | std::ios::binary);
      if (dump_out) {
        dump_out.write(reinterpret_cast<const char *>(bytecode_.data()), bytecode_.size());
      }
      dump_out.close();
      WARN("shader dumped to ./shader_dump_" + sha1_.string() + ".cso");
    }
#else
    virtual void dump() {}
#endif

    virtual WMT::Reference<WMT::DispatchData> find_cached_variant(Sha1Digest &variant_digest) final {
      auto reader = cache->scache_.getReader();
      if (reader)
        return reader->get(std::make_pair(sha1_, variant_digest));
      return {};
    };
    virtual void update_cached_variant(Sha1Digest &variant_digest, WMT::DispatchData data) final {
      auto writer = cache->scache_.getWriter();
      if (writer)
        writer->set(std::make_pair(sha1_, variant_digest), data);
    }
  };

  class CachedInputLayout final : public InputLayout {
  private:
  public:
    CachedInputLayout(
        std::vector<MTL_SHADER_INPUT_LAYOUT_ELEMENT_DESC> &&attributes,
        uint32_t input_slot_mask)
        : attributes_(attributes), input_slot_mask_(input_slot_mask) {
      Sha1HashState h;
      h.update(input_slot_mask);
      h.update(attributes_.size());
      for (auto &el : attributes_) {
        h.update(el);
      }
      sha1_ = h.final();
    }

    virtual uint32_t input_slot_mask() final { return input_slot_mask_; }

    virtual uint32_t input_layout_element(
        MTL_SHADER_INPUT_LAYOUT_ELEMENT_DESC **ppElements) final {
      *ppElements = attributes_.data();
      return attributes_.size();
    }

    virtual Sha1Digest &sha1() final { return sha1_; }

    std::vector<MTL_SHADER_INPUT_LAYOUT_ELEMENT_DESC> attributes_;
    Sha1Digest sha1_;
    uint32_t input_slot_mask_;
  };

  class BinaryArchiveManager final : public PipelineBinaryArchiveSink {
  public:
    BinaryArchiveManager(WMT::Device mtl_device, WMTMetalVersion metal_version) :
        idle_flush_seconds_(
            std::max(0, Config::getInstance().getOption<int>("d3d11.binaryArchiveFlushIdleSeconds", 60))
        ) {
      if (env::getEnvVar("DXMT_SHADER_CACHE") == "0" ||
          env::getEnvVar("DXMT_BINARY_ARCHIVE") == "0" ||
          !Config::getInstance().getOption<bool>("d3d11.binaryArchive", true))
        return;

      std::string dir = env::getEnvVar("DXMT_BINARY_ARCHIVE_PATH");
      if (dir.empty())
        dir = env::getEnvVar("DXMT_SHADER_CACHE_PATH");
      if (!dir.empty() && dir.starts_with("/")) {
        if (!dir.ends_with('/'))
          dir += "/";
      } else {
        dir = str::format("dxmt/", env::getExeName(), "/");
      }
      path_ = str::format(dir, "pipelines_", (unsigned int)metal_version, ".mtlarc");

      WMT::Reference<WMT::Error> err;
      lookup_archive = mtl_device.newBinaryArchive(path_.c_str(), err);
      WMT::Reference<WMT::Error> ser_err;
      if (lookup_archive) {
        serialize_archive = mtl_device.newBinaryArchive(path_.c_str(), ser_err);
      } else {
        WMT::Reference<WMT::Error> empty_err;
        serialize_archive = mtl_device.newBinaryArchive(nullptr, empty_err);
      }
      if (!serialize_archive)
        return;

      writer_thread_ = dxmt::thread([this]() { writerLoop(); });
      writer_started_.store(true, std::memory_order_release);
    }

    ~BinaryArchiveManager() override {
      shutdown();
    }

    void notifyCompiled() noexcept override {
      pending_count_.fetch_add(1, std::memory_order_relaxed);
      if (!serialize_archive || idle_flush_seconds_ <= 0)
        return;
      std::lock_guard<dxmt::mutex> lock(mutex_);
      last_notify_time_ = std::chrono::steady_clock::now();
      if (!armed_) {
        armed_ = true;
        flush_requested_ = true;
        cv_.notify_one();
      }
    }

    void notifyCompileBegin() noexcept override {
      active_compiles_.fetch_add(1, std::memory_order_acq_rel);
    }

    void notifyCompileEnd() noexcept override {
      if (active_compiles_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::lock_guard<dxmt::mutex> lock(mutex_);
        if (armed_)
          cv_.notify_one();
      }
    }

    void shutdown() {
      bool expected = true;
      if (!writer_started_.compare_exchange_strong(expected, false))
        return;
      {
        std::lock_guard<dxmt::mutex> lock(mutex_);
        stop_ = true;
        flush_requested_ = true;
      }
      cv_.notify_one();
      if (writer_thread_.joinable())
        writer_thread_.join();
      flushNow();
      if (serialize_archive) {
        WMT::Reference<WMT::Error> drain_err;
        serialize_archive.serialize(nullptr, drain_err);
      }
    }

  private:
    void flushNow() {
      if (!serialize_archive || path_.empty())
        return;
      uint32_t pending = pending_count_.exchange(0, std::memory_order_acq_rel);
      if (pending == 0)
        return;
      auto pool = WMT::MakeAutoreleasePool();
      WMT::Reference<WMT::Error> err;
      serialize_archive.serialize(path_.c_str(), err);
    }

    void writerLoop() {
      for (;;) {
        {
          std::unique_lock<dxmt::mutex> lock(mutex_);
          cv_.wait(lock, [this]() { return stop_ || flush_requested_; });
          if (stop_)
            break;
          const auto idle_delay = std::chrono::seconds(idle_flush_seconds_);
          while (!stop_) {
            auto now = std::chrono::steady_clock::now();
            auto deadline = last_notify_time_ + idle_delay;
            if (now >= deadline) {
              if (active_compiles_.load(std::memory_order_acquire) == 0)
                break;
              cv_.wait_for(lock, std::chrono::seconds(1));
              continue;
            }
            cv_.wait_for(lock, deadline - now);
          }
          flush_requested_ = false;
          armed_ = false;
          if (stop_)
            break;
        }
        flushNow();
      }
    }

    int idle_flush_seconds_;
    std::string path_;
    std::atomic<uint32_t> pending_count_{0};
    std::atomic<uint32_t> active_compiles_{0};
    std::atomic<bool> writer_started_{false};
    dxmt::mutex mutex_;
    dxmt::condition_variable cv_;
    dxmt::thread writer_thread_;
    std::chrono::steady_clock::time_point last_notify_time_{};
    bool flush_requested_ = false;
    bool armed_ = false;
    bool stop_ = false;
  };

  ShaderCache& scache_;
  PipelineCatalog catalog_;
  bool prewarm_enabled_ = false;
  BinaryArchiveManager archive_manager_;

  task_scheduler<ThreadpoolWork *> scheduler_;

  MTLD3D11Device *device;
  StateObjectCache<D3D11_BLEND_DESC1, IMTLD3D11BlendState> blend_states;

  std::unordered_map<MTL_INPUT_LAYOUT_DESC, std::unique_ptr<CachedInputLayout>> input_layouts;
  std::unordered_map<Sha1Digest, CachedInputLayout *> input_layouts_by_sha1_;
  dxmt::shared_mutex mutex_ia_;

  StateObjectCache<MTL_STREAM_OUTPUT_DESC, IMTLD3D11StreamOutputLayout>
      so_layouts;
  dxmt::mutex mutex_so_;

  std::unordered_map<Sha1Digest, std::unique_ptr<CachedSM50Shader>> shaders_;
  std::shared_mutex mutex_shares;

  std::unordered_map<MTL_GRAPHICS_PIPELINE_DESC, std::unique_ptr<MTLCompiledGraphicsPipeline>> pipelines_;
  dxmt::shared_mutex mutex_;

  std::unordered_map<MTL_GRAPHICS_PIPELINE_DESC, std::unique_ptr<MTLCompiledGeometryPipeline>> pipelines_gs_;
  dxmt::shared_mutex mutex_gs_;

  std::unordered_map<MTL_GRAPHICS_PIPELINE_DESC, std::unique_ptr<MTLCompiledTessellationMeshPipeline>> pipelines_ts_;
  dxmt::shared_mutex mutex_ts_;

  std::unordered_map<ManagedShader, std::unique_ptr<MTLCompiledComputePipeline>> pipelines_cs_;
  dxmt::shared_mutex mutex_cs_;

  CachedSM50Shader *CreateShader(const void *pBytecode,
                                 uint32_t BytecodeLength) {
    auto sha1 = Sha1HashState::compute(pBytecode, BytecodeLength);
    {
      std::shared_lock<std::shared_mutex> lock(mutex_shares);
      auto result = shaders_.find(sha1);
      if (result != shaders_.end()) {
        return result->second.get();
      }
    }
    sm50_error_t err = nullptr;
    sm50_shader_t sm50 = nullptr;
    MTL_SHADER_REFLECTION reflection;
    if (SM50Initialize(pBytecode, BytecodeLength, &sm50, &reflection, &err)) {
      ERR("Failed to initialize shader: ", err ? SM50GetErrorMessageString(err) : "<null>");
      if (err)
        SM50FreeError(err);
      return nullptr;
    }
    auto shader = std::make_unique<CachedSM50Shader>(this, sm50, pBytecode, BytecodeLength, sha1, reflection);
    {
      std::unique_lock<std::shared_mutex> lock(mutex_shares);
      auto result = shaders_.find(sha1);
      if (result != shaders_.end()) {
        return result->second.get();
      }
      return shaders_.emplace(sha1, std::move(shader)).first->second.get();
    }
  }

  static std::string
  resolveCatalogPath(WMTMetalVersion metal_version) {
    std::string dir = env::getEnvVar("DXMT_PIPELINE_CACHE_PATH");
    if (dir.empty()) {
      std::string base = env::getEnvVar("LOCALAPPDATA");
      if (base.empty())
        base = env::getEnvVar("XDG_CACHE_HOME");
      if (base.empty()) {
        std::string home = env::getEnvVar("HOME");
        if (!home.empty())
          base = home + "/.cache";
      }
      if (base.empty())
        return {};
      dir = base + env::PlatformDirSlash + "dxmt";
    }
    env::createDirectory(dir);
    return str::format(dir, env::PlatformDirSlash, env::getExeName(), "_pso_", (unsigned int)metal_version, ".bin");
  }

  static bool
  buildRecipeFromDesc(const MTL_GRAPHICS_PIPELINE_DESC *pDesc, PipelineRecipe &r) {
    if (!pDesc || !pDesc->VertexShader || !pDesc->BlendState || pDesc->SOLayout ||
        pDesc->NumColorAttachments > 8 || pDesc->SampleCount == 0)
      return false;
    const bool has_gs = pDesc->GeometryShader != nullptr;
    const bool has_ts = (pDesc->HullShader != nullptr || pDesc->DomainShader != nullptr);
    if (has_gs && has_ts)
      return false;
    if (has_ts && (!pDesc->HullShader || !pDesc->DomainShader))
      return false;
    r = {};
    r.vs_sha1 = pDesc->VertexShader->sha1();
    if (pDesc->PixelShader) {
      r.has_ps = 1;
      r.ps_sha1 = pDesc->PixelShader->sha1();
    }
    if (pDesc->InputLayout) {
      r.has_il = 1;
      r.il_sha1 = pDesc->InputLayout->sha1();
    }
    if (has_gs) {
      r.has_gs = 1;
      r.gs_sha1 = pDesc->GeometryShader->sha1();
      r.gs_strip_topology = pDesc->GSStripTopology ? 1 : 0;
      r.index_buffer_format = static_cast<uint8_t>(pDesc->IndexBufferFormat);
    } else if (has_ts) {
      r.has_ts = 1;
      r.hs_sha1 = pDesc->HullShader->sha1();
      r.ds_sha1 = pDesc->DomainShader->sha1();
      r.index_buffer_format = static_cast<uint8_t>(pDesc->IndexBufferFormat);
    }
    const unsigned num_color = std::min<unsigned>(pDesc->NumColorAttachments, 8u);
    r.num_color_attachments = static_cast<uint8_t>(num_color);
    r.sample_count = pDesc->SampleCount;
    r.rasterization_enabled = pDesc->RasterizationEnabled ? 1 : 0;
    for (unsigned i = 0; i < num_color; ++i)
      r.color_formats[i] = static_cast<uint32_t>(pDesc->ColorAttachmentFormats[i]);
    r.depth_stencil_format = static_cast<uint32_t>(pDesc->DepthStencilFormat);
    r.topology_class = static_cast<uint32_t>(pDesc->TopologyClass);
    r.sample_mask = pDesc->SampleMask;
    r.gs_passthrough = pDesc->GSPassthrough;

    D3D11_BLEND_DESC1 bd{};
    pDesc->BlendState->GetDesc1(&bd);
    r.independent_blend_enable = bd.IndependentBlendEnable ? 1 : 0;
    r.alpha_to_coverage_enable = bd.AlphaToCoverageEnable ? 1 : 0;
    unsigned n_rt = bd.IndependentBlendEnable ? 8u : 1u;
    for (unsigned i = 0; i < n_rt; ++i) {
      const auto &src = bd.RenderTarget[i];
      auto &dst = r.blend_targets[i];
      dst.blend_enable = src.BlendEnable ? 1 : 0;
      dst.logic_op_enable = src.LogicOpEnable ? 1 : 0;
      if (dst.blend_enable) {
        dst.src_blend = static_cast<uint8_t>(src.SrcBlend);
        dst.dest_blend = static_cast<uint8_t>(src.DestBlend);
        dst.blend_op = static_cast<uint8_t>(src.BlendOp);
        dst.src_blend_alpha = static_cast<uint8_t>(src.SrcBlendAlpha);
        dst.dest_blend_alpha = static_cast<uint8_t>(src.DestBlendAlpha);
        dst.blend_op_alpha = static_cast<uint8_t>(src.BlendOpAlpha);
      }
      if (dst.logic_op_enable) {
        dst.logic_op = static_cast<uint8_t>(src.LogicOp);
      }
      dst.write_mask = src.RenderTargetWriteMask;
    }
    return PipelineCatalog::isValidRecipe(r);
  }

  void
  prewarmGraphicsRecipes(const std::vector<PipelineRecipe> &recipes) {
    if (!prewarm_enabled_ || recipes.empty())
      return;
    for (const auto &r : recipes) {
      if (!PipelineCatalog::isValidRecipe(r))
        continue;
      ManagedShader vs = nullptr;
      ManagedShader ps = nullptr;
      ManagedShader gs = nullptr;
      ManagedShader hs = nullptr;
      ManagedShader ds = nullptr;
      ManagedInputLayout il = nullptr;
      {
        std::shared_lock<std::shared_mutex> lock(mutex_shares);
        auto it_vs = shaders_.find(r.vs_sha1);
        if (it_vs == shaders_.end())
          continue;
        vs = it_vs->second.get();
        if (r.has_ps) {
          auto it_ps = shaders_.find(r.ps_sha1);
          if (it_ps == shaders_.end())
            continue;
          ps = it_ps->second.get();
        }
        if (r.has_gs) {
          auto it_gs = shaders_.find(r.gs_sha1);
          if (it_gs == shaders_.end())
            continue;
          gs = it_gs->second.get();
        }
        if (r.has_ts) {
          auto it_hs = shaders_.find(r.hs_sha1);
          auto it_ds = shaders_.find(r.ds_sha1);
          if (it_hs == shaders_.end() || it_ds == shaders_.end())
            continue;
          hs = it_hs->second.get();
          ds = it_ds->second.get();
        }
      }
      if (r.has_il) {
        std::shared_lock<dxmt::shared_mutex> lock(mutex_ia_);
        auto it_il = input_layouts_by_sha1_.find(r.il_sha1);
        if (it_il == input_layouts_by_sha1_.end())
          continue;
        il = it_il->second;
      }

      D3D11_BLEND_DESC1 bd = kDefaultBlendDesc;
      bd.IndependentBlendEnable = r.independent_blend_enable ? TRUE : FALSE;
      bd.AlphaToCoverageEnable = r.alpha_to_coverage_enable ? TRUE : FALSE;
      unsigned n_rt = bd.IndependentBlendEnable ? 8u : 1u;
      for (unsigned i = 0; i < n_rt; ++i) {
        const auto &src = r.blend_targets[i];
        auto &dst = bd.RenderTarget[i];
        dst.BlendEnable = src.blend_enable ? TRUE : FALSE;
        dst.LogicOpEnable = src.logic_op_enable ? TRUE : FALSE;
        if (src.blend_enable) {
          dst.SrcBlend = static_cast<D3D11_BLEND>(src.src_blend);
          dst.DestBlend = static_cast<D3D11_BLEND>(src.dest_blend);
          dst.BlendOp = static_cast<D3D11_BLEND_OP>(src.blend_op);
          dst.SrcBlendAlpha = static_cast<D3D11_BLEND>(src.src_blend_alpha);
          dst.DestBlendAlpha = static_cast<D3D11_BLEND>(src.dest_blend_alpha);
          dst.BlendOpAlpha = static_cast<D3D11_BLEND_OP>(src.blend_op_alpha);
        }
        if (src.logic_op_enable) {
          dst.LogicOp = static_cast<D3D11_LOGIC_OP>(src.logic_op);
        }
        dst.RenderTargetWriteMask = src.write_mask;
      }
      Com<IMTLD3D11BlendState> bs;
      if (FAILED(blend_states.CreateStateObject(&bd, &bs)))
        continue;

      MTL_GRAPHICS_PIPELINE_DESC desc{};
      desc.VertexShader = vs;
      desc.HullShader = hs;
      desc.DomainShader = ds;
      desc.GeometryShader = gs;
      desc.PixelShader = ps;
      desc.BlendState = bs.ptr();
      desc.InputLayout = il;
      desc.NumColorAttachments = r.num_color_attachments;
      for (unsigned i = 0; i < r.num_color_attachments; ++i)
        desc.ColorAttachmentFormats[i] = static_cast<WMTPixelFormat>(r.color_formats[i]);
      desc.DepthStencilFormat = static_cast<WMTPixelFormat>(r.depth_stencil_format);
      desc.TopologyClass = static_cast<WMTPrimitiveTopologyClass>(r.topology_class);
      desc.RasterizationEnabled = r.rasterization_enabled != 0;
      desc.SampleCount = r.sample_count;
      desc.GSStripTopology = r.has_gs && (r.gs_strip_topology != 0);
      desc.IndexBufferFormat = (r.has_gs || r.has_ts)
                                   ? static_cast<SM50_INDEX_BUFFER_FORMAT>(r.index_buffer_format)
                                   : SM50_INDEX_BUFFER_FORMAT_NONE;
      desc.SampleMask = r.sample_mask;
      desc.GSPassthrough = r.gs_passthrough;

      if (r.has_gs) {
        {
          std::shared_lock<dxmt::shared_mutex> shared_lock(mutex_gs_);
          if (pipelines_gs_.find(desc) != pipelines_gs_.end())
            continue;
        }
        std::unique_lock<dxmt::shared_mutex> lock(mutex_gs_);
        if (pipelines_gs_.find(desc) != pipelines_gs_.end())
          continue;
        auto [iter, inserted] =
            pipelines_gs_.insert({desc, CreateGeometryPipeline(device, &desc, true, &archive_manager_)});
        if (inserted)
          scheduler_.submit_low_priority(iter->second.get());
      } else if (r.has_ts) {
        {
          std::shared_lock<dxmt::shared_mutex> shared_lock(mutex_ts_);
          if (pipelines_ts_.find(desc) != pipelines_ts_.end())
            continue;
        }
        std::unique_lock<dxmt::shared_mutex> lock(mutex_ts_);
        if (pipelines_ts_.find(desc) != pipelines_ts_.end())
          continue;
        auto [iter, inserted] =
            pipelines_ts_.insert({desc, CreateTessellationMeshPipeline(device, &desc, true, &archive_manager_)});
        if (inserted)
          scheduler_.submit_low_priority(iter->second.get());
      } else {
        {
          std::shared_lock<dxmt::shared_mutex> shared_lock(mutex_);
          if (pipelines_.find(desc) != pipelines_.end())
            continue;
        }
        std::unique_lock<dxmt::shared_mutex> lock(mutex_);
        if (pipelines_.find(desc) != pipelines_.end())
          continue;
        auto [iter, inserted] = pipelines_.insert({desc, CreateGraphicsPipeline(device, &desc, true, &archive_manager_)});
        if (inserted)
          scheduler_.submit_low_priority(iter->second.get());
      }
    }
  }

  void
  prewarmComputeShader(ManagedShader shader) {
    if (!prewarm_enabled_ || !shader)
      return;
    {
      std::shared_lock<dxmt::shared_mutex> shared_lock(mutex_cs_);
      if (pipelines_cs_.find(shader) != pipelines_cs_.end())
        return;
    }
    std::unique_lock<dxmt::shared_mutex> lock(mutex_cs_);
    if (pipelines_cs_.find(shader) != pipelines_cs_.end())
      return;
    auto [iter, inserted] = pipelines_cs_.insert({shader, CreateComputePipeline(device, shader, true, &archive_manager_)});
    if (inserted)
      scheduler_.submit_low_priority(iter->second.get());
  }

  virtual HRESULT AddVertexShader(const void *pBytecode,
                                  uint32_t BytecodeLength,
                                  ID3D11VertexShader **ppShader) override {
    auto managed_shader = CreateShader(pBytecode, BytecodeLength);
    if (!managed_shader) {
      return E_FAIL;
    }
    if (prewarm_enabled_)
      prewarmGraphicsRecipes(catalog_.onVertexShaderLoaded(managed_shader->sha1()));
    *ppShader =
        ref(new TShaderBase<ID3D11VertexShader, MTLD3D10VertexShader>(device, managed_shader));
    return S_OK;
  }

  virtual HRESULT AddPixelShader(const void *pBytecode, uint32_t BytecodeLength,
                                 ID3D11PixelShader **ppShader) override {
    auto managed_shader = CreateShader(pBytecode, BytecodeLength);
    if (!managed_shader) {
      return E_FAIL;
    }
    if (prewarm_enabled_)
      prewarmGraphicsRecipes(catalog_.onPixelShaderLoaded(managed_shader->sha1()));
    *ppShader = ref(new TShaderBase<ID3D11PixelShader, MTLD3D10PixelShader>(device, managed_shader));
    return S_OK;
  }

  virtual HRESULT AddHullShader(const void *pBytecode, uint32_t BytecodeLength,
                                ID3D11HullShader **ppShader) override {
    auto managed_shader = CreateShader(pBytecode, BytecodeLength);
    if (!managed_shader) {
      return E_FAIL;
    }
    if (prewarm_enabled_)
      prewarmGraphicsRecipes(catalog_.onHullShaderLoaded(managed_shader->sha1()));
    *ppShader = ref(new TShaderBase<ID3D11HullShader>(device, managed_shader));
    return S_OK;
  }

  virtual HRESULT AddDomainShader(const void *pBytecode,
                                  uint32_t BytecodeLength,
                                  ID3D11DomainShader **ppShader) override {
    auto managed_shader = CreateShader(pBytecode, BytecodeLength);
    if (!managed_shader) {
      return E_FAIL;
    }
    if (prewarm_enabled_)
      prewarmGraphicsRecipes(catalog_.onDomainShaderLoaded(managed_shader->sha1()));
    *ppShader =
        ref(new TShaderBase<ID3D11DomainShader>(device, managed_shader));
    return S_OK;
  }

  virtual HRESULT AddGeometryShader(const void *pBytecode,
                                    uint32_t BytecodeLength,
                                    ID3D11GeometryShader **ppShader) override {
    auto managed_shader = CreateShader(pBytecode, BytecodeLength);
    if (!managed_shader) {
      return E_FAIL;
    }
    if (prewarm_enabled_)
      prewarmGraphicsRecipes(catalog_.onGeometryShaderLoaded(managed_shader->sha1()));
    *ppShader =
        ref(new TShaderBase<ID3D11GeometryShader, MTLD3D10GeometryShader>(device, managed_shader));
    return S_OK;
  }

  virtual HRESULT AddComputeShader(const void *pBytecode,
                                   uint32_t BytecodeLength,
                                   ID3D11ComputeShader **ppShader) override {
    auto managed_shader = CreateShader(pBytecode, BytecodeLength);
    if (!managed_shader) {
      return E_FAIL;
    }
    prewarmComputeShader(managed_shader);
    *ppShader =
        ref(new TShaderBase<ID3D11ComputeShader>(device, managed_shader));
    return S_OK;
  }

  HRESULT AddInputLayout(const void *pShaderBytecodeWithInputSignature,
                         const D3D11_INPUT_ELEMENT_DESC *pInputElementDesc,
                         UINT NumElements,
                         IMTLD3D11InputLayout **ppInputLayout) override {
    CachedInputLayout *layout = nullptr;
    HRESULT hr;
    {
      std::unique_lock<dxmt::shared_mutex> lock(mutex_ia_);
      std::vector<MTL_SHADER_INPUT_LAYOUT_ELEMENT_DESC> buffer(NumElements);
      uint32_t num_metal_ia_elements;
      if (FAILED(hr = ExtractMTLInputLayoutElements(
              device, pShaderBytecodeWithInputSignature, pInputElementDesc,
              NumElements, buffer.data(), &num_metal_ia_elements))) {
        return hr;
      }
      buffer.resize(num_metal_ia_elements);
      auto it = input_layouts.find(buffer);
      if (it == input_layouts.end()) {
        uint32_t input_slot_mask = 0;
        for (auto &element : buffer) {
          input_slot_mask |= (1 << element.Slot);
        }
        auto created = std::make_unique<CachedInputLayout>(std::move(buffer), input_slot_mask);
        layout = created.get();
        input_layouts_by_sha1_.emplace(layout->sha1(), layout);
        input_layouts.emplace(layout->attributes_, std::move(created));
      } else {
        layout = it->second.get();
      }
    }
    if (prewarm_enabled_ && layout)
      prewarmGraphicsRecipes(catalog_.onInputLayoutLoaded(layout->sha1()));
    *ppInputLayout = ref(new MTLD3D11InputLayout(device, layout));
    return hr;
  }

  HRESULT
  AddStreamOutputLayout(const void *pShaderBytecode, UINT NumEntries,
                        const D3D11_SO_DECLARATION_ENTRY *pEntries,
                        UINT NumStrides, const UINT *pStrides,
                        UINT RasterizedStream,
                        IMTLD3D11StreamOutputLayout **ppSOLayout) override {
    std::lock_guard<dxmt::mutex> lock(mutex_so_);
    std::vector<MTL_SHADER_STREAM_OUTPUT_ELEMENT_DESC> buffer(NumEntries * 4);
    std::array<uint32_t, 4> strides = {{}};
    uint32_t num_metal_so_elements;
    if (FAILED(ExtractMTLStreamOutputElements(
            device, pShaderBytecode, NumEntries, pEntries, buffer.data(),
            &num_metal_so_elements))) {
      return E_FAIL;
    }
    buffer.resize(num_metal_so_elements);
    for (unsigned i = 0; i < NumStrides; i++) {
      strides[i] = pStrides[i];
    }
    MTL_STREAM_OUTPUT_DESC desc;
    memcpy(desc.Strides, strides.data(), sizeof(strides));
    desc.Elements = std::move(buffer);
    desc.RasterizedStream = RasterizedStream;
    return so_layouts.CreateStateObject(&desc, ppSOLayout);
  };

  HRESULT AddBlendState(const D3D11_BLEND_DESC1 *pBlendDesc,
                        IMTLD3D11BlendState **ppBlendState) override {
    return blend_states.CreateStateObject(pBlendDesc, ppBlendState);
  }

  void GetGraphicsPipeline(MTL_GRAPHICS_PIPELINE_DESC *pDesc,
                           MTLCompiledGraphicsPipeline **ppPipeline,
                           bool low_priority = false) override {
    // Ordinary graphics pipelines never inspect IndexBufferFormat or
    // GSStripTopology; normalize them so runtime draws share cache keys with
    // prewarmed recipes and across index formats.
    MTL_GRAPHICS_PIPELINE_DESC desc = *pDesc;
    desc.NumColorAttachments = std::min<UINT>(desc.NumColorAttachments, 8u);
    desc.HullShader = nullptr;
    desc.DomainShader = nullptr;
    desc.GeometryShader = nullptr;
    desc.IndexBufferFormat = SM50_INDEX_BUFFER_FORMAT_NONE;
    desc.GSStripTopology = false;

    MTLCompiledGraphicsPipeline *hit = nullptr;
    {
      std::shared_lock<dxmt::shared_mutex> shared_lock(mutex_);
      if (auto iter = pipelines_.find(desc); iter != pipelines_.end()) {
        hit = iter->second.get();
      }
    }
    if (hit) {
      if (!low_priority)
        promotePipeline(hit);
      *ppPipeline = hit;
      return;
    }

    bool inserted = false;
    bool promote_hit = false;
    {
      std::unique_lock<dxmt::shared_mutex> lock(mutex_);
      if (auto iter = pipelines_.find(desc); iter != pipelines_.end()) {
        hit = iter->second.get();
        promote_hit = !low_priority;
      } else {
        auto res = pipelines_.insert({desc, CreateGraphicsPipeline(device, &desc, low_priority, &archive_manager_)});
        inserted = res.second;
        if (!inserted) {
          D3D11_ASSERT(0 && "duplicated graphics pipeline");
        } else {
          if (low_priority)
            scheduler_.submit_low_priority(res.first->second.get());
          else
            scheduler_.submit(res.first->second.get());
        }
        hit = res.first->second.get();
      }
    }
    if (promote_hit)
      promotePipeline(hit);
    *ppPipeline = hit;
    if (inserted && prewarm_enabled_) {
      PipelineRecipe recipe;
      if (buildRecipeFromDesc(&desc, recipe))
        catalog_.record(recipe);
    }
  }

  void GetGeometryPipeline(
      MTL_GRAPHICS_PIPELINE_DESC *pDesc,
      MTLCompiledGeometryPipeline **ppPipeline) override {
    MTL_GRAPHICS_PIPELINE_DESC desc = *pDesc;
    desc.NumColorAttachments = std::min<UINT>(desc.NumColorAttachments, 8u);
    desc.HullShader = nullptr;
    desc.DomainShader = nullptr;
    MTLCompiledGeometryPipeline *hit = nullptr;
    {
      std::shared_lock<dxmt::shared_mutex> shared_lock(mutex_gs_);
      if (auto iter = pipelines_gs_.find(desc); iter != pipelines_gs_.end()) {
        hit = iter->second.get();
      }
    }
    if (hit) {
      promotePipeline(hit);
      *ppPipeline = hit;
      return;
    }
    bool inserted = false;
    bool promote_hit = false;
    {
      std::unique_lock<dxmt::shared_mutex> lock(mutex_gs_);
      if (auto iter = pipelines_gs_.find(desc); iter != pipelines_gs_.end()) {
        hit = iter->second.get();
        promote_hit = true;
      } else {
        auto res = pipelines_gs_.insert({desc, CreateGeometryPipeline(device, &desc, false, &archive_manager_)});
        inserted = res.second;
        if (!inserted) {
          D3D11_ASSERT(0 && "duplicated geometry pipeline");
        } else {
          scheduler_.submit(res.first->second.get());
        }
        hit = res.first->second.get();
      }
    }
    if (promote_hit)
      promotePipeline(hit);
    *ppPipeline = hit;
    if (inserted && prewarm_enabled_) {
      PipelineRecipe recipe;
      if (buildRecipeFromDesc(&desc, recipe))
        catalog_.record(recipe);
    }
  }

  void GetTessellationPipeline(MTL_GRAPHICS_PIPELINE_DESC * pDesc,
                                   MTLCompiledTessellationMeshPipeline *
                                       *ppPipeline) override {
    MTL_GRAPHICS_PIPELINE_DESC desc = *pDesc;
    desc.NumColorAttachments = std::min<UINT>(desc.NumColorAttachments, 8u);
    desc.GeometryShader = nullptr;
    desc.GSStripTopology = false;
    MTLCompiledTessellationMeshPipeline *hit = nullptr;
    {
      std::shared_lock<dxmt::shared_mutex> shared_lock(mutex_ts_);
      if (auto iter = pipelines_ts_.find(desc); iter != pipelines_ts_.end()) {
        hit = iter->second.get();
      }
    }
    if (hit) {
      promotePipeline(hit);
      *ppPipeline = hit;
      return;
    }
    bool inserted = false;
    bool promote_hit = false;
    {
      std::unique_lock<dxmt::shared_mutex> lock(mutex_ts_);
      if (auto iter = pipelines_ts_.find(desc); iter != pipelines_ts_.end()) {
        hit = iter->second.get();
        promote_hit = true;
      } else {
        auto res = pipelines_ts_.insert({desc, CreateTessellationMeshPipeline(device, &desc, false, &archive_manager_)});
        inserted = res.second;
        if (!inserted) {
          D3D11_ASSERT(0 && "duplicated tessellation pipeline");
        } else {
          scheduler_.submit(res.first->second.get());
        }
        hit = res.first->second.get();
      }
    }
    if (promote_hit)
      promotePipeline(hit);
    *ppPipeline = hit;
    if (inserted && prewarm_enabled_) {
      PipelineRecipe recipe;
      if (buildRecipeFromDesc(&desc, recipe))
        catalog_.record(recipe);
    }
  }

  template <typename PipelineT>
  void
  promotePipeline(PipelineT *pipeline) {
    if (!pipeline || pipeline->GetIsDone())
      return;
    std::vector<ThreadpoolWork *> deps;
    pipeline->CollectDependencies(deps);
    for (auto *dep : deps) {
      if (dep && !dep->GetIsDone())
        scheduler_.promote(dep);
    }
    scheduler_.promote(pipeline);
  }

  void GetComputePipeline(MTL_COMPUTE_PIPELINE_DESC *pDesc,
                                  MTLCompiledComputePipeline **ppPipeline) override {
    MTLCompiledComputePipeline *hit = nullptr;
    {
      std::shared_lock<dxmt::shared_mutex> shared_lock(mutex_cs_);
      if (auto iter = pipelines_cs_.find(pDesc->ComputeShader); iter != pipelines_cs_.end()) {
        hit = iter->second.get();
      }
    }
    if (hit) {
      promotePipeline(hit);
      *ppPipeline = hit;
      return;
    }
    bool promote_hit = false;
    {
      std::unique_lock<dxmt::shared_mutex> lock(mutex_cs_);
      if (auto iter = pipelines_cs_.find(pDesc->ComputeShader); iter != pipelines_cs_.end()) {
        hit = iter->second.get();
        promote_hit = true;
      } else {
        auto res = pipelines_cs_.insert({pDesc->ComputeShader, CreateComputePipeline(device, pDesc->ComputeShader, false, &archive_manager_)});
        if (!res.second) {
          D3D11_ASSERT(0 && "duplicated compute pipeline");
        } else {
          scheduler_.submit(res.first->second.get());
        }
        hit = res.first->second.get();
      }
    }
    if (promote_hit)
      promotePipeline(hit);
    *ppPipeline = hit;
  }

public:
  ~PipelineCache() override {
    // Members are destroyed in reverse declaration order. Join workers while
    // shader variants, pipelines, binary archive sink and their dependencies
    // are still alive.
    scheduler_.shutdown();
    archive_manager_.shutdown();
    if (prewarm_enabled_)
      catalog_.flush();
  }

  PipelineCache(MTLD3D11Device *pDevice) :
      scache_(ShaderCache::getInstance(pDevice->GetDXMTDevice().metalVersion())),
      catalog_(static_cast<uint32_t>(kDXMTShaderCacheVersion),
               static_cast<uint32_t>(pDevice->GetDXMTDevice().metalVersion())),
      prewarm_enabled_(
          Config::getInstance().getOption<bool>("d3d11.pipelinePrewarm", true) &&
          env::getEnvVar("DXMT_SHADER_CACHE") != "0"
      ),
      archive_manager_(pDevice->GetMTLDevice(), pDevice->GetDXMTDevice().metalVersion()),
      // A title that reports more CPUs than the machine has (Wine's WINE_CPU_TOPOLOGY) would otherwise get too
      // many compile workers; d3d11.compilerThreads bounds them (0: half the CPUs clamped to [2, 6] when <= 12).
      scheduler_(std::max(0, Config::getInstance().getOption<int>("d3d11.compilerThreads", 0))),
      device(pDevice),
      blend_states(pDevice),
      so_layouts(pDevice) {
    SetLowPriorityCompileHook(&WMTSetLowPriorityCompile);
    if (prewarm_enabled_) {
      std::string catalog_path = resolveCatalogPath(pDevice->GetDXMTDevice().metalVersion());
      if (!catalog_path.empty()) {
        catalog_.loadFromFile(catalog_path);
        catalog_.setPath(catalog_path);
      }
    }
  };
};

std::unique_ptr<MTLD3D11PipelineCacheBase>
InitializePipelineCache(MTLD3D11Device *device) {
  return std::make_unique<PipelineCache>(device);
}

}; // namespace dxmt
