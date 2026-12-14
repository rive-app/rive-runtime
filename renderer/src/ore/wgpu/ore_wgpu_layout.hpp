/*
 * Copyright 2026 Rive
 *
 * Private helpers for building explicit `wgpu::BindGroupLayout` +
 * `wgpu::PipelineLayout` from the pipeline's `ore::BindingMap`
 * (RFC v5 §3.2.2 / §14.1 — "Commit 7c").
 *
 * Why explicit layout over WebGPU's `layout: "auto"`:
 *   - Auto-layout numbering is implementation-visible and has diverged
 *     across Chrome/Firefox in the past (RFC v5 §14.1). Ore's stability
 *     contract promises that a WGSL shader's on-disk RSTB keeps
 *     rendering the same forever; auto-layout breaks that promise if
 *     Dawn/wgpu ever retune.
 *   - Explicit layout lets callers declare `hasDynamicOffset` per UBO
 *     at pipeline-creation time (same plumbing as
 *     `PipelineDesc::dynamicUBOs` on Vulkan — see
 *     ore_vulkan_dsl.hpp).
 *   - Aligns the WebGPU backend with Vulkan/D3D12 — every backend
 *     builds its layout from the binding map.
 */

#pragma once

#include "rive/renderer/ore/ore_binding_map.hpp"
#include "rive/renderer/ore/ore_types.hpp"
#include "rive/rive_types.hpp"

#include <webgpu/webgpu_cpp.h>

#include <array>
#include <cassert>
#include <cstdint>
#include <vector>

namespace rive::ore
{

// WebGPU-side alias for Ore's central `kMaxBindGroups`
// (RFC v4 §9.1 / §14.2). Single source of truth in `ore_types.hpp`.
constexpr uint32_t kWGPUMaxGroups = kMaxBindGroups;

inline wgpu::TextureFormat oreFormatToWGPU(TextureFormat fmt)
{
  switch (fmt)
  {
    case TextureFormat::r8unorm:
      return wgpu::TextureFormat::R8Unorm;
    case TextureFormat::rg8unorm:
      return wgpu::TextureFormat::RG8Unorm;
    case TextureFormat::rgba8unorm:
      return wgpu::TextureFormat::RGBA8Unorm;
    case TextureFormat::rgba8snorm:
      return wgpu::TextureFormat::RGBA8Snorm;
    case TextureFormat::bgra8unorm:
      return wgpu::TextureFormat::BGRA8Unorm;
    case TextureFormat::rgba16float:
      return wgpu::TextureFormat::RGBA16Float;
    case TextureFormat::rg16float:
      return wgpu::TextureFormat::RG16Float;
    case TextureFormat::r16float:
      return wgpu::TextureFormat::R16Float;
    case TextureFormat::rgba32float:
      return wgpu::TextureFormat::RGBA32Float;
    case TextureFormat::rg32float:
      return wgpu::TextureFormat::RG32Float;
    case TextureFormat::r32float:
      return wgpu::TextureFormat::R32Float;
    case TextureFormat::rgb10a2unorm:
      return wgpu::TextureFormat::RGB10A2Unorm;
    case TextureFormat::r11g11b10float:
      return wgpu::TextureFormat::RG11B10Ufloat;
    case TextureFormat::depth16unorm:
      return wgpu::TextureFormat::Depth16Unorm;
    case TextureFormat::depth24plusStencil8:
      return wgpu::TextureFormat::Depth24PlusStencil8;
    case TextureFormat::depth32float:
      return wgpu::TextureFormat::Depth32Float;
    case TextureFormat::depth32floatStencil8:
      return wgpu::TextureFormat::Depth32FloatStencil8;
    case TextureFormat::bc1unorm:
      return wgpu::TextureFormat::BC1RGBAUnorm;
    case TextureFormat::bc3unorm:
      return wgpu::TextureFormat::BC3RGBAUnorm;
    case TextureFormat::bc7unorm:
      return wgpu::TextureFormat::BC7RGBAUnorm;
    case TextureFormat::etc2rgb8:
      return wgpu::TextureFormat::ETC2RGB8Unorm;
    case TextureFormat::etc2rgba8:
      return wgpu::TextureFormat::ETC2RGBA8Unorm;
    case TextureFormat::astc4x4:
      return wgpu::TextureFormat::ASTC4x4Unorm;
    case TextureFormat::astc6x6:
      return wgpu::TextureFormat::ASTC6x6Unorm;
    case TextureFormat::astc8x8:
      return wgpu::TextureFormat::ASTC8x8Unorm;
    case TextureFormat::r32uint:
      return wgpu::TextureFormat::R32Uint;
    case TextureFormat::rg32uint:
      return wgpu::TextureFormat::RG32Uint;
    case TextureFormat::rgba8uint:
      return wgpu::TextureFormat::RGBA8Uint;
  }
  RIVE_UNREACHABLE();
}

// One entry of a caller's `BindGroupLayoutDesc` as WebGPU's, for
// `buildWGPUBindGroupLayoutFromDesc` below.
inline wgpu::BindGroupLayoutEntry makeWGPUBGLEntryFromDesc(
    const BindGroupLayoutEntry& src)
{
  wgpu::BindGroupLayoutEntry e{};
  e.binding = src.binding;

  wgpu::ShaderStage vis = wgpu::ShaderStage::None;
  if (src.visibility.mask & StageVisibility::kVertex)
    vis |= wgpu::ShaderStage::Vertex;
  if (src.visibility.mask & StageVisibility::kFragment)
    vis |= wgpu::ShaderStage::Fragment;
  if (src.visibility.mask & StageVisibility::kCompute)
    vis |= wgpu::ShaderStage::Compute;
  e.visibility = vis;

  auto toViewDim = [](TextureViewDimension d) {
    switch (d)
    {
      case TextureViewDimension::texture2D:
        return wgpu::TextureViewDimension::e2D;
      case TextureViewDimension::cube:
        return wgpu::TextureViewDimension::Cube;
      case TextureViewDimension::texture3D:
        return wgpu::TextureViewDimension::e3D;
      case TextureViewDimension::array2D:
        return wgpu::TextureViewDimension::e2DArray;
      case TextureViewDimension::cubeArray:
        return wgpu::TextureViewDimension::CubeArray;
    }
    return wgpu::TextureViewDimension::e2D;
  };

  auto toSampleType = [](BindGroupLayoutEntry::SampleType s) {
    using ST = BindGroupLayoutEntry::SampleType;
    switch (s)
    {
      case ST::floatFilterable:
        return wgpu::TextureSampleType::Float;
      case ST::floatUnfilterable:
        return wgpu::TextureSampleType::UnfilterableFloat;
      case ST::depth:
        return wgpu::TextureSampleType::Depth;
      case ST::sint:
        return wgpu::TextureSampleType::Sint;
      case ST::uint:
        return wgpu::TextureSampleType::Uint;
    }
    return wgpu::TextureSampleType::Float;
  };

  switch (src.kind)
  {
    case BindingKind::uniformBuffer:
      e.buffer.type = wgpu::BufferBindingType::Uniform;
      e.buffer.hasDynamicOffset = src.hasDynamicOffset;
      e.buffer.minBindingSize = src.minBindingSize;
      break;
    case BindingKind::storageBufferRO:
      e.buffer.type = wgpu::BufferBindingType::ReadOnlyStorage;
      e.buffer.minBindingSize = src.minBindingSize;
      break;
    case BindingKind::storageBufferRW:
      e.buffer.type = wgpu::BufferBindingType::Storage;
      e.buffer.minBindingSize = src.minBindingSize;
      break;
    case BindingKind::sampledTexture:
      e.texture.sampleType = toSampleType(src.textureSampleType);
      e.texture.viewDimension = toViewDim(src.textureViewDim);
      e.texture.multisampled = src.textureMultisampled;
      break;
    case BindingKind::storageTexture:
      e.storageTexture.access = !storageTextureLoads(src.minBindingSize)
                                    ? wgpu::StorageTextureAccess::WriteOnly
                                : storageTextureStores(src.minBindingSize)
                                    ? wgpu::StorageTextureAccess::ReadWrite
                                    : wgpu::StorageTextureAccess::ReadOnly;
      e.storageTexture.format = oreFormatToWGPU(
          storageTextureFormat(src.minBindingSize));
      e.storageTexture.viewDimension = toViewDim(src.textureViewDim);
      break;
    case BindingKind::sampler:
      e.sampler.type = src.samplerNonFiltering
                           ? wgpu::SamplerBindingType::NonFiltering
                           : wgpu::SamplerBindingType::Filtering;
      break;
    case BindingKind::comparisonSampler:
      e.sampler.type = wgpu::SamplerBindingType::Comparison;
      break;
  }
  return e;
}

// Build a `wgpu::BindGroupLayout` from the public `BindGroupLayoutDesc` —
// the path called from `Context::makeBindGroupLayout`. Each entry's
// visibility and texture metadata come from the caller's desc, not from
// shader reflection.
inline wgpu::BindGroupLayout buildWGPUBindGroupLayoutFromDesc(
    const wgpu::Device& device,
    const BindGroupLayoutDesc& desc)
{
  const uint32_t n = desc.entryCount;
  std::vector<wgpu::BindGroupLayoutEntry> entries(n);
  for (uint32_t i = 0; i < n; ++i)
  {
    entries[i] = makeWGPUBGLEntryFromDesc(desc.entries[i]);
  }

  wgpu::BindGroupLayoutDescriptor bglDesc{};
  bglDesc.label = desc.label ? desc.label : "";
  bglDesc.entryCount = n;
  bglDesc.entries = n > 0 ? entries.data() : nullptr;
  return device.CreateBindGroupLayout(&bglDesc);
}

// (Legacy `buildWGPUPipelineLayout` removed in Phase E — pipelines now
// take pre-built `wgpu::BindGroupLayout`s from each user-supplied
// `BindGroupLayout::m_wgpuBGL` and compose them inline.)

} // namespace rive::ore
