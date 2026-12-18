#pragma once

#include "Metal.hpp"
#include "d3d11_device.hpp"
#include "d3d11_input_layout.hpp"
#include "d3d11_shader.hpp"
#include "d3d11_state_object.hpp"
#include "util_hash.hpp"
#include <algorithm>

struct MTL_GRAPHICS_PIPELINE_DESC {
  ManagedShader VertexShader;
  ManagedShader HullShader;
  ManagedShader DomainShader;
  ManagedShader GeometryShader;
  ManagedShader PixelShader;
  IMTLD3D11BlendState *BlendState;
  ManagedInputLayout InputLayout;
  IMTLD3D11StreamOutputLayout *SOLayout;
  UINT NumColorAttachments;
  WMTPixelFormat ColorAttachmentFormats[8];
  WMTPixelFormat DepthStencilFormat;
  WMTPrimitiveTopologyClass TopologyClass;
  bool RasterizationEnabled;
  uint8_t SampleCount;
  bool GSStripTopology;
  SM50_INDEX_BUFFER_FORMAT IndexBufferFormat;
  uint32_t SampleMask;
  uint32_t GSPassthrough;
};

struct MTL_COMPUTE_PIPELINE_DESC {
  ManagedShader ComputeShader;
};

struct MTL_COMPILED_GRAPHICS_PIPELINE {
  WMT::RenderPipelineState PipelineState;
};

struct MTL_COMPILED_COMPUTE_PIPELINE {
  WMT::ComputePipelineState PipelineState;
};

struct MTL_COMPILED_TESSELLATION_MESH_PIPELINE {
  WMT::RenderPipelineState PipelineState;
  uint32_t NumControlPointOutputElement;
  uint32_t ThreadsPerPatch;
};

namespace std {
template <> struct hash<MTL_GRAPHICS_PIPELINE_DESC> {
  size_t operator()(const MTL_GRAPHICS_PIPELINE_DESC &v) const noexcept {
    dxmt::HashState state;
    state.add((size_t)v.VertexShader);
    state.add((size_t)v.PixelShader);
    state.add((size_t)v.HullShader);
    state.add((size_t)v.DomainShader);
    state.add((size_t)v.GeometryShader);
    state.add((size_t)v.InputLayout);
    state.add((size_t)v.SOLayout);
    const unsigned num_color = std::min<unsigned>(v.NumColorAttachments, 8u);
    if (v.BlendState)
      state.add(v.BlendState->PipelineHash(num_color));
    state.add((size_t)v.DepthStencilFormat);
    state.add((size_t)v.TopologyClass);
    state.add((size_t)v.IndexBufferFormat);
    state.add((size_t)v.GSStripTopology);
    state.add((size_t)v.SampleMask);
    state.add((size_t)v.GSPassthrough);
    state.add((size_t)v.RasterizationEnabled);
    state.add((size_t)v.SampleCount);
    state.add((size_t)num_color);
    for (unsigned i = 0; i < num_color; i++) {
      state.add(v.ColorAttachmentFormats[i]);
    }
    return state;
  };
};
template <> struct equal_to<MTL_GRAPHICS_PIPELINE_DESC> {
  bool operator()(const MTL_GRAPHICS_PIPELINE_DESC &x,
                  const MTL_GRAPHICS_PIPELINE_DESC &y) const {
    const unsigned num_color_x = std::min<unsigned>(x.NumColorAttachments, 8u);
    const unsigned num_color_y = std::min<unsigned>(y.NumColorAttachments, 8u);
    if (num_color_x != num_color_y)
      return false;
    for (unsigned i = 0; i < num_color_x; i++) {
      if (x.ColorAttachmentFormats[i] != y.ColorAttachmentFormats[i])
        return false;
    }
    if (x.BlendState != y.BlendState) {
      if (!x.BlendState || !y.BlendState || !x.BlendState->PipelineEquals(y.BlendState, num_color_x))
        return false;
    }
    return (x.VertexShader == y.VertexShader) &&
           (x.PixelShader == y.PixelShader) && (x.HullShader == y.HullShader) &&
           (x.DomainShader == y.DomainShader) && 
           (x.GeometryShader == y.GeometryShader) &&
           (x.InputLayout == y.InputLayout) &&
           (x.SOLayout == y.SOLayout) &&
           (x.DepthStencilFormat == y.DepthStencilFormat) &&
           (x.TopologyClass == y.TopologyClass) &&
           (x.RasterizationEnabled == y.RasterizationEnabled) &&
           (x.GSStripTopology == y.GSStripTopology) &&
           (x.SampleCount == y.SampleCount) &&
           (x.IndexBufferFormat == y.IndexBufferFormat) &&
           (x.SampleMask == y.SampleMask) &&
           (x.GSPassthrough == y.GSPassthrough);
  }
};
} // namespace std

#include "dxmt_format.hpp"

namespace dxmt {

/* D3D11 leaves color writes undefined when the shader output and RTV
 * component types mismatch; Metal instead fails pipeline creation.
 * Drop only writes a mismatch can actually reach: float-declared
 * outputs are already redeclared to the attachment's integer type, so
 * only an output declared with the opposite integer type can still
 * mismatch, and blending on an integer attachment is invalid
 * regardless of types.  drop_all is the last-resort fallback when the
 * failure wasn't attributable: drop every integer-attachment write.
 * Returns whether anything changed (i.e. a retry is worthwhile). */
template <typename PipelineInfo>
inline bool
DropIntegerColorWrites(
    PipelineInfo &info, unsigned num_rtvs, uint32_t ps_uint_outputs, uint32_t ps_sint_outputs, bool drop_all) {
  bool changed = false;
  for (unsigned i = 0; i < num_rtvs; i++) {
    auto format = info.colors[i].pixel_format;
    if (!IsIntegerColorFormat(format))
      continue;
    if (info.colors[i].write_mask == 0 && !info.colors[i].blending_enabled)
      continue;
    bool mismatch = drop_all || (IsUintColorFormat(format) && (ps_sint_outputs & (1u << i))) ||
                    (IsSintColorFormat(format) && (ps_uint_outputs & (1u << i)));
    if (!mismatch && !info.colors[i].blending_enabled)
      continue;
    if (mismatch)
      info.colors[i].write_mask = 0;
    info.colors[i].blending_enabled = false;
    changed = true;
  }
  return changed;
}

class MTLCompiledGraphicsPipeline : public ThreadpoolWork {
public:
  /**
  NOTE: the current thread is blocked if it's not ready
   */
  virtual void GetPipeline(MTL_COMPILED_GRAPHICS_PIPELINE *pGraphicsPipeline) = 0;
  virtual bool TryGetPipeline(MTL_COMPILED_GRAPHICS_PIPELINE *pGraphicsPipeline) = 0;
  virtual void CollectDependencies(std::vector<ThreadpoolWork *> &out) {}
};

class MTLCompiledComputePipeline : public ThreadpoolWork {
public:
  virtual void GetPipeline(MTL_COMPILED_COMPUTE_PIPELINE *pComputePipeline) = 0;
  virtual void CollectDependencies(std::vector<ThreadpoolWork *> &out) {}
};

class MTLCompiledGeometryPipeline : public ThreadpoolWork {
public:
  virtual void GetPipeline(MTL_COMPILED_GRAPHICS_PIPELINE *pGeometryPipeline) = 0;
  virtual bool TryGetPipeline(MTL_COMPILED_GRAPHICS_PIPELINE *pGeometryPipeline) = 0;
  virtual void CollectDependencies(std::vector<ThreadpoolWork *> &out) {}
};

class MTLCompiledTessellationMeshPipeline : public ThreadpoolWork {
public:
  virtual void GetPipeline(MTL_COMPILED_TESSELLATION_MESH_PIPELINE *pTessellationPipeline) = 0;
  virtual bool TryGetPipeline(MTL_COMPILED_TESSELLATION_MESH_PIPELINE *pTessellationPipeline) = 0;
  virtual void CollectDependencies(std::vector<ThreadpoolWork *> &out) {}
};

class PipelineBinaryArchiveSink {
public:
  virtual ~PipelineBinaryArchiveSink() = default;
  WMT::Reference<WMT::BinaryArchive> lookup_archive;
  WMT::Reference<WMT::BinaryArchive> serialize_archive;
  virtual void notifyCompiled() noexcept = 0;
};

template <typename PipelineInfo>
inline void
AttachBinaryArchives(
    PipelineInfo &info, const PipelineBinaryArchiveSink *sink, obj_handle_t &lookup_handle_storage
) noexcept {
  if (!sink)
    return;
  if (sink->lookup_archive) {
    lookup_handle_storage = sink->lookup_archive.handle;
    info.binary_archives_for_lookup.set(&lookup_handle_storage);
    info.num_binary_archives_for_lookup = 1;
  }
  if (sink->serialize_archive) {
    info.binary_archive_for_serialization = sink->serialize_archive.handle;
  }
}

std::unique_ptr<MTLCompiledGraphicsPipeline>
CreateGraphicsPipeline(
    MTLD3D11Device *pDevice, MTL_GRAPHICS_PIPELINE_DESC *pDesc, bool low_priority = false,
    PipelineBinaryArchiveSink *archive_sink = nullptr
);

std::unique_ptr<MTLCompiledComputePipeline>
CreateComputePipeline(
    MTLD3D11Device *pDevice, ManagedShader ComputeShader, bool low_priority = false,
    PipelineBinaryArchiveSink *archive_sink = nullptr
);

std::unique_ptr<MTLCompiledGeometryPipeline>
CreateGeometryPipeline(
    MTLD3D11Device *pDevice, MTL_GRAPHICS_PIPELINE_DESC *pDesc, bool low_priority = false,
    PipelineBinaryArchiveSink *archive_sink = nullptr
);

std::unique_ptr<MTLCompiledTessellationMeshPipeline>
CreateTessellationMeshPipeline(
    MTLD3D11Device *pDevice, MTL_GRAPHICS_PIPELINE_DESC *pDesc, bool low_priority = false,
    PipelineBinaryArchiveSink *archive_sink = nullptr
);

}; // namespace dxmt