/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/ore/ore_context_d3d11.hpp"
#include "ore_bind_group_d3d11.hpp"
#include "ore_buffer_d3d11.hpp"
#include "ore_compute_d3d11.hpp"
#include "ore_texture_d3d11.hpp"
#include "ore_sampler_d3d11.hpp"
#include "ore_shader_module_d3d11.hpp"
#include "ore_pipeline_d3d11.hpp"
#include "ore_render_pass_d3d11.hpp"
#include "../ore_d3d_compile.hpp"
#include "../ore_hlsl_draw_base.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/d3d11/render_context_d3d_impl.hpp"
#include "rive/rive_types.hpp"

#include <d3d11.h>
#include <wrl/client.h>
#include <cstring>
#include <string>

using Microsoft::WRL::ComPtr;

namespace rive::ore
{

// ============================================================================
// Enum -> DXGI / D3D11 conversion helpers
// ============================================================================

// Format info bundle: resource format (typeless for depth), SRV, RTV, DSV.
struct D3D11FormatInfo
{
  DXGI_FORMAT resource; // Texture resource format (typeless for depth).
  DXGI_FORMAT srv;      // SRV format for sampling.
  DXGI_FORMAT rtv;      // RTV format (UNKNOWN for depth).
  DXGI_FORMAT dsv;      // DSV format (UNKNOWN for color).
  bool isDepth;
};

static D3D11FormatInfo oreFormatInfo(TextureFormat fmt)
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
    // Depth formats: typeless resource so both DSV and SRV are possible.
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
    // Block-compressed (supported on D3D11 feature level 11.0).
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
    // ETC2/ASTC are not natively supported by D3D11. These are valid
    // `TextureFormat` enum values that a Lua script can legitimately
    // request, so we must NOT crash here — `d3d11MakeTexture`
    // detects the `DXGI_FORMAT_UNKNOWN` resource sentinel and
    // surfaces a clear `setLastError` instead. Per the
    // `feedback_lua_gpu_misuse_validation` rule.
    case TextureFormat::etc2rgb8:
    case TextureFormat::etc2rgba8:
    case TextureFormat::astc4x4:
    case TextureFormat::astc6x6:
    case TextureFormat::astc8x8:
      return {
          DXGI_FORMAT_UNKNOWN,
          DXGI_FORMAT_UNKNOWN,
          DXGI_FORMAT_UNKNOWN,
          DXGI_FORMAT_UNKNOWN,
          false};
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
  // C++ enum cast-from-int — not reachable from Lua (the bridge
  // validates enum strings). Crash here is a programmer error.
  RIVE_UNREACHABLE();
}

static D3D11_FILTER oreFilterToD3D(
    Filter min,
    Filter mag,
    Filter mip,
    CompareFunction compare,
    uint32_t aniso)
{
  bool isCompare = (compare != CompareFunction::none);
  if (aniso > 1)
    return isCompare ? D3D11_FILTER_COMPARISON_ANISOTROPIC
                     : D3D11_FILTER_ANISOTROPIC;

  // Build the filter from min/mag/mip combinations.
  if (min == Filter::linear && mag == Filter::linear && mip == Filter::linear)
    return isCompare ? D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR
                     : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  if (min == Filter::linear && mag == Filter::linear && mip == Filter::nearest)
    return isCompare ? D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT
                     : D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
  if (min == Filter::linear && mag == Filter::nearest && mip == Filter::linear)
    return isCompare ? D3D11_FILTER_COMPARISON_MIN_LINEAR_MAG_POINT_MIP_LINEAR
                     : D3D11_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR;
  if (min == Filter::linear && mag == Filter::nearest && mip == Filter::nearest)
    return isCompare ? D3D11_FILTER_COMPARISON_MIN_LINEAR_MAG_MIP_POINT
                     : D3D11_FILTER_MIN_LINEAR_MAG_MIP_POINT;
  if (min == Filter::nearest && mag == Filter::linear && mip == Filter::linear)
    return isCompare ? D3D11_FILTER_COMPARISON_MIN_POINT_MAG_MIP_LINEAR
                     : D3D11_FILTER_MIN_POINT_MAG_MIP_LINEAR;
  if (min == Filter::nearest && mag == Filter::linear && mip == Filter::nearest)
    return isCompare ? D3D11_FILTER_COMPARISON_MIN_POINT_MAG_LINEAR_MIP_POINT
                     : D3D11_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT;
  if (min == Filter::nearest && mag == Filter::nearest && mip == Filter::linear)
    return isCompare ? D3D11_FILTER_COMPARISON_MIN_MAG_POINT_MIP_LINEAR
                     : D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR;
  // nearest/nearest/nearest
  return isCompare ? D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT
                   : D3D11_FILTER_MIN_MAG_MIP_POINT;
}

static D3D11_TEXTURE_ADDRESS_MODE oreWrapToD3D(WrapMode mode)
{
  switch (mode)
  {
    case WrapMode::repeat:
      return D3D11_TEXTURE_ADDRESS_WRAP;
    case WrapMode::mirrorRepeat:
      return D3D11_TEXTURE_ADDRESS_MIRROR;
    case WrapMode::clampToEdge:
      return D3D11_TEXTURE_ADDRESS_CLAMP;
  }
  RIVE_UNREACHABLE();
}

static D3D11_COMPARISON_FUNC oreCompareFunctionToD3D(CompareFunction fn)
{
  switch (fn)
  {
    case CompareFunction::none:
    case CompareFunction::never:
      return D3D11_COMPARISON_NEVER;
    case CompareFunction::less:
      return D3D11_COMPARISON_LESS;
    case CompareFunction::equal:
      return D3D11_COMPARISON_EQUAL;
    case CompareFunction::lessEqual:
      return D3D11_COMPARISON_LESS_EQUAL;
    case CompareFunction::greater:
      return D3D11_COMPARISON_GREATER;
    case CompareFunction::notEqual:
      return D3D11_COMPARISON_NOT_EQUAL;
    case CompareFunction::greaterEqual:
      return D3D11_COMPARISON_GREATER_EQUAL;
    case CompareFunction::always:
      return D3D11_COMPARISON_ALWAYS;
  }
  RIVE_UNREACHABLE();
}

static D3D11_BLEND oreBlendFactorToD3D(BlendFactor f)
{
  switch (f)
  {
    case BlendFactor::zero:
      return D3D11_BLEND_ZERO;
    case BlendFactor::one:
      return D3D11_BLEND_ONE;
    case BlendFactor::srcColor:
      return D3D11_BLEND_SRC_COLOR;
    case BlendFactor::oneMinusSrcColor:
      return D3D11_BLEND_INV_SRC_COLOR;
    case BlendFactor::srcAlpha:
      return D3D11_BLEND_SRC_ALPHA;
    case BlendFactor::oneMinusSrcAlpha:
      return D3D11_BLEND_INV_SRC_ALPHA;
    case BlendFactor::dstColor:
      return D3D11_BLEND_DEST_COLOR;
    case BlendFactor::oneMinusDstColor:
      return D3D11_BLEND_INV_DEST_COLOR;
    case BlendFactor::dstAlpha:
      return D3D11_BLEND_DEST_ALPHA;
    case BlendFactor::oneMinusDstAlpha:
      return D3D11_BLEND_INV_DEST_ALPHA;
    case BlendFactor::srcAlphaSaturated:
      return D3D11_BLEND_SRC_ALPHA_SAT;
    case BlendFactor::blendColor:
      return D3D11_BLEND_BLEND_FACTOR;
    case BlendFactor::oneMinusBlendColor:
      return D3D11_BLEND_INV_BLEND_FACTOR;
  }
  RIVE_UNREACHABLE();
}

static D3D11_BLEND_OP oreBlendOpToD3D(BlendOp op)
{
  switch (op)
  {
    case BlendOp::add:
      return D3D11_BLEND_OP_ADD;
    case BlendOp::subtract:
      return D3D11_BLEND_OP_SUBTRACT;
    case BlendOp::reverseSubtract:
      return D3D11_BLEND_OP_REV_SUBTRACT;
    case BlendOp::min:
      return D3D11_BLEND_OP_MIN;
    case BlendOp::max:
      return D3D11_BLEND_OP_MAX;
  }
  RIVE_UNREACHABLE();
}

static D3D11_STENCIL_OP oreStencilOpToD3D(StencilOp op)
{
  switch (op)
  {
    case StencilOp::keep:
      return D3D11_STENCIL_OP_KEEP;
    case StencilOp::zero:
      return D3D11_STENCIL_OP_ZERO;
    case StencilOp::replace:
      return D3D11_STENCIL_OP_REPLACE;
    case StencilOp::incrementClamp:
      return D3D11_STENCIL_OP_INCR_SAT;
    case StencilOp::decrementClamp:
      return D3D11_STENCIL_OP_DECR_SAT;
    case StencilOp::invert:
      return D3D11_STENCIL_OP_INVERT;
    case StencilOp::incrementWrap:
      return D3D11_STENCIL_OP_INCR;
    case StencilOp::decrementWrap:
      return D3D11_STENCIL_OP_DECR;
  }
  RIVE_UNREACHABLE();
}

static D3D11_CULL_MODE oreCullModeToD3D(CullMode mode)
{
  switch (mode)
  {
    case CullMode::none:
      return D3D11_CULL_NONE;
    case CullMode::front:
      return D3D11_CULL_FRONT;
    case CullMode::back:
      return D3D11_CULL_BACK;
  }
  RIVE_UNREACHABLE();
}

static UINT8 oreColorWriteMaskToD3D(ColorWriteMask mask)
{
  UINT8 d3d = 0;
  if ((mask & ColorWriteMask::red) != ColorWriteMask::none)
    d3d |= D3D11_COLOR_WRITE_ENABLE_RED;
  if ((mask & ColorWriteMask::green) != ColorWriteMask::none)
    d3d |= D3D11_COLOR_WRITE_ENABLE_GREEN;
  if ((mask & ColorWriteMask::blue) != ColorWriteMask::none)
    d3d |= D3D11_COLOR_WRITE_ENABLE_BLUE;
  if ((mask & ColorWriteMask::alpha) != ColorWriteMask::none)
    d3d |= D3D11_COLOR_WRITE_ENABLE_ALPHA;
  return d3d;
}

static DXGI_FORMAT oreVertexFormatToDXGI(VertexFormat fmt)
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

// ============================================================================
// D3D11 helper methods — always compiled (used by combined d3d11+d3d12
// dispatch file).
// ============================================================================

// ============================================================================
// d3d11MakeBuffer
// ============================================================================

rcp<Buffer> ContextD3D11::d3d11MakeBuffer(const BufferDesc& desc)
{
  if (desc.immutable && desc.data == nullptr)
  {
    setLastError("GPUBuffer.new: immutable=true requires `data` (the buffer is "
                 "GPU-only after creation)");
    return nullptr;
  }

  auto buffer = rcp<BufferD3D11>(new BufferD3D11(desc.size, desc.usage));
  buffer->m_usages |= desc.extraUsage;
  buffer->m_d3d11Context = m_d3d11Context.Get();
  buffer->m_ctx = this;
  const bool storage = buffer->gpuOwned();
  // A later partial update rewrites the whole buffer, so it needs these. The
  // GPU writes a storage buffer, so no mirror of it stays true.
  if (!desc.immutable && desc.data != nullptr && !storage)
  {
    auto bytes = static_cast<const uint8_t*>(desc.data);
    buffer->m_shadow.assign(bytes, bytes + desc.size);
  }

  if (desc.usage == BufferUsage::readback)
  {
    buffer->m_shadow.resize(desc.size);
    return buffer;
  }

  D3D11_BUFFER_DESC bd{};
  bd.ByteWidth = desc.size;
  if (desc.immutable)
  {
    // GPU-read-only, populated from initData. Fastest path on AMD —
    // no CPU access flag means no shadow copy.
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.CPUAccessFlags = 0;
  }
  else
  {
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  }

  switch (desc.usage)
  {
    case BufferUsage::vertex:
      bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
      break;
    case BufferUsage::index:
      bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
      break;
    case BufferUsage::upload:
    case BufferUsage::uniform:
      // Constant buffers must be a multiple of 16 bytes.
      bd.ByteWidth = (desc.size + 15u) & ~15u;
      bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      break;
    case BufferUsage::storage:
    case BufferUsage::indirect:
      // Shaders reach it through raw views, in whole 4 byte words, and
      // UpdateSubresource writes it where the GPU does. One made for draw
      // arguments alone takes the same form, which Direct3D accepts.
      bd.ByteWidth = (desc.size + 3u) & ~3u;
      bd.Usage = D3D11_USAGE_DEFAULT;
      bd.CPUAccessFlags = 0;
      bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
      bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
      break;
    case BufferUsage::readback:
      // Returned above.
      break;
  }
  if (buffer->hasUsage(BufferUsage::indirect))
    bd.MiscFlags |= D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
  if (buffer->hasUsage(BufferUsage::vertex))
    bd.BindFlags |= D3D11_BIND_VERTEX_BUFFER;
  if (buffer->hasUsage(BufferUsage::index))
    bd.BindFlags |= D3D11_BIND_INDEX_BUFFER;

  D3D11_SUBRESOURCE_DATA initData{};
  initData.pSysMem = desc.data;
  // CreateBuffer reads ByteWidth bytes, past the end of a short source.
  std::vector<uint8_t> padded;
  if (desc.data != nullptr && bd.ByteWidth > desc.size)
  {
    auto bytes = static_cast<const uint8_t*>(desc.data);
    padded.assign(bytes, bytes + desc.size);
    padded.resize(bd.ByteWidth);
    initData.pSysMem = padded.data();
  }
  else if (desc.data == nullptr && storage)
  {
    // A shader may read it before anything writes it, and Metal's is zeroed.
    padded.resize(bd.ByteWidth);
    initData.pSysMem = padded.data();
  }

  HRESULT hr = m_d3d11Device->CreateBuffer(
      &bd,
      initData.pSysMem != nullptr ? &initData : nullptr,
      buffer->m_d3d11Buffer.ReleaseAndGetAddressOf());
  if (FAILED(hr))
  {
    setLastError(
        "GPUBuffer.new: CreateBuffer failed (hr=0x%08x, size=%u)",
        static_cast<unsigned>(hr),
        desc.size);
    return nullptr;
  }

  // Tag with the user's label so RenderDoc / PIX captures show it.
  if (desc.label != nullptr)
  {
    buffer->m_d3d11Buffer->SetPrivateData(
        WKPDID_D3DDebugObjectName,
        static_cast<UINT>(strlen(desc.label)),
        desc.label);
  }

  return buffer;
}

// ============================================================================
// d3d11MakeTexture
// ============================================================================

rcp<Texture> ContextD3D11::d3d11MakeTexture(const TextureDesc& desc)
{
  const D3D11FormatInfo fmtInfo = oreFormatInfo(desc.format);
  // ETC2 / ASTC have no native D3D11 path; `oreFormatInfo` returns
  // an all-`DXGI_FORMAT_UNKNOWN` sentinel for those rather than
  // crashing. Surface a clear error so a Lua script that asks for
  // these on Windows gets a useful message instead of a generic null
  // return.
  if (fmtInfo.resource == DXGI_FORMAT_UNKNOWN)
  {
    setLastError(
        "GPUTexture.new: format %u (etc2*/astc*) has no native "
        "D3D11 mapping; software-decode to rgba8unorm before "
        "upload, or feature-gate via Features::etc2 / ::astc",
        static_cast<unsigned>(desc.format));
    return nullptr;
  }

  auto texture = rcp<TextureD3D11>(new TextureD3D11(desc));
  texture->m_d3d11Context = m_d3d11Context.Get();

  UINT bindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (fmtInfo.isDepth)
    bindFlags |= D3D11_BIND_DEPTH_STENCIL;
  else if (desc.renderTarget)
    bindFlags |= D3D11_BIND_RENDER_TARGET;
  if (desc.storageBinding)
    bindFlags |= D3D11_BIND_UNORDERED_ACCESS;

  if (desc.type == TextureType::texture3D)
  {
    D3D11_TEXTURE3D_DESC td{};
    td.Width = desc.width;
    td.Height = desc.height;
    td.Depth = desc.depthOrArrayLayers;
    td.MipLevels = desc.numMipmaps;
    td.Format = fmtInfo.resource;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = bindFlags;

    ComPtr<ID3D11Texture3D> tex3d;
    HRESULT hr = m_d3d11Device->CreateTexture3D(
        &td,
        nullptr,
        tex3d.GetAddressOf());
    if (FAILED(hr))
      return nullptr;
    texture->m_d3d11Texture = tex3d;
  }
  else
  {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = desc.width;
    td.Height = desc.height;
    td.MipLevels = desc.numMipmaps;
    td.Format = fmtInfo.resource;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = bindFlags;
    td.SampleDesc.Count = desc.sampleCount;
    td.SampleDesc.Quality = 0;

    if (desc.type == TextureType::cube)
    {
      td.ArraySize = 6;
      td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
    }
    else if (desc.type == TextureType::array2D)
    {
      td.ArraySize = desc.depthOrArrayLayers;
    }
    else
    {
      td.ArraySize = 1;
    }

    ComPtr<ID3D11Texture2D> tex2d;
    HRESULT hr = m_d3d11Device->CreateTexture2D(
        &td,
        nullptr,
        tex2d.GetAddressOf());
    if (FAILED(hr))
      return nullptr;
    texture->m_d3d11Texture = tex2d;
  }

  // Tag with the user's label so RenderDoc / PIX captures show it.
  if (desc.label != nullptr && texture->m_d3d11Texture)
  {
    texture->m_d3d11Texture->SetPrivateData(
        WKPDID_D3DDebugObjectName,
        static_cast<UINT>(strlen(desc.label)),
        desc.label);
  }

  texture->m_d3d11OreContext = this;
  texture->nothingFilled();
  // An open pass may read it at once.
  if (m_d3d11PassOpen)
    texture->zeroUnfilled();
  else
    m_newTextures.push_back(texture);
  return texture;
}

void ContextD3D11::d3d11Zero(
    TextureD3D11* texture,
    uint32_t mip,
    uint32_t layer)
{
  const TextureFormat format = texture->format();
  const bool volume = texture->type() == TextureType::texture3D;
  const uint32_t depth = texture->mipDepth(mip);
  ID3D11Resource* resource = texture->m_d3d11Texture.Get();
  if (texture->isRenderTarget() || textureFormatIsDepthStencil(format))
  {
    TextureViewDesc viewDesc;
    viewDesc.texture = texture;
    if (volume)
      viewDesc.dimension = TextureViewDimension::texture3D;
    // A 2D view of an array or a cube cannot name its layer.
    else if (texture->arrayLayers() > 1)
      viewDesc.dimension = TextureViewDimension::array2D;
    viewDesc.baseMipLevel = mip;
    viewDesc.baseLayer = layer;
    viewDesc.layerCount = depth;
    rcp<TextureView> made = d3d11MakeTextureView(viewDesc);
    auto* view = static_cast<TextureViewD3D11*>(made.get());
    if (view != nullptr && view->m_d3dDSV != nullptr)
    {
      m_d3d11Context->ClearDepthStencilView(
          view->m_d3dDSV.Get(),
          textureFormatHasStencil(format)
              ? D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL
              : D3D11_CLEAR_DEPTH,
          0,
          0);
      return;
    }
    if (view != nullptr && view->m_d3dRTV != nullptr)
    {
      const float zeros[4] = {};
      m_d3d11Context->ClearRenderTargetView(view->m_d3dRTV.Get(), zeros);
      return;
    }
  }
  if (texture->isStorageBinding())
  {
    D3D11_UNORDERED_ACCESS_VIEW_DESC viewDesc{};
    viewDesc.Format = oreFormatInfo(format).srv;
    if (volume)
    {
      viewDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
      viewDesc.Texture3D.MipSlice = mip;
      viewDesc.Texture3D.WSize = UINT_MAX;
    }
    else
    {
      viewDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
      viewDesc.Texture2DArray.MipSlice = mip;
      viewDesc.Texture2DArray.FirstArraySlice = layer;
      viewDesc.Texture2DArray.ArraySize = 1;
    }
    ComPtr<ID3D11UnorderedAccessView> view;
    if (SUCCEEDED(m_d3d11Device->CreateUnorderedAccessView(
            resource,
            &viewDesc,
            view.GetAddressOf())))
    {
      // Copies bits whatever the format, where the float clear converts.
      const UINT zeros[4] = {};
      m_d3d11Context->ClearUnorderedAccessViewUint(view.Get(), zeros);
      return;
    }
  }
  const uint32_t side = textureFormatBlockSide(format);
  const uint32_t width = std::max(1u, texture->width() >> mip);
  const uint32_t height = std::max(1u, texture->height() >> mip);
  const UINT rowBytes = (width + side - 1) / side *
                        textureFormatBlockBytes(format);
  const UINT sliceBytes = rowBytes * ((height + side - 1) / side);
  const std::vector<uint8_t> zeros(size_t(sliceBytes) * depth);
  m_d3d11Context->UpdateSubresource(
      resource,
      D3D11CalcSubresource(mip, layer, texture->numMipmaps()),
      nullptr,
      zeros.data(),
      rowBytes,
      sliceBytes);
}

// ============================================================================
// d3d11MakeTextureView
// ============================================================================

rcp<TextureView> ContextD3D11::d3d11MakeTextureView(const TextureViewDesc& desc)
{
  TextureD3D11* tex = lite_rtti_cast<TextureD3D11*>(desc.texture);
  if (!tex)
    return nullptr;

  auto view = rcp<TextureViewD3D11>(new TextureViewD3D11(ref_rcp(tex), desc));

  const D3D11FormatInfo fmtInfo = oreFormatInfo(tex->format());

  // --- Shader Resource View ---
  if (fmtInfo.srv != DXGI_FORMAT_UNKNOWN)
  {
    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = fmtInfo.srv;

    switch (desc.dimension)
    {
      case TextureViewDimension::texture2D:
        if (tex->sampleCount() > 1)
        {
          srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
        }
        else if (tex->arrayLayers() > 1)
        {
          // A 2D view of an array or a cube has no slice to name, so one
          // layer is an array view of it, which a 2D declaration takes.
          srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
          srvDesc.Texture2DArray.MostDetailedMip = desc.baseMipLevel;
          srvDesc.Texture2DArray.MipLevels = desc.mipCount;
          srvDesc.Texture2DArray.FirstArraySlice = desc.baseLayer;
          srvDesc.Texture2DArray.ArraySize = desc.layerCount;
        }
        else
        {
          srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
          srvDesc.Texture2D.MostDetailedMip = desc.baseMipLevel;
          srvDesc.Texture2D.MipLevels = desc.mipCount;
        }
        break;
      case TextureViewDimension::cube:
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
        srvDesc.TextureCube.MostDetailedMip = desc.baseMipLevel;
        srvDesc.TextureCube.MipLevels = desc.mipCount;
        break;
      case TextureViewDimension::cubeArray:
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
        srvDesc.TextureCubeArray.MostDetailedMip = desc.baseMipLevel;
        srvDesc.TextureCubeArray.MipLevels = desc.mipCount;
        srvDesc.TextureCubeArray.First2DArrayFace = desc.baseLayer;
        srvDesc.TextureCubeArray.NumCubes = desc.layerCount / 6;
        break;
      case TextureViewDimension::texture3D:
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
        srvDesc.Texture3D.MostDetailedMip = desc.baseMipLevel;
        srvDesc.Texture3D.MipLevels = desc.mipCount;
        break;
      case TextureViewDimension::array2D:
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        srvDesc.Texture2DArray.MostDetailedMip = desc.baseMipLevel;
        srvDesc.Texture2DArray.MipLevels = desc.mipCount;
        srvDesc.Texture2DArray.FirstArraySlice = desc.baseLayer;
        srvDesc.Texture2DArray.ArraySize = desc.layerCount;
        break;
    }

    m_d3d11Device->CreateShaderResourceView(
        tex->m_d3d11Texture.Get(),
        &srvDesc,
        view->m_d3dSRV.ReleaseAndGetAddressOf());
  }

  // --- Render Target View (color) ---
  if (!fmtInfo.isDepth && tex->isRenderTarget() &&
      fmtInfo.rtv != DXGI_FORMAT_UNKNOWN)
  {
    D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
    rtvDesc.Format = fmtInfo.rtv;

    switch (desc.dimension)
    {
      case TextureViewDimension::texture2D:
        if (tex->sampleCount() > 1)
        {
          rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
        }
        // Use TEXTURE2DARRAY whenever targeting a specific array slice
        // (baseLayer > 0) or multiple layers, because
        // D3D11_RTV_DIMENSION_TEXTURE2D can only address slice 0.
        // This covers cube-face RTVs where each face is a slice.
        else if (desc.layerCount > 1 || desc.baseLayer > 0)
        {
          rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
          rtvDesc.Texture2DArray.MipSlice = desc.baseMipLevel;
          rtvDesc.Texture2DArray.FirstArraySlice = desc.baseLayer;
          rtvDesc.Texture2DArray.ArraySize = desc.layerCount;
        }
        else
        {
          rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
          rtvDesc.Texture2D.MipSlice = desc.baseMipLevel;
        }
        break;
      case TextureViewDimension::cube:
      case TextureViewDimension::cubeArray:
      case TextureViewDimension::array2D:
        rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        rtvDesc.Texture2DArray.MipSlice = desc.baseMipLevel;
        rtvDesc.Texture2DArray.FirstArraySlice = desc.baseLayer;
        rtvDesc.Texture2DArray.ArraySize = desc.layerCount;
        break;
      case TextureViewDimension::texture3D:
        rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE3D;
        rtvDesc.Texture3D.MipSlice = desc.baseMipLevel;
        rtvDesc.Texture3D.FirstWSlice = desc.baseLayer;
        rtvDesc.Texture3D.WSize = desc.layerCount;
        break;
    }

    m_d3d11Device->CreateRenderTargetView(
        tex->m_d3d11Texture.Get(),
        &rtvDesc,
        view->m_d3dRTV.ReleaseAndGetAddressOf());
  }

  // --- Depth Stencil View ---
  if (fmtInfo.isDepth && fmtInfo.dsv != DXGI_FORMAT_UNKNOWN)
  {
    D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
    dsvDesc.Format = fmtInfo.dsv;
    if (tex->sampleCount() > 1)
    {
      dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
    }
    else if (
        desc.dimension == TextureViewDimension::array2D ||
        (desc.dimension == TextureViewDimension::texture2D &&
         (desc.layerCount > 1 || desc.baseLayer > 0)))
    {
      dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
      dsvDesc.Texture2DArray.MipSlice = desc.baseMipLevel;
      dsvDesc.Texture2DArray.FirstArraySlice = desc.baseLayer;
      dsvDesc.Texture2DArray.ArraySize = desc.layerCount;
    }
    else
    {
      dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
      dsvDesc.Texture2D.MipSlice = desc.baseMipLevel;
    }

    m_d3d11Device->CreateDepthStencilView(
        tex->m_d3d11Texture.Get(),
        &dsvDesc,
        view->m_d3dDSV.ReleaseAndGetAddressOf());
  }

  return view;
}

// ============================================================================
// d3d11MakeSampler
// ============================================================================

rcp<Sampler> ContextD3D11::d3d11MakeSampler(const SamplerDesc& desc)
{
  D3D11_SAMPLER_DESC sd{};
  sd.Filter = oreFilterToD3D(
      desc.minFilter,
      desc.magFilter,
      desc.mipmapFilter,
      desc.compare,
      desc.maxAnisotropy);
  sd.AddressU = oreWrapToD3D(desc.wrapU);
  sd.AddressV = oreWrapToD3D(desc.wrapV);
  sd.AddressW = oreWrapToD3D(desc.wrapW);
  sd.MipLODBias = 0.0f;
  sd.MaxAnisotropy = desc.maxAnisotropy;
  sd.ComparisonFunc = (desc.compare != CompareFunction::none)
                          ? oreCompareFunctionToD3D(desc.compare)
                          : D3D11_COMPARISON_NEVER;
  sd.MinLOD = desc.minLod;
  sd.MaxLOD = desc.maxLod;

  auto sampler = rcp<SamplerD3D11>(new SamplerD3D11());
  HRESULT hr = m_d3d11Device->CreateSamplerState(
      &sd,
      sampler->m_d3dSampler.ReleaseAndGetAddressOf());
  if (FAILED(hr))
    return nullptr;
  return sampler;
}

// ============================================================================
// d3d11MakeShaderModule
// ============================================================================

rcp<ShaderModule> ContextD3D11::d3d11MakeShaderModule(
    const ShaderModuleDesc& desc)
{
  auto module = rcp<ShaderModuleD3D11>(new ShaderModuleD3D11());
  module->m_stage = desc.stage;

  // HLSL source compiled at first pipeline use via ensureD3DShaders.
  // Bytecode baked elsewhere is never ingested.
  assert(
      desc.hlslSource && desc.hlslSourceSize > 0 &&
      "ShaderModuleDesc::hlslSource is required for the D3D11 backend");
  module->m_hlslSource = std::string(desc.hlslSource, desc.hlslSourceSize);
  if (oreD3DDeclaresStorage2D(module->m_hlslSource))
  {
    setLastError("GPUShaderModule: this shader was baked before Direct3D "
                 "stored to textures; export it again");
    return nullptr;
  }
  if (desc.hlslEntryPoint)
    module->m_hlslEntryPoint = desc.hlslEntryPoint;

  module->applyBindingMapFromDesc(desc);
  module->m_readsDrawBase = desc.stage == ShaderStage::vertex &&
                            addHlslDrawBase(
                                module->m_hlslSource,
                                module->m_bindingMap);
  return module;
}

// ============================================================================
// d3d11MakePipeline
// ============================================================================

// How many registers of `entry`'s kind a shader file can bind. Our own
// cbuffers take those from kHlslDrawBaseRegister up.
static uint32_t d3d11RegisterLimit(const BindingMap::Entry& entry)
{
  switch (entry.kind)
  {
    case ResourceKind::UniformBuffer:
      return kHlslDrawBaseRegister;
    case ResourceKind::Sampler:
    case ResourceKind::ComparisonSampler:
      return D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;
    case ResourceKind::SampledTexture:
    case ResourceKind::StorageBufferRO:
      return D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
    case ResourceKind::StorageBufferRW:
      return D3D11_1_UAV_SLOT_COUNT;
    case ResourceKind::StorageTexture:
      return storageTextureStores(entry.minBindingSize)
                 ? D3D11_1_UAV_SLOT_COUNT
                 : D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
  }
  RIVE_UNREACHABLE();
}

// Past its kind's count a register binds nothing or collides with our own.
static bool d3d11RegistersFit(const BindingMap& map, std::string* outError)
{
  for (size_t i = 0; i < map.size(); ++i)
  {
    const BindingMap::Entry& entry = map.at(i);
    for (uint16_t slot : entry.backendSlot)
    {
      if (slot != BindingMap::kAbsent && !validateRegisterLimit(
                                             entry.group,
                                             entry.binding,
                                             slot,
                                             d3d11RegisterLimit(entry),
                                             "Direct3D 11",
                                             outError))
      {
        return false;
      }
    }
  }
  return true;
}

rcp<Pipeline> ContextD3D11::d3d11MakePipeline(
    const PipelineDesc& desc,
    std::string* outError)
{
  auto pipeline = rcp<PipelineD3D11>(new PipelineD3D11(desc));

  // --- Validate user-supplied layouts against shader binding map ---
  {
    std::string err;
    if (!validatePipelineDesc(
            desc,
            pipeline->m_bindingMap,
            NativeSlotScope::perStage,
            LayoutSlots::ignored,
            &err) ||
        !d3d11RegistersFit(pipeline->m_bindingMap, &err))
    {
      if (outError)
        *outError = err;
      else
        setLastError("GPUPipeline.new: %s", err.c_str());
      return nullptr;
    }
  }

  // Keep ShaderModules alive for the lifetime of the Pipeline.
  // The Luau GC can destroy the ScriptedShader (which owns the
  // ShaderModule rcp) at any time after script init.
  auto vertexModule = lite_rtti_cast<ShaderModuleD3D11*>(desc.vertexModule);
  auto fragmentModule = lite_rtti_cast<ShaderModuleD3D11*>(desc.fragmentModule);
  pipeline->m_vsModule = ref_rcp(vertexModule);
  pipeline->m_readsDrawBase = vertexModule->m_readsDrawBase;
  if (fragmentModule != nullptr)
    pipeline->m_psModule = ref_rcp(fragmentModule);

  std::string compileErr;
  vertexModule->ensureD3DShaders(
      m_d3d11Device.Get(),
      *m_shaderCache,
      &compileErr);
  if (!compileErr.empty())
  {
    setLastError("Ore D3D11 VS: %s", compileErr.c_str());
    if (outError)
      *outError = m_lastError;
    return nullptr;
  }
  if (fragmentModule != nullptr)
  {
    fragmentModule->ensureD3DShaders(
        m_d3d11Device.Get(),
        *m_shaderCache,
        &compileErr);
    if (!compileErr.empty())
    {
      setLastError("Ore D3D11 PS: %s", compileErr.c_str());
      if (outError)
        *outError = m_lastError;
      return nullptr;
    }
  }

  pipeline->m_d3dVS = vertexModule->m_d3dVertexShader.Get();
  if (desc.fragmentModule != nullptr)
    pipeline->m_d3dPS = fragmentModule->m_d3dPixelShader.Get();

  if (!pipeline->m_d3dVS ||
      (desc.fragmentModule != nullptr && !pipeline->m_d3dPS))
  {
    setLastError(
        "Ore D3D11: %s",
        !pipeline->m_d3dVS
            ? "vertexModule was not created as a vertex shader"
            : "fragmentModule was not created as a pixel shader");
    if (outError)
      *outError = m_lastError;
    return nullptr;
  }

  // --- Input Layout ---
  // Semantic name "TEXCOORD" with SemanticIndex == shaderSlot is the
  // convention used by SPIRV-Cross when targeting HLSL.
  if (desc.vertexBufferCount > 0)
  {
    // Collect elements across all vertex buffers.
    D3D11_INPUT_ELEMENT_DESC elements[32];
    UINT elementCount = 0;

    for (uint32_t bufIdx = 0; bufIdx < desc.vertexBufferCount; ++bufIdx)
    {
      const auto& layout = desc.vertexBuffers[bufIdx];
      for (uint32_t attrIdx = 0; attrIdx < layout.attributeCount; ++attrIdx)
      {
        assert(elementCount < std::size(elements));
        const auto& attr = layout.attributes[attrIdx];
        D3D11_INPUT_ELEMENT_DESC& el = elements[elementCount++];
        el.SemanticName = "TEXCOORD";
        el.SemanticIndex = attr.shaderSlot;
        el.Format = oreVertexFormatToDXGI(attr.format);
        el.InputSlot = bufIdx;
        el.AlignedByteOffset = attr.offset;
        el.InputSlotClass = layout.stepMode == VertexStepMode::instance
                                ? D3D11_INPUT_PER_INSTANCE_DATA
                                : D3D11_INPUT_PER_VERTEX_DATA;
        el.InstanceDataStepRate = layout.stepMode == VertexStepMode::instance
                                      ? 1
                                      : 0;
      }
    }

    const auto& vsBytecode = vertexModule->m_bytecode;
    HRESULT hr = m_d3d11Device->CreateInputLayout(
        elements,
        elementCount,
        vsBytecode.data(),
        vsBytecode.size(),
        pipeline->m_d3dInputLayout.ReleaseAndGetAddressOf());
    if (FAILED(hr))
    {
      if (outError)
        *outError = "CreateInputLayout failed (HRESULT " + std::to_string(hr) +
                    ")";
      return nullptr;
    }
  }

  // --- Rasterizer State ---
  {
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = oreCullModeToD3D(desc.cullMode);
    rd.FrontCounterClockwise = (desc.winding == FaceWinding::counterClockwise)
                                   ? TRUE
                                   : FALSE;
    rd.DepthBias = desc.depthStencil.depthBias;
    rd.DepthBiasClamp = desc.depthStencil.depthBiasClamp;
    rd.SlopeScaledDepthBias = desc.depthStencil.depthBiasSlopeScale;
    rd.DepthClipEnable = !desc.unclippedDepth;
    rd.ScissorEnable = TRUE; // Always enable scissor; set full rect when not
                             // clipping.
    rd.MultisampleEnable = (desc.sampleCount > 1) ? TRUE : FALSE;
    rd.AntialiasedLineEnable = FALSE;

    HRESULT hr = m_d3d11Device->CreateRasterizerState(
        &rd,
        pipeline->m_d3dRasterizer.ReleaseAndGetAddressOf());
    if (FAILED(hr))
    {
      if (outError)
        *outError = "CreateRasterizerState failed (HRESULT " +
                    std::to_string(hr) + ")";
      return nullptr;
    }
  }

  // --- Depth/Stencil State ---
  {
    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = (desc.depthStencil.depthCompare !=
                           CompareFunction::always ||
                       desc.depthStencil.depthWriteEnabled)
                          ? TRUE
                          : FALSE;
    dsd.DepthWriteMask = desc.depthStencil.depthWriteEnabled
                             ? D3D11_DEPTH_WRITE_MASK_ALL
                             : D3D11_DEPTH_WRITE_MASK_ZERO;
    dsd.DepthFunc = oreCompareFunctionToD3D(desc.depthStencil.depthCompare);

    bool hasStencil =
        (desc.stencilFront.compare != CompareFunction::always ||
         desc.stencilFront.failOp != StencilOp::keep ||
         desc.stencilFront.depthFailOp != StencilOp::keep ||
         desc.stencilFront.passOp != StencilOp::keep ||
         desc.stencilBack.compare != CompareFunction::always ||
         desc.stencilBack.failOp != StencilOp::keep ||
         desc.stencilBack.depthFailOp != StencilOp::keep ||
         desc.stencilBack.passOp != StencilOp::keep);

    dsd.StencilEnable = hasStencil ? TRUE : FALSE;
    dsd.StencilReadMask = desc.stencilReadMask;
    dsd.StencilWriteMask = desc.stencilWriteMask;

    auto fillStencilOp = [](D3D11_DEPTH_STENCILOP_DESC& out,
                            const StencilFaceState& s) {
      out.StencilFailOp = oreStencilOpToD3D(s.failOp);
      out.StencilDepthFailOp = oreStencilOpToD3D(s.depthFailOp);
      out.StencilPassOp = oreStencilOpToD3D(s.passOp);
      out.StencilFunc = oreCompareFunctionToD3D(s.compare);
    };
    fillStencilOp(dsd.FrontFace, desc.stencilFront);
    fillStencilOp(dsd.BackFace, desc.stencilBack);

    HRESULT hr = m_d3d11Device->CreateDepthStencilState(
        &dsd,
        pipeline->m_d3dDepthStencil.ReleaseAndGetAddressOf());
    if (FAILED(hr))
    {
      if (outError)
        *outError = "CreateDepthStencilState failed (HRESULT " +
                    std::to_string(hr) + ")";
      return nullptr;
    }
  }

  // --- Blend State ---
  {
    D3D11_BLEND_DESC bd{};
    bd.AlphaToCoverageEnable = FALSE;
    bd.IndependentBlendEnable = (desc.colorCount > 1) ? TRUE : FALSE;

    for (uint32_t i = 0; i < desc.colorCount; ++i)
    {
      const auto& ct = desc.colorTargets[i];
      auto& rt = bd.RenderTarget[i];

      rt.BlendEnable = ct.blendEnabled ? TRUE : FALSE;
      rt.SrcBlend = oreBlendFactorToD3D(ct.blend.srcColor);
      rt.DestBlend = oreBlendFactorToD3D(ct.blend.dstColor);
      rt.BlendOp = oreBlendOpToD3D(ct.blend.colorOp);
      rt.SrcBlendAlpha = oreBlendFactorToD3D(ct.blend.srcAlpha);
      rt.DestBlendAlpha = oreBlendFactorToD3D(ct.blend.dstAlpha);
      rt.BlendOpAlpha = oreBlendOpToD3D(ct.blend.alphaOp);
      rt.RenderTargetWriteMask = oreColorWriteMaskToD3D(ct.writeMask);
    }

    HRESULT hr = m_d3d11Device->CreateBlendState(
        &bd,
        pipeline->m_d3dBlend.ReleaseAndGetAddressOf());
    if (FAILED(hr))
    {
      if (outError)
        *outError = "CreateBlendState failed (HRESULT " + std::to_string(hr) +
                    ")";
      return nullptr;
    }
  }

  return pipeline;
}

// ============================================================================
// d3d11MakeBindGroup
// ============================================================================

rcp<BindGroup> ContextD3D11::d3d11MakeBindGroup(const BindGroupDesc& desc)
{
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

  auto bg = rcp<BindGroupD3D11>(new BindGroupD3D11());
  bg->m_context = this;
  bg->m_layoutRef = ref_rcp(layout);
  bg->recordBindings(desc);

  // UBO bindings.
  bg->m_d3d11UBOs.reserve(desc.uboCount);
  for (uint32_t i = 0; i < desc.uboCount; ++i)
  {
    const auto& entry = desc.ubos[i];
    BindGroupD3D11::D3D11UBOBinding binding{};
    auto buffer = lite_rtti_cast<BufferD3D11*>(entry.buffer);
    assert(buffer);
    binding.buffer = buffer->m_d3d11Buffer.Get();
    binding.binding = entry.slot;
    binding.offset = entry.offset;
    binding.size = (entry.size != 0) ? entry.size
                                     : (entry.buffer->size() - entry.offset);
    binding.hasDynamicOffset = layout->hasDynamicOffset(entry.slot);
    if (binding.hasDynamicOffset)
      bg->m_dynamicOffsetCount++;
    bg->m_d3d11UBOs.push_back(binding);
    bg->m_retainedBuffers.push_back(ref_rcp(entry.buffer));
  }
  // Sort UBOs by WGSL @binding so `dynamicOffsets[]` is consumed in
  // BindGroupLayout-entry order regardless of caller-supplied
  // `desc.ubos[]` ordering (WebGPU contract; matches Dawn).
  std::sort(
      bg->m_d3d11UBOs.begin(),
      bg->m_d3d11UBOs.end(),
      [](const BindGroupD3D11::D3D11UBOBinding& a,
         const BindGroupD3D11::D3D11UBOBinding& b) {
        return a.binding < b.binding;
      });

  // Texture bindings.
  bg->m_d3d11Textures.reserve(desc.textureCount);
  for (uint32_t i = 0; i < desc.textureCount; ++i)
  {
    const auto& entry = desc.textures[i];
    BindGroupD3D11::D3D11TexBinding binding{};
    auto view = lite_rtti_cast<TextureViewD3D11*>(entry.view);
    assert(view);
    const BindGroupLayoutEntry* declared = layout->findEntry(entry.slot);
    if (declared != nullptr && declared->kind == BindingKind::storageTexture)
    {
      // A shader stores through a view of the one mip, not the sampled view.
      auto* stored = static_cast<TextureD3D11*>(view->texture());
      D3D11_UNORDERED_ACCESS_VIEW_DESC viewDesc{};
      viewDesc.Format = oreFormatInfo(stored->format()).srv;
      if (view->dimension() == TextureViewDimension::texture3D)
      {
        viewDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
        viewDesc.Texture3D.MipSlice = view->baseMipLevel();
        viewDesc.Texture3D.WSize = UINT_MAX;
      }
      else
      {
        // Our HLSL declares it an array, the one form that reaches a layer,
        // and a view has to be of the dimension declared.
        viewDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
        viewDesc.Texture2DArray.MipSlice = view->baseMipLevel();
        viewDesc.Texture2DArray.FirstArraySlice = view->baseLayer();
        viewDesc.Texture2DArray.ArraySize = view->layerCount();
      }
      BindGroupD3D11::D3D11StorageBinding storage;
      storage.binding = entry.slot;
      storage.texture = true;
      HRESULT made;
      if (storageTextureStores(declared->minBindingSize))
      {
        made = m_d3d11Device->CreateUnorderedAccessView(
            stored->m_d3d11Texture.Get(),
            &viewDesc,
            storage.uav.GetAddressOf());
      }
      else
      {
        // One only loaded from is a plain texture of the one mip to the shader.
        D3D11_SHADER_RESOURCE_VIEW_DESC read{};
        read.Format = viewDesc.Format;
        if (viewDesc.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE3D)
        {
          read.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
          read.Texture3D.MostDetailedMip = view->baseMipLevel();
          read.Texture3D.MipLevels = 1;
        }
        else
        {
          read.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
          read.Texture2DArray.MostDetailedMip = view->baseMipLevel();
          read.Texture2DArray.MipLevels = 1;
          read.Texture2DArray.FirstArraySlice = view->baseLayer();
          read.Texture2DArray.ArraySize = view->layerCount();
        }
        made = m_d3d11Device->CreateShaderResourceView(
            stored->m_d3d11Texture.Get(),
            &read,
            storage.srv.GetAddressOf());
      }
      if (FAILED(made))
      {
        setLastError("GPUBindGroup.new: the device could not make a storage "
                     "texture's view");
        return nullptr;
      }
      bg->m_d3d11Storage.push_back(std::move(storage));
      bg->m_retainedViews.push_back(ref_rcp(entry.view));
      continue;
    }
    binding.srv = view->m_d3dSRV.Get();
    binding.binding = entry.slot;
    bg->m_d3d11Textures.push_back(binding);
    bg->m_retainedViews.push_back(ref_rcp(entry.view));
  }

  // Sampler bindings.
  bg->m_d3d11Samplers.reserve(desc.samplerCount);
  for (uint32_t i = 0; i < desc.samplerCount; ++i)
  {
    const auto& entry = desc.samplers[i];
    BindGroupD3D11::D3D11SamplerBinding binding{};
    auto sampler = lite_rtti_cast<SamplerD3D11*>(entry.sampler);
    assert(sampler);
    binding.sampler = sampler->m_d3dSampler.Get();
    binding.binding = entry.slot;
    bg->m_d3d11Samplers.push_back(binding);
    bg->m_retainedSamplers.push_back(ref_rcp(entry.sampler));
  }

  // Storage entries, which validateBindGroupDesc matched to the layout. The
  // shaders read them as ByteAddressBuffers, so the views are raw words.
  for (uint32_t i = 0; i < desc.storageBufferCount; ++i)
  {
    const auto& entry = desc.storageBuffers[i];
    auto buffer = lite_rtti_cast<BufferD3D11*>(entry.buffer);
    assert(buffer);
    const BindGroupLayoutEntry* layoutEntry = layout->findEntry(entry.slot);
    const uint32_t size = entry.size != 0 ? entry.size
                                          : buffer->size() - entry.offset;
    BindGroupD3D11::D3D11StorageBinding binding;
    binding.binding = entry.slot;
    HRESULT hr;
    if (layoutEntry->kind == BindingKind::storageBufferRW)
    {
      D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
      view.Format = DXGI_FORMAT_R32_TYPELESS;
      view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
      view.Buffer.FirstElement = entry.offset / 4;
      view.Buffer.NumElements = size / 4;
      view.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
      hr = m_d3d11Device->CreateUnorderedAccessView(
          buffer->m_d3d11Buffer.Get(),
          &view,
          binding.uav.GetAddressOf());
    }
    else
    {
      D3D11_SHADER_RESOURCE_VIEW_DESC view{};
      view.Format = DXGI_FORMAT_R32_TYPELESS;
      view.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
      view.BufferEx.FirstElement = entry.offset / 4;
      view.BufferEx.NumElements = size / 4;
      view.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
      hr = m_d3d11Device->CreateShaderResourceView(
          buffer->m_d3d11Buffer.Get(),
          &view,
          binding.srv.GetAddressOf());
    }
    if (FAILED(hr))
    {
      setLastError(
          "GPUBindGroup.new: a view of the storage buffer at @binding(%u) "
          "failed (hr=0x%08x)",
          entry.slot,
          static_cast<unsigned>(hr));
      return nullptr;
    }
    bg->m_d3d11Storage.push_back(std::move(binding));
    bg->m_retainedBuffers.push_back(ref_rcp(entry.buffer));
  }

  return bg;
}

// ============================================================================
// Compute
// ============================================================================

rcp<ComputePipeline> ContextD3D11::makeComputePipelineImpl(
    const ComputePipelineDesc& desc,
    std::string* outError)
{
  auto pipeline = rcp<ComputePipelineD3D11>(new ComputePipelineD3D11(desc));
  auto module = lite_rtti_cast<ShaderModuleD3D11*>(desc.module);
  assert(module != nullptr);
  if (std::string err; !d3d11RegistersFit(pipeline->m_bindingMap, &err))
  {
    refuse("GPUComputePipeline.new", err.c_str(), outError);
    return nullptr;
  }
  std::string compileError;
  module->ensureD3DShaders(m_d3d11Device.Get(), *m_shaderCache, &compileError);
  if (module->m_d3dComputeShader == nullptr)
  {
    refuse(
        "GPUComputePipeline.new",
        compileError.empty() ? "the compute shader did not compile"
                             : compileError.c_str(),
        outError);
    return nullptr;
  }
  pipeline->m_d3dCS = module->m_d3dComputeShader.Get();
  pipeline->m_module = ref_rcp(module);
  return pipeline;
}

std::unique_ptr<ComputePass> ContextD3D11::beginComputePass(
    const ComputePassDesc& desc,
    std::string* outError)
{
  if (!m_features.computeShaders)
    return Context::beginComputePass(desc, outError);
  if (refusesPass(
          "beginComputePass",
          m_d3d11FrameOpen,
          m_d3d11PassOpen,
          outError))
  {
    return nullptr;
  }
  m_d3d11PassOpen = true;
  m_d3d11ComputeOpen = true;
  d3d11BeginProfilePass(gpuPassLabel(desc));
  zeroNewTextures();
  // A texture still bound for output, as a target or as the writable view
  // our renderer draws through, would reach a compute shader as null.
  m_d3d11Context->OMSetRenderTargetsAndUnorderedAccessViews(
      0,
      nullptr,
      nullptr,
      0,
      D3D11_1_UAV_SLOT_COUNT,
      kD3D11NoUAVs,
      nullptr);
  return std::make_unique<ComputePassD3D11>(this);
}

void ContextD3D11::d3d11WriteStorageBuffer(
    ID3D11Buffer* buffer,
    const void* data,
    uint32_t size,
    uint32_t offset)
{
  // As on the other backends, where a copy cannot sit beside an open pass,
  // and one here would run ahead of a pass still recording.
  if (m_d3d11PassOpen || hasOpenPasses())
  {
    setLastError("GPUBuffer.update: a storage buffer cannot be updated while a "
                 "pass is open");
    return;
  }
  const D3D11_BOX box = {offset, 0, 0, offset + size, 1, 1};
  m_d3d11Context->UpdateSubresource(buffer, 0, &box, data, 0, 0);
}

bool ContextD3D11::copyTextureImpl(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size,
    std::string* outError)
{
  auto* from = static_cast<TextureD3D11*>(source.texture);
  auto* to = static_cast<TextureD3D11*>(destination.texture);
  if (from->m_d3d11IsExternal || to->m_d3d11IsExternal ||
      from->m_d3d11OreContext != this || to->m_d3d11OreContext != this)
  {
    *outError = "GPUTexture.copyTo: only a texture made here can be copied";
    return false;
  }
  if (m_d3d11PassOpen)
  {
    *outError = "GPUTexture.copyTo: a texture cannot be copied while a pass "
                "is open";
    return false;
  }
  const bool fromVolume = from->type() == TextureType::texture3D;
  const bool toVolume = to->type() == TextureType::texture3D;
  // A copy across kinds can fail, leaving what it was to fill unwritten.
  if (fromVolume != toVolume)
    to->zeroUnfilled();
  zeroForCopy(source, &destination, size);
  // Direct3D 11 documents a copy only between resources of one type.
  if (fromVolume != toVolume)
    return d3d11CopyAcrossKinds(source, destination, size, outError);
  // Direct3D takes a depth or multisampled subresource only whole.
  const bool whole = from->sampleCount() > 1 ||
                     oreFormatInfo(from->format()).isDepth;
  // One at a time: z is a slice on one side and may be a layer on the other.
  for (uint32_t i = 0; i < size.depthOrArrayLayers; ++i)
  {
    const UINT front = fromVolume ? source.z + i : 0;
    const D3D11_BOX box = {
        source.x,
        source.y,
        front,
        source.x + size.width,
        source.y + size.height,
        front + 1};
    m_d3d11Context->CopySubresourceRegion(
        to->m_d3d11Texture.Get(),
        D3D11CalcSubresource(
            destination.mipLevel,
            toVolume ? 0 : destination.z + i,
            to->numMipmaps()),
        destination.x,
        destination.y,
        toVolume ? destination.z + i : 0,
        from->m_d3d11Texture.Get(),
        D3D11CalcSubresource(
            source.mipLevel,
            fromVolume ? 0 : source.z + i,
            from->numMipmaps()),
        whole ? nullptr : &box);
  }
  // AMD's driver lets a later copy out of this one's destination read what
  // was there before, unless a copy within one texture is flushed.
  if (from == to)
    m_d3d11Context->Flush();
  return true;
}

ComPtr<ID3D11Resource> ContextD3D11::d3d11StageTexels(
    const TextureCopySide& source,
    const TextureCopySize& size)
{
  auto* from = static_cast<TextureD3D11*>(source.texture);
  const bool fromVolume = from->type() == TextureType::texture3D;
  const UINT count = size.depthOrArrayLayers;
  ComPtr<ID3D11Resource> staging;
  HRESULT hr;
  if (fromVolume)
  {
    D3D11_TEXTURE3D_DESC desc{};
    desc.Width = size.width;
    desc.Height = size.height;
    desc.Depth = count;
    desc.MipLevels = 1;
    desc.Format = oreFormatInfo(from->format()).resource;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture3D> texture;
    hr = m_d3d11Device->CreateTexture3D(&desc, nullptr, texture.GetAddressOf());
    staging = texture;
  }
  else
  {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = size.width;
    desc.Height = size.height;
    desc.MipLevels = 1;
    desc.ArraySize = count;
    desc.Format = oreFormatInfo(from->format()).resource;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> texture;
    hr = m_d3d11Device->CreateTexture2D(&desc, nullptr, texture.GetAddressOf());
    staging = texture;
  }
  if (FAILED(hr))
    return nullptr;
  // A volume's slices are one subresource, an array's layers one each.
  const UINT held = fromVolume ? 1 : count;
  for (UINT i = 0; i < held; ++i)
  {
    const D3D11_BOX box = {
        source.x,
        source.y,
        fromVolume ? source.z : 0,
        source.x + size.width,
        source.y + size.height,
        fromVolume ? source.z + count : 1};
    m_d3d11Context->CopySubresourceRegion(
        staging.Get(),
        i,
        0,
        0,
        0,
        from->m_d3d11Texture.Get(),
        D3D11CalcSubresource(
            source.mipLevel,
            fromVolume ? 0 : source.z + i,
            from->numMipmaps()),
        &box);
  }
  return staging;
}

bool ContextD3D11::d3d11CopyAcrossKinds(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size,
    std::string* outError)
{
  auto* to = static_cast<TextureD3D11*>(destination.texture);
  const bool fromVolume = source.texture->type() == TextureType::texture3D;
  const UINT count = size.depthOrArrayLayers;
  // Reading the staging texture waits for the GPU.
  ComPtr<ID3D11Resource> staging = d3d11StageTexels(source, size);
  if (staging == nullptr)
  {
    *outError = "GPUTexture.copyTo: Direct3D made no texture to copy through";
    return false;
  }
  const UINT held = fromVolume ? 1 : count;
  for (UINT i = 0; i < held; ++i)
  {
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (FAILED(
            m_d3d11Context->Map(staging.Get(), i, D3D11_MAP_READ, 0, &mapped)))
    {
      *outError = "GPUTexture.copyTo: Direct3D could not read the texels to "
                  "copy";
      return false;
    }
    for (UINT slice = 0; slice < (fromVolume ? count : 1); ++slice)
    {
      const UINT z = i + slice;
      const D3D11_BOX box = {
          destination.x,
          destination.y,
          fromVolume ? 0 : destination.z + z,
          destination.x + size.width,
          destination.y + size.height,
          fromVolume ? 1 : destination.z + z + 1};
      m_d3d11Context->UpdateSubresource(
          to->m_d3d11Texture.Get(),
          D3D11CalcSubresource(
              destination.mipLevel,
              fromVolume ? destination.z + z : 0,
              to->numMipmaps()),
          &box,
          static_cast<const uint8_t*>(mapped.pData) +
              size_t(slice) * mapped.DepthPitch,
          mapped.RowPitch,
          mapped.DepthPitch);
    }
    m_d3d11Context->Unmap(staging.Get(), i);
  }
  return true;
}

bool ContextD3D11::copyTextureToBufferImpl(
    const TextureCopySide& source,
    const TextureCopySize& size,
    Buffer* destination,
    const TextureBufferLayout& layout,
    std::string* outError)
{
  auto* from = static_cast<TextureD3D11*>(source.texture);
  auto* to = static_cast<BufferD3D11*>(destination);
  if (from->m_d3d11IsExternal || from->m_d3d11OreContext != this ||
      to->m_ctx != this)
  {
    *outError = "GPUTexture.copyToBuffer: only a texture and a buffer made "
                "here can be copied";
    return false;
  }
  if (m_d3d11PassOpen)
  {
    *outError = "GPUTexture.copyToBuffer: a texture cannot be copied while a "
                "pass is open";
    return false;
  }
  zeroForCopy(source, nullptr, size);
  ComPtr<ID3D11Resource> staging = d3d11StageTexels(source, size);
  if (staging == nullptr)
  {
    *outError = "GPUTexture.copyToBuffer: Direct3D made no texture to copy "
                "through";
    return false;
  }
  const bool volume = from->type() == TextureType::texture3D;
  const uint32_t count = size.depthOrArrayLayers;
  const uint32_t rowBytes = size.width *
                            textureFormatBytesPerTexel(from->format());
  // Zeros are tight, as in WebGPU.
  const uint32_t stride = layout.bytesPerRow != 0 ? layout.bytesPerRow
                                                  : rowBytes;
  const uint32_t rows = layout.rowsPerImage != 0 ? layout.rowsPerImage
                                                 : size.height;
  d3d11Arrives(
      to,
      {std::move(staging),
       volume ? 1 : count,
       volume ? count : 1,
       layout.offset,
       rowBytes,
       size.height,
       stride,
       uint64_t(stride) * rows});
  return true;
}

bool ContextD3D11::copyBufferImpl(
    Buffer* source,
    uint32_t sourceOffset,
    Buffer* destination,
    uint32_t destinationOffset,
    uint32_t size,
    std::string* outError)
{
  auto* from = static_cast<BufferD3D11*>(source);
  auto* to = static_cast<BufferD3D11*>(destination);
  if (from->m_ctx != this || to->m_ctx != this)
  {
    *outError = "GPUBuffer.copyTo: only a buffer made here can be copied";
    return false;
  }
  // A copy here would land inside the open pass, or ahead of one still
  // recording.
  if (m_d3d11PassOpen || hasOpenPasses())
  {
    *outError = "GPUBuffer.copyTo: a buffer cannot be copied while a pass is "
                "open";
    return false;
  }
  const D3D11_BOX box = {sourceOffset, 0, 0, sourceOffset + size, 1, 1};
  if (!to->hasUsage(BufferUsage::readback))
  {
    m_d3d11Context->CopySubresourceRegion(
        to->m_d3d11Buffer.Get(),
        0,
        destinationOffset,
        0,
        0,
        from->m_d3d11Buffer.Get(),
        0,
        &box);
    return true;
  }
  D3D11_BUFFER_DESC desc{};
  desc.ByteWidth = size;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Buffer> staging;
  if (FAILED(
          m_d3d11Device->CreateBuffer(&desc, nullptr, staging.GetAddressOf())))
  {
    *outError = "GPUBuffer.copyTo: Direct3D made no buffer to copy through";
    return false;
  }
  m_d3d11Context->CopySubresourceRegion(
      staging.Get(),
      0,
      0,
      0,
      0,
      from->m_d3d11Buffer.Get(),
      0,
      &box);
  d3d11Arrives(
      to,
      {std::move(staging), 1, 1, destinationOffset, size, 1, 0, 0});
  return true;
}

void ContextD3D11::d3d11Arrives(BufferD3D11* buffer, D3D11Arriving&& copy)
{
  if (buffer->m_d3d11Arriving.empty())
    m_d3d11Landing.push_back(ref_rcp<Buffer>(buffer));
  buffer->m_d3d11Arriving.push_back(std::move(copy));
}

bool ContextD3D11::d3d11Land(BufferD3D11* buffer)
{
  auto& arriving = buffer->m_d3d11Arriving;
  while (!arriving.empty())
  {
    D3D11Arriving& copy = arriving.front();
    for (; copy.landed < copy.held; ++copy.landed)
    {
      D3D11_MAPPED_SUBRESOURCE mapped;
      const HRESULT hr = m_d3d11Context->Map(
          copy.staging.Get(),
          copy.landed,
          D3D11_MAP_READ,
          D3D11_MAP_FLAG_DO_NOT_WAIT,
          &mapped);
      if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
        return false;
      if (FAILED(hr))
      {
        buffer->m_d3d11Lost = true;
        continue;
      }
      for (uint32_t slice = 0; slice < copy.slices; ++slice)
      {
        const uint8_t* from = static_cast<const uint8_t*>(mapped.pData) +
                              size_t(slice) * mapped.DepthPitch;
        uint8_t* to = buffer->m_shadow.data() + copy.offset +
                      (copy.landed + slice) * copy.imageBytes;
        for (uint32_t row = 0; row < copy.rows; ++row)
        {
          memcpy(
              to + size_t(row) * copy.stride,
              from + size_t(row) * mapped.RowPitch,
              copy.rowBytes);
        }
      }
      m_d3d11Context->Unmap(copy.staging.Get(), copy.landed);
    }
    arriving.erase(arriving.begin());
  }
  return true;
}

bool ContextD3D11::readBufferImpl(
    Buffer* buffer,
    uint32_t offset,
    uint32_t size,
    const rcp<BufferRead>& read,
    std::string* outError)
{
  if (static_cast<BufferD3D11*>(buffer)->m_ctx != this)
  {
    *outError = "GPUBuffer.read: only a buffer made here can be read";
    return false;
  }
  m_d3d11WaitingReads.push_back({ref_rcp(buffer), offset, size, read});
  // A host that presents nothing would leave the copies unsent.
  m_d3d11Context->Flush();
  return true;
}

bool ContextD3D11::d3d11Waits(const rcp<Buffer>& buffer)
{
  return !static_cast<BufferD3D11*>(buffer.get())->m_d3d11Arriving.empty();
}

void ContextD3D11::d3d11SettleReads()
{
  for (const rcp<Buffer>& buffer : m_d3d11Landing)
    d3d11Land(static_cast<BufferD3D11*>(buffer.get()));
  m_d3d11Landing.erase(
      std::partition(m_d3d11Landing.begin(), m_d3d11Landing.end(), d3d11Waits),
      m_d3d11Landing.end());
  size_t kept = 0;
  for (D3D11WaitingRead& waiting : m_d3d11WaitingReads)
  {
    auto* from = static_cast<BufferD3D11*>(waiting.buffer.get());
    if (!from->m_d3d11Arriving.empty())
    {
      // Moved onto itself when nothing ahead of it has settled.
      if (&m_d3d11WaitingReads[kept] != &waiting)
        m_d3d11WaitingReads[kept] = std::move(waiting);
      ++kept;
      continue;
    }
    if (std::exchange(from->m_d3d11Lost, false))
      waiting.read->failOnDevice();
    else
      waiting.read->finish(
          from->m_shadow.data() + waiting.offset,
          waiting.size);
  }
  m_d3d11WaitingReads.resize(kept);
}

void ContextD3D11::earlierFramesSubmitted() { d3d11SettleReads(); }

ID3D11Buffer* ContextD3D11::d3d11DrawBaseBuffer()
{
  if (m_d3d11DrawBase == nullptr)
  {
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = kHlslDrawBaseWords * sizeof(int32_t);
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(m_d3d11Device->CreateBuffer(
            &desc,
            nullptr,
            m_d3d11DrawBase.GetAddressOf())))
    {
      setLastError("draw: Direct3D 11 made no buffer for the draw's first "
                   "vertex and instance");
      return nullptr;
    }
  }
  ID3D11Buffer* buffer = m_d3d11DrawBase.Get();
  m_d3d11Context->VSSetConstantBuffers(kHlslDrawBaseRegister, 1, &buffer);
  return buffer;
}

void ContextD3D11::d3d11SetDrawBase(int32_t firstVertex, uint32_t firstInstance)
{
  ID3D11Buffer* buffer = d3d11DrawBaseBuffer();
  if (buffer == nullptr)
    return;
  const int32_t base[2] = {firstVertex, static_cast<int32_t>(firstInstance)};
  if (m_d3d11DrawBaseKnown &&
      memcmp(base, m_d3d11DrawBaseHeld, sizeof(base)) == 0)
  {
    return;
  }
  int32_t words[kHlslDrawBaseWords] = {};
  memcpy(words + kHlslDrawBaseFirstWord, base, sizeof(base));
  m_d3d11Context->UpdateSubresource(buffer, 0, nullptr, words, 0, 0);
  memcpy(m_d3d11DrawBaseHeld, base, sizeof(base));
  m_d3d11DrawBaseKnown = true;
}

void ContextD3D11::d3d11CopyDrawBase(ID3D11Buffer* args, uint32_t offset)
{
  ID3D11Buffer* buffer = d3d11DrawBaseBuffer();
  if (buffer == nullptr)
    return;
  const D3D11_BOX words = {
      offset,
      0,
      0,
      offset + kHlslDrawBaseWords * static_cast<UINT>(sizeof(uint32_t)),
      1,
      1};
  m_d3d11Context->CopySubresourceRegion(buffer, 0, 0, 0, 0, args, 0, &words);
  m_d3d11DrawBaseKnown = false;
}

ID3D11Buffer* ContextD3D11::d3d11WorkgroupCountsBuffer()
{
  if (m_d3d11WorkgroupCounts == nullptr)
  {
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = 4 * sizeof(uint32_t);
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(m_d3d11Device->CreateBuffer(
            &desc,
            nullptr,
            m_d3d11WorkgroupCounts.GetAddressOf())))
    {
      return nullptr;
    }
  }
  ID3D11Buffer* buffer = m_d3d11WorkgroupCounts.Get();
  m_d3d11Context->CSSetConstantBuffers(kHlslWorkgroupCountRegister, 1, &buffer);
  return buffer;
}

void ContextD3D11::d3d11BindWorkgroupCounts(uint32_t x, uint32_t y, uint32_t z)
{
  const uint32_t counts[4] = {x, y, z, 0};
  if (ID3D11Buffer* buffer = d3d11WorkgroupCountsBuffer())
    m_d3d11Context->UpdateSubresource(buffer, 0, nullptr, counts, 0, 0);
}

// ============================================================================
// d3d11MakeBindGroupLayout
// ============================================================================

rcp<BindGroupLayout> ContextD3D11::d3d11MakeBindGroupLayout(
    const BindGroupLayoutDesc& desc)
{
  if (desc.groupIndex >= kMaxBindGroups)
  {
    setLastError(
        "GPUBindGroupLayout: groupIndex %u out of range [0, %u)",
        desc.groupIndex,
        kMaxBindGroups);
    return nullptr;
  }
  auto layout = rcp<BindGroupLayout>(new BindGroupLayout(nullptr));
  // D3D11 layouts use immediate-delete (no deferred destroy needed —
  // no GPU handle to outlive a command list). Leave m_context = nullptr.
  layout->m_groupIndex = desc.groupIndex;
  layout->m_entries.reserve(desc.entryCount);
  for (uint32_t i = 0; i < desc.entryCount; ++i)
    layout->m_entries.push_back(desc.entries[i]);
  return layout;
}

// ============================================================================
// Slices of a 3D texture as render targets
// ============================================================================

ID3D11RenderTargetView* ContextD3D11::d3d11SliceRTV(
    TextureViewD3D11* view,
    uint32_t slice)
{
  auto& sliceRTVs = view->m_d3dSliceRTVs;
  if (sliceRTVs.size() <= slice)
    sliceRTVs.resize(slice + 1);
  if (sliceRTVs[slice] == nullptr)
  {
    D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
    view->m_d3dRTV->GetDesc(&rtvDesc);
    rtvDesc.Texture3D.FirstWSlice = slice;
    rtvDesc.Texture3D.WSize = 1;
    m_d3d11Device->CreateRenderTargetView(
        static_cast<TextureD3D11*>(view->texture())->m_d3d11Texture.Get(),
        &rtvDesc,
        sliceRTVs[slice].ReleaseAndGetAddressOf());
  }
  return sliceRTVs[slice].Get();
}

static const char kSliceMoveVS[] =
    "float4 main(uint id : SV_VertexID) : SV_Position\n"
    "{\n"
    "  return float4(float(id >> 1) * 4.0 - 1.0, float(id & 1) * 4.0 - 1.0,\n"
    "                0.0, 1.0);\n"
    "}\n";

static std::string sliceMovePS(bool fromVolume, bool isUint)
{
  const std::string texel = isUint ? "uint4" : "float4";
  return (fromVolume ? "Texture3D<" : "Texture2D<") + texel +
         "> source : register(t0);\n"
         "cbuffer Moved : register(b0) { int slice; };\n" +
         texel +
         " main(float4 at : SV_Position) : SV_Target\n"
         "{\n"
         "  return source.Load(" +
         (fromVolume ? "int4(int2(at.xy), slice, 0)" : "int3(int2(at.xy), 0)") +
         ");\n"
         "}\n";
}

static bool compileSliceMove(
    const std::string& source,
    const char* target,
    std::vector<uint8_t>* bytecode,
    std::string* why)
{
  return oreD3DCompile(
      oreD3DShaderCacheKey(target, "main", source),
      source,
      "main",
      target,
      bytecode,
      why);
}

ContextD3D11::D3D11SliceStandIn* ContextD3D11::d3d11SliceStandIn(
    uint32_t slot,
    const TextureView* slices,
    std::string* why)
{
  const TextureFormat format = slices->texture()->format();
  const bool isUint = textureFormatIsUint(format);
  std::vector<uint8_t> bytecode;
  bool made = m_d3d11SliceMoveVS != nullptr ||
              (compileSliceMove(kSliceMoveVS, "vs_5_0", &bytecode, why) &&
               SUCCEEDED(m_d3d11Device->CreateVertexShader(
                   bytecode.data(),
                   bytecode.size(),
                   nullptr,
                   m_d3d11SliceMoveVS.GetAddressOf())));
  for (bool fromVolume : {false, true})
  {
    auto& pixelShader = m_d3d11SliceMovePS[fromVolume][isUint];
    made = made && (pixelShader != nullptr ||
                    (compileSliceMove(
                         sliceMovePS(fromVolume, isUint),
                         "ps_5_0",
                         &bytecode,
                         why) &&
                     SUCCEEDED(m_d3d11Device->CreatePixelShader(
                         bytecode.data(),
                         bytecode.size(),
                         nullptr,
                         pixelShader.GetAddressOf()))));
  }
  if (!made)
  {
    if (why->empty())
      *why = "Direct3D made no shader to move a slice with";
    return nullptr;
  }
  if (m_d3d11SliceMoveConstants == nullptr)
  {
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = 16;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(m_d3d11Device->CreateBuffer(
            &desc,
            nullptr,
            m_d3d11SliceMoveConstants.GetAddressOf())))
    {
      *why = "Direct3D made no buffer to move a slice with";
      return nullptr;
    }
  }

  D3D11SliceStandIn& standIn = m_d3d11SliceStandIns[slot];
  if (standIn.rtv != nullptr && standIn.format == format &&
      standIn.width == slices->width() && standIn.height == slices->height())
  {
    return &standIn;
  }
  standIn = {};
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = slices->width();
  desc.Height = slices->height();
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = oreFormatInfo(format).resource;
  desc.SampleDesc.Count = 1;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> texture;
  if (FAILED(m_d3d11Device
                 ->CreateTexture2D(&desc, nullptr, texture.GetAddressOf())) ||
      FAILED(m_d3d11Device->CreateRenderTargetView(
          texture.Get(),
          nullptr,
          standIn.rtv.GetAddressOf())) ||
      FAILED(m_d3d11Device->CreateShaderResourceView(
          texture.Get(),
          nullptr,
          standIn.srv.GetAddressOf())))
  {
    standIn = {};
    *why = "Direct3D made no texture to stand in for a slice";
    return nullptr;
  }
  standIn.format = format;
  standIn.width = desc.Width;
  standIn.height = desc.Height;
  return &standIn;
}

void ContextD3D11::d3d11MoveSlice(
    ID3D11ShaderResourceView* from,
    bool fromVolume,
    uint32_t slice,
    ID3D11RenderTargetView* to,
    const D3D11SliceStandIn& sized)
{
  ID3D11DeviceContext* context = m_d3d11Context.Get();
  const int32_t constants[4] = {static_cast<int32_t>(slice)};
  ID3D11Buffer* constantBuffer = m_d3d11SliceMoveConstants.Get();
  context->UpdateSubresource(constantBuffer, 0, nullptr, constants, 0, 0);
  context->OMSetRenderTargets(1, &to, nullptr);
  D3D11_VIEWPORT viewport{};
  viewport.Width = static_cast<float>(sized.width);
  viewport.Height = static_cast<float>(sized.height);
  viewport.MaxDepth = 1.0f;
  context->RSSetViewports(1, &viewport);
  // The states Direct3D starts with: no blend, no scissor, and the triangle
  // faces forward.
  context->RSSetState(nullptr);
  context->OMSetDepthStencilState(nullptr, 0);
  context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
  context->IASetInputLayout(nullptr);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->VSSetShader(m_d3d11SliceMoveVS.Get(), nullptr, 0);
  context->PSSetShader(
      m_d3d11SliceMovePS[fromVolume][textureFormatIsUint(sized.format)].Get(),
      nullptr,
      0);
  context->PSSetConstantBuffers(0, 1, &constantBuffer);
  context->PSSetShaderResources(0, 1, &from);
  context->Draw(3, 0);
  // Left bound, either end could not be attached by the pass.
  ID3D11ShaderResourceView* none = nullptr;
  context->PSSetShaderResources(0, 1, &none);
  context->OMSetRenderTargets(0, nullptr, nullptr);
}

// ============================================================================
// d3d11BeginRenderPass
// ============================================================================

std::unique_ptr<RenderPass> ContextD3D11::d3d11BeginRenderPass(
    const RenderPassDesc& desc,
    std::string* outError)
{
  if (m_d3d11ComputeOpen)
  {
    refuse("beginRenderPass", "another pass is still open", outError);
    return nullptr;
  }
  // A target that is no slice, which a slice cannot be bound beside.
  bool flat = desc.depthStencil.view != nullptr;
  for (uint32_t i = 0; i < desc.colorCount; ++i)
    flat = flat || desc.colorAttachments[i].depthSlice == kDepthSliceUndefined;
  std::unique_ptr<RenderPassD3D11> pass = std::make_unique<RenderPassD3D11>();

  // Collect RTVs and DSV.
  ID3D11RenderTargetView* rtvs[4] = {};
  const D3D11SliceStandIn* standIns[4] = {};
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const ColorAttachment& ca = desc.colorAttachments[i];
    auto view = lite_rtti_cast<TextureViewD3D11*>(ca.view);
    assert(view);
    if (ca.depthSlice == kDepthSliceUndefined)
    {
      rtvs[i] = view->m_d3dRTV.Get();
      continue;
    }
    rtvs[i] = d3d11SliceRTV(view, ca.depthSlice);
    if (!flat)
      continue;
    std::string why;
    standIns[i] = d3d11SliceStandIn(i, view, &why);
    if (standIns[i] == nullptr)
    {
      refuse("beginRenderPass", why.c_str(), outError);
      return nullptr;
    }
    if (ca.storeOp == StoreOp::store)
      pass->m_d3d11SliceStores[pass->m_d3d11SliceStoreCount++] = {i, rtvs[i]};
    rtvs[i] = standIns[i]->rtv.Get();
  }

  ID3D11DepthStencilView* dsv = nullptr;
  if (auto view = lite_rtti_cast<TextureViewD3D11*>(desc.depthStencil.view))
  {
    dsv = view->m_d3dDSV.Get();
  }

  // A clear reaches only an attachment with the view for one, and a stand in
  // takes its slice's.
  bool clears = desc.depthStencil.view == nullptr || dsv != nullptr;
  for (uint32_t i = 0; i < desc.colorCount; ++i)
    clears = clears && rtvs[i] != nullptr && standIns[i] == nullptr;
  // Past the last refusal, and ahead of the clears the pass is timed with.
  d3d11BeginProfilePass(gpuPassLabel(desc));
  zeroNewTextures(desc, clears);

  // After the zeros, which the load of a new volume's slice reads. A stand in
  // that neither loads nor clears would store what an earlier pass left in it.
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const ColorAttachment& ca = desc.colorAttachments[i];
    if (standIns[i] == nullptr || ca.loadOp == LoadOp::clear)
      continue;
    d3d11MoveSlice(
        lite_rtti_cast<TextureViewD3D11*>(ca.view)->m_d3dSRV.Get(),
        true,
        ca.depthSlice,
        rtvs[i],
        *standIns[i]);
  }

  m_d3d11Context->OMSetRenderTargets(desc.colorCount, rtvs, dsv);

  // Handle clear ops.
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const auto& ca = desc.colorAttachments[i];
    if (ca.loadOp == LoadOp::clear && rtvs[i] != nullptr)
    {
      float clearColor[4] =
          {ca.clearColor.r, ca.clearColor.g, ca.clearColor.b, ca.clearColor.a};
      std::array<uint32_t, 4> whole;
      if (integerClearColor(ca, whole))
      {
        for (size_t channel = 0; channel < whole.size(); ++channel)
          clearColor[channel] = static_cast<float>(whole[channel]);
      }
      m_d3d11Context->ClearRenderTargetView(rtvs[i], clearColor);
    }
  }

  if (dsv && desc.depthStencil.view)
  {
    UINT clearFlags = 0;
    if (desc.depthStencil.depthLoadOp == LoadOp::clear)
      clearFlags |= D3D11_CLEAR_DEPTH;

    TextureFormat depthFmt = desc.depthStencil.view->texture()->format();
    bool hasStencil =
        (depthFmt == TextureFormat::depth24plusStencil8 ||
         depthFmt == TextureFormat::depth32floatStencil8);
    if (hasStencil && desc.depthStencil.stencilLoadOp == LoadOp::clear)
      clearFlags |= D3D11_CLEAR_STENCIL;

    if (clearFlags)
    {
      m_d3d11Context->ClearDepthStencilView(
          dsv,
          clearFlags,
          desc.depthStencil.depthClearValue,
          static_cast<UINT8>(desc.depthStencil.stencilClearValue));
    }
  }

  // Set a default viewport covering the full render target. D3D11
  // initialises the viewport to {0,0,0,0} which clips all geometry.
  // Metal defaults to the full attachment size, so scripts that omit
  // setViewport() work on Metal but would produce empty output on D3D11
  // without this.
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
      D3D11_VIEWPORT vp{};
      vp.Width = static_cast<float>(w);
      vp.Height = static_cast<float>(h);
      vp.MinDepth = 0.0f;
      vp.MaxDepth = 1.0f;
      m_d3d11Context->RSSetViewports(1, &vp);
      D3D11_RECT scissor = {0, 0, (LONG)w, (LONG)h};
      m_d3d11Context->RSSetScissorRects(1, &scissor);
    }
  }

  pass->m_context = this;
  pass->m_d3d11Context = m_d3d11Context.Get();
  pass->m_d3d11FrameSerial = m_d3d11FrameSerial;
  pass->populateAttachmentMetadata(desc);

  // Record MSAA resolve pairs for finish(). Subresource index follows
  // D3D11's formula: mipLevel + (arraySlice * mipCount).
  pass->m_d3d11ResolveCount = 0;
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const auto& ca = desc.colorAttachments[i];
    if (ca.resolveTarget && ca.view)
    {
      auto& entry = pass->m_d3d11Resolves[pass->m_d3d11ResolveCount++];
      auto view = lite_rtti_cast<TextureViewD3D11*>(ca.view);
      assert(view);
      auto texture = lite_rtti_cast<TextureD3D11*>(view->texture());
      assert(texture);
      entry.msaa = texture->m_d3d11Texture.Get();
      auto resolveTexture = lite_rtti_cast<TextureD3D11*>(
          ca.resolveTarget->texture());
      assert(resolveTexture);
      entry.resolve = resolveTexture->m_d3d11Texture.Get();
      entry.format = oreFormatInfo(ca.resolveTarget->texture()->format())
                         .resource;
      const uint32_t msaaMipCount = view->texture()->numMipmaps();
      const uint32_t resolveMipCount = ca.resolveTarget->texture()
                                           ->numMipmaps();
      entry.msaaSubresource = view->baseMipLevel() +
                              view->baseLayer() * msaaMipCount;
      entry.resolveSubresource = ca.resolveTarget->baseMipLevel() +
                                 ca.resolveTarget->baseLayer() *
                                     resolveMipCount;
    }
  }

  m_d3d11PassOpen = true;
  return pass;
}

// ============================================================================
// d3d11WrapTarget
// ============================================================================

rcp<TextureView> ContextD3D11::d3d11WrapTarget(
    gpu::RenderTarget* target,
    bool canvas)
{
  assert(target != nullptr);

  auto* d3dTarget = static_cast<gpu::RenderTargetD3D*>(target);
  ID3D11Texture2D* d3dTex = d3dTarget->targetTexture();
  if (d3dTex == nullptr)
  {
    return nullptr;
  }

  D3D11_TEXTURE2D_DESC d3dDesc{};
  d3dTex->GetDesc(&d3dDesc);
  TextureFormat oreFormat;
  switch (d3dDesc.Format)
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

  auto texture = rcp<TextureD3D11>(new TextureD3D11(texDesc));
  texture->m_d3d11Texture = d3dTex; // Borrow — RenderCanvas owns it.
  texture->m_d3d11IsExternal = true;
  texture->m_d3d11Context = m_d3d11Context.Get();

  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.baseMipLevel = 0;
  viewDesc.mipCount = 1;
  viewDesc.baseLayer = 0;
  viewDesc.layerCount = 1;

  auto view = rcp<TextureViewD3D11>(
      new TextureViewD3D11(std::move(texture), viewDesc));
  // Borrow the existing RTV from the D3D render target (AddRefs via ComPtr).
  view->m_d3dRTV = d3dTarget->targetRTV();

  if (!canvas)
  {
    return view;
  }

  // SRV so a later pass can sample the canvas after rendering into it;
  // without it a bind group samples an unbound view and reads black.
  D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
  srvDesc.Format = d3dDesc.Format;
  srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  srvDesc.Texture2D.MipLevels = 1;
  srvDesc.Texture2D.MostDetailedMip = 0;
  ComPtr<ID3D11Device> device;
  m_d3d11Context->GetDevice(device.GetAddressOf());
  if (FAILED(device->CreateShaderResourceView(
          d3dTex,
          &srvDesc,
          view->m_d3dSRV.ReleaseAndGetAddressOf())))
    return nullptr;

  return view;
}

// ============================================================================
// d3d11WrapRiveTexture
// ============================================================================

rcp<TextureView> ContextD3D11::d3d11WrapRiveTexture(
    gpu::Texture* gpuTex,
    uint32_t w,
    uint32_t h)
{
  if (!gpuTex)
    return nullptr;

  auto* d3dTex = static_cast<ID3D11Texture2D*>(gpuTex->nativeHandle());
  if (!d3dTex)
    return nullptr;

  // Query the actual format from the D3D texture.
  D3D11_TEXTURE2D_DESC d3dDesc{};
  d3dTex->GetDesc(&d3dDesc);
  TextureFormat oreFormat;
  switch (d3dDesc.Format)
  {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
      oreFormat = TextureFormat::rgba8unorm;
      break;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
      oreFormat = TextureFormat::bgra8unorm;
      break;
    default:
      oreFormat = TextureFormat::rgba8unorm;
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

  auto texture = rcp<TextureD3D11>(new TextureD3D11(texDesc));
  texture->m_d3d11Texture = d3dTex; // Borrow — caller owns via RenderImage.
  texture->m_d3d11IsExternal = true;
  texture->m_d3d11Context = m_d3d11Context.Get();

  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.baseMipLevel = 0;
  viewDesc.mipCount = 1;
  viewDesc.baseLayer = 0;
  viewDesc.layerCount = 1;

  auto view = rcp<TextureViewD3D11>(
      new TextureViewD3D11(std::move(texture), viewDesc));
  // Create an SRV for sampling. The canvas path borrows an existing RTV,
  // but for image sampling we need a ShaderResourceView.
  D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
  srvDesc.Format = d3dDesc.Format;
  srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  srvDesc.Texture2D.MipLevels = 1;
  srvDesc.Texture2D.MostDetailedMip = 0;
  ComPtr<ID3D11Device> device;
  m_d3d11Context->GetDevice(device.GetAddressOf());
  HRESULT hr = device->CreateShaderResourceView(
      d3dTex,
      &srvDesc,
      view->m_d3dSRV.ReleaseAndGetAddressOf());
  if (FAILED(hr))
    return nullptr;
  return view;
}

// ============================================================================
// Public method definitions (D3D11-only builds)
// ============================================================================

ContextD3D11::~ContextD3D11()
{
  for (const D3D11WaitingRead& waiting : m_d3d11WaitingReads)
    waiting.read->failOnDevice();
  m_dispatchBounds = {};
  m_d3d11Context.Reset();
  m_d3d11Device.Reset();
}

// The most samples the device takes in every format a script multisamples.
static uint32_t measureMaxSamples(ID3D11Device* device)
{
  for (UINT count : {8u, 4u, 2u})
  {
    bool everyFormat = true;
    for (TextureFormat format : kMultisampledFormats)
    {
      const D3D11FormatInfo info = oreFormatInfo(format);
      UINT levels = 0;
      everyFormat = everyFormat &&
                    SUCCEEDED(device->CheckMultisampleQualityLevels(
                        info.isDepth ? info.dsv : info.rtv,
                        count,
                        &levels)) &&
                    levels > 0;
    }
    if (everyFormat)
      return count;
  }
  return 1;
}

std::unique_ptr<ContextD3D11> ContextD3D11::Make(
    ID3D11Device* device,
    ID3D11DeviceContext* context)
{
  auto ctx = std::unique_ptr<ContextD3D11>(new ContextD3D11());
  ctx->m_d3d11Device = device;
  ctx->m_d3d11Context = context;
  ctx->m_shaderCache = std::make_shared<D3D11ShaderCache>();
  // QI the 11.1 context for offset-range constant-buffer binds. D3D11.1 is
  // ubiquitous on supported Rive platforms; pre-11.1 drivers fall back to
  // whole-buffer binds (no offsets).
  context->QueryInterface(IID_PPV_ARGS(ctx->m_d3d11Context1.GetAddressOf()));

  // Populate features for D3D11 feature level 11.0.
  Features& f = ctx->m_features;
  f.colorBufferFloat = true;
  f.colorBufferHalfFloat = true;
  f.colorBufferPackedFloat = true;
  f.integerTextures = true;
  f.perTargetBlend = true;
  f.perTargetWriteMask = true;
  f.textureViewSampling = true;
  f.drawBaseInstance = true; // DrawInstanced/DrawIndexedInstanced support
                             // baseInstance.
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
  // Both or neither. A pixel shader's writable buffers take slots past the
  // render targets, which only Direct3D 11.1 has.
  if (device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1)
  {
    f.computeShaders = true;
    f.storageBuffers = true;
    f.indirectDraw = true;
    f.indirectDispatch = true;
    f.maxComputeWorkgroupSizeX = D3D11_CS_THREAD_GROUP_MAX_X;
    f.maxComputeWorkgroupSizeY = D3D11_CS_THREAD_GROUP_MAX_Y;
    f.maxComputeWorkgroupSizeZ = D3D11_CS_THREAD_GROUP_MAX_Z;
    f.maxComputeInvocationsPerWorkgroup =
        D3D11_CS_THREAD_GROUP_MAX_THREADS_PER_GROUP;
    f.maxComputeWorkgroupStorageSize = D3D11_CS_TGSM_REGISTER_COUNT * 4;
    f.maxComputeWorkgroupsPerDimension =
        D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
    clampComputeLimits(f);
    // Every storage format has to take a typed view a shader stores to.
    f.storageTextures = true;
    for (TextureFormat format : kStorageTextureFormats)
    {
      UINT support = 0;
      if (FAILED(device->CheckFormatSupport(
              oreFormatInfo(format).srv,
              &support)) ||
          (support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) == 0)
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
  f.maxUniformBufferSize = 64 * 1024; // D3D11 CBs capped at 65536 bytes.
  f.maxVertexAttributes = 16;
  f.maxSamplers = 16;
  f.maxSamples = measureMaxSamples(device);

  return ctx;
}

Microsoft::WRL::ComPtr<ID3D11Query> ContextD3D11::d3d11MakeProfileQuery(
    D3D11_QUERY type)
{
  D3D11_QUERY_DESC desc = {};
  desc.Query = type;
  Microsoft::WRL::ComPtr<ID3D11Query> query;
  m_d3d11Device->CreateQuery(&desc, query.GetAddressOf());
  return query;
}

void ContextD3D11::d3d11BeginProfileFrame()
{
  m_d3d11ProfileFrameOpen = false;
  m_d3d11ProfilePassOpen = false;
  if (!gpuProfiling())
  {
    // Frames left waiting when profiling stops would publish stale rows
    // once it resumes.
    m_d3d11ProfileSubmitted.clear();
    return;
  }
  d3d11ResolveProfileFrames(/*wait=*/false);
  m_d3d11ProfileFrame = {};
  m_d3d11ProfileFrame.tag = gpuProfileTag();
  m_d3d11ProfileFrame.disjoint = d3d11MakeProfileQuery(
      D3D11_QUERY_TIMESTAMP_DISJOINT);
  if (m_d3d11ProfileFrame.disjoint == nullptr)
  {
    return;
  }
  m_d3d11Context->Begin(m_d3d11ProfileFrame.disjoint.Get());
  m_d3d11ProfileFrameOpen = true;
}

void ContextD3D11::d3d11BeginProfilePass(std::string label)
{
  if (!m_d3d11ProfileFrameOpen || m_d3d11ProfilePassOpen)
  {
    return;
  }
  D3D11ProfilePass pass;
  pass.begin = d3d11MakeProfileQuery(D3D11_QUERY_TIMESTAMP);
  pass.end = d3d11MakeProfileQuery(D3D11_QUERY_TIMESTAMP);
  if (pass.begin == nullptr || pass.end == nullptr)
  {
    return;
  }
  pass.label = std::move(label);
  // A timestamp query has no Begin: End is where it stamps.
  m_d3d11Context->End(pass.begin.Get());
  m_d3d11ProfileFrame.passes.push_back(std::move(pass));
  m_d3d11ProfilePassOpen = true;
}

void ContextD3D11::d3d11EndProfilePass()
{
  if (m_d3d11ProfilePassOpen)
  {
    m_d3d11Context->End(m_d3d11ProfileFrame.passes.back().end.Get());
    m_d3d11ProfilePassOpen = false;
  }
}

void ContextD3D11::d3d11ResolveProfileFrames(bool wait)
{
  // Without the flag a read flushes, which is what a wait needs.
  const UINT flags = wait ? 0 : D3D11_ASYNC_GETDATA_DONOTFLUSH;
  auto landed = [&](ID3D11Query* query, void* data, UINT size) {
    HRESULT result = m_d3d11Context->GetData(query, data, size, flags);
    while (wait && result == S_FALSE)
    {
      Sleep(0);
      result = m_d3d11Context->GetData(query, data, size, flags);
    }
    return result == S_OK;
  };
  size_t resolved = 0;
  for (D3D11ProfileFrame& frame : m_d3d11ProfileSubmitted)
  {
    // The frame's last query, so the passes' have landed once it has.
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
    if (!landed(frame.disjoint.Get(), &disjoint, sizeof(disjoint)))
    {
      break;
    }
    std::vector<GpuPassTiming> rows;
    for (D3D11ProfilePass& pass : frame.passes)
    {
      UINT64 begin = 0;
      UINT64 end = 0;
      if (disjoint.Disjoint || disjoint.Frequency == 0 ||
          !landed(pass.begin.Get(), &begin, sizeof(begin)) ||
          !landed(pass.end.Get(), &end, sizeof(end)))
      {
        continue;
      }
      rows.push_back(
          {std::move(pass.label),
           static_cast<double>(end - begin) * 1000.0 /
               static_cast<double>(disjoint.Frequency)});
    }
    publishGpuPassTimings(rows, frame.tag);
    ++resolved;
  }
  m_d3d11ProfileSubmitted.erase(
      m_d3d11ProfileSubmitted.begin(),
      m_d3d11ProfileSubmitted.begin() + resolved);
}

void ContextD3D11::flushGpuPassTimings()
{
  d3d11ResolveProfileFrames(/*wait=*/true);
}

// With no command buffer to open, a frame here only bounds compute passes.
void ContextD3D11::beginFrame(const FrameDescriptor&)
{
  d3d11SettleReads();
  dropUnheldNewTextures();
  m_d3d11FrameOpen = true;
  ++m_d3d11FrameSerial;
  m_d3d11PassOpen = false;
  m_d3d11ComputeOpen = false;
  d3d11BeginProfileFrame();
}

void ContextD3D11::waitForGPU() {} // D3D11 immediate context is synchronous.

void ContextD3D11::endFrame()
{
  if (m_d3d11ProfileFrameOpen)
  {
    // A pass left open would leave its closing query unstamped.
    d3d11EndProfilePass();
    m_d3d11Context->End(m_d3d11ProfileFrame.disjoint.Get());
    m_d3d11ProfileSubmitted.push_back(std::move(m_d3d11ProfileFrame));
    m_d3d11ProfileFrame = {};
    m_d3d11ProfileFrameOpen = false;
  }
  m_d3d11FrameOpen = false;
}

rcp<Buffer> ContextD3D11::makeBuffer(const BufferDesc& desc)
{
  if (refusesBuffer(desc))
    return nullptr;
  return d3d11MakeBuffer(desc);
}

rcp<Texture> ContextD3D11::makeTexture(const TextureDesc& desc)
{
  return d3d11MakeTexture(desc);
}

rcp<TextureView> ContextD3D11::makeTextureViewImpl(const TextureViewDesc& desc)
{
  return d3d11MakeTextureView(desc);
}

rcp<Sampler> ContextD3D11::makeSampler(const SamplerDesc& desc)
{
  return describedSampler(d3d11MakeSampler(desc), desc);
}

rcp<ShaderModule> ContextD3D11::makeShaderModule(const ShaderModuleDesc& desc)
{
  return d3d11MakeShaderModule(desc);
}

rcp<Pipeline> ContextD3D11::makePipeline(
    const PipelineDesc& desc,
    std::string* outError)
{
  return d3d11MakePipeline(desc, outError);
}

rcp<BindGroup> ContextD3D11::makeBindGroup(const BindGroupDesc& desc)
{
  return d3d11MakeBindGroup(desc);
}

rcp<BindGroupLayout> ContextD3D11::makeBindGroupLayout(
    const BindGroupLayoutDesc& desc)
{
  return d3d11MakeBindGroupLayout(desc);
}

std::unique_ptr<RenderPass> ContextD3D11::beginRenderPass(
    const RenderPassDesc& desc,
    std::string* outError)
{
  return d3d11BeginRenderPass(desc, outError);
}

rcp<TextureView> ContextD3D11::wrapCanvasTexture(gpu::RenderCanvas* canvas)
{
  assert(canvas != nullptr);
  return d3d11WrapTarget(canvas->renderTarget(), true);
}

rcp<TextureView> ContextD3D11::wrapRenderTarget(gpu::RenderTarget* target)
{
  return target != nullptr ? d3d11WrapTarget(target, false) : nullptr;
}

rcp<TextureView> ContextD3D11::wrapRiveTexture(
    gpu::Texture* gpuTex,
    uint32_t w,
    uint32_t h)
{
  return d3d11WrapRiveTexture(gpuTex, w, h);
}

} // namespace rive::ore
