#pragma once

#include "rive/assets/shader_asset.hpp"
#include "rive/renderer/ore/cmd/ore_creation_observer.hpp"
#include "rive/renderer/ore/ore_rstb_entry_bindings.hpp"
#include "rive/renderer/ore/ore_rstb_entry_container.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/simple_array.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

// The one place a ShaderAsset becomes ShaderModuleDescs, so every scripting
// lane builds the same modules from the same admitted bytes.

namespace rive
{
namespace ore
{
// RSTB sidecar target carrying the binding map for a source target.
inline uint8_t bindingMapTargetFor(ShaderTarget target)
{
  switch (target)
  {
    case ShaderTarget::wgsl:
      return 16;
    case ShaderTarget::glsl:
      return 11;
    case ShaderTarget::msl:
      return 10;
    case ShaderTarget::hlsl:
      return 12;
    case ShaderTarget::spirv:
      return 13;
  }
  return 255;
}

// Whether the asset's variant for `target` declares a storage texture a
// device with `features` lacks. Such a file loads only on a device that has
// them, as a browser refuses the whole source.
inline bool declaresMissingStorageTexture(
    const Features& features,
    ShaderTarget target,
    const ShaderAsset& asset)
{
  const uint8_t mapTarget = bindingMapTargetFor(target);
  auto bytes = mapTarget == 255 ? Span<const uint8_t>{}
                                : asset.findShader(mapTarget);
  return declaresMissingStorageTexture(features, bytes.data(), bytes.size());
}

// Four bytes per pair in ShaderModuleDesc::texSamplerPairBytes order.
inline std::vector<uint8_t> textureSamplerPairBytes(const ShaderAsset& asset)
{
  std::vector<uint8_t> bytes;
  auto pairs = asset.textureSamplerPairs();
  bytes.reserve(pairs.size() * 4);
  for (const auto& pair : pairs)
  {
    bytes.push_back(pair.texGroup);
    bytes.push_back(pair.texBinding);
    bytes.push_back(pair.sampGroup);
    bytes.push_back(pair.sampBinding);
  }
  return bytes;
}

// Entries [first, first + count)'s bindings under the physical names backends
// look up; empty unless the asset's section names every one of them.
inline std::vector<uint8_t> moduleEntryBindingBytes(
    const std::vector<RstbEntryBindings>& assetEntries,
    const std::vector<RstbEntryView>& entries,
    uint32_t first,
    uint32_t count)
{
  std::vector<RstbEntryBindings> module;
  for (uint32_t i = first; i < first + count && i < entries.size(); i++)
  {
    const RstbEntryView& entry = entries[i];
    auto found = std::find_if(
        assetEntries.begin(),
        assetEntries.end(),
        [&](const RstbEntryBindings& e) {
          return e.stage == entry.stage && e.name == entry.logical;
        });
    if (found == assetEntries.end())
      return {};
    RstbEntryBindings named = *found;
    named.name = entry.physical;
    module.push_back(std::move(named));
  }
  return encodeEntryBindings(module);
}

// The asset's records for the entries of `stage` among [first, first + count),
// under the physical names backends look up.
template <typename Record>
std::vector<Record> moduleRecords(
    const std::vector<Record>& assetRecords,
    const std::vector<RstbEntryView>& entries,
    uint32_t first,
    uint32_t count,
    uint8_t stage)
{
  std::vector<Record> module;
  for (uint32_t i = first; i < first + count && i < entries.size(); i++)
  {
    const RstbEntryView& entry = entries[i];
    if (entry.stage != stage)
      continue;
    for (const Record& record : assetRecords)
    {
      if (record.name != entry.logical)
        continue;
      Record named = record;
      named.name = entry.physical;
      module.push_back(std::move(named));
      break;
    }
  }
  return module;
}

// Whether `registers` holds one map for each of `entries`, in their order.
inline bool registersMatchEntries(
    const std::vector<RstbEntryView>& registers,
    const std::vector<RstbEntryView>& entries)
{
  return registers.size() == entries.size() &&
         std::equal(
             registers.begin(),
             registers.end(),
             entries.begin(),
             [](const RstbEntryView& a, const RstbEntryView& b) {
               // A map that does not parse would leave its stage unbound.
               BindingMap map;
               return a.stage == b.stage && a.logical == b.logical &&
                      a.physical == b.physical &&
                      BindingMap::fromBlob(a.source, a.sourceSize, &map);
             });
}

// The compute entries among `entries`, the ones GLSL numbers per entry.
inline std::vector<RstbEntryView> computeEntries(
    const std::vector<RstbEntryView>& entries)
{
  std::vector<RstbEntryView> compute;
  for (const RstbEntryView& entry : entries)
  {
    if (entry.stage == 2)
      compute.push_back(entry);
  }
  return compute;
}

// A stage's GL fixup table, by the stage's number.
inline constexpr uint8_t kGLFixupTargets[] = {14, 15, kGlslComputeFixupTarget};

// Calls visit(desc, first, count, entries) once per module the asset's variant
// for target builds: one per entry on per entry targets (GLSL, HLSL), else
// one shared by entries [first, first + count). visit returns false to stop.
// False when the variant is missing or malformed, or its map does not parse.
template <typename Visit>
bool visitShaderAssetModules(
    ShaderTarget target,
    const ShaderAsset& asset,
    Visit&& visit,
    bool compute = true)
{
  auto blob = asset.findShader(static_cast<uint8_t>(target));
  std::vector<RstbEntryView> entryRegisters;
  Span<const uint8_t> registers;
  bool ownRegisters = false;
  if (target == ShaderTarget::hlsl || target == ShaderTarget::msl)
  {
    const bool hlsl = target == ShaderTarget::hlsl;
    auto perEntry = asset.findShader(
        hlsl ? kHlslEntriesTarget : kMslEntriesTarget);
    if (!perEntry.empty())
    {
      blob = perEntry;
      ownRegisters = true;
      registers = asset.findShader(
          hlsl ? kHlslEntryRegistersTarget : kMslEntrySlotsTarget);
      if (!parsePerEntryContainer(
              registers.data(),
              static_cast<uint32_t>(registers.size()),
              entryRegisters))
      {
        return false;
      }
    }
  }
  else if (target == ShaderTarget::glsl)
  {
    if (auto twinned = asset.findShader(kGlslSamplerTwinsTarget);
        !twinned.empty())
      blob = twinned;
    // A table cut short would leave its uniforms on the wrong numbers.
    for (uint8_t fixupTarget : kGLFixupTargets)
    {
      auto fixup = asset.findShader(fixupTarget);
      if (fixup.data() != nullptr && !ShaderModule::parseGLFixup(
                                         fixup.data(),
                                         static_cast<uint32_t>(fixup.size()),
                                         nullptr))
      {
        return false;
      }
    }
    // Compute text is numbered per entry, so only a file without compute has
    // none.
    registers = asset.findShader(kGlslEntryNumbersTarget);
    ownRegisters = true;
    if (!registers.empty() && !parsePerEntryContainer(
                                  registers.data(),
                                  static_cast<uint32_t>(registers.size()),
                                  entryRegisters))
    {
      return false;
    }
  }
  if (blob.empty())
  {
    return false;
  }
  uint8_t bindingMapTarget = bindingMapTargetFor(target);
  auto bindingMap = bindingMapTarget == 255
                        ? Span<const uint8_t>{}
                        : asset.findShader(bindingMapTarget);
  // A module whose map does not parse would bind nothing.
  if (BindingMap map;
      !bindingMap.empty() &&
      !BindingMap::fromBlob(bindingMap.data(), bindingMap.size(), &map))
  {
    return false;
  }
  std::vector<uint8_t> pairBytes = textureSamplerPairBytes(asset);
  std::vector<RstbEntryBindings> assetEntries;
  auto entryBindings = asset.entryBindings();
  decodeEntryBindings(entryBindings.data(), entryBindings.size(), assetEntries);
  std::vector<RstbWorkgroup> assetWorkgroups;
  auto workgroups = asset.workgroups();
  decodeWorkgroups(workgroups.data(), workgroups.size(), assetWorkgroups);
  std::vector<RstbFragmentOutputs> assetOutputs;
  auto outputs = asset.fragmentOutputs();
  decodeFragmentOutputs(outputs.data(), outputs.size(), assetOutputs);

  ShaderModuleDesc desc;
  // WebGPU backends go by the desc's language, which defaults to GLSL.
  if (target == ShaderTarget::wgsl)
    desc.language = ShaderLanguage::wgsl;
  desc.bindingMapBytes = bindingMap.empty() ? nullptr : bindingMap.data();
  desc.bindingMapSize = static_cast<uint32_t>(bindingMap.size());
  desc.texSamplerPairBytes = pairBytes.empty() ? nullptr : pairBytes.data();
  desc.texSamplerPairSize = static_cast<uint32_t>(pairBytes.size());
  desc.shaderAssetId = asset.assetId();

  std::vector<RstbEntryView> entries;
  const uint32_t blobSize = static_cast<uint32_t>(blob.size());
  if (target == ShaderTarget::glsl || target == ShaderTarget::hlsl)
  {
    if (!parsePerEntryContainer(blob.data(), blobSize, entries))
    {
      return false;
    }
    if (ownRegisters &&
        !registersMatchEntries(
            entryRegisters,
            target == ShaderTarget::glsl ? computeEntries(entries) : entries))
    {
      return false;
    }
    if (cmd::CreationObserver* observer = cmd::creationObserver())
      observer->onShaderAsset(asset, entries);
    uint32_t computeIndex = 0;
    for (uint32_t i = 0; i < entries.size(); i++)
    {
      const auto& entry = entries[i];
      const uint32_t computeAt = entry.stage == 2 ? computeIndex++ : 0;
      // A context that cannot run compute entries passes `compute` false, as
      // it could not build their modules either.
      if (entry.stage > (compute ? 2 : 1))
      {
        continue;
      }
      static const ShaderStage kStages[] = {
          ShaderStage::vertex,
          ShaderStage::fragment,
          ShaderStage::compute};
      ShaderModuleDesc entryDesc = desc;
      entryDesc.stage = kStages[entry.stage];
      if (target == ShaderTarget::hlsl)
      {
        entryDesc.hlslSource = reinterpret_cast<const char*>(entry.source);
        entryDesc.hlslSourceSize = entry.sourceSize;
        entryDesc.hlslEntryPoint = entry.physical.c_str();
        if (ownRegisters)
        {
          entryDesc.entryRegisterBytes = entryRegisters[i].source;
          entryDesc.entryRegisterSize = entryRegisters[i].sourceSize;
        }
      }
      else
      {
        entryDesc.code = entry.source;
        entryDesc.codeSize = entry.sourceSize;
        // GLSL ES 3.10 compute binds by layout, so it has a table only where
        // it has sampler twins.
        auto fixup = asset.findShader(kGLFixupTargets[entry.stage]);
        entryDesc.glFixupBytes = fixup.empty() ? nullptr : fixup.data();
        entryDesc.glFixupSize = static_cast<uint32_t>(fixup.size());
        if (entry.stage == 2)
        {
          entryDesc.entryRegisterBytes = entryRegisters[computeAt].source;
          entryDesc.entryRegisterSize = entryRegisters[computeAt].sourceSize;
        }
      }
      std::vector<uint8_t> entryBindingBytes = moduleEntryBindingBytes(
          assetEntries,
          entries,
          i,
          1u);
      entryDesc.entryBindingBytes = entryBindingBytes.empty()
                                        ? nullptr
                                        : entryBindingBytes.data();
      entryDesc.entryBindingSize = static_cast<uint32_t>(
          entryBindingBytes.size());
      std::vector<uint8_t> workgroupBytes = encodeWorkgroups(
          moduleRecords(assetWorkgroups, entries, i, 1u, 2));
      entryDesc.workgroupBytes = workgroupBytes.empty() ? nullptr
                                                        : workgroupBytes.data();
      entryDesc.workgroupBytesSize = static_cast<uint32_t>(
          workgroupBytes.size());
      std::vector<uint8_t> outputBytes = encodeFragmentOutputs(
          moduleRecords(assetOutputs, entries, i, 1u, 1));
      entryDesc.fragmentOutputBytes = outputBytes.empty() ? nullptr
                                                          : outputBytes.data();
      entryDesc.fragmentOutputBytesSize = static_cast<uint32_t>(
          outputBytes.size());
      if (!visit(entryDesc, i, 1u, entries))
      {
        break;
      }
    }
    return true;
  }

  const uint8_t* source = nullptr;
  uint32_t sourceSize = 0;
  if (!parseWholeModuleContainer(
          blob.data(),
          blobSize,
          entries,
          &source,
          &sourceSize) ||
      (ownRegisters && !registersMatchEntries(entryRegisters, entries)))
  {
    return false;
  }
  if (ownRegisters)
  {
    desc.entrySlotBytes = registers.data();
    desc.entrySlotSize = static_cast<uint32_t>(registers.size());
  }
  if (cmd::CreationObserver* observer = cmd::creationObserver())
    observer->onShaderAsset(asset, entries);
  desc.code = source;
  desc.codeSize = sourceSize;
  const uint32_t count = static_cast<uint32_t>(entries.size());
  std::vector<uint8_t> entryBindingBytes = moduleEntryBindingBytes(
      assetEntries,
      entries,
      0u,
      count);
  desc.entryBindingBytes = entryBindingBytes.empty() ? nullptr
                                                     : entryBindingBytes.data();
  desc.entryBindingSize = static_cast<uint32_t>(entryBindingBytes.size());
  std::vector<uint8_t> workgroupBytes = encodeWorkgroups(
      moduleRecords(assetWorkgroups, entries, 0u, count, 2));
  desc.workgroupBytes = workgroupBytes.empty() ? nullptr
                                               : workgroupBytes.data();
  desc.workgroupBytesSize = static_cast<uint32_t>(workgroupBytes.size());
  std::vector<uint8_t> outputBytes = encodeFragmentOutputs(
      moduleRecords(assetOutputs, entries, 0u, count, 1));
  desc.fragmentOutputBytes = outputBytes.empty() ? nullptr : outputBytes.data();
  desc.fragmentOutputBytesSize = static_cast<uint32_t>(outputBytes.size());
  visit(desc, 0u, count, entries);
  return true;
}

// Decodes a bare RSTB container, such as an editor live compile, which comes
// without the signed content envelope file assets carry.
inline bool decodeBareRstb(
    ShaderAsset& asset,
    const uint8_t* rstb,
    uint32_t size)
{
  if (rstb == nullptr || size == 0)
  {
    return false;
  }
  SimpleArray<uint8_t> envelope(static_cast<size_t>(size) + 1);
  envelope[0] = 0x00;
  memcpy(envelope.data() + 1, rstb, size);
  return asset.decode(envelope, nullptr);
}
} // namespace ore
} // namespace rive
