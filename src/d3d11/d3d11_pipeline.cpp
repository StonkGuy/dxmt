#include "Metal.hpp"
#include "d3d11_private.h"
#include "d3d11_pipeline.hpp"
#include "d3d11_device.hpp"
#include "d3d11_shader.hpp"
#include "log/log.hpp"
#include "dxmt_tasks.hpp"
#include <atomic>

namespace dxmt {

class MTLCompiledGraphicsPipelineImpl
    : public MTLCompiledGraphicsPipeline {
public:
  MTLCompiledGraphicsPipelineImpl(MTLD3D11Device *pDevice,
                              MTL_GRAPHICS_PIPELINE_DESC *pDesc,
                              bool low_priority = false,
                              PipelineBinaryArchiveSink *archive_sink = nullptr)
      : num_rtvs(pDesc->NumColorAttachments),
        depth_stencil_format(pDesc->DepthStencilFormat),
        topology_class(pDesc->TopologyClass), device_(pDevice),
        archive_sink_(archive_sink),
        pBlendState(pDesc->BlendState),
        RasterizationEnabled(pDesc->RasterizationEnabled),
        SampleCount(pDesc->SampleCount) {
    uint32_t unorm_output_reg_mask = 0;
    ShaderVariantPixel ps_variant{};
    for (unsigned i = 0; i < num_rtvs; i++) {
      rtv_formats[i] = pDesc->ColorAttachmentFormats[i];
      if (IsIntegerFormat(pDesc->ColorAttachmentFormats[i]))
        ps_variant.integer_rt_formats[i] = pDesc->ColorAttachmentFormats[i];
      unorm_output_reg_mask |= (uint32_t(IsUnorm8RenderTargetFormat(pDesc->ColorAttachmentFormats[i])) << i);
    }

    if (pDesc->SOLayout) {
      VertexShader =
          pDesc->VertexShader->get_shader(ShaderVariantVertexStreamOutput{
              pDesc->InputLayout, (uint64_t)pDesc->SOLayout}, low_priority);
    } else {
      VertexShader = pDesc->VertexShader->get_shader(ShaderVariantVertex{
          pDesc->InputLayout, pDesc->GSPassthrough, !pDesc->RasterizationEnabled}, low_priority);
    }

    if (pDesc->PixelShader) {
      ps_variant.sample_mask = pDesc->SampleMask;
      ps_variant.dual_source_blending = pDesc->BlendState->IsDualSourceBlending();
      ps_variant.disable_depth_output = depth_stencil_format == WMTPixelFormatInvalid;
      ps_variant.unorm_output_reg_mask = unorm_output_reg_mask;
      PixelShader = pDesc->PixelShader->get_shader(ps_variant, low_priority);
      ps_valid_render_targets = pDesc->PixelShader->reflection().PSValidRenderTargets;
    } else {
      PixelShader = nullptr;
      ps_valid_render_targets = 0;
    }
  }

  void GetPipeline(MTL_COMPILED_GRAPHICS_PIPELINE *pPipeline) final {
    ready_.wait(false, std::memory_order_acquire);
    *pPipeline = {state_};
  }

  bool TryGetPipeline(MTL_COMPILED_GRAPHICS_PIPELINE *pPipeline) final {
    if (!ready_.load(std::memory_order_acquire))
      return false;
    *pPipeline = {state_};
    return true;
  }

  ThreadpoolWork *RunThreadpoolWork() {

    TRACE("Start compiling 1 PSO");

    WMT::Reference<WMT::Error> err;
    MTL_COMPILED_SHADER vs, ps;
    if (!VertexShader->GetShader(&vs)) {
      return VertexShader;
    }
    if (PixelShader && !PixelShader->GetShader(&ps)) {
      return PixelShader;
    }

    WMTRenderPipelineInfo info;
    WMT::InitializeRenderPipelineInfo(info);

    info.vertex_function = vs.Function;

    if (PixelShader) {
      info.fragment_function = ps.Function;
    }
    info.rasterization_enabled = RasterizationEnabled;

    for (unsigned i = 0; i < num_rtvs; i++) {
      if (rtv_formats[i] == WMTPixelFormatInvalid)
        continue;
      info.colors[i].pixel_format = rtv_formats[i];
    }

    if (depth_stencil_format != WMTPixelFormatInvalid) {
      info.depth_pixel_format = depth_stencil_format;
    }
    if (DepthStencilPlanarFlags(depth_stencil_format) & 2) {
      info.stencil_pixel_format = depth_stencil_format;
    }

    if (pBlendState) {
      pBlendState->SetupMetalPipelineDescriptor((WMTRenderPipelineBlendInfo *)&info, num_rtvs, ps_valid_render_targets);
    }

    info.input_primitive_topology = topology_class;
    info.raster_sample_count = SampleCount;
    info.immutable_vertex_buffers = (1 << 16) | (1 << 29) | (1 << 30);
    info.immutable_fragment_buffers = (1 << 29) | (1 << 30);
    if (IsLowPriorityCompileThread())
      info.compile_flags |= WMT_COMPILE_FLAG_LOW_PRIORITY;

    obj_handle_t lookup_archive = 0;
    AttachBinaryArchives(info, archive_sink_, lookup_archive);

    bool cache_hit = false;
    state_ = device_->GetMTLDevice().newRenderPipelineState(info, err, &cache_hit);

    if (state_ == nullptr) {
      ERR("Failed to create PSO: ", err.description().getUTF8String());
      if (DropIntegerColorWrites(info, num_rtvs, 0, 0, true)) {
        cache_hit = false;
        state_ = device_->GetMTLDevice().newRenderPipelineState(info, err, &cache_hit);
        if (state_ != nullptr)
          WARN("Created PSO with writes to integer color attachment(s) dropped");
        else
          ERR("PSO retry without integer color writes also failed: ", err.description().getUTF8String());
      }
      if (state_ == nullptr)
        return this;
    }
    if (!cache_hit && archive_sink_)
      archive_sink_->notifyCompiled();

    TRACE("Compiled 1 PSO");

    return this;
  }

  void CollectDependencies(std::vector<ThreadpoolWork *> &out) final {
    if (VertexShader)
      out.push_back(VertexShader);
    if (PixelShader)
      out.push_back(PixelShader);
  }

  bool GetIsDone() { return ready_; }

  void SetIsDone(bool state) {
    ready_.store(state, std::memory_order_release);
    ready_.notify_all();
  }

private:
  UINT num_rtvs;
  UINT ps_valid_render_targets;
  WMTPixelFormat rtv_formats[8];
  WMTPixelFormat depth_stencil_format;
  WMTPrimitiveTopologyClass topology_class;
  MTLD3D11Device *device_;
  PipelineBinaryArchiveSink *archive_sink_;
  std::atomic_bool ready_;
  CompiledShader *VertexShader;
  CompiledShader *PixelShader;
  IMTLD3D11BlendState *pBlendState;
  WMT::Reference<WMT::RenderPipelineState> state_;
  bool RasterizationEnabled;
  UINT SampleCount;
};

std::unique_ptr<MTLCompiledGraphicsPipeline>
CreateGraphicsPipeline(MTLD3D11Device *pDevice,
                       MTL_GRAPHICS_PIPELINE_DESC *pDesc,
                       bool low_priority,
                       PipelineBinaryArchiveSink *archive_sink) {
  return std::make_unique<MTLCompiledGraphicsPipelineImpl>(pDevice, pDesc, low_priority, archive_sink);
}

class MTLCompiledComputePipelineImpl
    : public MTLCompiledComputePipeline {
public:
  MTLCompiledComputePipelineImpl(
      MTLD3D11Device *pDevice, ManagedShader shader, bool low_priority = false,
      PipelineBinaryArchiveSink *archive_sink = nullptr
  )
      : device_(pDevice), archive_sink_(archive_sink) {
    ComputeShader = shader->get_shader(ShaderVariantDefault{}, low_priority);
    uint32_t total_tgsize = shader->reflection().ThreadgroupSize[0] *
                            shader->reflection().ThreadgroupSize[1] *
                            shader->reflection().ThreadgroupSize[2];
    // FIXME: might be different on AMD GPU, if it's ever supported
    tgsize_is_multiple_of_sgwidth = (total_tgsize % 32) == 0;
  }

  void GetPipeline(MTL_COMPILED_COMPUTE_PIPELINE *pPipeline) final {
    ready_.wait(false, std::memory_order_acquire);
    *pPipeline = {state_};
  }

  ThreadpoolWork *RunThreadpoolWork() {

    TRACE("Start compiling 1 PSO");

    WMT::Reference<WMT::Error> err;
    MTL_COMPILED_SHADER cs;
    if (!ComputeShader->GetShader(&cs)) {
      return ComputeShader;
    }

    WMTComputePipelineInfo info;
    WMT::InitializeComputePipelineInfo(info);

    info.compute_function = cs.Function;
    info.tgsize_is_multiple_of_sgwidth = tgsize_is_multiple_of_sgwidth;
    info.immutable_buffers = (1 << 29) | (1 << 30);
    if (IsLowPriorityCompileThread())
      info.immutable_buffers |= WMT_IMMUTABLE_BUFFERS_LOW_PRIORITY;

    obj_handle_t lookup_archive = 0;
    AttachBinaryArchives(info, archive_sink_, lookup_archive);

    bool cache_hit = false;
    state_ = device_->GetMTLDevice().newComputePipelineState(info, err, &cache_hit);

    if (!state_) {
      ERR("Failed to create compute PSO: ", err.description().getUTF8String());
      return this;
    }
    if (!cache_hit && archive_sink_)
      archive_sink_->notifyCompiled();

    TRACE("Compiled 1 PSO");

    return this;
  }

  void CollectDependencies(std::vector<ThreadpoolWork *> &out) final {
    if (ComputeShader)
      out.push_back(ComputeShader);
  }

  bool GetIsDone() { return ready_; }

  void SetIsDone(bool state) {
    ready_.store(state, std::memory_order_release);
    ready_.notify_all();
  }

private:
  MTLD3D11Device *device_;
  PipelineBinaryArchiveSink *archive_sink_;
  std::atomic_bool ready_;
  CompiledShader *ComputeShader;
  WMT::Reference<WMT::ComputePipelineState> state_;
  bool tgsize_is_multiple_of_sgwidth;
};

std::unique_ptr<MTLCompiledComputePipeline>
CreateComputePipeline(
    MTLD3D11Device *pDevice, ManagedShader ComputeShader, bool low_priority,
    PipelineBinaryArchiveSink *archive_sink
) {
  return std::make_unique<MTLCompiledComputePipelineImpl>(pDevice, ComputeShader, low_priority, archive_sink);
}

} // namespace dxmt