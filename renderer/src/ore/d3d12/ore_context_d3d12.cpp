/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/ore/ore_context_d3d12.hpp"
#include "ore_buffer_d3d12.hpp"
#include "ore_texture_d3d12.hpp"
#include "ore_sampler_d3d12.hpp"
#include "ore_shader_module_d3d12.hpp"
#include "ore_pipeline_d3d12.hpp"
#include "ore_bind_group_d3d12.hpp"
#include "ore_bind_group_layout_d3d12.hpp"
#include "ore_compute_d3d12.hpp"
#include "ore_render_pass_d3d12.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/d3d12/render_context_d3d12_impl.hpp"
#include "rive/rive_types.hpp"
#include "ore_d3d12_root_sig.hpp"
#include "../ore_d3d_compile.hpp"

#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <bitset>
#include <cassert>
#include <cstring>
#include <string>

using Microsoft::WRL::ComPtr;

namespace rive::ore
{

// Bytecode per compiled source; D3D12 pipelines take bytecode directly, so
// there are no device objects to share.
class D3D12ShaderCache : public D3DShaderCache<std::vector<uint8_t>>
{};

// ============================================================================
// Enum → DXGI / D3D12 conversion helpers
// (Shared format table with D3D11 but typed for D3D12.)
// ============================================================================

struct D3D12FormatInfo
{
  DXGI_FORMAT resource; // Typeless for depth; typed for colour.
  DXGI_FORMAT srv;      // Shader-resource view format.
  DXGI_FORMAT rtv;      // Render-target view (UNKNOWN for depth).
  DXGI_FORMAT dsv;      // Depth-stencil view (UNKNOWN for colour).
  bool isDepth;
};

static D3D12FormatInfo oreFormatInfoD3D12(TextureFormat fmt)
{
  switch (fmt)
  {
    case TextureFormat::r8unorm:
      return {
          DXGI_FORMAT_R8_UNORM,
          DXGI_FORMAT_R8_UNORM,
          DXGI_FORMAT_R8_UNORM,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::rg8unorm:
      return {
          DXGI_FORMAT_R8G8_UNORM,
          DXGI_FORMAT_R8G8_UNORM,
          DXGI_FORMAT_R8G8_UNORM,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::rgba8unorm:
      return {
          DXGI_FORMAT_R8G8B8A8_UNORM,
          DXGI_FORMAT_R8G8B8A8_UNORM,
          DXGI_FORMAT_R8G8B8A8_UNORM,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::rgba8snorm:
      return {
          DXGI_FORMAT_R8G8B8A8_SNORM,
          DXGI_FORMAT_R8G8B8A8_SNORM,
          DXGI_FORMAT_R8G8B8A8_SNORM,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::bgra8unorm:
      return {
          DXGI_FORMAT_B8G8R8A8_UNORM,
          DXGI_FORMAT_B8G8R8A8_UNORM,
          DXGI_FORMAT_B8G8R8A8_UNORM,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::rgba16float:
      return {
          DXGI_FORMAT_R16G16B16A16_FLOAT,
          DXGI_FORMAT_R16G16B16A16_FLOAT,
          DXGI_FORMAT_R16G16B16A16_FLOAT,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::rg16float:
      return {
          DXGI_FORMAT_R16G16_FLOAT,
          DXGI_FORMAT_R16G16_FLOAT,
          DXGI_FORMAT_R16G16_FLOAT,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::r16float:
      return {
          DXGI_FORMAT_R16_FLOAT,
          DXGI_FORMAT_R16_FLOAT,
          DXGI_FORMAT_R16_FLOAT,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::rgba32float:
      return {
          DXGI_FORMAT_R32G32B32A32_FLOAT,
          DXGI_FORMAT_R32G32B32A32_FLOAT,
          DXGI_FORMAT_R32G32B32A32_FLOAT,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::rg32float:
      return {
          DXGI_FORMAT_R32G32_FLOAT,
          DXGI_FORMAT_R32G32_FLOAT,
          DXGI_FORMAT_R32G32_FLOAT,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::r32float:
      return {
          DXGI_FORMAT_R32_FLOAT,
          DXGI_FORMAT_R32_FLOAT,
          DXGI_FORMAT_R32_FLOAT,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::rgb10a2unorm:
      return {
          DXGI_FORMAT_R10G10B10A2_UNORM,
          DXGI_FORMAT_R10G10B10A2_UNORM,
          DXGI_FORMAT_R10G10B10A2_UNORM,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::r11g11b10float:
      return {
          DXGI_FORMAT_R11G11B10_FLOAT,
          DXGI_FORMAT_R11G11B10_FLOAT,
          DXGI_FORMAT_R11G11B10_FLOAT,
          DXGI_FORMAT_UNKNOWN,
          false};
    // Depth — typeless resource for both DSV and SRV.
    case TextureFormat::depth16unorm:
      return {
          DXGI_FORMAT_R16_TYPELESS,
          DXGI_FORMAT_R16_UNORM,
          DXGI_FORMAT_UNKNOWN,
          DXGI_FORMAT_D16_UNORM,
          true};
    case TextureFormat::depth24plusStencil8:
      return {
          DXGI_FORMAT_R24G8_TYPELESS,
          DXGI_FORMAT_R24_UNORM_X8_TYPELESS,
          DXGI_FORMAT_UNKNOWN,
          DXGI_FORMAT_D24_UNORM_S8_UINT,
          true};
    case TextureFormat::depth32float:
      return {
          DXGI_FORMAT_R32_TYPELESS,
          DXGI_FORMAT_R32_FLOAT,
          DXGI_FORMAT_UNKNOWN,
          DXGI_FORMAT_D32_FLOAT,
          true};
    case TextureFormat::depth32floatStencil8:
      return {
          DXGI_FORMAT_R32G8X24_TYPELESS,
          DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,
          DXGI_FORMAT_UNKNOWN,
          DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
          true};
    case TextureFormat::bc1unorm:
      return {
          DXGI_FORMAT_BC1_UNORM,
          DXGI_FORMAT_BC1_UNORM,
          DXGI_FORMAT_UNKNOWN,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::bc3unorm:
      return {
          DXGI_FORMAT_BC3_UNORM,
          DXGI_FORMAT_BC3_UNORM,
          DXGI_FORMAT_UNKNOWN,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::bc7unorm:
      return {
          DXGI_FORMAT_BC7_UNORM,
          DXGI_FORMAT_BC7_UNORM,
          DXGI_FORMAT_UNKNOWN,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::etc2rgb8:
    case TextureFormat::etc2rgba8:
    case TextureFormat::astc4x4:
    case TextureFormat::astc6x6:
    case TextureFormat::astc8x8:
      RIVE_UNREACHABLE();
    case TextureFormat::r32uint:
      return {
          DXGI_FORMAT_R32_UINT,
          DXGI_FORMAT_R32_UINT,
          DXGI_FORMAT_R32_UINT,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::rg32uint:
      return {
          DXGI_FORMAT_R32G32_UINT,
          DXGI_FORMAT_R32G32_UINT,
          DXGI_FORMAT_R32G32_UINT,
          DXGI_FORMAT_UNKNOWN,
          false};
    case TextureFormat::rgba8uint:
      return {
          DXGI_FORMAT_R8G8B8A8_UINT,
          DXGI_FORMAT_R8G8B8A8_UINT,
          DXGI_FORMAT_R8G8B8A8_UINT,
          DXGI_FORMAT_UNKNOWN,
          false};
  }
  RIVE_UNREACHABLE();
}

static D3D12_FILTER oreFilterToD3D12(
    Filter min,
    Filter mag,
    Filter mip,
    CompareFunction compare,
    uint32_t aniso)
{
  bool isComp = (compare != CompareFunction::none);
  if (aniso > 1)
    return isComp ? D3D12_FILTER_COMPARISON_ANISOTROPIC
                  : D3D12_FILTER_ANISOTROPIC;
  if (min == Filter::linear && mag == Filter::linear && mip == Filter::linear)
    return isComp ? D3D12_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR
                  : D3D12_FILTER_MIN_MAG_MIP_LINEAR;
  if (min == Filter::linear && mag == Filter::linear && mip == Filter::nearest)
    return isComp ? D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT
                  : D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
  if (min == Filter::linear && mag == Filter::nearest && mip == Filter::linear)
    return isComp ? D3D12_FILTER_COMPARISON_MIN_LINEAR_MAG_POINT_MIP_LINEAR
                  : D3D12_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR;
  if (min == Filter::linear && mag == Filter::nearest && mip == Filter::nearest)
    return isComp ? D3D12_FILTER_COMPARISON_MIN_LINEAR_MAG_MIP_POINT
                  : D3D12_FILTER_MIN_LINEAR_MAG_MIP_POINT;
  if (min == Filter::nearest && mag == Filter::linear && mip == Filter::linear)
    return isComp ? D3D12_FILTER_COMPARISON_MIN_POINT_MAG_MIP_LINEAR
                  : D3D12_FILTER_MIN_POINT_MAG_MIP_LINEAR;
  if (min == Filter::nearest && mag == Filter::linear && mip == Filter::nearest)
    return isComp ? D3D12_FILTER_COMPARISON_MIN_POINT_MAG_LINEAR_MIP_POINT
                  : D3D12_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT;
  if (min == Filter::nearest && mag == Filter::nearest && mip == Filter::linear)
    return isComp ? D3D12_FILTER_COMPARISON_MIN_MAG_POINT_MIP_LINEAR
                  : D3D12_FILTER_MIN_MAG_POINT_MIP_LINEAR;
  return isComp ? D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT
                : D3D12_FILTER_MIN_MAG_MIP_POINT;
}

static D3D12_TEXTURE_ADDRESS_MODE oreWrapToD3D12(WrapMode mode)
{
  switch (mode)
  {
    case WrapMode::repeat:
      return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    case WrapMode::mirrorRepeat:
      return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
    case WrapMode::clampToEdge:
      return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
  }
  RIVE_UNREACHABLE();
}

static D3D12_COMPARISON_FUNC oreCompareFunctionToD3D12(CompareFunction fn)
{
  switch (fn)
  {
    case CompareFunction::none:
    case CompareFunction::never:
      return D3D12_COMPARISON_FUNC_NEVER;
    case CompareFunction::less:
      return D3D12_COMPARISON_FUNC_LESS;
    case CompareFunction::equal:
      return D3D12_COMPARISON_FUNC_EQUAL;
    case CompareFunction::lessEqual:
      return D3D12_COMPARISON_FUNC_LESS_EQUAL;
    case CompareFunction::greater:
      return D3D12_COMPARISON_FUNC_GREATER;
    case CompareFunction::notEqual:
      return D3D12_COMPARISON_FUNC_NOT_EQUAL;
    case CompareFunction::greaterEqual:
      return D3D12_COMPARISON_FUNC_GREATER_EQUAL;
    case CompareFunction::always:
      return D3D12_COMPARISON_FUNC_ALWAYS;
  }
  RIVE_UNREACHABLE();
}

static D3D12_BLEND oreBlendFactorToD3D12(BlendFactor f)
{
  switch (f)
  {
    case BlendFactor::zero:
      return D3D12_BLEND_ZERO;
    case BlendFactor::one:
      return D3D12_BLEND_ONE;
    case BlendFactor::srcColor:
      return D3D12_BLEND_SRC_COLOR;
    case BlendFactor::oneMinusSrcColor:
      return D3D12_BLEND_INV_SRC_COLOR;
    case BlendFactor::srcAlpha:
      return D3D12_BLEND_SRC_ALPHA;
    case BlendFactor::oneMinusSrcAlpha:
      return D3D12_BLEND_INV_SRC_ALPHA;
    case BlendFactor::dstColor:
      return D3D12_BLEND_DEST_COLOR;
    case BlendFactor::oneMinusDstColor:
      return D3D12_BLEND_INV_DEST_COLOR;
    case BlendFactor::dstAlpha:
      return D3D12_BLEND_DEST_ALPHA;
    case BlendFactor::oneMinusDstAlpha:
      return D3D12_BLEND_INV_DEST_ALPHA;
    case BlendFactor::srcAlphaSaturated:
      return D3D12_BLEND_SRC_ALPHA_SAT;
    case BlendFactor::blendColor:
      return D3D12_BLEND_BLEND_FACTOR;
    case BlendFactor::oneMinusBlendColor:
      return D3D12_BLEND_INV_BLEND_FACTOR;
  }
  RIVE_UNREACHABLE();
}

static D3D12_BLEND_OP oreBlendOpToD3D12(BlendOp op)
{
  switch (op)
  {
    case BlendOp::add:
      return D3D12_BLEND_OP_ADD;
    case BlendOp::subtract:
      return D3D12_BLEND_OP_SUBTRACT;
    case BlendOp::reverseSubtract:
      return D3D12_BLEND_OP_REV_SUBTRACT;
    case BlendOp::min:
      return D3D12_BLEND_OP_MIN;
    case BlendOp::max:
      return D3D12_BLEND_OP_MAX;
  }
  RIVE_UNREACHABLE();
}

static D3D12_STENCIL_OP oreStencilOpToD3D12(StencilOp op)
{
  switch (op)
  {
    case StencilOp::keep:
      return D3D12_STENCIL_OP_KEEP;
    case StencilOp::zero:
      return D3D12_STENCIL_OP_ZERO;
    case StencilOp::replace:
      return D3D12_STENCIL_OP_REPLACE;
    case StencilOp::incrementClamp:
      return D3D12_STENCIL_OP_INCR_SAT;
    case StencilOp::decrementClamp:
      return D3D12_STENCIL_OP_DECR_SAT;
    case StencilOp::invert:
      return D3D12_STENCIL_OP_INVERT;
    case StencilOp::incrementWrap:
      return D3D12_STENCIL_OP_INCR;
    case StencilOp::decrementWrap:
      return D3D12_STENCIL_OP_DECR;
  }
  RIVE_UNREACHABLE();
}

static UINT8 oreColorWriteMaskToD3D12(ColorWriteMask mask)
{
  UINT8 d3d = 0;
  if ((mask & ColorWriteMask::red) != ColorWriteMask::none)
    d3d |= D3D12_COLOR_WRITE_ENABLE_RED;
  if ((mask & ColorWriteMask::green) != ColorWriteMask::none)
    d3d |= D3D12_COLOR_WRITE_ENABLE_GREEN;
  if ((mask & ColorWriteMask::blue) != ColorWriteMask::none)
    d3d |= D3D12_COLOR_WRITE_ENABLE_BLUE;
  if ((mask & ColorWriteMask::alpha) != ColorWriteMask::none)
    d3d |= D3D12_COLOR_WRITE_ENABLE_ALPHA;
  return d3d;
}

static DXGI_FORMAT oreVertexFormatToDXGI12(VertexFormat fmt)
{
  switch (fmt)
  {
    case VertexFormat::float1:
      return DXGI_FORMAT_R32_FLOAT;
    case VertexFormat::float2:
      return DXGI_FORMAT_R32G32_FLOAT;
    case VertexFormat::float3:
      return DXGI_FORMAT_R32G32B32_FLOAT;
    case VertexFormat::float4:
      return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case VertexFormat::uint8x4:
      return DXGI_FORMAT_R8G8B8A8_UINT;
    case VertexFormat::sint8x4:
      return DXGI_FORMAT_R8G8B8A8_SINT;
    case VertexFormat::unorm8x4:
      return DXGI_FORMAT_R8G8B8A8_UNORM;
    case VertexFormat::snorm8x4:
      return DXGI_FORMAT_R8G8B8A8_SNORM;
    case VertexFormat::uint16x2:
      return DXGI_FORMAT_R16G16_UINT;
    case VertexFormat::sint16x2:
      return DXGI_FORMAT_R16G16_SINT;
    case VertexFormat::unorm16x2:
      return DXGI_FORMAT_R16G16_UNORM;
    case VertexFormat::snorm16x2:
      return DXGI_FORMAT_R16G16_SNORM;
    case VertexFormat::uint16x4:
      return DXGI_FORMAT_R16G16B16A16_UINT;
    case VertexFormat::sint16x4:
      return DXGI_FORMAT_R16G16B16A16_SINT;
    case VertexFormat::float16x2:
      return DXGI_FORMAT_R16G16_FLOAT;
    case VertexFormat::float16x4:
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case VertexFormat::uint32:
      return DXGI_FORMAT_R32_UINT;
  }
  RIVE_UNREACHABLE();
}

static D3D12_PRIMITIVE_TOPOLOGY oreTopologyToD3D12(PrimitiveTopology t)
{
  switch (t)
  {
    case PrimitiveTopology::pointList:
      return D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
    case PrimitiveTopology::lineList:
      return D3D_PRIMITIVE_TOPOLOGY_LINELIST;
    case PrimitiveTopology::lineStrip:
      return D3D_PRIMITIVE_TOPOLOGY_LINESTRIP;
    case PrimitiveTopology::triangleList:
      return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    case PrimitiveTopology::triangleStrip:
      return D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
  }
  RIVE_UNREACHABLE();
}

static D3D12_PRIMITIVE_TOPOLOGY_TYPE oreTopologyTypeToD3D12(PrimitiveTopology t)
{
  switch (t)
  {
    case PrimitiveTopology::pointList:
      return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
    case PrimitiveTopology::lineList:
    case PrimitiveTopology::lineStrip:
      return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
    case PrimitiveTopology::triangleList:
    case PrimitiveTopology::triangleStrip:
      return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  }
  RIVE_UNREACHABLE();
}

// ============================================================================
// Context — public method definitions (D3D12-only builds)
// When both D3D11 and D3D12 are compiled, the combined
// ore_context_d3d11_d3d12.cpp file provides these methods with dispatch.
// ============================================================================

ContextD3D12::~ContextD3D12()
{
  for (const D3D12WaitingRead& waiting : m_d3dWaitingReads)
    waiting.read->failOnDevice();
  m_dispatchBounds = {};
}

// ============================================================================
// ContextD3D12::Make
// ============================================================================

// The most samples the device takes in every format a script multisamples.
static uint32_t measureMaxSamples(ID3D12Device* device)
{
  for (UINT count : {8u, 4u, 2u})
  {
    bool everyFormat = true;
    for (TextureFormat format : kMultisampledFormats)
    {
      const D3D12FormatInfo info = oreFormatInfoD3D12(format);
      D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels = {};
      levels.Format = info.isDepth ? info.dsv : info.rtv;
      levels.SampleCount = count;
      everyFormat = everyFormat &&
                    SUCCEEDED(device->CheckFeatureSupport(
                        D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS,
                        &levels,
                        sizeof(levels))) &&
                    levels.NumQualityLevels > 0;
    }
    if (everyFormat)
      return count;
  }
  return 1;
}

std::unique_ptr<ContextD3D12> ContextD3D12::Make(
    rcp<rive::gpu::D3D12ResourceManager> manager,
    ID3D12Device* device)
{
  auto ctx = std::unique_ptr<ContextD3D12>(new ContextD3D12(manager));
  ctx->m_d3dDevice = device;
  ctx->m_d3dShaderCache = std::make_shared<D3D12ShaderCache>();
  [[maybe_unused]] HRESULT hr;

  // Root signatures are per-pipeline (RFC v5 §3.2.2). Each pipeline
  // builds its own from its `ore::BindingMap` via `buildPerPipeline-
  // RootSig` at `d3d12MakePipeline` time; the render pass binds that
  // sig at `setPipeline` when it differs from the currently-bound
  // one. No context-wide root signature is needed.

  // --- CPU-visible heaps ---
  // CPU-only heaps start at these sizes and grow by the same again when
  // full.
  ctx->m_d3dCpuSrvSlots = make_rcp<D3D12DescriptorSlots>(
      device,
      D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
      1024);
  ctx->m_d3dCpuRtvSlots = make_rcp<D3D12DescriptorSlots>(
      device,
      D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
      256);
  ctx->m_d3dCpuDsvSlots = make_rcp<D3D12DescriptorSlots>(
      device,
      D3D12_DESCRIPTOR_HEAP_TYPE_DSV,
      64);
  ctx->m_d3dCpuSamplerSlots = make_rcp<D3D12DescriptorSlots>(
      device,
      D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,
      256);

  // --- GPU-visible heaps, taken at the first beginFrame ---
  ctx->m_d3dGpuSrvHeap.pool = make_rcp<gpu::D3D12DescriptorHeapPool>(
      manager,
      kGpuSrvHeapSize,
      D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
      D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
  ctx->m_d3dGpuSrvHeap.size = kGpuSrvHeapSize;
  ctx->m_d3dGpuSamplerHeap.pool = make_rcp<gpu::D3D12DescriptorHeapPool>(
      manager,
      kGpuSamplerHeapSize,
      D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,
      D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE);
  ctx->m_d3dGpuSamplerHeap.size = kGpuSamplerHeapSize;

  // --- Null SRV (2D texture, for unused descriptor-table slots) ---
  {
    ctx->m_d3dNullSrvSlot = ctx->m_d3dCpuSrvSlots->take();
    D3D12_CPU_DESCRIPTOR_HANDLE handle = ctx->m_d3dNullSrvSlot.handle();
    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(nullptr, &srvDesc, handle);
  }

  // --- Null UAV, which the second binding tier wants in every unused slot
  // of a writable range ---
  {
    ctx->m_d3dNullUavSlot = ctx->m_d3dCpuSrvSlots->take();
    D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
    uavDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device->CreateUnorderedAccessView(
        nullptr,
        nullptr,
        &uavDesc,
        ctx->m_d3dNullUavSlot.handle());
  }

  // --- Null Sampler ---
  {
    ctx->m_d3dNullSamplerSlot = ctx->m_d3dCpuSamplerSlots->take();
    D3D12_CPU_DESCRIPTOR_HANDLE handle = ctx->m_d3dNullSamplerSlot.handle();
    D3D12_SAMPLER_DESC sampDesc = {};
    sampDesc.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    sampDesc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampDesc.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampDesc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampDesc.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampDesc.MaxLOD = D3D12_FLOAT32_MAX;
    device->CreateSampler(&sampDesc, handle);
  }

  // --- Features ---
  Features& f = ctx->m_features;
  f.colorBufferFloat = true;
  f.colorBufferHalfFloat = true;
  f.colorBufferPackedFloat = true;
  f.integerTextures = true;
  f.perTargetBlend = true;
  f.perTargetWriteMask = true;
  f.textureViewSampling = true;
  f.drawBaseInstance = true;
  f.depthBiasClamp = true;
  f.depthClipControl = true;
  f.float32Filterable = true;
  f.anisotropicFiltering = true;
  f.texture3D = true;
  f.depthSlice = true;
  f.textureArrays = true;
  f.multisampledTextureRead = true;
  // Direct3D reads zeros past the end of a buffer.
  f.boundsDraws = true;
  // Both or neither. The first binding tier holds too few writable views.
  D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
  if (SUCCEEDED(device->CheckFeatureSupport(
          D3D12_FEATURE_D3D12_OPTIONS,
          &options,
          sizeof(options))) &&
      options.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_2)
  {
    f.computeShaders = true;
    f.storageBuffers = true;
    f.indirectDraw = true;
    f.indirectDispatch = true;
    f.maxComputeWorkgroupSizeX = D3D12_CS_THREAD_GROUP_MAX_X;
    f.maxComputeWorkgroupSizeY = D3D12_CS_THREAD_GROUP_MAX_Y;
    f.maxComputeWorkgroupSizeZ = D3D12_CS_THREAD_GROUP_MAX_Z;
    f.maxComputeInvocationsPerWorkgroup =
        D3D12_CS_THREAD_GROUP_MAX_THREADS_PER_GROUP;
    f.maxComputeWorkgroupStorageSize = D3D12_CS_TGSM_REGISTER_COUNT * 4;
    f.maxComputeWorkgroupsPerDimension =
        D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
    clampComputeLimits(f);
    // Every storage format has to take a typed view a shader stores to.
    f.storageTextures = true;
    for (TextureFormat format : kStorageTextureFormats)
    {
      D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {};
      support.Format = oreFormatInfoD3D12(format).srv;
      if (FAILED(device->CheckFeatureSupport(
              D3D12_FEATURE_FORMAT_SUPPORT,
              &support,
              sizeof(support))) ||
          (support.Support1 &
           D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) == 0)
      {
        f.storageTextures = false;
      }
    }
    // The r32 formats are the ones every device loads through such a view.
    f.storageTextureRead = f.storageTextures;
  }
  f.textureCopy = true;
  f.textureCopyPastLevelEdge = true;
  f.bufferReadback = true;
  f.textureReadback = true;
  f.bc = true;
  f.etc2 = false;
  f.astc = false;
  f.maxColorAttachments = kMaxColorAttachments;
  f.maxTextureSize2D = 16384;
  f.maxTextureSizeCube = 16384;
  f.maxTextureSize3D = 2048;
  f.maxUniformBufferSize = 65536;
  f.maxVertexAttributes = 16;
  f.maxSamplers = 16;
  f.maxSamples = measureMaxSamples(device);

  return ctx;
}

// ============================================================================
// beginFrame / endFrame / waitForGPU
// ============================================================================

void ContextD3D12::beginFrame(const FrameDescriptor& desc)
{
#if defined(ORE_BACKEND_D3D12)
  m_d3dCmdList = static_cast<ID3D12GraphicsCommandList*>(
      desc.externalCommandBuffer);
  if (m_d3dCmdList == nullptr)
  {
    // A host that opened the frame without a command list; the frame's
    // passes fail through lastError instead of dereferencing null.
    setLastError("Ore D3D12: beginFrame needs an external command list");
    return;
  }

  // Heaps and released resources are reused once the GPU is past the frame
  // that used them, so the frame being recorded has to be past the safe
  // one. Without that nothing can tell when they're free, and two frames in
  // one list could share a heap, so the frame is refused and its passes
  // fail through lastError.
  if (desc.currentFrameNumber <= desc.safeFrameNumber)
  {
    setLastError(
        "Ore D3D12: beginFrame needs currentFrameNumber (%llu) "
        "past safeFrameNumber (%llu)",
        static_cast<unsigned long long>(desc.currentFrameNumber),
        static_cast<unsigned long long>(desc.safeFrameNumber));
    m_d3dCmdList = nullptr;
    return;
  }

  // Move the shared manager to this frame before recording, like the Vulkan
  // backend, so anything released while recording waits for this frame to
  // be safe. Otherwise it's stamped with core's last flush, or deleted
  // straight away when the GPU was idle, while this list still uses it.
  // Each number only moves forward, since core's flush may already know a
  // later one, and a frame the manager already counts as finished can't be
  // recorded.
  if (desc.currentFrameNumber <= m_manager->safeFrameNumber())
  {
    setLastError(
        "Ore D3D12: beginFrame currentFrameNumber (%llu) is "
        "already safe (%llu)",
        static_cast<unsigned long long>(desc.currentFrameNumber),
        static_cast<unsigned long long>(m_manager->safeFrameNumber()));
    m_d3dCmdList = nullptr;
    return;
  }
  m_manager->advanceFrameNumberAtLeast(
      desc.currentFrameNumber,
      desc.safeFrameNumber);
  // Set only once accepted, since buffers recycle backings by these.
  m_currentFrameNumber = desc.currentFrameNumber;
  m_safeFrameNumber = desc.safeFrameNumber;
  d3d12SettleReads();
  m_d3dProfileSlot = kD3D12ProfileSlots;
  m_d3dProfileQuery = UINT32_MAX;
  if (gpuProfiling())
  {
    d3d12BeginProfileFrame(desc);
  }
  else
  {
    // Frames left pending when profiling stops would publish stale rows
    // once it resumes.
    for (D3D12ProfileSlot& slot : m_d3dProfileSlots)
      slot.pending = false;
  }
  // This frame takes the copies queued with none open.
  for (D3D12WaitingRead& waiting : m_d3dWaitingReads)
  {
    if (waiting.frame == kD3D12NoFrame)
      waiting.frame = desc.currentFrameNumber;
  }

  // Frames keep appending to these, and a heap is swapped only where it
  // fills, so a replay never gets less room than it needs.
  if (m_d3dGpuSrvHeap.heap == nullptr)
  {
    m_d3dGpuSrvHeap.heap = m_d3dGpuSrvHeap.pool->acquire();
    m_d3dGpuSamplerHeap.heap = m_d3dGpuSamplerHeap.pool->acquire();
  }
  // Root sig is bound by `RenderPass::setPipeline` at the first pipeline
  // use — every pipeline ships with its own (RFC v5 §3.2.2).
  d3d12SetGpuHeaps();
  ++m_d3dFrameSerial;
  m_d3dPassOpen = false;
  m_d3dComputeOpen = false;

  // Record uploads staged while no frame was open onto this frame's list.
  d3d12FlushPendingTextureUploads();
  d3d12FlushPendingStorageCopies();
#endif
}

void ContextD3D12::waitForGPU() {}

void ContextD3D12::flushGpuPassTimings()
{
#if defined(ORE_BACKEND_D3D12)
  bool pending = false;
  for (const D3D12ProfileSlot& slot : m_d3dProfileSlots)
  {
    pending = pending || slot.pending;
  }
  if (!pending)
  {
    return;
  }
  // The fence lands once the queue has run all it was handed before it.
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  const bool landed = m_d3dProfileQueue != nullptr &&
                      SUCCEEDED(m_d3dDevice->CreateFence(
                          0,
                          D3D12_FENCE_FLAG_NONE,
                          IID_PPV_ARGS(&fence))) &&
                      SUCCEEDED(m_d3dProfileQueue->Signal(fence.Get(), 1)) &&
                      SUCCEEDED(fence->SetEventOnCompletion(1, nullptr));
  for (uint32_t i = 0; i < kD3D12ProfileSlots; ++i)
  {
    D3D12ProfileSlot& slot = m_d3dProfileSlots[i];
    if (slot.pending && landed)
    {
      d3d12ResolveProfileSlot(i);
    }
    // Left pending, it would publish into whatever is measured next.
    slot.pending = false;
  }
#endif
}

void ContextD3D12::endFrame()
{
#if defined(ORE_BACKEND_D3D12)
  // A pass left open still holds its storage buffers out of their rest
  // state.
  if (m_d3dCmdList != nullptr)
    d3d12RestStorage();
  if (m_d3dCmdList != nullptr && m_d3dProfileSlot != kD3D12ProfileSlots)
  {
    // A pass left open would leave its closing query unwritten.
    d3d12EndProfilePass();
    const D3D12ProfileSlot& slot = m_d3dProfileSlots[m_d3dProfileSlot];
    const UINT first = m_d3dProfileSlot * kD3D12ProfilePassesPerSlot * 2;
    if (!slot.labels.empty())
    {
      m_d3dCmdList->ResolveQueryData(
          m_d3dProfileHeap.Get(),
          D3D12_QUERY_TYPE_TIMESTAMP,
          first,
          static_cast<UINT>(slot.labels.size() * 2),
          m_d3dProfileReadback.Get(),
          first * sizeof(UINT64));
    }
  }
  if (!m_d3dCopyScratchUsed)
    m_d3dCopyScratch = nullptr;
  m_d3dCopyScratchUsed = false;
  // The list belongs to the host's frame; a pass begun after this frame
  // must fail the beginRenderPass guard, not record onto a retired list.
  m_d3dCmdList = nullptr;
#endif
}

#if defined(ORE_BACKEND_D3D12)
void ContextD3D12::d3d12QueuePendingTextureUpload(
    D3D12PendingTextureUpload pending)
{
  m_d3dPendingUploads.push_back(std::move(pending));
}

void ContextD3D12::d3d12FlushPendingTextureUploads()
{
  if (m_d3dPendingUploads.empty())
    return;
  // Only reachable with a live list: beginFrame and beginRenderPass drain.
  assert(m_d3dCmdList != nullptr);

  for (auto& pu : m_d3dPendingUploads)
  {
    if (pu.copyToBuffer != nullptr)
    {
      d3d12FlushPendingStorageCopies(pu.storageCopiesBefore);
      d3d12CopyTextureToBuffer(
          pu.copySource,
          pu.copySize,
          static_cast<BufferD3D12*>(pu.copyToBuffer.get()),
          pu.copyLayout);
      continue;
    }
    if (pu.copyFrom != nullptr)
    {
      d3d12CopyTexture(pu.copySource, pu.copyDestination, pu.copySize);
      continue;
    }
    auto* tex = lite_rtti_cast<TextureD3D12*>(pu.texture.get());
    auto* staging = lite_rtti_cast<BufferD3D12*>(pu.staging.get());
    if (tex == nullptr || staging == nullptr || tex->m_d3dTexture == nullptr)
      continue;

    if (tex->m_d3dCurrentState != D3D12_RESOURCE_STATE_COPY_DEST)
    {
      D3D12_RESOURCE_BARRIER barrier = {};
      barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      barrier.Transition.pResource = tex->m_d3dTexture.Get();
      barrier.Transition.StateBefore = tex->m_d3dCurrentState;
      barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
      barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
      m_d3dCmdList->ResourceBarrier(1, &barrier);
      tex->m_d3dCurrentState = D3D12_RESOURCE_STATE_COPY_DEST;
    }

    D3D12_TEXTURE_COPY_LOCATION dstLoc = {};
    dstLoc.pResource = tex->m_d3dTexture.Get();
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dstLoc.SubresourceIndex = pu.subresource;

    D3D12_TEXTURE_COPY_LOCATION srcLoc = {};
    srcLoc.pResource = staging->m_d3dBuffer.Get();
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    srcLoc.PlacedFootprint = pu.footprint;

    m_d3dCmdList->CopyTextureRegion(
        &dstLoc,
        pu.dstX,
        pu.dstY,
        pu.dstZ,
        &srcLoc,
        nullptr);

    // Leave it sample-ready so render passes need no explicit barrier.
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = tex->m_d3dTexture.Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = kD3D12ShaderResourceStates;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    m_d3dCmdList->ResourceBarrier(1, &barrier);
    tex->m_d3dCurrentState = kD3D12ShaderResourceStates;
  }

  // Purgatory keeps the staging buffers alive until safeFrameNumber.
  m_d3dPendingUploads.clear();
}

// A transition, or the wait for a write to land when the buffer stays
// writable.
static void d3d12MoveStorage(
    ID3D12GraphicsCommandList* list,
    ID3D12Resource* resource,
    D3D12_RESOURCE_STATES& current,
    D3D12_RESOURCE_STATES state)
{
  D3D12_RESOURCE_BARRIER barrier = {};
  if (current != state)
  {
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.StateBefore = current;
    barrier.Transition.StateAfter = state;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    current = state;
  }
  else if (state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
  {
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    barrier.UAV.pResource = resource;
  }
  else
  {
    return;
  }
  list->ResourceBarrier(1, &barrier);
}

bool ContextD3D12::d3d12CreateProfileHeap()
{
  if (m_d3dProfileQueue == nullptr)
  {
    return false;
  }
  const UINT count = kD3D12ProfileSlots * kD3D12ProfilePassesPerSlot * 2;
  D3D12_QUERY_HEAP_DESC heap = {};
  heap.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
  heap.Count = count;
  D3D12_HEAP_PROPERTIES memory = {};
  memory.Type = D3D12_HEAP_TYPE_READBACK;
  D3D12_RESOURCE_DESC buffer = {};
  buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  buffer.Width = count * sizeof(UINT64);
  buffer.Height = 1;
  buffer.DepthOrArraySize = 1;
  buffer.MipLevels = 1;
  buffer.SampleDesc.Count = 1;
  buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  if (FAILED(m_d3dDevice->CreateQueryHeap(
          &heap,
          IID_PPV_ARGS(&m_d3dProfileHeap))) ||
      FAILED(m_d3dDevice->CreateCommittedResource(
          &memory,
          D3D12_HEAP_FLAG_NONE,
          &buffer,
          D3D12_RESOURCE_STATE_COPY_DEST,
          nullptr,
          IID_PPV_ARGS(&m_d3dProfileReadback))))
  {
    m_d3dProfileHeap = nullptr;
    m_d3dProfileReadback = nullptr;
    return false;
  }
  return true;
}

void ContextD3D12::d3d12BeginProfileFrame(const FrameDescriptor& desc)
{
  if (m_d3dProfileHeap == nullptr)
  {
    if (m_d3dProfileUnavailable)
    {
      return;
    }
    if (!d3d12CreateProfileHeap())
    {
      m_d3dProfileUnavailable = true;
      fprintf(
          stderr,
          "[ore gpu] this device cannot time passes, so no profile "
          "will print\n");
      return;
    }
  }
  for (uint32_t i = 0; i < kD3D12ProfileSlots; ++i)
  {
    if (m_d3dProfileSlots[i].pending &&
        m_d3dProfileSlots[i].frameNumber <= desc.safeFrameNumber)
    {
      d3d12ResolveProfileSlot(i);
    }
  }
  const uint32_t index = static_cast<uint32_t>(
      desc.currentFrameNumber % kD3D12ProfileSlots);
  D3D12ProfileSlot& slot = m_d3dProfileSlots[index];
  if (slot.pending)
  {
    // A host frame can open more than one of ours, which share its slot.
    if (slot.frameNumber == desc.currentFrameNumber)
    {
      m_d3dProfileSlot = index;
    }
    return;
  }
  slot.frameNumber = desc.currentFrameNumber;
  slot.tag = gpuProfileTag();
  slot.pending = true;
  slot.labels.clear();
  m_d3dProfileSlot = index;
}

void ContextD3D12::d3d12ResolveProfileSlot(uint32_t index)
{
  D3D12ProfileSlot& slot = m_d3dProfileSlots[index];
  slot.pending = false;
  std::vector<GpuPassTiming> rows;
  UINT64 frequency = 0;
  const size_t first = static_cast<size_t>(index) * kD3D12ProfilePassesPerSlot *
                       2 * sizeof(UINT64);
  const D3D12_RANGE read = {
      first,
      first + slot.labels.size() * 2 * sizeof(UINT64)};
  void* mapped = nullptr;
  if (!slot.labels.empty() &&
      SUCCEEDED(m_d3dProfileQueue->GetTimestampFrequency(&frequency)) &&
      frequency != 0 && SUCCEEDED(m_d3dProfileReadback->Map(0, &read, &mapped)))
  {
    const UINT64* stamps = reinterpret_cast<const UINT64*>(
        static_cast<const uint8_t*>(mapped) + first);
    rows.reserve(slot.labels.size());
    for (size_t i = 0; i < slot.labels.size(); ++i)
    {
      rows.push_back(
          {std::move(slot.labels[i]),
           static_cast<double>(stamps[i * 2 + 1] - stamps[i * 2]) * 1000.0 /
               static_cast<double>(frequency)});
    }
    const D3D12_RANGE written = {0, 0};
    m_d3dProfileReadback->Unmap(0, &written);
  }
  publishGpuPassTimings(rows, slot.tag);
}

void ContextD3D12::d3d12BeginProfilePass(std::string label)
{
  if (m_d3dProfileSlot == kD3D12ProfileSlots || m_d3dCmdList == nullptr)
  {
    return;
  }
  D3D12ProfileSlot& slot = m_d3dProfileSlots[m_d3dProfileSlot];
  if (slot.labels.size() >= kD3D12ProfilePassesPerSlot)
  {
    if (!m_d3dProfileOverflowWarned)
    {
      m_d3dProfileOverflowWarned = true;
      fprintf(
          stderr,
          "[ore gpu] passes past %u in a frame go unmeasured\n",
          kD3D12ProfilePassesPerSlot);
    }
    return;
  }
  m_d3dProfileQuery = (m_d3dProfileSlot * kD3D12ProfilePassesPerSlot +
                       static_cast<uint32_t>(slot.labels.size())) *
                      2;
  slot.labels.push_back(std::move(label));
  // A timestamp query has no BeginQuery: EndQuery is where it stamps.
  m_d3dCmdList->EndQuery(
      m_d3dProfileHeap.Get(),
      D3D12_QUERY_TYPE_TIMESTAMP,
      m_d3dProfileQuery);
}

void ContextD3D12::d3d12EndProfilePass()
{
  if (m_d3dProfileQuery != UINT32_MAX && m_d3dCmdList != nullptr)
  {
    m_d3dCmdList->EndQuery(
        m_d3dProfileHeap.Get(),
        D3D12_QUERY_TYPE_TIMESTAMP,
        m_d3dProfileQuery + 1);
  }
  m_d3dProfileQuery = UINT32_MAX;
}

void ContextD3D12::d3d12ClosePass(uint64_t frameSerial)
{
  if (frameSerial != m_d3dFrameSerial)
    return;
  d3d12EndProfilePass();
  if (m_d3dCmdList != nullptr)
    d3d12RestStorage();
  m_d3dPassOpen = false;
  m_d3dComputeOpen = false;
}

void ContextD3D12::d3d12QueueStorageCopy(
    BufferD3D12* buffer,
    const void* data,
    uint32_t size,
    uint32_t offset)
{
  if (size == 0)
    return;
  // A used region is never written again, since a list may still read it.
  constexpr uint32_t kStagingBytes = 64 * 1024;
  if (m_d3dStorageStaging == nullptr ||
      m_d3dStorageStaging->size() - m_d3dStorageStagingUsed < size)
  {
    BufferDesc stagingDesc;
    stagingDesc.usage = BufferUsage::upload;
    stagingDesc.size = std::max(size, kStagingBytes);
    rcp<Buffer> staging = d3d12MakeBuffer(stagingDesc);
    if (staging == nullptr)
    {
      setLastError(
          "GPUBuffer.update: no memory to stage a storage buffer's bytes");
      return;
    }
    m_d3dStorageStaging = std::move(staging);
    m_d3dStorageStagingUsed = 0;
  }
  m_d3dStorageStaging->update(data, size, m_d3dStorageStagingUsed);
  m_d3dPendingStorageCopies.push_back(
      {ref_rcp(buffer),
       m_d3dStorageStaging,
       offset,
       size,
       m_d3dStorageStagingUsed});
  m_d3dStorageStagingUsed += size;
}

void ContextD3D12::d3d12WriteStorageBuffer(
    BufferD3D12* buffer,
    const void* data,
    uint32_t size,
    uint32_t offset)
{
  // As on the other backends, where a copy cannot sit beside an open pass.
  if (m_d3dPassOpen || hasOpenPasses())
  {
    setLastError("GPUBuffer.update: a storage buffer cannot be updated while a "
                 "pass is open");
    return;
  }
  d3d12QueueStorageCopy(buffer, data, size, offset);
}

void ContextD3D12::d3d12FlushPendingStorageCopies(size_t end)
{
  if (m_d3dPendingStorageCopies.empty() || m_d3dCmdList == nullptr)
    return;
  end = std::min(end, m_d3dPendingStorageCopies.size());
  for (; m_d3dStorageCopiesFlushed < end; ++m_d3dStorageCopiesFlushed)
  {
    const D3D12PendingStorageCopy&
        copy = m_d3dPendingStorageCopies[m_d3dStorageCopiesFlushed];
    auto* buffer = lite_rtti_cast<BufferD3D12*>(copy.buffer.get());
    auto* staging = lite_rtti_cast<BufferD3D12*>(copy.staging.get());
    ID3D12Resource* resource = buffer->m_d3dBuffer.Get();
    const D3D12_RESOURCE_STATES before = buffer->m_d3dState;
    // An upload heap's buffer has the one state, a storage buffer moves.
    const D3D12_RESOURCE_STATES stagingBefore = staging->m_d3dState;
    if (staging->gpuOwned())
    {
      d3d12MoveStorage(
          m_d3dCmdList,
          staging->m_d3dBuffer.Get(),
          staging->m_d3dState,
          D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    d3d12MoveStorage(
        m_d3dCmdList,
        resource,
        buffer->m_d3dState,
        D3D12_RESOURCE_STATE_COPY_DEST);
    m_d3dCmdList->CopyBufferRegion(
        resource,
        copy.offset,
        staging->m_d3dBuffer.Get(),
        copy.stagingOffset,
        copy.size);
    d3d12MoveStorage(m_d3dCmdList, resource, buffer->m_d3dState, before);
    if (staging->gpuOwned())
    {
      d3d12MoveStorage(
          m_d3dCmdList,
          staging->m_d3dBuffer.Get(),
          staging->m_d3dState,
          stagingBefore);
    }
  }
  if (end == m_d3dPendingStorageCopies.size())
  {
    // Purgatory keeps the staging buffers alive until safeFrameNumber.
    m_d3dPendingStorageCopies.clear();
    m_d3dStorageCopiesFlushed = 0;
  }
}

void ContextD3D12::d3d12UseStorage(
    BufferD3D12* buffer,
    D3D12_RESOURCE_STATES state)
{
  d3d12FlushPendingStorageCopies();
  if (buffer->m_d3dState == D3D12_RESOURCE_STATE_COMMON)
    m_d3dStorageInUse.push_back(ref_rcp(buffer));
  // A draw may read or copy its arguments from a buffer its shaders read too.
  const D3D12_RESOURCE_STATES
      reads = kD3D12ShaderResourceStates |
              D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT |
              D3D12_RESOURCE_STATE_COPY_SOURCE |
              D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER |
              D3D12_RESOURCE_STATE_INDEX_BUFFER;
  if (((buffer->m_d3dState | state) & ~reads) == 0)
    state |= buffer->m_d3dState;
  d3d12MoveStorage(
      m_d3dCmdList,
      buffer->m_d3dBuffer.Get(),
      buffer->m_d3dState,
      state);
}

ID3D12CommandSignature* ContextD3D12::d3d12DrawSignature(
    PipelineD3D12& pipeline,
    bool indexed)
{
  static_assert(
      kHlslDrawBaseFirstWord + kD3D12DrawBaseWords == kHlslDrawBaseWords,
      "the first vertex and instance end the cbuffer");
  // One that sets root constants belongs to its pipeline's root signature.
  const bool based = pipeline.m_d3dDrawBaseParam >= 0;
  ComPtr<ID3D12CommandSignature>&
      signature = based ? pipeline.m_d3dDrawBaseSignatures[indexed]
                        : m_d3dDrawSignatures[indexed];
  if (signature == nullptr)
  {
    D3D12_INDIRECT_ARGUMENT_DESC arguments[2] = {};
    arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    arguments[0].Constant.RootParameterIndex = static_cast<UINT>(
        pipeline.m_d3dDrawBaseParam);
    arguments[0].Constant.DestOffsetIn32BitValues = kHlslDrawBaseFirstWord;
    arguments[0].Constant.Num32BitValuesToSet = kD3D12DrawBaseWords;
    arguments[1].Type = indexed ? D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED
                                : D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
    const uint32_t first = based ? 0 : 1;
    D3D12_COMMAND_SIGNATURE_DESC desc = {};
    desc.ByteStride = d3d12DrawArgumentsSize(indexed) +
                      (based ? kD3D12DrawBaseWords * sizeof(uint32_t) : 0);
    desc.NumArgumentDescs = 2 - first;
    desc.pArgumentDescs = arguments + first;
    if (FAILED(m_d3dDevice->CreateCommandSignature(
            &desc,
            based ? pipeline.m_d3dRootSigOwned.Get() : nullptr,
            IID_PPV_ARGS(signature.GetAddressOf()))))
    {
      setLastError("drawIndirect: Direct3D 12 made no command signature");
    }
  }
  return signature.Get();
}

BufferD3D12* ContextD3D12::d3d12DrawBaseScratch()
{
  if (m_d3dDrawBaseScratch == nullptr)
  {
    BufferDesc desc{};
    desc.usage = BufferUsage::indirect;
    desc.size = kD3D12DrawBaseWords * sizeof(uint32_t) +
                d3d12DrawArgumentsSize(true);
    m_d3dDrawBaseScratch = makeBuffer(desc);
    if (m_d3dDrawBaseScratch == nullptr)
    {
      setLastError("drawIndirect: Direct3D 12 made no buffer for the draw's "
                   "first vertex and instance");
    }
  }
  return lite_rtti_cast<BufferD3D12*>(m_d3dDrawBaseScratch.get());
}

// One subresource of `texture` from `before` to `after`.
static void d3d12MoveMip(
    ID3D12GraphicsCommandList* list,
    ID3D12Resource* texture,
    uint32_t subresource,
    D3D12_RESOURCE_STATES before,
    D3D12_RESOURCE_STATES after)
{
  D3D12_RESOURCE_BARRIER barrier = {};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = texture;
  barrier.Transition.StateBefore = before;
  barrier.Transition.StateAfter = after;
  barrier.Transition.Subresource = subresource;
  list->ResourceBarrier(1, &barrier);
}

void ContextD3D12::d3d12ReadFrom(TextureD3D12* texture)
{
  if ((texture->m_d3dCurrentState & kD3D12ShaderResourceStates) ==
      kD3D12ShaderResourceStates)
  {
    return;
  }
  D3D12_RESOURCE_BARRIER barrier = {};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = texture->m_d3dTexture.Get();
  barrier.Transition.StateBefore = texture->m_d3dCurrentState;
  barrier.Transition.StateAfter = kD3D12ShaderResourceStates;
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  m_d3dCmdList->ResourceBarrier(1, &barrier);
  texture->m_d3dCurrentState = kD3D12ShaderResourceStates;
}

void ContextD3D12::d3d12StoreTo(TextureD3D12* texture, uint32_t subresource)
{
  for (const D3D12StoredTo& stored : m_d3dStoredTo)
  {
    if (stored.texture.get() == texture && stored.subresource == subresource)
    {
      // An earlier store of the pass has to land before the next.
      D3D12_RESOURCE_BARRIER barrier = {};
      barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
      barrier.UAV.pResource = texture->m_d3dTexture.Get();
      m_d3dCmdList->ResourceBarrier(1, &barrier);
      return;
    }
  }
  // Its other mips have to rest where a shader reads them, as a draw that
  // samples one moves the whole texture only when it rests elsewhere.
  D3D12_RESOURCE_STATES resting = texture->m_d3dCurrentState;
  d3d12MoveStorage(
      m_d3dCmdList,
      texture->m_d3dTexture.Get(),
      resting,
      kD3D12ShaderResourceStates);
  texture->m_d3dCurrentState = kD3D12ShaderResourceStates;
  d3d12MoveMip(
      m_d3dCmdList,
      texture->m_d3dTexture.Get(),
      subresource,
      kD3D12ShaderResourceStates,
      D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  m_d3dStoredTo.push_back({ref_rcp<Texture>(texture), subresource});
}

// One slice of a copy as it lies in the buffer it goes through.
struct D3D12CopySlice
{
  UINT rowPitch;
  uint32_t bytes;
};

static D3D12CopySlice d3d12CopySlice(
    TextureFormat format,
    const TextureCopySize& size)
{
  const uint64_t rowPitch = (uint64_t(size.width) *
                                 textureFormatBytesPerTexel(format) +
                             D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) &
                            ~uint64_t(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
  const uint64_t bytes = (rowPitch * size.height +
                          D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) &
                         ~uint64_t(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1);
  return {static_cast<UINT>(rowPitch), static_cast<uint32_t>(bytes)};
}

// How a texture's rows lie in a buffer a copy writes them to.
struct D3D12BufferRows
{
  uint32_t rowBytes;
  // From one row to the next as the script asked, and as Direct3D takes it.
  uint32_t stride;
  UINT pitch;
  uint64_t imageBytes;

  // Direct3D places a footprint only on a multiple of 512 bytes.
  bool placed(uint32_t offset, uint32_t layers) const
  {
    constexpr uint64_t kPlacement = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
    return offset % kPlacement == 0 &&
           (layers == 1 || imageBytes % kPlacement == 0);
  }
};

static D3D12BufferRows d3d12BufferRows(
    TextureFormat format,
    const TextureCopySize& size,
    const TextureBufferLayout& layout)
{
  D3D12BufferRows rows;
  rows.rowBytes = size.width * textureFormatBytesPerTexel(format);
  // Zeros are tight, as in WebGPU, which asks a multiple of 256 of any copy
  // of more than one row.
  rows.stride = layout.bytesPerRow != 0 ? layout.bytesPerRow : rows.rowBytes;
  rows.pitch = size.height > 1 ? rows.stride
                               : d3d12CopySlice(format, size).rowPitch;
  rows.imageBytes = uint64_t(rows.stride) * (layout.rowsPerImage != 0
                                                 ? layout.rowsPerImage
                                                 : size.height);
  return rows;
}

ID3D12Resource* ContextD3D12::d3d12CopyScratch(uint32_t bytes)
{
  m_d3dCopyScratchUsed = true;
  if (m_d3dCopyScratch == nullptr || m_d3dCopyScratch->size() < bytes)
  {
    // The one it replaces lives until the frames that used it are done.
    auto scratch = rcp<BufferD3D12>(
        new BufferD3D12(m_manager, bytes, BufferUsage::upload));
    D3D12_HEAP_PROPERTIES heapProps = {};
    heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC resDesc = {};
    resDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    resDesc.Width = bytes;
    resDesc.Height = 1;
    resDesc.DepthOrArraySize = 1;
    resDesc.MipLevels = 1;
    resDesc.SampleDesc.Count = 1;
    resDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(m_d3dDevice->CreateCommittedResource(
            &heapProps,
            D3D12_HEAP_FLAG_NONE,
            &resDesc,
            D3D12_RESOURCE_STATE_COMMON,
            nullptr,
            IID_PPV_ARGS(scratch->m_d3dBuffer.GetAddressOf()))))
    {
      return nullptr;
    }
    m_d3dCopyScratch = std::move(scratch);
  }
  return lite_rtti_cast<BufferD3D12*>(m_d3dCopyScratch.get())
      ->m_d3dBuffer.Get();
}

bool ContextD3D12::copyTextureImpl(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size,
    std::string* outError)
{
  auto* from = static_cast<TextureD3D12*>(source.texture);
  auto* to = static_cast<TextureD3D12*>(destination.texture);
  if (from->m_d3dIsExternal || to->m_d3dIsExternal ||
      from->m_d3dOreContext != this || to->m_d3dOreContext != this)
  {
    *outError = "GPUTexture.copyTo: only a texture made here can be copied";
    return false;
  }
  if (m_d3dPassOpen)
  {
    *outError = "GPUTexture.copyTo: a texture cannot be copied while a pass "
                "is open";
    return false;
  }
  // Made here so that failing to is heard when the copy is written.
  if ((from->type() == TextureType::texture3D) !=
          (to->type() == TextureType::texture3D) &&
      d3d12CopyScratch(d3d12CopySlice(from->format(), size).bytes) == nullptr)
  {
    *outError = "GPUTexture.copyTo: Direct3D made no buffer to copy through";
    return false;
  }
  if (m_d3dCmdList == nullptr)
  {
    D3D12PendingTextureUpload pending = {};
    pending.texture = ref_rcp(destination.texture);
    pending.copyFrom = ref_rcp(source.texture);
    pending.copySource = source;
    pending.copyDestination = destination;
    pending.copySize = size;
    m_d3dPendingUploads.push_back(std::move(pending));
    return true;
  }
  // The uploads written before the copy land before it.
  d3d12FlushPendingTextureUploads();
  d3d12CopyTexture(source, destination, size);
  return true;
}

void ContextD3D12::d3d12CopyTexture(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size)
{
  auto* from = static_cast<TextureD3D12*>(source.texture);
  auto* to = static_cast<TextureD3D12*>(destination.texture);
  const bool fromVolume = from->type() == TextureType::texture3D;
  const bool toVolume = to->type() == TextureType::texture3D;
  // Direct3D 12 copies between a 3D texture and a 2D one only where the
  // device says it can, so every such copy goes through a buffer.
  const bool throughBuffer = fromVolume != toVolume;
  const D3D12CopySlice slice = d3d12CopySlice(from->format(), size);
  D3D12_TEXTURE_COPY_LOCATION held = {};
  if (throughBuffer)
  {
    held.pResource = d3d12CopyScratch(slice.bytes);
    if (held.pResource == nullptr)
    {
      setLastError("GPUTexture.copyTo: Direct3D made no buffer to copy "
                   "through");
      return;
    }
    held.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    held.PlacedFootprint.Footprint.Format = oreFormatInfoD3D12(from->format())
                                                .resource;
    held.PlacedFootprint.Footprint.Width = size.width;
    held.PlacedFootprint.Footprint.Height = size.height;
    held.PlacedFootprint.Footprint.Depth = 1;
    held.PlacedFootprint.Footprint.RowPitch = slice.rowPitch;
  }
  // A volume's slices share one subresource.
  const D3D12AttachedRange fromRange = {
      source.mipLevel,
      fromVolume ? 0 : source.z,
      fromVolume ? 1 : size.depthOrArrayLayers};
  const D3D12AttachedRange toRange = {
      destination.mipLevel,
      toVolume ? 0 : destination.z,
      toVolume ? 1 : size.depthOrArrayLayers};
  // Only what is copied moves: within one texture both sides are in it.
  from->d3dTransition(
      m_d3dCmdList,
      fromRange,
      from->m_d3dCurrentState,
      D3D12_RESOURCE_STATE_COPY_SOURCE);
  to->d3dTransition(
      m_d3dCmdList,
      toRange,
      to->m_d3dCurrentState,
      D3D12_RESOURCE_STATE_COPY_DEST);
  D3D12_TEXTURE_COPY_LOCATION fromLocation = {};
  fromLocation.pResource = from->m_d3dTexture.Get();
  fromLocation.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  D3D12_TEXTURE_COPY_LOCATION toLocation = {};
  toLocation.pResource = to->m_d3dTexture.Get();
  toLocation.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  // Direct3D takes a depth or multisampled subresource only whole.
  const bool whole = from->sampleCount() > 1 ||
                     oreFormatInfoD3D12(from->format()).isDepth;
  // Stencil is a plane of its own, and both sides have the one format.
  for (uint32_t plane = 0; plane < from->m_d3dPlaneCount; ++plane)
  {
    // One at a time: z is a slice on one side and may be a layer on the
    // other.
    for (uint32_t i = 0; i < size.depthOrArrayLayers; ++i)
    {
      fromLocation.SubresourceIndex = from->d3dSubresource(
          source.mipLevel,
          fromRange.baseLayer + (fromVolume ? 0 : i),
          plane);
      toLocation.SubresourceIndex = to->d3dSubresource(
          destination.mipLevel,
          toRange.baseLayer + (toVolume ? 0 : i),
          plane);
      const UINT front = fromVolume ? source.z + i : 0;
      const D3D12_BOX box = {
          source.x,
          source.y,
          front,
          source.x + size.width,
          source.y + size.height,
          front + 1};
      if (throughBuffer)
      {
        // One slice at a time, so the buffer is no larger than one.
        m_d3dCmdList->CopyTextureRegion(&held, 0, 0, 0, &fromLocation, &box);
        d3d12MoveMip(
            m_d3dCmdList,
            held.pResource,
            0,
            D3D12_RESOURCE_STATE_COPY_DEST,
            D3D12_RESOURCE_STATE_COPY_SOURCE);
        m_d3dCmdList->CopyTextureRegion(
            &toLocation,
            destination.x,
            destination.y,
            toVolume ? destination.z + i : 0,
            &held,
            nullptr);
        d3d12MoveMip(
            m_d3dCmdList,
            held.pResource,
            0,
            D3D12_RESOURCE_STATE_COPY_SOURCE,
            D3D12_RESOURCE_STATE_COPY_DEST);
        continue;
      }
      m_d3dCmdList->CopyTextureRegion(
          &toLocation,
          destination.x,
          destination.y,
          toVolume ? destination.z + i : 0,
          &fromLocation,
          whole ? nullptr : &box);
    }
  }
  from->d3dTransition(
      m_d3dCmdList,
      fromRange,
      D3D12_RESOURCE_STATE_COPY_SOURCE,
      from->m_d3dCurrentState);
  to->d3dTransition(
      m_d3dCmdList,
      toRange,
      D3D12_RESOURCE_STATE_COPY_DEST,
      to->m_d3dCurrentState);
}

bool ContextD3D12::copyTextureToBufferImpl(
    const TextureCopySide& source,
    const TextureCopySize& size,
    Buffer* destination,
    const TextureBufferLayout& layout,
    std::string* outError)
{
  auto* from = static_cast<TextureD3D12*>(source.texture);
  auto* to = static_cast<BufferD3D12*>(destination);
  if (from->m_d3dIsExternal || from->m_d3dOreContext != this ||
      to->m_ctx != this)
  {
    *outError = "GPUTexture.copyToBuffer: only a texture and a buffer made "
                "here can be copied";
    return false;
  }
  if (m_d3dPassOpen)
  {
    *outError = "GPUTexture.copyToBuffer: a texture cannot be copied while a "
                "pass is open";
    return false;
  }
  // Made here so that failing to is heard when the copy is written.
  const D3D12BufferRows rows = d3d12BufferRows(from->format(), size, layout);
  if (!rows.placed(layout.offset, size.depthOrArrayLayers) &&
      d3d12CopyScratch(d3d12CopySlice(from->format(), size).bytes) == nullptr)
  {
    *outError = "GPUTexture.copyToBuffer: Direct3D made no buffer to copy "
                "through";
    return false;
  }
  if (m_d3dCmdList == nullptr)
  {
    D3D12PendingTextureUpload pending = {};
    pending.copyToBuffer = ref_rcp(destination);
    pending.copyFrom = ref_rcp(source.texture);
    pending.copySource = source;
    pending.copySize = size;
    pending.copyLayout = layout;
    pending.storageCopiesBefore = m_d3dPendingStorageCopies.size();
    m_d3dPendingUploads.push_back(std::move(pending));
    return true;
  }
  // The uploads and buffer copies written before the copy land before it.
  d3d12FlushPendingTextureUploads();
  d3d12FlushPendingStorageCopies();
  d3d12CopyTextureToBuffer(source, size, to, layout);
  return true;
}

void ContextD3D12::d3d12CopyTextureToBuffer(
    const TextureCopySide& source,
    const TextureCopySize& size,
    BufferD3D12* destination,
    const TextureBufferLayout& layout)
{
  auto* from = static_cast<TextureD3D12*>(source.texture);
  const bool volume = from->type() == TextureType::texture3D;
  const D3D12BufferRows rows = d3d12BufferRows(from->format(), size, layout);
  const D3D12CopySlice slice = d3d12CopySlice(from->format(), size);
  ID3D12Resource* scratch = nullptr;
  if (!rows.placed(layout.offset, size.depthOrArrayLayers))
  {
    scratch = d3d12CopyScratch(slice.bytes);
    if (scratch == nullptr)
    {
      setLastError("GPUTexture.copyToBuffer: Direct3D made no buffer to copy "
                   "through");
      return;
    }
  }
  const D3D12AttachedRange range = {
      source.mipLevel,
      volume ? 0 : source.z,
      volume ? 1 : size.depthOrArrayLayers};
  from->d3dTransition(
      m_d3dCmdList,
      range,
      from->m_d3dCurrentState,
      D3D12_RESOURCE_STATE_COPY_SOURCE);
  D3D12_TEXTURE_COPY_LOCATION fromLocation = {};
  fromLocation.pResource = from->m_d3dTexture.Get();
  fromLocation.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  D3D12_TEXTURE_COPY_LOCATION held = {};
  held.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  held.PlacedFootprint.Footprint.Format = oreFormatInfoD3D12(from->format())
                                              .resource;
  held.PlacedFootprint.Footprint.Width = size.width;
  held.PlacedFootprint.Footprint.Height = size.height;
  held.PlacedFootprint.Footprint.Depth = 1;
  for (uint32_t i = 0; i < size.depthOrArrayLayers; ++i)
  {
    fromLocation.SubresourceIndex = from->d3dSubresource(
        source.mipLevel,
        range.baseLayer + (volume ? 0 : i));
    const UINT front = volume ? source.z + i : 0;
    const D3D12_BOX box = {
        source.x,
        source.y,
        front,
        source.x + size.width,
        source.y + size.height,
        front + 1};
    const uint64_t at = layout.offset + uint64_t(i) * rows.imageBytes;
    if (scratch == nullptr)
    {
      held.pResource = destination->m_d3dBuffer.Get();
      held.PlacedFootprint.Offset = at;
      held.PlacedFootprint.Footprint.RowPitch = rows.pitch;
      m_d3dCmdList->CopyTextureRegion(&held, 0, 0, 0, &fromLocation, &box);
      continue;
    }
    // Row by row, so the bytes between rows stay as they were.
    held.pResource = scratch;
    held.PlacedFootprint.Offset = 0;
    held.PlacedFootprint.Footprint.RowPitch = slice.rowPitch;
    m_d3dCmdList->CopyTextureRegion(&held, 0, 0, 0, &fromLocation, &box);
    d3d12MoveMip(
        m_d3dCmdList,
        scratch,
        0,
        D3D12_RESOURCE_STATE_COPY_DEST,
        D3D12_RESOURCE_STATE_COPY_SOURCE);
    for (uint32_t row = 0; row < size.height; ++row)
    {
      m_d3dCmdList->CopyBufferRegion(
          destination->m_d3dBuffer.Get(),
          at + uint64_t(row) * rows.stride,
          scratch,
          uint64_t(row) * slice.rowPitch,
          rows.rowBytes);
    }
    d3d12MoveMip(
        m_d3dCmdList,
        scratch,
        0,
        D3D12_RESOURCE_STATE_COPY_SOURCE,
        D3D12_RESOURCE_STATE_COPY_DEST);
  }
  from->d3dTransition(
      m_d3dCmdList,
      range,
      D3D12_RESOURCE_STATE_COPY_SOURCE,
      from->m_d3dCurrentState);
}

bool ContextD3D12::copyBufferImpl(
    Buffer* source,
    uint32_t sourceOffset,
    Buffer* destination,
    uint32_t destinationOffset,
    uint32_t size,
    std::string* outError)
{
  if (static_cast<BufferD3D12*>(source)->m_ctx != this ||
      static_cast<BufferD3D12*>(destination)->m_ctx != this)
  {
    *outError = "GPUBuffer.copyTo: only a buffer made here can be copied";
    return false;
  }
  // A copy here would land inside the open pass, or ahead of one still
  // recording.
  if (m_d3dPassOpen || hasOpenPasses())
  {
    *outError = "GPUBuffer.copyTo: a buffer cannot be copied while a pass is "
                "open";
    return false;
  }
  m_d3dPendingStorageCopies.push_back(
      {ref_rcp(destination),
       ref_rcp(source),
       destinationOffset,
       size,
       sourceOffset});
  d3d12FlushPendingStorageCopies();
  return true;
}

bool ContextD3D12::readBufferImpl(
    Buffer* buffer,
    uint32_t offset,
    uint32_t size,
    const rcp<BufferRead>& read,
    std::string* outError)
{
  if (static_cast<BufferD3D12*>(buffer)->m_ctx != this)
  {
    *outError = "GPUBuffer.read: only a buffer made here can be read";
    return false;
  }
  // With nothing queued, the last frame begun holds every copy before this.
  const bool framed = m_d3dCmdList != nullptr ||
                      (m_d3dPendingStorageCopies.empty() &&
                       m_d3dPendingUploads.empty());
  m_d3dWaitingReads.push_back(
      {ref_rcp(buffer),
       offset,
       size,
       read,
       framed ? m_currentFrameNumber : kD3D12NoFrame});
  return true;
}

void ContextD3D12::d3d12SettleReads()
{
  const uint64_t safe = m_manager->safeFrameNumber();
  size_t kept = 0;
  for (D3D12WaitingRead& waiting : m_d3dWaitingReads)
  {
    if (waiting.frame == kD3D12NoFrame || waiting.frame > safe)
    {
      // Moved onto itself when nothing ahead of it has settled.
      if (&m_d3dWaitingReads[kept] != &waiting)
        m_d3dWaitingReads[kept] = std::move(waiting);
      ++kept;
      continue;
    }
    ID3D12Resource* from = static_cast<BufferD3D12*>(waiting.buffer.get())
                               ->m_d3dBuffer.Get();
    const D3D12_RANGE read = {waiting.offset, waiting.offset + waiting.size};
    void* mapped = nullptr;
    if (FAILED(from->Map(0, &read, &mapped)))
    {
      waiting.read->failOnDevice();
      continue;
    }
    waiting.read->finish(
        static_cast<const uint8_t*>(mapped) + waiting.offset,
        waiting.size);
    const D3D12_RANGE written = {0, 0};
    from->Unmap(0, &written);
  }
  m_d3dWaitingReads.resize(kept);
}

void ContextD3D12::earlierFramesSubmitted() { d3d12SettleReads(); }

void ContextD3D12::d3d12RestStorage()
{
  for (const rcp<Buffer>& used : m_d3dStorageInUse)
  {
    auto* buffer = lite_rtti_cast<BufferD3D12*>(used.get());
    d3d12MoveStorage(
        m_d3dCmdList,
        buffer->m_d3dBuffer.Get(),
        buffer->m_d3dState,
        D3D12_RESOURCE_STATE_COMMON);
  }
  m_d3dStorageInUse.clear();
  d3d12RestStoredTextures();
}

void ContextD3D12::d3d12RestStoredTextures()
{
  for (const D3D12StoredTo& stored : m_d3dStoredTo)
  {
    d3d12MoveMip(
        m_d3dCmdList,
        static_cast<TextureD3D12*>(stored.texture.get())->m_d3dTexture.Get(),
        stored.subresource,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
        kD3D12ShaderResourceStates);
  }
  m_d3dStoredTo.clear();
}
#endif

// ============================================================================
// d3d12FlushUploads + GPU-visible heap allocation helpers (called by
// RenderPass and d3d12* helpers)
// ============================================================================

size_t ContextD3D12::d3d12CpuHeapCount() const
{
  return m_d3dCpuSrvSlots->heapCount() + m_d3dCpuRtvSlots->heapCount() +
         m_d3dCpuDsvSlots->heapCount() + m_d3dCpuSamplerSlots->heapCount();
}

bool ContextD3D12::d3d12TakeSlot(
    D3D12DescriptorSlots& slots,
    D3D12DescriptorSlot& out,
    const char* caller,
    const char* kind)
{
  out = slots.take();
  if (!out)
  {
    setLastError(
        "%s: couldn't make a D3D12 descriptor heap for another %s",
        caller,
        kind);
    return false;
  }
  return true;
}

#if defined(ORE_BACKEND_D3D12)

UINT ContextD3D12::d3d12AllocGpuSlots(D3D12GpuHeap& gpuHeap, UINT count)
{
  if (count > gpuHeap.size)
  {
    setLastError(
        "Ore D3D12: a bind group needs %u descriptors, more than a heap "
        "holds (%u)",
        count,
        gpuHeap.size);
    return UINT_MAX;
  }
  if (gpuHeap.allocated + count > gpuHeap.size)
  {
    gpuHeap.pool->recycle(std::move(gpuHeap.heap));
    gpuHeap.heap = gpuHeap.pool->acquire();
    gpuHeap.allocated = 0;
    d3d12SetGpuHeaps();
  }
  UINT start = gpuHeap.allocated;
  gpuHeap.allocated += count;
  return start;
}

void ContextD3D12::d3d12SetGpuHeaps()
{
  ID3D12DescriptorHeap* heaps[] = {
      m_d3dGpuSrvHeap.heap->heap(),
      m_d3dGpuSamplerHeap.heap->heap()};
  m_d3dCmdList->SetDescriptorHeaps(2, heaps);
  ++m_d3dGpuHeapGeneration;
}

#endif // ORE_BACKEND_D3D12

// ============================================================================
// D3D12 helper methods — always compiled (used by combined d3d11+d3d12
// dispatch file).
// ============================================================================

// ============================================================================
// d3d12MakeBuffer
// ============================================================================

bool ContextD3D12::d3d12AllocBufferBacking(
    UINT64 alignedSize,
    Microsoft::WRL::ComPtr<ID3D12Resource>& outResource,
    void** outMapped)
{
#if defined(ORE_BACKEND_D3D12)
  // All ORE buffers live in UPLOAD heap — simple, safe for test workloads.
  D3D12_HEAP_PROPERTIES heapProps = {};
  heapProps.Type = D3D12_HEAP_TYPE_UPLOAD;

  D3D12_RESOURCE_DESC resDesc = {};
  resDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  resDesc.Width = alignedSize;
  resDesc.Height = 1;
  resDesc.DepthOrArraySize = 1;
  resDesc.MipLevels = 1;
  resDesc.Format = DXGI_FORMAT_UNKNOWN;
  resDesc.SampleDesc.Count = 1;
  resDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

  HRESULT hr = m_d3dDevice->CreateCommittedResource(
      &heapProps,
      D3D12_HEAP_FLAG_NONE,
      &resDesc,
      D3D12_RESOURCE_STATE_GENERIC_READ,
      nullptr,
      IID_PPV_ARGS(outResource.GetAddressOf()));
  if (FAILED(hr))
    return false;

  // Persistently map. UPLOAD heap memory is write-combined; keep mapped.
  D3D12_RANGE readRange = {0, 0};
  hr = outResource->Map(0, &readRange, outMapped);
  return SUCCEEDED(hr);
#else
  (void)alignedSize;
  (void)outResource;
  (void)outMapped;
  return false;
#endif
}

rcp<Buffer> ContextD3D12::d3d12MakeBuffer(const BufferDesc& desc)
{
#if defined(ORE_BACKEND_D3D12)
  auto buffer = rcp<BufferD3D12>(
      new BufferD3D12(m_manager, desc.size, desc.usage));
  buffer->m_usages |= desc.extraUsage;

  const bool readback = desc.usage == BufferUsage::readback;
  if (buffer->gpuOwned() || readback)
  {
    // A shader or a copy writes it, which an upload heap does not allow.
    // Direct3D hands a committed resource over zeroed.
    D3D12_HEAP_PROPERTIES heapProps = {};
    heapProps.Type = readback ? D3D12_HEAP_TYPE_READBACK
                              : D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC resDesc = {};
    resDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    resDesc.Width = desc.size;
    resDesc.Height = 1;
    resDesc.DepthOrArraySize = 1;
    resDesc.MipLevels = 1;
    resDesc.Format = DXGI_FORMAT_UNKNOWN;
    resDesc.SampleDesc.Count = 1;
    resDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    resDesc.Flags = readback ? D3D12_RESOURCE_FLAG_NONE
                             : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    // A readback heap's buffer is a copy's destination for good.
    if (readback)
      buffer->m_d3dState = D3D12_RESOURCE_STATE_COPY_DEST;
    if (FAILED(m_d3dDevice->CreateCommittedResource(
            &heapProps,
            D3D12_HEAP_FLAG_NONE,
            &resDesc,
            buffer->m_d3dState,
            nullptr,
            IID_PPV_ARGS(buffer->m_d3dBuffer.GetAddressOf()))))
    {
      return nullptr;
    }
    buffer->m_ctx = this;
    if (desc.data)
      d3d12QueueStorageCopy(buffer.get(), desc.data, desc.size, 0);
    return buffer;
  }

  UINT64 alignedSize = desc.size;
  if (desc.usage == BufferUsage::uniform)
    alignedSize = (alignedSize + 255) & ~255ULL; // 256-byte CB alignment.

  if (!d3d12AllocBufferBacking(
          alignedSize,
          buffer->m_d3dBuffer,
          &buffer->m_d3dMappedPtr))
    return nullptr;

  // Seed versioning state so a write after a bind orphans onto a fresh
  // backing instead of racing the GPU still reading the bound one.
  buffer->m_ctx = this;
  buffer->m_allocatedSize = alignedSize;

  if (desc.data)
  {
    memcpy(buffer->m_d3dMappedPtr, desc.data, desc.size);
    buffer->noteWritten(desc.size);
  }

  return buffer;
#else
  (void)desc;
  return {};
#endif
}

// ============================================================================
// d3d12MakeTexture
// ============================================================================

rcp<Texture> ContextD3D12::d3d12MakeTexture(const TextureDesc& desc)
{
#if defined(ORE_BACKEND_D3D12)
  auto texture = rcp<TextureD3D12>(new TextureD3D12(m_manager, desc));
  texture->m_d3dDevice = m_d3dDevice.Get();
  texture->m_d3dOreContext = this;

  const D3D12FormatInfo fmtInfo = oreFormatInfoD3D12(desc.format);

  D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE;
  D3D12_RESOURCE_STATES initialState;
  const D3D12_CLEAR_VALUE* clearVal = nullptr;
  D3D12_CLEAR_VALUE clearValue = {};

  if (fmtInfo.isDepth)
  {
    flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    initialState = kD3D12ShaderResourceStates;
    if (fmtInfo.dsv == DXGI_FORMAT_D24_UNORM_S8_UINT ||
        fmtInfo.dsv == DXGI_FORMAT_D32_FLOAT_S8X24_UINT)
    {
      texture->m_d3dPlaneCount = 2;
    }
    clearValue.Format = fmtInfo.dsv;
    clearValue.DepthStencil.Depth = 1.0f;
    clearValue.DepthStencil.Stencil = 0;
    clearVal = &clearValue;
  }
  else if (desc.renderTarget)
  {
    flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    initialState = kD3D12ShaderResourceStates;
    clearValue.Format = fmtInfo.rtv;
    clearValue.Color[3] = 1.0f;
    clearVal = &clearValue;
  }
  else
  {
    initialState = D3D12_RESOURCE_STATE_COPY_DEST;
  }
  if (desc.storageBinding)
    flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  texture->m_d3dCurrentState = initialState;

  D3D12_HEAP_PROPERTIES heapProps = {};
  heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;

  D3D12_RESOURCE_DESC resDesc = {};
  resDesc.MipLevels = static_cast<UINT16>(desc.numMipmaps);
  resDesc.Format = fmtInfo.resource;
  resDesc.Width = desc.width;
  resDesc.Height = desc.height;
  resDesc.Flags = flags;
  resDesc.SampleDesc.Count = desc.sampleCount;
  resDesc.SampleDesc.Quality = 0;
  resDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

  if (desc.type == TextureType::texture3D)
  {
    resDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    resDesc.DepthOrArraySize = static_cast<UINT16>(desc.depthOrArrayLayers);
  }
  else
  {
    resDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    // The layers views are held to, so a 2D texture has one whatever its
    // count.
    resDesc.DepthOrArraySize = static_cast<UINT16>(texture->arrayLayers());
    texture->m_d3dArraySize = resDesc.DepthOrArraySize;
  }

  HRESULT hr = m_d3dDevice->CreateCommittedResource(
      &heapProps,
      D3D12_HEAP_FLAG_NONE,
      &resDesc,
      initialState,
      clearVal,
      IID_PPV_ARGS(texture->m_d3dTexture.GetAddressOf()));
  if (FAILED(hr))
    return nullptr;

  return texture;
#else
  (void)desc;
  return {};
#endif
}

// ============================================================================
// d3d12MakeTextureView
// ============================================================================

rcp<TextureView> ContextD3D12::d3d12MakeTextureView(const TextureViewDesc& desc)
{
#if defined(ORE_BACKEND_D3D12)
  TextureD3D12* tex = lite_rtti_cast<TextureD3D12*>(desc.texture);
  if (!tex)
    return nullptr;

  auto view = rcp<TextureViewD3D12>(
      new TextureViewD3D12(m_manager, ref_rcp(tex), desc));

  const D3D12FormatInfo fmtInfo = oreFormatInfoD3D12(tex->format());

  // --- SRV ---
  if (fmtInfo.srv != DXGI_FORMAT_UNKNOWN)
  {
    if (!d3d12TakeSlot(
            *m_d3dCpuSrvSlots,
            view->m_d3dSrvSlot,
            "GPUTexture.view",
            "shader view"))
    {
      return nullptr;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE handle = view->m_d3dSrvSlot.handle();

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format = fmtInfo.srv;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

    switch (desc.dimension)
    {
      case TextureViewDimension::texture2D:
        if (tex->sampleCount() > 1)
        {
          // MSAA resources require the _MS dimension variants.
          // Using TEXTURE2D against a multisample resource is an
          // illegal call that the driver caches and surfaces as
          // DXGI_ERROR_INVALID_CALL → DEVICE_REMOVED at the next
          // device API call.
          if (desc.layerCount > 1)
          {
            srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY;
            srvDesc.Texture2DMSArray.FirstArraySlice = desc.baseLayer;
            srvDesc.Texture2DMSArray.ArraySize = desc.layerCount;
          }
          else
          {
            srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
          }
        }
        else if (tex->arrayLayers() > 1)
        {
          // A 2D view of an array or a cube has no slice to name, so one
          // layer is an array view of it, which a 2D declaration takes.
          srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
          srvDesc.Texture2DArray.MostDetailedMip = desc.baseMipLevel;
          srvDesc.Texture2DArray.MipLevels = desc.mipCount;
          srvDesc.Texture2DArray.FirstArraySlice = desc.baseLayer;
          srvDesc.Texture2DArray.ArraySize = desc.layerCount;
        }
        else
        {
          srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
          srvDesc.Texture2D.MostDetailedMip = desc.baseMipLevel;
          srvDesc.Texture2D.MipLevels = desc.mipCount;
        }
        break;
      case TextureViewDimension::cube:
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
        srvDesc.TextureCube.MostDetailedMip = desc.baseMipLevel;
        srvDesc.TextureCube.MipLevels = desc.mipCount;
        break;
      case TextureViewDimension::cubeArray:
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBEARRAY;
        srvDesc.TextureCubeArray.MostDetailedMip = desc.baseMipLevel;
        srvDesc.TextureCubeArray.MipLevels = desc.mipCount;
        srvDesc.TextureCubeArray.First2DArrayFace = desc.baseLayer;
        srvDesc.TextureCubeArray.NumCubes = desc.layerCount / 6;
        break;
      case TextureViewDimension::texture3D:
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        srvDesc.Texture3D.MostDetailedMip = desc.baseMipLevel;
        srvDesc.Texture3D.MipLevels = desc.mipCount;
        break;
      case TextureViewDimension::array2D:
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        srvDesc.Texture2DArray.MostDetailedMip = desc.baseMipLevel;
        srvDesc.Texture2DArray.MipLevels = desc.mipCount;
        srvDesc.Texture2DArray.FirstArraySlice = desc.baseLayer;
        srvDesc.Texture2DArray.ArraySize = desc.layerCount;
        break;
    }

    m_d3dDevice->CreateShaderResourceView(
        tex->m_d3dTexture.Get(),
        &srvDesc,
        handle);
    view->m_d3dSrvHandle = handle;
  }

  // --- RTV (colour only) ---
  if (!fmtInfo.isDepth && tex->isRenderTarget() &&
      fmtInfo.rtv != DXGI_FORMAT_UNKNOWN)
  {
    if (!d3d12TakeSlot(
            *m_d3dCpuRtvSlots,
            view->m_d3dRtvSlot,
            "GPUTexture.view",
            "render target view"))
    {
      return nullptr;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE handle = view->m_d3dRtvSlot.handle();

    D3D12_RENDER_TARGET_VIEW_DESC rtvDesc = {};
    rtvDesc.Format = fmtInfo.rtv;

    switch (desc.dimension)
    {
      case TextureViewDimension::texture2D:
        if (tex->sampleCount() > 1)
        {
          // MSAA resources require the _MS dimension variants.
          if (desc.layerCount > 1 || desc.baseLayer > 0)
          {
            rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY;
            rtvDesc.Texture2DMSArray.FirstArraySlice = desc.baseLayer;
            rtvDesc.Texture2DMSArray.ArraySize = desc.layerCount;
          }
          else
          {
            rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
          }
        }
        else if (desc.layerCount > 1 || desc.baseLayer > 0)
        {
          rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
          rtvDesc.Texture2DArray.MipSlice = desc.baseMipLevel;
          rtvDesc.Texture2DArray.FirstArraySlice = desc.baseLayer;
          rtvDesc.Texture2DArray.ArraySize = desc.layerCount;
        }
        else
        {
          rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
          rtvDesc.Texture2D.MipSlice = desc.baseMipLevel;
        }
        break;
      case TextureViewDimension::cube:
      case TextureViewDimension::cubeArray:
      case TextureViewDimension::array2D:
        rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
        rtvDesc.Texture2DArray.MipSlice = desc.baseMipLevel;
        rtvDesc.Texture2DArray.FirstArraySlice = desc.baseLayer;
        rtvDesc.Texture2DArray.ArraySize = desc.layerCount;
        break;
      case TextureViewDimension::texture3D:
        rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D;
        rtvDesc.Texture3D.MipSlice = desc.baseMipLevel;
        rtvDesc.Texture3D.FirstWSlice = desc.baseLayer;
        rtvDesc.Texture3D.WSize = desc.layerCount;
        break;
    }

    m_d3dDevice->CreateRenderTargetView(
        tex->m_d3dTexture.Get(),
        &rtvDesc,
        handle);
    view->m_d3dRtvHandle = handle;
  }

  // --- DSV (depth only) ---
  if (fmtInfo.isDepth && fmtInfo.dsv != DXGI_FORMAT_UNKNOWN)
  {
    if (!d3d12TakeSlot(
            *m_d3dCpuDsvSlots,
            view->m_d3dDsvSlot,
            "GPUTexture.view",
            "depth view"))
    {
      return nullptr;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE handle = view->m_d3dDsvSlot.handle();

    D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
    dsvDesc.Format = fmtInfo.dsv;
    bool isArray =
        (desc.dimension == TextureViewDimension::array2D ||
         (desc.dimension == TextureViewDimension::texture2D &&
          (desc.layerCount > 1 || desc.baseLayer > 0)));

    if (tex->sampleCount() > 1)
    {
      // MSAA depth resources require the _MS dimension variants.
      if (isArray)
      {
        dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY;
        dsvDesc.Texture2DMSArray.FirstArraySlice = desc.baseLayer;
        dsvDesc.Texture2DMSArray.ArraySize = desc.layerCount;
      }
      else
      {
        dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
      }
    }
    else if (isArray)
    {
      dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
      dsvDesc.Texture2DArray.MipSlice = desc.baseMipLevel;
      dsvDesc.Texture2DArray.FirstArraySlice = desc.baseLayer;
      dsvDesc.Texture2DArray.ArraySize = desc.layerCount;
    }
    else
    {
      dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
      dsvDesc.Texture2D.MipSlice = desc.baseMipLevel;
    }

    m_d3dDevice->CreateDepthStencilView(
        tex->m_d3dTexture.Get(),
        &dsvDesc,
        handle);
    view->m_d3dDsvHandle = handle;
  }

  return view;
#else
  (void)desc;
  return {};
#endif
}

// ============================================================================
// d3d12MakeSampler
// ============================================================================

rcp<Sampler> ContextD3D12::d3d12MakeSampler(const SamplerDesc& desc)
{
#if defined(ORE_BACKEND_D3D12)
  auto sampler = rcp<SamplerD3D12>(new SamplerD3D12(m_manager));

  if (!d3d12TakeSlot(
          *m_d3dCpuSamplerSlots,
          sampler->m_d3dSamplerSlot,
          "GPUSampler.new",
          "sampler"))
  {
    return nullptr;
  }
  D3D12_CPU_DESCRIPTOR_HANDLE handle = sampler->m_d3dSamplerSlot.handle();

  D3D12_SAMPLER_DESC sd = {};
  sd.Filter = oreFilterToD3D12(
      desc.minFilter,
      desc.magFilter,
      desc.mipmapFilter,
      desc.compare,
      desc.maxAnisotropy);
  sd.AddressU = oreWrapToD3D12(desc.wrapU);
  sd.AddressV = oreWrapToD3D12(desc.wrapV);
  sd.AddressW = oreWrapToD3D12(desc.wrapW);
  sd.MaxAnisotropy = desc.maxAnisotropy;
  sd.ComparisonFunc = (desc.compare != CompareFunction::none)
                          ? oreCompareFunctionToD3D12(desc.compare)
                          : D3D12_COMPARISON_FUNC_ALWAYS;
  sd.MinLOD = desc.minLod;
  sd.MaxLOD = desc.maxLod;

  m_d3dDevice->CreateSampler(&sd, handle);
  sampler->m_d3dSamplerHandle = handle;

  return sampler;
#else
  (void)desc;
  return {};
#endif
}

// ============================================================================
// d3d12MakeShaderModule
// ============================================================================

rcp<ShaderModule> ContextD3D12::d3d12MakeShaderModule(
    const ShaderModuleDesc& desc)
{
#if defined(ORE_BACKEND_D3D12)
  auto module = rcp<ShaderModuleD3D12>(new ShaderModuleD3D12(m_manager));

  // HLSL source compiled on this machine via D3DCompile. Bytecode baked
  // elsewhere is never ingested.
  assert(
      desc.hlslSource && desc.hlslSourceSize > 0 &&
      "ShaderModuleDesc::hlslSource is required for the D3D12 backend");

  // Normalize line endings (SPIRV-Cross emits \r\n on Windows).
  std::string source(desc.hlslSource, desc.hlslSourceSize);
  source.erase(std::remove(source.begin(), source.end(), '\r'), source.end());
  if (oreD3DDeclaresStorage2D(source))
  {
    setLastError("GPUShaderModule: this shader was baked before Direct3D "
                 "stored to textures; export it again");
    return nullptr;
  }

  const char* target = oreD3DShaderProfile(desc.stage);
  const char* entry = (desc.hlslEntryPoint && *desc.hlslEntryPoint)
                          ? desc.hlslEntryPoint
                          : "main";
  module->m_d3dIsVertex = (desc.stage == ShaderStage::vertex);
  module->applyBindingMapFromDesc(desc);
  module->m_d3dReadsDrawBase = module->m_d3dIsVertex &&
                               addHlslDrawBase(source, module->m_bindingMap);

  // Identical source compiles to identical bytecode, so a source this context
  // already compiled is served from the cache instead of running fxc again.
  const std::string cacheKey = oreD3DShaderCacheKey(target, entry, source);
  if (m_d3dShaderCache->lookup(cacheKey, &module->m_d3dBytecode))
    return module;

  std::string compileError;
  if (!oreD3DCompile(
          cacheKey,
          source,
          entry,
          target,
          &module->m_d3dBytecode,
          &compileError))
  {
    setLastError("Ore D3D12: %s", compileError.c_str());
    return nullptr;
  }

  m_d3dShaderCache->store(
      cacheKey,
      module->m_d3dBytecode,
      module->m_d3dBytecode.size());
  return module;
#else
  (void)desc;
  return {};
#endif
}

// ============================================================================
// d3d12MakePipeline
// ============================================================================

#if defined(ORE_BACKEND_D3D12)
// Our own cbuffers take the registers from kHlslDrawBaseRegister up, and a
// layout from another shader file can number a shader's own lower.
static uint32_t d3d12RegisterLimit(const BindingMap::Entry& entry)
{
  return entry.kind == ResourceKind::UniformBuffer ? kHlslDrawBaseRegister
                                                   : UINT32_MAX;
}
#endif

rcp<Pipeline> ContextD3D12::d3d12MakePipeline(
    const PipelineDesc& desc,
    std::string* outError)
{
  (void)outError;
#if defined(ORE_BACKEND_D3D12)
  auto pipeline = rcp<PipelineD3D12>(new PipelineD3D12(m_manager, desc));
  pipeline->m_d3dTopology = oreTopologyToD3D12(desc.topology);

  // --- Validate user-supplied layouts against shader binding map ---
  {
    std::string err;
    if (!validatePipelineDesc(
            desc,
            pipeline->m_bindingMap,
            NativeSlotScope::perRegister,
            LayoutSlots::ignored,
            &err) ||
        !validateRegisterLimits(
            pipeline->m_bindingMap,
            d3d12RegisterLimit,
            "Direct3D 12",
            &err))
    {
      if (outError)
        *outError = err;
      else
        setLastError("GPUPipeline.new: %s", err.c_str());
      return nullptr;
    }
  }

  // Per-pipeline root sig: user-supplied BindGroupLayouts at the shader's
  // registers.
  HRESULT rootSigHr = S_OK;
  std::string rootSigErrMsg = "(none)";
  auto vertexModule = lite_rtti_cast<ShaderModuleD3D12*>(desc.vertexModule);
  pipeline->m_d3dRootSigOwned = buildPerPipelineRootSig(
      m_d3dDevice.Get(),
      pipeline->m_bindingMap,
      desc.bindGroupLayouts,
      desc.bindGroupLayoutCount,
      pipeline->m_d3dGroupParams,
      &rootSigHr,
      &rootSigErrMsg,
      nullptr,
      vertexModule->m_d3dReadsDrawBase ? &pipeline->m_d3dDrawBaseParam
                                       : nullptr);
  if (!pipeline->m_d3dRootSigOwned)
  {
    // D3D12SerializeRootSignature/CreateRootSignature returned a
    // failure HRESULT. Most common in practice: the device has been
    // removed (TDR) or rejected the (otherwise valid) blob. Bail
    // out gracefully so the caller's `if (!pipeline)` path runs
    // instead of asserting in the helper. Per
    // `feedback_lua_gpu_misuse_validation` — driver-side failure
    // surfaces via `setLastError`, not a process abort.
    HRESULT removedReason = m_d3dDevice->GetDeviceRemovedReason();
    setLastError(
        "GPUPipeline.new: D3D12 root signature build failed "
        "(label=%s, hr=0x%08lX, msg=%s, "
        "deviceRemovedReason=0x%08lX)",
        desc.label ? desc.label : "(none)",
        static_cast<unsigned long>(rootSigHr),
        rootSigErrMsg.c_str(),
        static_cast<unsigned long>(removedReason));
    if (outError)
      *outError = lastError();
    return nullptr;
  }

  // Cache vertex strides for use in RenderPass::setVertexBuffer().
  for (uint32_t i = 0; i < desc.vertexBufferCount && i < 8; ++i)
    pipeline->m_d3dVertexStrides[i] = desc.vertexBuffers[i].stride;

  // --- Input layout elements ---
  D3D12_INPUT_ELEMENT_DESC elements[32] = {};
  UINT elementCount = 0;
  for (uint32_t bufIdx = 0; bufIdx < desc.vertexBufferCount; ++bufIdx)
  {
    const auto& layout = desc.vertexBuffers[bufIdx];
    for (uint32_t ai = 0; ai < layout.attributeCount; ++ai)
    {
      assert(elementCount < std::size(elements));
      const auto& attr = layout.attributes[ai];
      D3D12_INPUT_ELEMENT_DESC& el = elements[elementCount++];
      el.SemanticName = "TEXCOORD";
      el.SemanticIndex = attr.shaderSlot;
      el.Format = oreVertexFormatToDXGI12(attr.format);
      el.InputSlot = bufIdx;
      el.AlignedByteOffset = attr.offset;
      el.InputSlotClass = layout.stepMode == VertexStepMode::instance
                              ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA
                              : D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
      el.InstanceDataStepRate = layout.stepMode == VertexStepMode::instance ? 1
                                                                            : 0;
    }
  }

  // --- Blend state ---
  D3D12_BLEND_DESC blendDesc = {};
  blendDesc.AlphaToCoverageEnable = FALSE;
  blendDesc.IndependentBlendEnable = (desc.colorCount > 1) ? TRUE : FALSE;
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const auto& ct = desc.colorTargets[i];
    auto& rt = blendDesc.RenderTarget[i];
    rt.BlendEnable = ct.blendEnabled ? TRUE : FALSE;
    rt.SrcBlend = oreBlendFactorToD3D12(ct.blend.srcColor);
    rt.DestBlend = oreBlendFactorToD3D12(ct.blend.dstColor);
    rt.BlendOp = oreBlendOpToD3D12(ct.blend.colorOp);
    rt.SrcBlendAlpha = oreBlendFactorToD3D12(ct.blend.srcAlpha);
    rt.DestBlendAlpha = oreBlendFactorToD3D12(ct.blend.dstAlpha);
    rt.BlendOpAlpha = oreBlendOpToD3D12(ct.blend.alphaOp);
    rt.RenderTargetWriteMask = oreColorWriteMaskToD3D12(ct.writeMask);
    rt.LogicOpEnable = FALSE;
    rt.LogicOp = D3D12_LOGIC_OP_NOOP;
  }

  // --- Rasterizer state ---
  D3D12_RASTERIZER_DESC rastDesc = {};
  rastDesc.FillMode = D3D12_FILL_MODE_SOLID;
  rastDesc.CullMode = (desc.cullMode == CullMode::none) ? D3D12_CULL_MODE_NONE
                      : (desc.cullMode == CullMode::front)
                          ? D3D12_CULL_MODE_FRONT
                          : D3D12_CULL_MODE_BACK;
  rastDesc.FrontCounterClockwise = (desc.winding ==
                                    FaceWinding::counterClockwise)
                                       ? TRUE
                                       : FALSE;
  rastDesc.DepthBias = desc.depthStencil.depthBias;
  rastDesc.DepthBiasClamp = desc.depthStencil.depthBiasClamp;
  rastDesc.SlopeScaledDepthBias = desc.depthStencil.depthBiasSlopeScale;
  rastDesc.DepthClipEnable = !desc.unclippedDepth;
  rastDesc.MultisampleEnable = (desc.sampleCount > 1) ? TRUE : FALSE;
  rastDesc.AntialiasedLineEnable = FALSE;

  // --- Depth/stencil state ---
  D3D12_DEPTH_STENCIL_DESC dsDesc = {};
  dsDesc.DepthEnable = (desc.depthStencil.depthCompare !=
                            CompareFunction::always ||
                        desc.depthStencil.depthWriteEnabled)
                           ? TRUE
                           : FALSE;
  dsDesc.DepthWriteMask = desc.depthStencil.depthWriteEnabled
                              ? D3D12_DEPTH_WRITE_MASK_ALL
                              : D3D12_DEPTH_WRITE_MASK_ZERO;
  dsDesc.DepthFunc = oreCompareFunctionToD3D12(desc.depthStencil.depthCompare);

  bool hasStencil =
      (desc.stencilFront.compare != CompareFunction::always ||
       desc.stencilFront.failOp != StencilOp::keep ||
       desc.stencilFront.depthFailOp != StencilOp::keep ||
       desc.stencilFront.passOp != StencilOp::keep ||
       desc.stencilBack.compare != CompareFunction::always ||
       desc.stencilBack.failOp != StencilOp::keep ||
       desc.stencilBack.depthFailOp != StencilOp::keep ||
       desc.stencilBack.passOp != StencilOp::keep);
  dsDesc.StencilEnable = hasStencil ? TRUE : FALSE;
  dsDesc.StencilReadMask = desc.stencilReadMask;
  dsDesc.StencilWriteMask = desc.stencilWriteMask;

  auto fillStencilOp = [](D3D12_DEPTH_STENCILOP_DESC& out,
                          const StencilFaceState& s) {
    out.StencilFailOp = oreStencilOpToD3D12(s.failOp);
    out.StencilDepthFailOp = oreStencilOpToD3D12(s.depthFailOp);
    out.StencilPassOp = oreStencilOpToD3D12(s.passOp);
    out.StencilFunc = oreCompareFunctionToD3D12(s.compare);
  };
  fillStencilOp(dsDesc.FrontFace, desc.stencilFront);
  fillStencilOp(dsDesc.BackFace, desc.stencilBack);

  // --- Determine DSV and MSAA formats ---
  DXGI_FORMAT dsvFormat = DXGI_FORMAT_UNKNOWN;
  if (dsDesc.DepthEnable || hasStencil)
    dsvFormat = oreFormatInfoD3D12(desc.depthStencil.format).dsv;

  // --- Build PSO ---
  D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
  psoDesc.pRootSignature = pipeline->m_d3dRootSigOwned.Get();
  auto fragmentModule = lite_rtti_cast<ShaderModuleD3D12*>(desc.fragmentModule);
  psoDesc.VS.pShaderBytecode = vertexModule->m_d3dBytecode.data();
  psoDesc.VS.BytecodeLength = vertexModule->m_d3dBytecode.size();
  if (fragmentModule != nullptr)
  {
    psoDesc.PS.pShaderBytecode = fragmentModule->m_d3dBytecode.data();
    psoDesc.PS.BytecodeLength = fragmentModule->m_d3dBytecode.size();
  }
  // else: psoDesc.PS stays zero — D3D12 allows null PS for depth-only.
  psoDesc.BlendState = blendDesc;
  psoDesc.SampleMask = UINT_MAX;
  psoDesc.RasterizerState = rastDesc;
  psoDesc.DepthStencilState = dsDesc;
  psoDesc.InputLayout = {elements, elementCount};
  psoDesc.PrimitiveTopologyType = oreTopologyTypeToD3D12(desc.topology);
  psoDesc.NumRenderTargets = desc.colorCount;
  for (uint32_t i = 0; i < desc.colorCount; ++i)
    psoDesc.RTVFormats[i] = oreFormatInfoD3D12(desc.colorTargets[i].format).rtv;
  psoDesc.DSVFormat = dsvFormat;
  psoDesc.SampleDesc.Count = desc.sampleCount;
  psoDesc.SampleDesc.Quality = 0;

  HRESULT hr = m_d3dDevice->CreateGraphicsPipelineState(
      &psoDesc,
      IID_PPV_ARGS(pipeline->m_d3dPSO.GetAddressOf()));
  if (FAILED(hr))
  {
    if (outError)
      *outError = "CreateGraphicsPipelineState failed";
    return nullptr;
  }

  return pipeline;
#else
  (void)desc;
  return {};
#endif
}

// =====================================================================

// ============================================================================
// d3d12MakeBindGroup
// ============================================================================

rcp<BindGroup> ContextD3D12::d3d12MakeBindGroup(const BindGroupDesc& desc)
{
#if defined(ORE_BACKEND_D3D12)
  if (desc.layout == nullptr)
  {
    setLastError("GPUBindGroup.new: BindGroupDesc::layout is null");
    return nullptr;
  }
  if (std::string err; !validateBindGroupDesc(
          desc,
          &err,
          m_features.storageBuffers ? StorageBinding::bound
                                    : StorageBinding::refused,
          m_features.storageTextures ? StorageBinding::bound
                                     : StorageBinding::refused,
          m_features.float32Filterable,
          m_features.maxUniformBufferSize))
  {
    setLastError("GPUBindGroup.new: %s", err.c_str());
    return nullptr;
  }
  BindGroupLayout* layout = desc.layout;
  const uint32_t groupIndex = layout->groupIndex();
  if (groupIndex >= kMaxBindGroups)
  {
    setLastError(
        "GPUBindGroup.new: layout->groupIndex %u out of range",
        groupIndex);
    return nullptr;
  }

  auto bg = rcp<BindGroupD3D12>(new BindGroupD3D12(m_manager));
  bg->m_layoutRef = ref_rcp(layout);
  bg->recordBindings(desc);

  // Count dynamic-offset UBOs declared by the layout — authoritative.
  uint32_t dynamicCount = 0;
  for (const auto& e : layout->entries())
  {
    if (e.kind == BindingKind::uniformBuffer && e.hasDynamicOffset)
      ++dynamicCount;
  }
  bg->m_dynamicOffsetCount = dynamicCount;

  // Per range type, the layout's registers this group has filled.
  std::bitset<UINT8_MAX + 1> taken[4];
  // A binding's place in the group's tables is its layout's native slot, of
  // whichever stage reads it. The pipeline's root signature names the register.
  auto nativeSlot = [&](uint32_t binding,
                        BindingKind expected,
                        uint32_t* outSlot,
                        uint32_t slotLimit) -> bool {
    const BindGroupLayoutEntry* le = layout->findEntry(binding);
    if (le == nullptr)
    {
      setLastError(
          "GPUBindGroup.new: (group=%u, binding=%u) not declared "
          "in BindGroupLayout",
          groupIndex,
          binding);
      return false;
    }
    const bool kindOK = le->kind == expected ||
                        ((le->kind == BindingKind::sampler ||
                          le->kind == BindingKind::comparisonSampler) &&
                         (expected == BindingKind::sampler ||
                          expected == BindingKind::comparisonSampler));
    if (!kindOK)
    {
      setLastError(
          "GPUBindGroup.new: (group=%u, binding=%u) layout kind "
          "mismatch",
          groupIndex,
          binding);
      return false;
    }
    uint32_t s = stageSharedSlot(*le);
    if (s == BindGroupLayoutEntry::kNativeSlotAbsent)
    {
      setLastError(
          "GPUBindGroup.new: (group=%u, binding=%u) layout has "
          "no resolved native slot — call "
          "makeLayoutFromShader",
          groupIndex,
          binding);
      return false;
    }
    if (std::string err; !validateRegisterLimit(
            groupIndex,
            binding,
            s,
            slotLimit,
            "Direct3D 12",
            &err))
    {
      setLastError("GPUBindGroup.new: %s", err.c_str());
      return false;
    }
    // A layout of two shaders can number a binding of each alike.
    std::bitset<UINT8_MAX + 1>& seen = taken[d3d12RangeType(*le)];
    if (seen[s])
    {
      setLastError(
          "GPUBindGroup.new: (group=%u, binding=%u) shares register %u with "
          "another binding of its layout, whose two shaders number them alike",
          groupIndex,
          binding,
          s);
      return false;
    }
    seen.set(s);
    *outSlot = s;
    return true;
  };

  // UBO bindings.
  for (uint32_t i = 0; i < desc.uboCount; ++i)
  {
    const auto& entry = desc.ubos[i];
    assert(entry.buffer != nullptr);
    uint32_t slot = 0;
    // Our own cbuffers take the registers from kHlslDrawBaseRegister up.
    if (!nativeSlot(
            entry.slot,
            BindingKind::uniformBuffer,
            &slot,
            kHlslDrawBaseRegister))
    {
      return nullptr;
    }
    auto buffer = lite_rtti_cast<BufferD3D12*>(entry.buffer);
    assert(buffer != nullptr);
    // Store the buffer, not its GPU-VA: the backing can change on a
    // later update(), so the address must be resolved at apply time.
    bg->m_d3dUBOBuffers[slot] = buffer;
    bg->m_d3dUBOOffsets[slot] = entry.offset;
    bg->m_d3dUBOSizes[slot] = entry.size > 0
                                  ? entry.size
                                  : static_cast<uint32_t>(
                                        buffer->size() - entry.offset);
    bg->m_d3dUBOSlotMask |= 1u << slot;
    if (layout->hasDynamicOffset(entry.slot))
      bg->m_d3dUBODynamicOffsetMask |= 1u << slot;
    bg->m_retainedBuffers.push_back(ref_rcp(entry.buffer));
  }

  // Texture bindings.
  for (uint32_t i = 0; i < desc.textureCount; ++i)
  {
    const auto& entry = desc.textures[i];
    auto view = lite_rtti_cast<TextureViewD3D12*>(entry.view);
    assert(view != nullptr);
    const BindGroupLayoutEntry* declared = layout->findEntry(entry.slot);
    if (declared != nullptr && declared->kind == BindingKind::storageTexture)
    {
      // A shader stores through a view of the one mip.
      auto* stored = static_cast<TextureD3D12*>(view->texture());
      BindGroupD3D12::D3D12StorageBinding binding;
      if (!nativeSlot(
              entry.slot,
              BindingKind::storageTexture,
              &binding.slot,
              UINT8_MAX) ||
          !d3d12TakeSlot(
              *m_d3dCpuSrvSlots,
              binding.view,
              "GPUBindGroup.new",
              "storage texture view"))
      {
        return nullptr;
      }
      binding.writable = storageTextureStores(declared->minBindingSize);
      const bool volume = view->dimension() == TextureViewDimension::texture3D;
      if (!binding.writable)
      {
        // One only loaded from is a plain texture of the one mip to the shader.
        D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
        srv.Format = oreFormatInfoD3D12(stored->format()).srv;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (volume)
        {
          srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
          srv.Texture3D.MostDetailedMip = view->baseMipLevel();
          srv.Texture3D.MipLevels = 1;
        }
        else
        {
          srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
          srv.Texture2DArray.MostDetailedMip = view->baseMipLevel();
          srv.Texture2DArray.MipLevels = 1;
          srv.Texture2DArray.FirstArraySlice = view->baseLayer();
          srv.Texture2DArray.ArraySize = view->layerCount();
        }
        m_d3dDevice->CreateShaderResourceView(
            stored->m_d3dTexture.Get(),
            &srv,
            binding.view.handle());
      }
      else
      {
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {};
        uav.Format = oreFormatInfoD3D12(stored->format()).srv;
        if (volume)
        {
          uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
          uav.Texture3D.MipSlice = view->baseMipLevel();
          uav.Texture3D.WSize = UINT_MAX;
        }
        else
        {
          // Our HLSL declares it an array, the one form that reaches a layer,
          // and a view has to be of the dimension declared.
          uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
          uav.Texture2DArray.MipSlice = view->baseMipLevel();
          uav.Texture2DArray.FirstArraySlice = view->baseLayer();
          uav.Texture2DArray.ArraySize = view->layerCount();
        }
        m_d3dDevice->CreateUnorderedAccessView(
            stored->m_d3dTexture.Get(),
            nullptr,
            &uav,
            binding.view.handle());
      }
      binding.texture = stored;
      binding.mip = view->baseMipLevel();
      binding.baseLayer = view->baseLayer();
      binding.layers = view->layerCount();
      bg->m_d3dStorage.push_back(std::move(binding));
      bg->m_retainedViews.push_back(ref_rcp(view));
      continue;
    }
    uint32_t slot = 0;
    if (!nativeSlot(
            entry.slot,
            BindingKind::sampledTexture,
            &slot,
            BindGroupD3D12::kSlots))
    {
      return nullptr;
    }
    bg->m_d3dSrvHandles[slot] = view->m_d3dSrvHandle;
    bg->m_d3dSrvTextures[slot] = view->texture();
    bg->m_d3dSrvSlotMask |= 1u << slot;
    bg->m_retainedViews.push_back(ref_rcp(view));
  }

  // Sampler bindings.
  for (uint32_t i = 0; i < desc.samplerCount; ++i)
  {
    const auto& entry = desc.samplers[i];
    auto sampler = lite_rtti_cast<SamplerD3D12*>(entry.sampler);
    assert(sampler != nullptr);
    uint32_t slot = 0;
    // FXC compiles no sampler register past these.
    if (!nativeSlot(
            entry.slot,
            BindingKind::sampler,
            &slot,
            D3D12_COMMONSHADER_SAMPLER_SLOT_COUNT))
    {
      return nullptr;
    }
    bg->m_d3dSamplerHandles[slot] = sampler->m_d3dSamplerHandle;
    bg->m_d3dSamplerSlotMask |= 1u << slot;
    bg->m_retainedSamplers.push_back(ref_rcp(entry.sampler));
  }

  // Storage entries, which validateBindGroupDesc matched to the layout. The
  // shaders read them as ByteAddressBuffers, so the views are raw words.
  for (uint32_t i = 0; i < desc.storageBufferCount; ++i)
  {
    const auto& entry = desc.storageBuffers[i];
    auto buffer = lite_rtti_cast<BufferD3D12*>(entry.buffer);
    assert(buffer != nullptr);
    const BindingKind kind = layout->findEntry(entry.slot)->kind;
    BindGroupD3D12::D3D12StorageBinding binding;
    if (!nativeSlot(entry.slot, kind, &binding.slot, UINT8_MAX) ||
        !d3d12TakeSlot(
            *m_d3dCpuSrvSlots,
            binding.view,
            "GPUBindGroup.new",
            "storage buffer view"))
    {
      return nullptr;
    }
    const uint32_t size = entry.size != 0 ? entry.size
                                          : buffer->size() - entry.offset;
    binding.buffer = buffer;
    binding.writable = kind == BindingKind::storageBufferRW;
    if (binding.writable)
    {
      D3D12_UNORDERED_ACCESS_VIEW_DESC view = {};
      view.Format = DXGI_FORMAT_R32_TYPELESS;
      view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
      view.Buffer.FirstElement = entry.offset / 4;
      view.Buffer.NumElements = size / 4;
      view.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
      m_d3dDevice->CreateUnorderedAccessView(
          buffer->m_d3dBuffer.Get(),
          nullptr,
          &view,
          binding.view.handle());
    }
    else
    {
      D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
      view.Format = DXGI_FORMAT_R32_TYPELESS;
      view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
      view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      view.Buffer.FirstElement = entry.offset / 4;
      view.Buffer.NumElements = size / 4;
      view.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
      m_d3dDevice->CreateShaderResourceView(
          buffer->m_d3dBuffer.Get(),
          &view,
          binding.view.handle());
    }
    bg->m_d3dStorage.push_back(std::move(binding));
    bg->m_retainedBuffers.push_back(ref_rcp(entry.buffer));
  }

  return bg;
#else
  (void)desc;
  return nullptr;
#endif
}

// ============================================================================
// d3d12MakeBindGroupLayout
// ============================================================================

rcp<BindGroupLayout> ContextD3D12::d3d12MakeBindGroupLayout(
    const BindGroupLayoutDesc& desc)
{
#if defined(ORE_BACKEND_D3D12)
  if (desc.groupIndex >= kMaxBindGroups)
  {
    setLastError(
        "GPUBindGroupLayout: groupIndex %u out of range [0, %u)",
        desc.groupIndex,
        kMaxBindGroups);
    return nullptr;
  }
  auto layout = rcp<BindGroupLayoutD3D12>(new BindGroupLayoutD3D12(m_manager));
  layout->m_groupIndex = desc.groupIndex;
  layout->m_entries.reserve(desc.entryCount);
  for (uint32_t i = 0; i < desc.entryCount; ++i)
    layout->m_entries.push_back(desc.entries[i]);

  // Pre-compute D3D12 per-group descriptor-table shape from the user's
  // entries. The pipeline's root sig will compose these at makePipeline
  // time, assigning final root-parameter indices.
  tallyGroupFromLayoutDesc(desc, &layout->m_d3dGroupParams);
  return layout;
#else
  (void)desc;
  return nullptr;
#endif
}

// ============================================================================
// d3d12SetGroupTables
// ============================================================================

#if defined(ORE_BACKEND_D3D12)
void ContextD3D12::d3d12SetGroupTables(
    const D3D12GroupRootParams& gp,
    BindGroupD3D12* bg,
    const uint32_t* dynamicOffsets,
    uint32_t dynamicOffsetCount,
    UINT srvStart,
    UINT samplerStart,
    bool compute)
{
  uint32_t dynIdx = 0;

  // Merged CBV/SRV/UAV table.
  if (gp.cbvSrvUavRootParamIdx >= 0)
  {
    gpu::D3D12DescriptorHeap* srvHeap = m_d3dGpuSrvHeap.heap.get();
    uint32_t offset = 0;

    // CBVs: create D3D12_CONSTANT_BUFFER_VIEW_DESC descriptors in
    // the shader-visible heap on the fly, one per slot covered by
    // this group's CBV range. Null CBVs are left as default-init
    // descriptor slots (CreateConstantBufferView(nullptr, ...)
    // writes the D3D12-defined null CBV per the spec).
    for (uint8_t i = 0; i < gp.cbvCount; ++i)
    {
      uint8_t globalSlot = gp.cbvBaseGlobalSlot + i;
      D3D12_CPU_DESCRIPTOR_HANDLE dst = srvHeap->cpuHandleForUpload(
          srvStart + offset++);
      if (globalSlot < BindGroupD3D12::kSlots &&
          (bg->m_d3dUBOSlotMask & (1u << globalSlot)))
      {
        // Resolve the live backing now and mark it bound so a later
        // update() orphans instead of racing this draw.
        BufferD3D12* ubo = bg->m_d3dUBOBuffers[globalSlot];
        ubo->markBound();
        D3D12_GPU_VIRTUAL_ADDRESS gpuVA = ubo->currentGpuVA() +
                                          bg->m_d3dUBOOffsets[globalSlot];
        if ((bg->m_d3dUBODynamicOffsetMask & (1u << globalSlot)) &&
            dynIdx < dynamicOffsetCount)
        {
          gpuVA += dynamicOffsets[dynIdx];
          ++dynIdx;
        }
        // CBV sizes must be 256-byte aligned per D3D12 spec.
        uint32_t size = bg->m_d3dUBOSizes[globalSlot];
        size = (size + 255u) & ~255u;
        D3D12_CONSTANT_BUFFER_VIEW_DESC cbv = {};
        cbv.BufferLocation = gpuVA;
        cbv.SizeInBytes = size;
        m_d3dDevice->CreateConstantBufferView(&cbv, dst);
      }
      else
      {
        m_d3dDevice->CreateConstantBufferView(nullptr, dst);
      }
    }

    // Ore owned textures already rest in both shader resource states, so
    // this only moves external or never uploaded ones, which a pass does
    // not also attach.
    for (uint8_t i = 0; i < gp.srvCount; ++i)
    {
      uint8_t globalSlot = gp.srvBaseGlobalSlot + i;
      if (globalSlot >= BindGroupD3D12::kSlots ||
          !(bg->m_d3dSrvSlotMask & (1u << globalSlot)))
      {
        continue;
      }
      TextureD3D12* tex = lite_rtti_cast<TextureD3D12*>(
          bg->m_d3dSrvTextures[globalSlot]);
      if (tex != nullptr)
        d3d12ReadFrom(tex);
    }

    // SRVs, then UAVs: copy each register's CPU descriptor into the heap.
    // A register nothing binds takes the null descriptor, so the table
    // stays well defined.
    const uint32_t viewCount = uint32_t(gp.srvCount) + gp.uavCount;
    for (uint32_t i = 0; i < viewCount; ++i)
    {
      const bool writable = i >= gp.srvCount;
      const uint32_t globalSlot = writable
                                      ? gp.uavBaseGlobalSlot + (i - gp.srvCount)
                                      : gp.srvBaseGlobalSlot + i;
      D3D12_CPU_DESCRIPTOR_HANDLE src = writable ? m_d3dNullUavSlot.handle()
                                                 : m_d3dNullSrvSlot.handle();
      if (!writable && globalSlot < BindGroupD3D12::kSlots &&
          (bg->m_d3dSrvSlotMask & (1u << globalSlot)))
      {
        src = bg->m_d3dSrvHandles[globalSlot];
      }
      else if (const auto* storage = bg->d3d12Storage(globalSlot, writable))
      {
        if (storage->texture != nullptr && !writable)
        {
          d3d12ReadFrom(storage->texture);
        }
        else if (storage->texture != nullptr)
        {
          for (uint32_t layer = 0; layer < storage->layers; ++layer)
          {
            d3d12StoreTo(
                storage->texture,
                storage->texture->d3dSubresource(
                    storage->mip,
                    storage->baseLayer + layer));
          }
        }
        else
        {
          d3d12UseStorage(
              storage->buffer,
              writable ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS
                       : kD3D12ShaderResourceStates);
        }
        src = storage->view.handle();
      }
      m_d3dDevice->CopyDescriptorsSimple(
          1,
          srvHeap->cpuHandleForUpload(srvStart + offset++),
          src,
          D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }

    const D3D12_GPU_DESCRIPTOR_HANDLE gpuHandle = srvHeap->gpuHandleForIndex(
        srvStart);
    const UINT param = static_cast<UINT>(gp.cbvSrvUavRootParamIdx);
    if (compute)
      m_d3dCmdList->SetComputeRootDescriptorTable(param, gpuHandle);
    else
      m_d3dCmdList->SetGraphicsRootDescriptorTable(param, gpuHandle);
  }

  // Sampler table (separate heap type).
  if (gp.samplerRootParamIdx >= 0)
  {
    gpu::D3D12DescriptorHeap* samplerHeap = m_d3dGpuSamplerHeap.heap.get();
    for (uint8_t i = 0; i < gp.samplerCount; ++i)
    {
      uint8_t globalSlot = gp.samplerBaseGlobalSlot + i;
      D3D12_CPU_DESCRIPTOR_HANDLE dst = samplerHeap->cpuHandleForUpload(
          samplerStart + i);
      D3D12_CPU_DESCRIPTOR_HANDLE
      src = globalSlot < BindGroupD3D12::kSlots &&
                    (bg->m_d3dSamplerSlotMask & (1u << globalSlot))
                ? bg->m_d3dSamplerHandles[globalSlot]
                : m_d3dNullSamplerSlot.handle();
      m_d3dDevice->CopyDescriptorsSimple(
          1,
          dst,
          src,
          D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    }
    const D3D12_GPU_DESCRIPTOR_HANDLE
        gpuHandle = samplerHeap->gpuHandleForIndex(samplerStart);
    const UINT param = static_cast<UINT>(gp.samplerRootParamIdx);
    if (compute)
      m_d3dCmdList->SetComputeRootDescriptorTable(param, gpuHandle);
    else
      m_d3dCmdList->SetGraphicsRootDescriptorTable(param, gpuHandle);
  }
}
#endif

// ============================================================================
// Compute
// ============================================================================

rcp<ComputePipeline> ContextD3D12::makeComputePipelineImpl(
    const ComputePipelineDesc& desc,
    std::string* outError)
{
#if defined(ORE_BACKEND_D3D12)
  auto pipeline = rcp<ComputePipelineD3D12>(
      new ComputePipelineD3D12(m_manager, desc));
  if (std::string err; !validateRegisterLimits(
          pipeline->m_bindingMap,
          d3d12RegisterLimit,
          "Direct3D 12",
          &err))
  {
    refuse("GPUComputePipeline.new", err.c_str(), outError);
    return nullptr;
  }
  HRESULT hr = S_OK;
  pipeline->m_d3dRootSig = buildPerPipelineRootSig(
      m_d3dDevice.Get(),
      pipeline->m_bindingMap,
      desc.bindGroupLayouts,
      desc.bindGroupLayoutCount,
      pipeline->m_d3dGroupParams,
      &hr,
      nullptr,
      &pipeline->m_d3dWorkgroupCountParam);
  auto module = lite_rtti_cast<ShaderModuleD3D12*>(desc.module);
  assert(module != nullptr);
  if (pipeline->m_d3dRootSig != nullptr)
  {
    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc = {};
    psoDesc.pRootSignature = pipeline->m_d3dRootSig.Get();
    psoDesc.CS.pShaderBytecode = module->m_d3dBytecode.data();
    psoDesc.CS.BytecodeLength = module->m_d3dBytecode.size();
    hr = m_d3dDevice->CreateComputePipelineState(
        &psoDesc,
        IID_PPV_ARGS(pipeline->m_d3dPSO.GetAddressOf()));
  }
  if (pipeline->m_d3dPSO == nullptr)
  {
    char message[96];
    snprintf(
        message,
        sizeof(message),
        "Direct3D 12 could not build the pipeline (hr=0x%08lx)",
        static_cast<unsigned long>(hr));
    refuse("GPUComputePipeline.new", message, outError);
    return nullptr;
  }
  return pipeline;
#else
  return Context::makeComputePipelineImpl(desc, outError);
#endif
}

std::unique_ptr<ComputePass> ContextD3D12::beginComputePass(
    const ComputePassDesc& desc,
    std::string* outError)
{
#if defined(ORE_BACKEND_D3D12)
  if (!m_features.computeShaders)
    return Context::beginComputePass(desc, outError);
  if (refusesPass(
          "beginComputePass",
          m_d3dCmdList != nullptr,
          m_d3dPassOpen,
          outError))
  {
    return nullptr;
  }
  m_d3dPassOpen = true;
  m_d3dComputeOpen = true;
  d3d12FlushPendingTextureUploads();
  d3d12FlushPendingStorageCopies();
  d3d12BeginProfilePass(gpuPassLabel(desc));
  return std::make_unique<ComputePassD3D12>(this);
#else
  return Context::beginComputePass(desc, outError);
#endif
}

// ============================================================================
// d3d12BeginRenderPass
// ============================================================================

std::unique_ptr<RenderPass> ContextD3D12::d3d12BeginRenderPass(
    const RenderPassDesc& desc,
    std::string* outError)
{
#if defined(ORE_BACKEND_D3D12)
  if (refusesPass(
          "beginRenderPass",
          m_d3dCmdList != nullptr,
          m_d3dComputeOpen,
          outError))
  {
    return nullptr;
  }
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    if (desc.colorAttachments[i].depthSlice != kDepthSliceUndefined &&
        !m_d3dSliceRtvSlots[i] &&
        !d3d12TakeSlot(
            *m_d3dCpuRtvSlots,
            m_d3dSliceRtvSlots[i],
            "beginRenderPass",
            "render target view"))
    {
      if (outError)
        *outError = lastError();
      return nullptr;
    }
  }
  // Drain uploads staged mid-frame before the pass reads the textures.
  d3d12FlushPendingTextureUploads();
  d3d12FlushPendingStorageCopies();
  m_d3dPassOpen = true;
  d3d12BeginProfilePass(gpuPassLabel(desc));

  std::unique_ptr<RenderPassD3D12> pass(new RenderPassD3D12(this));
  pass->m_d3dCmdList = m_d3dCmdList;
  pass->m_d3dDevice = m_d3dDevice.Get();
  pass->m_d3dContext = this;
  pass->m_d3dFrameSerial = m_d3dFrameSerial;
  // `m_d3dCurrentRootSig` starts nullptr; the first `setPipeline`
  // calls `SetGraphicsRootSignature` with the pipeline's sig (every
  // pipeline ships with its own per RFC v5 §3.2.2).
  pass->populateAttachmentMetadata(desc);
  // Collect RTVs and DSV handles, transitioning resources to the correct
  // state.
  D3D12_CPU_DESCRIPTOR_HANDLE rtvHandles[4] = {};
  D3D12_CPU_DESCRIPTOR_HANDLE dsvHandle = {};
  bool hasDsv = false;

  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    TextureViewD3D12* view = lite_rtti_cast<TextureViewD3D12*>(
        desc.colorAttachments[i].view);
    assert(view != nullptr);

    TextureD3D12* tex = lite_rtti_cast<TextureD3D12*>(view->texture());
    assert(tex != nullptr);
    const D3D12AttachedRange range = tex->d3dAttachedRange(view);
    // The slices of a mip level are one subresource, which the first
    // attachment to name it moves here and back at finish.
    bool moved = false;
    for (uint32_t j = 0; j < i; ++j)
    {
      moved = moved || (pass->m_d3dColorTextures[j] == tex &&
                        pass->m_d3dColorRanges[j].mip == range.mip &&
                        pass->m_d3dColorRanges[j].baseLayer == range.baseLayer);
    }
    if (!moved)
    {
      tex->d3dTransition(
          m_d3dCmdList,
          range,
          tex->m_d3dCurrentState,
          D3D12_RESOURCE_STATE_RENDER_TARGET);
      pass->m_d3dColorResources[i] = tex->m_d3dTexture.Get();
    }

    rtvHandles[i] = view->m_d3dRtvHandle;
    const uint32_t slice = desc.colorAttachments[i].depthSlice;
    if (slice != kDepthSliceUndefined)
    {
      D3D12_RENDER_TARGET_VIEW_DESC rtvDesc = {};
      rtvDesc.Format = oreFormatInfoD3D12(tex->format()).rtv;
      rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D;
      rtvDesc.Texture3D.MipSlice = range.mip;
      rtvDesc.Texture3D.FirstWSlice = slice;
      rtvDesc.Texture3D.WSize = 1;
      rtvHandles[i] = m_d3dSliceRtvSlots[i].handle();
      m_d3dDevice->CreateRenderTargetView(
          tex->m_d3dTexture.Get(),
          &rtvDesc,
          rtvHandles[i]);
    }

    // Record what finish() moves back. External textures go back to their
    // owner's state.
    pass->m_d3dColorTextures[i] = tex;
    pass->m_d3dColorRanges[i] = range;
    pass->m_d3dColorFinalStates[i] = tex->m_d3dIsExternal
                                         ? tex->m_d3dExternalState
                                         : tex->m_d3dCurrentState;
    pass->m_d3dColorCount++;

    // Record MSAA resolve pair if present. D3D12 subresource index
    // for the common single-plane case is mipLevel + arraySlice*mipCount.
    TextureViewD3D12* resolveView = lite_rtti_cast<TextureViewD3D12*>(
        desc.colorAttachments[i].resolveTarget);
    if (resolveView != nullptr && resolveView->texture() != nullptr)
    {
      TextureD3D12* resolveTex = lite_rtti_cast<TextureD3D12*>(
          resolveView->texture());
      assert(resolveTex != nullptr);
      auto& r = pass->m_d3dResolves[pass->m_d3dResolveCount++];
      r.msaa = tex->m_d3dTexture.Get();
      r.resolve = resolveTex->m_d3dTexture.Get();
      r.resolveTex = resolveTex;
      r.format = oreFormatInfoD3D12(resolveTex->format()).resource;
      r.msaaSubresource = tex->d3dSubresource(range.mip, range.baseLayer);
      r.resolveSubresource = resolveTex->d3dSubresource(
          resolveView->baseMipLevel(),
          resolveView->baseLayer());
      r.resolvePriorState = resolveTex->m_d3dCurrentState;
      r.resolveFinalState = resolveTex->m_d3dIsExternal
                                ? resolveTex->m_d3dExternalState
                                : resolveTex->m_d3dCurrentState;
    }
  }

  if (desc.depthStencil.view)
  {
    TextureViewD3D12* dsView = lite_rtti_cast<TextureViewD3D12*>(
        desc.depthStencil.view);
    assert(dsView != nullptr);
    TextureD3D12* dsTex = lite_rtti_cast<TextureD3D12*>(dsView->texture());
    assert(dsTex != nullptr);

    const D3D12AttachedRange dsRange = dsTex->d3dAttachedRange(dsView);
    dsTex->d3dTransition(
        m_d3dCmdList,
        dsRange,
        dsTex->m_d3dCurrentState,
        D3D12_RESOURCE_STATE_DEPTH_WRITE);

    dsvHandle = dsView->m_d3dDsvHandle;
    hasDsv = true;

    pass->m_d3dDepthTexture = dsTex;
    pass->m_d3dDepthRange = dsRange;
  }

  m_d3dCmdList->OMSetRenderTargets(
      desc.colorCount,
      rtvHandles,
      FALSE,
      hasDsv ? &dsvHandle : nullptr);

  // Handle clear ops.
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const auto& ca = desc.colorAttachments[i];
    if (ca.loadOp == LoadOp::clear)
    {
      float c[4] =
          {ca.clearColor.r, ca.clearColor.g, ca.clearColor.b, ca.clearColor.a};
      std::array<uint32_t, 4> whole;
      if (integerClearColor(ca, whole))
      {
        for (size_t channel = 0; channel < whole.size(); ++channel)
          c[channel] = static_cast<float>(whole[channel]);
      }
      m_d3dCmdList->ClearRenderTargetView(rtvHandles[i], c, 0, nullptr);
    }
  }

  // Default viewport + scissor covering the full attachment. D3D12
  // initialises viewport/scissor to zero on a fresh command list which
  // clips all geometry. Metal defaults to the full attachment size, so
  // scripts that omit setViewport() work on Metal but would produce empty
  // output on D3D12 without this. Mirrors d3d11BeginRenderPass.
  {
    uint32_t w = 0, h = 0;
    if (desc.colorCount > 0 && desc.colorAttachments[0].view)
    {
      w = desc.colorAttachments[0].view->width();
      h = desc.colorAttachments[0].view->height();
    }
    else if (desc.depthStencil.view)
    {
      w = desc.depthStencil.view->width();
      h = desc.depthStencil.view->height();
    }
    if (w > 0 && h > 0)
    {
      D3D12_VIEWPORT vp =
          {0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f};
      m_d3dCmdList->RSSetViewports(1, &vp);
      D3D12_RECT scissor = {0, 0, (LONG)w, (LONG)h};
      m_d3dCmdList->RSSetScissorRects(1, &scissor);
    }
  }

  if (hasDsv && desc.depthStencil.view)
  {
    D3D12_CLEAR_FLAGS clearFlags = {};
    if (desc.depthStencil.depthLoadOp == LoadOp::clear)
      clearFlags |= D3D12_CLEAR_FLAG_DEPTH;
    TextureFormat depthFmt = desc.depthStencil.view->texture()->format();
    bool hasStencil =
        (depthFmt == TextureFormat::depth24plusStencil8 ||
         depthFmt == TextureFormat::depth32floatStencil8);
    if (hasStencil && desc.depthStencil.stencilLoadOp == LoadOp::clear)
      clearFlags |= D3D12_CLEAR_FLAG_STENCIL;
    if (clearFlags)
      m_d3dCmdList->ClearDepthStencilView(
          dsvHandle,
          clearFlags,
          desc.depthStencil.depthClearValue,
          static_cast<UINT8>(desc.depthStencil.stencilClearValue),
          0,
          nullptr);
  }

  return pass;
#else
  (void)desc;
  return RenderPass{};
#endif
}

// ============================================================================
// d3d12WrapTarget
// ============================================================================

rcp<TextureView> ContextD3D12::d3d12WrapTarget(
    gpu::RenderTarget* target,
    bool canvas)
{
#if defined(ORE_BACKEND_D3D12)
  assert(target != nullptr);

  auto* d3dTarget = static_cast<gpu::RenderTargetD3D12*>(target);
  gpu::D3D12Texture* d3dTex = d3dTarget->targetTexture();
  if (d3dTex == nullptr)
  {
    return nullptr;
  }

  DXGI_FORMAT dxgiFmt = d3dTex->format();

  TextureFormat oreFormat;
  switch (dxgiFmt)
  {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
      oreFormat = TextureFormat::rgba8unorm;
      break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
      oreFormat = TextureFormat::rgba16float;
      break;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
      oreFormat = TextureFormat::rgb10a2unorm;
      break;
    default: /* DXGI_FORMAT_B8G8R8A8_UNORM */
      oreFormat = TextureFormat::bgra8unorm;
      break;
  }

  TextureDesc texDesc{};
  texDesc.width = target->width();
  texDesc.height = target->height();
  texDesc.format = oreFormat;
  texDesc.type = TextureType::texture2D;
  texDesc.renderTarget = true;
  texDesc.numMipmaps = 1;
  texDesc.sampleCount = 1;

  // A host target frees on its last release, not in purgatory, since its
  // back buffer reference would fail the host's ResizeBuffers.
  auto manager = canvas ? m_manager : nullptr;
  auto texture = rcp<TextureD3D12>(new TextureD3D12(manager, texDesc));
  texture->m_d3dTexture = d3dTex->resource(); // Borrow — RenderCanvas owns it.
  // Rive tracks a host target's state and draws into it after us, so it
  // moves to and stays a render target through Rive's own tracking.
  if (!canvas && m_d3dCmdList != nullptr &&
      d3dTex->lastState() != D3D12_RESOURCE_STATE_RENDER_TARGET)
  {
    static_cast<gpu::D3D12ResourceManager*>(d3dTex->manager())
        ->transition(m_d3dCmdList, d3dTex, D3D12_RESOURCE_STATE_RENDER_TARGET);
  }
  const D3D12_RESOURCE_STATES ownerState = canvas ? D3D12_RESOURCE_STATE_COMMON
                                                  : d3dTex->lastState();
  texture->m_d3dCurrentState = ownerState;
  texture->m_d3dExternalState = ownerState;
  texture->m_d3dIsExternal = true;
  texture->m_d3dDevice = m_d3dDevice.Get();
  texture->m_d3dOreContext = this;

  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.baseMipLevel = 0;
  viewDesc.mipCount = 1;
  viewDesc.baseLayer = 0;
  viewDesc.layerCount = 1;

  auto view = rcp<TextureViewD3D12>(
      new TextureViewD3D12(manager, std::move(texture), viewDesc));

  // SRV so a later pass can sample the canvas after rendering into it;
  // without it a bind group copies a null descriptor and the debug layer
  // faults.
  if (canvas)
  {
    view->m_d3dSrvSlot = m_d3dCpuSrvSlots->take();
  }
  if (view->m_d3dSrvSlot)
  {
    D3D12_CPU_DESCRIPTOR_HANDLE srvHandle = view->m_d3dSrvSlot.handle();

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format = dxgiFmt;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;

    m_d3dDevice->CreateShaderResourceView(
        d3dTex->resource(),
        &srvDesc,
        srvHandle);
    view->m_d3dSrvHandle = srvHandle;
  }

  // Create the RTV in our CPU RTV heap. Passes copy RTVs as they record,
  // so last frame's target slot is free to rewrite.
  D3D12_CPU_DESCRIPTOR_HANDLE handle;
  if (canvas)
  {
    if (!d3d12TakeSlot(
            *m_d3dCpuRtvSlots,
            view->m_d3dRtvSlot,
            "wrapCanvasTexture",
            "render target view"))
    {
      return nullptr;
    }
    handle = view->m_d3dRtvSlot.handle();
  }
  else
  {
    if (!m_d3dTargetRtvSlot && !d3d12TakeSlot(
                                   *m_d3dCpuRtvSlots,
                                   m_d3dTargetRtvSlot,
                                   "wrapRenderTarget",
                                   "render target view"))
    {
      return nullptr;
    }
    handle = m_d3dTargetRtvSlot.handle();
  }

  D3D12_RENDER_TARGET_VIEW_DESC rtvDesc = {};
  rtvDesc.Format = dxgiFmt;
  rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
  rtvDesc.Texture2D.MipSlice = 0;

  m_d3dDevice->CreateRenderTargetView(d3dTex->resource(), &rtvDesc, handle);
  view->m_d3dRtvHandle = handle;

  return view;
#else
  (void)target;
  (void)canvas;
  return {};
#endif
}

rcp<TextureView> ContextD3D12::d3d12WrapRiveTexture(
    gpu::Texture* gpuTex,
    uint32_t w,
    uint32_t h)
{
#if defined(ORE_BACKEND_D3D12)
  if (!gpuTex)
    return nullptr;

  // nativeHandle() returns a D3D12Texture* for D3D12.
  auto* d3dTex = static_cast<gpu::D3D12Texture*>(gpuTex->nativeHandle());
  if (!d3dTex)
    return nullptr;

  DXGI_FORMAT dxgiFmt = d3dTex->format();

  TextureFormat oreFormat;
  switch (dxgiFmt)
  {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
      oreFormat = TextureFormat::rgba8unorm;
      break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
      oreFormat = TextureFormat::rgba16float;
      break;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
      oreFormat = TextureFormat::rgb10a2unorm;
      break;
    default: /* DXGI_FORMAT_B8G8R8A8_UNORM */
      oreFormat = TextureFormat::bgra8unorm;
      break;
  }

  TextureDesc texDesc{};
  texDesc.width = w;
  texDesc.height = h;
  texDesc.format = oreFormat;
  texDesc.type = TextureType::texture2D;
  texDesc.renderTarget = false;
  texDesc.numMipmaps = 1;
  texDesc.sampleCount = 1;

  auto texture = rcp<TextureD3D12>(new TextureD3D12(m_manager, texDesc));
  texture->m_d3dTexture = d3dTex->resource(); // Borrow.
  texture->m_d3dCurrentState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  texture->m_d3dIsExternal = true;
  texture->m_d3dDevice = m_d3dDevice.Get();
  texture->m_d3dOreContext = this;

  // The Rive texture may be in any state coming out of  Rive's last recording
  // (e.g. RENDER_TARGET from a PLS flush). Emit a transition into the same CL
  // so the draw we're about to record sees it in PIXEL_SHADER_RESOURCE. This
  // is the D3D12 analogue of the Vulkan wrapRiveTexture barrier — but we only
  // do it when external-CL mode is active, because in owned-CL mode the Ore
  // CL is submitted before Rive's CL and a barrier recorded here would
  // reference a state the texture isn't actually in at submission time.
  auto* manager = static_cast<gpu::D3D12ResourceManager*>(d3dTex->manager());
  if (manager != nullptr &&
      d3dTex->lastState() != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
  {
    if (m_d3dCmdList == nullptr)
    {
      // No list to record the transition, and the wrap outlives this
      // call via the resident table; a view over a wrong-state texture
      // reads garbage silently, so refuse instead.
      setLastError("Ore D3D12: wrapRiveTexture needs an open frame to "
                   "transition the texture");
      return nullptr;
    }
    manager->transition(
        m_d3dCmdList,
        d3dTex,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  }

  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.baseMipLevel = 0;
  viewDesc.mipCount = 1;
  viewDesc.baseLayer = 0;
  viewDesc.layerCount = 1;

  auto view = rcp<TextureViewD3D12>(
      new TextureViewD3D12(m_manager, std::move(texture), viewDesc));
  // Create SRV for sampling (images are read-only, no RTV needed).
  if (!d3d12TakeSlot(
          *m_d3dCpuSrvSlots,
          view->m_d3dSrvSlot,
          "wrapRiveTexture",
          "shader view"))
  {
    return nullptr;
  }
  D3D12_CPU_DESCRIPTOR_HANDLE srvHandle = view->m_d3dSrvSlot.handle();

  D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
  srvDesc.Format = dxgiFmt;
  srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  srvDesc.Texture2D.MipLevels = 1;

  m_d3dDevice->CreateShaderResourceView(
      d3dTex->resource(),
      &srvDesc,
      srvHandle);
  view->m_d3dSrvHandle = srvHandle;
  return view;
#else
  (void)gpuTex;
  (void)w;
  (void)h;
  return nullptr;
#endif
}

// ============================================================================
// Public method definitions (D3D12-only builds)
// ============================================================================

rcp<Buffer> ContextD3D12::makeBuffer(const BufferDesc& desc)
{
  if (refusesBuffer(desc))
    return nullptr;
  return d3d12MakeBuffer(desc);
}

rcp<Texture> ContextD3D12::makeTexture(const TextureDesc& desc)
{
  return d3d12MakeTexture(desc);
}

rcp<TextureView> ContextD3D12::makeTextureViewImpl(const TextureViewDesc& desc)
{
  return d3d12MakeTextureView(desc);
}

rcp<Sampler> ContextD3D12::makeSampler(const SamplerDesc& desc)
{
  return describedSampler(d3d12MakeSampler(desc), desc);
}

rcp<ShaderModule> ContextD3D12::makeShaderModule(const ShaderModuleDesc& desc)
{
  return d3d12MakeShaderModule(desc);
}

rcp<Pipeline> ContextD3D12::makePipeline(
    const PipelineDesc& desc,
    std::string* outError)
{
  return d3d12MakePipeline(desc, outError);
}

rcp<BindGroup> ContextD3D12::makeBindGroup(const BindGroupDesc& desc)
{
  return d3d12MakeBindGroup(desc);
}

rcp<BindGroupLayout> ContextD3D12::makeBindGroupLayout(
    const BindGroupLayoutDesc& desc)
{
  return d3d12MakeBindGroupLayout(desc);
}

std::unique_ptr<RenderPass> ContextD3D12::beginRenderPass(
    const RenderPassDesc& desc,
    std::string* outError)
{
  return d3d12BeginRenderPass(desc, outError);
}

rcp<TextureView> ContextD3D12::wrapCanvasTexture(gpu::RenderCanvas* canvas)
{
  assert(canvas != nullptr);
  return d3d12WrapTarget(canvas->renderTarget(), true);
}

rcp<TextureView> ContextD3D12::wrapRenderTarget(gpu::RenderTarget* target)
{
  return target != nullptr ? d3d12WrapTarget(target, false) : nullptr;
}

rcp<TextureView> ContextD3D12::wrapRiveTexture(
    gpu::Texture* gpuTex,
    uint32_t w,
    uint32_t h)
{
  return d3d12WrapRiveTexture(gpuTex, w, h);
}

} // namespace rive::ore
