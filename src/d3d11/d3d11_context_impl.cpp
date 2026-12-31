/*
 * This file is included by d3d11_context_{imm|def}.cpp
 * and should be not used as a compilation unit
 * since it is for internal use only (and I don't want to deal with several thousands line of code)
 *
 * Copyright 2026 Feifan He for CodeWeavers
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include "Metal.hpp"
#include "config/config.hpp"
#include "d3d11_annotation.hpp"
#include "d3d11_context.hpp"
#include "d3d11_context_dirty.hpp"
#include "d3d11_device_child.hpp"
#include "d3d11_enumerable.hpp"
#include "d3d11_interfaces.hpp"
#include "d3d11_private.h"
#include "d3d11_context_state.hpp"
#include "d3d11_device.hpp"
#include "d3d11_pipeline.hpp"
#include "d3d11_query.hpp"
#include "dxmt_buffer.hpp"
#include "dxmt_context.hpp"
#include "dxmt_format.hpp"
#include "dxmt_ring_bump_allocator.hpp"
#include "dxmt_staging.hpp"
#include "d3d11_resource.hpp"
#include "dxmt_texture.hpp"
#include "util_flags.hpp"
#include "util_math.hpp"
#include "util_env.hpp"
#include "util_win32_compat.h"
#include <array>

namespace dxmt {

template<typename Object> Rc<Object> forward_rc(Rc<Object>& obj);

inline bool
to_metal_primitive_type(D3D11_PRIMITIVE_TOPOLOGY topo, WMTPrimitiveType& primitive, uint32_t& control_point_num) {
  control_point_num = 0;
  switch (topo) {
  case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
    primitive = WMTPrimitiveTypePoint;
    break;
  case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
    primitive = WMTPrimitiveTypeLine;
    break;
  case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
    primitive = WMTPrimitiveTypeLineStrip;
    break;
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST:
    primitive = WMTPrimitiveTypeTriangle;
    break;
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
    primitive = WMTPrimitiveTypeTriangleStrip;
    break;
  case D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:
  case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ:
    // geometry
    primitive = WMTPrimitiveTypePoint;
    break;
  case D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_2_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_5_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_6_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_7_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_8_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_9_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_10_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_11_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_12_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_13_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_14_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_15_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_16_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_17_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_18_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_19_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_20_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_21_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_22_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_23_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_24_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_25_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_26_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_27_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_28_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_29_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_30_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_31_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST:
    primitive = WMTPrimitiveTypePoint;
    control_point_num = topo - 32;
    break;
  default:
    return false;
  }
  return true;
}

inline WMTPrimitiveTopologyClass
to_metal_primitive_topology(D3D11_PRIMITIVE_TOPOLOGY topo) {
  switch (topo) {
  case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
    return WMTPrimitiveTopologyClassPoint;
  case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
  case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
    return WMTPrimitiveTopologyClassLine;
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST:
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
    return WMTPrimitiveTopologyClassTriangle;
  case D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:
  case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ:
    break;
  case D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_2_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_5_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_6_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_7_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_8_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_9_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_10_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_11_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_12_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_13_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_14_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_15_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_16_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_17_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_18_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_19_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_20_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_21_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_22_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_23_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_24_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_25_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_26_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_27_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_28_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_29_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_30_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_31_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST:
    break;
  case D3D_PRIMITIVE_TOPOLOGY_UNDEFINED:
    D3D11_ASSERT(0 && "Invalid topology");
  }
  return WMTPrimitiveTopologyClassUnspecified;
}

inline bool is_strip_topology(D3D11_PRIMITIVE_TOPOLOGY topo) {
  switch (topo) {
  case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
  case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ:
    return true;
  default:
    break;
  }
  return false;
}

inline std::pair<uint32_t, uint32_t>
get_gs_vertex_count(D3D11_PRIMITIVE_TOPOLOGY primitive) {
  switch (primitive) {
  case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
    return {32, 32};
  case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
    return {32, 32};
  case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
    return {32, 31};
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST:
    return {30, 30};
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
    return {32, 30};
  case D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:
    return {32, 32};
  case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:
    return {32, 29};
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:
    return {30, 30};
  case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ:
    return {32, 28};
  case D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST:
  return {32, 32};
  case D3D_PRIMITIVE_TOPOLOGY_2_CONTROL_POINT_PATCHLIST:
  return {32, 32};
  case D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST:
  return {30, 30};
  case D3D_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST:
  return {32, 32};
  case D3D_PRIMITIVE_TOPOLOGY_5_CONTROL_POINT_PATCHLIST:
  return {30, 30};
  case D3D_PRIMITIVE_TOPOLOGY_6_CONTROL_POINT_PATCHLIST:
  return {30, 30};
  case D3D_PRIMITIVE_TOPOLOGY_7_CONTROL_POINT_PATCHLIST:
  return {28, 28};
  case D3D_PRIMITIVE_TOPOLOGY_8_CONTROL_POINT_PATCHLIST:
  return {32, 32};
  case D3D_PRIMITIVE_TOPOLOGY_9_CONTROL_POINT_PATCHLIST:
  return {27, 27};
  case D3D_PRIMITIVE_TOPOLOGY_10_CONTROL_POINT_PATCHLIST:
  return {30, 30};
  case D3D_PRIMITIVE_TOPOLOGY_11_CONTROL_POINT_PATCHLIST:
  return {22, 22};
  case D3D_PRIMITIVE_TOPOLOGY_12_CONTROL_POINT_PATCHLIST:
  return {24, 24};
  case D3D_PRIMITIVE_TOPOLOGY_13_CONTROL_POINT_PATCHLIST:
  return {26, 26};
  case D3D_PRIMITIVE_TOPOLOGY_14_CONTROL_POINT_PATCHLIST:
  return {28, 28};
  case D3D_PRIMITIVE_TOPOLOGY_15_CONTROL_POINT_PATCHLIST:
  return {30, 30};
  case D3D_PRIMITIVE_TOPOLOGY_16_CONTROL_POINT_PATCHLIST:
  return {32, 32};
  case D3D_PRIMITIVE_TOPOLOGY_17_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_18_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_19_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_20_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_21_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_22_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_23_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_24_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_25_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_26_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_27_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_28_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_29_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_30_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_31_CONTROL_POINT_PATCHLIST:
  case D3D_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST:
    return {
      uint32_t(primitive) - uint32_t(D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST) + 1, 
      uint32_t(primitive) - uint32_t(D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST) + 1
    };
  default:
    break;
  }
  DXMT_UNREACHABLE
}

struct Subresource {
  DXGI_FORMAT Format;
  uint32_t MipLevel;
  uint32_t ArraySlice;
  uint32_t Width;
  uint32_t Height;
  uint32_t Depth;
};

class BlitObject {
public:
  ID3D11Resource *pResource;
  MTL_DXGI_FORMAT_DESC FormatDescription;
  D3D11_RESOURCE_DIMENSION Dimension;
  union {
    D3D11_TEXTURE1D_DESC Texture1DDesc;
    D3D11_TEXTURE2D_DESC1 Texture2DDesc;
    D3D11_TEXTURE3D_DESC1 Texture3DDesc;
    D3D11_BUFFER_DESC BufferDesc;
  };

  BlitObject(WMT::Device mtl_device, ID3D11Resource *pResource) : pResource(pResource) {
    pResource->GetType(&Dimension);
    switch (Dimension) {
    case D3D11_RESOURCE_DIMENSION_UNKNOWN:
      break;
    case D3D11_RESOURCE_DIMENSION_BUFFER:
      static_cast<ID3D11Buffer *>(pResource)->GetDesc(&BufferDesc);
      break;
    case D3D11_RESOURCE_DIMENSION_TEXTURE1D:
      static_cast<ID3D11Texture1D *>(pResource)->GetDesc(&Texture1DDesc);
      MTLQueryDXGIFormat(mtl_device, Texture1DDesc.Format, FormatDescription);
      break;
    case D3D11_RESOURCE_DIMENSION_TEXTURE2D:
      static_cast<ID3D11Texture2D1 *>(pResource)->GetDesc1(&Texture2DDesc);
      MTLQueryDXGIFormat(mtl_device, Texture2DDesc.Format, FormatDescription);
      break;
    case D3D11_RESOURCE_DIMENSION_TEXTURE3D:
      static_cast<ID3D11Texture3D1 *>(pResource)->GetDesc1(&Texture3DDesc);
      MTLQueryDXGIFormat(mtl_device, Texture3DDesc.Format, FormatDescription);
      break;
    }
  };

  BlitObject(MTLD3D11Device *pDevice, ID3D11Resource *pResource) :
      BlitObject(pDevice->GetMTLDevice(), pResource) {};
};

/* Uncompressed formats a block compressed texture can be copied from or to */
inline bool
IsBlockSizedFormat(DXGI_FORMAT Format) {
  switch (Format) {
  case DXGI_FORMAT_R32G32B32A32_TYPELESS:
  case DXGI_FORMAT_R32G32B32A32_FLOAT:
  case DXGI_FORMAT_R32G32B32A32_UINT:
  case DXGI_FORMAT_R32G32B32A32_SINT:
  case DXGI_FORMAT_R16G16B16A16_TYPELESS:
  case DXGI_FORMAT_R16G16B16A16_FLOAT:
  case DXGI_FORMAT_R16G16B16A16_UNORM:
  case DXGI_FORMAT_R16G16B16A16_UINT:
  case DXGI_FORMAT_R16G16B16A16_SNORM:
  case DXGI_FORMAT_R16G16B16A16_SINT:
  case DXGI_FORMAT_R32G32_TYPELESS:
  case DXGI_FORMAT_R32G32_FLOAT:
  case DXGI_FORMAT_R32G32_UINT:
  case DXGI_FORMAT_R32G32_SINT:
    return true;
  default:
    return false;
  }
}

/* The typeless format of a format's group; formats in one group have the
   same layout and can be copied to each other */
inline DXGI_FORMAT
GetTypelessGroup(DXGI_FORMAT Format) {
  switch (Format) {
  case DXGI_FORMAT_R32G32B32A32_FLOAT:
  case DXGI_FORMAT_R32G32B32A32_UINT:
  case DXGI_FORMAT_R32G32B32A32_SINT:
    return DXGI_FORMAT_R32G32B32A32_TYPELESS;
  case DXGI_FORMAT_R32G32B32_FLOAT:
  case DXGI_FORMAT_R32G32B32_UINT:
  case DXGI_FORMAT_R32G32B32_SINT:
    return DXGI_FORMAT_R32G32B32_TYPELESS;
  case DXGI_FORMAT_R16G16B16A16_FLOAT:
  case DXGI_FORMAT_R16G16B16A16_UNORM:
  case DXGI_FORMAT_R16G16B16A16_UINT:
  case DXGI_FORMAT_R16G16B16A16_SNORM:
  case DXGI_FORMAT_R16G16B16A16_SINT:
    return DXGI_FORMAT_R16G16B16A16_TYPELESS;
  case DXGI_FORMAT_R32G32_FLOAT:
  case DXGI_FORMAT_R32G32_UINT:
  case DXGI_FORMAT_R32G32_SINT:
    return DXGI_FORMAT_R32G32_TYPELESS;
  case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
  case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
  case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
    return DXGI_FORMAT_R32G8X24_TYPELESS;
  case DXGI_FORMAT_R10G10B10A2_UNORM:
  case DXGI_FORMAT_R10G10B10A2_UINT:
    return DXGI_FORMAT_R10G10B10A2_TYPELESS;
  case DXGI_FORMAT_R8G8B8A8_UNORM:
  case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
  case DXGI_FORMAT_R8G8B8A8_UINT:
  case DXGI_FORMAT_R8G8B8A8_SNORM:
  case DXGI_FORMAT_R8G8B8A8_SINT:
    return DXGI_FORMAT_R8G8B8A8_TYPELESS;
  case DXGI_FORMAT_R16G16_FLOAT:
  case DXGI_FORMAT_R16G16_UNORM:
  case DXGI_FORMAT_R16G16_UINT:
  case DXGI_FORMAT_R16G16_SNORM:
  case DXGI_FORMAT_R16G16_SINT:
    return DXGI_FORMAT_R16G16_TYPELESS;
  case DXGI_FORMAT_D32_FLOAT:
  case DXGI_FORMAT_R32_FLOAT:
  case DXGI_FORMAT_R32_UINT:
  case DXGI_FORMAT_R32_SINT:
    return DXGI_FORMAT_R32_TYPELESS;
  case DXGI_FORMAT_D24_UNORM_S8_UINT:
  case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
  case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
    return DXGI_FORMAT_R24G8_TYPELESS;
  case DXGI_FORMAT_R8G8_UNORM:
  case DXGI_FORMAT_R8G8_UINT:
  case DXGI_FORMAT_R8G8_SNORM:
  case DXGI_FORMAT_R8G8_SINT:
    return DXGI_FORMAT_R8G8_TYPELESS;
  case DXGI_FORMAT_R16_FLOAT:
  case DXGI_FORMAT_D16_UNORM:
  case DXGI_FORMAT_R16_UNORM:
  case DXGI_FORMAT_R16_UINT:
  case DXGI_FORMAT_R16_SNORM:
  case DXGI_FORMAT_R16_SINT:
    return DXGI_FORMAT_R16_TYPELESS;
  case DXGI_FORMAT_R8_UNORM:
  case DXGI_FORMAT_R8_UINT:
  case DXGI_FORMAT_R8_SNORM:
  case DXGI_FORMAT_R8_SINT:
    return DXGI_FORMAT_R8_TYPELESS;
  case DXGI_FORMAT_BC1_UNORM:
  case DXGI_FORMAT_BC1_UNORM_SRGB:
    return DXGI_FORMAT_BC1_TYPELESS;
  case DXGI_FORMAT_BC2_UNORM:
  case DXGI_FORMAT_BC2_UNORM_SRGB:
    return DXGI_FORMAT_BC2_TYPELESS;
  case DXGI_FORMAT_BC3_UNORM:
  case DXGI_FORMAT_BC3_UNORM_SRGB:
    return DXGI_FORMAT_BC3_TYPELESS;
  case DXGI_FORMAT_BC4_UNORM:
  case DXGI_FORMAT_BC4_SNORM:
    return DXGI_FORMAT_BC4_TYPELESS;
  case DXGI_FORMAT_BC5_UNORM:
  case DXGI_FORMAT_BC5_SNORM:
    return DXGI_FORMAT_BC5_TYPELESS;
  case DXGI_FORMAT_B8G8R8A8_UNORM:
  case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    return DXGI_FORMAT_B8G8R8A8_TYPELESS;
  case DXGI_FORMAT_B8G8R8X8_UNORM:
  case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    return DXGI_FORMAT_B8G8R8X8_TYPELESS;
  case DXGI_FORMAT_BC6H_UF16:
  case DXGI_FORMAT_BC6H_SF16:
    return DXGI_FORMAT_BC6H_TYPELESS;
  case DXGI_FORMAT_BC7_UNORM:
  case DXGI_FORMAT_BC7_UNORM_SRGB:
    return DXGI_FORMAT_BC7_TYPELESS;
  default:
    return Format;
  }
}

/* Formats a texture can be copied between when both are compressed or
   both are not: one group, or R9G9B9E5_SHAREDEXP and the 32 bit group */
inline bool
IsCopyCompatible(DXGI_FORMAT Src, DXGI_FORMAT Dst) {
  auto src_group = GetTypelessGroup(Src), dst_group = GetTypelessGroup(Dst);
  if (src_group == dst_group)
    return true;
  return (src_group == DXGI_FORMAT_R9G9B9E5_SHAREDEXP && dst_group == DXGI_FORMAT_R32_TYPELESS) ||
         (src_group == DXGI_FORMAT_R32_TYPELESS && dst_group == DXGI_FORMAT_R9G9B9E5_SHAREDEXP);
}

class TextureCopyCommand {
public:
  ID3D11Resource *pSrc;
  ID3D11Resource *pDst;
  uint32_t SrcSubresource;
  uint32_t DstSubresource;

  Subresource Src;
  Subresource Dst;
  WMTOrigin SrcOrigin;
  WMTSize SrcSize;
  WMTOrigin DstOrigin;

  MTL_DXGI_FORMAT_DESC SrcFormat;
  MTL_DXGI_FORMAT_DESC DstFormat;

  bool DimensionIncompatible;
  bool Invalid = true;

  TextureCopyCommand(
      BlitObject &Dst_, UINT DstSubresource, UINT DstX, UINT DstY, UINT DstZ, BlitObject &Src_, UINT SrcSubresource,
      const D3D11_BOX *pSrcBox
  ) :
      pSrc(Src_.pResource),
      pDst(Dst_.pResource),
      SrcSubresource(SrcSubresource),
      DstSubresource(DstSubresource),
      SrcFormat(Src_.FormatDescription),
      DstFormat(Dst_.FormatDescription),
      DimensionIncompatible(Dst_.Dimension != Src_.Dimension) {

    if (SrcFormat.PixelFormat == WMTPixelFormatInvalid)
      return;
    if (DstFormat.PixelFormat == WMTPixelFormatInvalid)
      return;

    switch (Dst_.Dimension) {
    default: {
      return;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE1D: {
      D3D11_TEXTURE1D_DESC &dst_desc = Dst_.Texture1DDesc;
      if (DstSubresource >= dst_desc.MipLevels * dst_desc.ArraySize) return;

      Dst.Format = dst_desc.Format;
      Dst.MipLevel = DstSubresource % dst_desc.MipLevels;
      Dst.ArraySlice = DstSubresource / dst_desc.MipLevels;
      Dst.Width = std::max(1u, dst_desc.Width >> Dst.MipLevel);
      Dst.Height = 1;
      Dst.Depth = 1;
      break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE2D: {
      D3D11_TEXTURE2D_DESC1 &dst_desc = Dst_.Texture2DDesc;
      if (DstSubresource >= dst_desc.MipLevels * dst_desc.ArraySize) return;

      Dst.Format = dst_desc.Format;
      Dst.MipLevel = DstSubresource % dst_desc.MipLevels;
      Dst.ArraySlice = DstSubresource / dst_desc.MipLevels;
      Dst.Width = std::max(1u, dst_desc.Width >> Dst.MipLevel);
      Dst.Height = std::max(1u, dst_desc.Height >> Dst.MipLevel);
      Dst.Depth = 1;
      break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE3D: {
      D3D11_TEXTURE3D_DESC1 &dst_desc = Dst_.Texture3DDesc;
      if (DstSubresource >= dst_desc.MipLevels) return;

      Dst.Format = dst_desc.Format;
      Dst.MipLevel = DstSubresource;
      Dst.ArraySlice = 0;
      Dst.Width = std::max(1u, dst_desc.Width >> Dst.MipLevel);
      Dst.Height = std::max(1u, dst_desc.Height >> Dst.MipLevel);
      Dst.Depth = std::max(1u, dst_desc.Depth >> Dst.MipLevel);
      break;
    }
    }

    switch (Src_.Dimension) {
    default: {
      return;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE1D: {
      D3D11_TEXTURE1D_DESC &src_desc = Src_.Texture1DDesc;
      if (SrcSubresource >= src_desc.MipLevels * src_desc.ArraySize) return;

      Src.Format = src_desc.Format;
      Src.MipLevel = SrcSubresource % src_desc.MipLevels;
      Src.ArraySlice = SrcSubresource / src_desc.MipLevels;
      Src.Width = std::max(1u, src_desc.Width >> Src.MipLevel);
      Src.Height = 1;
      Src.Depth = 1;

      break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE2D: {
      D3D11_TEXTURE2D_DESC1 &src_desc = Src_.Texture2DDesc;
      if (SrcSubresource >= src_desc.MipLevels * src_desc.ArraySize) return;

      Src.Format = src_desc.Format;
      Src.MipLevel = SrcSubresource % src_desc.MipLevels;
      Src.ArraySlice = SrcSubresource / src_desc.MipLevels;
      Src.Width = std::max(1u, src_desc.Width >> Src.MipLevel);
      Src.Height = std::max(1u, src_desc.Height >> Src.MipLevel);
      Src.Depth = 1;

      break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE3D: {
      D3D11_TEXTURE3D_DESC1 &src_desc = Src_.Texture3DDesc;
      if (SrcSubresource >= src_desc.MipLevels) return;

      Src.Format = src_desc.Format;
      Src.MipLevel = SrcSubresource;
      Src.ArraySlice = 0;
      Src.Width = std::max(1u, src_desc.Width >> Src.MipLevel);
      Src.Height = std::max(1u, src_desc.Height >> Src.MipLevel);
      Src.Depth = std::max(1u, src_desc.Depth >> Src.MipLevel);
      break;
    }
    }

    // Windows ignores copies between format groups, except between the 64
    // and 128 bit formats and compressed formats of the same block size
    // (and R9G9B9E5 and R32, see IsCopyCompatible)
    if ((SrcFormat.Flag & MTL_DXGI_FORMAT_BC) != (DstFormat.Flag & MTL_DXGI_FORMAT_BC)) {
      if (!IsBlockSizedFormat((SrcFormat.Flag & MTL_DXGI_FORMAT_BC) ? Dst.Format : Src.Format) ||
          SrcFormat.BytesPerTexel != DstFormat.BytesPerTexel)
        return;
    } else if (!IsCopyCompatible(Src.Format, Dst.Format)) {
      return;
    }

    D3D11_BOX SrcBox;

    if (pSrcBox) {
      if (pSrcBox->left >= pSrcBox->right)
        return;
      if (pSrcBox->top >= pSrcBox->bottom)
        return;
      if (pSrcBox->front >= pSrcBox->back)
        return;
      SrcBox = *pSrcBox;
    } else {
      SrcBox = {0, 0, 0, Src.Width, Src.Height, Src.Depth};
    }

    // Discard, if source box does't overlap with source size at all
    if (SrcBox.left >= Src.Width)
      return;
    if (SrcBox.top >= Src.Height)
      return;
    if (SrcBox.front >= Src.Depth)
      return;

    // Discard, if dest origin is not even within dest
    if (DstX >= Dst.Width)
      return;
    if (DstY >= Dst.Height)
      return;
    if (DstZ >= Dst.Depth)
      return;

    // Clip source box, if it's larger than source size
    // It is useful for copying between BC textures
    // since Metal takes virtual size
    // while D3D11 requires block size aligned (typically 4x)
    SrcBox.right = std::min(SrcBox.right, Src.Width);
    SrcBox.bottom = std::min(SrcBox.bottom, Src.Height);
    SrcBox.back = std::min(SrcBox.back, Src.Depth);

    if ((DstFormat.Flag & MTL_DXGI_FORMAT_BC) == (SrcFormat.Flag & MTL_DXGI_FORMAT_BC)) {
      // Discard, if the copy overflow
      if ((DstX + SrcBox.right - SrcBox.left) > Dst.Width)
        return;
      if ((DstY + SrcBox.bottom - SrcBox.top) > Dst.Height)
        return;
      if ((DstZ + SrcBox.back - SrcBox.front) > Dst.Depth)
        return;
    }

    DstOrigin = {DstX, DstY, DstZ};
    SrcOrigin = {SrcBox.left, SrcBox.top, SrcBox.front};
    SrcSize = {SrcBox.right - SrcBox.left, SrcBox.bottom - SrcBox.top, SrcBox.back - SrcBox.front};

    Invalid = false;
  }
};

class TextureUpdateCommand {
public:
  ID3D11Resource *pDst;
  UINT DstSubresource;
  Subresource Dst;
  WMTOrigin DstOrigin;
  WMTSize DstSize;
  uint32_t EffectiveBytesPerRow;
  uint32_t EffectiveRows;

  MTL_DXGI_FORMAT_DESC DstFormat;

  bool Invalid = true;

  TextureUpdateCommand(BlitObject &Dst_, UINT DstSubresource, const D3D11_BOX *pDstBox) :
      pDst(Dst_.pResource),
      DstSubresource(DstSubresource),
      DstFormat(Dst_.FormatDescription) {

    if (DstFormat.PixelFormat == WMTPixelFormatInvalid || DstFormat.BytesPerTexel == 0)
      return;
    // D24_UNORM_S8_UINT and D32_FLOAT_S8X24_UINT have a texel size only for
    // their staging layout; a plain blit cannot write the Metal depth stencil
    // texture, and depth stencil resources cannot be updated on Windows
    if ((DstFormat.Flag & MTL_DXGI_FORMAT_EMULATED_LINEAR_DEPTH_STENCIL) && !(DstFormat.Flag & MTL_DXGI_FORMAT_TYPELESS))
      return;

    switch (Dst_.Dimension) {
    default: {
      return;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE1D: {
      D3D11_TEXTURE1D_DESC &dst_desc = Dst_.Texture1DDesc;

      if (DstSubresource >= dst_desc.MipLevels * dst_desc.ArraySize)
        return;

      Dst.Format = dst_desc.Format;
      Dst.MipLevel = DstSubresource % dst_desc.MipLevels;
      Dst.ArraySlice = DstSubresource / dst_desc.MipLevels;
      Dst.Width = std::max(1u, dst_desc.Width >> Dst.MipLevel);
      Dst.Height = 1;
      Dst.Depth = 1;
      break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE2D: {
      D3D11_TEXTURE2D_DESC1 dst_desc = Dst_.Texture2DDesc;

      if (DstSubresource >= dst_desc.MipLevels * dst_desc.ArraySize)
        return;

      Dst.Format = dst_desc.Format;
      Dst.MipLevel = DstSubresource % dst_desc.MipLevels;
      Dst.ArraySlice = DstSubresource / dst_desc.MipLevels;
      Dst.Width = std::max(1u, dst_desc.Width >> Dst.MipLevel);
      Dst.Height = std::max(1u, dst_desc.Height >> Dst.MipLevel);
      Dst.Depth = 1;
      break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE3D: {
      D3D11_TEXTURE3D_DESC1 dst_desc = Dst_.Texture3DDesc;

      if (DstSubresource >= dst_desc.MipLevels)
        return;

      Dst.Format = dst_desc.Format;
      Dst.MipLevel = DstSubresource;
      Dst.ArraySlice = 0;
      Dst.Width = std::max(1u, dst_desc.Width >> Dst.MipLevel);
      Dst.Height = std::max(1u, dst_desc.Height >> Dst.MipLevel);
      Dst.Depth = std::max(1u, dst_desc.Depth >> Dst.MipLevel);
      break;
    }
    }

    D3D11_BOX DstBox;

    if (pDstBox) {
      if (pDstBox->left >= pDstBox->right)
        return;
      if (pDstBox->top >= pDstBox->bottom)
        return;
      if (pDstBox->front >= pDstBox->back)
        return;
      DstBox = *pDstBox;
    } else {
      DstBox = {0, 0, 0, Dst.Width, Dst.Height, Dst.Depth};
    }

    // Discard, if box does't overlap with the texture at all
    if (DstBox.left >= Dst.Width)
      return;
    if (DstBox.top >= Dst.Height)
      return;
    if (DstBox.front >= Dst.Depth)
      return;

    // It is useful for copying between BC textures
    // since Metal takes virtual size
    // while D3D11 requires block size aligned (typically 4x)
    DstBox.right = std::min(DstBox.right, Dst.Width);
    DstBox.bottom = std::min(DstBox.bottom, Dst.Height);
    DstBox.back = std::min(DstBox.back, Dst.Depth);

    DstOrigin = {DstBox.left, DstBox.top, DstBox.front};
    DstSize = {DstBox.right - DstBox.left, DstBox.bottom - DstBox.top, DstBox.back - DstBox.front};

    if (DstFormat.Flag & MTL_DXGI_FORMAT_BC) {
      EffectiveBytesPerRow = (align(DstSize.width, 4u) >> 2) * DstFormat.BytesPerTexel;
      EffectiveRows = align(DstSize.height, 4u) >> 2;
    } else {
      EffectiveBytesPerRow = DstSize.width * DstFormat.BytesPerTexel;
      EffectiveRows = DstSize.height;
    }

    Invalid = false;
  }
};

struct DXMT_DRAW_ARGUMENTS {
  uint32_t VertexCount;
  uint32_t InstanceCount;
  uint32_t StartVertex;
  uint32_t StartInstance;
};

struct DXMT_DRAW_INDEXED_ARGUMENTS {
  uint32_t IndexCount;
  uint32_t InstanceCount;
  uint32_t StartIndex;
  int32_t BaseVertex;
  uint32_t StartInstance;
};

struct DXMT_DISPATCH_ARGUMENTS {
  uint32_t X;
  uint32_t Y;
  uint32_t Z;
};

template <typename ContextInternalState>
class MTLD3D11ContextExt;

enum class DrawCallStatus { Invalid, Ordinary, Tessellation, Geometry };

template <typename ContextInternalState> class MTLD3D11DeviceContextImplBase : public MTLD3D11DeviceContextBase {
  template<typename ContextInternalState_>
  friend class MTLD3D11ContextExt;

  using mutex_t = ContextInternalState::device_mutex_t;
public:
  HRESULT
  STDMETHODCALLTYPE
  QueryInterface(REFIID riid, void **ppvObject) override {
    if (ppvObject == nullptr)
      return E_POINTER;

    *ppvObject = nullptr;

    if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D11DeviceChild) || riid == __uuidof(ID3D11DeviceContext) ||
        riid == __uuidof(ID3D11DeviceContext1) || riid == __uuidof(ID3D11DeviceContext2) ||
        riid == __uuidof(ID3D11DeviceContext3) || riid == __uuidof(ID3D11DeviceContext4) ||
        riid == __uuidof(IMTLD3D11DeviceContext)) {
      *ppvObject = ref(this);
      return S_OK;
    }

    if (riid == __uuidof(IMTLD3D11ContextExt) || riid == __uuidof(IMTLD3D11ContextExt1)) {
      *ppvObject = ref(&ext_);
      return S_OK;
    }

    if (riid == __uuidof(ID3DUserDefinedAnnotation)) {
      *ppvObject = ref(&annotation_);
      return S_OK;
    }

    if (logQueryInterfaceError(__uuidof(ID3D11DeviceContext4), riid)) {
      WARN("D3D11DeviceContext: Unknown interface query ", str::format(riid));
    }
    return E_NOINTERFACE;
  }

  void
  STDMETHODCALLTYPE
  SetResourceMinLOD(ID3D11Resource *pResource, FLOAT MinLOD) override {
    if (auto expected = com_cast<IMTLMinLODClampable>(pResource)) {
      expected->SetMinLOD(MinLOD);
    }
  }

  FLOAT
  STDMETHODCALLTYPE
  GetResourceMinLOD(ID3D11Resource *pResource) override {
    if (auto expected = com_cast<IMTLMinLODClampable>(pResource)) {
      return expected->GetMinLOD();
    }
    return 0.0f;
  }

#pragma region Resource Manipulation

  void
  STDMETHODCALLTYPE
  ClearRenderTargetView(ID3D11RenderTargetView *pRenderTargetView, const FLOAT ColorRGBA[4]) override {
    std::lock_guard<mutex_t> lock(mutex);

    ClearRenderTargetView(static_cast<D3D11RenderTargetView *>(pRenderTargetView), ColorRGBA);
  }

  void
  STDMETHODCALLTYPE
  ClearUnorderedAccessViewUint(ID3D11UnorderedAccessView *pUnorderedAccessView, const UINT Values[4]) override {
    std::lock_guard<mutex_t> lock(mutex);

    ClearUnorderedAccessViewUint(static_cast<D3D11UnorderedAccessView *>(pUnorderedAccessView), Values);
  }

  void
  STDMETHODCALLTYPE
  ClearUnorderedAccessViewUint(D3D11UnorderedAccessView *pUAV, const UINT Values[4]) {
    InvalidateCurrentPass(true);
    if (!SwitchToComputeEncoder())
      return;
    D3D11_UNORDERED_ACCESS_VIEW_DESC desc;
    pUAV->GetDesc(&desc);
    if (desc.ViewDimension == D3D11_UAV_DIMENSION_BUFFER)
      EmitOP([=, buffer = pUAV->buffer(), viewId = pUAV->viewId(), slice = pUAV->bufferSlice(),
            value = std::array<uint32_t, 4>({Values[0], Values[1], Values[2], Values[3]}),
            is_raw = desc.Buffer.Flags & D3D11_BUFFER_UAV_FLAG_RAW,
            format = desc.Format](ArgumentEncodingContext &enc) {
        if (is_raw) {
          auto [buffer_alloc, offset] = enc.access(buffer, slice.byteOffset, slice.byteLength, ResourceAccess::Write);
          enc.emulated_cmd.ClearBufferUint(buffer_alloc->buffer(), slice.byteOffset + offset, slice.byteLength >> 2, value);
        } else {
          if (format == DXGI_FORMAT_UNKNOWN) {
            auto [buffer_alloc, offset] = enc.access(buffer, slice.byteOffset, slice.byteLength, ResourceAccess::Write);
            enc.emulated_cmd.ClearBufferUint(buffer_alloc->buffer(), slice.byteOffset + offset, slice.byteLength >> 2, value);
          } else {
            auto [view, element_offset] = enc.access(buffer, viewId, ResourceAccess::Write);
            enc.emulated_cmd.ClearTextureBufferUint(view.texture, slice.firstElement + element_offset, slice.elementCount, value);
          }
        }
      });
    else
      EmitOP([=, texture = pUAV->texture(), viewId = pUAV->viewId(),
            value = std::array<uint32_t, 4>({Values[0], Values[1], Values[2], Values[3]}),
            dimension = desc.ViewDimension](ArgumentEncodingContext &enc) mutable {
        auto view_format = texture->pixelFormat(viewId);
        auto uint_format = MTLGetUnsignedIntegerFormat((WMTPixelFormat)view_format);
        /* RG11B10Float is a special case */
        if (view_format == WMTPixelFormatRG11B10Float) {
          uint_format = WMTPixelFormatR32Uint;
          value[0] = ((value[0] & 0x7FF) << 0) | ((value[1] & 0x7FF) << 11) | ((value[2] & 0x3FF) << 22);
        }

        if (uint_format == WMTPixelFormatInvalid) {
          WARN("ClearUnorderedAccessViewUint: unhandled format ", view_format);
          return;
        }
        auto viewChecked = texture->checkViewUseFormat(viewId, uint_format);
        WMT::Texture texture_handle = enc.access(texture, viewChecked, ResourceAccess::Write).texture;
        switch (dimension) {
        default:
          break;
        case D3D11_UAV_DIMENSION_TEXTURE1D:
        case D3D11_UAV_DIMENSION_TEXTURE2D:
          enc.emulated_cmd.ClearTexture2DUint(texture_handle, value);
          break;
        case D3D11_UAV_DIMENSION_TEXTURE1DARRAY:
        case D3D11_UAV_DIMENSION_TEXTURE2DARRAY:
          enc.emulated_cmd.ClearTexture2DArrayUint(texture_handle, value);
          break;
        case D3D11_UAV_DIMENSION_TEXTURE3D:
          enc.emulated_cmd.ClearTexture3DUint(texture_handle, value);
          break;
        }
      });
    InvalidateCurrentPass();
  }

  void
  STDMETHODCALLTYPE
  ClearUnorderedAccessViewFloat(ID3D11UnorderedAccessView *pUnorderedAccessView, const FLOAT Values[4]) override {
    std::lock_guard<mutex_t> lock(mutex);

    ClearUnorderedAccessViewFloat(static_cast<D3D11UnorderedAccessView *>(pUnorderedAccessView), Values);
  }

  void
  STDMETHODCALLTYPE
  ClearUnorderedAccessViewFloat(D3D11UnorderedAccessView *pUAV, const FLOAT Values[4])  {
    InvalidateCurrentPass(true);
    if (!SwitchToComputeEncoder())
      return;
    D3D11_UNORDERED_ACCESS_VIEW_DESC desc;
    pUAV->GetDesc(&desc);
    if (desc.ViewDimension == D3D11_UAV_DIMENSION_BUFFER)
      EmitOP([=, buffer = pUAV->buffer(), viewId = pUAV->viewId(), slice = pUAV->bufferSlice(),
            value = std::array<float, 4>({Values[0], Values[1], Values[2], Values[3]}),
            is_raw = desc.Buffer.Flags & D3D11_BUFFER_UAV_FLAG_RAW,
            format = desc.Format](ArgumentEncodingContext &enc) {
        if (is_raw) {
          auto [buffer_alloc, offset] = enc.access(buffer, slice.byteOffset, slice.byteLength, ResourceAccess::Write);
          enc.emulated_cmd.ClearBufferFloat(buffer_alloc->buffer(), slice.byteOffset + offset, slice.byteLength >> 2, value);
        } else {
          if (format == DXGI_FORMAT_UNKNOWN) {
            auto [buffer_alloc, offset] = enc.access(buffer, slice.byteOffset, slice.byteLength, ResourceAccess::Write);
            enc.emulated_cmd.ClearBufferFloat(buffer_alloc->buffer(), slice.byteOffset + offset, slice.byteLength >> 2, value);
          } else {
            auto [view, element_offset] = enc.access(buffer, viewId, ResourceAccess::Write);
            enc.emulated_cmd.ClearTextureBufferFloat(view.texture, slice.firstElement + element_offset, slice.elementCount, value);
          }
        }
      });
    else
      EmitOP([=, texture = pUAV->texture(), viewId = pUAV->viewId(), dimension = desc.ViewDimension,
            value = std::array<float, 4>({Values[0], Values[1], Values[2], Values[3]})](ArgumentEncodingContext &enc) {
        WMT::Texture texture_handle = enc.access(texture, viewId, ResourceAccess::Write).texture;
        switch (dimension) {
        default:
          break;
        case D3D11_UAV_DIMENSION_TEXTURE1D:
        case D3D11_UAV_DIMENSION_TEXTURE2D:
          enc.emulated_cmd.ClearTexture2DFloat(texture_handle, value);
          break;
        case D3D11_UAV_DIMENSION_TEXTURE1DARRAY:
        case D3D11_UAV_DIMENSION_TEXTURE2DARRAY:
          enc.emulated_cmd.ClearTexture2DArrayFloat(texture_handle, value);
          break;
        case D3D11_UAV_DIMENSION_TEXTURE3D:
          enc.emulated_cmd.ClearTexture3DFloat(texture_handle, value);
          break;
        }
      });
    InvalidateCurrentPass();
  }

  void
  STDMETHODCALLTYPE
  ClearDepthStencilView(ID3D11DepthStencilView *pDepthStencilView, UINT ClearFlags, FLOAT Depth, UINT8 Stencil)
      override {
    std::lock_guard<mutex_t> lock(mutex);

    ClearDepthStencilView(static_cast<D3D11DepthStencilView*>(pDepthStencilView), ClearFlags, Depth, Stencil);
  }

  void
  STDMETHODCALLTYPE
  ClearView(ID3D11View *pView, const FLOAT Color[4], const D3D11_RECT *pRect, UINT NumRects) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (NumRects && !pRect)
      return;
    if (!pView)
      return;

    auto color = std::array<float, 4>({Color[0], Color[1], Color[2], Color[3]});

    while (auto expected = com_cast<ID3D11RenderTargetView>(pView)) {
      auto rtv = static_cast<D3D11RenderTargetView *>(expected.ptr());
      // d3d11 spec: ClearView doesn’t support 3D textures.
      if (rtv->texture()->textureType(rtv->viewId()) == WMTTextureType3D)
        return;
      // check if rtv is fully cleared (which can be potentially optimized as a LoadActionClear)
      while (NumRects <= 1) {
        if (pRect) {
          if (pRect[0].top != 0 || pRect[0].left != 0)
            break;
          if (pRect[0].bottom < 0 || pRect[0].right < 0)
            break;
          if (uint32_t(pRect[0].right) != rtv->description().Width)
            break;
          if (uint32_t(pRect[0].bottom) != rtv->description().Height)
            break;
        }
        return ClearRenderTargetView(rtv, Color);
      }
      PromotePixelFormatView(rtv->texturePtr());
      InvalidateCurrentPass(true);
      EmitST([texture = rtv->texture(), view = rtv->viewId(), plane = rtv->description().DepthPlane](ArgumentEncodingContext &enc) {
        enc.clear_rt_cmd.begin(texture, view, plane);
      });
      for (unsigned i = 0; i < NumRects; i++) {
        auto rect = pRect[i];
        uint32_t rect_offset_x = std::max(rect.left, (LONG)0);
        uint32_t rect_offset_y = std::max(rect.top, (LONG)0);
        int32_t rect_width = rect.right - rect_offset_x;
        int32_t rect_height = rect.bottom - rect_offset_y;
        if (rect_height <= 0 || rect_width <= 0)
          continue;
        EmitOP([=, array_length = rtv->description().RenderTargetArrayLength](ArgumentEncodingContext &enc) {
          enc.clear_rt_cmd.clear(rect_offset_x, rect_offset_y, rect_width, rect_height, array_length, color);
        });
      }
      EmitST([](ArgumentEncodingContext &enc) { 
        enc.clear_rt_cmd.end();
      });
      return;
    }

    while (auto expected = com_cast<ID3D11DepthStencilView>(pView)) {
      auto dsv = static_cast<D3D11DepthStencilView *>(expected.ptr());
      // d3d11 spec: ClearView doesn’t support 3D textures.
      if (dsv->texture()->textureType(dsv->viewId()) == WMTTextureType3D)
        return;
      // check if rtv is fully cleared (which can be potentially optimized as a LoadActionClear)
      while (NumRects <= 1) {
        if (pRect) {
          if (pRect[0].top != 0 || pRect[0].left != 0)
            break;
          if (pRect[0].bottom < 0 || pRect[0].right < 0)
            break;
          if (uint32_t(pRect[0].right) != dsv->description().Width)
            break;
          if (uint32_t(pRect[0].bottom) != dsv->description().Height)
            break;
        }
        return ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, color[0], 0);
      }
      InvalidateCurrentPass(true);
      EmitST([texture = dsv->texture(), view = dsv->viewId()](ArgumentEncodingContext &enc) {
        enc.clear_rt_cmd.begin(texture, view, 0, D3D11_CLEAR_DEPTH);
      });
      for (unsigned i = 0; i < NumRects; i++) {
        auto rect = pRect[i];
        uint32_t rect_offset_x = std::max(rect.left, (LONG)0);
        uint32_t rect_offset_y = std::max(rect.top, (LONG)0);
        int32_t rect_width = rect.right - rect_offset_x;
        int32_t rect_height = rect.bottom - rect_offset_y;
        if (rect_height <= 0 || rect_width <= 0)
          continue;
        EmitOP([=, depth = color[0]](ArgumentEncodingContext &enc) {
          enc.clear_rt_cmd.clear(rect_offset_x, rect_offset_y, rect_width, rect_height, depth, 0);
        });
      }
      EmitST([](ArgumentEncodingContext &enc) { 
        enc.clear_rt_cmd.end();
      });
      return;
    }

    if (auto expected = com_cast<ID3D11UnorderedAccessView>(pView)) {
      InvalidateCurrentPass(true);
      auto uav = static_cast<D3D11UnorderedAccessView *>(expected.ptr());
      D3D11_UNORDERED_ACCESS_VIEW_DESC1 desc;
      uav->GetDesc1(&desc);
      if (desc.ViewDimension != D3D11_UAV_DIMENSION_BUFFER) {
        EmitST([=, texture = uav->texture(),
                view = uav->viewId()](ArgumentEncodingContext &enc) {
          enc.clear_uav_cmd.begin(color, texture.ptr(), view);
        });
      } else if (desc.Buffer.Flags & D3D11_BUFFER_UAV_FLAG_RAW) {
        EmitST([=, buffer = uav->buffer(),
                view = uav->viewId()](ArgumentEncodingContext &enc) {
          enc.clear_uav_cmd.begin(color, buffer.ptr(), view);
        });
      } else {
        EmitST([=, buffer = uav->buffer()](ArgumentEncodingContext &enc) {
          enc.clear_uav_cmd.begin(color, buffer.ptr());
        });
      }
      for (unsigned i = 0; i < NumRects; i++) {
        auto rect = pRect[i];
        uint32_t rect_offset_x = std::max(rect.left, (LONG)0);
        uint32_t rect_offset_y = std::max(rect.top, (LONG)0);
        int32_t rect_width = rect.right - rect_offset_x;
        int32_t rect_height = rect.bottom - rect_offset_y;
        if (rect_height <= 0 || rect_width <= 0)
          continue;
        EmitOP([=](ArgumentEncodingContext &enc) {
          enc.clear_uav_cmd.clear(rect_offset_x, rect_offset_y, rect_width, rect_height);
        });
      }
      EmitST([](ArgumentEncodingContext &enc) { enc.clear_uav_cmd.end(); });
      return;
    }
  }

  void
  STDMETHODCALLTYPE
  GenerateMips(ID3D11ShaderResourceView *pShaderResourceView) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (auto srv = static_cast<D3D11ShaderResourceView *>(pShaderResourceView)) {
      D3D11_SHADER_RESOURCE_VIEW_DESC desc;
      pShaderResourceView->GetDesc(&desc);
      if (desc.ViewDimension == D3D11_SRV_DIMENSION_BUFFER || desc.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX) {
        return;
      }
      SwitchToBlitEncoder(CommandBufferState::BlitEncoderActive);
      EmitOP([tex = srv->texture(), viewId = srv->viewId()](ArgumentEncodingContext &enc) {
        // workaround: mipmap generation of a8unorm is borked, so use a r8unorm view
        auto fixedViewId = viewId;
        if (tex->pixelFormat(viewId) == WMTPixelFormatA8Unorm) {
          fixedViewId = tex->checkViewUseFormat(viewId, WMTPixelFormatR8Unorm);
        }
        WMT::Texture texture = enc.access(tex, fixedViewId, ResourceAccess::ReadWrite).texture;
        if (texture.mipmapLevelCount() > 1) {
          auto &cmd = enc.encodeBlitCommand<wmtcmd_blit_generate_mipmaps>();
          cmd.type = WMTBlitCommandGenerateMipmaps;
          cmd.texture = texture;
        }
      });
    }
  }

  void
  STDMETHODCALLTYPE
  ResolveSubresource(
      ID3D11Resource *pDstResource, UINT DstSubresource, ID3D11Resource *pSrcResource, UINT SrcSubresource,
      DXGI_FORMAT Format
  ) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (!pDstResource || !pSrcResource)
      return;
    if (pDstResource == pSrcResource && DstSubresource == SrcSubresource)
      return;

    BlitObject Dst(mtl_device_, pDstResource);
    if (Dst.Dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
      return;
    if (Dst.Texture2DDesc.SampleDesc.Count != 1)
      return;
    if (DstSubresource >= Dst.Texture2DDesc.MipLevels * Dst.Texture2DDesc.ArraySize)
      return;

    BlitObject Src(mtl_device_, pSrcResource);
    if (Src.Dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
      return;
    if (SrcSubresource >= Src.Texture2DDesc.MipLevels * Src.Texture2DDesc.ArraySize)
      return;

    if (Src.Texture2DDesc.SampleDesc.Count == 1)
      return CopyTexture(TextureCopyCommand(Dst, DstSubresource, 0, 0, 0, Src, SrcSubresource, nullptr));


    MTL_DXGI_FORMAT_DESC format_desc;
    if (FAILED(MTLQueryDXGIFormat(mtl_device_, Format, format_desc))) {
      ERR("ResolveSubresource: invalid format ", Format);
      return;
    }
    if (auto src_texture = static_cast<D3D11ResourceCommon *>(pSrcResource)->texture()) {
      src_texture->requirePixelFormatView(format_desc.PixelFormat);
      PromotePixelFormatView(src_texture.ptr());
    }
    InvalidateCurrentPass();
    EmitOP([src = static_cast<D3D11ResourceCommon *>(pSrcResource)->texture(),
            dst = static_cast<D3D11ResourceCommon *>(pDstResource)->texture(),
            dst_level = DstSubresource % Dst.Texture2DDesc.MipLevels,
            dst_slice = DstSubresource / Dst.Texture2DDesc.MipLevels, SrcSubresource,
            format = format_desc.PixelFormat](ArgumentEncodingContext &enc) mutable {
      TextureViewDescriptor src_desc;
      src_desc.format = format;
      src_desc.type = src->textureType();
      src_desc.arraySize = 1;
      src_desc.firstArraySlice = SrcSubresource; // src must be a MS(Array) texture which has exactly 1 mipmap level
      src_desc.miplevelCount = 1;
      src_desc.firstMiplevel = 0;

      TextureViewDescriptor dst_desc;
      dst_desc.format = format;
      dst_desc.type = WMTTextureType2D;
      dst_desc.arraySize = 1;
      dst_desc.firstArraySlice = dst_slice;
      dst_desc.miplevelCount = 1;
      dst_desc.firstMiplevel = dst_level;

      auto src_view = src->createView(src_desc);
      auto dst_view = dst->createView(dst_desc);

      enc.resolveTexture(forward_rc(src), src_view, forward_rc(dst), dst_view);
    });
  }

  void
  STDMETHODCALLTYPE
  CopyResource(ID3D11Resource *pDstResource, ID3D11Resource *pSrcResource) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (!pDstResource || !pSrcResource || (pDstResource == pSrcResource))
      return;

    if (auto dst_tex = GetTexture(pDstResource)) {
      if (auto src_tex = GetTexture(pSrcResource)) {
        D3D11_RESOURCE_DIMENSION dst_dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        D3D11_RESOURCE_DIMENSION src_dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        pDstResource->GetType(&dst_dim);
        pSrcResource->GetType(&src_dim);
        if (dst_dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D && src_dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D &&
            dst_tex->textureType() == WMTTextureType2D && src_tex->textureType() == WMTTextureType2D &&
            dst_tex->miplevelCount() == 1 && src_tex->miplevelCount() == 1 &&
            dst_tex->arrayLength() == 1 && src_tex->arrayLength() == 1 &&
            dst_tex->width() == src_tex->width() && dst_tex->height() == src_tex->height() &&
            Forget_sRGB(dst_tex->pixelFormat()) == Forget_sRGB(src_tex->pixelFormat())) {
          WMTSize size = {src_tex->width(), src_tex->height(), 1};
          SwitchToBlitEncoder(CommandBufferState::BlitEncoderActive);
          EmitOP([dst_ = std::move(dst_tex), src_ = std::move(src_tex), size](ArgumentEncodingContext &enc) {
            auto src = enc.access(src_, 0, 0, ResourceAccess::Read);
            auto dst = enc.access(dst_, 0, 0, ResourceAccess::Write);
            auto &cmd_cptex = enc.encodeBlitCommand<wmtcmd_blit_copy_from_texture_to_texture>();
            cmd_cptex.type = WMTBlitCommandCopyFromTextureToTexture;
            cmd_cptex.src = src;
            cmd_cptex.src_slice = 0;
            cmd_cptex.src_level = 0;
            cmd_cptex.src_origin = {0, 0, 0};
            cmd_cptex.src_size = size;
            cmd_cptex.dst = dst;
            cmd_cptex.dst_slice = 0;
            cmd_cptex.dst_level = 0;
            cmd_cptex.dst_origin = {0, 0, 0};
          });
          return;
        }
      }
    }

    BlitObject Dst(mtl_device_, pDstResource);
    BlitObject Src(mtl_device_, pSrcResource);

    switch (Dst.Dimension) {
    case D3D11_RESOURCE_DIMENSION_UNKNOWN:
      break;
    case D3D11_RESOURCE_DIMENSION_BUFFER: {
      if (Src.Dimension != D3D11_RESOURCE_DIMENSION_BUFFER)
        return;
      CopyBuffer((ID3D11Buffer *)pDstResource, 0, 0, 0, 0, (ID3D11Buffer *)pSrcResource, 0, nullptr);
      break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE1D: {
      if (Src.Dimension != D3D11_RESOURCE_DIMENSION_TEXTURE1D)
        return;
      for (auto sub : EnumerateSubresources(Src.Texture1DDesc)) {
        CopyTexture(TextureCopyCommand(Dst, sub.SubresourceId, 0, 0, 0, Src, sub.SubresourceId, nullptr));
      }
      break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE2D: {
      if (Src.Dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
        return;
      for (auto sub : EnumerateSubresources(Src.Texture2DDesc)) {
        CopyTexture(TextureCopyCommand(Dst, sub.SubresourceId, 0, 0, 0, Src, sub.SubresourceId, nullptr));
      }
      break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE3D: {
      if (Src.Dimension != D3D11_RESOURCE_DIMENSION_TEXTURE3D)
        return;
      for (auto sub : EnumerateSubresources(Src.Texture3DDesc)) {
        CopyTexture(TextureCopyCommand(Dst, sub.SubresourceId, 0, 0, 0, Src, sub.SubresourceId, nullptr));
      }
      break;
    }
    }
  }

  void
  STDMETHODCALLTYPE
  CopySubresourceRegion(
      ID3D11Resource *pDstResource, UINT DstSubresource, UINT DstX, UINT DstY, UINT DstZ, ID3D11Resource *pSrcResource,
      UINT SrcSubresource, const D3D11_BOX *pSrcBox
  ) override {
    CopySubresourceRegion1(pDstResource, DstSubresource, DstX, DstY, DstZ, pSrcResource, SrcSubresource, pSrcBox, 0);
  }

  void
  STDMETHODCALLTYPE
  CopySubresourceRegion1(
      ID3D11Resource *pDstResource, UINT DstSubresource, UINT DstX, UINT DstY, UINT DstZ, ID3D11Resource *pSrcResource,
      UINT SrcSubresource, const D3D11_BOX *pSrcBox, UINT CopyFlags
  ) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (!pDstResource)
      return;
    if (!pSrcResource)
      return;

    BlitObject Dst(mtl_device_, pDstResource);
    BlitObject Src(mtl_device_, pSrcResource);

    switch (Dst.Dimension) {
    case D3D11_RESOURCE_DIMENSION_UNKNOWN:
      break;
    case D3D11_RESOURCE_DIMENSION_BUFFER: {
      if (Src.Dimension != D3D11_RESOURCE_DIMENSION_BUFFER)
        return;
      CopyBuffer(
          (ID3D11Buffer *)pDstResource, DstSubresource, DstX, DstY, DstZ, (ID3D11Buffer *)pSrcResource, SrcSubresource,
          pSrcBox
      );
      break;
    }
    default:
      if (Src.Dimension == D3D11_RESOURCE_DIMENSION_BUFFER)
        return;
      CopyTexture(TextureCopyCommand(Dst, DstSubresource, DstX, DstY, DstZ, Src, SrcSubresource, pSrcBox));
      break;
    }
  }

  void
  STDMETHODCALLTYPE
  CopyStructureCount(ID3D11Buffer *pDstBuffer, UINT DstAlignedByteOffset, ID3D11UnorderedAccessView *pSrcView)
      override {
    std::lock_guard<mutex_t> lock(mutex);

    if (auto uav = static_cast<D3D11UnorderedAccessView *>(pSrcView)) {
      if (!uav->hasCounter())
        return;
      if (auto staging_dst = GetStagingResource(pDstBuffer, 0)) {
        SwitchToBlitEncoder(CommandBufferState::ReadbackBlitEncoderActive);
        UseCopyDestination(staging_dst);
        EmitOP([=, dst_ = std::move(staging_dst), counter = uav->counter(),
                uav_buffer = uav->buffer()](ArgumentEncodingContext &enc) {
          auto [dst_buffer, dst_offset] = enc.access(dst_->buffer(), DstAlignedByteOffset, 4, ResourceAccess::Write);
          auto [counter_buffer, counter_offset] = enc.access(counter, uav_buffer);
          auto &cmd = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_buffer>();
          cmd.type = WMTBlitCommandCopyFromBufferToBuffer;
          cmd.copy_length = 4;
          cmd.src = counter_buffer->buffer();
          cmd.src_offset = counter_offset;
          cmd.dst = dst_buffer->buffer();
          cmd.dst_offset = DstAlignedByteOffset + dst_offset;
        });
      } else if (auto dst_bind = GetResourceCommon(pDstBuffer)) {
        SwitchToBlitEncoder(CommandBufferState::BlitEncoderActive);
        EmitOP([=, dst = dst_bind->buffer(), counter = uav->counter(),
                uav_buffer = uav->buffer()](ArgumentEncodingContext &enc) {
          auto [dst_buffer, dst_offset] = enc.access(dst, DstAlignedByteOffset, 4, ResourceAccess::Write);
          auto [counter_buffer, counter_offset] = enc.access(counter, uav_buffer);
          auto &cmd = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_buffer>();
          cmd.type = WMTBlitCommandCopyFromBufferToBuffer;
          cmd.copy_length = 4;
          cmd.src = counter_buffer->buffer();
          cmd.src_offset = counter_offset;
          cmd.dst = dst_buffer->buffer();
          cmd.dst_offset = DstAlignedByteOffset + dst_offset;
        });
      }
    }
  }

  void
  STDMETHODCALLTYPE
  UpdateSubresource(
      ID3D11Resource *pDstResource, UINT DstSubresource, const D3D11_BOX *pDstBox, const void *pSrcData,
      UINT SrcRowPitch, UINT SrcDepthPitch
  ) override {
    UpdateSubresource1(pDstResource, DstSubresource, pDstBox, pSrcData, SrcRowPitch, SrcDepthPitch, 0);
  }

  void
  STDMETHODCALLTYPE
  UpdateSubresource1(
      ID3D11Resource *pDstResource, UINT DstSubresource, const D3D11_BOX *pDstBox, const void *pSrcData,
      UINT SrcRowPitch, UINT SrcDepthPitch, UINT CopyFlags
  ) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (!pDstResource)
      return;

    D3D11_RESOURCE_DIMENSION dim;
    pDstResource->GetType(&dim);

    if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) {
      D3D11_BUFFER_DESC desc;
      ((ID3D11Buffer *)pDstResource)->GetDesc(&desc);
      uint32_t copy_offset = 0;
      uint32_t copy_len = desc.ByteWidth;
      if (pDstBox) {
        if (pDstBox->right <= pDstBox->left) {
          return;
        }
        copy_offset = pDstBox->left;
        copy_len = pDstBox->right - copy_offset;
      }
      if (unlikely(!pSrcData))
        return;
      UINT buffer_len = 0;
      UINT bind_flag = 0;
      if (auto dynamic = GetDynamicBuffer(pDstResource, &buffer_len, &bind_flag)) {
        if ((CopyFlags & D3D11_COPY_DISCARD) || (copy_len == buffer_len && copy_offset == 0)) {
          DiscardDynamicBuffer(dynamic, pDstResource, bind_flag);
          auto [allocation, sub] = TryGetDynamicBufferAllocation(dynamic);
          if (likely(allocation != nullptr))
            allocation->updateContents(copy_offset, pSrcData, copy_len, sub);
          return;
        }
        if (CopyFlags & D3D11_COPY_NO_OVERWRITE) {
          auto [allocation, sub] = TryGetDynamicBufferAllocation(dynamic);
          if (likely(allocation != nullptr)) {
            allocation->updateContents(copy_offset, pSrcData, copy_len, sub);
            return;
          }
        }
      }
      if (auto staging = GetStagingResource(pDstResource, DstSubresource); unlikely(staging)) {
        /* MSDN excludes only IMMUTABLE and DYNAMIC destinations, so a STAGING
         * one is legal; order the write with the rest of the GPU timeline by
         * blitting it into the staging buffer, like a copy into staging */
        auto [mapped, upload, upload_offset] = AllocateStagingBuffer(copy_len, 16);
        if (unlikely(!upload))
          return;
        WriteStagingData(upload, upload_offset, mapped, IsStagingBufferManaged(), pSrcData, copy_len);
        SwitchToBlitEncoder(CommandBufferState::UpdateBlitEncoderActive);
        UseCopyDestination(staging);
        EmitOP([upload, upload_offset, dst_ = std::move(staging), copy_offset,
                copy_len](ArgumentEncodingContext &enc) {
          auto [dst, dst_offset] = enc.access(dst_->buffer(), copy_offset, copy_len, ResourceAccess::Write);
          auto &cmd = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_buffer>();
          cmd.type = WMTBlitCommandCopyFromBufferToBuffer;
          cmd.copy_length = copy_len;
          cmd.src = upload;
          cmd.src_offset = upload_offset;
          cmd.dst = dst->buffer();
          cmd.dst_offset = copy_offset + dst_offset;
        });
        promote_flush = true;
      } else if (auto bindable = GetResourceCommon(pDstResource)) {
        auto [mapped, staging_buffer, offset] = AllocateStagingBuffer(copy_len, 16);
        if (unlikely(!staging_buffer))
          return;
        WriteStagingData(staging_buffer, offset, mapped, IsStagingBufferManaged(), pSrcData, copy_len);
        SwitchToBlitEncoder(CommandBufferState::UpdateBlitEncoderActive);
        EmitOP([staging_buffer, offset, dst = bindable->buffer(), copy_offset, copy_len](ArgumentEncodingContext &enc) {
          auto [dst_buffer, dst_offset] = enc.access(dst, copy_offset, copy_len, ResourceAccess::Write);
          auto &cmd = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_buffer>();
          cmd.type = WMTBlitCommandCopyFromBufferToBuffer;
          cmd.copy_length = copy_len;
          cmd.src = staging_buffer;
          cmd.src_offset = offset;
          cmd.dst = dst_buffer->buffer();
          cmd.dst_offset = copy_offset + dst_offset;
        });
      } else {
        UNREACHABLE
      }
      return;
    }

    BlitObject Dst(mtl_device_, pDstResource);
    UpdateTexture(TextureUpdateCommand(Dst, DstSubresource, pDstBox), pSrcData, SrcRowPitch, SrcDepthPitch, CopyFlags);
  }

  void
  STDMETHODCALLTYPE
  DiscardResource(ID3D11Resource *pResource) override {
    if (!pResource)
      return;
    std::lock_guard<mutex_t> lock(mutex);

    auto common = GetResourceCommon(pResource);
    if ((common->bindFlags() &
         (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_UNORDERED_ACCESS)) == 0)
      return;
    if (auto tex = common->texture()) {
      if (tex->textureType() == WMTTextureType3D)
        return;
      if (IsTextureBoundToCurrentPass(tex.ptr()))
        InvalidateCurrentPass(true);
      EmitOP([texture = tex](ArgumentEncodingContext &enc) mutable {
        auto full_view = texture->fullView;
        enc.discardTexture(forward_rc(texture), full_view, 3, true);
      });
      PromotePixelFormatView(tex.ptr(), skip_copy_on_clear_deferred_pfv_);
    }
  }

  void
  STDMETHODCALLTYPE
  DiscardView(ID3D11View *pResourceView) override {
    DiscardView1(pResourceView, nullptr, 0);
  }

  void
  STDMETHODCALLTYPE
  DiscardView1(ID3D11View *pResourceView, const D3D11_RECT *pRects, UINT NumRects) override {
    if (!pResourceView || (NumRects && !pRects))
      return;
    std::lock_guard<mutex_t> lock(mutex);

    auto coversFullArea = [&](uint32_t width, uint32_t height) {
      if (NumRects == 0)
        return true;
      if (NumRects > 1)
        return false;
      return pRects[0].left <= 0 && pRects[0].top <= 0 && pRects[0].right >= 0 && pRects[0].bottom >= 0 &&
             uint32_t(pRects[0].right) >= width && uint32_t(pRects[0].bottom) >= height;
    };

    if (auto expected = com_cast<ID3D11RenderTargetView>(pResourceView)) {
      auto rtv = static_cast<D3D11RenderTargetView *>(expected.ptr());
      auto tex = rtv->texture();
      if (!tex || tex->textureType(rtv->viewId()) == WMTTextureType3D)
        return;
      if (!coversFullArea(rtv->description().Width, rtv->description().Height))
        return;
      if (IsTextureBoundToCurrentPass(tex.ptr()))
        InvalidateCurrentPass(true);
      bool skip_copy = CanSkipCopyForRTV(rtv);
      EmitOP([texture = tex, view = rtv->viewId()](ArgumentEncodingContext &enc) mutable {
        enc.discardTexture(forward_rc(texture), view, 1, false);
      });
      PromotePixelFormatView(tex.ptr(), skip_copy);
      return;
    }

    if (auto expected = com_cast<ID3D11DepthStencilView>(pResourceView)) {
      auto dsv = static_cast<D3D11DepthStencilView *>(expected.ptr());
      auto tex = dsv->texture();
      if (!tex || tex->textureType(dsv->viewId()) == WMTTextureType3D)
        return;
      if (!coversFullArea(dsv->description().Width, dsv->description().Height))
        return;
      unsigned planes = DepthStencilPlanarFlags(dsv->pixelFormat());
      if (!planes)
        return;
      if (IsTextureBoundToCurrentPass(tex.ptr()))
        InvalidateCurrentPass(true);
      EmitOP([texture = std::move(tex), view = dsv->viewId(), planes](ArgumentEncodingContext &enc) mutable {
        enc.discardTexture(forward_rc(texture), view, planes, false);
      });
      return;
    }

    if (auto expected = com_cast<ID3D11UnorderedAccessView>(pResourceView)) {
      auto uav = static_cast<D3D11UnorderedAccessView *>(expected.ptr());
      auto tex = uav->texture();
      if (!tex || tex->textureType(uav->viewId()) == WMTTextureType3D)
        return;
      if (!coversFullArea(tex->width(uav->viewId()), tex->height(uav->viewId())))
        return;
      if (IsTextureBoundToCurrentPass(tex.ptr()))
        InvalidateCurrentPass(true);
      EmitOP([texture = std::move(tex), view = uav->viewId()](ArgumentEncodingContext &enc) mutable {
        enc.discardTexture(forward_rc(texture), view, 1, false);
      });
      return;
    }
  }
#pragma endregion

#pragma region DrawCall

  void
  STDMETHODCALLTYPE
  Draw(UINT VertexCount, UINT StartVertexLocation) override {
    if (unlikely(!VertexCount))
      return;
    std::lock_guard<mutex_t> lock(mutex);

    WMTPrimitiveType Primitive;
    uint32_t ControlPointCount;
    if(!to_metal_primitive_type(state_.InputAssembler.Topology, Primitive, ControlPointCount))
      return;
    PrepareStreamOutputDraw(VertexCount);
    DrawCallStatus status = PreDraw<false>();
    if (status == DrawCallStatus::Invalid)
      return;
    if (status == DrawCallStatus::Geometry) {
      return GeometryDraw(VertexCount, 1, StartVertexLocation, 0);
    }
    if (status == DrawCallStatus::Tessellation) {
      return TessellationDraw(ControlPointCount, VertexCount, 1, StartVertexLocation, 0);
    }
    EmitOP([Primitive, StartVertexLocation, VertexCount](ArgumentEncodingContext& enc) {
      enc.bumpVisibilityResultOffset();
      enc.resolveRenderPassBarrier();
      auto &cmd = enc.encodeRenderCommand<wmtcmd_render_draw>();
      cmd.type = WMTRenderCommandDraw;
      cmd.primitive_type = Primitive;
      cmd.vertex_start = StartVertexLocation;
      cmd.vertex_count = VertexCount;
      cmd.base_instance = 0;
      cmd.instance_count = 1;
    });
    AppendStreamOutput(VertexCount, StartVertexLocation);
  }

  void
  STDMETHODCALLTYPE
  DrawIndexed(UINT IndexCount, UINT StartIndexLocation, INT BaseVertexLocation) override {
    if (unlikely(!IndexCount))
      return;
    std::lock_guard<mutex_t> lock(mutex);

    WMTPrimitiveType Primitive;
    uint32_t ControlPointCount;
    if(!to_metal_primitive_type(state_.InputAssembler.Topology, Primitive, ControlPointCount))
      return;
    PrepareStreamOutputDraw(IndexCount);
    DrawCallStatus status = PreDraw<true>();
    if (status == DrawCallStatus::Invalid)
      return;
    if (status == DrawCallStatus::Geometry) {
      return GeometryDrawIndexed(IndexCount, StartIndexLocation, BaseVertexLocation, 1, 0);
    }
    if (status == DrawCallStatus::Tessellation) {
      return TessellationDrawIndexed(ControlPointCount, IndexCount, StartIndexLocation, BaseVertexLocation, 1, 0);
    };
    auto IndexType =
        state_.InputAssembler.IndexBufferFormat == DXGI_FORMAT_R32_UINT ? WMTIndexTypeUInt32 : WMTIndexTypeUInt16;
    auto IndexBufferOffset =
        state_.InputAssembler.IndexBufferOffset +
        StartIndexLocation * (state_.InputAssembler.IndexBufferFormat == DXGI_FORMAT_R32_UINT ? 4 : 2);
    EmitOP([IndexType, IndexBufferOffset, Primitive, IndexCount, BaseVertexLocation](ArgumentEncodingContext &enc) {
      enc.bumpVisibilityResultOffset();
      auto [index_buffer, index_sub_offset] = enc.currentIndexBuffer();
      enc.resolveRenderPassBarrier();
      auto &cmd = enc.encodeRenderCommand<wmtcmd_render_draw_indexed>();
      cmd.type = WMTRenderCommandDrawIndexed;
      cmd.primitive_type = Primitive;
      cmd.index_count = IndexCount;
      cmd.index_type = IndexType;
      cmd.index_buffer = index_buffer;
      cmd.index_buffer_offset = IndexBufferOffset + index_sub_offset;
      cmd.base_vertex = BaseVertexLocation;
      cmd.base_instance = 0;
      cmd.instance_count = 1;
    });
    AppendStreamOutput(IndexCount, 0);
  }

  void
  STDMETHODCALLTYPE
  DrawInstanced(UINT VertexCountPerInstance, UINT InstanceCount, UINT StartVertexLocation, UINT StartInstanceLocation)
      override {
    if (unlikely(!VertexCountPerInstance || !InstanceCount))
      return;
    std::lock_guard<mutex_t> lock(mutex);

    WMTPrimitiveType Primitive;
    uint32_t ControlPointCount;
    if (!to_metal_primitive_type(state_.InputAssembler.Topology, Primitive, ControlPointCount))
      return;
    PrepareStreamOutputDraw(VertexCountPerInstance);
    DrawCallStatus status = PreDraw<false>();
    if (status == DrawCallStatus::Invalid)
      return;
    if (status == DrawCallStatus::Geometry) {
      return GeometryDraw(VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation);
    }
    if (status == DrawCallStatus::Tessellation) {
      return TessellationDraw(
          ControlPointCount, VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation
      );
    }
    EmitOP([Primitive, StartVertexLocation, VertexCountPerInstance, InstanceCount,
          StartInstanceLocation](ArgumentEncodingContext &enc) {
      enc.bumpVisibilityResultOffset();
      enc.resolveRenderPassBarrier();
      auto &cmd = enc.encodeRenderCommand<wmtcmd_render_draw>();
      cmd.type = WMTRenderCommandDraw;
      cmd.primitive_type = Primitive;
      cmd.vertex_start = StartVertexLocation;
      cmd.vertex_count = VertexCountPerInstance;
      cmd.instance_count = InstanceCount;
      cmd.base_instance = StartInstanceLocation;
    });
    AppendStreamOutput(static_cast<uint64_t>(VertexCountPerInstance) * InstanceCount, StartVertexLocation);
  }

  void
  STDMETHODCALLTYPE
  DrawIndexedInstanced(
      UINT IndexCountPerInstance, UINT InstanceCount, UINT StartIndexLocation, INT BaseVertexLocation,
      UINT StartInstanceLocation
  ) override {
    if (unlikely(!IndexCountPerInstance || !InstanceCount))
      return;
    std::lock_guard<mutex_t> lock(mutex);

    WMTPrimitiveType Primitive;
    uint32_t ControlPointCount;
    if(!to_metal_primitive_type(state_.InputAssembler.Topology, Primitive, ControlPointCount))
      return;
    PrepareStreamOutputDraw(IndexCountPerInstance);
    DrawCallStatus status = PreDraw<true>();
    if (status == DrawCallStatus::Invalid)
      return;
    if (status == DrawCallStatus::Geometry) {
      return GeometryDrawIndexed(
          IndexCountPerInstance, StartIndexLocation, BaseVertexLocation, InstanceCount, StartInstanceLocation
      );
    }
    if (status == DrawCallStatus::Tessellation) {
      return TessellationDrawIndexed(
          ControlPointCount, IndexCountPerInstance, StartIndexLocation, BaseVertexLocation, InstanceCount,
          StartInstanceLocation
      );
    }
    auto IndexType =
        state_.InputAssembler.IndexBufferFormat == DXGI_FORMAT_R32_UINT ? WMTIndexTypeUInt32 : WMTIndexTypeUInt16;
    auto IndexBufferOffset =
        state_.InputAssembler.IndexBufferOffset +
        StartIndexLocation * (state_.InputAssembler.IndexBufferFormat == DXGI_FORMAT_R32_UINT ? 4 : 2);
    EmitOP([IndexType, IndexBufferOffset, Primitive, InstanceCount, BaseVertexLocation, StartInstanceLocation,
          IndexCountPerInstance](ArgumentEncodingContext &enc) {
      enc.bumpVisibilityResultOffset();
      auto [index_buffer, index_sub_offset] = enc.currentIndexBuffer();
      enc.resolveRenderPassBarrier();
      auto &cmd = enc.encodeRenderCommand<wmtcmd_render_draw_indexed>();
      cmd.type = WMTRenderCommandDrawIndexed;
      cmd.primitive_type = Primitive;
      cmd.index_count = IndexCountPerInstance;
      cmd.index_type = IndexType;
      cmd.index_buffer = index_buffer;
      cmd.index_buffer_offset = IndexBufferOffset + index_sub_offset;
      cmd.base_vertex = BaseVertexLocation;
      cmd.base_instance = StartInstanceLocation;
      cmd.instance_count = InstanceCount;
    });
    AppendStreamOutput(static_cast<uint64_t>(IndexCountPerInstance) * InstanceCount, 0);
  }

  void
  TessellationDraw(
      UINT NumControlPoint, UINT VertexCountPerInstance, UINT InstanceCount, UINT StartVertexLocation,
      UINT StartInstanceLocation
  ) {
    if (!NumControlPoint)
      return;
    const auto PatchCountPerInstance = VertexCountPerInstance / NumControlPoint;
    if (!PatchCountPerInstance)
      return;

    auto draw_arguments_offset = PreAllocateArgumentBuffer(sizeof(DXMT_DRAW_ARGUMENTS), 32);
    auto max_object_threadgroups = max_object_threadgroups_;
    EmitOP([=](ArgumentEncodingContext &enc) {
      if (unlikely(enc.currentRenderEncoder()->pipeline_invalid || !enc.tess_threads_per_patch))
        return;
      DXMT_DRAW_ARGUMENTS *draw_argument = enc.getMappedArgumentBuffer<DXMT_DRAW_ARGUMENTS>(draw_arguments_offset);
      if (unlikely(!draw_argument))
        return;
      draw_argument->StartVertex = StartVertexLocation;
      draw_argument->VertexCount = VertexCountPerInstance;
      draw_argument->InstanceCount = InstanceCount;
      draw_argument->StartInstance = StartInstanceLocation;

      auto PatchPerGroup = 32 / enc.tess_threads_per_patch;
      auto ThreadsPerPatch = enc.tess_threads_per_patch;
      auto PatchPerObjectInstance = (PatchCountPerInstance - 1) / PatchPerGroup + 1;

      if (uint64_t(PatchPerObjectInstance) * InstanceCount > max_object_threadgroups) {
        WARN(
            "Omitted mesh draw (TS) because of too many object threadgroups (", PatchPerObjectInstance, "x",
            InstanceCount, ")"
        );
        return;
      }

      enc.bumpVisibilityResultOffset();
      enc.resolveRenderPassBarrier();
      auto &cmd = enc.encodeRenderCommand<wmtcmd_render_dxmt_tessellation_mesh_draw>();
      cmd.type = WMTRenderCommandDXMTTessellationMeshDraw;
      cmd.draw_arguments_offset = enc.getFinalArgumentBufferOffset(draw_arguments_offset);
      cmd.instance_count = InstanceCount;
      cmd.threads_per_patch = ThreadsPerPatch;
      cmd.patch_per_group = PatchPerGroup;
      cmd.patch_per_mesh_instance = PatchPerObjectInstance;
    });
  }

  void
  TessellationDrawIndexed(
      UINT NumControlPoint, UINT IndexCountPerInstance, UINT StartIndexLocation, INT BaseVertexLocation,
      UINT InstanceCount, UINT BaseInstance
  ) {
    if (!NumControlPoint)
      return;
    const auto PatchCountPerInstance = IndexCountPerInstance / NumControlPoint;
    if (!PatchCountPerInstance)
      return;

    auto IndexBufferOffset = state_.InputAssembler.IndexBufferOffset;
    auto draw_arguments_offset = PreAllocateArgumentBuffer(sizeof(DXMT_DRAW_INDEXED_ARGUMENTS), 32);
    auto max_object_threadgroups = max_object_threadgroups_;
    EmitOP([=](ArgumentEncodingContext &enc) {
      if (unlikely(enc.currentRenderEncoder()->pipeline_invalid || !enc.tess_threads_per_patch))
        return;
      DXMT_DRAW_INDEXED_ARGUMENTS *draw_argument = enc.getMappedArgumentBuffer<DXMT_DRAW_INDEXED_ARGUMENTS>(draw_arguments_offset);
      if (unlikely(!draw_argument))
        return;
      draw_argument->BaseVertex = BaseVertexLocation;
      draw_argument->IndexCount = IndexCountPerInstance;
      draw_argument->StartIndex = StartIndexLocation;
      draw_argument->InstanceCount = InstanceCount;
      draw_argument->StartInstance = BaseInstance;

      auto PatchPerGroup = 32 / enc.tess_threads_per_patch;
      auto ThreadsPerPatch = enc.tess_threads_per_patch;
      auto PatchPerObjectInstance = (PatchCountPerInstance - 1) / PatchPerGroup + 1;

      if (uint64_t(PatchPerObjectInstance) * InstanceCount > max_object_threadgroups) {
        WARN(
            "Omitted mesh draw (TS) because of too many object threadgroups (", PatchPerObjectInstance, "x",
            InstanceCount, ")"
        );
        return;
      }

      auto [index_buffer, index_sub_offset] = enc.currentIndexBuffer();
      enc.bumpVisibilityResultOffset();
      enc.resolveRenderPassBarrier();
      auto &cmd = enc.encodeRenderCommand<wmtcmd_render_dxmt_tessellation_mesh_draw_indexed>();
      cmd.type = WMTRenderCommandDXMTTessellationMeshDrawIndexed;
      cmd.draw_arguments_offset = enc.getFinalArgumentBufferOffset(draw_arguments_offset);
      cmd.instance_count = InstanceCount;
      cmd.threads_per_patch = ThreadsPerPatch;
      cmd.patch_per_group = PatchPerGroup;
      cmd.patch_per_mesh_instance = PatchPerObjectInstance;
      cmd.index_buffer = index_buffer;
      cmd.index_buffer_offset = IndexBufferOffset + index_sub_offset;
    });
  }

  void
  GeometryDraw(
      UINT VertexCountPerInstance, UINT InstanceCount, UINT StartVertexLocation,
      UINT StartInstanceLocation
  ) {
    auto draw_arguments_offset = PreAllocateArgumentBuffer(sizeof(DXMT_DRAW_ARGUMENTS), 32);
    auto max_object_threadgroups = max_object_threadgroups_;
    EmitOP([=, topo = state_.InputAssembler.Topology](ArgumentEncodingContext &enc) {
      DXMT_DRAW_ARGUMENTS *draw_argument = enc.getMappedArgumentBuffer<DXMT_DRAW_ARGUMENTS>(draw_arguments_offset);
      if (unlikely(!draw_argument))
        return;
      draw_argument->StartVertex = StartVertexLocation;
      draw_argument->VertexCount = VertexCountPerInstance;
      draw_argument->InstanceCount = InstanceCount;
      draw_argument->StartInstance = StartInstanceLocation;

      auto [vertex_per_warp, vertex_increment_per_wrap] = get_gs_vertex_count(topo);
      auto warp_count = (VertexCountPerInstance - 1) / vertex_increment_per_wrap + 1;

      if (warp_count * InstanceCount > max_object_threadgroups) {
        WARN("Omitted mesh draw (GS) because of too many object threadgroups(", warp_count, "x", InstanceCount, ")");
        return;
      }

      enc.bumpVisibilityResultOffset();
      enc.resolveRenderPassBarrier();
      auto &cmd = enc.encodeRenderCommand<wmtcmd_render_dxmt_geometry_draw>();
      cmd.type = WMTRenderCommandDXMTGeometryDraw;
      cmd.draw_arguments_offset = enc.getFinalArgumentBufferOffset(draw_arguments_offset);
      cmd.instance_count = InstanceCount;
      cmd.warp_count = warp_count;
      cmd.vertex_per_warp = vertex_per_warp;
    });
  }

  void
  GeometryDrawIndexed(
      UINT IndexCountPerInstance, UINT StartIndexLocation, INT BaseVertexLocation,
      UINT InstanceCount, UINT BaseInstance
  ) {
    auto IndexBufferOffset = state_.InputAssembler.IndexBufferOffset;
    auto draw_arguments_offset = PreAllocateArgumentBuffer(sizeof(DXMT_DRAW_INDEXED_ARGUMENTS), 32);
    auto max_object_threadgroups = max_object_threadgroups_;
    EmitOP([=, topo = state_.InputAssembler.Topology](ArgumentEncodingContext &enc) {
      DXMT_DRAW_INDEXED_ARGUMENTS *draw_argument = enc.getMappedArgumentBuffer<DXMT_DRAW_INDEXED_ARGUMENTS>(draw_arguments_offset);
      if (unlikely(!draw_argument))
        return;
      draw_argument->BaseVertex = BaseVertexLocation;
      draw_argument->IndexCount = IndexCountPerInstance;
      draw_argument->StartIndex = StartIndexLocation;
      draw_argument->InstanceCount = InstanceCount;
      draw_argument->StartInstance = BaseInstance;

      auto [index_buffer, index_sub_offset] = enc.currentIndexBuffer();
      auto [vertex_per_warp, vertex_increment_per_wrap] = get_gs_vertex_count(topo);
      auto warp_count = (IndexCountPerInstance - 1) / vertex_increment_per_wrap + 1;

      if (warp_count * InstanceCount > max_object_threadgroups) {
        WARN("Omitted mesh draw (GS) because of too many object threadgroups(", warp_count, "x", InstanceCount, ")");
        return;
      }

      enc.bumpVisibilityResultOffset();
      enc.resolveRenderPassBarrier();
      auto &cmd = enc.encodeRenderCommand<wmtcmd_render_dxmt_geometry_draw_indexed>();
      cmd.type = WMTRenderCommandDXMTGeometryDrawIndexed;
      cmd.draw_arguments_offset = enc.getFinalArgumentBufferOffset(draw_arguments_offset);
      cmd.instance_count = InstanceCount;
      cmd.warp_count = warp_count;
      cmd.vertex_per_warp = vertex_per_warp;
      cmd.index_buffer = index_buffer;
      cmd.index_buffer_offset = IndexBufferOffset + index_sub_offset;
    });
  }

  void
  STDMETHODCALLTYPE
  DrawIndexedInstancedIndirect(ID3D11Buffer *pBufferForArgs, UINT AlignedByteOffsetForArgs) override {
    std::lock_guard<mutex_t> lock(mutex);

    WMTPrimitiveType Primitive;
    uint32_t ControlPointCount;
    if(!to_metal_primitive_type(state_.InputAssembler.Topology, Primitive, ControlPointCount))
      return;
    DrawCallStatus status = PreDraw<true>();
    if (status == DrawCallStatus::Invalid)
      return;
    if (status == DrawCallStatus::Geometry) {
      return GeometryDrawIndexedIndirect(pBufferForArgs, AlignedByteOffsetForArgs);
    }
    if (status == DrawCallStatus::Tessellation) {
      return TessellationDrawIndexedIndirect(ControlPointCount ,pBufferForArgs, AlignedByteOffsetForArgs);
    }
    auto IndexType =
        state_.InputAssembler.IndexBufferFormat == DXGI_FORMAT_R32_UINT ? WMTIndexTypeUInt32 : WMTIndexTypeUInt16;
    auto IndexBufferOffset = state_.InputAssembler.IndexBufferOffset;
    if (auto bindable = GetResourceCommon(pBufferForArgs)) {
      EmitOP([IndexType, IndexBufferOffset, Primitive, ArgBuffer = bindable->buffer(),
              AlignedByteOffsetForArgs](ArgumentEncodingContext &enc) {
        auto [buffer, buffer_offset] = enc.access<PipelineStage::Vertex>(
            ArgBuffer, AlignedByteOffsetForArgs, sizeof(DXMT_DRAW_INDEXED_ARGUMENTS), ResourceAccess::Read
        );
        enc.bumpVisibilityResultOffset();
        auto [index_buffer, index_sub_offset] = enc.currentIndexBuffer();
        enc.resolveRenderPassBarrier();
        auto &cmd = enc.encodeRenderCommand<wmtcmd_render_draw_indexed_indirect>();
        cmd.type = WMTRenderCommandDrawIndexedIndirect;
        cmd.primitive_type = Primitive;
        cmd.index_type = IndexType;
        cmd.indirect_args_buffer = buffer->buffer();
        cmd.indirect_args_offset = AlignedByteOffsetForArgs + buffer_offset;
        cmd.index_buffer = index_buffer;
        cmd.index_buffer_offset = IndexBufferOffset + index_sub_offset;
      });
    }
  }

  void
  STDMETHODCALLTYPE
  DrawInstancedIndirect(ID3D11Buffer *pBufferForArgs, UINT AlignedByteOffsetForArgs) override {
    std::lock_guard<mutex_t> lock(mutex);

    WMTPrimitiveType Primitive;
    uint32_t ControlPointCount;
    if(!to_metal_primitive_type(state_.InputAssembler.Topology, Primitive, ControlPointCount))
      return;
    DrawCallStatus status = PreDraw<false>();
    if (status == DrawCallStatus::Invalid)
      return;
    if (status == DrawCallStatus::Geometry) {
      return GeometryDrawIndirect(pBufferForArgs, AlignedByteOffsetForArgs);
    }
    if (status == DrawCallStatus::Tessellation) {
      return TessellationDrawIndirect(ControlPointCount, pBufferForArgs, AlignedByteOffsetForArgs);
    }
    if (auto bindable = GetResourceCommon(pBufferForArgs)) {
      EmitOP([Primitive, ArgBuffer = bindable->buffer(), AlignedByteOffsetForArgs](ArgumentEncodingContext &enc) {
        auto [buffer, buffer_offset] = enc.access<PipelineStage::Vertex>(
            ArgBuffer, AlignedByteOffsetForArgs, sizeof(DXMT_DRAW_ARGUMENTS), ResourceAccess::Read
        );
        enc.bumpVisibilityResultOffset();
        enc.resolveRenderPassBarrier();
        auto &cmd = enc.encodeRenderCommand<wmtcmd_render_draw_indirect>();
        cmd.type = WMTRenderCommandDrawIndirect;
        cmd.primitive_type = Primitive;
        cmd.indirect_args_buffer = buffer->buffer();
        cmd.indirect_args_offset = AlignedByteOffsetForArgs + buffer_offset;
      });
    }
  }

  void
  GeometryDrawIndirect(
    ID3D11Buffer *pBufferForArgs, UINT AlignedByteOffsetForArgs
  ) {
    auto max_object_threadgroups = max_object_threadgroups_;
    if (auto bindable = GetResourceCommon(pBufferForArgs)) {
      EmitOP([=, topo = state_.InputAssembler.Topology, ArgBuffer = bindable->buffer()](ArgumentEncodingContext &enc) {
        auto [buffer, buffer_offset] = enc.access<PipelineStage::Vertex>(
            ArgBuffer, AlignedByteOffsetForArgs, sizeof(DXMT_DRAW_ARGUMENTS), ResourceAccess::Read
        );
        auto dispatch_arg = enc.allocateTempBuffer1(sizeof(DXMT_DISPATCH_ARGUMENTS), 4);

        auto [vertex_per_warp, vertex_increment_per_wrap] = get_gs_vertex_count(topo);
  
        enc.bumpVisibilityResultOffset();
        enc.encodeGSDispatchArgumentsMarshal(
          buffer->buffer(), buffer->gpuAddress() + buffer_offset, AlignedByteOffsetForArgs, vertex_increment_per_wrap,
          dispatch_arg.gpu_buffer, dispatch_arg.gpu_address, dispatch_arg.offset, max_object_threadgroups
        );
        enc.resolveRenderPassBarrier();
        auto &cmd = enc.encodeRenderCommand<wmtcmd_render_dxmt_geometry_draw_indirect>();
        cmd.type = WMTRenderCommandDXMTGeometryDrawIndirect;
        cmd.dispatch_args_buffer = dispatch_arg.gpu_buffer;
        cmd.dispatch_args_offset = dispatch_arg.offset;
        cmd.vertex_per_warp = vertex_per_warp;
        cmd.indirect_args_buffer = buffer->buffer();
        cmd.indirect_args_offset = buffer_offset + AlignedByteOffsetForArgs;
        cmd.imm_draw_arguments = enc.getFinalArgumentBuffer();
      });
    }
  }

  void
  GeometryDrawIndexedIndirect(
    ID3D11Buffer *pBufferForArgs, UINT AlignedByteOffsetForArgs
  ) {
    auto IndexBufferOffset = state_.InputAssembler.IndexBufferOffset;
    auto max_object_threadgroups = max_object_threadgroups_;

    if (auto bindable = GetResourceCommon(pBufferForArgs)) {
      EmitOP([=, topo = state_.InputAssembler.Topology, ArgBuffer = bindable->buffer()](ArgumentEncodingContext &enc) {
        auto [buffer, buffer_offset] = enc.access<PipelineStage::Vertex>(
            ArgBuffer, AlignedByteOffsetForArgs, sizeof(DXMT_DRAW_INDEXED_ARGUMENTS), ResourceAccess::Read
        );
        auto dispatch_arg = enc.allocateTempBuffer1(sizeof(DXMT_DISPATCH_ARGUMENTS), 4);

        auto [vertex_per_warp, vertex_increment_per_wrap] = get_gs_vertex_count(topo);
        auto [index_buffer, index_sub_offset] = enc.currentIndexBuffer();
  
        enc.bumpVisibilityResultOffset();
        enc.encodeGSDispatchArgumentsMarshal(
          buffer->buffer(), buffer->gpuAddress() + buffer_offset, AlignedByteOffsetForArgs, vertex_increment_per_wrap,
          dispatch_arg.gpu_buffer, dispatch_arg.gpu_address, dispatch_arg.offset, max_object_threadgroups
        );
        enc.resolveRenderPassBarrier();
        auto &cmd = enc.encodeRenderCommand<wmtcmd_render_dxmt_geometry_draw_indexed_indirect>();
        cmd.type = WMTRenderCommandDXMTGeometryDrawIndexedIndirect;
        cmd.dispatch_args_buffer = dispatch_arg.gpu_buffer;
        cmd.dispatch_args_offset = dispatch_arg.offset;
        cmd.vertex_per_warp = vertex_per_warp;
        cmd.indirect_args_buffer = buffer->buffer();
        cmd.indirect_args_offset = AlignedByteOffsetForArgs + buffer_offset;
        cmd.index_buffer = index_buffer;
        cmd.index_buffer_offset = IndexBufferOffset + index_sub_offset;
        cmd.imm_draw_arguments = enc.getFinalArgumentBuffer();
      });
    }
  }

  void
  TessellationDrawIndirect(
    UINT NumControlPoint, ID3D11Buffer *pBufferForArgs, UINT AlignedByteOffsetForArgs
  ) {
    if (!NumControlPoint)
      return;
    auto max_object_threadgroups = max_object_threadgroups_;
    if (auto bindable = GetResourceCommon(pBufferForArgs)) {
      EmitOP([=, ArgBuffer = bindable->buffer()](ArgumentEncodingContext &enc) {
        if (unlikely(enc.currentRenderEncoder()->pipeline_invalid || !enc.tess_threads_per_patch))
          return;
        auto [buffer, buffer_offset] = enc.access<PipelineStage::Vertex>(
            ArgBuffer, AlignedByteOffsetForArgs, sizeof(DXMT_DRAW_ARGUMENTS), ResourceAccess::Read
        );
        auto dispatch_arg = enc.allocateTempBuffer1(sizeof(DXMT_DISPATCH_ARGUMENTS), 4);

        auto PatchPerGroup = 32 / enc.tess_threads_per_patch;
        auto ThreadsPerPatch = enc.tess_threads_per_patch;
  
        enc.bumpVisibilityResultOffset();
        enc.encodeTSDispatchArgumentsMarshal(
            buffer->buffer(), buffer->gpuAddress() + buffer_offset,
            AlignedByteOffsetForArgs, NumControlPoint, PatchPerGroup,
            dispatch_arg.gpu_buffer, dispatch_arg.gpu_address,
            dispatch_arg.offset, max_object_threadgroups);
        enc.resolveRenderPassBarrier();
        auto &cmd = enc.encodeRenderCommand<wmtcmd_render_dxmt_tessellation_mesh_draw_indirect>();
        cmd.type = WMTRenderCommandDXMTTessellationMeshDrawIndirect;
        cmd.dispatch_args_buffer = dispatch_arg.gpu_buffer;
        cmd.dispatch_args_offset = dispatch_arg.offset;
        cmd.patch_per_group = PatchPerGroup;
        cmd.threads_per_patch = ThreadsPerPatch;
        cmd.indirect_args_buffer = buffer->buffer();
        cmd.indirect_args_offset = buffer_offset + AlignedByteOffsetForArgs;
        cmd.imm_draw_arguments = enc.getFinalArgumentBuffer();
      });
    }
  }

  void
  TessellationDrawIndexedIndirect(
    UINT NumControlPoint, ID3D11Buffer *pBufferForArgs, UINT AlignedByteOffsetForArgs
  ) {
    if (!NumControlPoint)
      return;
    auto IndexBufferOffset = state_.InputAssembler.IndexBufferOffset;
    auto max_object_threadgroups = max_object_threadgroups_;

    if (auto bindable = GetResourceCommon(pBufferForArgs)) {
      EmitOP([=, ArgBuffer = bindable->buffer()](ArgumentEncodingContext &enc) {
        if (unlikely(enc.currentRenderEncoder()->pipeline_invalid || !enc.tess_threads_per_patch))
          return;
        auto [buffer, buffer_offset] = enc.access<PipelineStage::Vertex>(
            ArgBuffer, AlignedByteOffsetForArgs, sizeof(DXMT_DRAW_INDEXED_ARGUMENTS), ResourceAccess::Read
        );
        auto dispatch_arg = enc.allocateTempBuffer1(sizeof(DXMT_DISPATCH_ARGUMENTS), 4);

        auto PatchPerGroup = 32 / enc.tess_threads_per_patch;
        auto ThreadsPerPatch = enc.tess_threads_per_patch;
        auto [index_buffer, index_sub_offset] = enc.currentIndexBuffer();
  
        enc.bumpVisibilityResultOffset();
        enc.encodeTSDispatchArgumentsMarshal(
            buffer->buffer(), buffer->gpuAddress() + buffer_offset,
            AlignedByteOffsetForArgs, NumControlPoint, PatchPerGroup,
            dispatch_arg.gpu_buffer, dispatch_arg.gpu_address,
            dispatch_arg.offset, max_object_threadgroups);
        enc.resolveRenderPassBarrier();
        auto &cmd = enc.encodeRenderCommand<wmtcmd_render_dxmt_tessellation_mesh_draw_indexed_indirect>();
        cmd.type = WMTRenderCommandDXMTTessellationMeshDrawIndexedIndirect;
        cmd.dispatch_args_buffer = dispatch_arg.gpu_buffer;
        cmd.dispatch_args_offset = dispatch_arg.offset;
        cmd.patch_per_group = PatchPerGroup;
        cmd.threads_per_patch = ThreadsPerPatch;
        cmd.indirect_args_buffer = buffer->buffer();
        cmd.indirect_args_offset = AlignedByteOffsetForArgs + buffer_offset;
        cmd.index_buffer = index_buffer;
        cmd.index_buffer_offset = IndexBufferOffset + index_sub_offset;
        cmd.imm_draw_arguments = enc.getFinalArgumentBuffer();
      });
    }
  }

  void
  STDMETHODCALLTYPE
  DrawAuto() override {
    std::lock_guard<mutex_t> lock(mutex);

    EmitST([](ArgumentEncodingContext &enc) { enc.setCompatibilityFlag(FeatureCompatibility::UnsupportedDrawAuto); });
  }

  void
  STDMETHODCALLTYPE
  Dispatch(UINT ThreadGroupCountX, UINT ThreadGroupCountY, UINT ThreadGroupCountZ) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (!PreDispatch())
      return;
    EmitOP([ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ](ArgumentEncodingContext &enc) {
      enc.resolveComputePassBarrier();
      auto &cmd = enc.encodeComputeCommand<wmtcmd_compute_dispatch>();
      cmd.type = WMTComputeCommandDispatch;
      cmd.size = {ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ};
    });
  }

  void
  STDMETHODCALLTYPE
  DispatchIndirect(ID3D11Buffer *pBufferForArgs, UINT AlignedByteOffsetForArgs) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (!PreDispatch())
      return;
    if (auto bindable = GetResourceCommon(pBufferForArgs)) {
      EmitOP([AlignedByteOffsetForArgs, ArgBuffer = bindable->buffer()](ArgumentEncodingContext &enc) {
        auto [buffer, buffer_offset] = enc.access(ArgBuffer, AlignedByteOffsetForArgs, 12, ResourceAccess::Read);
        enc.resolveComputePassBarrier();
        auto &cmd = enc.encodeComputeCommand<wmtcmd_compute_dispatch_indirect>();
        cmd.type = WMTComputeCommandDispatchIndirect;
        cmd.indirect_args_buffer = buffer->buffer();;
        cmd.indirect_args_offset = AlignedByteOffsetForArgs + buffer_offset;
      });
    }
  }
#pragma endregion

#pragma region State API

  void
  STDMETHODCALLTYPE
  GetPredication(ID3D11Predicate **ppPredicate, BOOL *pPredicateValue) override {
    std::lock_guard<mutex_t> lock(mutex);


    if (ppPredicate) {
      *ppPredicate = state_.predicate.ref();
    }
    if (pPredicateValue) {
      *pPredicateValue = state_.predicate_value;
    }

  }

  void
  STDMETHODCALLTYPE
  SetPredication(ID3D11Predicate *pPredicate, BOOL PredicateValue) override {
    std::lock_guard<mutex_t> lock(mutex);


    state_.predicate = pPredicate;
    state_.predicate_value = PredicateValue;

    if (pPredicate)
      EmitST([](ArgumentEncodingContext &enc) { enc.setCompatibilityFlag(FeatureCompatibility::UnsupportedPredication); });
  }

  //-----------------------------------------------------------------------------
  // State Machine
  //-----------------------------------------------------------------------------

  void
  STDMETHODCALLTYPE
  ClearState() override {
    std::lock_guard<mutex_t> lock(mutex);

    ResetEncodingContextState();
    ResetD3D11ContextState();
  }

#pragma region InputAssembler

  void
  STDMETHODCALLTYPE
  IASetInputLayout(ID3D11InputLayout *pInputLayout) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (ShouldSkipInputLayoutUpdate(
            static_cast<ID3D11InputLayout *>(state_.InputAssembler.InputLayout.ptr()), pInputLayout, optimize_state_updates_
        )) {
      return;
    }
    Com<IMTLD3D11InputLayout> target;
    if (auto expected = com_cast<IMTLD3D11InputLayout>(pInputLayout)) {
      target = std::move(expected);
    }
    if (ShouldSkipInputLayoutUpdate(state_.InputAssembler.InputLayout.ptr(), target.ptr(), optimize_state_updates_)) {
      return;
    }
    const uint32_t old_slot_mask =
        state_.InputAssembler.InputLayout ? state_.InputAssembler.InputLayout->GetManagedInputLayout()->input_slot_mask() : 0u;
    const uint32_t new_slot_mask = target ? target->GetManagedInputLayout()->input_slot_mask() : 0u;
    state_.InputAssembler.InputLayout = std::move(target);
    if (old_slot_mask != new_slot_mask)
      state_.InputAssembler.VertexBuffers.set_dirty();
    InvalidateRenderPipeline();
  }
  void
  STDMETHODCALLTYPE
  IAGetInputLayout(ID3D11InputLayout **ppInputLayout) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (ppInputLayout) {
      if (state_.InputAssembler.InputLayout) {
        state_.InputAssembler.InputLayout->QueryInterface(IID_PPV_ARGS(ppInputLayout));
      } else {
        *ppInputLayout = nullptr;
      }
    }
  }

  void
  STDMETHODCALLTYPE
  IASetVertexBuffers(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppVertexBuffers, const UINT *pStrides, const UINT *pOffsets
  ) override {
    std::lock_guard<mutex_t> lock(mutex);

    SetVertexBuffers(StartSlot, NumBuffers, ppVertexBuffers, pStrides, pOffsets);
  }

  void
  STDMETHODCALLTYPE
  IAGetVertexBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppVertexBuffers, UINT *pStrides, UINT *pOffsets)
      override {
    std::lock_guard<mutex_t> lock(mutex);

    GetVertexBuffers(StartSlot, NumBuffers, ppVertexBuffers, pStrides, pOffsets);
  }

  void
  STDMETHODCALLTYPE
  IASetIndexBuffer(ID3D11Buffer *pIndexBuffer, DXGI_FORMAT Format, UINT Offset) override {
    std::lock_guard<mutex_t> lock(mutex);

    auto pBuffer = GetResourceCommon(pIndexBuffer);
    D3D11ResourceCommon *target_ib =
        (pBuffer && (pBuffer->bindFlags() & D3D11_BIND_INDEX_BUFFER) && ValidateIAHazard(pBuffer)) ? pBuffer : nullptr;
    if (ShouldEmitIndexBufferUpdate(state_.InputAssembler.IndexBuffer.ptr(), target_ib, optimize_state_updates_)) {
      if (target_ib) {
        state_.InputAssembler.IndexBuffer = target_ib;
        EmitST([buffer = state_.InputAssembler.IndexBuffer->buffer()](ArgumentEncodingContext &enc) mutable {
          enc.bindIndexBuffer(forward_rc(buffer));
        });
      } else {
        state_.InputAssembler.IndexBuffer = nullptr;
        EmitST([](ArgumentEncodingContext &enc) { enc.bindIndexBuffer({}); });
      }
    }
    state_.InputAssembler.IndexBufferFormat = Format;
    state_.InputAssembler.IndexBufferOffset = Offset;
  }
  void
  STDMETHODCALLTYPE
  IAGetIndexBuffer(ID3D11Buffer **pIndexBuffer, DXGI_FORMAT *Format, UINT *Offset) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (pIndexBuffer) {
      if (state_.InputAssembler.IndexBuffer) {
        state_.InputAssembler.IndexBuffer->QueryInterface(IID_PPV_ARGS(pIndexBuffer));
      } else {
        *pIndexBuffer = nullptr;
      }
    }
    if (Format != NULL)
      *Format = state_.InputAssembler.IndexBufferFormat;
    if (Offset != NULL)
      *Offset = state_.InputAssembler.IndexBufferOffset;
  }
  void
  STDMETHODCALLTYPE
  IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY Topology) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (state_.InputAssembler.Topology != Topology) {
      state_.InputAssembler.Topology = Topology;
      InvalidateRenderPipeline();
    }
  }
  void
  STDMETHODCALLTYPE
  IAGetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY *pTopology) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (pTopology) {
      *pTopology = state_.InputAssembler.Topology;
    }
  }
#pragma endregion

#pragma region VertexShader

  void
  STDMETHODCALLTYPE
  VSSetShader(ID3D11VertexShader *pVertexShader, ID3D11ClassInstance *const *ppClassInstances, UINT NumClassInstances)
      override {
    SetShader<PipelineStage::Vertex, ID3D11VertexShader>(pVertexShader, ppClassInstances, NumClassInstances);
  }

  void
  STDMETHODCALLTYPE
  VSGetShader(ID3D11VertexShader **ppVertexShader, ID3D11ClassInstance **ppClassInstances, UINT *pNumClassInstances)
      override {
    GetShader<PipelineStage::Vertex, ID3D11VertexShader>(ppVertexShader, ppClassInstances, pNumClassInstances);
  }

  void
  STDMETHODCALLTYPE
  VSSetShaderResources(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView *const *ppShaderResourceViews) override {
    SetShaderResource<PipelineStage::Vertex>(StartSlot, NumViews, ppShaderResourceViews);
  }

  void
  STDMETHODCALLTYPE
  VSGetShaderResources(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView **ppShaderResourceViews) override {
    GetShaderResource<PipelineStage::Vertex>(StartSlot, NumViews, ppShaderResourceViews);
  }

  void
  STDMETHODCALLTYPE
  VSSetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState *const *ppSamplers) override {
    SetSamplers<PipelineStage::Vertex>(StartSlot, NumSamplers, ppSamplers);
  }

  void
  STDMETHODCALLTYPE
  VSGetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState **ppSamplers) override {
    GetSamplers<PipelineStage::Vertex>(StartSlot, NumSamplers, ppSamplers);
  }

  void
  STDMETHODCALLTYPE
  VSSetConstantBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppConstantBuffers) override {
    VSSetConstantBuffers1(StartSlot, NumBuffers, ppConstantBuffers, NULL, NULL);
  }

  void
  STDMETHODCALLTYPE
  VSGetConstantBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppConstantBuffers) override {
    VSGetConstantBuffers1(StartSlot, NumBuffers, ppConstantBuffers, NULL, NULL);
  }

  void
  STDMETHODCALLTYPE
  VSSetConstantBuffers1(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppConstantBuffers, const UINT *pFirstConstant,
      const UINT *pNumConstants
  ) override {
    SetConstantBuffer<PipelineStage::Vertex>(StartSlot, NumBuffers, ppConstantBuffers, pFirstConstant, pNumConstants);
  }

  void
  STDMETHODCALLTYPE
  VSGetConstantBuffers1(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppConstantBuffers, UINT *pFirstConstant, UINT *pNumConstants
  ) override {
    GetConstantBuffer<PipelineStage::Vertex>(StartSlot, NumBuffers, ppConstantBuffers, pFirstConstant, pNumConstants);
  }

#pragma endregion

#pragma region PixelShader

  void
  STDMETHODCALLTYPE
  PSSetShader(ID3D11PixelShader *pPixelShader, ID3D11ClassInstance *const *ppClassInstances, UINT NumClassInstances)
      override {
    SetShader<PipelineStage::Pixel, ID3D11PixelShader>(pPixelShader, ppClassInstances, NumClassInstances);
  }

  void
  STDMETHODCALLTYPE
  PSGetShader(ID3D11PixelShader **ppPixelShader, ID3D11ClassInstance **ppClassInstances, UINT *pNumClassInstances)
      override {
    GetShader<PipelineStage::Pixel, ID3D11PixelShader>(ppPixelShader, ppClassInstances, pNumClassInstances);
  }

  void
  STDMETHODCALLTYPE
  PSSetShaderResources(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView *const *ppShaderResourceViews) override {
    SetShaderResource<PipelineStage::Pixel>(StartSlot, NumViews, ppShaderResourceViews);
  }

  void
  STDMETHODCALLTYPE
  PSGetShaderResources(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView **ppShaderResourceViews) override {
    GetShaderResource<PipelineStage::Pixel>(StartSlot, NumViews, ppShaderResourceViews);
  }

  void
  STDMETHODCALLTYPE
  PSSetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState *const *ppSamplers) override {
    SetSamplers<PipelineStage::Pixel>(StartSlot, NumSamplers, ppSamplers);
  }

  void
  STDMETHODCALLTYPE
  PSGetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState **ppSamplers) override {

    GetSamplers<PipelineStage::Pixel>(StartSlot, NumSamplers, ppSamplers);
  }

  void
  STDMETHODCALLTYPE
  PSSetConstantBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppConstantBuffers) override {
    PSSetConstantBuffers1(StartSlot, NumBuffers, ppConstantBuffers, 0, 0);
  }

  void
  STDMETHODCALLTYPE
  PSGetConstantBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppConstantBuffers) override {
    PSGetConstantBuffers1(StartSlot, NumBuffers, ppConstantBuffers, 0, 0);
  }

  void
  STDMETHODCALLTYPE
  PSSetConstantBuffers1(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppConstantBuffers, const UINT *pFirstConstant,
      const UINT *pNumConstants
  ) override {
    SetConstantBuffer<PipelineStage::Pixel>(StartSlot, NumBuffers, ppConstantBuffers, pFirstConstant, pNumConstants);
  }

  void
  STDMETHODCALLTYPE
  PSGetConstantBuffers1(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppConstantBuffers, UINT *pFirstConstant, UINT *pNumConstants
  ) override {
    GetConstantBuffer<PipelineStage::Pixel>(StartSlot, NumBuffers, ppConstantBuffers, pFirstConstant, pNumConstants);
  }

#pragma endregion

#pragma region GeometryShader

  void
  STDMETHODCALLTYPE
  GSSetShader(ID3D11GeometryShader *pShader, ID3D11ClassInstance *const *ppClassInstances, UINT NumClassInstances)
      override {
    SetShader<PipelineStage::Geometry>(pShader, ppClassInstances, NumClassInstances);
  }

  void
  STDMETHODCALLTYPE
  GSGetShader(ID3D11GeometryShader **ppGeometryShader, ID3D11ClassInstance **ppClassInstances, UINT *pNumClassInstances)
      override {
    GetShader<PipelineStage::Geometry>(ppGeometryShader, ppClassInstances, pNumClassInstances);
  }

  void
  STDMETHODCALLTYPE
  GSSetConstantBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppConstantBuffers) override {
    GSSetConstantBuffers1(StartSlot, NumBuffers, ppConstantBuffers, NULL, NULL);
  }

  void
  STDMETHODCALLTYPE
  GSSetConstantBuffers1(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppConstantBuffers, const UINT *pFirstConstant,
      const UINT *pNumConstants
  ) override {
    SetConstantBuffer<PipelineStage::Geometry>(StartSlot, NumBuffers, ppConstantBuffers, pFirstConstant, pNumConstants);
  }

  void
  STDMETHODCALLTYPE
  GSGetConstantBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppConstantBuffers) override {
    GSGetConstantBuffers1(StartSlot, NumBuffers, ppConstantBuffers, NULL, NULL);
  }

  void
  STDMETHODCALLTYPE
  GSGetConstantBuffers1(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppConstantBuffers, UINT *pFirstConstant, UINT *pNumConstants
  ) override {
    GetConstantBuffer<PipelineStage::Geometry>(StartSlot, NumBuffers, ppConstantBuffers, pFirstConstant, pNumConstants);
  }

  void
  STDMETHODCALLTYPE
  GSSetShaderResources(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView *const *ppShaderResourceViews) override {
    SetShaderResource<PipelineStage::Geometry>(StartSlot, NumViews, ppShaderResourceViews);
  }

  void
  STDMETHODCALLTYPE
  GSGetShaderResources(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView **ppShaderResourceViews) override {
    GetShaderResource<PipelineStage::Geometry>(StartSlot, NumViews, ppShaderResourceViews);
  }

  void
  STDMETHODCALLTYPE
  GSSetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState *const *ppSamplers) override {
    SetSamplers<PipelineStage::Geometry>(StartSlot, NumSamplers, ppSamplers);
  }

  void
  STDMETHODCALLTYPE
  GSGetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState **ppSamplers) override {
    GetSamplers<PipelineStage::Geometry>(StartSlot, NumSamplers, ppSamplers);
  }

  bool
  ValidateMultiSOTargets(UINT NumBuffers, ID3D11Buffer *const *ppSOTargets) {
    for (unsigned i = 0; i < NumBuffers; i++) {
      if (auto buffer = ppSOTargets[i]) {
        for (unsigned j = 0; j < i; j++) {
          if (buffer == ppSOTargets[j])
            return false;
        }
      }
    }
    return true;
  }

  template <typename TView>
  void
  SOResolveSRVHazard(TView *pOutputView) {
    // well, they do the same thing
    OMResolveSRVHazard<TView>(pOutputView);
  }

  void
  STDMETHODCALLTYPE
  SOSetTargets(UINT NumBuffers, ID3D11Buffer *const *ppSOTargets, const UINT *pOffsets) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (!ValidateMultiSOTargets(NumBuffers, ppSOTargets))
      return;

    for (unsigned slot = 0; slot < D3D11_SO_BUFFER_SLOT_COUNT; slot++) {
      auto pBuffer = slot < NumBuffers ? GetResourceCommon(ppSOTargets[slot]) : nullptr;
      if (pBuffer && (pBuffer->bindFlags() & D3D11_BIND_STREAM_OUTPUT)) {
        bool replaced = false;
        auto &entry = state_.StreamOutput.Targets.bind(slot, {pBuffer}, replaced);
        if (!replaced) {
          auto offset = pOffsets ? (pOffsets[slot] == ~0u ? entry.Offset : pOffsets[slot]) : 0u;
          pBuffer->buffer()->setStreamOutputOffset(offset);
          if (offset != entry.Offset) {
            state_.StreamOutput.Targets.set_dirty(slot);
            entry.Offset = offset;
            EmitST([=, buffer = pBuffer->buffer()](ArgumentEncodingContext &enc) mutable {
              enc.bindStreamOutputBufferOffset(slot, offset);
            });
          }
          continue;
        }
        entry.Buffer = pBuffer;
        entry.Offset = pOffsets ? (pOffsets[slot] == ~0u ? pBuffer->buffer()->streamOutputOffset() : pOffsets[slot]) : 0u;
        pBuffer->buffer()->setStreamOutputOffset(entry.Offset);
        SOResolveSRVHazard(pBuffer);
        ResolveIAHazard(pBuffer);
        /**
         * We should also unbind output of hazard, but
         * - `ValidateMultiSOTargets` checks all SO hazard-free
         * - UAV resource cannot be SO at the same time
         * - DSV can't even be a buffer
         * - RTV is questionable: we don't support buffer-backed RTV at the moment
         */
        EmitST([=, buffer = pBuffer->buffer()](ArgumentEncodingContext &enc) mutable {
          enc.bindStreamOutputBuffer(slot, entry.Offset, forward_rc(buffer), {});
        });
      } else {
        state_.StreamOutput.Targets.unbind(slot);
        EmitST([=](ArgumentEncodingContext &enc) mutable {
          enc.bindStreamOutputBuffer(slot, 0, {}, {});
        });
      }
    }
  }

  void
  STDMETHODCALLTYPE
  SOGetTargets(UINT NumBuffers, ID3D11Buffer **ppSOTargets) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (!ppSOTargets)
      return;
    for (unsigned i = 0; i < std::min<uint32_t>(D3D11_SO_BUFFER_SLOT_COUNT, NumBuffers); i++) {
      if (state_.StreamOutput.Targets.test_bound(i)) {
        state_.StreamOutput.Targets[i].Buffer->QueryInterface(IID_PPV_ARGS(&ppSOTargets[i]));
      } else {
        ppSOTargets[i] = nullptr;
      }
    }
  }

  void SOGetTargetsWithOffsets(UINT NumBuffers, REFIID riid, void **ppSOTargets,
                               UINT *pOffsets) override {
    std::lock_guard<mutex_t> lock(mutex);

    for (unsigned i = 0; i < std::min<uint32_t>(D3D11_SO_BUFFER_SLOT_COUNT, NumBuffers); i++) {
      if (state_.StreamOutput.Targets.test_bound(i)) {
        if (ppSOTargets)
          state_.StreamOutput.Targets[i].Buffer->QueryInterface(riid, &ppSOTargets[i]);
        if (pOffsets)
          pOffsets[i] = state_.StreamOutput.Targets[i].Offset;
      } else {
        if (ppSOTargets)
          ppSOTargets[i] = nullptr;
        if (pOffsets)
          pOffsets[i] = 0;
      }
    }
  }

#pragma endregion

#pragma region HullShader

  void
  STDMETHODCALLTYPE
  HSGetShaderResources(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView **ppShaderResourceViews) override {
    GetShaderResource<PipelineStage::Hull>(StartSlot, NumViews, ppShaderResourceViews);
  }

  void
  STDMETHODCALLTYPE
  HSGetShader(ID3D11HullShader **ppHullShader, ID3D11ClassInstance **ppClassInstances, UINT *pNumClassInstances)
      override {
    GetShader<PipelineStage::Hull>(ppHullShader, ppClassInstances, pNumClassInstances);
  }

  void
  STDMETHODCALLTYPE
  HSGetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState **ppSamplers) override {
    GetSamplers<PipelineStage::Hull>(StartSlot, NumSamplers, ppSamplers);
  }

  void
  STDMETHODCALLTYPE
  HSGetConstantBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppConstantBuffers) override {
    HSGetConstantBuffers1(StartSlot, NumBuffers, ppConstantBuffers, NULL, NULL);
  }

  void
  STDMETHODCALLTYPE
  HSSetShaderResources(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView *const *ppShaderResourceViews) override {
    SetShaderResource<PipelineStage::Hull>(StartSlot, NumViews, ppShaderResourceViews);
  }

  void
  STDMETHODCALLTYPE
  HSSetShader(ID3D11HullShader *pHullShader, ID3D11ClassInstance *const *ppClassInstances, UINT NumClassInstances)
      override {
    SetShader<PipelineStage::Hull>(pHullShader, ppClassInstances, NumClassInstances);
  }

  void
  STDMETHODCALLTYPE
  HSSetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState *const *ppSamplers) override {
    SetSamplers<PipelineStage::Hull>(StartSlot, NumSamplers, ppSamplers);
  }

  void
  STDMETHODCALLTYPE
  HSSetConstantBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppConstantBuffers) override {
    HSSetConstantBuffers1(StartSlot, NumBuffers, ppConstantBuffers, NULL, NULL);
  }

  void
  STDMETHODCALLTYPE
  HSSetConstantBuffers1(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppConstantBuffers, const UINT *pFirstConstant,
      const UINT *pNumConstants
  ) override {
    SetConstantBuffer<PipelineStage::Hull>(StartSlot, NumBuffers, ppConstantBuffers, pFirstConstant, pNumConstants);
  }

  void
  STDMETHODCALLTYPE
  HSGetConstantBuffers1(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppConstantBuffers, UINT *pFirstConstant, UINT *pNumConstants
  ) override {
    GetConstantBuffer<PipelineStage::Hull>(StartSlot, NumBuffers, ppConstantBuffers, pFirstConstant, pNumConstants);
  }

#pragma endregion

#pragma region DomainShader

  void
  STDMETHODCALLTYPE
  DSSetShaderResources(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView *const *ppShaderResourceViews) override {
    SetShaderResource<PipelineStage::Domain>(StartSlot, NumViews, ppShaderResourceViews);
  }

  void
  STDMETHODCALLTYPE
  DSGetShaderResources(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView **ppShaderResourceViews) override {
    GetShaderResource<PipelineStage::Domain>(StartSlot, NumViews, ppShaderResourceViews);
  }

  void
  STDMETHODCALLTYPE
  DSSetShader(ID3D11DomainShader *pDomainShader, ID3D11ClassInstance *const *ppClassInstances, UINT NumClassInstances)
      override {
    SetShader<PipelineStage::Domain, ID3D11DomainShader>(pDomainShader, ppClassInstances, NumClassInstances);
  }

  void
  STDMETHODCALLTYPE
  DSGetShader(ID3D11DomainShader **ppDomainShader, ID3D11ClassInstance **ppClassInstances, UINT *pNumClassInstances)
      override {
    GetShader<PipelineStage::Domain, ID3D11DomainShader>(ppDomainShader, ppClassInstances, pNumClassInstances);
  }

  void
  STDMETHODCALLTYPE
  DSGetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState **ppSamplers) override {
    GetSamplers<PipelineStage::Domain>(StartSlot, NumSamplers, ppSamplers);
  }

  void
  STDMETHODCALLTYPE
  DSSetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState *const *ppSamplers) override {
    SetSamplers<PipelineStage::Domain>(StartSlot, NumSamplers, ppSamplers);
  }

  void
  STDMETHODCALLTYPE
  DSSetConstantBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppConstantBuffers) override {
    return DSSetConstantBuffers1(StartSlot, NumBuffers, ppConstantBuffers, NULL, NULL);
  }

  void
  STDMETHODCALLTYPE
  DSSetConstantBuffers1(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppConstantBuffers, const UINT *pFirstConstant,
      const UINT *pNumConstants
  ) override {
    SetConstantBuffer<PipelineStage::Domain>(StartSlot, NumBuffers, ppConstantBuffers, pFirstConstant, pNumConstants);
  }

  void
  STDMETHODCALLTYPE
  DSGetConstantBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppConstantBuffers) override {
    UINT *pFirstConstant = 0, *pNumConstants = 0;
    return DSGetConstantBuffers1(StartSlot, NumBuffers, ppConstantBuffers, pFirstConstant, pNumConstants);
  }

  void
  STDMETHODCALLTYPE
  DSGetConstantBuffers1(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppConstantBuffers, UINT *pFirstConstant, UINT *pNumConstants
  ) override {
    GetConstantBuffer<PipelineStage::Domain>(StartSlot, NumBuffers, ppConstantBuffers, pFirstConstant, pNumConstants);
  }

#pragma endregion

#pragma region ComputeShader

  void
  STDMETHODCALLTYPE
  CSGetShaderResources(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView **ppShaderResourceViews) override {
    GetShaderResource<PipelineStage::Compute>(StartSlot, NumViews, ppShaderResourceViews);
  }

  void
  STDMETHODCALLTYPE
  CSSetShaderResources(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView *const *ppShaderResourceViews) override {
    SetShaderResource<PipelineStage::Compute>(StartSlot, NumViews, ppShaderResourceViews);
  }

  void
  STDMETHODCALLTYPE
  CSSetUnorderedAccessViews(
      UINT StartSlot, UINT NumUAVs, ID3D11UnorderedAccessView *const *ppUnorderedAccessViews,
      const UINT *pUAVInitialCounts
  ) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (StartSlot + NumUAVs > D3D11_1_UAV_SLOT_COUNT)
      return;
    if (!ValidateMultiOutput(0, nullptr, NumUAVs, ppUnorderedAccessViews))
      return;

    auto &UAVs = state_.ComputeStageUAV.UAVs;

    for (const auto &[Slot, Bound] : UAVs) {
      if (Slot >= StartSlot && Slot < (StartSlot + NumUAVs))
        continue;
      for (uint32_t i = 0; i < NumUAVs; i++) {
        auto pUAV = static_cast<D3D11UnorderedAccessView *>(ppUnorderedAccessViews[i]);
        if (CheckOverlap(Bound.View.ptr(), pUAV) && UAVs.unbind(Slot)) {
          EmitST([=](ArgumentEncodingContext &enc) {
            enc.bindOutputBuffer<PipelineStage::Compute>(Slot, {}, 0, {}, {});
          });
        }
      }
    }

    for (unsigned Slot = StartSlot; Slot < StartSlot + NumUAVs; Slot++) {
      auto pUAV = static_cast<D3D11UnorderedAccessView *>(ppUnorderedAccessViews[Slot - StartSlot]);
      auto InitialCount = pUAVInitialCounts ? pUAVInitialCounts[Slot - StartSlot] : ~0u;
      if (pUAV) {
        bool replaced = false;
        auto &entry = UAVs.bind(Slot, {pUAV}, replaced);
        if (InitialCount != ~0u) {
          UpdateUAVCounter(pUAV, InitialCount);
        }
        if (!replaced) {
          if (InitialCount != ~0u && pUAV->hasCounter()) {
            UAVs.set_dirty(Slot);
            EmitBindUnorderedAccessView<PipelineStage::Compute>(Slot, pUAV);
          }
          continue;
        }
        entry.View = pUAV;
        EmitBindUnorderedAccessView<PipelineStage::Compute>(Slot, pUAV);
        ResolveSRVHazard<PipelineStage::Compute>(pUAV);
      } else {
        if (UAVs.unbind(Slot)) {
          EmitST([=](ArgumentEncodingContext &enc) {
            enc.bindOutputBuffer<PipelineStage::Compute>(Slot, {}, 0, {}, {});
          });
        }
      }
    }
  }

  void
  STDMETHODCALLTYPE
  CSGetUnorderedAccessViews(UINT StartSlot, UINT NumUAVs, ID3D11UnorderedAccessView **ppUnorderedAccessViews) override {
    std::lock_guard<mutex_t> lock(mutex);

    for (auto i = 0u; i < NumUAVs; i++) {
      if (state_.ComputeStageUAV.UAVs.test_bound(StartSlot + i)) {
        state_.ComputeStageUAV.UAVs[StartSlot + i].View->QueryInterface(
            IID_PPV_ARGS(&ppUnorderedAccessViews[i])
        );
      } else {
        ppUnorderedAccessViews[i] = nullptr;
      }
    }
  }

  void
  STDMETHODCALLTYPE
  CSSetShader(ID3D11ComputeShader *pComputeShader, ID3D11ClassInstance *const *ppClassInstances, UINT NumClassInstances)
      override {
    SetShader<PipelineStage::Compute>(pComputeShader, ppClassInstances, NumClassInstances);
  }

  void
  STDMETHODCALLTYPE
  CSGetShader(ID3D11ComputeShader **ppComputeShader, ID3D11ClassInstance **ppClassInstances, UINT *pNumClassInstances)
      override {
    GetShader<PipelineStage::Compute>(ppComputeShader, ppClassInstances, pNumClassInstances);
  }

  void
  STDMETHODCALLTYPE
  CSSetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState *const *ppSamplers) override {
    SetSamplers<PipelineStage::Compute>(StartSlot, NumSamplers, ppSamplers);
  }

  void
  STDMETHODCALLTYPE
  CSGetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState **ppSamplers) override {
    GetSamplers<PipelineStage::Compute>(StartSlot, NumSamplers, ppSamplers);
  }

  void
  STDMETHODCALLTYPE
  CSSetConstantBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppConstantBuffers) override {
    CSSetConstantBuffers1(StartSlot, NumBuffers, ppConstantBuffers, NULL, NULL);
  }

  void
  STDMETHODCALLTYPE
  CSGetConstantBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppConstantBuffers) override {
    CSGetConstantBuffers1(StartSlot, NumBuffers, ppConstantBuffers, NULL, NULL);
  }

  void
  STDMETHODCALLTYPE
  CSSetConstantBuffers1(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppConstantBuffers, const UINT *pFirstConstant,
      const UINT *pNumConstants
  ) override {
    SetConstantBuffer<PipelineStage::Compute>(StartSlot, NumBuffers, ppConstantBuffers, pFirstConstant, pNumConstants);
  }

  void
  STDMETHODCALLTYPE
  CSGetConstantBuffers1(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppConstantBuffers, UINT *pFirstConstant, UINT *pNumConstants
  ) override {
    GetConstantBuffer<PipelineStage::Compute>(StartSlot, NumBuffers, ppConstantBuffers, pFirstConstant, pNumConstants);
  }

#pragma endregion

#pragma region OutputMerger

  void
  STDMETHODCALLTYPE
  OMSetRenderTargets(
      UINT NumViews, ID3D11RenderTargetView *const *ppRenderTargetViews, ID3D11DepthStencilView *pDepthStencilView
  ) override {
    OMSetRenderTargetsAndUnorderedAccessViews(
        NumViews, ppRenderTargetViews, pDepthStencilView, NumViews, 0, NULL, NULL
    );
  }

  void
  STDMETHODCALLTYPE
  OMGetRenderTargets(
      UINT NumViews, ID3D11RenderTargetView **ppRenderTargetViews, ID3D11DepthStencilView **ppDepthStencilView
  ) override {
    OMGetRenderTargetsAndUnorderedAccessViews(NumViews, ppRenderTargetViews, ppDepthStencilView, 0, 0, NULL);
  }

  bool
  ValidateSetRenderTargets(
      UINT NumRTVs, ID3D11RenderTargetView *const *ppRenderTargetViews, ID3D11DepthStencilView *pDepthStencilView
  ) {
    const MTL_RENDER_PASS_ATTACHMENT_DESC *ref = nullptr;

    auto dsv = static_cast<D3D11DepthStencilView *>(pDepthStencilView);
    UINT render_target_array_length = 0, sample_count = 1, width = 0, height = 0;

    if (dsv) {
      ref = &dsv->description();
      render_target_array_length = ref->RenderTargetArrayLength;
      sample_count = ref->SampleCount;
      width = ref->Width;
      height = ref->Height;
    }

    for (unsigned i = 0; i < NumRTVs; i++) {
      auto rtv = static_cast<D3D11RenderTargetView *>(ppRenderTargetViews[i]);
      if (rtv) {
        // TODO: render target type should be checked as well
        if (ref) {
          auto &props = rtv->description();
          if (props.SampleCount != sample_count)
            return false;
          if (props.RenderTargetArrayLength != render_target_array_length) {
            // array length can be different only if either is 0 or 1
            if (std::max(props.RenderTargetArrayLength, render_target_array_length) != 1)
              return false;
          }
          // TODO: check all RTVs have the same size
          if (width < props.Width || height < props.Height)
            return false;
          // render_target_array_length will be 1 only if all render targets are array
          render_target_array_length = std::min(render_target_array_length, props.RenderTargetArrayLength);
          width = std::min(width, props.Width);
          height = std::min(height, props.Height);
        } else {
          ref = &rtv->description();
          render_target_array_length = ref->RenderTargetArrayLength;
          sample_count = ref->SampleCount;
          width = ref->Width;
          height = ref->Height;
        }
      }
    }

    state_.OutputMerger.SampleCount = sample_count;
    state_.OutputMerger.ArrayLength = render_target_array_length;
    state_.OutputMerger.RenderTargetWidth = width;
    state_.OutputMerger.RenderTargetHeight = height;

    return true;
  };

  bool
  ValidateMultiOutput(
      UINT NumRTVs, ID3D11RenderTargetView *const *ppRTVs, UINT NumUAVs, ID3D11UnorderedAccessView *const *ppUAVs
  ) {
    if (NumRTVs == D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL)
      NumRTVs = 0;
    if (NumUAVs == D3D11_KEEP_UNORDERED_ACCESS_VIEWS)
      NumUAVs = 0;

    for (unsigned i = 0; i < NumRTVs; i++) {
      if (auto pRTV = static_cast<D3D11RenderTargetView *>(ppRTVs[i])) {
        for (unsigned j = 0; j < i; j++) {
          if (CheckOverlap(pRTV, static_cast<D3D11RenderTargetView *>(ppRTVs[j])))
            return false;
        }
        if (pRTV->bindFlags() & D3D11_BIND_UNORDERED_ACCESS) {
          for (uint32_t j = 0; j < NumUAVs; j++) {
            if (CheckOverlap(pRTV, static_cast<D3D11UnorderedAccessView *>(ppUAVs[j])))
              return false;
          }
        }
      }
    }

    for (unsigned i = 0; i < NumUAVs; i++) {
      if (auto pUAV = static_cast<D3D11UnorderedAccessView *>(ppUAVs[i])) {
        for (uint32_t j = 0; j < i; j++) {
          if (CheckOverlap(pUAV, static_cast<D3D11UnorderedAccessView *>(ppUAVs[j])))
            return false;
        }
      }
    }

    return true;
  }

  /**
  Resolve hazards when OM UAV is updated while RTV is kept
  Unbound RTV if a subresource conflict
  No DSV check as DSV^UAV = 1
  */
  bool
  OMResolveRTVHazard(D3D11UnorderedAccessView *pUAV) {
    if (!pUAV || (pUAV->bindFlags() & D3D11_BIND_RENDER_TARGET) == 0)
      return false;

    bool hazard = false;

    for (unsigned slot = 0; slot < state_.OutputMerger.NumRTVs; slot++) {
      if (CheckOverlap(state_.OutputMerger.RTVs[slot].ptr(), pUAV)) {
        state_.OutputMerger.RTVs[slot] = nullptr;
        hazard = true;
      }
    }

    return hazard;
  }

  /**
  Resolve hazards when OM RTVs are updated while UAVs are kept: a UAV goes if the render targets take its slot, a null
  one too, or if it shares a subresource with one of them. No DSV check as DSV^UAV = 1
  */
  bool
  OMResolveUAVHazard() {
    bool hazard = false;
    auto &UAVs = state_.OutputMerger.UAVs;

    for (const auto &[Slot, Bound] : UAVs) {
      bool conflict = Slot < state_.OutputMerger.NumRTVs;
      for (unsigned i = 0; i < state_.OutputMerger.NumRTVs; i++)
        conflict |= CheckOverlap(state_.OutputMerger.RTVs[i].ptr(), Bound.View.ptr());
      if (conflict && UAVs.unbind(Slot)) {
        EmitST([=, Slot = Slot](ArgumentEncodingContext &enc) {
          enc.bindOutputBuffer<PipelineStage::Pixel>(Slot, {}, 0, {}, {});
        });
        hazard = true;
      }
    }

    return hazard;
  }

  template <PipelineStage Stage, typename TViewOrBuffer>
  bool
  ResolveSRVHazard(TViewOrBuffer *pViewOrBuffer) {
    if (!pViewOrBuffer || (pViewOrBuffer->bindFlags() & D3D11_BIND_SHADER_RESOURCE) == 0)
      return false;

    bool hazard = false;

    auto &SRVs = state_.ShaderStages[Stage].SRVs;

    for (auto it = SRVs.hazard_begin(); it != SRVs.hazard_end(); it++) {
      const auto & [Slot, Bound] = *it;
      if (CheckOverlap(Bound.SRV.ptr(), pViewOrBuffer)) {
        if (SRVs.unbind(Slot)) {
          EmitST([=](ArgumentEncodingContext& enc) {
            enc.bindBuffer<Stage>(Slot, {}, 0, {});
          });
        }
        hazard = true;
      }
    }

    return hazard;
  }

  template <typename TViewOrBuffer>
  bool
  ResolveIAHazard(TViewOrBuffer *pViewOrBuffer) {
    if (!pViewOrBuffer)
      return false;

    bool hazard = false;

    if (pViewOrBuffer->bindFlags() & D3D11_BIND_INDEX_BUFFER) {
      if (CheckOverlap(state_.InputAssembler.IndexBuffer.ptr(), pViewOrBuffer)) {
        state_.InputAssembler.IndexBuffer = nullptr;
        state_.InputAssembler.IndexBufferFormat = DXGI_FORMAT_UNKNOWN;
        state_.InputAssembler.IndexBufferOffset = 0;
        EmitST([](ArgumentEncodingContext &enc) { enc.bindIndexBuffer({}); });
        hazard = true;
      }
    }

    if (pViewOrBuffer->bindFlags() & D3D11_BIND_VERTEX_BUFFER) {
      for (auto it = state_.InputAssembler.VertexBuffers.hazard_begin();
           it != state_.InputAssembler.VertexBuffers.hazard_end(); it++) {
        const auto &[Slot, Bound] = *it;
        if (CheckOverlap(Bound.Buffer.ptr(), pViewOrBuffer)) {
          if (state_.InputAssembler.VertexBuffers.unbind(Slot)) {
            EmitST([=](ArgumentEncodingContext &enc) { enc.bindVertexBuffer(Slot, 0, 0, {}); });
          }
          hazard = true;
        }
      }
    }

    return hazard;
  }

  template <typename TView>
  void
  OMResolveSRVHazard(TView *pOutputView) {
    // FIXME: should compute stage be resolved?
    ResolveSRVHazard<PipelineStage::Vertex>(pOutputView);
    ResolveSRVHazard<PipelineStage::Domain>(pOutputView);
    ResolveSRVHazard<PipelineStage::Hull>(pOutputView);
    ResolveSRVHazard<PipelineStage::Geometry>(pOutputView);
    ResolveSRVHazard<PipelineStage::Pixel>(pOutputView);
  }

  void
  STDMETHODCALLTYPE
  OMSetRenderTargetsAndUnorderedAccessViews(
      UINT NumRTVs, ID3D11RenderTargetView *const *ppRenderTargetViews, ID3D11DepthStencilView *pDepthStencilView,
      UINT UAVStartSlot, UINT NumUAVs, ID3D11UnorderedAccessView *const *ppUnorderedAccessViews,
      const UINT *pUAVInitialCounts
  ) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (!ValidateMultiOutput(NumRTVs, ppRenderTargetViews, NumUAVs, ppUnorderedAccessViews))
      return;

    bool should_invalidate_pass = false;

    if (NumRTVs != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL) {
      if (!ValidateSetRenderTargets(NumRTVs, ppRenderTargetViews, pDepthStencilView)) {
        WARN("OMSetRenderTargets: invalid render targets");
        return;
      }
      auto &BoundRTVs = state_.OutputMerger.RTVs;
      constexpr unsigned RTVSlotCount = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
      for (unsigned rtv_index = 0; rtv_index < RTVSlotCount; rtv_index++) {
        if (rtv_index < NumRTVs && ppRenderTargetViews[rtv_index]) {
          auto rtv = static_cast<D3D11RenderTargetView *>(ppRenderTargetViews[rtv_index]);
          if (BoundRTVs[rtv_index].ptr() == rtv)
            continue;
          BoundRTVs[rtv_index] = rtv;
          should_invalidate_pass = true;
          OMResolveSRVHazard(rtv);
        } else {
          if (BoundRTVs[rtv_index]) {
            should_invalidate_pass = true;
          }
          BoundRTVs[rtv_index] = nullptr;
        }
      }
      state_.OutputMerger.NumRTVs = NumRTVs;

      if (auto dsv = static_cast<D3D11DepthStencilView *>(pDepthStencilView)) {
        if (state_.OutputMerger.DSV.ptr() != dsv) {
          state_.OutputMerger.DSV = dsv;
          should_invalidate_pass = true;
          OMResolveSRVHazard(dsv);
        }
      } else {
        if (state_.OutputMerger.DSV) {
          should_invalidate_pass = true;
        }
        state_.OutputMerger.DSV = nullptr;
      }
    }

    if (NumUAVs != D3D11_KEEP_UNORDERED_ACCESS_VIEWS) {
      auto MinUAV = NumUAVs ? UAVStartSlot : D3D11_1_UAV_SLOT_COUNT;
      auto MaxUAV = NumUAVs ? UAVStartSlot + NumUAVs : 0u;
      auto OldMinUAV = std::exchange(state_.OutputMerger.MinUAVBinding, MinUAV);
      auto OldMaxUAV = std::exchange(state_.OutputMerger.MaxUAVBinding, MaxUAV);
      auto &UAVs = state_.OutputMerger.UAVs;
      for (unsigned Slot = std::min(MinUAV, OldMinUAV); Slot < std::max(MaxUAV, OldMaxUAV); Slot++) {
        D3D11UnorderedAccessView *pUAV = nullptr;
        UINT InitialCount = ~0u;
        if (Slot >= UAVStartSlot && Slot < UAVStartSlot + NumUAVs) {
          pUAV = static_cast<D3D11UnorderedAccessView *>(ppUnorderedAccessViews[Slot - UAVStartSlot]);
          InitialCount = pUAVInitialCounts ? pUAVInitialCounts[Slot - UAVStartSlot] : ~0u;
        }
        if (pUAV) {
          bool replaced = false;
          auto &entry = UAVs.bind(Slot, {pUAV}, replaced);
          if (InitialCount != ~0u) {
            UpdateUAVCounter(pUAV, InitialCount);
          }
          if (!replaced) {
            if (InitialCount != ~0u && pUAV->hasCounter()) {
              MarkOutputMergerUAVSlotDirty(Slot);
              EmitBindUnorderedAccessView<PipelineStage::Pixel>(Slot, pUAV);
            }
            continue;
          }
          entry.View = pUAV;
          MarkNonPixelUAVSlotDirty(Slot);
          EmitBindUnorderedAccessView<PipelineStage::Pixel>(Slot, pUAV);

          OMResolveSRVHazard(pUAV);
          ResolveIAHazard(pUAV);
        } else {
          if (UAVs.unbind(Slot)) {
            MarkNonPixelUAVSlotDirty(Slot);
            EmitST([=](ArgumentEncodingContext &enc) {
              enc.bindOutputBuffer<PipelineStage::Pixel>(Slot, {}, 0, {}, {});
            });
          }
        }

        // No check on SO as SO^UAV = 1

        if (NumRTVs != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL)
          should_invalidate_pass |= OMResolveRTVHazard(pUAV);
      }
    } else if (NumRTVs != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL) {
      should_invalidate_pass |= OMResolveUAVHazard();
    }

    if (should_invalidate_pass) {
      InvalidateCurrentPass();
    }
  }

  void
  STDMETHODCALLTYPE
  OMGetRenderTargetsAndUnorderedAccessViews(
      UINT NumRTVs, ID3D11RenderTargetView **ppRenderTargetViews, ID3D11DepthStencilView **ppDepthStencilView,
      UINT UAVStartSlot, UINT NumUAVs, ID3D11UnorderedAccessView **ppUnorderedAccessViews
  ) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (ppRenderTargetViews) {
      for (unsigned i = 0; i < NumRTVs; i++) {
        if (i < state_.OutputMerger.NumRTVs && state_.OutputMerger.RTVs[i]) {
          state_.OutputMerger.RTVs[i]->QueryInterface(IID_PPV_ARGS(&ppRenderTargetViews[i]));
        } else {
          ppRenderTargetViews[i] = nullptr;
        }
      }
    }
    if (ppDepthStencilView) {
      if (state_.OutputMerger.DSV) {
        state_.OutputMerger.DSV->QueryInterface(IID_PPV_ARGS(ppDepthStencilView));
      } else {
        *ppDepthStencilView = nullptr;
      }
    }
    if (ppUnorderedAccessViews) {
      for (unsigned i = 0; i < NumUAVs; i++) {
        if (state_.OutputMerger.UAVs.test_bound(i + UAVStartSlot)) {
          state_.OutputMerger.UAVs[i + UAVStartSlot].View->QueryInterface(IID_PPV_ARGS(&ppUnorderedAccessViews[i]));
        } else {
          ppUnorderedAccessViews[i] = nullptr;
        }
      }
    }
  }

  void
  STDMETHODCALLTYPE
  OMSetBlendState(ID3D11BlendState *pBlendState, const FLOAT BlendFactor[4], UINT SampleMask) override {
    std::lock_guard<mutex_t> lock(mutex);

    bool should_invalidate_pipeline = false;
    if (!optimize_state_updates_ || static_cast<ID3D11BlendState *>(state_.OutputMerger.BlendState) != pBlendState) {
      if (auto expected = com_cast<IMTLD3D11BlendState>(pBlendState)) {
        if (expected.ptr() != state_.OutputMerger.BlendState) {
          state_.OutputMerger.BlendState = expected.ptr();
          should_invalidate_pipeline = true;
        }
      } else {
        if (state_.OutputMerger.BlendState) {
          state_.OutputMerger.BlendState = nullptr;
          should_invalidate_pipeline = true;
        }
      }
    }
    if (UpdateBlendFactor(state_.OutputMerger.BlendFactor, BlendFactor, optimize_state_updates_)) {
      dirty_state.set(DirtyState::BlendFactor);
    }
    if (state_.OutputMerger.SampleMask != SampleMask) {
      state_.OutputMerger.SampleMask = SampleMask;
      should_invalidate_pipeline = true;
    }
    if (should_invalidate_pipeline) {
      InvalidateRenderPipeline();
    }
  }
  void
  STDMETHODCALLTYPE
  OMGetBlendState(ID3D11BlendState **ppBlendState, FLOAT BlendFactor[4], UINT *pSampleMask) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (ppBlendState) {
      if (state_.OutputMerger.BlendState) {
        state_.OutputMerger.BlendState->QueryInterface(IID_PPV_ARGS(ppBlendState));
      } else {
        *ppBlendState = nullptr;
      }
    }
    if (BlendFactor) {
      memcpy(BlendFactor, state_.OutputMerger.BlendFactor, sizeof(float[4]));
    }
    if (pSampleMask) {
      *pSampleMask = state_.OutputMerger.SampleMask;
    }
  }

  void
  STDMETHODCALLTYPE
  OMSetDepthStencilState(ID3D11DepthStencilState *pDepthStencilState, UINT StencilRef) override {
    std::lock_guard<mutex_t> lock(mutex);

    IMTLD3D11DepthStencilState *target = state_.OutputMerger.DepthStencilState;
    if (!optimize_state_updates_ ||
        static_cast<ID3D11DepthStencilState *>(state_.OutputMerger.DepthStencilState) != pDepthStencilState) {
      target = nullptr;
      if (auto expected = com_cast<IMTLD3D11DepthStencilState>(pDepthStencilState)) {
        target = expected.ptr();
      }
    }
    switch (UpdateDepthStencilState(
        state_.OutputMerger.DepthStencilState, state_.OutputMerger.StencilRef, target, StencilRef,
        optimize_state_updates_)) {
    case DepthStencilDirtyAction::None:
      break;
    case DepthStencilDirtyAction::DepthStencilState:
      dirty_state.set(DirtyState::DepthStencilState);
      break;
    case DepthStencilDirtyAction::StencilRefOnly:
      dirty_state.set(DirtyState::StencilRef);
      break;
    }
  }

  void
  STDMETHODCALLTYPE
  OMGetDepthStencilState(ID3D11DepthStencilState **ppDepthStencilState, UINT *pStencilRef) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (ppDepthStencilState) {
      if (state_.OutputMerger.DepthStencilState) {
        state_.OutputMerger.DepthStencilState->QueryInterface(IID_PPV_ARGS(ppDepthStencilState));
      } else {
        *ppDepthStencilState = nullptr;
      }
    }
    if (pStencilRef) {
      *pStencilRef = state_.OutputMerger.StencilRef;
    }
  }

#pragma endregion

#pragma region Rasterizer

  void
  STDMETHODCALLTYPE
  RSSetState(ID3D11RasterizerState *pRasterizerState) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (optimize_state_updates_ &&
        static_cast<ID3D11RasterizerState *>(state_.Rasterizer.RasterizerState) == pRasterizerState) {
      return;
    }
    if (pRasterizerState) {
      if (auto expected = com_cast<IMTLD3D11RasterizerState>(pRasterizerState)) {
        if (state_.Rasterizer.RasterizerState == expected.ptr())
          return;
        auto current_rs =
            state_.Rasterizer.RasterizerState ? state_.Rasterizer.RasterizerState : default_rasterizer_state;
        if (current_rs->IsScissorEnabled() != expected->IsScissorEnabled()) {
          dirty_state.set(DirtyState::Scissors);
        }
        state_.Rasterizer.RasterizerState = expected.ptr();
        dirty_state.set(DirtyState::RasterizerState);
      } else {
        ERR("RSSetState: invalid ID3D11RasterizerState object.");
      }
    } else {
      if (state_.Rasterizer.RasterizerState) {
        if (state_.Rasterizer.RasterizerState->IsScissorEnabled() != default_rasterizer_state->IsScissorEnabled()) {
          dirty_state.set(DirtyState::Scissors);
        }
      }
      state_.Rasterizer.RasterizerState = nullptr;
      dirty_state.set(DirtyState::RasterizerState);
    }
  }

  void
  STDMETHODCALLTYPE
  RSGetState(ID3D11RasterizerState **ppRasterizerState) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (ppRasterizerState) {
      if (state_.Rasterizer.RasterizerState) {
        state_.Rasterizer.RasterizerState->QueryInterface(IID_PPV_ARGS(ppRasterizerState));
      } else {
        *ppRasterizerState = NULL;
      }
    }
  }

  void
  STDMETHODCALLTYPE
  RSSetViewports(UINT NumViewports, const D3D11_VIEWPORT *pViewports) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (NumViewports > 16)
      return;
    if (state_.Rasterizer.NumViewports == NumViewports &&
        memcmp(state_.Rasterizer.viewports, pViewports, NumViewports * sizeof(D3D11_VIEWPORT)) == 0) {
      return;
    }
    bool num_viewports_changed = state_.Rasterizer.NumViewports != NumViewports;
    state_.Rasterizer.NumViewports = NumViewports;
    for (auto i = 0u; i < NumViewports; i++) {
      state_.Rasterizer.viewports[i] = pViewports[i];
    }
    dirty_state.set(DirtyState::Viewport);
    IMTLD3D11RasterizerState *current_rs =
        state_.Rasterizer.RasterizerState ? state_.Rasterizer.RasterizerState : default_rasterizer_state;
    if (!current_rs->IsScissorEnabled() &&
        (num_viewports_changed || state_.OutputMerger.RenderTargetWidth == 0)) {
      dirty_state.set(DirtyState::Scissors);
    }
  }

  void
  STDMETHODCALLTYPE
  RSGetViewports(UINT *pNumViewports, D3D11_VIEWPORT *pViewports) override {
    std::lock_guard<mutex_t> lock(mutex);

    uint32_t num_viewports_available = state_.Rasterizer.NumViewports;
    uint32_t num_viewports_requested = *pNumViewports;

    if (pViewports) {
      for (unsigned i = 0; i < num_viewports_requested; i++) {
        if (i < num_viewports_available)
          pViewports[i] = state_.Rasterizer.viewports[i];
        else
          pViewports[i] = {0, 0, 0, 0, 0, 0};
      };
      *pNumViewports = std::min(num_viewports_available, num_viewports_requested);
    } else {
      *pNumViewports = num_viewports_available;
    }
  }

  void
  STDMETHODCALLTYPE
  RSSetScissorRects(UINT NumRects, const D3D11_RECT *pRects) override {
    std::lock_guard<mutex_t> lock(mutex);

    if (NumRects > 16)
      return;
    if (state_.Rasterizer.NumScissorRects == NumRects &&
        memcmp(state_.Rasterizer.scissor_rects, pRects, NumRects * sizeof(D3D11_RECT)) == 0) {
      return;
    }
    state_.Rasterizer.NumScissorRects = NumRects;
    for (unsigned i = 0; i < NumRects; i++) {
      state_.Rasterizer.scissor_rects[i] = pRects[i];
    }
    IMTLD3D11RasterizerState *current_rs =
        state_.Rasterizer.RasterizerState ? state_.Rasterizer.RasterizerState : default_rasterizer_state;
    if (current_rs->IsScissorEnabled()) {
      dirty_state.set(DirtyState::Scissors);
      // otherwise no need to update scissor because it's either already dirty
      // or duplicates viewports
    }
  }

  void
  STDMETHODCALLTYPE
  RSGetScissorRects(UINT *pNumRects, D3D11_RECT *pRects) override {
    std::lock_guard<mutex_t> lock(mutex);

    uint32_t num_rects_available = state_.Rasterizer.NumScissorRects;
    uint32_t num_rects_requested = *pNumRects;

    if (pRects) {
      for (unsigned i = 0; i < num_rects_requested; i++) {
        if (i < num_rects_available)
          pRects[i] = state_.Rasterizer.scissor_rects[i];
        else
          pRects[i] = {0, 0, 0, 0};
      };
      *pNumRects = std::min(num_rects_available, num_rects_requested);
    } else {
      *pNumRects = num_rects_available;
    }
  }
#pragma endregion

#pragma region D3D11DeviceContext2

  HRESULT STDMETHODCALLTYPE UpdateTileMappings(
      ID3D11Resource *resource, UINT region_count, const D3D11_TILED_RESOURCE_COORDINATE *region_start_coordinates,
      const D3D11_TILE_REGION_SIZE *region_sizes, ID3D11Buffer *pool, UINT range_count, const UINT *range_flags,
      const UINT *pool_start_offsets, const UINT *range_tile_counts, UINT flags
  ) override {
    UNIMPLEMENTED("tiled resource: update mapping");
  };

  HRESULT STDMETHODCALLTYPE CopyTileMappings(
      ID3D11Resource *dst_resource, const D3D11_TILED_RESOURCE_COORDINATE *dst_start_coordinate,
      ID3D11Resource *src_resource, const D3D11_TILED_RESOURCE_COORDINATE *src_start_coordinate,
      const D3D11_TILE_REGION_SIZE *region_size, UINT flags
  ) override {
    UNIMPLEMENTED("tiled resource: copy mapping");
  };

  void STDMETHODCALLTYPE CopyTiles(
      ID3D11Resource *resource, const D3D11_TILED_RESOURCE_COORDINATE *start_coordinate,
      const D3D11_TILE_REGION_SIZE *size, ID3D11Buffer *buffer, UINT64 start_offset, UINT flags
  ) override {
    UNIMPLEMENTED("tiled resource: copy tiles");
  };

  void STDMETHODCALLTYPE UpdateTiles(
      ID3D11Resource *dst_resource, const D3D11_TILED_RESOURCE_COORDINATE *dst_start_coordinate,
      const D3D11_TILE_REGION_SIZE *dst_region_size, const void *src_data, UINT flags
  ) override {
    UNIMPLEMENTED("tiled resource: update tiles");
  };

  HRESULT STDMETHODCALLTYPE ResizeTilePool(ID3D11Buffer *pool, UINT64 size) override {
    UNIMPLEMENTED("tiled resource: resize");
  };

  void STDMETHODCALLTYPE
  TiledResourceBarrier(ID3D11DeviceChild *before_barrier, ID3D11DeviceChild *after_barrier) override {
    UNIMPLEMENTED("tiled resource: barrier");
  };

  WINBOOL STDMETHODCALLTYPE
  IsAnnotationEnabled() override {
    return annotation_.GetStatus();
  };

  void STDMETHODCALLTYPE SetMarkerInt(const WCHAR *label, int data) override {
    // no-op
  };

  void STDMETHODCALLTYPE BeginEventInt(const WCHAR *label, int data) override {
    // no-op
  };

  void STDMETHODCALLTYPE EndEvent() override {
    // no-op
  };

#pragma endregion

#pragma region 11.3

  void STDMETHODCALLTYPE
  SetHardwareProtectionState(WINBOOL enable) override {
    WARN("SetHardwareProtectionState: stub");
  }

  void STDMETHODCALLTYPE
  GetHardwareProtectionState(WINBOOL *enable) override {
    *enable = false;
    WARN("GetHardwareProtectionState: stub");
  }

#pragma endregion

#pragma region Internal

  template <CommandWithContext<ArgumentEncodingContext> cmd> void EmitST(cmd &&fn);
  template <CommandWithContext<ArgumentEncodingContext> cmd> void EmitOP(cmd &&fn);

  template <typename T> moveonly_list<T> AllocateCommandData(size_t n = 1);

  std::tuple<void *, WMT::Buffer, uint64_t> AllocateStagingBuffer(size_t size, size_t alignment);
  bool IsStagingBufferManaged() const noexcept;
  void UseCopyDestination(Rc<StagingResource> &);
  void UseCopySource(Rc<StagingResource> &);

  void DiscardDynamicBuffer(Rc<DynamicBuffer> &dynamic, ID3D11Resource *pResource, UINT bind_flag);
  std::pair<BufferAllocation *, uint32_t> TryGetDynamicBufferAllocation(Rc<DynamicBuffer> &dynamic);
  std::pair<BufferAllocation *, uint32_t>
  GetDynamicBufferAllocation(Rc<DynamicBuffer> &dynamic);

  uint64_t *allocated_encoder_argbuf_size_ = nullptr;
  std::vector<Rc<Texture>> pixel_format_view_promotions_;

  uint64_t PreAllocateArgumentBuffer(size_t size, size_t alignment) {
    assert(allocated_encoder_argbuf_size_ && "otherwise invalid call");
    std::size_t adjustment = align_forward_adjustment((void *)*allocated_encoder_argbuf_size_, alignment);
    auto aligned = *allocated_encoder_argbuf_size_ + adjustment;
    *allocated_encoder_argbuf_size_ = aligned + size;
    return aligned;
  }

  template <PipelineStage stage, PipelineKind kind>
  void
  UploadShaderStageResourceBinding() {
    auto &ShaderStage = state_.ShaderStages[stage];
    if (!ShaderStage.Shader) {
      return;
    }
    auto &UAVBindingSet = stage == PipelineStage::Compute ? state_.ComputeStageUAV.UAVs : state_.OutputMerger.UAVs;

    auto managed_shader = ShaderStage.Shader->GetManagedShader();
    if (!managed_shader) {
      return;
    }
    const MTL_SHADER_REFLECTION *reflection = &managed_shader->reflection();

    bool dirty_cbuffer = ShaderStage.ConstantBuffers.any_dirty_masked(reflection->ConstantBufferSlotMask);
    bool dirty_sampler = ShaderStage.Samplers.any_dirty_masked(reflection->SamplerSlotMask);
    bool dirty_srv = ShaderStage.SRVs.any_dirty_masked(reflection->SRVSlotMaskHi, reflection->SRVSlotMaskLo);
    bool uav_bound = UAVBindingSet.any_bound_masked(reflection->UAVSlotMask);
    bool dirty_uav = false;
    if constexpr (stage == PipelineStage::Pixel || stage == PipelineStage::Compute) {
      dirty_uav = UAVBindingSet.any_dirty_masked(reflection->UAVSlotMask);
    } else {
      dirty_uav = (non_pixel_uav_dirty_mask_[unsigned(stage)] & reflection->UAVSlotMask) != 0;
    }
    if (!optimize_state_updates_ && !dirty_uav) {
      dirty_uav = uav_bound;
    }
    if (!dirty_cbuffer && !dirty_sampler && !dirty_srv && !dirty_uav && !uav_bound)
      return;

    if (reflection->NumConstantBuffers && dirty_cbuffer) {
      auto ConstantBufferCount = reflection->NumConstantBuffers;
      auto offset = PreAllocateArgumentBuffer(ConstantBufferCount << 3, 32);
      EmitST([=, cb = managed_shader->constant_buffers_info()](ArgumentEncodingContext &enc) {
        enc.encodeConstantBuffers<stage, kind>(reflection, cb, offset);
      });
      ShaderStage.ConstantBuffers.clear_dirty_mask(reflection->ConstantBufferSlotMask);
    }

    if (reflection->NumArguments) {
      if (dirty_sampler || dirty_srv || dirty_uav) {
        auto ArgumentTableQwords = reflection->ArgumentTableQwords;
        auto offset = PreAllocateArgumentBuffer(ArgumentTableQwords << 3, 32);
        EmitST([=, arg = managed_shader->arguments_info()](ArgumentEncodingContext &enc) {
          enc.encodeShaderResources<stage, kind>(reflection, arg, offset);
        });
        ShaderStage.Samplers.clear_dirty_mask(reflection->SamplerSlotMask);
        ShaderStage.SRVs.clear_dirty_mask(reflection->SRVSlotMaskHi, reflection->SRVSlotMaskLo);
        if constexpr (stage == PipelineStage::Pixel || stage == PipelineStage::Compute) {
          UAVBindingSet.clear_dirty_mask(reflection->UAVSlotMask);
        } else {
          non_pixel_uav_dirty_mask_[unsigned(stage)] &= ~reflection->UAVSlotMask;
        }
      } else if (uav_bound) {
        EmitST([reflection, arg = managed_shader->arguments_info()](ArgumentEncodingContext &enc) {
          enc.trackShaderUAVs<stage>(reflection, arg);
        });
      }
    }
  }

  void
  UpdateVertexBuffer() {
    if (!state_.InputAssembler.InputLayout)
      return;

    uint32_t slot_mask = state_.InputAssembler.InputLayout->GetManagedInputLayout()->input_slot_mask();
    if (slot_mask == 0) // effectively empty input layout
      return;

    auto &VertexBuffers = state_.InputAssembler.VertexBuffers;
    if (!VertexBuffers.any_dirty_masked((uint64_t)slot_mask))
      return;

    uint32_t num_slots = __builtin_popcount(slot_mask);
    auto offset = PreAllocateArgumentBuffer(16 * num_slots, 32);

    if (cmdbuf_state == CommandBufferState::TessellationRenderPipelineReady) {
      EmitST([=](ArgumentEncodingContext &enc) { enc.encodeVertexBuffers<PipelineKind::Tessellation>(slot_mask, offset); });
    }
    if (cmdbuf_state == CommandBufferState::GeometryRenderPipelineReady) {
      EmitST([=](ArgumentEncodingContext &enc) { enc.encodeVertexBuffers<PipelineKind::Geometry>(slot_mask, offset); });
    }
    if (cmdbuf_state == CommandBufferState::RenderPipelineReady) {
      EmitST([=](ArgumentEncodingContext &enc) { enc.encodeVertexBuffers<PipelineKind::Ordinary>(slot_mask, offset); });
    }

    VertexBuffers.clear_dirty_mask(slot_mask);
  }

  /**
  Valid transition:
  * -> Idle
  Idle -> RenderEncoderActive
  Idle -> ComputeEncoderActive
  Idle -> (Upload|Readback)BlitEncoderActive
  RenderEncoderActive <-> RenderPipelineReady
  ComputeEncoderActive <-> ComputePipelineReady
  */
  enum class CommandBufferState {
    Idle,
    RenderEncoderActive,
    RenderPipelineReady,
    TessellationRenderPipelineReady,
    GeometryRenderPipelineReady,
    ComputeEncoderActive,
    ComputePipelineReady,
    BlitEncoderActive,
    UpdateBlitEncoderActive,
    ReadbackBlitEncoderActive
  };

#pragma region ShaderCommon

  template <PipelineStage stage, typename IShader>
  void
  SetShader(IShader *pShader, ID3D11ClassInstance *const *ppClassInstances, UINT NumClassInstances) {
    std::lock_guard<mutex_t> lock(mutex);

    auto &ShaderStage = state_.ShaderStages[stage];

    if (optimize_state_updates_ &&
        ((pShader == nullptr && !ShaderStage.Shader) || (pShader != nullptr && ShaderStage.RawShaderPointer == pShader))) {
      if (NumClassInstances)
        ERR("Class instances not supported");
      return;
    }

    if (pShader) {
      if (auto expected = com_cast<IMTLD3D11Shader>(pShader)) {
        auto canonical = com_cast<IShader>(expected.ptr());
        ShaderStage.RawShaderPointer = (canonical.ptr() == pShader) ? pShader : nullptr;
        if (ShaderStage.Shader.ptr() == expected.ptr()) {
          return;
        }
        ShaderStage.Shader = std::move(expected);
        ShaderStage.ConstantBuffers.set_dirty();
        ShaderStage.SRVs.set_dirty();
        ShaderStage.Samplers.set_dirty();
        if constexpr (stage == PipelineStage::Compute) {
          state_.ComputeStageUAV.UAVs.set_dirty();
        } else if constexpr (stage == PipelineStage::Pixel) {
          state_.OutputMerger.UAVs.set_dirty();
        } else if (auto managed = ShaderStage.Shader->GetManagedShader();
                   managed && managed->reflection().UAVSlotMask) {
          non_pixel_uav_dirty_mask_[unsigned(stage)] = ~0ull;
        }
      } else {
        D3D11_ASSERT(0 && "unexpected shader object");
      }
    } else {
      ShaderStage.RawShaderPointer = nullptr;
      ShaderStage.Shader = nullptr;
    }

    if (NumClassInstances)
      ERR("Class instances not supported");

    if constexpr (stage == PipelineStage::Compute) {
      InvalidateComputePipeline();
    } else {
      InvalidateRenderPipeline();
    }
  }

  template <PipelineStage Type, typename IShader>
  void
  GetShader(IShader **ppShader, ID3D11ClassInstance **ppClassInstances, UINT *pNumClassInstances) {
    std::lock_guard<mutex_t> lock(mutex);

    auto &ShaderStage = state_.ShaderStages[Type];

    if (ppShader) {
      if (ShaderStage.Shader) {
        ShaderStage.Shader->QueryInterface(IID_PPV_ARGS(ppShader));
      } else {
        *ppShader = NULL;
      }
    }
    if (ppClassInstances) {
      *ppClassInstances = NULL;
    }
    if (pNumClassInstances) {
      *pNumClassInstances = 0;
    }
  }

  template <PipelineStage Stage>
  void
  SetConstantBuffer(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppConstantBuffers, const UINT *pFirstConstant,
      const UINT *pNumConstants
  ) {
    std::lock_guard<mutex_t> lock(mutex);

    auto &ShaderStage = state_.ShaderStages[Stage];

    for (unsigned slot = StartSlot; slot < StartSlot + NumBuffers; slot++) {
      auto pConstantBuffer = ppConstantBuffers[slot - StartSlot];
      if (pConstantBuffer) {
        bool replaced = false;
        auto &entry = ShaderStage.ConstantBuffers.bind(slot, {pConstantBuffer}, replaced);
        if (!replaced) {
          if (pFirstConstant &&
              pFirstConstant[slot - StartSlot] != entry.FirstConstant) {
            ShaderStage.ConstantBuffers.set_dirty(slot);
            entry.FirstConstant = pFirstConstant[slot - StartSlot];
            EmitST([=, offset = entry.FirstConstant
                                << 4](ArgumentEncodingContext &enc) mutable {
              enc.bindConstantBufferOffset<Stage>(slot, offset);
            });
          }
          if (pNumConstants && pNumConstants[slot - StartSlot] != entry.NumConstants) {
            ShaderStage.ConstantBuffers.set_dirty(slot);
            entry.NumConstants = pNumConstants[slot - StartSlot];
          }
          continue;
        }
        entry.FirstConstant = pFirstConstant ? pFirstConstant[slot - StartSlot] : 0;
        entry.Buffer = GetResourceCommon(pConstantBuffer);
        if (pNumConstants) {
          entry.NumConstants = pNumConstants[slot - StartSlot];
        } else {
          entry.NumConstants = static_cast<UINT>(entry.Buffer->buffer()->length() >> 4);
        }
        EmitST([=, buffer = entry.Buffer->buffer(), offset = entry.FirstConstant << 4](ArgumentEncodingContext &enc
             ) mutable { enc.bindConstantBuffer<Stage>(slot, offset, forward_rc(buffer)); });
      } else {
        // BIND NULL
        if (ShaderStage.ConstantBuffers.unbind(slot)) {
          EmitST([=](ArgumentEncodingContext &enc) { enc.bindConstantBuffer<Stage>(slot, 0, {}); });
        }
      }
    }
  }

  template <PipelineStage Stage>
  void
  GetConstantBuffer(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppConstantBuffers, UINT *pFirstConstant, UINT *pNumConstants
  ) {
    std::lock_guard<mutex_t> lock(mutex);

    auto &ShaderStage = state_.ShaderStages[Stage];

    for (auto i = 0u; i < NumBuffers; i++) {
      if (ShaderStage.ConstantBuffers.test_bound(StartSlot + i)) {
        auto &cb = ShaderStage.ConstantBuffers.at(StartSlot + i);
        if (ppConstantBuffers) {
          cb.Buffer->QueryInterface(IID_PPV_ARGS(&ppConstantBuffers[i]));
        }
        if (pFirstConstant) {
          pFirstConstant[i] = cb.FirstConstant;
        }
        if (pNumConstants) {
          pNumConstants[i] = cb.NumConstants;
        }
      } else {
        if (ppConstantBuffers) {
          ppConstantBuffers[i] = nullptr;
        }
      }
    }
  }

  template <PipelineStage Stage>
  bool
  ValidateSRVHazard(D3D11ShaderResourceView *pView) {
    if (pView->hazardsFree())
      return true;

    /**
    At the moment, Graphics and Compute handles hazard tracking separately
    This might be not enough per D3D11 spec
    */

    const UINT bind_flags = pView->bindFlags();

    if constexpr (Stage == PipelineStage::Compute) {
      if ((bind_flags & D3D11_BIND_UNORDERED_ACCESS) && state_.ComputeStageUAV.UAVs.any_bound()) {
        for (const auto &[Slot, Bound] : state_.ComputeStageUAV.UAVs) {
          if (CheckOverlap(Bound.View.ptr(), pView))
            return false;
        }
      }
      return true;
    } else {
      if (bind_flags & D3D11_BIND_RENDER_TARGET) {
        for (unsigned Slot = 0; Slot < state_.OutputMerger.NumRTVs; Slot++) {
          if (state_.OutputMerger.RTVs[Slot] && CheckOverlap(state_.OutputMerger.RTVs[Slot].ptr(), pView))
            return false;
        }
      }

      if ((bind_flags & D3D11_BIND_DEPTH_STENCIL) && state_.OutputMerger.DSV &&
          CheckOverlap(state_.OutputMerger.DSV.ptr(), pView))
        return false;

      if (bind_flags & D3D11_BIND_UNORDERED_ACCESS) {
        if (state_.OutputMerger.UAVs.any_bound()) {
          for (unsigned Slot = state_.OutputMerger.NumRTVs; Slot < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; Slot++) {
            if (state_.OutputMerger.UAVs.test_bound(Slot) &&
                CheckOverlap(state_.OutputMerger.UAVs[Slot].View.ptr(), pView)) {
              return false;
            }
          }
        }
      } else if (bind_flags & D3D11_BIND_STREAM_OUTPUT) {
        if (state_.StreamOutput.Targets.any_bound()) {
          for (unsigned Slot = 0; Slot < 4; Slot++) {
            if (state_.StreamOutput.Targets.test_bound(Slot) &&
                CheckOverlap(state_.StreamOutput.Targets[Slot].Buffer.ptr(), pView))
              return false;
          }
        }
      }

      return true;
    }
  }

  template <PipelineStage Stage>
  void
  SetShaderResource(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView *const *ppShaderResourceViews) {
    std::lock_guard<mutex_t> lock(mutex);


    auto &ShaderStage = state_.ShaderStages[Stage];
    for (unsigned slot = StartSlot; slot < StartSlot + NumViews; slot++) {
      auto pView = static_cast<D3D11ShaderResourceView *>(ppShaderResourceViews[slot - StartSlot]);
      if (pView && ShaderStage.SRVs.test_bound(slot) && ShaderStage.SRVs[slot].SRV == pView)
        continue;
      if (pView && ValidateSRVHazard<Stage>(pView)) {
        bool replaced = false;
        auto &entry = ShaderStage.SRVs.bind(slot, {pView}, replaced, !pView->hazardsFree());
        if (!replaced)
          continue;
        entry.SRV = pView;
        if (auto buffer = entry.SRV->buffer()) {
          EmitST([=, buffer = std::move(buffer), viewId = pView->viewId(),
                slice = pView->bufferSlice()](ArgumentEncodingContext &enc) mutable {
            enc.bindBuffer<Stage>(slot, forward_rc(buffer), viewId, slice);
          });
        } else {
          PromotePixelFormatView(pView->texturePtr());
          EmitST([=, texture = pView->texture(), viewId = pView->viewId()](ArgumentEncodingContext &enc) mutable {
            enc.bindTexture<Stage>(slot, forward_rc(texture), viewId);
          });
        }
      } else {
        // BIND NULL
        if (ShaderStage.SRVs.unbind(slot)) {
          EmitST([=](ArgumentEncodingContext& enc) {
            enc.bindBuffer<Stage>(slot, {}, 0, {});
          });
        }
      }
    }
  }

  template <PipelineStage Stage>
  void
  GetShaderResource(UINT StartSlot, UINT NumViews, ID3D11ShaderResourceView **ppShaderResourceViews) {
    std::lock_guard<mutex_t> lock(mutex);

    auto &ShaderStage = state_.ShaderStages[Stage];

    if (!ppShaderResourceViews)
      return;
    for (auto i = 0u; i < NumViews; i++) {
      if (ShaderStage.SRVs.test_bound(StartSlot + i)) {
        ShaderStage.SRVs[StartSlot + i].SRV->QueryInterface(IID_PPV_ARGS(&ppShaderResourceViews[i]));
      } else {
        ppShaderResourceViews[i] = nullptr;
      }
    }
  }

  template <PipelineStage Stage>
  void
  SetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState *const *ppSamplers) {
    std::lock_guard<mutex_t> lock(mutex);

    auto &ShaderStage = state_.ShaderStages[Stage];
    for (unsigned Slot = StartSlot; Slot < StartSlot + NumSamplers; Slot++) {
      auto pSampler = static_cast<D3D11SamplerState *>(ppSamplers[Slot - StartSlot]);
      if (pSampler) {
        bool replaced = false;
        auto &entry = ShaderStage.Samplers.bind(Slot, {pSampler}, replaced);
        if (!replaced)
          continue;
        entry.Sampler = pSampler;
        EmitST([=, sampler = pSampler->sampler()](ArgumentEncodingContext &enc) mutable {
          enc.bindSampler<Stage>(Slot, forward_rc(sampler));
        });
      } else {
        // BIND NULL
        if (ShaderStage.Samplers.unbind(Slot)) {
          EmitST([=](ArgumentEncodingContext& enc) {
            enc.bindSampler<Stage>(Slot, {});
          });
        }
      }
    }
  }

  template <PipelineStage Stage>
  void
  GetSamplers(UINT StartSlot, UINT NumSamplers, ID3D11SamplerState **ppSamplers) {
    std::lock_guard<mutex_t> lock(mutex);

    auto &ShaderStage = state_.ShaderStages[Stage];
    if (ppSamplers) {
      for (unsigned Slot = StartSlot; Slot < StartSlot + NumSamplers; Slot++) {
        if (ShaderStage.Samplers.test_bound(Slot)) {
          ShaderStage.Samplers[Slot].Sampler->QueryInterface(IID_PPV_ARGS(&ppSamplers[Slot - StartSlot]));
        } else {
          ppSamplers[Slot - StartSlot] = nullptr;
        }
      }
    }
  }

  /**
   * Emits a state command binding a UAV buffer (with counter) or texture to the encoding context.
   */
  template <PipelineStage Stage>
  void
  EmitBindUnorderedAccessView(unsigned Slot, D3D11UnorderedAccessView *pUAV) {
    if (auto buffer = pUAV->buffer()) {
      EmitST([Slot, buffer = std::move(buffer), viewId = pUAV->viewId(), counter = pUAV->counter(),
              slice = pUAV->bufferSlice()](ArgumentEncodingContext &enc) mutable {
        enc.bindOutputBuffer<Stage>(Slot, forward_rc(buffer), viewId, forward_rc(counter), slice);
      });
    } else {
      EmitST([Slot, texture = pUAV->texture(), viewId = pUAV->viewId()](ArgumentEncodingContext &enc) mutable {
        enc.bindOutputTexture<Stage>(Slot, forward_rc(texture), viewId);
      });
    }
  }

  /**
   * Marks an OM UAV slot dirty for pre-raster graphics stages independently of Pixel's clear_dirty_mask.
   */
  void
  MarkNonPixelUAVSlotDirty(unsigned slot) {
    if (slot >= D3D11_1_UAV_SLOT_COUNT)
      return;
    uint64_t bit = 1ull << slot;
    non_pixel_uav_dirty_mask_[unsigned(PipelineStage::Vertex)] |= bit;
    non_pixel_uav_dirty_mask_[unsigned(PipelineStage::Geometry)] |= bit;
    non_pixel_uav_dirty_mask_[unsigned(PipelineStage::Hull)] |= bit;
    non_pixel_uav_dirty_mask_[unsigned(PipelineStage::Domain)] |= bit;
  }

  /**
   * Marks an OM UAV slot dirty for both Pixel and pre-raster graphics stages.
   */
  void
  MarkOutputMergerUAVSlotDirty(unsigned slot) {
    state_.OutputMerger.UAVs.set_dirty(slot);
    MarkNonPixelUAVSlotDirty(slot);
  }

  void
  UpdateUAVCounter(D3D11UnorderedAccessView *uav, uint32_t value) {
    if (!uav->hasCounter())
      return;
    EmitST([counter = uav->counter(), value](ArgumentEncodingContext &enc) {
      if (!counter.ptr())
        return;
      enc.queue().counter_pool.updateCounter(counter, value);
      enc.invalidateRenderArgbufBindings();
    });
    for (const auto &[slot, bound] : state_.ComputeStageUAV.UAVs) {
      if (bound.RawPointer == uav)
        state_.ComputeStageUAV.UAVs.set_dirty(slot);
    }
    for (const auto &[slot, bound] : state_.OutputMerger.UAVs) {
      if (bound.RawPointer == uav)
        MarkOutputMergerUAVSlotDirty(slot);
    }
  }

#pragma endregion

#pragma region InputAssembler

  bool
  ValidateIAHazard(D3D11ResourceCommon *pBuffer) {
    if (pBuffer->hazardsFree())
      return true;

    /**
    At the moment, Graphics and Compute handles hazard tracking separately
    This might be not enough per D3D11 spec

    RTV and DSV unchecked because they can't be buffer
    */

    if (pBuffer->bindFlags() & D3D11_BIND_UNORDERED_ACCESS) {
      // UAV
      for (unsigned Slot = state_.OutputMerger.MinUAVBinding; Slot < state_.OutputMerger.MaxUAVBinding; Slot++) {
        if (state_.OutputMerger.UAVs.test_bound(Slot) &&
            CheckOverlap(state_.OutputMerger.UAVs[Slot].View.ptr(), pBuffer)) {
          return false;
        }
      }
    } else if (pBuffer->bindFlags() & D3D11_BIND_STREAM_OUTPUT) {
      // SO
      for (unsigned Slot = 0; Slot < 4; Slot++) {
        if (state_.StreamOutput.Targets.test_bound(Slot) &&
            CheckOverlap(state_.StreamOutput.Targets[Slot].Buffer.ptr(), pBuffer))
          return false;
      }
    }

    return true;
  }

  void
  SetVertexBuffers(
      UINT StartSlot, UINT NumBuffers, ID3D11Buffer *const *ppVertexBuffers, const UINT *pStrides, const UINT *pOffsets
  ) {
    auto &VertexBuffers = state_.InputAssembler.VertexBuffers;
    for (unsigned slot = StartSlot; slot < StartSlot + NumBuffers; slot++) {
      auto pVertexBuffer = GetResourceCommon(ppVertexBuffers[slot - StartSlot]);
      if (pVertexBuffer && (pVertexBuffer->bindFlags() & D3D11_BIND_VERTEX_BUFFER) && ValidateIAHazard(pVertexBuffer)) {
        bool replaced = false;
        auto &entry = VertexBuffers.bind(slot, {pVertexBuffer}, replaced, !pVertexBuffer->hazardsFree());
        if (!replaced) {
          if (UpdateVertexBufferBindingOffset(
                  VertexBuffers, slot, entry, pStrides ? &pStrides[slot - StartSlot] : nullptr,
                  pOffsets ? &pOffsets[slot - StartSlot] : nullptr, optimize_state_updates_)) {
            EmitST([=, offset = entry.Offset,
                  stride = entry.Stride](ArgumentEncodingContext &enc) mutable {
              enc.bindVertexBufferOffset(slot, offset, stride);
            });
          }
          continue;
        }
        if (pStrides) {
          entry.Stride = pStrides[slot - StartSlot];
        } else {
          ERR("SetVertexBuffers: stride is null");
          entry.Stride = 0;
        }
        if (pOffsets) {
          entry.Offset = pOffsets[slot - StartSlot];
        } else {
          ERR("SetVertexBuffers: offset is null");
          entry.Offset = 0;
        }
        entry.Buffer = pVertexBuffer;
          EmitST([=, buffer = entry.Buffer->buffer(), offset = entry.Offset,
                stride = entry.Stride](ArgumentEncodingContext &enc) mutable {
            enc.bindVertexBuffer(slot, offset, stride, forward_rc(buffer));
        });
      } else {
        if (VertexBuffers.unbind(slot)) {
          EmitST([=](ArgumentEncodingContext& enc) {
            enc.bindVertexBuffer(slot, 0, 0, {});
          });
        }
      }
    }
  }

  void
  GetVertexBuffers(UINT StartSlot, UINT NumBuffers, ID3D11Buffer **ppVertexBuffers, UINT *pStrides, UINT *pOffsets) {
    auto &VertexBuffers = state_.InputAssembler.VertexBuffers;
    for (unsigned i = 0; i < NumBuffers; i++) {
      if (!VertexBuffers.test_bound(i + StartSlot)) {
        if (ppVertexBuffers != NULL)
          ppVertexBuffers[i] = nullptr;
        if (pStrides != NULL)
          pStrides[i] = 0;
        if (pOffsets != NULL)
          pOffsets[i] = 0;
        continue;
      }
      auto &VertexBuffer = state_.InputAssembler.VertexBuffers[i + StartSlot];
      if (ppVertexBuffers != NULL) {
        VertexBuffer.Buffer->QueryInterface(IID_PPV_ARGS(&ppVertexBuffers[i]));
      }
      if (pStrides != NULL)
        pStrides[i] = VertexBuffer.Stride;
      if (pOffsets != NULL)
        pOffsets[i] = VertexBuffer.Offset;
    }
  }
#pragma endregion

#pragma region CopyResource

  void
  CopyBuffer(
      ID3D11Buffer *pDstResource, uint32_t DstSubresource, uint32_t DstX, uint32_t DstY, uint32_t DstZ,
      ID3D11Buffer *pSrcResource, uint32_t SrcSubresource, const D3D11_BOX *pSrcBox
  ) {
    D3D11_BUFFER_DESC dst_desc;
    D3D11_BUFFER_DESC src_desc;
    pDstResource->GetDesc(&dst_desc);
    pSrcResource->GetDesc(&src_desc);
    D3D11_ASSERT(SrcSubresource == 0);
    D3D11_ASSERT(DstSubresource == 0);
    D3D11_BOX SrcBox;
    if (pSrcBox) {
      SrcBox = *pSrcBox;
    } else {
      SrcBox.left = 0;
      SrcBox.right = src_desc.ByteWidth;
    }
    if (SrcBox.right <= SrcBox.left)
      return;
    if (auto staging_dst = GetStagingResource(pDstResource, DstSubresource)) {
      if (auto staging_src = GetStagingResource(pSrcResource, SrcSubresource)) {
        SwitchToBlitEncoder(CommandBufferState::BlitEncoderActive);
        UseCopyDestination(staging_dst);
        UseCopySource(staging_src);
        EmitOP([dst_ = std::move(staging_dst), src_ = std::move(staging_src), DstX,
                SrcX = SrcBox.left, Size = SrcBox.right - SrcBox.left](ArgumentEncodingContext& enc) {
          auto [src, src_offset] = enc.access(src_->buffer(), SrcX, Size, ResourceAccess::Read);
          auto [dst, dst_offset] = enc.access(dst_->buffer(), DstX, Size, ResourceAccess::Write);
          auto &cmd = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_buffer>();
          cmd.type = WMTBlitCommandCopyFromBufferToBuffer;
          cmd.copy_length = Size;
          cmd.src = src->buffer();
          cmd.src_offset = SrcX + src_offset;
          cmd.dst = dst->buffer();
          cmd.dst_offset = DstX + dst_offset;
        });
        promote_flush = true;
      } else if (auto src = GetResourceCommon(pSrcResource)) {
        // copy from device to staging
        SwitchToBlitEncoder(CommandBufferState::ReadbackBlitEncoderActive);
        UseCopyDestination(staging_dst);
        EmitOP([src_ = src->buffer(), dst_ = std::move(staging_dst), DstX, SrcBox](ArgumentEncodingContext &enc) {
          auto [src, src_offset] = enc.access(src_, SrcBox.left, SrcBox.right - SrcBox.left, ResourceAccess::Read);
          auto [dst, dst_offset] = enc.access(dst_->buffer(), DstX, SrcBox.right - SrcBox.left, ResourceAccess::Write);
          auto &cmd = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_buffer>();
          cmd.type = WMTBlitCommandCopyFromBufferToBuffer;
          cmd.copy_length = SrcBox.right - SrcBox.left;
          cmd.src = src->buffer();;
          cmd.src_offset = SrcBox.left + src_offset;
          cmd.dst = dst->buffer();
          cmd.dst_offset = DstX + dst_offset;
        });
        promote_flush = true;
      } else {
        UNREACHABLE
      }
    } else if (auto dst = GetResourceCommon(pDstResource)) {
      if (auto staging_src = GetStagingResource(pSrcResource, SrcSubresource)) {
        SwitchToBlitEncoder(CommandBufferState::UpdateBlitEncoderActive);
        UseCopySource(staging_src);
        EmitOP([dst_ = dst->buffer(), src_ = std::move(staging_src), DstX, SrcBox](ArgumentEncodingContext &enc) {
          auto [src, src_offset] = enc.access(src_->buffer(), SrcBox.left, SrcBox.right - SrcBox.left, ResourceAccess::Read);
          auto [dst, dst_offset] = enc.access(dst_, DstX, SrcBox.right - SrcBox.left, ResourceAccess::Write);
          auto &cmd = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_buffer>();
          cmd.type = WMTBlitCommandCopyFromBufferToBuffer;
          cmd.copy_length = SrcBox.right - SrcBox.left;
          cmd.src = src->buffer();
          cmd.src_offset = SrcBox.left + src_offset;
          cmd.dst = dst->buffer();;
          cmd.dst_offset = DstX + dst_offset;
        });
      } else if (auto src = GetResourceCommon(pSrcResource)) {
        // on-device copy
        SwitchToBlitEncoder(CommandBufferState::BlitEncoderActive);
        EmitOP([dst_ = dst->buffer(), src_ = src->buffer(), DstX,
                               SrcBox](ArgumentEncodingContext& enc) {
          auto [src, src_offset] = enc.access(src_, SrcBox.left, SrcBox.right - SrcBox.left, ResourceAccess::Read);
          auto [dst, dst_offset] = enc.access(dst_, DstX, SrcBox.right - SrcBox.left, ResourceAccess::Write);
          auto &cmd = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_buffer>();
          cmd.type = WMTBlitCommandCopyFromBufferToBuffer;
          cmd.copy_length = SrcBox.right - SrcBox.left;
          cmd.src = src->buffer();;
          cmd.src_offset = SrcBox.left + src_offset;
          cmd.dst = dst->buffer();;
          cmd.dst_offset = DstX + dst_offset;
        });
      } else {
        UNREACHABLE
      }
    } else {
      UNREACHABLE
    }
  }

  void
  CopyTexture(TextureCopyCommand &&cmd) {
    if (cmd.Invalid)
      return;
    // copies between format groups (compressed and uncompressed formats,
    // R9G9B9E5 and R32) need 10_1
    if (GetTypelessGroup(cmd.Src.Format) != GetTypelessGroup(cmd.Dst.Format) &&
        device->GetFeatureLevel() < D3D_FEATURE_LEVEL_10_1)
      return;
    if ((cmd.SrcFormat.Flag & MTL_DXGI_FORMAT_BC) != (cmd.DstFormat.Flag & MTL_DXGI_FORMAT_BC)) {
      if (cmd.SrcFormat.Flag & MTL_DXGI_FORMAT_BC) {
        return CopyTextureFromCompressed(std::move(cmd));
      } else {
        return CopyTextureToCompressed(std::move(cmd));
      }
    }
    return CopyTextureBitcast(std::move(cmd));
  }

  void
  CopyTextureBitcast(TextureCopyCommand &&cmd) {
    if (auto staging_dst = GetStagingResource(cmd.pDst, cmd.DstSubresource)) {
      if (auto staging_src = GetStagingResource(cmd.pSrc, cmd.SrcSubresource)) {
        SwitchToBlitEncoder(CommandBufferState::BlitEncoderActive);
        UseCopyDestination(staging_dst);
        UseCopySource(staging_src);
        EmitOP([dst_ = std::move(staging_dst), src_ = std::move(staging_src),
                cmd = std::move(cmd)](ArgumentEncodingContext &enc) {
          auto [src, src_sub_offset] = enc.access(src_->buffer(), 0, src_->length, ResourceAccess::Read);
          auto [dst, dst_sub_offset] = enc.access(dst_->buffer(), 0, dst_->length, ResourceAccess::Write);
          if (cmd.SrcFormat.Flag & MTL_DXGI_FORMAT_BC) {
            ERR("copy between staging BC texture");
            return;
          }
          for (unsigned offset_z = 0; offset_z < cmd.SrcSize.depth; offset_z++) {
            for (unsigned offset_y = 0; offset_y < cmd.SrcSize.height; offset_y++) {
              auto src_offset = (cmd.SrcOrigin.z + offset_z) * src_->bytesPerImage +
                                (cmd.SrcOrigin.y + offset_y) * src_->bytesPerRow +
                                cmd.SrcOrigin.x * cmd.SrcFormat.BytesPerTexel;
              auto dst_offset = (cmd.DstOrigin.z + offset_z) * dst_->bytesPerImage +
                                (cmd.DstOrigin.y + offset_y) * dst_->bytesPerRow +
                                cmd.DstOrigin.x * cmd.DstFormat.BytesPerTexel;
              auto &cmdcp = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_buffer>();
              cmdcp.type = WMTBlitCommandCopyFromBufferToBuffer;
              cmdcp.copy_length = cmd.SrcSize.width * cmd.DstFormat.BytesPerTexel;
              cmdcp.src = src->buffer();
              cmdcp.src_offset = src_sub_offset + src_offset;
              cmdcp.dst = dst->buffer();
              cmdcp.dst_offset = dst_sub_offset + dst_offset;
            }
          }
        });
        promote_flush = true;
      } else if (auto src = GetTexture(cmd.pSrc)) {
        if (cmd.DstFormat.Flag & MTL_DXGI_FORMAT_EMULATED_LINEAR_DEPTH_STENCIL) {
          InvalidateCurrentPass(true);
          UseCopyDestination(staging_dst);
          EmitOP([src_ = std::move(src), dst_ = std::move(staging_dst),
                  cmd = std::move(cmd)](ArgumentEncodingContext &enc) {
            enc.blit_depth_stencil_cmd.copyFromTexture(
                src_, cmd.Src.MipLevel, cmd.Src.ArraySlice, dst_->buffer(), 0, dst_->length, dst_->bytesPerRow,
                dst_->bytesPerImage, cmd.DstFormat.Flag & MTL_DXGI_FORMAT_EMULATED_D24
            );
          });
          promote_flush = true;
          return;
        }
        SwitchToBlitEncoder(CommandBufferState::ReadbackBlitEncoderActive);
        UseCopyDestination(staging_dst);
        EmitOP([src_ = std::move(src), dst_ = std::move(staging_dst),
              cmd = std::move(cmd)](ArgumentEncodingContext &enc) {
          auto src = enc.access(src_, cmd.Src.MipLevel, cmd.Src.ArraySlice, ResourceAccess::Read);
          auto [dst, dst_offset] = enc.access(dst_->buffer(), 0, dst_->length, ResourceAccess::Write);
          auto offset = cmd.DstOrigin.z * dst_->bytesPerImage + cmd.DstOrigin.y * dst_->bytesPerRow +
                        cmd.DstOrigin.x * cmd.DstFormat.BytesPerTexel;
          auto &cmd_cpbuf = enc.encodeBlitCommand<wmtcmd_blit_copy_from_texture_to_buffer>();
          cmd_cpbuf.type = WMTBlitCommandCopyFromTextureToBuffer;
          cmd_cpbuf.src = src;
          cmd_cpbuf.slice = cmd.Src.ArraySlice;
          cmd_cpbuf.level = cmd.Src.MipLevel;
          cmd_cpbuf.origin = cmd.SrcOrigin;
          cmd_cpbuf.size = cmd.SrcSize;
          cmd_cpbuf.dst = dst->buffer();
          cmd_cpbuf.offset = offset + dst_offset;
          cmd_cpbuf.bytes_per_row = dst_->bytesPerRow;
          cmd_cpbuf.bytes_per_image = dst_->bytesPerImage;
        });
        promote_flush = true;
      } else {
        UNREACHABLE
      }
    } else if (auto dst = GetTexture(cmd.pDst)) {
      if (auto staging_src = GetStagingResource(cmd.pSrc, cmd.SrcSubresource)) {
        if (cmd.SrcFormat.Flag & MTL_DXGI_FORMAT_EMULATED_LINEAR_DEPTH_STENCIL) {
          InvalidateCurrentPass(true);
          UseCopySource(staging_src);
          EmitOP([dst_ = std::move(dst), src_ = std::move(staging_src),
                  cmd = std::move(cmd)](ArgumentEncodingContext &enc) {
            enc.blit_depth_stencil_cmd.copyFromBuffer(
                src_->buffer(), 0, src_->length, src_->bytesPerRow, src_->bytesPerImage, dst_, cmd.Dst.MipLevel,
                cmd.Dst.ArraySlice, cmd.SrcFormat.Flag & MTL_DXGI_FORMAT_EMULATED_D24
            );
          });
          return;
        }
        // copy from staging to default
        SwitchToBlitEncoder(CommandBufferState::UpdateBlitEncoderActive);
        UseCopySource(staging_src);
        EmitOP([dst_ = std::move(dst), src_ =std::move(staging_src),
              cmd = std::move(cmd)](ArgumentEncodingContext &enc) {
          auto [src, src_offset] = enc.access(src_->buffer(), 0, src_->length, ResourceAccess::Read);
          auto dst = enc.access(dst_, cmd.Dst.MipLevel, cmd.Dst.ArraySlice, ResourceAccess::Write);
          uint32_t offset;
          if (cmd.SrcFormat.Flag & MTL_DXGI_FORMAT_BC) {
            offset = cmd.SrcOrigin.z * src_->bytesPerImage + (cmd.SrcOrigin.y >> 2) * src_->bytesPerRow +
                     (cmd.SrcOrigin.x >> 2) * cmd.SrcFormat.BytesPerTexel;
          } else {
            offset = cmd.SrcOrigin.z * src_->bytesPerImage + cmd.SrcOrigin.y * src_->bytesPerRow +
                     cmd.SrcOrigin.x * cmd.SrcFormat.BytesPerTexel;
          }
          auto &cmd_cptex = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_texture>();
          cmd_cptex.type = WMTBlitCommandCopyFromBufferToTexture;
          cmd_cptex.src = src->buffer();
          cmd_cptex.src_offset = offset + src_offset;
          cmd_cptex.bytes_per_row =  src_->bytesPerRow;
          cmd_cptex.bytes_per_image = src_->bytesPerImage;
          cmd_cptex.size = cmd.SrcSize;
          cmd_cptex.dst = dst;
          cmd_cptex.slice = cmd.Dst.ArraySlice;
          cmd_cptex.level = cmd.Dst.MipLevel;
          cmd_cptex.origin = cmd.DstOrigin;
        });
      } else if (auto src = GetTexture(cmd.pSrc)) {
        // on-device copy
        SwitchToBlitEncoder(CommandBufferState::BlitEncoderActive);
        EmitOP([dst_ = std::move(dst), src_ = std::move(src), cmd = std::move(cmd)](ArgumentEncodingContext &enc) {
          auto src_format = src_->pixelFormat();
          auto dst_format = dst_->pixelFormat();
          auto src = enc.access(src_, cmd.Src.MipLevel, cmd.Src.ArraySlice, ResourceAccess::Read);
          auto dst = enc.access(dst_, cmd.Dst.MipLevel, cmd.Dst.ArraySlice, ResourceAccess::Write);
          if (Forget_sRGB(dst_format) != Forget_sRGB(src_format) || cmd.DimensionIncompatible) {

            // bitcast, using a temporary buffer
            size_t bytes_per_row, bytes_per_image, bytes_total;
            if (cmd.SrcFormat.Flag & MTL_DXGI_FORMAT_BC) {
              bytes_per_row = (align(cmd.SrcSize.width, 4u) >> 2) * cmd.SrcFormat.BytesPerTexel;
              bytes_per_image = bytes_per_row * (align(cmd.SrcSize.height, 4u) >> 2);
            } else {
              bytes_per_row = cmd.SrcSize.width * cmd.SrcFormat.BytesPerTexel;
              bytes_per_image = bytes_per_row * cmd.SrcSize.height;
            }
            bytes_total = bytes_per_image * cmd.SrcSize.depth;

            auto [buffer, offset] = enc.allocateTempBuffer(bytes_total, 256);
            auto &cmd_cpbuf = enc.encodeBlitCommand<wmtcmd_blit_copy_from_texture_to_buffer>();
            cmd_cpbuf.type = WMTBlitCommandCopyFromTextureToBuffer;
            cmd_cpbuf.src = src;
            cmd_cpbuf.slice = cmd.Src.ArraySlice;
            cmd_cpbuf.level = cmd.Src.MipLevel;
            cmd_cpbuf.origin = cmd.SrcOrigin;
            cmd_cpbuf.size = cmd.SrcSize;
            cmd_cpbuf.dst = buffer;
            cmd_cpbuf.offset = offset;
            cmd_cpbuf.bytes_per_row = bytes_per_row;
            cmd_cpbuf.bytes_per_image = bytes_per_image;
  
            auto &cmd_cptex = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_texture>();
            cmd_cptex.type = WMTBlitCommandCopyFromBufferToTexture;
            cmd_cptex.src = buffer;
            cmd_cptex.src_offset = offset;
            cmd_cptex.bytes_per_row = bytes_per_row;
            cmd_cptex.bytes_per_image = bytes_per_image;
            cmd_cptex.size = cmd.SrcSize;
            cmd_cptex.dst = dst;
            cmd_cptex.slice = cmd.Dst.ArraySlice;
            cmd_cptex.level = cmd.Dst.MipLevel;
            cmd_cptex.origin = cmd.DstOrigin;
            return;
          }
          // Metal copies between equal formats only. A view that just adds or
          // drops sRGB needs no usage flag
          if (dst_format != src_format)
            dst = dst_->view(dst_->checkViewUseFormat(dst_->fullView, src_format)).texture;
          auto &cmd_cptex = enc.encodeBlitCommand<wmtcmd_blit_copy_from_texture_to_texture>();
          cmd_cptex.type = WMTBlitCommandCopyFromTextureToTexture;
          cmd_cptex.src = src;
          cmd_cptex.src_slice = cmd.Src.ArraySlice;
          cmd_cptex.src_level = cmd.Src.MipLevel;
          cmd_cptex.src_origin = cmd.SrcOrigin;
          cmd_cptex.src_size = cmd.SrcSize;
          cmd_cptex.dst = dst;
          cmd_cptex.dst_slice = cmd.Dst.ArraySlice;
          cmd_cptex.dst_level = cmd.Dst.MipLevel;
          cmd_cptex.dst_origin = cmd.DstOrigin;
        });
      } else {
        UNREACHABLE
      }
    } else {
      UNREACHABLE
    }
  }

  void
  CopyTextureFromCompressed(TextureCopyCommand &&cmd) {
    if (auto staging_dst = GetStagingResource(cmd.pDst, cmd.DstSubresource)) {
      UNIMPLEMENTED("copy texture: from compressed to staging");
    } else if (auto dst = GetTexture(cmd.pDst)) {
      if (auto staging_src = GetStagingResource(cmd.pSrc, cmd.SrcSubresource)) {
        // copy from staging to default
        UNIMPLEMENTED("copy texture: from compressed staging to default");
      } else if (auto src = GetTexture(cmd.pSrc)) {
        // on-device copy
        SwitchToBlitEncoder(CommandBufferState::BlitEncoderActive);
        EmitOP([dst_ = std::move(dst), src_ = std::move(src), cmd = std::move(cmd)](ArgumentEncodingContext &enc) {
          auto src = enc.access(src_, cmd.Src.MipLevel, cmd.Src.ArraySlice, ResourceAccess::Read);
          auto dst = enc.access(dst_, cmd.Dst.MipLevel, cmd.Dst.ArraySlice, ResourceAccess::Write);
          auto block_w = (align(cmd.SrcSize.width, 4u) >> 2);
          auto block_h = (align(cmd.SrcSize.height, 4u) >> 2);
          auto bytes_per_row = block_w * cmd.SrcFormat.BytesPerTexel;
          auto bytes_per_image = bytes_per_row * block_h;
          auto [buffer, offset] = enc.allocateTempBuffer(bytes_per_image * cmd.SrcSize.depth, 256);
          auto &cmd_cpbuf = enc.encodeBlitCommand<wmtcmd_blit_copy_from_texture_to_buffer>();
          cmd_cpbuf.type = WMTBlitCommandCopyFromTextureToBuffer;
          cmd_cpbuf.src = src;
          cmd_cpbuf.slice = cmd.Src.ArraySlice;
          cmd_cpbuf.level = cmd.Src.MipLevel;
          cmd_cpbuf.origin = cmd.SrcOrigin;
          cmd_cpbuf.size = cmd.SrcSize;
          cmd_cpbuf.dst = buffer;
          cmd_cpbuf.offset = offset;
          cmd_cpbuf.bytes_per_row = bytes_per_row;
          cmd_cpbuf.bytes_per_image = bytes_per_image;

          auto &cmd_cptex = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_texture>();
          cmd_cptex.type = WMTBlitCommandCopyFromBufferToTexture;
          cmd_cptex.src = buffer;
          cmd_cptex.src_offset = offset;
          cmd_cptex.bytes_per_row = bytes_per_row;
          cmd_cptex.bytes_per_image = bytes_per_image;
          cmd_cptex.size = {block_w, block_h, cmd.SrcSize.depth};
          cmd_cptex.dst = dst;
          cmd_cptex.slice = cmd.Dst.ArraySlice;
          cmd_cptex.level = cmd.Dst.MipLevel;
          cmd_cptex.origin = cmd.DstOrigin;
        });
      } else {
        UNREACHABLE
      }
    } else {
      UNREACHABLE
    }
  }

  void
  CopyTextureToCompressed(TextureCopyCommand &&cmd) {
    if (auto staging_dst = GetStagingResource(cmd.pDst, cmd.DstSubresource)) {
      UNIMPLEMENTED("copy texture: copy to compressed staging");
    } else if (auto dst = GetTexture(cmd.pDst)) {
      if (auto staging_src = GetStagingResource(cmd.pSrc, cmd.SrcSubresource)) {
        // copy from staging to default
        UNIMPLEMENTED("copy texture: from staging to compressed default");
      } else if (auto src = GetTexture(cmd.pSrc)) {
        // on-device copy
        SwitchToBlitEncoder(CommandBufferState::BlitEncoderActive);
        EmitOP([dst_ = std::move(dst), src_ = std::move(src), cmd = std::move(cmd)](ArgumentEncodingContext &enc) {
          auto src = enc.access(src_, cmd.Src.MipLevel, cmd.Src.ArraySlice, ResourceAccess::Read);
          auto dst = enc.access(dst_, cmd.Dst.MipLevel, cmd.Dst.ArraySlice, ResourceAccess::Write);
          auto bytes_per_row = cmd.SrcSize.width * cmd.SrcFormat.BytesPerTexel;
          auto bytes_per_image = cmd.SrcSize.height * bytes_per_row;
          auto [buffer, offset] = enc.allocateTempBuffer(bytes_per_image * cmd.SrcSize.depth, 256);
          auto clamped_src_width = std::min(
              cmd.SrcSize.width << 2, std::max<uint32_t>(dst.width() >> cmd.Dst.MipLevel, 1u) - cmd.DstOrigin.x
          );
          auto clamped_src_height = std::min(
              cmd.SrcSize.height << 2, std::max<uint32_t>(dst.height() >> cmd.Dst.MipLevel, 1u) - cmd.DstOrigin.y
          );
          auto &cmd_cpbuf = enc.encodeBlitCommand<wmtcmd_blit_copy_from_texture_to_buffer>();
          cmd_cpbuf.type = WMTBlitCommandCopyFromTextureToBuffer;
          cmd_cpbuf.src = src;
          cmd_cpbuf.slice = cmd.Src.ArraySlice;
          cmd_cpbuf.level = cmd.Src.MipLevel;
          cmd_cpbuf.origin = cmd.SrcOrigin;
          cmd_cpbuf.size = cmd.SrcSize;
          cmd_cpbuf.dst = buffer;
          cmd_cpbuf.offset = offset;
          cmd_cpbuf.bytes_per_row = bytes_per_row;
          cmd_cpbuf.bytes_per_image = bytes_per_image;

          auto &cmd_cptex = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_texture>();
          cmd_cptex.type = WMTBlitCommandCopyFromBufferToTexture;
          cmd_cptex.src = buffer;
          cmd_cptex.src_offset = offset;
          cmd_cptex.bytes_per_row = bytes_per_row;
          cmd_cptex.bytes_per_image = bytes_per_image;
          cmd_cptex.size = {clamped_src_width, clamped_src_height, cmd.SrcSize.depth};
          cmd_cptex.dst = dst;
          cmd_cptex.slice = cmd.Dst.ArraySlice;
          cmd_cptex.level = cmd.Dst.MipLevel;
          cmd_cptex.origin = cmd.DstOrigin;
        });
      } else {
        UNREACHABLE
      }
    } else {
      UNREACHABLE
    }
  }

  void
  UpdateTexture(
      TextureUpdateCommand &&cmd, const void *pSrcData, UINT SrcRowPitch, UINT SrcDepthPitch, UINT CopyFlags
  ) {
    if (cmd.Invalid)
      return;

    std::lock_guard<mutex_t> lock(mutex);

    if (auto dst = GetTexture(cmd.pDst)) {
      auto bytes_per_depth_slice = cmd.EffectiveRows * cmd.EffectiveBytesPerRow;
      auto total_bytes = bytes_per_depth_slice * cmd.DstSize.depth;
      auto [mapped, staging_buffer, offset] = AllocateStagingBuffer(total_bytes, 16);
      if (unlikely(!staging_buffer))
        return;
      WriteStagingData3D(
          staging_buffer, offset, mapped, IsStagingBufferManaged(), pSrcData,
          cmd.DstSize.depth, cmd.EffectiveRows, cmd.EffectiveBytesPerRow, bytes_per_depth_slice, SrcRowPitch,
          SrcDepthPitch, cmd.EffectiveBytesPerRow, bytes_per_depth_slice, total_bytes
      );
      SwitchToBlitEncoder(CommandBufferState::UpdateBlitEncoderActive);
      EmitOP([staging_buffer, offset, dst = std::move(dst), cmd = std::move(cmd),
            bytes_per_depth_slice](ArgumentEncodingContext &enc) {
        auto texture = enc.access(dst, cmd.Dst.MipLevel, cmd.Dst.ArraySlice, ResourceAccess::Write);
        auto &cmd_cptex = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_texture>();
        cmd_cptex.type = WMTBlitCommandCopyFromBufferToTexture;
        cmd_cptex.src = staging_buffer;
        cmd_cptex.src_offset = offset;
        cmd_cptex.bytes_per_row = cmd.EffectiveBytesPerRow;
        cmd_cptex.bytes_per_image = bytes_per_depth_slice;
        cmd_cptex.size = cmd.DstSize;
        cmd_cptex.dst = texture;
        cmd_cptex.slice = cmd.Dst.ArraySlice;
        cmd_cptex.level = cmd.Dst.MipLevel;
        cmd_cptex.origin = cmd.DstOrigin;
      });
    } else if (auto staging_dst = GetStagingResource(cmd.pDst, cmd.DstSubresource)) {
      /* A STAGING texture is a buffer in D3D's own layout (block rows for BC,
       * also under BC emulation): pack the rows, then blit each one to its
       * place, ordered like any other copy into staging */
      const uint32_t row_bytes = cmd.EffectiveBytesPerRow, rows = cmd.EffectiveRows, depth = cmd.DstSize.depth;
      const bool bc = cmd.DstFormat.Flag & MTL_DXGI_FORMAT_BC;
      const uint32_t dst_x = (bc ? cmd.DstOrigin.x >> 2 : cmd.DstOrigin.x) * cmd.DstFormat.BytesPerTexel;
      const uint32_t dst_y = bc ? cmd.DstOrigin.y >> 2 : cmd.DstOrigin.y;
      auto total_bytes = row_bytes * rows * depth;
      auto [mapped, upload, upload_offset] = AllocateStagingBuffer(total_bytes, 16);
      if (unlikely(!upload))
        return;
      WriteStagingData3D(
          upload, upload_offset, mapped, IsStagingBufferManaged(), pSrcData, depth,
          rows, row_bytes, row_bytes * rows, SrcRowPitch, SrcDepthPitch, row_bytes, row_bytes * rows, total_bytes
      );
      SwitchToBlitEncoder(CommandBufferState::UpdateBlitEncoderActive);
      UseCopyDestination(staging_dst);
      EmitOP([upload, upload_offset, dst_ = std::move(staging_dst), row_bytes, rows, depth, dst_x, dst_y,
              dst_z = cmd.DstOrigin.z](ArgumentEncodingContext &enc) {
        auto [dst, dst_sub_offset] = enc.access(dst_->buffer(), 0, dst_->length, ResourceAccess::Write);
        for (uint32_t z = 0; z < depth; z++) {
          for (uint32_t row = 0; row < rows; row++) {
            auto &cp = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_buffer>();
            cp.type = WMTBlitCommandCopyFromBufferToBuffer;
            cp.copy_length = row_bytes;
            cp.src = upload;
            cp.src_offset = upload_offset + (z * rows + row) * row_bytes;
            cp.dst = dst->buffer();
            cp.dst_offset = dst_sub_offset + (dst_z + z) * dst_->bytesPerImage + (dst_y + row) * dst_->bytesPerRow + dst_x;
          }
        }
      });
      promote_flush = true;
    } else {
      UNREACHABLE
    }
  }

  void
  UpdateTexture(
      TextureUpdateCommand &&cmd, Rc<Buffer> &&src, UINT SrcRowPitch, UINT SrcDepthPitch
  ) {
    if (cmd.Invalid)
      return;

    std::lock_guard<mutex_t> lock(mutex);

    if (auto dst = GetTexture(cmd.pDst)) {

      SwitchToBlitEncoder(CommandBufferState::UpdateBlitEncoderActive);
      EmitOP([=, src = std::move(src), dst = std::move(dst), cmd = std::move(cmd)](ArgumentEncodingContext &enc) {
        auto [src_buffer, src_offset] = enc.access(src, 0, src->length(), ResourceAccess::Read);
        auto texture = enc.access(dst, cmd.Dst.MipLevel, cmd.Dst.ArraySlice, ResourceAccess::Write);
        auto &cmd_cptex = enc.encodeBlitCommand<wmtcmd_blit_copy_from_buffer_to_texture>();
        cmd_cptex.type = WMTBlitCommandCopyFromBufferToTexture;
        cmd_cptex.src = src_buffer->buffer();
        cmd_cptex.src_offset = src_offset;
        cmd_cptex.bytes_per_row = SrcRowPitch;
        cmd_cptex.bytes_per_image = SrcDepthPitch;
        cmd_cptex.size = cmd.DstSize;
        cmd_cptex.dst = texture;
        cmd_cptex.slice = cmd.Dst.ArraySlice;
        cmd_cptex.level = cmd.Dst.MipLevel;
        cmd_cptex.origin = cmd.DstOrigin;
      });
    }
  }

#pragma endregion

#pragma region CommandEncoder Maintain State

  bool promote_flush = false;

  /**
  Render pass can be invalidated by reasons:
  - render target changes (including depth stencil)
  All pass can be invalidated by reasons:
  - a encoder type switch
  - flush/present
  Return value indicates if a commit happens
  */
  bool
  InvalidateCurrentPass(bool defer_commit = false) {
    switch (cmdbuf_state) {
    case CommandBufferState::Idle:
      break;
    case CommandBufferState::RenderEncoderActive:
    case CommandBufferState::RenderPipelineReady:
    case CommandBufferState::TessellationRenderPipelineReady:
    case CommandBufferState::GeometryRenderPipelineReady: {
      // EmitCommand([](CommandChunk::context &ctx) {
      //   ctx.render_encoder->endEncoding();
      //   ctx.render_encoder = nullptr;
      //   ctx.dsv_planar_flags = 0;
      // });
      // vro_state.endEncoder();
      EmitST([](ArgumentEncodingContext& enc) {
        enc.endPass();
      });
      allocated_encoder_argbuf_size_ = nullptr;
      break;
    }
    case CommandBufferState::ComputeEncoderActive:
    case CommandBufferState::ComputePipelineReady:
      EmitST([](ArgumentEncodingContext& enc) {
        enc.endPass();
      });
      allocated_encoder_argbuf_size_ = nullptr;
      break;
    case CommandBufferState::UpdateBlitEncoderActive:
    case CommandBufferState::ReadbackBlitEncoderActive:
    case CommandBufferState::BlitEncoderActive:
      EmitST([](ArgumentEncodingContext& enc) {
        enc.endPass();
      });
      break;
    }

    cmdbuf_state = CommandBufferState::Idle;
    if (promote_flush && !defer_commit) {
      Commit();
      return true;
    }

    return false;
  }

  /**
  Render pipeline can be invalidate by reasons:
  - shader program changes
  - input layout changes (if using metal vertex descriptor)
  - blend state changes
  - tessellation state changes (not implemented yet)
  - (when layered rendering) input primitive topology changes
  -
  */
  void
  InvalidateRenderPipeline() {
    if (cmdbuf_state != CommandBufferState::RenderPipelineReady &&
        cmdbuf_state != CommandBufferState::TessellationRenderPipelineReady&&
        cmdbuf_state != CommandBufferState::GeometryRenderPipelineReady)
      return;
    previous_render_pipeline_state = cmdbuf_state;
    cmdbuf_state = CommandBufferState::RenderEncoderActive;
  }

  /**
  Compute pipeline can be invalidate by reasons:
  - shader program changes
  TODO: maybe we don't need this, since compute shader can be pre-compiled
  */
  void
  InvalidateComputePipeline() {
    if (cmdbuf_state != CommandBufferState::ComputePipelineReady)
      return;
    cmdbuf_state = CommandBufferState::ComputeEncoderActive;
  }

  void
  ClearRenderTargetView(D3D11RenderTargetView *pRenderTargetView, const FLOAT ColorRGBA[4]) {
    PromotePixelFormatView(pRenderTargetView->texturePtr(), CanSkipCopyForRTV(pRenderTargetView));
    InvalidateCurrentPass();
    auto clear_color = WMTClearColor{ColorRGBA[0], ColorRGBA[1], ColorRGBA[2], ColorRGBA[3]};
    auto &props = pRenderTargetView->description();

    EmitOP([texture = pRenderTargetView->texture(), view = pRenderTargetView->viewId(),
          clear_color = std::move(clear_color), array_length = props.RenderTargetArrayLength](ArgumentEncodingContext &enc) mutable {
      enc.clearColor(forward_rc(texture), view, array_length, clear_color);
    });
  }

  void
  ClearDepthStencilView(D3D11DepthStencilView *pDepthStencilView, UINT ClearFlags, FLOAT Depth, UINT8 Stencil) {
    if (ClearFlags == 0)
      return;
    // Direct3D clamps the depth, Metal's API validation refuses one outside
    // of 0 to 1
    Depth = std::fmin(std::fmax(Depth, 0.0f), 1.0f);
    InvalidateCurrentPass();
    auto &props = pDepthStencilView->description();

    EmitOP([texture = pDepthStencilView->texture(), view = pDepthStencilView->viewId(),
          renamable = pDepthStencilView->renamable(), array_length = props.RenderTargetArrayLength,
          ClearFlags = ClearFlags & 0b11, Depth, Stencil](ArgumentEncodingContext &enc) mutable {
      if (renamable.ptr() && ClearFlags == DepthStencilPlanarFlags(texture->pixelFormat())) {
        auto *old_alloc = texture->current();
        if (old_alloc && enc.hasLiveReadInChunk(old_alloc)) {
          enc.discardTexture(Rc(texture), view, ClearFlags, true);
          texture->rename(renamable->getNext(enc.currentSeqId()));
        }
      }
      enc.clearDepthStencil(forward_rc(texture), view, array_length, ClearFlags, Depth, Stencil);
    });
  }

  /**
  Switch to render encoder and set all states (expect for pipeline state)
  */
  bool
  SwitchToRenderEncoder() {
    if (cmdbuf_state == CommandBufferState::RenderPipelineReady)
      return true;
    if (cmdbuf_state == CommandBufferState::TessellationRenderPipelineReady)
      return true;
    if (cmdbuf_state == CommandBufferState::GeometryRenderPipelineReady)
      return true;
    if (cmdbuf_state == CommandBufferState::RenderEncoderActive)
      return true;
    InvalidateCurrentPass();

    // set dirty state
    state_.ShaderStages[PipelineStage::Vertex].ConstantBuffers.set_dirty();
    state_.ShaderStages[PipelineStage::Vertex].Samplers.set_dirty();
    state_.ShaderStages[PipelineStage::Vertex].SRVs.set_dirty();
    state_.ShaderStages[PipelineStage::Pixel].ConstantBuffers.set_dirty();
    state_.ShaderStages[PipelineStage::Pixel].Samplers.set_dirty();
    state_.ShaderStages[PipelineStage::Pixel].SRVs.set_dirty();
    state_.ShaderStages[PipelineStage::Hull].ConstantBuffers.set_dirty();
    state_.ShaderStages[PipelineStage::Hull].Samplers.set_dirty();
    state_.ShaderStages[PipelineStage::Hull].SRVs.set_dirty();
    state_.ShaderStages[PipelineStage::Domain].ConstantBuffers.set_dirty();
    state_.ShaderStages[PipelineStage::Domain].Samplers.set_dirty();
    state_.ShaderStages[PipelineStage::Domain].SRVs.set_dirty();
    state_.ShaderStages[PipelineStage::Geometry].ConstantBuffers.set_dirty();
    state_.ShaderStages[PipelineStage::Geometry].Samplers.set_dirty();
    state_.ShaderStages[PipelineStage::Geometry].SRVs.set_dirty();
    state_.InputAssembler.VertexBuffers.set_dirty();
    {
      if (state_.StreamOutput.Targets.any_bound())
        state_.StreamOutput.Targets.set_dirty();
    }
    state_.OutputMerger.UAVs.set_dirty();
    non_pixel_uav_dirty_mask_.fill(~0ull);
    dirty_state.set(
        DirtyState::BlendFactor, DirtyState::RasterizerState, DirtyState::DepthStencilState,
        DirtyState::Viewport, DirtyState::Scissors
    );

    // should assume: render target is properly set
    {
      /* Setup RenderCommandEncoder */
      struct RENDER_TARGET_STATE {
        Rc<Texture> Texture;
        uint64_t viewId;
        UINT RenderTargetIndex;
        UINT DepthPlane;
        WMTPixelFormat PixelFormat = WMTPixelFormatInvalid;
      };

      uint32_t effective_render_target = 0;
      // FIXME: is this value always valid?
      uint32_t render_target_array = state_.OutputMerger.ArrayLength;
      for (unsigned i = 0; i < state_.OutputMerger.NumRTVs; i++) {
        if (auto &rtv = state_.OutputMerger.RTVs[i])
          PromotePixelFormatView(rtv->texturePtr());
      }
      auto rtvs = AllocateCommandData<RENDER_TARGET_STATE>(state_.OutputMerger.NumRTVs);
      if (unlikely(state_.OutputMerger.NumRTVs && !rtvs.data()))
        return false;
      for (unsigned i = 0; i < state_.OutputMerger.NumRTVs; i++) {
        auto &rtv = state_.OutputMerger.RTVs[i];
        if (rtv) {
          auto props = rtv->description();
          rtvs[i] = {rtv->texture(), rtv->viewId(), i, props.DepthPlane, rtv->pixelFormat()};
          D3D11_ASSERT(rtv->pixelFormat() != WMTPixelFormatInvalid);
          effective_render_target++;
        } else {
          rtvs[i].RenderTargetIndex = i;
        }
      }
      struct DEPTH_STENCIL_STATE {
        Rc<Texture> Texture{};
        uint64_t viewId{};
        WMTPixelFormat PixelFormat = WMTPixelFormatInvalid;
        unsigned ReadOnlyFlags{};
      };
      // auto &dsv = state_.OutputMerger.DSV;
      DEPTH_STENCIL_STATE dsv_info;
      uint32_t render_target_width = state_.OutputMerger.RenderTargetWidth;
      uint32_t render_target_height = state_.OutputMerger.RenderTargetHeight;
      bool uav_only = false;
      uint32_t sample_count = state_.OutputMerger.SampleCount;
      if (state_.OutputMerger.DSV) {
        dsv_info.Texture = state_.OutputMerger.DSV->texture();
        dsv_info.viewId = state_.OutputMerger.DSV->viewId();
        dsv_info.PixelFormat = state_.OutputMerger.DSV->pixelFormat();
        dsv_info.ReadOnlyFlags =  state_.OutputMerger.DSV->readonlyFlags();
      } else if (effective_render_target == 0) {
        bool has_so = state_.StreamOutput.Targets.any_bound() &&
            com_cast<IMTLD3D11StreamOutputLayout>(state_.ShaderStages[PipelineStage::Geometry].Shader.ptr()) != nullptr;
        if (!state_.OutputMerger.UAVs.any_bound()) {
          if (!has_so) {
            DEBUG("No rendering attachment or uav is bounded");
            return false;
          }
          render_target_width = 1;
          render_target_height = 1;
          sample_count = 1;
          uav_only = true;
        } else {
          D3D11_ASSERT(state_.Rasterizer.NumViewports);
          IMTLD3D11RasterizerState *state =
              state_.Rasterizer.RasterizerState ? state_.Rasterizer.RasterizerState : default_rasterizer_state;
          auto &viewport = state_.Rasterizer.viewports[0];
          render_target_width = viewport.Width;
          render_target_height = viewport.Height;
          sample_count = state->UAVOnlySampleCount();
          if (!(render_target_width && render_target_height)) {
            ERR("uav only rendering is enabled but viewport is empty");
            return false;
          }
          uav_only = true;
        }
      }

      auto allocated_encoder_argbuf_size = AllocateCommandData<uint64_t>(1);
      if (unlikely(!allocated_encoder_argbuf_size.data()))
        return false;
      allocated_encoder_argbuf_size[0] = 0;
      allocated_encoder_argbuf_size_ = allocated_encoder_argbuf_size.data();

      EmitST([rtvs = std::move(rtvs), dsv = std::move(dsv_info), effective_render_target, uav_only,
            render_target_height, render_target_width, sample_count,
            render_target_array, encoder_argbuf_size = std::move(allocated_encoder_argbuf_size)](ArgumentEncodingContext &ctx) {
        uint32_t dsv_planar_flags = DepthStencilPlanarFlags(dsv.PixelFormat);
        auto& info = *ctx.startRenderPass(dsv_planar_flags, dsv.ReadOnlyFlags, rtvs.size(), *encoder_argbuf_size.data());

        for (auto &rtv : rtvs.span()) {
          if (rtv.PixelFormat == WMTPixelFormatInvalid) {
            continue;
          }
          auto &color = info.colors[rtv.RenderTargetIndex];
          bool discarded = ctx.isTextureDiscarded(rtv.Texture, rtv.viewId, 1);
          color.attachment = ctx.access<PipelineStage::Pixel>(rtv.Texture, rtv.viewId, ResourceAccess::ReadWrite);
          color.depth_plane = rtv.DepthPlane;
          color.load_action = discarded ? WMTLoadActionDontCare : WMTLoadActionLoad;
          color.store_action = WMTStoreActionStore;
          info.tile_barrier_pso_key.color_formats[rtv.RenderTargetIndex] = rtv.PixelFormat;
        };

        if (dsv.Texture.ptr()) {
          auto access_flag = ResourceAccess::Read;
          bool depth_discarded = (dsv_planar_flags & 1) && !(dsv.ReadOnlyFlags & 1) &&
                                 ctx.isTextureDiscarded(dsv.Texture, dsv.viewId, 1);
          bool stencil_discarded = (dsv_planar_flags & 2) && !(dsv.ReadOnlyFlags & 2) &&
                                   ctx.isTextureDiscarded(dsv.Texture, dsv.viewId, 2);
          if (dsv_planar_flags & 1) {
            auto &depth = info.depth;
            depth.attachment = ctx.access<PipelineStage::Pixel>(dsv.Texture, dsv.viewId, access_flag);
            depth.load_action = depth_discarded ? WMTLoadActionDontCare : WMTLoadActionLoad;
            depth.store_action = (dsv.ReadOnlyFlags & 1) ? WMTStoreActionDontCare : WMTStoreActionStore;
          }

          if (dsv_planar_flags & 2) {
            auto &stencil = info.stencil;
            stencil.attachment = ctx.access<PipelineStage::Pixel>(dsv.Texture, dsv.viewId, access_flag);
            stencil.load_action = stencil_discarded ? WMTLoadActionDontCare : WMTLoadActionLoad;
            stencil.store_action = (dsv.ReadOnlyFlags & 2) ? WMTStoreActionDontCare : WMTStoreActionStore;
          }
        }
        if (effective_render_target == 0) {
          if (uav_only) {
            info.default_raster_sample_count = sample_count;
          }
        }

        info.render_target_height = render_target_height;
        info.render_target_width = render_target_width;
        info.render_target_array_length = render_target_array;
        info.tile_barrier_pso_key.raster_sample_count = sample_count;
      });
    }

    cmdbuf_state = CommandBufferState::RenderEncoderActive;
    previous_render_pipeline_state = cmdbuf_state;
    return true;
  }

  /**
  Switch to blit encoder
  */
  void
  SwitchToBlitEncoder(CommandBufferState BlitKind) {
    if (cmdbuf_state == BlitKind)
      return;

    /**
    Don't flush if it's a readback/upload blit pass
     */
    InvalidateCurrentPass(BlitKind != CommandBufferState::BlitEncoderActive);

    EmitST([](ArgumentEncodingContext &enc) { enc.startBlitPass(); });

    cmdbuf_state = BlitKind;
  }

  /**
  Switch to compute encoder and set all states (expect for pipeline state)
  */
  bool
  SwitchToComputeEncoder() {
    if (cmdbuf_state == CommandBufferState::ComputePipelineReady)
      return true;
    if (cmdbuf_state == CommandBufferState::ComputeEncoderActive)
      return true;
    InvalidateCurrentPass();

    // set dirty state
    state_.ShaderStages[PipelineStage::Compute].ConstantBuffers.set_dirty();
    state_.ShaderStages[PipelineStage::Compute].Samplers.set_dirty();
    state_.ShaderStages[PipelineStage::Compute].SRVs.set_dirty();
    state_.ComputeStageUAV.UAVs.set_dirty();

    auto allocated_encoder_argbuf_size = AllocateCommandData<uint64_t>(1);
    if (unlikely(!allocated_encoder_argbuf_size.data()))
      return false;
    allocated_encoder_argbuf_size[0] = 0;
    allocated_encoder_argbuf_size_ = allocated_encoder_argbuf_size.data();

    EmitST([encoder_argbuf_size = std::move(allocated_encoder_argbuf_size)](
               ArgumentEncodingContext &enc) {
      enc.startComputePass(*encoder_argbuf_size.data());
    });

    cmdbuf_state = CommandBufferState::ComputeEncoderActive;
    return true;
  }

  template <PipelineStage Type>
  ManagedShader
  GetManagedShader() {
    auto ptr = state_.ShaderStages[Type].Shader.ptr();
    return ptr ? ptr->GetManagedShader() : nullptr;
  };

  template <bool IndexedDraw>
  SM50_INDEX_BUFFER_FORMAT
  GetIndexBufferFormat() {
    if constexpr (!IndexedDraw)
      return SM50_INDEX_BUFFER_FORMAT_NONE;
    return state_.InputAssembler.IndexBufferFormat == DXGI_FORMAT_R32_UINT ? SM50_INDEX_BUFFER_FORMAT_UINT32
                                                                          : SM50_INDEX_BUFFER_FORMAT_UINT16;
  }

  template <bool IndexedDraw>
  void
  InitializeGraphicsPipelineDesc(MTL_GRAPHICS_PIPELINE_DESC &Desc) {
    // TODO: reduce branching
    auto PS = GetManagedShader<PipelineStage::Pixel>();
    auto GS = GetManagedShader<PipelineStage::Geometry>();
    Desc.VertexShader = GetManagedShader<PipelineStage::Vertex>();
    Desc.PixelShader = PS;
    // FIXME: ensure valid state: hull and domain shader none or both are bound
    Desc.HullShader = GetManagedShader<PipelineStage::Hull>();
    Desc.DomainShader = GetManagedShader<PipelineStage::Domain>();
    Desc.GeometryShader = GetManagedShader<PipelineStage::Geometry>();
    if (state_.InputAssembler.InputLayout) {
      Desc.InputLayout = state_.InputAssembler.InputLayout->GetManagedInputLayout();
    } else {
      Desc.InputLayout = nullptr;
    }
    auto so_layout = com_cast<IMTLD3D11StreamOutputLayout>(state_.ShaderStages[PipelineStage::Geometry].Shader.ptr());
    if (unlikely(so_layout)) {
      Desc.SOLayout = so_layout.ptr();
    } else {
      Desc.SOLayout = nullptr;
    }
    Desc.NumColorAttachments = state_.OutputMerger.NumRTVs;
    for (unsigned i = 0; i < ARRAYSIZE(state_.OutputMerger.RTVs); i++) {
      auto &rtv = state_.OutputMerger.RTVs[i];
      if (rtv && i < Desc.NumColorAttachments) {
        Desc.ColorAttachmentFormats[i] = state_.OutputMerger.RTVs[i]->pixelFormat();
      } else {
        Desc.ColorAttachmentFormats[i] = WMTPixelFormatInvalid;
      }
    }
    Desc.BlendState = state_.OutputMerger.BlendState ? state_.OutputMerger.BlendState : default_blend_state;
    Desc.DepthStencilFormat =
        state_.OutputMerger.DSV ? state_.OutputMerger.DSV->pixelFormat() : WMTPixelFormatInvalid;
    Desc.TopologyClass = to_metal_primitive_topology(state_.InputAssembler.Topology);
    bool ds_enabled =
        (state_.OutputMerger.DepthStencilState ? state_.OutputMerger.DepthStencilState : default_depth_stencil_state)
            ->IsEnabled();
    // FIXME: corner case: DSV is not bound or missing planar
    Desc.RasterizationEnabled =
        (PS || ds_enabled) && (!Desc.SOLayout || Desc.SOLayout->RasterizedStream() != D3D11_SO_NO_RASTERIZED_STREAM);
    if (!Desc.RasterizationEnabled)
      Desc.PixelShader = nullptr; // Even rasterization is disabled, Metal still checks if VS-PS signatures match.
    Desc.SampleMask = state_.OutputMerger.SampleMask;
    Desc.GSPassthrough = GS ? GS->reflection().GeometryShader.GSPassThrough : ~0u;
    if (unlikely(Desc.GSPassthrough == ~0u && Desc.GeometryShader != nullptr)) {
      Desc.GSStripTopology = is_strip_topology(state_.InputAssembler.Topology);
    } else {
      Desc.GSStripTopology = false;
    }
    Desc.IndexBufferFormat = GetIndexBufferFormat<IndexedDraw>();
    Desc.SampleCount = state_.OutputMerger.SampleCount;
  }

  template <bool IndexedDraw>
  DrawCallStatus
  FinalizeTessellationRenderPipeline() {
    // The pipeline reads the indices itself, in the format it was made for.
    const auto IndexBufferFormat = GetIndexBufferFormat<IndexedDraw>();
    if (cmdbuf_state == CommandBufferState::TessellationRenderPipelineReady &&
        pipeline_index_format == IndexBufferFormat)
      return DrawCallStatus::Tessellation;
    auto HS = GetManagedShader<PipelineStage::Hull>();
    if (!HS) {
      return DrawCallStatus::Invalid;
    }
    switch (HS->reflection().Tessellator.OutputPrimitive) {
    case MTL_TESSELLATOR_OUTPUT_LINE:
      EmitST([](ArgumentEncodingContext &enc) {
        enc.setCompatibilityFlag(FeatureCompatibility::UnsupportedTessellationOutputPrimitive);
      });
      return DrawCallStatus::Invalid;
    case MTL_TESSELLATOR_OUTPUT_POINT:
      EmitST([](ArgumentEncodingContext &enc) {
        enc.setCompatibilityFlag(FeatureCompatibility::UnsupportedTessellationOutputPrimitive);
      });
      return DrawCallStatus::Invalid;
    default:
      break;
    }
    if (!state_.ShaderStages[PipelineStage::Domain].Shader) {
      return DrawCallStatus::Invalid;
    }
    auto GS = GetManagedShader<PipelineStage::Geometry>();
    if (GS && GS->reflection().GeometryShader.GSPassThrough == ~0u) {
      EmitST([](ArgumentEncodingContext &enc) {
        enc.setCompatibilityFlag(FeatureCompatibility::UnsupportedGeometryTessellationDraw);
      });
      return DrawCallStatus::Invalid;
    }

    if (!SwitchToRenderEncoder()) {
      return DrawCallStatus::Invalid;
    }

    MTLCompiledTessellationMeshPipeline *pipeline;

    MTL_GRAPHICS_PIPELINE_DESC pipelineDesc;
    InitializeGraphicsPipelineDesc<IndexedDraw>(pipelineDesc);

    if (FAILED(device->CreateTessellationMeshPipeline(&pipelineDesc, &pipeline))) {
      return DrawCallStatus::Invalid;
    }

    bool async = async_pipelines_enabled_ && pipelineDesc.RasterizationEnabled && !pipelineDesc.SOLayout;
    EmitST([pso = std::move(pipeline), async, wait_us = async_pipeline_wait_us_](ArgumentEncodingContext &enc) {
      auto render_encoder = enc.currentRenderEncoder();
      render_encoder->use_tessellation = 1;
      MTL_COMPILED_TESSELLATION_MESH_PIPELINE GraphicsPipeline{};
      bool ready = true;
      if (async) {
        ready = TryGetPipelineWithWait(pso, &GraphicsPipeline, wait_us);
      } else {
        pso->GetPipeline(&GraphicsPipeline); // may block
      }
      if (!ready || !GraphicsPipeline.PipelineState) {
        render_encoder->pipeline_invalid = true;
        if (render_encoder->last_pso != nullptr) {
          auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setpso>();
          cmd.type = WMTRenderCommandSetPSO;
          cmd.pso = NULL_OBJECT_HANDLE;
          render_encoder->last_pso.handle = NULL_OBJECT_HANDLE;
        }
        return;
      }
      enc.tess_num_output_control_point_element = GraphicsPipeline.NumControlPointOutputElement;
      enc.tess_threads_per_patch = GraphicsPipeline.ThreadsPerPatch;
      render_encoder->pipeline_invalid = false;
      if (GraphicsPipeline.PipelineState != render_encoder->last_pso) {
        auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setpso>();
        cmd.type = WMTRenderCommandSetPSO;
        cmd.pso = GraphicsPipeline.PipelineState;
        render_encoder->last_pso = GraphicsPipeline.PipelineState;
      }
    });

    cmdbuf_state = CommandBufferState::TessellationRenderPipelineReady;
    pipeline_index_format = IndexBufferFormat;

    if (previous_render_pipeline_state != CommandBufferState::TessellationRenderPipelineReady) {
      state_.InputAssembler.VertexBuffers.set_dirty();
      state_.ShaderStages[PipelineStage::Vertex].ConstantBuffers.set_dirty();
      state_.ShaderStages[PipelineStage::Vertex].SRVs.set_dirty();
      state_.ShaderStages[PipelineStage::Vertex].Samplers.set_dirty();
      state_.ShaderStages[PipelineStage::Hull].ConstantBuffers.set_dirty();
      state_.ShaderStages[PipelineStage::Hull].SRVs.set_dirty();
      state_.ShaderStages[PipelineStage::Hull].Samplers.set_dirty();
      state_.ShaderStages[PipelineStage::Domain].ConstantBuffers.set_dirty();
      state_.ShaderStages[PipelineStage::Domain].SRVs.set_dirty();
      state_.ShaderStages[PipelineStage::Domain].Samplers.set_dirty();
      non_pixel_uav_dirty_mask_[unsigned(PipelineStage::Vertex)] = ~0ull;
      non_pixel_uav_dirty_mask_[unsigned(PipelineStage::Hull)] = ~0ull;
      non_pixel_uav_dirty_mask_[unsigned(PipelineStage::Domain)] = ~0ull;
      previous_render_pipeline_state = CommandBufferState::TessellationRenderPipelineReady;
    }

    return DrawCallStatus::Tessellation;
  }

  template <bool IndexedDraw>
  DrawCallStatus
  FinalizeGeometryRenderPipeline() {
    const auto IndexBufferFormat = GetIndexBufferFormat<IndexedDraw>();
    if (cmdbuf_state == CommandBufferState::GeometryRenderPipelineReady && pipeline_index_format == IndexBufferFormat)
      return DrawCallStatus::Geometry;
    if (!SwitchToRenderEncoder()) {
      return DrawCallStatus::Invalid;
    }

    MTLCompiledGeometryPipeline *pipeline;

    MTL_GRAPHICS_PIPELINE_DESC pipelineDesc;
    InitializeGraphicsPipelineDesc<IndexedDraw>(pipelineDesc);
    device->CreateGeometryPipeline(&pipelineDesc, &pipeline);
    bool async = async_pipelines_enabled_ && pipelineDesc.RasterizationEnabled && !pipelineDesc.SOLayout;
    EmitST([pso = std::move(pipeline), async, wait_us = async_pipeline_wait_us_](ArgumentEncodingContext& enc) {
      auto render_encoder = enc.currentRenderEncoder();
      render_encoder->use_geometry = 1;
      MTL_COMPILED_GRAPHICS_PIPELINE GraphicsPipeline{};
      bool ready = true;
      if (async) {
        ready = TryGetPipelineWithWait(pso, &GraphicsPipeline, wait_us);
      } else {
        pso->GetPipeline(&GraphicsPipeline); // may block
      }
      if (!ready || !GraphicsPipeline.PipelineState) {
        render_encoder->pipeline_invalid = true;
        if (render_encoder->last_pso != nullptr) {
          auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setpso>();
          cmd.type = WMTRenderCommandSetPSO;
          cmd.pso = NULL_OBJECT_HANDLE;
          render_encoder->last_pso.handle = NULL_OBJECT_HANDLE;
        }
        return;
      }
      render_encoder->pipeline_invalid = false;
      if (GraphicsPipeline.PipelineState != render_encoder->last_pso) {
        auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setpso>();
        cmd.type = WMTRenderCommandSetPSO;
        cmd.pso = GraphicsPipeline.PipelineState;
        render_encoder->last_pso = GraphicsPipeline.PipelineState;
      }
    });

    cmdbuf_state = CommandBufferState::GeometryRenderPipelineReady;
    pipeline_index_format = IndexBufferFormat;

    if (previous_render_pipeline_state != CommandBufferState::GeometryRenderPipelineReady) {
      state_.InputAssembler.VertexBuffers.set_dirty();
      state_.ShaderStages[PipelineStage::Vertex].ConstantBuffers.set_dirty();
      state_.ShaderStages[PipelineStage::Vertex].SRVs.set_dirty();
      state_.ShaderStages[PipelineStage::Vertex].Samplers.set_dirty();
      state_.ShaderStages[PipelineStage::Geometry].ConstantBuffers.set_dirty();
      state_.ShaderStages[PipelineStage::Geometry].SRVs.set_dirty();
      state_.ShaderStages[PipelineStage::Geometry].Samplers.set_dirty();
      non_pixel_uav_dirty_mask_[unsigned(PipelineStage::Vertex)] = ~0ull;
      non_pixel_uav_dirty_mask_[unsigned(PipelineStage::Geometry)] = ~0ull;
      previous_render_pipeline_state = CommandBufferState::GeometryRenderPipelineReady;
    }

    return DrawCallStatus::Geometry;
  }

  /**
  Assume we have all things needed to build PSO
  If the current encoder is not a render encoder, switch to it.
  */
  template <bool IndexedDraw>
  DrawCallStatus
  FinalizeCurrentRenderPipeline() {
    if (state_.ShaderStages[PipelineStage::Hull].Shader) {
      return FinalizeTessellationRenderPipeline<IndexedDraw>();
    }
    if (cmdbuf_state == CommandBufferState::RenderPipelineReady)
      return DrawCallStatus::Ordinary;
    auto GS = GetManagedShader<PipelineStage::Geometry>();
    if (GS) {
      if (GS->reflection().GeometryShader.GSPassThrough == ~0u) {
        return FinalizeGeometryRenderPipeline<IndexedDraw>();
      }
    }

    if (!SwitchToRenderEncoder()) {
      return DrawCallStatus::Invalid;
    }

    MTLCompiledGraphicsPipeline *pipeline = nullptr;

    MTL_GRAPHICS_PIPELINE_DESC pipelineDesc;
    InitializeGraphicsPipelineDesc<IndexedDraw>(pipelineDesc);
    pipelineDesc.NumColorAttachments = std::min<UINT>(pipelineDesc.NumColorAttachments, 8u);
    pipelineDesc.HullShader = nullptr;
    pipelineDesc.DomainShader = nullptr;
    pipelineDesc.GeometryShader = nullptr;
    pipelineDesc.IndexBufferFormat = SM50_INDEX_BUFFER_FORMAT_NONE;
    pipelineDesc.GSStripTopology = false;

    const size_t cache_hash =
        std::hash<MTL_GRAPHICS_PIPELINE_DESC>{}(pipelineDesc) ^
        (reinterpret_cast<size_t>(pipelineDesc.BlendState) * 0x9e3779b97f4a7c15ull) ^
        (reinterpret_cast<size_t>(pipelineDesc.SOLayout) * 0x517cc1b727220a95ull);
    auto &local_entry = local_graphics_pso_cache_[cache_hash & (local_graphics_pso_cache_.size() - 1)];
    if (likely(local_entry.valid && std::equal_to<MTL_GRAPHICS_PIPELINE_DESC>{}(local_entry.key, pipelineDesc))) {
      pipeline = local_entry.pipeline;
    } else {
      device->CreateGraphicsPipeline(&pipelineDesc, &pipeline, false);
      local_entry.key = pipelineDesc;
      local_entry.pipeline = pipeline;
      local_entry.valid = true;
    }
    bool async = async_pipelines_enabled_ && pipelineDesc.RasterizationEnabled && !pipelineDesc.SOLayout;
    EmitST([pso = std::move(pipeline), async, wait_us = async_pipeline_wait_us_](ArgumentEncodingContext& enc) {
      MTL_COMPILED_GRAPHICS_PIPELINE GraphicsPipeline{};
      bool ready = true;
      if (async) {
        ready = TryGetPipelineWithWait(pso, &GraphicsPipeline, wait_us);
      } else {
        pso->GetPipeline(&GraphicsPipeline); // may block
      }
      auto encoder = enc.currentRenderEncoder();
      if (!ready || !GraphicsPipeline.PipelineState) {
        encoder->pipeline_invalid = true;
        if (encoder->last_pso != nullptr) {
          auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setpso>();
          cmd.type = WMTRenderCommandSetPSO;
          cmd.pso = NULL_OBJECT_HANDLE;
          encoder->last_pso.handle = NULL_OBJECT_HANDLE;
        }
        return;
      }
      encoder->pipeline_invalid = false;
      if (GraphicsPipeline.PipelineState != encoder->last_pso) {
        auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setpso>();
        cmd.type = WMTRenderCommandSetPSO;
        cmd.pso = GraphicsPipeline.PipelineState;
        encoder->last_pso = GraphicsPipeline.PipelineState;
      }
    });

    cmdbuf_state = CommandBufferState::RenderPipelineReady;

    if (previous_render_pipeline_state != CommandBufferState::RenderPipelineReady) {
      state_.InputAssembler.VertexBuffers.set_dirty();
      state_.ShaderStages[PipelineStage::Vertex].ConstantBuffers.set_dirty();
      state_.ShaderStages[PipelineStage::Vertex].SRVs.set_dirty();
      state_.ShaderStages[PipelineStage::Vertex].Samplers.set_dirty();
      non_pixel_uav_dirty_mask_[unsigned(PipelineStage::Vertex)] = ~0ull;
      previous_render_pipeline_state = CommandBufferState::RenderPipelineReady;
    }

    return DrawCallStatus::Ordinary;
  }

  template <bool IndexedDraw>
  DrawCallStatus
  PreDraw() {
    DrawCallStatus status;
    if constexpr (IndexedDraw) {
      if (!state_.InputAssembler.IndexBuffer)
        return DrawCallStatus::Invalid;
    }
    if (status = FinalizeCurrentRenderPipeline<IndexedDraw>(); status == DrawCallStatus::Invalid) {
      return status;
    }
    UpdateVertexBuffer();
    UpdateSOTargets();
    if (unlikely(!dirty_state.isClear())) {
      if (dirty_state.any(DirtyState::DepthStencilState)) {
        IMTLD3D11DepthStencilState *state =
            state_.OutputMerger.DepthStencilState ? state_.OutputMerger.DepthStencilState : default_depth_stencil_state;
        bool writes_depth = (state_.OutputMerger.DepthStencilState == nullptr) || state->WritesDepth();
        bool writes_stencil = state->WritesStencil();
        EmitST([state, stencil_ref = state_.OutputMerger.StencilRef, writes_depth,
                writes_stencil](ArgumentEncodingContext &enc) {
          auto encoder = enc.currentRenderEncoder();
          auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setdsso>();
          cmd.type = WMTRenderCommandSetDSSO;
          cmd.dsso = state->GetDepthStencilState(encoder->dsv_planar_flags);
          cmd.stencil_ref = stencil_ref;
          if (writes_depth)
            encoder->depth_written = true;
          if (writes_stencil)
            encoder->stencil_written = true;
        });
      }
      if (dirty_state.any(DirtyState::RasterizerState)) {
        IMTLD3D11RasterizerState *state =
            state_.Rasterizer.RasterizerState ? state_.Rasterizer.RasterizerState : default_rasterizer_state;
        EmitST([state](ArgumentEncodingContext& enc) {
          auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setrasterizerstate>();
          cmd.type = WMTRenderCommandSetRasterizerState;
          state->SetupRasterizerState(cmd);
        });
      }
      if (dirty_state.any(DirtyState::BlendFactor)) {
        EmitST([r = state_.OutputMerger.BlendFactor[0], g = state_.OutputMerger.BlendFactor[1],
              b = state_.OutputMerger.BlendFactor[2], a = state_.OutputMerger.BlendFactor[3]](ArgumentEncodingContext &enc) {
          auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setblendcolor>();
          cmd.type = WMTRenderCommandSetBlendFactor;
          cmd.red = r;
          cmd.green = g;
          cmd.blue = b;
          cmd.alpha = a;
        });
      }
      if (dirty_state.any(DirtyState::StencilRef) && !dirty_state.any(DirtyState::DepthStencilState)) {
        EmitST([stencil_ref = state_.OutputMerger.StencilRef](ArgumentEncodingContext &enc) {
          auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setstencilref>();
          cmd.type = WMTRenderCommandSetStencilRef;
          cmd.stencil_ref = stencil_ref;
        });
      }
      if (dirty_state.any(DirtyState::Viewport)) {
        if (state_.Rasterizer.NumViewports == 1) {
          auto &d3dViewport = state_.Rasterizer.viewports[0];
          WMTViewport vp = {d3dViewport.TopLeftX, d3dViewport.TopLeftY, d3dViewport.Width,
                            d3dViewport.Height,   d3dViewport.MinDepth, d3dViewport.MaxDepth};
          EmitST([vp](ArgumentEncodingContext &enc) {
            auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setviewport>();
            cmd.type = WMTRenderCommandSetViewport;
            cmd.viewport = vp;
          });
        } else {
          auto viewports = AllocateCommandData<WMTViewport>(state_.Rasterizer.NumViewports);
          if (likely(viewports.data() || state_.Rasterizer.NumViewports == 0)) {
            for (unsigned i = 0; i < state_.Rasterizer.NumViewports; i++) {
              auto &d3dViewport = state_.Rasterizer.viewports[i];
              viewports[i] = {d3dViewport.TopLeftX, d3dViewport.TopLeftY, d3dViewport.Width,
                              d3dViewport.Height,   d3dViewport.MinDepth, d3dViewport.MaxDepth};
            }
            EmitST([viewports = std::move(viewports)](ArgumentEncodingContext& enc) {
              auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setviewports>();
              cmd.type = WMTRenderCommandSetViewports;
              cmd.viewports.set(viewports.data());
              cmd.viewport_count = viewports.size();
            });
          }
        }
      }
      if (dirty_state.any(DirtyState::Scissors)) {
        IMTLD3D11RasterizerState *current_rs =
            state_.Rasterizer.RasterizerState ? state_.Rasterizer.RasterizerState : default_rasterizer_state;
        bool allow_scissor = current_rs->IsScissorEnabled();
        auto render_target_width = state_.OutputMerger.RenderTargetWidth == 0
                                       ? (UINT)state_.Rasterizer.viewports[0].Width
                                       : state_.OutputMerger.RenderTargetWidth;
        auto render_target_height = state_.OutputMerger.RenderTargetHeight == 0
                                        ? (UINT)state_.Rasterizer.viewports[0].Height
                                        : state_.OutputMerger.RenderTargetHeight;
        auto compute_scissor = [&](unsigned i) -> WMTScissorRect {
          if (allow_scissor) {
            if (i < state_.Rasterizer.NumScissorRects) {
              auto &d3d_rect = state_.Rasterizer.scissor_rects[i];
              LONG left = std::clamp(d3d_rect.left, (LONG)0, (LONG)render_target_width);
              LONG top = std::clamp(d3d_rect.top, (LONG)0, (LONG)render_target_height);
              LONG right = std::clamp(d3d_rect.right, left, (LONG)render_target_width);
              LONG bottom = std::clamp(d3d_rect.bottom, top, (LONG)render_target_height);
              return {uint32_t(left), uint32_t(top), uint32_t(right - left), uint32_t(bottom - top)};
            }
            return {0, 0, 0, 0};
          }
          return {0, 0, render_target_width, render_target_height};
        };
        if (state_.Rasterizer.NumViewports == 1) {
          WMTScissorRect sr = compute_scissor(0);
          EmitST([sr](ArgumentEncodingContext &enc) {
            auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setscissorrect>();
            cmd.type = WMTRenderCommandSetScissorRect;
            cmd.scissor_rect = sr;
          });
        } else {
          auto scissors = AllocateCommandData<WMTScissorRect>(state_.Rasterizer.NumViewports);
          if (likely(scissors.data() || state_.Rasterizer.NumViewports == 0)) {
            for (unsigned i = 0; i < state_.Rasterizer.NumViewports; i++) {
              scissors[i] = compute_scissor(i);
            }
            EmitST([scissors = std::move(scissors)](ArgumentEncodingContext& enc) {
              auto &cmd = enc.encodeRenderCommand<wmtcmd_render_setscissorrects>();
              cmd.type = WMTRenderCommandSetScissorRects;
              cmd.scissor_rects.set(scissors.data());
              cmd.rect_count = scissors.size();
            });
          }
        }
      }
      dirty_state.clrAll();
    }
    if (cmdbuf_state == CommandBufferState::TessellationRenderPipelineReady) {
      UploadShaderStageResourceBinding<PipelineStage::Vertex, PipelineKind::Tessellation>();
      UploadShaderStageResourceBinding<PipelineStage::Pixel, PipelineKind::Tessellation>();
      UploadShaderStageResourceBinding<PipelineStage::Hull, PipelineKind::Tessellation>();
      UploadShaderStageResourceBinding<PipelineStage::Domain, PipelineKind::Tessellation>();
    } else if (cmdbuf_state == CommandBufferState::GeometryRenderPipelineReady) {
      UploadShaderStageResourceBinding<PipelineStage::Vertex, PipelineKind::Geometry>();
      UploadShaderStageResourceBinding<PipelineStage::Pixel, PipelineKind::Geometry>();
      UploadShaderStageResourceBinding<PipelineStage::Geometry, PipelineKind::Geometry>();
    } else {
      UploadShaderStageResourceBinding<PipelineStage::Vertex, PipelineKind::Ordinary>();
      UploadShaderStageResourceBinding<PipelineStage::Pixel, PipelineKind::Ordinary>();
    }
    return status;
  }

  /**
  Assume we have all things needed to build PSO
  If the current encoder is not a compute encoder, switch to it.
  */
  bool
  FinalizeCurrentComputePipeline() {
    if (cmdbuf_state == CommandBufferState::ComputePipelineReady)
      return true;

    if (!SwitchToComputeEncoder())
      return false;

    auto CS = GetManagedShader<PipelineStage::Compute>();

    if (!CS) {
      ERR("Shader not found?");
      return false;
    }
    MTLCompiledComputePipeline *pipeline;
    MTL_COMPUTE_PIPELINE_DESC desc{CS};
    device->CreateComputePipeline(&desc, &pipeline);

    EmitST([pso = std::move(pipeline),
            tg_size = WMTSize{CS->reflection().ThreadgroupSize[0],
                              CS->reflection().ThreadgroupSize[1],
                              CS->reflection().ThreadgroupSize[2]}](
               ArgumentEncodingContext &enc) {
      MTL_COMPILED_COMPUTE_PIPELINE ComputePipeline;
      pso->GetPipeline(&ComputePipeline); // may block
      /* A null pipeline (compilation failed) is encoded anyway, with a zero
       * threadgroup size: winemetal then drops the dispatches queued for it
       * instead of running them on whatever kernel was bound before. */
      auto &cmd = enc.encodeComputeCommand<wmtcmd_compute_setpso>();
      cmd.type = WMTComputeCommandSetPSO;
      cmd.pso = ComputePipeline.PipelineState;
      cmd.threadgroup_size = ComputePipeline.PipelineState ? tg_size : WMTSize{0, 0, 0};
    });

    cmdbuf_state = CommandBufferState::ComputePipelineReady;
    return true;
  }

  bool
  PreDispatch() {
    if (!FinalizeCurrentComputePipeline()) {
      return false;
    }
    UploadShaderStageResourceBinding<PipelineStage::Compute, PipelineKind::Ordinary>();
    return true;
  }

  void
  PrepareStreamOutputDraw(uint32_t vertices_per_instance) {
    if (likely(!state_.StreamOutput.Targets.any_bound()))
      return;
    if (state_.StreamOutput.VerticesPerInstance != vertices_per_instance) {
      state_.StreamOutput.VerticesPerInstance = vertices_per_instance;
      for (unsigned slot = 0; slot < D3D11_SO_BUFFER_SLOT_COUNT; slot++) {
        if (state_.StreamOutput.Targets.test_bound(slot))
          state_.StreamOutput.Targets.set_dirty(slot);
      }
      EmitST([vertices_per_instance](ArgumentEncodingContext &enc) {
        enc.setStreamOutputVerticesPerInstance(vertices_per_instance);
      });
    }
  }

  void
  AppendStreamOutput(uint64_t total_vertices, uint32_t start_vertex) {
    (void)start_vertex;
    if (likely(!state_.StreamOutput.Targets.any_bound()))
      return;
    auto so_layout = com_cast<IMTLD3D11StreamOutputLayout>(state_.ShaderStages[PipelineStage::Geometry].Shader.ptr());
    if (!so_layout)
      return;
    MTL_SHADER_STREAM_OUTPUT_ELEMENT_DESC *elements = nullptr;
    uint32_t strides[4] = {};
    so_layout->GetStreamOutputElements(&elements, strides);
    for (unsigned slot = 0; slot < D3D11_SO_BUFFER_SLOT_COUNT; slot++) {
      if (!state_.StreamOutput.Targets.test_bound(slot) || !strides[slot])
        continue;
      auto &entry = state_.StreamOutput.Targets[slot];
      if (!entry.Buffer)
        continue;
      uint64_t buf_len = entry.Buffer->buffer()->length();
      uint64_t advance = total_vertices * static_cast<uint64_t>(strides[slot]);
      uint64_t cur = entry.Offset;
      uint64_t next = cur + advance;
      if (next < cur || next > buf_len)
        next = buf_len;
      uint32_t new_offset = static_cast<uint32_t>(std::min<uint64_t>(next, UINT32_MAX));
      entry.Offset = new_offset;
      entry.Buffer->buffer()->setStreamOutputOffset(new_offset);
      state_.StreamOutput.Targets.set_dirty(slot);
      EmitST([slot, new_offset](ArgumentEncodingContext &enc) { enc.bindStreamOutputBufferOffset(slot, new_offset); });
    }
  }

  void
  UpdateSOTargets() {
    if (!state_.ShaderStages[PipelineStage::Geometry].Shader)
      return;
    if (!state_.StreamOutput.Targets.any_dirty())
      return;

    auto offset = PreAllocateArgumentBuffer(16 /* size of two pointer */ * kStreamOutputSlots, 32);

    if (cmdbuf_state == CommandBufferState::RenderPipelineReady)
      EmitST([=](ArgumentEncodingContext &enc) { enc.encodeStreamOutputBuffers<PipelineKind::Ordinary>(offset); });
    else if (cmdbuf_state == CommandBufferState::TessellationRenderPipelineReady)
      EmitST([=](ArgumentEncodingContext &enc) { enc.encodeStreamOutputBuffers<PipelineKind::Tessellation>(offset); });
    else if (cmdbuf_state == CommandBufferState::GeometryRenderPipelineReady)
      EmitST([=](ArgumentEncodingContext &enc) { enc.encodeStreamOutputBuffers<PipelineKind::Geometry>(offset); });

    state_.StreamOutput.Targets.clear_dirty();
  }

  template <PipelineStage Stage>
  void RestoreEncodingContextStageState() {
      auto &ShaderStage = state_.ShaderStages[Stage];
      for (const auto &[slot, entry] : ShaderStage.ConstantBuffers) {
        EmitST([=, buffer = entry.Buffer->buffer(), offset = entry.FirstConstant << 4](ArgumentEncodingContext &enc
             ) mutable { enc.bindConstantBuffer<Stage>(slot, offset, forward_rc(buffer)); });
      }
      for (const auto &[slot, entry] : ShaderStage.Samplers) {
        EmitST([=, sampler = entry.Sampler->sampler()](ArgumentEncodingContext &enc) mutable {
          enc.bindSampler<Stage>(slot, forward_rc(sampler));
        });
      }
      for (const auto &[slot, entry] : ShaderStage.SRVs) {
        auto pView = entry.SRV.ptr();
        if (auto buffer = pView->buffer()) {
          EmitST([=, buffer = std::move(buffer), viewId = pView->viewId(),
                slice = pView->bufferSlice()](ArgumentEncodingContext &enc) mutable {
            enc.bindBuffer<Stage>(slot, forward_rc(buffer), viewId, slice);
          });
        } else {
          PromotePixelFormatView(pView->texturePtr());
          EmitST([=, texture = pView->texture(), viewId = pView->viewId()](ArgumentEncodingContext &enc) mutable {
            enc.bindTexture<Stage>(slot, forward_rc(texture), viewId);
          });
        }
      }
  }

  void
  RestoreEncodingContextState() {
    for (const auto &[slot, element] : state_.InputAssembler.VertexBuffers) {
      EmitST([=, buffer = element.Buffer->buffer(), offset = element.Offset,
            stride = element.Stride](ArgumentEncodingContext &enc) mutable {
        enc.bindVertexBuffer(slot, offset, stride, forward_rc(buffer));
      });
    }

    if (state_.InputAssembler.IndexBuffer) {
      EmitST([buffer = state_.InputAssembler.IndexBuffer->buffer()](ArgumentEncodingContext &enc) mutable {
        enc.bindIndexBuffer(forward_rc(buffer));
      });
    }

    for (const auto &[slot, entry] : state_.StreamOutput.Targets) {
      EmitST([=, buffer = entry.Buffer->buffer(), offset = entry.Offset](ArgumentEncodingContext &enc) mutable {
        enc.bindStreamOutputBuffer(slot, offset, forward_rc(buffer), {});
      });
    }

    {
      RestoreEncodingContextStageState<PipelineStage::Vertex>();
      RestoreEncodingContextStageState<PipelineStage::Pixel>();
      RestoreEncodingContextStageState<PipelineStage::Geometry>();
      RestoreEncodingContextStageState<PipelineStage::Hull>();
      RestoreEncodingContextStageState<PipelineStage::Domain>();
      RestoreEncodingContextStageState<PipelineStage::Compute>();
    }

    for (const auto &[slot, entry] : state_.OutputMerger.UAVs) {
      auto pUAV = entry.View.ptr();
      if (auto buffer = pUAV->buffer()) {
        EmitST([=, buffer = std::move(buffer), viewId = pUAV->viewId(), counter = pUAV->counter(),
              slice = pUAV->bufferSlice()](ArgumentEncodingContext &enc) mutable {
          enc.bindOutputBuffer<PipelineStage::Pixel>(slot, forward_rc(buffer), viewId, forward_rc(counter), slice);
        });
      } else {
        EmitST([=, texture = pUAV->texture(), viewId = pUAV->viewId()](ArgumentEncodingContext &enc) mutable {
          enc.bindOutputTexture<PipelineStage::Pixel>(slot, forward_rc(texture), viewId);
        });
      }
    }
    for (const auto &[slot, entry] : state_.ComputeStageUAV.UAVs) {
      auto pUAV = entry.View.ptr();
      if (auto buffer = pUAV->buffer()) {
        EmitST([=, buffer = std::move(buffer), viewId = pUAV->viewId(), counter = pUAV->counter(),
              slice = pUAV->bufferSlice()](ArgumentEncodingContext &enc) mutable {
          enc.bindOutputBuffer<PipelineStage::Compute>(slot, forward_rc(buffer), viewId, forward_rc(counter), slice);
        });
      } else {
        EmitST([=, texture = pUAV->texture(), viewId = pUAV->viewId()](ArgumentEncodingContext &enc) mutable {
          enc.bindOutputTexture<PipelineStage::Compute>(slot, forward_rc(texture), viewId);
        });
      }
    }
  }

  bool
  CanSkipCopyForRTV(D3D11RenderTargetView *rtv) const {
    if (!skip_copy_on_clear_deferred_pfv_ || !rtv)
      return false;
    auto *texture = rtv->texturePtr();
    if (!texture || texture->textureType() == WMTTextureType3D)
      return false;
    TextureViewKey key(rtv->viewId());
    return CanSkipCopyOnClearDeferredPFV(
        key.mip_start, key.mip_end, texture->miplevelCount(),
        key.array_start, key.array_end, texture->arrayLength()
    );
  }

  /**
  Emits `ArgumentEncodingContext::promotePixelFormatView` once per command stream for a texture whose deferred
  pixel-format-view usage became necessary (see `Texture::deferPixelFormatView()`), before any use of the view.
  */
  bool
  IsTextureBoundToCurrentPass(Texture *texture) const noexcept {
    if (!texture || cmdbuf_state == CommandBufferState::Idle)
      return false;
    if (cmdbuf_state == CommandBufferState::BlitEncoderActive ||
        cmdbuf_state == CommandBufferState::UpdateBlitEncoderActive ||
        cmdbuf_state == CommandBufferState::ReadbackBlitEncoderActive)
      return false;
    if (cmdbuf_state == CommandBufferState::ComputeEncoderActive ||
        cmdbuf_state == CommandBufferState::ComputePipelineReady) {
      for (const auto &[slot, entry] : state_.ComputeStageUAV.UAVs) {
        if (entry.View && entry.View->texturePtr() == texture)
          return true;
      }
      return false;
    }
    for (unsigned i = 0; i < state_.OutputMerger.NumRTVs; ++i) {
      if (state_.OutputMerger.RTVs[i] && state_.OutputMerger.RTVs[i]->texturePtr() == texture)
        return true;
    }
    if (state_.OutputMerger.DSV && state_.OutputMerger.DSV->texturePtr() == texture)
      return true;
    for (const auto &[slot, entry] : state_.OutputMerger.UAVs) {
      if (entry.View && entry.View->texturePtr() == texture)
        return true;
    }
    return false;
  }

  void
  PromotePixelFormatView(Texture *texture, bool skip_copy = false) {
    if (likely(!texture || !texture->pixelFormatViewPending()))
      return;
    std::erase_if(pixel_format_view_promotions_, [](const Rc<Texture> &t) { return !t->pixelFormatViewPending(); });
    for (auto &t : pixel_format_view_promotions_) {
      if (t.ptr() == texture)
        return;
    }
    InvalidateCurrentPass();
    pixel_format_view_promotions_.push_back(texture);
    EmitOP([texture = Rc<Texture>(texture), skip_copy](ArgumentEncodingContext &enc) mutable {
      enc.promotePixelFormatView(std::move(texture), skip_copy);
    });
  }

  void ResetEncodingContextState() {
    pixel_format_view_promotions_.clear();
    InvalidateCurrentPass(true);
    // TODO: optimize by clearing only bound resource
    EmitST([](ArgumentEncodingContext& enc) {
      enc.clearState();
    });
  }

  void ResetD3D11ContextState() {
    state_ = {};
  }

protected:
  MTLD3D11Device *device;
  CommandBufferState cmdbuf_state = CommandBufferState::Idle;
  CommandBufferState previous_render_pipeline_state = CommandBufferState::Idle;
  SM50_INDEX_BUFFER_FORMAT pipeline_index_format = SM50_INDEX_BUFFER_FORMAT_NONE;
  ContextInternalState &ctx_state;
  ContextInternalState::device_mutex_t &mutex;

  IMTLD3D11RasterizerState *default_rasterizer_state;
  IMTLD3D11DepthStencilState *default_depth_stencil_state;
  IMTLD3D11BlendState *default_blend_state;

public:
  enum class DirtyState {
    DepthStencilState,
    RasterizerState,
    BlendFactor,
    StencilRef,
    Viewport,
    Scissors,
  };

  Flags<DirtyState> dirty_state = 0;

#pragma endregion

protected:
  D3D11ContextState state_;
  D3D11UserDefinedAnnotation annotation_;
  MTLD3D11ContextExt<ContextInternalState> ext_;
  uint64_t max_object_threadgroups_;
  struct LocalGraphicsPSOCacheEntry {
    MTL_GRAPHICS_PIPELINE_DESC key{};
    MTLCompiledGraphicsPipeline *pipeline = nullptr;
    bool valid = false;
  };
  template <typename PipelineT, typename DescT>
  static bool
  TryGetPipelineWithWait(PipelineT *pso, DescT *out, uint32_t wait_us) {
    if (pso->TryGetPipeline(out))
      return true;
    if (!wait_us)
      return false;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(wait_us);
    do {
      dxmt::this_thread::yield();
      if (pso->TryGetPipeline(out))
        return true;
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
  }

  std::array<LocalGraphicsPSOCacheEntry, 256> local_graphics_pso_cache_{};
  WMT::Device mtl_device_;
  bool optimize_state_updates_;
  bool skip_copy_on_clear_deferred_pfv_;
  bool async_pipelines_enabled_ = false;
  uint32_t async_pipeline_wait_us_ = 0;
  std::array<uint64_t, 5> non_pixel_uav_dirty_mask_ = {};

public:
  MTLD3D11DeviceContextImplBase(MTLD3D11Device *pDevice, ContextInternalState &ctx_state, ContextInternalState::device_mutex_t &mutex) :
      MTLD3D11DeviceChild(pDevice),
      device(pDevice),
      ctx_state(ctx_state),
      mutex(mutex),
      state_(),
      annotation_(this),
      ext_(this),
      mtl_device_(pDevice->GetMTLDevice()) {
    pDevice->CreateRasterizerState2(&kDefaultRasterizerDesc, (ID3D11RasterizerState2 **)&default_rasterizer_state);
    pDevice->CreateBlendState1(&kDefaultBlendDesc, (ID3D11BlendState1 **)&default_blend_state);
    pDevice->CreateDepthStencilState(
        &kDefaultDepthStencilDesc, (ID3D11DepthStencilState **)&default_depth_stencil_state
    );
    /* we don't need the extra reference as they are always valid */
    default_rasterizer_state->Release();
    default_blend_state->Release();
    default_depth_stencil_state->Release();

    max_object_threadgroups_ = m_parent->GetDXMTDevice().maxObjectThreadgroups();
    optimize_state_updates_ = Config::getInstance().getOption<bool>("d3d11.optimizeStateUpdates", true);
    skip_copy_on_clear_deferred_pfv_ = Config::getInstance().getOption<bool>("d3d11.skipCopyOnClearDeferredPFV", true);
    async_pipelines_enabled_ =
        Config::getInstance().getOption<bool>("d3d11.asyncPipelines", false) ||
        env::getEnvVar("DXMT_ASYNC_PIPELINES") == "1";
    async_pipeline_wait_us_ = static_cast<uint32_t>(
        std::max(0, Config::getInstance().getOption<int>("d3d11.asyncPipelineWaitUs", 0))
    );
  }
};

template <typename ContextInternalState>
class MTLD3D11ContextExt : public IMTLD3D11ContextExt1 {
  class CachedTemporalScaler {
  public:
    WMTPixelFormat color_pixel_format;
    WMTPixelFormat output_pixel_format;
    WMTPixelFormat depth_pixel_format;
    WMTPixelFormat motion_vector_pixel_format;
    bool auto_exposure;
    uint32_t input_width;
    uint32_t input_height;
    uint32_t output_width;
    uint32_t output_height;
    Rc<TemporalScaler> scaler;
    Rc<Texture> mv_downscaled;
    // The TemporalUpscale call count when this entry was last used.
    uint64_t last_used = 0;
  };
public:
  MTLD3D11ContextExt(MTLD3D11DeviceContextImplBase<ContextInternalState> *context) : ctx_(context){};

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid,
                                           void **ppvObject) final {
    return ctx_->QueryInterface(riid, ppvObject);
  }

  ULONG STDMETHODCALLTYPE AddRef() final { return ctx_->AddRef(); }

  ULONG STDMETHODCALLTYPE Release() final { return ctx_->Release(); }

  WMTPixelFormat GetCorrectMotionVectorFormat(WMTPixelFormat format) {
    switch (format) {
    case WMTPixelFormatRG16Uint:
    case WMTPixelFormatRG16Float:
    case WMTPixelFormatRG16Sint:
    case WMTPixelFormatRG16Snorm:
    case WMTPixelFormatRG16Unorm:
      return WMTPixelFormatRG16Float;
    case WMTPixelFormatRG32Uint:
    case WMTPixelFormatRG32Float:
    case WMTPixelFormatRG32Sint:
      return WMTPixelFormatRG32Float;
    case WMTPixelFormatRGBA16Sint:
    case WMTPixelFormatRGBA16Snorm:
    case WMTPixelFormatRGBA16Uint:
    case WMTPixelFormatRGBA16Unorm:
    case WMTPixelFormatRGBA16Float:
      return WMTPixelFormatRGBA16Float;
    default:
      break;
    }
    return WMTPixelFormatInvalid;
  }

  void STDMETHODCALLTYPE TemporalUpscale(const MTL_TEMPORAL_UPSCALE_D3D11_DESC *pDesc) final {
    std::lock_guard<typename ContextInternalState::device_mutex_t> lock(ctx_->mutex);
    Rc<Texture> input, output, depth, motion_vector, exposure;
    if (!(input = static_cast<D3D11ResourceCommon *>(pDesc->Color)->texture()))
      return;
    if (!(output = static_cast<D3D11ResourceCommon *>(pDesc->Output)->texture()))
      return;
    if (!(depth = static_cast<D3D11ResourceCommon *>(pDesc->Depth)->texture()))
      return;
    if (!(motion_vector = static_cast<D3D11ResourceCommon *>(pDesc->MotionVector)->texture()))
      return;
    if (pDesc->ExposureTexture && !(exposure = static_cast<D3D11ResourceCommon *>(pDesc->ExposureTexture)->texture()))
      return;

    WMTPixelFormat motion_vector_format = GetCorrectMotionVectorFormat(motion_vector->pixelFormat());
    if (motion_vector_format == WMTPixelFormatInvalid) {
      ERR("TemporalUpscale: invalid motion vector format ", motion_vector->pixelFormat());
      return;
    }

    Rc<TemporalScaler> scaler;
    Rc<Texture> mv_downscaled;

    const uint64_t call = ++scaler_calls_;

    for(CachedTemporalScaler& entry: scaler_cache_) {
      if(pDesc->AutoExposure != entry.auto_exposure) continue;
      if(input->width() != entry.input_width) continue;
      if(input->height() != entry.input_height) continue;
      if(output->width() != entry.output_width) continue;
      if(output->height() != entry.output_height) continue;
      if(input->pixelFormat() != entry.color_pixel_format) continue;
      if(output->pixelFormat() != entry.output_pixel_format) continue;
      if(depth->pixelFormat() != entry.depth_pixel_format) continue;
      if(motion_vector_format != entry.motion_vector_pixel_format) continue;
      if(pDesc->MotionVectorInDisplayRes != (entry.mv_downscaled != nullptr)) continue;

      scaler = entry.scaler;
      mv_downscaled = entry.mv_downscaled;
      entry.last_used = call;
      break;
    }

    if (!scaler) {
      CachedTemporalScaler scaler_entry;
      scaler_entry.color_pixel_format = input->pixelFormat();
      scaler_entry.output_pixel_format = output->pixelFormat();
      scaler_entry.depth_pixel_format = depth->pixelFormat();
      scaler_entry.motion_vector_pixel_format = motion_vector_format;
      WMTFXTemporalScalerInfo info;
      info.color_format = scaler_entry.color_pixel_format;
      info.output_format = scaler_entry.output_pixel_format;
      info.depth_format = scaler_entry.depth_pixel_format;
      info.motion_format = motion_vector_format;
      scaler_entry.auto_exposure = pDesc->AutoExposure;
      scaler_entry.input_width = input->width();
      scaler_entry.input_height = input->height();
      scaler_entry.output_width = output->width();
      scaler_entry.output_height = output->height();
      info.auto_exposure = scaler_entry.auto_exposure;
      info.input_width = scaler_entry.input_width;
      info.input_height = scaler_entry.input_height;
      info.output_width = scaler_entry.output_width;
      info.output_height = scaler_entry.output_height;
      info.input_content_properties_enabled = true;
      info.input_content_min_scale = 1.0f;
      info.input_content_max_scale =  3.0f;
      info.requires_synchronous_initialization = true;
      scaler_entry.scaler = new TemporalScaler(ctx_->device->GetMTLDevice(), info);
      if (pDesc->MotionVectorInDisplayRes) {
        WMTTextureInfo tex_info;
        tex_info.width = scaler_entry.input_width;
        tex_info.height = scaler_entry.input_height;
        tex_info.depth = 1;
        tex_info.array_length = 1;
        tex_info.mipmap_level_count = 1;
        tex_info.pixel_format = motion_vector_format;
        tex_info.sample_count = 1;
        tex_info.type = WMTTextureType2D;
        tex_info.usage = WMTTextureUsageShaderRead | WMTTextureUsageShaderWrite;
        tex_info.options = WMTResourceStorageModePrivate;
        scaler_entry.mv_downscaled = new Texture(tex_info, this->ctx_->device->GetMTLDevice());
        mv_downscaled = scaler_entry.mv_downscaled;
        Flags<TextureAllocationFlag> flags;
        flags.set(TextureAllocationFlag::GpuPrivate);
        mv_downscaled->rename(mv_downscaled->allocate(flags));
      }
      scaler = scaler_entry.scaler;
      scaler_entry.last_used = call;
      // A scaler holds history textures at the output size, hundreds of MB at
      // 4K. Each new input or output size (the game's supersampling or window
      // size changing) makes a new one, so keeping every scaler for the life
      // of the context grows memory by gigabytes. When a new scaler is made,
      // drop the cached ones not used for kScalerIdleCalls calls. That is far
      // longer than any frame still in flight, so no command buffer that
      // encoded a dropped scaler is still pending (the queued op also holds
      // its own reference until it is encoded).
      std::erase_if(scaler_cache_, [call](const CachedTemporalScaler &entry) {
        return call - entry.last_used >= kScalerIdleCalls;
      });
      scaler_cache_.push_back(std::move(scaler_entry));
    }

    ctx_->InvalidateCurrentPass();
    ctx_->EmitOP([input = std::move(input), output = std::move(output),
                  depth = std::move(depth),
                  motion_vector = std::move(motion_vector),
                  exposure = std::move(exposure), scaler = std::move(scaler),
                  props =
                      WMTFXTemporalScalerProps{
                          pDesc->InputContentWidth,
                          pDesc->InputContentHeight,
                          (bool)pDesc->InReset,
                          (bool)pDesc->DepthReversed,
                          pDesc->MotionVectorScaleX,
                          pDesc->MotionVectorScaleY,
                          pDesc->JitterOffsetX,
                          pDesc->JitterOffsetY,
                          pDesc->PreExposure,
                      },
                  motion_vector_format, mv_downscaled = std::move(mv_downscaled)
                ](ArgumentEncodingContext &enc) mutable {
      auto mv_view = motion_vector->createView(
          {.format = motion_vector_format,
           .type = WMTTextureType2D,
           .firstMiplevel = 0,
           .miplevelCount = 1,
           .firstArraySlice = 0,
           .arraySize = 1});
      auto &scaler_info = enc.currentFrameStatistics().last_scaler_info;
      scaler_info.type = ScalerType::Temporal;
      scaler_info.auto_exposure = exposure == nullptr;
      scaler_info.input_width = props.input_content_width;
      scaler_info.input_height = props.input_content_height;
      scaler_info.output_width = output->width();
      scaler_info.output_height = output->height();

      scaler_info.motion_vector_highres = mv_downscaled != nullptr;

      if (scaler_info.motion_vector_highres) {
        enc.mv_scale_cmd.dispatch(
            motion_vector, mv_view, mv_downscaled, 0, props.motion_vector_scale_x, props.motion_vector_scale_y
        );
        WMTFXTemporalScalerProps new_props = props;
        new_props.motion_vector_scale_x = 1.0;
        new_props.motion_vector_scale_y = 1.0;
        enc.upscaleTemporal(input, output, depth, mv_downscaled, mv_downscaled->fullView, exposure, scaler, new_props);
      } else {
        enc.upscaleTemporal(input, output, depth, motion_vector, mv_view, exposure, scaler, props);
      }
    });
  }

  void STDMETHODCALLTYPE BeginUAVOverlap() final {
    std::lock_guard<typename ContextInternalState::device_mutex_t> lock(ctx_->mutex);
    ctx_->EmitOP([](ArgumentEncodingContext &enc) {
      enc.setIntrapassBarrierControl(kIntrapassControlBitIgnoreUAVWaW);
    });
  }

  void STDMETHODCALLTYPE EndUAVOverlap() final {
    std::lock_guard<typename ContextInternalState::device_mutex_t> lock(ctx_->mutex);
    ctx_->EmitOP([](ArgumentEncodingContext &enc) {
      enc.setIntrapassBarrierControl(0);
    });
  }

  virtual HRESULT STDMETHODCALLTYPE
  CheckFeatureSupport(MTL_FEATURE Feature, void *pFeatureSupportData, UINT FeatureSupportDataSize) final {
    if (!pFeatureSupportData)
      return E_INVALIDARG;
    switch (Feature) {
    case MTL_FEATURE_METALFX_TEMPORAL_SCALER: {
      if (FeatureSupportDataSize != sizeof(BOOL))
        return E_INVALIDARG;
      *reinterpret_cast<BOOL *>(pFeatureSupportData) = ctx_->device->GetMTLDevice().supportsFXTemporalScaler();
      return S_OK;
    }
    }
    return E_INVALIDARG;
  };

private:

  MTLD3D11DeviceContextImplBase<ContextInternalState> *ctx_;
  std::vector<CachedTemporalScaler> scaler_cache_;
  uint64_t scaler_calls_ = 0;
  static constexpr uint64_t kScalerIdleCalls = 60;
};

struct used_dynamic_buffer {
  Rc<DynamicBuffer> buffer;
  Rc<BufferAllocation> allocation;
  uint32_t suballocation;
  bool latest;
};

struct used_dynamic_lineartexture {
  Rc<DynamicLinearTexture> texture;
  Rc<TextureAllocation> allocation;
  bool latest;
};

class MTLD3D11CommandList : public ManagedDeviceChild<ID3D11CommandList> {
public:
  MTLD3D11CommandList(MTLD3D11Device *pDevice, MTLD3D11CommandListPoolBase *pPool, UINT context_flag) :
      ManagedDeviceChild(pDevice),
      context_flag(context_flag),
      cmdlist_pool(pPool),
      staging_allocator({
          pDevice->GetMTLDevice(),
          StagingBufferResourceOptions(pDevice->GetMTLDevice(), WMTResourceOptionCPUCacheModeWriteCombined),
          kStagingBufferPlaced
      }),
      cpu_command_allocator({}) {};

  ~MTLD3D11CommandList() {
    Reset(false);
  }

  void Recycle() final {
    cmdlist_pool->RecycleCommandList(this);
  }

  void
  Reset(bool keep_warm_blocks = false) {
    auto current_seq_id = m_parent->GetDXMTDevice().queue().CurrentSeqId();

    while (!used_dynamic_buffers.empty()) {
      auto &buffer = used_dynamic_buffers.back();
      buffer.buffer->recycle(current_seq_id, std::move(buffer.allocation));
      used_dynamic_buffers.pop_back();
    }
    while (!used_dynamic_lineartextures.empty()) {
      auto &texture = used_dynamic_lineartextures.back();
      texture.texture->recycle(current_seq_id, std::move(texture.allocation));
      used_dynamic_lineartextures.pop_back();
    }
    read_staging_resources.clear();
    written_staging_resources.clear();
    visibility_query_count = 0;
    issued_visibility_query.clear();
    issued_event_query.clear();
    issued_timestamp_query.clear();
    list.reset();
    if (keep_warm_blocks) {
      staging_allocator.reset_for_reuse();
      cpu_command_allocator.reset_for_reuse();
    } else {
      staging_allocator.free_blocks(~0uLL);
      cpu_command_allocator.free_blocks(~0uLL);
    }

    promote_flush = false;
  };

  HRESULT
  STDMETHODCALLTYPE
  QueryInterface(REFIID riid, void **ppvObject) override {
    if (ppvObject == nullptr)
      return E_POINTER;

    *ppvObject = nullptr;

    if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D11DeviceChild) || riid == __uuidof(ID3D11CommandList)) {
      *ppvObject = ref(this);
      return S_OK;
    }

    if (logQueryInterfaceError(__uuidof(ID3D11CommandList), riid)) {
      WARN("D3D11CommandList: Unknown interface query ", str::format(riid));
    }
    return E_NOINTERFACE;
  }

  UINT
  STDMETHODCALLTYPE
  GetContextFlags() override {
    return context_flag;
  };

#pragma region DeferredContext-related

  template <typename T>
  moveonly_list<T>
  AllocateCommandData(size_t n) {
    return moveonly_list<T>((T *)allocate_cpu_heap(sizeof(T) * n, alignof(T)), n);
  }

  std::tuple<void *, WMT::Buffer, uint64_t>
  AllocateStagingBuffer(size_t size, size_t alignment) {
    auto [block, offset] = staging_allocator.allocate(1, 0, size, alignment);
    return {block.mapped_address ? ptr_add(block.mapped_address, offset) : nullptr, block.buffer, offset};
  }

  bool
  IsStagingBufferManaged() const noexcept {
    return staging_allocator.allocator().is_managed();
  }

  void *
  allocate_cpu_heap(size_t size, size_t alignment) {
    auto [block, offset] = cpu_command_allocator.allocate(1, 0, size, alignment);
    if (unlikely(!block.ptr))
      return nullptr;
    return ptr_add(block.ptr, offset);
  }

  template <typename T>
  T *
  allocate_cpu_heap() {
    return (T *)allocate_cpu_heap(sizeof(T), alignof(T));
  }

  template <CommandWithContext<ArgumentEncodingContext> cmd>
  void Emit(cmd &&fn) {
    list.emit(std::forward<cmd>(fn),
              allocate_cpu_heap(list.calculateCommandSize<cmd>(), 16));
  }

#pragma endregion

#pragma region ImmediateContext-related

  void Execute(ArgumentEncodingContext& ctx) {
    list.execute(ctx);
  };

#pragma endregion

  bool promote_flush = false;

  std::vector<used_dynamic_buffer> used_dynamic_buffers;
  std::vector<used_dynamic_lineartexture> used_dynamic_lineartextures;
  std::vector<Rc<StagingResource>> read_staging_resources;
  std::vector<Rc<StagingResource>> written_staging_resources;
  uint32_t visibility_query_count = 0;
  std::vector<std::pair<Com<MTLD3D11OcclusionQuery>, uint32_t>> issued_visibility_query;
  std::vector<Com<MTLD3D11EventQuery>> issued_event_query;
  std::vector<Com<MTLD3D11TimestampQuery>> issued_timestamp_query;

private:
  UINT context_flag;
  MTLD3D11CommandListPoolBase *cmdlist_pool;

  CommandList<ArgumentEncodingContext> list;

  RingBumpState<StagingBufferBlockAllocator, kStagingBlockSizeForDeferredContext> staging_allocator;
  RingBumpState<HostBufferBlockAllocator, kStagingBlockSizeForDeferredContext, dxmt::null_mutex> cpu_command_allocator; 

};

} // namespace dxmt