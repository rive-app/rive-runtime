/*
 * Copyright 2026 Rive
 *
 * Private helper for building a per-pipeline ID3D12RootSignature from the
 * pipeline's ore::BindingMap (RFC v5 §3.2.2 / "Commit 7b").
 *
 * The rule: each `@group(g)` that has any bindings gets one or two dedicated
 * root parameters in the pipeline's root signature:
 *
 *   - One merged CBV/SRV/UAV descriptor table per group (if the group has
 *     any CBVs, SRVs, or UAVs). Its descriptors sit in a canonical order
 *     (CBV → SRV → UAV) by the layout's registers, and each range names the
 *     pipeline's own register for one of them.
 *   - One sampler descriptor table per group (if the group has any samplers
 *     or comparison samplers). D3D12 requires samplers in a separate heap
 *     from CBV/SRV/UAV, so this is a distinct root parameter.
 *
 * All ranges use `RegisterSpace = 0` — the allocator emits SM5.0 HLSL with a
 * single `space=0`, and the per-group isolation comes from each group's
 * descriptor table spanning a disjoint `BaseShaderRegister` range. See RFC
 * v5 §3.2.2 for the full rationale and comparison to Dawn's SM5.1+ approach.
 *
 * `SetGraphicsRootDescriptorTable(groupRootParamIdx, ...)` called at
 * `setBindGroup(g, bg)` time is scoped to group g's root parameters only —
 * other groups' already-bound tables survive across calls. This is the
 * invariant that makes multi-group bind groups on D3D12 work at all.
 */

#pragma once

#include "rive/renderer/ore/ore_bind_group_layout.hpp"
#include "rive/renderer/ore/ore_binding_map.hpp"
#include "rive/renderer/ore/ore_pipeline.hpp" // D3D12GroupRootParams
#include "../ore_hlsl_draw_base.hpp"

#include <d3d12.h>
#include <wrl/client.h>
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

namespace rive::ore
{

// D3D12-side alias for Ore's central `kMaxBindGroups`.
constexpr uint32_t kD3D12MaxGroups = kMaxBindGroups;

// The registers one kind takes in a group. An entry point may use only some
// of a group's bindings, so the table covers the ones between them too.
struct D3D12SlotSpan
{
  uint8_t min = 0xFF;
  uint8_t max = 0;
  void add(uint8_t slot)
  {
    min = std::min(min, slot);
    max = std::max(max, slot);
  }
  uint8_t base() const { return min == 0xFF ? 0 : min; }
  uint8_t count() const
  {
    return min == 0xFF ? 0 : static_cast<uint8_t>(max - min + 1);
  }
};

// The kind of register a layout entry binds at.
inline D3D12_DESCRIPTOR_RANGE_TYPE d3d12RangeType(const BindGroupLayoutEntry& e)
{
  switch (e.kind)
  {
    case BindingKind::uniformBuffer:
      return D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
    case BindingKind::sampledTexture:
    case BindingKind::storageBufferRO:
      return D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    case BindingKind::storageBufferRW:
      return D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    case BindingKind::storageTexture:
      return storageTextureStores(e.minBindingSize)
                 ? D3D12_DESCRIPTOR_RANGE_TYPE_UAV
                 : D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    case BindingKind::sampler:
    case BindingKind::comparisonSampler:
      return D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
  }
  RIVE_UNREACHABLE();
}

// Walk a `BindGroupLayoutDesc`'s entries and populate the layout's
// `D3D12GroupRootParams` shape (count + lowest register per kind).
// HLSL SM5 numbers its registers alike in every stage, so the register
// can come from whichever stage's nativeSlot field is set.
inline void tallyGroupFromLayoutDesc(
    const BindGroupLayoutDesc& desc,
    D3D12GroupRootParams* out)
{
  *out = D3D12GroupRootParams{};
  D3D12SlotSpan cbv, srv, uav, sampler;

  for (uint32_t i = 0; i < desc.entryCount; ++i)
  {
    const BindGroupLayoutEntry& e = desc.entries[i];
    const uint32_t slot32 = stageSharedSlot(e);
    if (slot32 == BindGroupLayoutEntry::kNativeSlotAbsent)
      continue;
    uint8_t slot = static_cast<uint8_t>(slot32);

    switch (d3d12RangeType(e))
    {
      case D3D12_DESCRIPTOR_RANGE_TYPE_CBV:
        cbv.add(slot);
        break;
      case D3D12_DESCRIPTOR_RANGE_TYPE_SRV:
        srv.add(slot);
        break;
      case D3D12_DESCRIPTOR_RANGE_TYPE_UAV:
        uav.add(slot);
        break;
      case D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER:
        sampler.add(slot);
        break;
    }
  }
  out->cbvCount = cbv.count();
  out->srvCount = srv.count();
  out->uavCount = uav.count();
  out->samplerCount = sampler.count();
  out->cbvBaseGlobalSlot = cbv.base();
  out->srvBaseGlobalSlot = srv.base();
  out->uavBaseGlobalSlot = uav.base();
  out->samplerBaseGlobalSlot = sampler.base();
  out->cbvSrvUavRootParamIdx = -1;
  out->samplerRootParamIdx = -1;
}

// Appends root constants a backend writes itself and returns their parameter.
inline int8_t addRootConstants(
    D3D12_ROOT_PARAMETER* params,
    uint32_t& paramCount,
    uint32_t shaderRegister,
    uint32_t count)
{
  D3D12_ROOT_PARAMETER& p = params[paramCount];
  p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  p.Constants.ShaderRegister = shaderRegister;
  p.Constants.RegisterSpace = 0;
  p.Constants.Num32BitValues = count;
  p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  return static_cast<int8_t>(paramCount++);
}

// One range per binding of `group` that `map` reads, views or samplers: the
// shader's register at the table position a bind group fills for the layout's.
inline void appendGroupRanges(
    const BindingMap& map,
    uint32_t group,
    const BindGroupLayout& layout,
    const D3D12GroupRootParams& params,
    bool compute,
    bool samplers,
    std::vector<D3D12_DESCRIPTOR_RANGE>& ranges)
{
  const size_t first = ranges.size();
  for (size_t i = 0; i < map.size(); ++i)
  {
    const BindingMap::Entry& e = map.at(i);
    const BindGroupLayoutEntry* le = e.group == group
                                         ? layout.findEntry(e.binding)
                                         : nullptr;
    if (le == nullptr)
      continue;
    constexpr size_t kVS = static_cast<size_t>(BindingMap::Stage::VS);
    constexpr size_t kFS = static_cast<size_t>(BindingMap::Stage::FS);
    constexpr size_t kCS = static_cast<size_t>(BindingMap::Stage::CS);
    const uint16_t shaderRegister = compute ? e.backendSlot[kCS]
                                    : e.backendSlot[kVS] != BindingMap::kAbsent
                                        ? e.backendSlot[kVS]
                                        : e.backendSlot[kFS];
    const uint32_t slot = stageSharedSlot(*le);
    const D3D12_DESCRIPTOR_RANGE_TYPE type = d3d12RangeType(*le);
    if (shaderRegister == BindingMap::kAbsent ||
        slot == BindGroupLayoutEntry::kNativeSlotAbsent ||
        (type == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER) != samplers)
    {
      continue;
    }
    uint32_t offset = slot;
    switch (type)
    {
      case D3D12_DESCRIPTOR_RANGE_TYPE_CBV:
        offset -= params.cbvBaseGlobalSlot;
        break;
      case D3D12_DESCRIPTOR_RANGE_TYPE_SRV:
        offset += params.cbvCount - params.srvBaseGlobalSlot;
        break;
      case D3D12_DESCRIPTOR_RANGE_TYPE_UAV:
        offset += params.cbvCount + params.srvCount - params.uavBaseGlobalSlot;
        break;
      case D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER:
        offset -= params.samplerBaseGlobalSlot;
        break;
    }
    // Variables that share a binding share its register too.
    bool listed = false;
    for (size_t r = first; r < ranges.size() && !listed; ++r)
    {
      listed = ranges[r].RangeType == type &&
               ranges[r].BaseShaderRegister == shaderRegister &&
               ranges[r].OffsetInDescriptorsFromTableStart == offset;
    }
    if (listed)
      continue;
    D3D12_DESCRIPTOR_RANGE range = {};
    range.RangeType = type;
    range.NumDescriptors = 1;
    range.BaseShaderRegister = shaderRegister;
    range.OffsetInDescriptorsFromTableStart = offset;
    ranges.push_back(range);
  }
}

// Build a per-pipeline `ID3D12RootSignature` from user-supplied
// BindGroupLayouts and the registers of the pipeline's `map`, and populate
// `groupOut[kD3D12MaxGroups]` with the composed root-parameter indices +
// per-kind ranges (mirrored from each layout's pre-computed shape). Returns
// `nullptr` on failure. A compute pipeline passes `outWorkgroupCountParam` and
// gets the root parameter its dispatches write their workgroup counts to. A
// draw pipeline whose vertex shader reads the draw base passes
// `outDrawBaseParam` likewise.
inline Microsoft::WRL::ComPtr<ID3D12RootSignature> buildPerPipelineRootSig(
    ID3D12Device* device,
    const BindingMap& map,
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    D3D12GroupRootParams groupOut[kD3D12MaxGroups],
    HRESULT* outHr = nullptr,
    std::string* outErrMsg = nullptr,
    int8_t* outWorkgroupCountParam = nullptr,
    int8_t* outDrawBaseParam = nullptr)
{
  // ── Step 1: build root parameters + ranges from layouts and `map` ──
  constexpr uint32_t kMaxParams = 2 * kD3D12MaxGroups + 1;
  D3D12_ROOT_PARAMETER rootParams[kMaxParams]{};
  // Reserved whole, since the parameters point into it.
  std::vector<D3D12_DESCRIPTOR_RANGE> ranges;
  ranges.reserve(map.size());
  uint32_t paramCount = 0;
  const bool compute = outWorkgroupCountParam != nullptr;

  for (uint32_t g = 0; g < kD3D12MaxGroups; ++g)
  {
    // Default-initialize this group's pipeline-side params.
    groupOut[g] = D3D12GroupRootParams{};

    // Skip groups with no layout supplied.
    if (g >= layoutCount || layouts == nullptr || layouts[g] == nullptr)
      continue;

    auto layout = lite_rtti_cast<BindGroupLayoutD3D12*>(layouts[g]);
    assert(layout && "BindGroupLayout must be a BindGroupLayoutD3D12");
    const D3D12GroupRootParams& src = layout->d3dGroupParams();
    D3D12GroupRootParams& out = groupOut[g];

    // Mirror counts + base global slots from the layout. Indices get
    // assigned below based on insertion order in the root sig.
    out.cbvCount = src.cbvCount;
    out.srvCount = src.srvCount;
    out.uavCount = src.uavCount;
    out.samplerCount = src.samplerCount;
    out.cbvBaseGlobalSlot = src.cbvBaseGlobalSlot;
    out.srvBaseGlobalSlot = src.srvBaseGlobalSlot;
    out.uavBaseGlobalSlot = src.uavBaseGlobalSlot;
    out.samplerBaseGlobalSlot = src.samplerBaseGlobalSlot;

    // Merged CBV / SRV / UAV table for this group, then its sampler table
    // (separate heap type).
    for (bool samplers : {false, true})
    {
      const size_t first = ranges.size();
      appendGroupRanges(map, g, *layout, src, compute, samplers, ranges);
      if (ranges.size() == first)
        continue;
      (samplers ? out.samplerRootParamIdx
                : out.cbvSrvUavRootParamIdx) = static_cast<int8_t>(paramCount);
      D3D12_ROOT_PARAMETER& p = rootParams[paramCount++];
      p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      p.DescriptorTable.NumDescriptorRanges = static_cast<UINT>(
          ranges.size() - first);
      p.DescriptorTable.pDescriptorRanges = &ranges[first];
      p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }
  }

  if (compute)
  {
    *outWorkgroupCountParam = addRootConstants(
        rootParams,
        paramCount,
        kHlslWorkgroupCountRegister,
        3);
  }
  if (outDrawBaseParam != nullptr)
  {
    *outDrawBaseParam = addRootConstants(
        rootParams,
        paramCount,
        kHlslDrawBaseRegister,
        kHlslDrawBaseWords);
  }

  // ── Step 3: serialize + create ──
  D3D12_ROOT_SIGNATURE_DESC rsDesc = {};
  rsDesc.NumParameters = paramCount;
  rsDesc.pParameters = paramCount > 0 ? rootParams : nullptr;
  rsDesc.Flags =
      compute ? D3D12_ROOT_SIGNATURE_FLAG_NONE
              : D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

  Microsoft::WRL::ComPtr<ID3DBlob> sigBlob, errBlob;
  HRESULT hr = D3D12SerializeRootSignature(
      &rsDesc,
      D3D_ROOT_SIGNATURE_VERSION_1,
      sigBlob.GetAddressOf(),
      errBlob.GetAddressOf());
  if (FAILED(hr))
  {
    if (outHr)
      *outHr = hr;
    if (outErrMsg)
    {
      // Copied, since the blob that holds the text is freed on return.
      if (errBlob)
      {
        outErrMsg->assign(
            static_cast<const char*>(errBlob->GetBufferPointer()),
            errBlob->GetBufferSize());
      }
      else
      {
        *outErrMsg = "D3D12SerializeRootSignature failed";
      }
    }
    return nullptr;
  }

  Microsoft::WRL::ComPtr<ID3D12RootSignature> rootSig;
  hr = device->CreateRootSignature(
      0,
      sigBlob->GetBufferPointer(),
      sigBlob->GetBufferSize(),
      IID_PPV_ARGS(rootSig.GetAddressOf()));
  if (FAILED(hr))
  {
    if (outHr)
      *outHr = hr;
    if (outErrMsg)
      *outErrMsg = "CreateRootSignature failed";
    return nullptr;
  }
  return rootSig;
}

} // namespace rive::ore
