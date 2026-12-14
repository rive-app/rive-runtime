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
// them: GL gets no variant of it, and a browser refuses the whole source.
inline bool declaresMissingStorageTexture(
    const Features& features,
    ShaderTarget target,
    const ShaderAsset& asset)
{
  if (features.storageTextures && features.storageTextureRead)
    return false;
  const uint8_t mapTarget = bindingMapTargetFor(target);
  auto bytes = mapTarget == 255 ? Span<const uint8_t>{}
                                : asset.findShader(mapTarget);
  BindingMap map;
  if (bytes.empty() || !BindingMap::fromBlob(bytes.data(), bytes.size(), &map))
    return false;
  for (size_t i = 0; i < map.size(); ++i)
  {
    const BindingMap::Entry& e = map.at(i);
    if (e.kind == ResourceKind::StorageTexture &&
        (!features.storageTextures || storageTextureLoads(e.minBindingSize)))
    {
      return true;
    }
  }
  return false;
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

// Calls visit(desc, first, count, entries) once per module the asset's variant
// for target builds: one per entry on per entry targets (GLSL, HLSL), else
// one shared by entries [first, first + count). visit returns false to stop.
// False when the variant is missing or malformed. Ore passes `observed` false
// for its own shaders, which a creation observer would take for a script's.
template <typename Visit>
bool visitShaderAssetModules(
    ShaderTarget target,
    const ShaderAsset& asset,
    Visit&& visit,
    bool compute = true,
    bool observed = true)
{
  auto blob = asset.findShader(static_cast<uint8_t>(target));
  if (blob.empty())
  {
    return false;
  }
  uint8_t bindingMapTarget = bindingMapTargetFor(target);
  auto bindingMap = bindingMapTarget == 255
                        ? Span<const uint8_t>{}
                        : asset.findShader(bindingMapTarget);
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
    if (observed)
    {
      if (cmd::CreationObserver* observer = cmd::creationObserver())
        observer->onShaderAsset(asset, entries);
    }
    for (uint32_t i = 0; i < entries.size(); i++)
    {
      const auto& entry = entries[i];
      // Only HLSL has compute entries, and a context that cannot run them
      // passes `compute` false, as it could not build their modules either.
      if (entry.stage > (target == ShaderTarget::hlsl && compute ? 2 : 1))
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
      }
      else
      {
        entryDesc.code = entry.source;
        entryDesc.codeSize = entry.sourceSize;
        auto fixup = asset.findShader(entry.stage == 0 ? 14 : 15);
        entryDesc.glFixupBytes = fixup.empty() ? nullptr : fixup.data();
        entryDesc.glFixupSize = static_cast<uint32_t>(fixup.size());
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
          &sourceSize))
  {
    return false;
  }
  if (observed)
  {
    if (cmd::CreationObserver* observer = cmd::creationObserver())
      observer->onShaderAsset(asset, entries);
  }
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
