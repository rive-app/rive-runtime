/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_bind_group_layout.hpp"
#include "rive/renderer/ore/ore_binding_map.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/ore/ore_sampler.hpp"
#include "rive/renderer/ore/ore_script_guards.hpp"
#include "rive/renderer/ore/ore_shader_module.hpp"
#include "rive/renderer/ore/ore_texture.hpp"
#include "ore_hlsl_draw_base.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstring>
#include <iterator>
#include <cstdio>
#include <string>
#include <vector>

namespace rive::ore
{

const BindGroupLayoutEntry* BindGroupLayout::findEntry(uint32_t binding) const
{
  for (const auto& e : m_entries)
  {
    if (e.binding == binding)
    {
      return &e;
    }
  }
  return nullptr;
}

bool BindGroupLayout::hasDynamicOffset(uint32_t binding) const
{
  const BindGroupLayoutEntry* e = findEntry(binding);
  return e != nullptr && e->kind == BindingKind::uniformBuffer &&
         e->hasDynamicOffset;
}

// Map binding-map types to layout-entry types.
static BindingKind bindingKindFromResource(ResourceKind k)
{
  switch (k)
  {
    case ResourceKind::UniformBuffer:
      return BindingKind::uniformBuffer;
    case ResourceKind::StorageBufferRO:
      return BindingKind::storageBufferRO;
    case ResourceKind::StorageBufferRW:
      return BindingKind::storageBufferRW;
    case ResourceKind::SampledTexture:
      return BindingKind::sampledTexture;
    case ResourceKind::StorageTexture:
      return BindingKind::storageTexture;
    case ResourceKind::Sampler:
      return BindingKind::sampler;
    case ResourceKind::ComparisonSampler:
      return BindingKind::comparisonSampler;
  }
  return BindingKind::uniformBuffer;
}

static TextureViewDimension viewDimFromBindingMap(TextureViewDim d)
{
  switch (d)
  {
    case TextureViewDim::Cube:
      return TextureViewDimension::cube;
    case TextureViewDim::CubeArray:
      return TextureViewDimension::cubeArray;
    case TextureViewDim::D3:
      return TextureViewDimension::texture3D;
    case TextureViewDim::D2Array:
      return TextureViewDimension::array2D;
    case TextureViewDim::D1:
    case TextureViewDim::D2:
    case TextureViewDim::Undefined:
      return TextureViewDimension::texture2D;
  }
  return TextureViewDimension::texture2D;
}

static BindGroupLayoutEntry::SampleType sampleTypeFromBindingMap(
    TextureSampleType s)
{
  switch (s)
  {
    case TextureSampleType::UnfilterableFloat:
      return BindGroupLayoutEntry::SampleType::floatUnfilterable;
    case TextureSampleType::Depth:
      return BindGroupLayoutEntry::SampleType::depth;
    case TextureSampleType::Sint:
      return BindGroupLayoutEntry::SampleType::sint;
    case TextureSampleType::Uint:
      return BindGroupLayoutEntry::SampleType::uint;
    case TextureSampleType::Float:
    case TextureSampleType::Undefined:
      return BindGroupLayoutEntry::SampleType::floatFilterable;
  }
  return BindGroupLayoutEntry::SampleType::floatFilterable;
}

static const char* sampleTypeName(BindGroupLayoutEntry::SampleType type)
{
  using SampleType = BindGroupLayoutEntry::SampleType;
  switch (type)
  {
    case SampleType::floatFilterable:
      return "float";
    case SampleType::floatUnfilterable:
      return "unfilterable float";
    case SampleType::depth:
      return "depth";
    case SampleType::sint:
      return "sint";
    case SampleType::uint:
      return "uint";
  }
  return "?";
}

static bool isIntegerSampleType(BindGroupLayoutEntry::SampleType type)
{
  return type == BindGroupLayoutEntry::SampleType::sint ||
         type == BindGroupLayoutEntry::SampleType::uint;
}

// Per-entry backends hand each stage its own ShaderModule even for a
// combined file, and those two parse the same sidecar. Layout ids are
// content hashes, so matching ids mean the merge would rebuild the map it
// started from — and drop the ids that keep the layout interned.
static bool sameBakedLayout(const BindingMap& a, const BindingMap& b)
{
  if (a.groupLayoutCount() == 0 || a.groupLayoutCount() != b.groupLayoutCount())
  {
    return false;
  }
  for (size_t i = 0; i < a.groupLayoutCount(); ++i)
  {
    const BindingMap::GroupLayout& ga = a.groupLayoutAt(i);
    const BindingMap::GroupLayout& gb = b.groupLayoutAt(i);
    if (ga.group != gb.group || ga.layoutId != gb.layoutId ||
        ga.layoutId == BindingMap::kNoLayoutId)
    {
      return false;
    }
  }
  return true;
}

BindingMap bindingMapForStages(
    const ShaderModule* vertex,
    const ShaderModule* fragment)
{
  if (vertex == nullptr)
    return fragment != nullptr ? fragment->m_bindingMap : BindingMap();
  if (fragment == nullptr || fragment == vertex ||
      sameBakedLayout(vertex->m_bindingMap, fragment->m_bindingMap))
  {
    return vertex->m_bindingMap;
  }
  BindingMap merged = vertex->m_bindingMap;
  merged.replaceStage(fragment->m_bindingMap, BindingMap::Stage::FS);
  return merged;
}

bool entryUseKnown(
    const ShaderModule* vertex,
    const char* vertexEntry,
    const ShaderModule* fragment,
    const char* fragmentEntry)
{
  return vertex != nullptr && vertex->entryBindings(vertexEntry) != nullptr &&
         (fragment == nullptr ||
          fragment->entryBindings(fragmentEntry) != nullptr);
}

// `map` narrowed to what the named entry points bind; unchanged unless both
// stages' modules record it.
static BindingMap narrowToEntries(
    BindingMap map,
    const ShaderModule* vertex,
    const char* vertexEntry,
    const ShaderModule* fragment,
    const char* fragmentEntry)
{
  if (!entryUseKnown(vertex, vertexEntry, fragment, fragmentEntry))
    return map;
  const RstbEntryBindings* vertexUse = vertex->entryBindings(vertexEntry);
  const RstbEntryBindings* fragmentUse = fragment != nullptr
                                             ? fragment->entryBindings(
                                                   fragmentEntry)
                                             : nullptr;
  map.narrow([&](const BindingMap::Entry& e, uint32_t row) {
    return vertexUse->uses(e.group, e.binding, row) ||
           (fragmentUse != nullptr &&
            fragmentUse->uses(e.group, e.binding, row));
  });
  // The two stages can use different entries of one binding, so merge them.
  // Bakes without rows are left as they were.
  if (vertexUse->rowsKnown)
    map.foldSharedBindings();
  return map;
}

// `module`'s own map narrowed to what `entry` binds, whole for older bakes.
static BindingMap narrowedToEntry(const ShaderModule* module, const char* entry)
{
  BindingMap map = module->m_bindingMap;
  if (const RstbEntryBindings* use = module->entryBindings(entry))
  {
    map.narrow([&](const BindingMap::Entry& e, uint32_t row) {
      return use->uses(e.group, e.binding, row);
    });
  }
  return map;
}

static bool stagesFromOneFile(
    const ShaderModule* vertex,
    const ShaderModule* fragment)
{
  return vertex == nullptr || fragment == nullptr || vertex == fragment ||
         sameBakedLayout(vertex->m_bindingMap, fragment->m_bindingMap);
}

BindingMap bindingMapForEntries(
    const ShaderModule* vertex,
    const char* vertexEntry,
    const ShaderModule* fragment,
    const char* fragmentEntry)
{
  // A draw runs no compute stage, so a storage row a compute entry point of
  // the file also uses neither shows that stage nor counts toward its limit.
  // A whole file's layout keeps it, to serve the file's dispatches too.
  if (stagesFromOneFile(vertex, fragment))
  {
    BindingMap map = narrowToEntries(
        bindingMapForStages(vertex, fragment),
        vertex,
        vertexEntry,
        fragment,
        fragmentEntry);
    map.dropStorageStage(BindingMap::Stage::CS);
    return map;
  }
  // Narrowed before merging, so a binding one file declares but never uses
  // cannot stand in for what the other file binds there.
  BindingMap merged = narrowedToEntry(vertex, vertexEntry);
  merged.dropStorageStage(BindingMap::Stage::CS);
  merged.replaceStage(
      narrowedToEntry(fragment, fragmentEntry),
      BindingMap::Stage::FS);
  // Again, for a row only compute read that the fragment stage joined.
  merged.dropStorageStage(BindingMap::Stage::CS);
  return merged;
}

uint8_t stagesNarrowedToEntries(
    const ShaderModule* vertex,
    const char* vertexEntry,
    const ShaderModule* fragment,
    const char* fragmentEntry)
{
  if (entryUseKnown(vertex, vertexEntry, fragment, fragmentEntry))
    return BindingMap::kStageVertex | BindingMap::kStageFragment;
  // One file's map narrows for both stages or for neither.
  if (stagesFromOneFile(vertex, fragment))
    return 0;
  uint8_t stages = 0;
  if (vertex->entryBindings(vertexEntry) != nullptr)
    stages |= BindingMap::kStageVertex;
  if (fragment->entryBindings(fragmentEntry) != nullptr)
    stages |= BindingMap::kStageFragment;
  return stages;
}

void applyEntryRegisters(
    BindingMap& map,
    const ShaderModule* vertex,
    const char* vertexEntry,
    const ShaderModule* fragment,
    const char* fragmentEntry,
    const ShaderModule* compute,
    const char* computeEntry)
{
  const ShaderModule* const modules[] = {vertex, fragment, compute};
  const char* const entries[] = {vertexEntry, fragmentEntry, computeEntry};
  const BindingMap* registers[std::size(modules)];
  bool perEntry = false;
  for (size_t stage = 0; stage < std::size(modules); ++stage)
  {
    registers[stage] = modules[stage] != nullptr
                           ? modules[stage]->entryRegisters(entries[stage])
                           : nullptr;
    perEntry = perEntry || registers[stage] != nullptr;
  }
  if (!perEntry)
    return;
  const BindingMap none;
  for (size_t stage = 0; stage < std::size(modules); ++stage)
  {
    // An older bake's stage stays at its file's numbers. A stage the pipeline
    // does not run reads nothing, where the file's map still numbers it.
    if (modules[stage] != nullptr && registers[stage] == nullptr)
      continue;
    map.replaceStage(
        registers[stage] != nullptr ? *registers[stage] : none,
        static_cast<BindingMap::Stage>(stage),
        BindingMap::StageRows::perResource);
  }
}

static uint32_t nativeSlot(const BindingMap::Entry& e, BindingMap::Stage stage)
{
  const uint16_t slot = e.backendSlot[static_cast<size_t>(stage)];
  return slot == BindingMap::kAbsent ? BindGroupLayoutEntry::kNativeSlotAbsent
                                     : slot;
}

BindingMap bindingMapForComputeEntry(
    const ShaderModule* module,
    const char* entry)
{
  if (module == nullptr)
    return BindingMap();
  BindingMap map = narrowedToEntry(module, entry);
  map.clampToStage(BindingMap::Stage::CS);
  return map;
}

uint32_t populateBindGroupLayoutEntries(
    BindGroupLayoutEntry* entries,
    uint32_t maxEntries,
    const BindingMap& bm,
    uint32_t groupIndex,
    const uint32_t* dynamicUBOBindings,
    uint32_t dynamicUBOCount)
{
  auto isDynamic = [&](uint32_t binding) -> bool {
    for (uint32_t i = 0; i < dynamicUBOCount; ++i)
      if (dynamicUBOBindings[i] == binding)
        return true;
    return false;
  };
  uint32_t n = 0;
  for (size_t i = 0; i < bm.size(); ++i)
  {
    const BindingMap::Entry& e = bm.at(i);
    if (e.group != groupIndex)
      continue;
    // Keep counting past the buffer so the caller can size up instead
    // of quietly losing bindings.
    const uint32_t index = n++;
    if (index >= maxEntries)
      continue;
    BindGroupLayoutEntry& out = entries[index];
    out.binding = e.binding;
    out.kind = bindingKindFromResource(e.kind);
    // Mirror the shader's declared visibility — narrower than this
    // would be rejected by validateLayoutsAgainstBindingMap.
    uint8_t vis = 0;
    if (e.stageMask & BindingMap::kStageVertex)
      vis |= StageVisibility::kVertex;
    if (e.stageMask & BindingMap::kStageFragment)
      vis |= StageVisibility::kFragment;
    if (e.stageMask & BindingMap::kStageCompute)
      vis |= StageVisibility::kCompute;
    out.visibility.mask = vis;
    out.hasDynamicOffset =
        (out.kind == BindingKind::uniformBuffer && isDynamic(e.binding));
    // Texture reflection — required for validation to accept cube /
    // 3D / array textures that don't match the texture2D default.
    out.textureViewDim = viewDimFromBindingMap(e.textureViewDim);
    out.textureSampleType = sampleTypeFromBindingMap(e.textureSampleType);
    out.textureMultisampled = e.textureMultisampled;
    out.minBindingSize = e.minBindingSize;
    // Pre-resolve native slots from the shader's binding map.
    out.nativeSlotVS = nativeSlot(e, BindingMap::Stage::VS);
    out.nativeSlotFS = nativeSlot(e, BindingMap::Stage::FS);
    // Only for a row no draw stage reads, so every row a draw pipeline
    // binds keeps the bytes scripts already compare.
    out.nativeSlotCS = e.stageMask == BindingMap::kStageCompute
                           ? nativeSlot(e, BindingMap::Stage::CS)
                           : BindGroupLayoutEntry::kNativeSlotAbsent;
  }
  return n;
}

uint32_t populateBindGroupLayoutEntriesFromShader(
    BindGroupLayoutEntry* entries,
    uint32_t maxEntries,
    const ShaderModule* shader,
    uint32_t groupIndex,
    const uint32_t* dynamicUBOBindings,
    uint32_t dynamicUBOCount)
{
  if (shader == nullptr)
    return 0;
  return populateBindGroupLayoutEntries(
      entries,
      maxEntries,
      shader->m_bindingMap,
      groupIndex,
      dynamicUBOBindings,
      dynamicUBOCount);
}

// The baked id cannot see what the module pairings inferred, so each inferred
// binding salts it and layouts that differ only there intern apart.
static constexpr uint64_t kNonFilteringLayoutIdSalt = 0x9e3779b97f4a7c15ull;
static constexpr uint64_t kUnfilterableLayoutIdSalt = 0xc2b2ae3d27d4eb4full;

static uint64_t saltLayoutId(
    uint64_t layoutId,
    const std::vector<uint32_t>& bindings,
    uint64_t salt)
{
  for (uint32_t binding : bindings)
  {
    layoutId = (layoutId ^ (salt + binding)) * 0x100000001b3ull;
  }
  return layoutId;
}

rcp<BindGroupLayout> makeBindGroupLayoutFromBindingMap(
    Context& ctx,
    const BindingMap& bindingMap,
    uint32_t groupIndex,
    const uint32_t* dynamicUBOBindings,
    uint32_t dynamicUBOCount,
    const ShaderModule* vertexPairSource,
    const ShaderModule* fragmentPairSource,
    const char* vertexEntry,
    const char* fragmentEntry)
{
  // Gathered once for both the intern id and the entry flags.
  const std::vector<TextureSamplerPair>*
      vertexPairs = vertexPairSource != nullptr
                        ? &vertexPairSource->samplerPairs(vertexEntry)
                        : nullptr;
  const std::vector<TextureSamplerPair>*
      fragmentPairs = fragmentPairSource != nullptr
                          ? &fragmentPairSource->samplerPairs(fragmentEntry)
                          : nullptr;
  const std::vector<uint32_t> nonFiltering = depthOnlySamplerBindings(
      bindingMap,
      vertexPairs,
      fragmentPairs,
      groupIndex);
  const std::vector<uint32_t> unfilterable = unsampledFloatTextureBindings(
      bindingMap,
      vertexPairs,
      fragmentPairs,
      groupIndex);

  // The baked id never covers dynamic offsets, so those skip interning.
  // A map merged across two modules carries no ids either, so split-stage
  // pipelines build their layouts fresh.
  uint64_t layoutId = dynamicUBOCount == 0
                          ? bindingMap.layoutIdForGroup(groupIndex)
                          : BindingMap::kNoLayoutId;
  if (layoutId != BindingMap::kNoLayoutId)
  {
    layoutId = saltLayoutId(layoutId, nonFiltering, kNonFilteringLayoutIdSalt);
    layoutId = saltLayoutId(layoutId, unfilterable, kUnfilterableLayoutIdSalt);
  }
  if (layoutId != BindingMap::kNoLayoutId)
  {
    if (rcp<BindGroupLayout> hit = ctx.findInternedBindGroupLayout(layoutId))
      return hit;
  }

  static constexpr uint32_t kInlineEntries = 16;
  BindGroupLayoutEntry inlineEntries[kInlineEntries]{};
  const uint32_t n = populateBindGroupLayoutEntries(
      inlineEntries,
      kInlineEntries,
      bindingMap,
      groupIndex,
      dynamicUBOBindings,
      dynamicUBOCount);

  // Wide groups spill to the heap. Layout creation is setup-time, so the
  // second walk is not worth a cap.
  std::vector<BindGroupLayoutEntry> spilled;
  BindGroupLayoutEntry* entries = inlineEntries;
  if (n > kInlineEntries)
  {
    spilled.resize(n);
    populateBindGroupLayoutEntries(
        spilled.data(),
        n,
        bindingMap,
        groupIndex,
        dynamicUBOBindings,
        dynamicUBOCount);
    entries = spilled.data();
  }

  auto flagged = [](const std::vector<uint32_t>& bindings, uint32_t b) {
    return std::find(bindings.begin(), bindings.end(), b) != bindings.end();
  };
  for (uint32_t i = 0; i < n; ++i)
  {
    BindGroupLayoutEntry& e = entries[i];
    e.samplerNonFiltering = e.kind == BindingKind::sampler &&
                            flagged(nonFiltering, e.binding);
    if (e.kind == BindingKind::sampledTexture &&
        flagged(unfilterable, e.binding))
      e.textureSampleType = BindGroupLayoutEntry::SampleType::floatUnfilterable;
  }

  BindGroupLayoutDesc desc;
  desc.groupIndex = groupIndex;
  desc.entries = entries;
  desc.entryCount = n;
  rcp<BindGroupLayout> layout = ctx.makeBindGroupLayout(desc);
  if (layout != nullptr && layoutId != BindingMap::kNoLayoutId)
    ctx.internBindGroupLayout(layoutId, layout);
  return layout;
}

rcp<BindGroupLayout> makeBindGroupLayoutFromShader(
    Context& ctx,
    const ShaderModule* shader,
    uint32_t groupIndex,
    const uint32_t* dynamicUBOBindings,
    uint32_t dynamicUBOCount,
    const ShaderModule* fragment)
{
  // Checked per file: merging the stages collapses the second file's entries.
  for (const ShaderModule* module : {shader, fragment})
  {
    if (module == nullptr || !module->entryRowsKnown())
      continue;
    if (const BindingMap::Entry*
            differs = module->m_bindingMap.sharedBindingConflict(groupIndex))
    {
      ctx.setLastError(
          "@group(%u) @binding(%u): the shader declares different "
          "resources here, so one layout cannot hold both; use each "
          "pipeline's own getBindGroupLayout",
          differs->group,
          differs->binding);
      return nullptr;
    }
  }
  BindingMap map = bindingMapForStages(shader, fragment);
  // Only the first file's entries can still share a binding. A bake without
  // rows is left as it was.
  const ShaderModule* first = shader != nullptr ? shader : fragment;
  if (first != nullptr && first->entryRowsKnown())
    map.foldSharedBindings();
  return makeBindGroupLayoutFromBindingMap(
      ctx,
      map,
      groupIndex,
      dynamicUBOBindings,
      dynamicUBOCount,
      shader,
      fragment);
}

static bool isStorageBufferKind(BindingKind kind)
{
  return kind == BindingKind::storageBufferRO ||
         kind == BindingKind::storageBufferRW;
}

// Map ore::BindingKind (public layout API) ↔ ore::ResourceKind (binding-map
// internal). Kept private to this TU.
static bool kindsMatch(BindingKind layoutKind, ResourceKind shaderKind)
{
  switch (layoutKind)
  {
    case BindingKind::uniformBuffer:
      return shaderKind == ResourceKind::UniformBuffer;
    case BindingKind::storageBufferRO:
      return shaderKind == ResourceKind::StorageBufferRO;
    case BindingKind::storageBufferRW:
      return shaderKind == ResourceKind::StorageBufferRW;
    case BindingKind::sampledTexture:
      return shaderKind == ResourceKind::SampledTexture;
    case BindingKind::storageTexture:
      return shaderKind == ResourceKind::StorageTexture;
    case BindingKind::sampler:
      // Sampler / ComparisonSampler are interchangeable on the
      // bind-API side — matches the BindingMap::lookup collapse
      // (ore_binding_map.hpp:201-208). Layout is allowed to declare
      // either; runtime treats them as one bind-time category.
      return shaderKind == ResourceKind::Sampler ||
             shaderKind == ResourceKind::ComparisonSampler;
    case BindingKind::comparisonSampler:
      return shaderKind == ResourceKind::Sampler ||
             shaderKind == ResourceKind::ComparisonSampler;
  }
  return false;
}

static const char* kindName(BindingKind k)
{
  switch (k)
  {
    case BindingKind::uniformBuffer:
      return "uniformBuffer";
    case BindingKind::storageBufferRO:
      return "storageBufferRO";
    case BindingKind::storageBufferRW:
      return "storageBufferRW";
    case BindingKind::sampledTexture:
      return "sampledTexture";
    case BindingKind::storageTexture:
      return "storageTexture";
    case BindingKind::sampler:
      return "sampler";
    case BindingKind::comparisonSampler:
      return "comparisonSampler";
  }
  return "?";
}

static const char* shaderKindName(ResourceKind k)
{
  switch (k)
  {
    case ResourceKind::UniformBuffer:
      return "uniformBuffer";
    case ResourceKind::StorageBufferRO:
      return "storageBufferRO";
    case ResourceKind::StorageBufferRW:
      return "storageBufferRW";
    case ResourceKind::SampledTexture:
      return "sampledTexture";
    case ResourceKind::StorageTexture:
      return "storageTexture";
    case ResourceKind::Sampler:
      return "sampler";
    case ResourceKind::ComparisonSampler:
      return "comparisonSampler";
  }
  return "?";
}

static std::string bindingTag(uint32_t group, uint32_t binding)
{
  return "@group(" + std::to_string(group) + ") @binding(" +
         std::to_string(binding) + ")";
}

// A device reads no defined value from an integer texture through a float
// declaration, or from a float one through an integer declaration.
static bool integerSampleTypesAgree(
    const BindingMap::Entry& shaderEntry,
    const BindGroupLayoutEntry& layoutEntry,
    std::string* outError)
{
  if (layoutEntry.kind != BindingKind::sampledTexture ||
      shaderEntry.textureSampleType == TextureSampleType::Undefined)
    return true;
  const BindGroupLayoutEntry::SampleType declared = sampleTypeFromBindingMap(
      shaderEntry.textureSampleType);
  if (declared == layoutEntry.textureSampleType ||
      !(isIntegerSampleType(declared) ||
        isIntegerSampleType(layoutEntry.textureSampleType)))
    return true;
  if (outError != nullptr)
  {
    *outError = bindingTag(shaderEntry.group, shaderEntry.binding) +
                ": layout declares a " +
                sampleTypeName(layoutEntry.textureSampleType) +
                " texture but shader declares a " + sampleTypeName(declared) +
                " one";
  }
  return false;
}

// No view is both, so one of the two would read what the other bound.
static bool sampleCountsAgree(
    const BindingMap::Entry& shaderEntry,
    const BindGroupLayoutEntry& layoutEntry,
    std::string* outError)
{
  if ((layoutEntry.kind != BindingKind::sampledTexture &&
       layoutEntry.kind != BindingKind::storageTexture) ||
      shaderEntry.textureViewDim == TextureViewDim::Undefined ||
      layoutEntry.textureMultisampled == shaderEntry.textureMultisampled)
    return true;
  if (outError != nullptr)
  {
    *outError = bindingTag(shaderEntry.group, shaderEntry.binding) +
                (shaderEntry.textureMultisampled
                     ? ": shader declares a multisampled texture but layout "
                       "declares a single sampled one"
                     : ": layout declares a multisampled texture but shader "
                       "declares a single sampled one");
  }
  return false;
}

// What a layout says of an integer, a multisampled or a storage texture is
// what the shader says of it.
static bool texturesAgree(
    const BindingMap::Entry& shaderEntry,
    const BindGroupLayoutEntry& layoutEntry,
    std::string* outError)
{
  if (!integerSampleTypesAgree(shaderEntry, layoutEntry, outError))
    return false;
  const bool layoutStores = layoutEntry.kind == BindingKind::storageTexture;
  const bool shaderStores = shaderEntry.kind == ResourceKind::StorageTexture;
  if (layoutStores == shaderStores &&
      (!layoutStores ||
       layoutEntry.minBindingSize == shaderEntry.minBindingSize))
    return sampleCountsAgree(shaderEntry, layoutEntry, outError);
  if (outError != nullptr)
  {
    const std::string tag = bindingTag(shaderEntry.group, shaderEntry.binding);
    *outError = layoutStores == shaderStores
                    ? tag + ": layout declares a storage texture of another "
                            "format or access than the shader's"
                    : tag + ": layout declares " + kindName(layoutEntry.kind) +
                          " but shader declares " +
                          shaderKindName(shaderEntry.kind);
  }
  return false;
}

bool validateTextureLayouts(const PipelineDesc& desc, std::string* outError)
{
  if (desc.vertexModule == nullptr || desc.bindGroupLayouts == nullptr)
    return true;
  const BindingMap map = bindingMapForEntries(
      desc.vertexModule,
      desc.vertexEntryPoint,
      desc.fragmentModule,
      desc.fragmentEntryPoint);
  for (size_t i = 0; i < map.size(); ++i)
  {
    const BindingMap::Entry& shaderEntry = map.at(i);
    const BindGroupLayout*
        layout = shaderEntry.group < desc.bindGroupLayoutCount
                     ? desc.bindGroupLayouts[shaderEntry.group]
                     : nullptr;
    const BindGroupLayoutEntry* layoutEntry = layout != nullptr
                                                  ? layout->findEntry(
                                                        shaderEntry.binding)
                                                  : nullptr;
    if (layoutEntry != nullptr &&
        !texturesAgree(shaderEntry, *layoutEntry, outError))
      return false;
  }
  return true;
}

bool validateLayoutsAgainstBindingMap(
    const BindingMap& bindingMap,
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    std::string* outError)
{
  auto fail = [&](const std::string& msg) {
    if (outError != nullptr)
    {
      *outError = msg;
    }
    return false;
  };

  // Every binding the shader references must have a corresponding layout
  // entry. Unused layout entries (declared but not referenced by the shader)
  // are allowed — Dawn permits this and it lets pipelines reuse a more
  // permissive layout than the shader strictly needs.
  for (size_t i = 0; i < bindingMap.size(); ++i)
  {
    const BindingMap::Entry& shaderEntry = bindingMap.at(i);
    const uint32_t group = shaderEntry.group;
    const uint32_t binding = shaderEntry.binding;

    if (group >= layoutCount || layouts == nullptr || layouts[group] == nullptr)
    {
      return fail(
          bindingTag(group, binding) + ": shader declares " +
          shaderKindName(shaderEntry.kind) +
          " but PipelineDesc::bindGroupLayouts has no entry for "
          "group " +
          std::to_string(group));
    }

    const BindGroupLayout* layout = layouts[group];
    if (layout->groupIndex() != group)
    {
      return fail(
          "PipelineDesc::bindGroupLayouts[" + std::to_string(group) +
          "]->groupIndex == " + std::to_string(layout->groupIndex()) +
          ", expected " + std::to_string(group) +
          " (positional index must match layout's groupIndex)");
    }

    const BindGroupLayoutEntry* layoutEntry = layout->findEntry(binding);
    if (layoutEntry == nullptr)
    {
      return fail(
          bindingTag(group, binding) +
          ": layout has no entry for this binding (shader "
          "expects " +
          shaderKindName(shaderEntry.kind) + ")");
    }

    if (!kindsMatch(layoutEntry->kind, shaderEntry.kind))
    {
      return fail(
          bindingTag(group, binding) + ": layout declares " +
          kindName(layoutEntry->kind) + " but shader declares " +
          shaderKindName(shaderEntry.kind));
    }

    // Visibility narrower than the shader's stageMask is rejected.
    // Layout broader than shader is fine (allowed by WebGPU spec).
    const uint8_t hidden = shaderEntry.stageMask &
                           ~layoutEntry->visibility.mask;
    if (hidden != 0)
    {
      const char* stage = hidden & BindingMap::kStageVertex     ? "vertex"
                          : hidden & BindingMap::kStageFragment ? "fragment"
                                                                : "compute";
      return fail(
          bindingTag(group, binding) +
          ": the layout hides this binding from the " + stage +
          " stage, which reads it; build the layout from a shader that reads "
          "it there, or use the pipeline's own getBindGroupLayout");
    }

    // A bind is held to the layout's minimum, so one under the shader's
    // would let a storage buffer through that the shader reads past.
    if (isStorageBufferKind(layoutEntry->kind) &&
        layoutEntry->minBindingSize < shaderEntry.minBindingSize)
    {
      return fail(
          bindingTag(group, binding) + ": layout's minBindingSize " +
          std::to_string(layoutEntry->minBindingSize) + " is under the " +
          std::to_string(shaderEntry.minBindingSize) +
          " bytes the shader's storage buffer needs");
    }

    if (!texturesAgree(shaderEntry, *layoutEntry, outError))
      return false;

    // Texture dimension/sampleType compatibility (texture kinds only).
    if (layoutEntry->kind == BindingKind::sampledTexture ||
        layoutEntry->kind == BindingKind::storageTexture)
    {
      // Map TextureViewDim (binding-map) ↔ TextureViewDimension
      // (public layout API). The binding-map enum has D1/D2/D2Array/
      // Cube/CubeArray/D3; the public enum has texture2D/cube/
      // texture3D/array2D/cubeArray.
      auto dimsMatch = [](TextureViewDimension a, TextureViewDim b) {
        switch (a)
        {
          case TextureViewDimension::texture2D:
            return b == TextureViewDim::D2;
          case TextureViewDimension::cube:
            return b == TextureViewDim::Cube;
          case TextureViewDimension::texture3D:
            return b == TextureViewDim::D3;
          case TextureViewDimension::array2D:
            return b == TextureViewDim::D2Array;
          case TextureViewDimension::cubeArray:
            return b == TextureViewDim::CubeArray;
        }
        return false;
      };

      // Shader's textureViewDim is Undefined for non-texture kinds
      // and may also be Undefined for textures the shader compiler
      // didn't reflect a dim for. Skip the check when shader side
      // is Undefined.
      if (shaderEntry.textureViewDim != TextureViewDim::Undefined &&
          !dimsMatch(layoutEntry->textureViewDim, shaderEntry.textureViewDim))
      {
        return fail(
            bindingTag(group, binding) + ": texture view dimension mismatch");
      }
    }
  }
  return true;
}

static std::string slotMismatch(
    const BindingMap::Entry& e,
    uint32_t layoutSlot,
    uint16_t shaderSlot)
{
  return bindingTag(e.group, e.binding) +
         ": the layout binds it at native slot " + std::to_string(layoutSlot) +
         " but this pipeline's shader reads it from slot " +
         std::to_string(shaderSlot) +
         ". The layout was built from a shader that numbers its slots "
         "differently; build it from this pipeline's own shader";
}

bool validateLayoutSlots(
    const BindingMap& bindingMap,
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    std::string* outError)
{
  constexpr uint32_t kAbsent = BindGroupLayoutEntry::kNativeSlotAbsent;
  for (size_t i = 0; i < bindingMap.size(); ++i)
  {
    const BindingMap::Entry& e = bindingMap.at(i);
    if (e.group >= layoutCount || layouts[e.group] == nullptr)
      continue;
    const BindGroupLayoutEntry* le = layouts[e.group]->findEntry(e.binding);
    if (le == nullptr)
      continue;
    const uint32_t layoutSlots[] = {le->nativeSlotVS, le->nativeSlotFS};
    for (size_t stage = 0; stage < 2; ++stage)
    {
      const uint16_t shaderSlot = e.backendSlot[stage];
      const uint32_t layoutSlot = layoutSlots[stage];
      // A layout without slots falls back to the binding or is refused at
      // makeBindGroup, so only a slot it names can disagree.
      if (shaderSlot == BindingMap::kAbsent || layoutSlot == kAbsent ||
          layoutSlot == shaderSlot)
        continue;
      if (outError != nullptr)
        *outError = slotMismatch(e, layoutSlot, shaderSlot);
      return false;
    }
  }
  return true;
}

// False with `outError` set where the register `slot` is not below `limit`,
// how many of its kind a shader can bind on `backend`.
static bool validateRegisterLimit(
    uint32_t group,
    uint32_t binding,
    uint32_t slot,
    uint32_t limit,
    const char* backend,
    std::string* outError)
{
  // Registers count across a shader's groups, and read only storage
  // buffers share the textures'.
  if (slot < limit)
    return true;
  if (outError != nullptr)
  {
    *outError = bindingTag(group, binding) + " is register " +
                std::to_string(slot) + ", past the " + std::to_string(limit) +
                " of a kind a shader can bind on " + backend;
  }
  return false;
}

uint32_t hlslRegisterLimit(const BindingMap::Entry& entry)
{
  constexpr uint32_t kSamplers = 16;
  constexpr uint32_t kShaderResources = 128;
  constexpr uint32_t kUnorderedAccess = 64;
  switch (entry.kind)
  {
    case ResourceKind::UniformBuffer:
      return kHlslDrawBaseRegister;
    case ResourceKind::Sampler:
    case ResourceKind::ComparisonSampler:
      return kSamplers;
    case ResourceKind::SampledTexture:
    case ResourceKind::StorageBufferRO:
      return kShaderResources;
    case ResourceKind::StorageBufferRW:
      return kUnorderedAccess;
    case ResourceKind::StorageTexture:
      return storageTextureStores(entry.minBindingSize) ? kUnorderedAccess
                                                        : kShaderResources;
  }
  RIVE_UNREACHABLE();
}

bool validateRegisterLimits(
    const BindingMap& map,
    uint32_t (*limitOf)(const BindingMap::Entry&),
    const char* backend,
    std::string* outError)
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
                                             limitOf(entry),
                                             backend,
                                             outError))
      {
        return false;
      }
    }
  }
  return true;
}

bool validateGLBindingPoints(
    const BindingMap& map,
    const GLBindingPoints& points,
    uint8_t stageMask,
    std::string* outError)
{
  for (size_t i = 0; i < map.size(); ++i)
  {
    const BindingMap::Entry& entry = map.at(i);
    uint32_t limit = 0;
    const char* what = nullptr;
    switch (entry.kind)
    {
      case ResourceKind::UniformBuffer:
        limit = points.uniformBuffers;
        what = "uniform buffer binding points";
        break;
      case ResourceKind::StorageBufferRO:
      case ResourceKind::StorageBufferRW:
        limit = points.storageBuffers;
        what = "storage buffer binding points";
        break;
      case ResourceKind::SampledTexture:
        limit = points.textureUnits;
        what = "texture units";
        break;
      case ResourceKind::StorageTexture:
        limit = points.imageUnits;
        what = "image units";
        break;
      // A sampler binds on its texture's unit.
      case ResourceKind::Sampler:
      case ResourceKind::ComparisonSampler:
        continue;
    }
    // A context without storage refuses the resource, so nothing binds.
    if (limit == 0)
      continue;
    for (size_t stage = 0; stage < std::size(entry.backendSlot); ++stage)
    {
      const uint16_t slot = entry.backendSlot[stage];
      if ((stageMask & (1u << stage)) == 0 || slot == BindingMap::kAbsent ||
          slot < limit)
        continue;
      if (outError != nullptr)
      {
        *outError = bindingTag(entry.group, entry.binding) + " is on slot " +
                    std::to_string(slot) + ", past the " +
                    std::to_string(limit) + " " + what + " this GL context has";
      }
      return false;
    }
  }
  return true;
}

SlotSpace slotSpace(BindingKind kind)
{
  switch (kind)
  {
    case BindingKind::uniformBuffer:
    case BindingKind::storageBufferRO:
    case BindingKind::storageBufferRW:
      return SlotSpace::buffer;
    case BindingKind::sampledTexture:
    case BindingKind::storageTexture:
      return SlotSpace::texture;
    case BindingKind::sampler:
    case BindingKind::comparisonSampler:
      return SlotSpace::sampler;
  }
  return SlotSpace::none;
}

SlotSpace slotSpace(ResourceKind kind)
{
  return slotSpace(bindingKindFromResource(kind));
}

namespace
{
struct SlotUse
{
  uint32_t group;
  uint32_t binding;
  BindingKind kind;
  uint32_t vs;
  uint32_t fs;
};

// The namespace `use` draws its slot from.
uint32_t slotNamespace(const SlotUse& use, NativeSlotScope scope)
{
  switch (scope)
  {
    case NativeSlotScope::perGroup:
      return use.group;
    default:
      return static_cast<uint32_t>(slotSpace(use.kind));
  }
}

// A GL program numbers its own uniform buffers and texture units after link,
// so there only storage keeps the number its file baked.
bool keepsFileSlot(const SlotUse& use, NativeSlotScope scope)
{
  return scope != NativeSlotScope::perKind || isStorageBufferKind(use.kind) ||
         use.kind == BindingKind::storageTexture;
}

bool checkSplitStageUses(
    const std::vector<SlotUse>& uses,
    NativeSlotScope scope,
    std::string* outError)
{
  struct Claim
  {
    uint32_t scopeKey;
    uint32_t slot;
    uint8_t group;
    uint8_t binding;
  };
  std::vector<Claim> claimed;
  constexpr uint32_t kAbsent = BindGroupLayoutEntry::kNativeSlotAbsent;

  for (const SlotUse& use : uses)
  {
    if (!keepsFileSlot(use, scope))
      continue;
    // A binding both stages read, numbered differently by each file.
    // Only one number survives, so the other stage's compiled source reads
    // whatever sits at the number it baked.
    if (use.vs != kAbsent && use.fs != kAbsent && use.vs != use.fs)
    {
      if (outError != nullptr)
        *outError = bindingTag(use.group, use.binding) +
                    ": the vertex module put it on native slot " +
                    std::to_string(use.vs) + " and the fragment module on " +
                    std::to_string(use.fs) +
                    ", and this backend shares one slot namespace between the "
                    "stages. Declare the same bindings in both files, or "
                    "compile both stages from one shader";
      return false;
    }
    // Stage-sharing backends bind with the vertex slot when there is one.
    const uint32_t slot = use.vs != kAbsent ? use.vs : use.fs;
    if (slot == kAbsent)
      continue;
    const uint32_t scopeKey = slotNamespace(use, scope);
    for (const Claim& c : claimed)
    {
      if (c.scopeKey != scopeKey || c.slot != slot)
        continue;
      if (outError != nullptr)
        *outError = bindingTag(use.group, use.binding) + " and " +
                    bindingTag(c.group, c.binding) +
                    " both land on native slot " + std::to_string(slot) +
                    ": the vertex and fragment modules were compiled apart, "
                    "and this backend shares one slot namespace between them. "
                    "Declare the same bindings in both, or compile both stages "
                    "from one shader";
      return false;
    }
    claimed.push_back(
        {scopeKey,
         slot,
         static_cast<uint8_t>(use.group),
         static_cast<uint8_t>(use.binding)});
  }
  return true;
}
} // namespace

bool validateSplitStageSlots(
    bool stagesCompiledApart,
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    NativeSlotScope scope,
    std::string* outError)
{
  if (!stagesCompiledApart || scope == NativeSlotScope::perStage)
    return true;
  // The layouts, not the pipeline's map, since backends binding layout slots
  // bind every entry they list.
  std::vector<SlotUse> uses;
  for (uint32_t l = 0; l < layoutCount; ++l)
  {
    if (layouts[l] == nullptr)
      continue;
    for (const BindGroupLayoutEntry& e : layouts[l]->entries())
    {
      uses.push_back(
          {layouts[l]->groupIndex(),
           e.binding,
           e.kind,
           e.nativeSlotVS,
           e.nativeSlotFS});
    }
  }
  return checkSplitStageUses(uses, scope, outError);
}

bool validateSplitStageSlots(
    bool stagesCompiledApart,
    const BindingMap& mergedMap,
    NativeSlotScope scope,
    std::string* outError)
{
  if (!stagesCompiledApart || scope == NativeSlotScope::perStage)
    return true;
  auto widen = [](uint16_t slot) -> uint32_t {
    return slot == BindingMap::kAbsent ? BindGroupLayoutEntry::kNativeSlotAbsent
                                       : slot;
  };
  std::vector<SlotUse> uses;
  uses.reserve(mergedMap.size());
  for (size_t i = 0; i < mergedMap.size(); ++i)
  {
    const BindingMap::Entry& e = mergedMap.at(i);
    uses.push_back(
        {e.group,
         e.binding,
         bindingKindFromResource(e.kind),
         widen(e.backendSlot[static_cast<size_t>(BindingMap::Stage::VS)]),
         widen(e.backendSlot[static_cast<size_t>(BindingMap::Stage::FS)])});
  }
  return checkSplitStageUses(uses, scope, outError);
}

bool validateColorRequiresFragment(
    uint32_t colorCount,
    bool hasFragmentModule,
    std::string* outError)
{
  if (colorCount > 0 && !hasFragmentModule)
  {
    if (outError != nullptr)
      *outError = "pipeline declares color outputs but has no fragment "
                  "shader; supply `fragment`, or omit `colorTargets` "
                  "for a depth-only pipeline";
    return false;
  }
  return true;
}

bool validateStagesAgree(
    const BindingMap& vertexMap,
    const BindingMap& fragmentMap,
    std::string* outError)
{
  auto fail = [&](const BindingMap::Entry& e, const char* what) {
    if (outError != nullptr)
      *outError =
          bindingTag(e.group, e.binding) +
          ": the vertex and fragment files declare it with a different " +
          what +
          ". A pipeline carries one declaration per binding, so the "
          "stage that loses reads what the other one bound";
    return false;
  };

  for (size_t f = 0; f < fragmentMap.size(); ++f)
  {
    const BindingMap::Entry& fs = fragmentMap.at(f);
    for (size_t v = 0; v < vertexMap.size(); ++v)
    {
      const BindingMap::Entry& vs = vertexMap.at(v);
      if (vs.group != fs.group || vs.binding != fs.binding)
        continue;
      // Sampler and comparison sampler are one category to every
      // caller, matching `BindingMap::lookup`.
      const bool bothSamplers = (vs.kind == ResourceKind::Sampler ||
                                 vs.kind == ResourceKind::ComparisonSampler) &&
                                (fs.kind == ResourceKind::Sampler ||
                                 fs.kind == ResourceKind::ComparisonSampler);
      if (vs.kind != fs.kind && !bothSamplers)
        return fail(fs, "kind");
      if (vs.textureViewDim != TextureViewDim::Undefined &&
          fs.textureViewDim != TextureViewDim::Undefined &&
          vs.textureViewDim != fs.textureViewDim)
      {
        return fail(fs, "texture dimension");
      }
      if (vs.textureSampleType != TextureSampleType::Undefined &&
          fs.textureSampleType != TextureSampleType::Undefined &&
          vs.textureSampleType != fs.textureSampleType)
      {
        return fail(fs, "texture sample type");
      }
      if (vs.textureViewDim != TextureViewDim::Undefined &&
          fs.textureViewDim != TextureViewDim::Undefined &&
          vs.textureMultisampled != fs.textureMultisampled)
      {
        return fail(fs, "texture sample count");
      }
      if (vs.minBindingSize != 0 && fs.minBindingSize != 0 &&
          vs.minBindingSize != fs.minBindingSize)
      {
        return fail(fs, "uniform block size");
      }
      break;
    }
  }
  return true;
}

enum StageLimit : uint32_t
{
  kUniformBuffers,
  kStorageBuffers,
  kSampledTextures,
  kStorageTextures,
  kSamplers,
  kStageLimitCount,
};

static StageLimit stageLimitOf(BindingKind kind)
{
  switch (kind)
  {
    case BindingKind::uniformBuffer:
      return kUniformBuffers;
    case BindingKind::storageBufferRO:
    case BindingKind::storageBufferRW:
      return kStorageBuffers;
    case BindingKind::sampledTexture:
      return kSampledTextures;
    case BindingKind::storageTexture:
      return kStorageTextures;
    case BindingKind::sampler:
    case BindingKind::comparisonSampler:
      return kSamplers;
  }
  return kUniformBuffers;
}

static void countStageBindings(
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    uint8_t stage,
    uint32_t counts[kStageLimitCount])
{
  for (uint32_t g = 0; g < layoutCount && layouts != nullptr; ++g)
  {
    if (layouts[g] == nullptr)
      continue;
    for (const BindGroupLayoutEntry& e : layouts[g]->entries())
    {
      if (e.visibility.mask & stage)
        counts[stageLimitOf(e.kind)]++;
    }
  }
}

bool validateStageLimits(
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    std::string* outError)
{
  struct Limit
  {
    const char* what;
    uint32_t max;
  };
  static constexpr Limit kLimits[kStageLimitCount] = {
      {"uniform buffers", 12},
      {"storage buffers", 8},
      {"sampled textures", 16},
      {"storage textures", 4},
      {"samplers", 16},
  };
  constexpr uint32_t kMaxDynamicUniformBuffers = 8;
  char message[192];
  auto fail = [&]() {
    if (outError != nullptr)
      *outError = message;
    return false;
  };

  uint32_t dynamicUniformBuffers = 0;
  for (uint32_t g = 0; g < layoutCount && layouts != nullptr; ++g)
  {
    if (layouts[g] == nullptr)
      continue;
    for (const BindGroupLayoutEntry& e : layouts[g]->entries())
    {
      dynamicUniformBuffers += e.hasDynamicOffset ? 1 : 0;
      // Vulkan and D3D11 have no such write on every device either.
      const bool written = e.kind == BindingKind::storageBufferRW ||
                           (e.kind == BindingKind::storageTexture &&
                            storageTextureStores(e.minBindingSize));
      if (written && (e.visibility.mask & StageVisibility::kVertex) != 0)
      {
        snprintf(
            message,
            sizeof(message),
            "@group(%u) @binding(%u): a %s cannot be visible to the vertex "
            "stage",
            g,
            e.binding,
            e.kind == BindingKind::storageTexture
                ? "storage texture that is stored to"
                : "read_write storage buffer");
        return fail();
      }
    }
  }
  if (dynamicUniformBuffers > kMaxDynamicUniformBuffers)
  {
    snprintf(
        message,
        sizeof(message),
        "the layouts declare %u dynamic uniform buffers, and WebGPU "
        "allows %u per pipeline",
        dynamicUniformBuffers,
        kMaxDynamicUniformBuffers);
    return fail();
  }

  static constexpr std::pair<uint8_t, const char*> kStages[] = {
      {StageVisibility::kVertex, "vertex"},
      {StageVisibility::kFragment, "fragment"},
      {StageVisibility::kCompute, "compute"}};
  for (const auto& [stage, stageName] : kStages)
  {
    uint32_t counts[kStageLimitCount] = {};
    countStageBindings(layouts, layoutCount, stage, counts);
    for (size_t i = 0; i < std::size(kLimits); ++i)
    {
      if (counts[i] <= kLimits[i].max)
        continue;
      snprintf(
          message,
          sizeof(message),
          "the layouts give the %s stage %u %s, and WebGPU allows "
          "%u per stage",
          stageName,
          counts[i],
          kLimits[i].what,
          kLimits[i].max);
      return fail();
    }
  }
  return true;
}

std::vector<TextureSamplerPair> pipelineSamplerPairs(const PipelineDesc& desc)
{
  std::vector<TextureSamplerPair> pairs;
  const std::pair<const ShaderModule*, const char*> stages[] = {
      {desc.vertexModule, desc.vertexEntryPoint},
      {desc.fragmentModule, desc.fragmentEntryPoint}};
  for (const auto& [module, entry] : stages)
  {
    if (module == nullptr)
      continue;
    const std::vector<TextureSamplerPair>& stagePairs = module->samplerPairs(
        entry);
    pairs.insert(pairs.end(), stagePairs.begin(), stagePairs.end());
  }
  return pairs;
}

// Only a layout derived elsewhere can trip this: a texture its source never
// samples is unfilterable, and WebGPU refuses one sampled with filtering.
static bool validateUnfilterableSampling(
    const PipelineDesc& desc,
    std::string* outError)
{
  auto entryFor = [&](uint32_t group,
                      uint32_t binding) -> const BindGroupLayoutEntry* {
    if (desc.bindGroupLayouts == nullptr ||
        group >= desc.bindGroupLayoutCount ||
        desc.bindGroupLayouts[group] == nullptr)
      return nullptr;
    return desc.bindGroupLayouts[group]->findEntry(binding);
  };
  for (const TextureSamplerPair& p : pipelineSamplerPairs(desc))
  {
    const BindGroupLayoutEntry* tex = entryFor(
        p.textureGroup,
        p.textureBinding);
    const BindGroupLayoutEntry* sampler = entryFor(
        p.samplerGroup,
        p.samplerBinding);
    if (tex == nullptr || sampler == nullptr ||
        sampler->kind != BindingKind::sampler || sampler->samplerNonFiltering ||
        tex->textureSampleType !=
            BindGroupLayoutEntry::SampleType::floatUnfilterable)
      continue;
    char message[224];
    snprintf(
        message,
        sizeof(message),
        "@group(%u) @binding(%u): the layout declares this "
        "texture unfilterable, but the shader samples it with "
        "filtering sampler @binding(%u), which WebGPU refuses; "
        "derive the layout from this pipeline's entry points",
        p.textureGroup,
        p.textureBinding,
        p.samplerBinding);
    if (outError != nullptr)
      *outError = message;
    return false;
  }
  return true;
}

// Channels of an integer format, none for any other.
static uint32_t integerFormatChannels(TextureFormat format)
{
  switch (format)
  {
    case TextureFormat::r32uint:
      return 1;
    case TextureFormat::rg32uint:
      return 2;
    case TextureFormat::rgba8uint:
      return 4;
    default:
      return 0;
  }
}

bool validateColorTargets(const PipelineDesc& desc, std::string* outError)
{
  const RstbFragmentOutputs* outputs = desc.fragmentModule != nullptr
                                           ? desc.fragmentModule
                                                 ->fragmentOutputs(
                                                     desc.fragmentEntryPoint)
                                           : nullptr;
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const ColorTargetState& target = desc.colorTargets[i];
    // A bake records what an entry point writes only where one of its file
    // writes an integer.
    const FragmentOutputKind kind = outputs != nullptr
                                        ? outputs->kind(i)
                                        : FragmentOutputKind::floating;
    const uint32_t channels = integerFormatChannels(target.format);
    // WebGPU takes no output for a target whose write mask is none, which
    // only a baked record of the entry point can tell from a float one.
    const bool leftAlone = outputs != nullptr &&
                           kind == FragmentOutputKind::none &&
                           target.writeMask == ColorWriteMask::none;
    const char* refusal = nullptr;
    if (channels == 0)
    {
      if (kind == FragmentOutputKind::sint || kind == FragmentOutputKind::uint)
        refusal = "the fragment entry point writes an integer to a format "
                  "that is not one";
    }
    else if (target.blendEnabled)
      refusal = "an integer format takes no blending";
    else if (desc.sampleCount > 1)
      refusal = "an integer format takes no multisampling";
    else if (!leftAlone && kind != FragmentOutputKind::uint)
      refusal = "an unsigned integer format takes a u32 output from the "
                "fragment entry point";
    else if (!leftAlone && outputs->components(i) < channels)
      refusal = "the fragment output has fewer components than the format";
    if (refusal == nullptr)
      continue;
    char message[128];
    snprintf(message, sizeof(message), "color target %u: %s", i, refusal);
    if (outError != nullptr)
      *outError = message;
    return false;
  }
  return true;
}

// `map` with each stage holding only what the pipeline's own entry point
// reads, as WebGPU holds a layout's visibility to that and not to the file's.
static BindingMap readByEntries(const PipelineDesc& desc, BindingMap map)
{
  const std::pair<const ShaderModule*, const char*> stages[] = {
      {desc.vertexModule, desc.vertexEntryPoint},
      {desc.fragmentModule, desc.fragmentEntryPoint},
      {nullptr, nullptr}};
  for (size_t stage = 0; stage < std::size(stages); ++stage)
  {
    const auto& [module, entry] = stages[stage];
    map.replaceStage(
        module != nullptr ? narrowedToEntry(module, entry) : BindingMap(),
        static_cast<BindingMap::Stage>(stage),
        BindingMap::StageRows::perResource);
  }
  return map;
}

bool validatePipelineLayouts(
    const PipelineDesc& desc,
    const BindingMap& map,
    std::string* outError)
{
  const bool entriesKnown = entryUseKnown(
      desc.vertexModule,
      desc.vertexEntryPoint,
      desc.fragmentModule,
      desc.fragmentEntryPoint);
  return validateLayoutsAgainstBindingMap(
      entriesKnown ? readByEntries(desc, map) : map,
      desc.bindGroupLayouts,
      desc.bindGroupLayoutCount,
      outError);
}

bool validatePipelineDesc(
    const PipelineDesc& desc,
    const BindingMap& mergedMap,
    NativeSlotScope scope,
    LayoutSlots layoutSlots,
    std::string* outError)
{
  const bool stagesCompiledApart = !stagesFromOneFile(
      desc.vertexModule,
      desc.fragmentModule);
  // Ahead of the layout check: a disagreement here means the merged map
  // itself is wrong, and a layout complaint would only describe the
  // symptom.
  if (stagesCompiledApart &&
      !validateStagesAgree(
          narrowedToEntry(desc.vertexModule, desc.vertexEntryPoint),
          narrowedToEntry(desc.fragmentModule, desc.fragmentEntryPoint),
          outError))
  {
    return false;
  }
  return validatePipelineLayouts(desc, mergedMap, outError) &&
         (layoutSlots == LayoutSlots::ignored || validateLayoutSlots(
                                                     mergedMap,
                                                     desc.bindGroupLayouts,
                                                     desc.bindGroupLayoutCount,
                                                     outError)) &&
         validateStageLimits(
             desc.bindGroupLayouts,
             desc.bindGroupLayoutCount,
             outError) &&
         validateUnfilterableSampling(desc, outError) &&
         validateColorRequiresFragment(
             desc.colorCount,
             desc.fragmentModule != nullptr,
             outError) &&
         validateColorTargets(desc, outError) &&
         (layoutSlots == LayoutSlots::bound ? validateSplitStageSlots(
                                                  stagesCompiledApart,
                                                  desc.bindGroupLayouts,
                                                  desc.bindGroupLayoutCount,
                                                  scope,
                                                  outError)
                                            : validateSplitStageSlots(
                                                  stagesCompiledApart,
                                                  mergedMap,
                                                  scope,
                                                  outError));
}

} // namespace rive::ore

namespace rive::ore
{

namespace
{
using SampleType = BindGroupLayoutEntry::SampleType;

bool isFloat32Color(TextureFormat format)
{
  return format == TextureFormat::rgba32float ||
         format == TextureFormat::rg32float ||
         format == TextureFormat::r32float;
}

bool viewSupportsSampleType(
    const TextureView& view,
    SampleType type,
    bool float32Filterable)
{
  const TextureFormat format = view.texture()->format();
  if (isFloat32Color(format))
  {
    return type == SampleType::floatUnfilterable ||
           (float32Filterable && type == SampleType::floatFilterable);
  }
  switch (format)
  {
    case TextureFormat::depth24plusStencil8:
    case TextureFormat::depth32floatStencil8:
      if (view.aspect() == TextureAspect::stencilOnly)
        return type == SampleType::uint;
      return type == SampleType::depth || type == SampleType::floatUnfilterable;
    case TextureFormat::depth16unorm:
    case TextureFormat::depth32float:
      return type == SampleType::depth || type == SampleType::floatUnfilterable;
    case TextureFormat::r32uint:
    case TextureFormat::rg32uint:
    case TextureFormat::rgba8uint:
      return type == SampleType::uint;
    default:
      return type == SampleType::floatFilterable ||
             type == SampleType::floatUnfilterable;
  }
}

const char* viewDimensionName(TextureViewDimension dimension)
{
  switch (dimension)
  {
    case TextureViewDimension::texture2D:
      return "2d";
    case TextureViewDimension::cube:
      return "cube";
    case TextureViewDimension::texture3D:
      return "3d";
    case TextureViewDimension::array2D:
      return "2d array";
    case TextureViewDimension::cubeArray:
      return "cube array";
  }
  return "?";
}

bool isBufferKind(BindingKind kind)
{
  return kind == BindingKind::uniformBuffer ||
         kind == BindingKind::storageBufferRO ||
         kind == BindingKind::storageBufferRW;
}

bool isTextureKind(BindingKind kind)
{
  return kind == BindingKind::sampledTexture ||
         kind == BindingKind::storageTexture;
}

bool isSamplerKind(BindingKind kind)
{
  return kind == BindingKind::sampler || kind == BindingKind::comparisonSampler;
}

const char* bindingNoun(BindingKind kind)
{
  switch (kind)
  {
    case BindingKind::uniformBuffer:
      return "uniform buffer";
    case BindingKind::storageBufferRO:
    case BindingKind::storageBufferRW:
      return "storage buffer";
    case BindingKind::sampledTexture:
      return "texture";
    case BindingKind::storageTexture:
      return "storage texture";
    case BindingKind::sampler:
      return "sampler";
    case BindingKind::comparisonSampler:
      return "comparison sampler";
  }
  return "binding";
}

template <typename Entry>
uint32_t countSlot(const Entry* entries, uint32_t count, uint32_t slot)
{
  uint32_t n = 0;
  for (uint32_t i = 0; i < count; ++i)
    n += entries[i].slot == slot ? 1 : 0;
  return n;
}

// WebGPU's default for uniform and for storage bindings.
constexpr uint32_t kWebGpuBufferOffsetAlignment = 256;
// WebGPU's default, which a device may raise and a script cannot count on.
constexpr uint64_t kWebGpuMaxStorageBindingSize = 128 * 1024 * 1024;
} // namespace

// snprintf, not a stream: the wasm module lane links this too, and libc++
// stream formatting drags locale imports the host does not provide.
bool validateBindGroupDesc(
    const BindGroupDesc& desc,
    std::string* outError,
    StorageBinding storageBinding,
    StorageBinding storageTextures,
    bool float32Filterable,
    uint32_t maxUniformBinding)
{
  if (desc.storageBufferCount > 0 && storageBinding == StorageBinding::refused)
  {
    if (outError != nullptr)
      *outError = "binding storage buffers is not supported here";
    return false;
  }
  // A null layout is the backend's own error to name.
  if (desc.layout == nullptr)
    return true;
  const uint32_t group = desc.layout->groupIndex();
  char message[256];
  auto fail = [&]() {
    if (outError != nullptr)
      *outError = message;
    return false;
  };
  auto failEmpty = [&](uint32_t slot, const char* noun) {
    snprintf(
        message,
        sizeof(message),
        "@group(%u) @binding(%u): binds no %s",
        group,
        slot,
        noun);
    return fail();
  };

  for (const BindGroupLayoutEntry& e : desc.layout->entries())
  {
    // A uniform entry on a storage binding counts too, so it is named as the
    // wrong kind below rather than as a binding left empty.
    const uint32_t
        n = isBufferKind(e.kind)
                ? countSlot(desc.ubos, desc.uboCount, e.binding) +
                      (isStorageBufferKind(e.kind)
                           ? countSlot(
                                 desc.storageBuffers,
                                 desc.storageBufferCount,
                                 e.binding)
                           : 0)
            : isTextureKind(e.kind)
                ? countSlot(desc.textures, desc.textureCount, e.binding)
                : countSlot(desc.samplers, desc.samplerCount, e.binding);
    if (n != 1)
    {
      snprintf(
          message,
          sizeof(message),
          n == 0 ? "@group(%u) @binding(%u): the bind group leaves "
                   "this %s empty, and WebGPU requires every entry "
                   "of the layout"
                 : "@group(%u) @binding(%u): the bind group binds "
                   "this %s more than once",
          group,
          e.binding,
          bindingNoun(e.kind));
      return fail();
    }
  }

  // Uniform and storage buffers bind a range under the same rules.
  struct BufferEntries
  {
    const BindGroupDesc::UBOEntry* entries;
    uint32_t count;
    bool storage;
  };
  const BufferEntries bufferEntries[] = {
      {desc.ubos, desc.uboCount, false},
      {desc.storageBuffers, desc.storageBufferCount, true}};
  for (const BufferEntries& buffers : bufferEntries)
  {
    const char* noun = buffers.storage ? "storage" : "uniform";
    for (uint32_t i = 0; i < buffers.count; ++i)
    {
      const BindGroupDesc::UBOEntry& binding = buffers.entries[i];
      const BindGroupLayoutEntry* entry = desc.layout->findEntry(binding.slot);
      const bool kindMatches = entry != nullptr &&
                               (buffers.storage
                                    ? isStorageBufferKind(entry->kind)
                                    : entry->kind ==
                                          BindingKind::uniformBuffer);
      if (!kindMatches)
      {
        snprintf(
            message,
            sizeof(message),
            "@group(%u) @binding(%u): the layout has no %s "
            "buffer here",
            group,
            binding.slot,
            noun);
        return fail();
      }
      if (binding.buffer == nullptr)
        return failEmpty(binding.slot, "buffer");
      if (!binding.buffer->hasUsage(
              buffers.storage ? BufferUsage::storage : BufferUsage::uniform))
      {
        snprintf(
            message,
            sizeof(message),
            "@group(%u) @binding(%u): binds a buffer made without "
            "%s usage",
            group,
            binding.slot,
            noun);
        return fail();
      }
      if (binding.offset % kWebGpuBufferOffsetAlignment != 0)
      {
        snprintf(
            message,
            sizeof(message),
            "@group(%u) @binding(%u): offset %u is not a multiple of "
            "%u, which WebGPU requires of %s buffers",
            group,
            binding.slot,
            binding.offset,
            kWebGpuBufferOffsetAlignment,
            noun);
        return fail();
      }
      const uint64_t bufferSize = binding.buffer->size();
      if (binding.offset > bufferSize ||
          uint64_t(binding.offset) + binding.size > bufferSize)
      {
        snprintf(
            message,
            sizeof(message),
            "@group(%u) @binding(%u): offset %u + size %u exceeds "
            "the %llu byte buffer",
            group,
            binding.slot,
            binding.offset,
            binding.size,
            static_cast<unsigned long long>(bufferSize));
        return fail();
      }
      const uint64_t range = binding.size != 0 ? binding.size
                                               : bufferSize - binding.offset;
      if (range < entry->minBindingSize)
      {
        snprintf(
            message,
            sizeof(message),
            "@group(%u) @binding(%u): binds %llu bytes but the "
            "shader's %s needs %u",
            group,
            binding.slot,
            static_cast<unsigned long long>(range),
            buffers.storage ? "storage buffer" : "uniform block",
            entry->minBindingSize);
        return fail();
      }
      if (!buffers.storage && range > maxUniformBinding)
      {
        snprintf(
            message,
            sizeof(message),
            "@group(%u) @binding(%u): binds %llu bytes, over the %u this "
            "device allows a uniform buffer binding "
            "(features().maxUniformBufferSize)",
            group,
            binding.slot,
            static_cast<unsigned long long>(range),
            maxUniformBinding);
        return fail();
      }
      if (buffers.storage && (range == 0 || range % 4 != 0))
      {
        snprintf(
            message,
            sizeof(message),
            "@group(%u) @binding(%u): binds %llu bytes, and WebGPU "
            "requires a multiple of 4 of storage buffers, above 0",
            group,
            binding.slot,
            static_cast<unsigned long long>(range));
        return fail();
      }
      if (buffers.storage && range > kWebGpuMaxStorageBindingSize)
      {
        snprintf(
            message,
            sizeof(message),
            "@group(%u) @binding(%u): binds %llu bytes, over the %llu "
            "WebGPU allows a storage buffer binding",
            group,
            binding.slot,
            static_cast<unsigned long long>(range),
            static_cast<unsigned long long>(kWebGpuMaxStorageBindingSize));
        return fail();
      }
    }
  }

  for (uint32_t i = 0; i < desc.textureCount; ++i)
  {
    const BindGroupDesc::TexEntry& tex = desc.textures[i];
    const BindGroupLayoutEntry* entry = desc.layout->findEntry(tex.slot);
    if (entry == nullptr || !isTextureKind(entry->kind))
    {
      snprintf(
          message,
          sizeof(message),
          "@group(%u) @binding(%u): the layout has no texture here",
          group,
          tex.slot);
      return fail();
    }
    if (tex.view == nullptr)
      return failEmpty(tex.slot, "texture view");
    if (entry->kind == BindingKind::storageTexture)
    {
      const Texture* written = tex.view->texture();
      const char* problem =
          storageTextures == StorageBinding::refused
              ? "binding storage textures is not supported here"
          : written == nullptr || !written->isStorageBinding()
              ? "a storage texture binds a view of a texture made with "
                "storageBinding"
          : written->format() != storageTextureFormat(entry->minBindingSize)
              ? "the view's format is not the one the shader declares its "
                "storage texture with"
          : tex.view->mipCount() != 1
              ? "a storage texture binds a view of one mip"
          : tex.view->dimension() != entry->textureViewDim
              ? "the view's dimension is not the storage texture's"
              : nullptr;
      if (problem == nullptr)
        continue;
      snprintf(
          message,
          sizeof(message),
          "@group(%u) @binding(%u): %s",
          group,
          tex.slot,
          problem);
      return fail();
    }
    if (entry->kind != BindingKind::sampledTexture)
      continue;
    // A wrapped canvas or image view carries no texture to check, and is
    // never of an integer format.
    if (tex.view->texture() == nullptr)
    {
      if (!isIntegerSampleType(entry->textureSampleType))
        continue;
      snprintf(
          message,
          sizeof(message),
          "@group(%u) @binding(%u): WebGPU cannot read an image's or a "
          "canvas's view as a %s texture",
          group,
          tex.slot,
          sampleTypeName(entry->textureSampleType));
      return fail();
    }
    const TextureView& view = *tex.view;
    if (view.dimension() != entry->textureViewDim)
    {
      snprintf(
          message,
          sizeof(message),
          "@group(%u) @binding(%u): binds a %s view where the "
          "shader declares a %s texture",
          group,
          tex.slot,
          viewDimensionName(view.dimension()),
          viewDimensionName(entry->textureViewDim));
      return fail();
    }
    if ((view.texture()->sampleCount() > 1) != entry->textureMultisampled)
    {
      snprintf(
          message,
          sizeof(message),
          entry->textureMultisampled
              ? "@group(%u) @binding(%u): the shader declares a "
                "multisampled texture but the view has 1 sample"
              : "@group(%u) @binding(%u): binds a multisampled "
                "view where the shader declares a single sampled "
                "texture",
          group,
          tex.slot);
      return fail();
    }
    const TextureFormat format = view.texture()->format();
    if ((format == TextureFormat::depth24plusStencil8 ||
         format == TextureFormat::depth32floatStencil8) &&
        view.aspect() == TextureAspect::all)
    {
      snprintf(
          message,
          sizeof(message),
          "@group(%u) @binding(%u): the view selects both depth "
          "and stencil, and WebGPU binds one aspect; make it depth "
          "only",
          group,
          tex.slot);
      return fail();
    }
    if (!viewSupportsSampleType(
            view,
            entry->textureSampleType,
            float32Filterable))
    {
      if (isFloat32Color(format) &&
          entry->textureSampleType == SampleType::floatFilterable)
      {
        snprintf(
            message,
            sizeof(message),
            "@group(%u) @binding(%u): the shader filters this texture, and "
            "a 32 bit float one filters only with the float32Filterable "
            "feature",
            group,
            tex.slot);
        return fail();
      }
      snprintf(
          message,
          sizeof(message),
          "@group(%u) @binding(%u): WebGPU cannot read this "
          "view's format as a %s texture",
          group,
          tex.slot,
          sampleTypeName(entry->textureSampleType));
      return fail();
    }
  }

  for (uint32_t i = 0; i < desc.samplerCount; ++i)
  {
    const BindGroupDesc::SampEntry& samp = desc.samplers[i];
    const BindGroupLayoutEntry* entry = desc.layout->findEntry(samp.slot);
    if (entry == nullptr || !isSamplerKind(entry->kind))
    {
      snprintf(
          message,
          sizeof(message),
          "@group(%u) @binding(%u): the layout has no sampler here",
          group,
          samp.slot);
      return fail();
    }
    if (samp.sampler == nullptr)
      return failEmpty(samp.slot, "sampler");
    if (!samp.sampler->described())
      continue;
    const bool wantsComparison = entry->kind == BindingKind::comparisonSampler;
    if (samp.sampler->comparison() != wantsComparison)
    {
      snprintf(
          message,
          sizeof(message),
          wantsComparison ? "@group(%u) @binding(%u): the shader declares a "
                            "sampler_comparison but the sampler has no compare "
                            "function"
                          : "@group(%u) @binding(%u): binds a comparison "
                            "sampler where the shader declares a plain sampler",
          group,
          samp.slot);
      return fail();
    }
    if (entry->samplerNonFiltering && samp.sampler->filtering())
    {
      snprintf(
          message,
          sizeof(message),
          "@group(%u) @binding(%u): this sampler only reads depth "
          "textures, so WebGPU needs it non-filtering; give it "
          "nearest filters",
          group,
          samp.slot);
      return fail();
    }
  }
  return true;
}

void BindGroup::recordBindings(const BindGroupDesc& desc)
{
  m_dynamicRanges.clear();
  m_storageUses.clear();
  m_textureUses.clear();
  if (desc.layout == nullptr)
    return;
  for (uint32_t i = 0; i < desc.textureCount; ++i)
  {
    const BindGroupDesc::TexEntry& bound = desc.textures[i];
    const BindGroupLayoutEntry* entry = desc.layout->findEntry(bound.slot);
    const Texture* texture = bound.view != nullptr ? bound.view->texture()
                                                   : nullptr;
    if (texture == nullptr || entry == nullptr || !texture->isStorageBinding())
      continue;
    m_textureUses.push_back(
        {bound.slot,
         texture,
         bound.view->baseMipLevel(),
         bound.view->mipCount(),
         bound.view->baseLayer(),
         bound.view->layerCount(),
         entry->kind == BindingKind::storageTexture &&
             storageTextureStores(entry->minBindingSize)});
  }
  for (uint32_t i = 0; i < desc.storageBufferCount; ++i)
  {
    const BindGroupDesc::StorageEntry& storage = desc.storageBuffers[i];
    const BindGroupLayoutEntry* entry = desc.layout->findEntry(storage.slot);
    if (storage.buffer != nullptr && entry != nullptr)
    {
      m_storageUses.push_back(
          {storage.slot,
           storage.buffer,
           entry->kind == BindingKind::storageBufferRW});
    }
  }
  for (uint32_t i = 0; i < desc.uboCount; ++i)
  {
    const BindGroupDesc::UBOEntry& ubo = desc.ubos[i];
    if (ubo.buffer != nullptr && desc.layout->hasDynamicOffset(ubo.slot))
    {
      const uint64_t bufferSize = ubo.buffer->size();
      // Size 0 spans the rest of the buffer.
      const uint64_t size = ubo.size != 0             ? ubo.size
                            : bufferSize > ubo.offset ? bufferSize - ubo.offset
                                                      : 0;
      m_dynamicRanges.push_back(
          {ubo.slot, ubo.offset, (uint32_t)size, bufferSize});
    }
  }
  std::sort(
      m_dynamicRanges.begin(),
      m_dynamicRanges.end(),
      [](const DynamicUBORange& a, const DynamicUBORange& b) {
        return a.slot < b.slot;
      });
}

bool validateSetBindGroup(
    uint32_t groupIndex,
    const BindGroup* group,
    const uint32_t* offsets,
    uint32_t offsetCount,
    uint32_t alignment,
    std::string* outError)
{
  char message[192];
  auto fail = [&]() {
    if (outError != nullptr)
      *outError = message;
    return false;
  };
  if (groupIndex >= kMaxBindGroups)
  {
    snprintf(
        message,
        sizeof(message),
        "setBindGroup: groupIndex must be in [0, %u) (got %u)",
        kMaxBindGroups,
        groupIndex);
    return fail();
  }
  if (offsetCount > kMaxDynamicOffsets)
  {
    snprintf(
        message,
        sizeof(message),
        kGuardDynamicOffsetCountFormat,
        offsetCount,
        kMaxDynamicOffsets);
    return fail();
  }
  if (group == nullptr)
    return true;
  if (group->layout() != nullptr && group->groupIndex() != groupIndex)
  {
    snprintf(
        message,
        sizeof(message),
        "setBindGroup: BindGroup was made for group %u, not %u",
        group->groupIndex(),
        groupIndex);
    return fail();
  }
  if (offsetCount != group->dynamicOffsetCount())
  {
    snprintf(
        message,
        sizeof(message),
        "setBindGroup: dynamicOffsets count %u does not match the "
        "BindGroup's declared dynamic UBO count %u",
        offsetCount,
        group->dynamicOffsetCount());
    return fail();
  }
  // A group missing a dynamic UBO its layout declares cannot pair ranges
  // with offsets, so only the alignment is checked then.
  const auto& ranges = group->dynamicRanges();
  const bool paired = ranges.size() == offsetCount;
  for (uint32_t i = 0; i < offsetCount; ++i)
  {
    if (alignment != 0 && offsets[i] % alignment != 0)
    {
      snprintf(
          message,
          sizeof(message),
          "setBindGroup: dynamicOffsets[%u] = %u is not a "
          "multiple of %u (alignment requirement)",
          i,
          offsets[i],
          alignment);
      return fail();
    }
    if (paired)
    {
      const auto& range = ranges[i];
      if (uint64_t(offsets[i]) + range.offset + range.size > range.bufferSize)
      {
        snprintf(
            message,
            sizeof(message),
            "setBindGroup: dynamicOffsets[%u] = %u moves "
            "@binding(%u) past the end of its %llu byte buffer",
            i,
            offsets[i],
            range.slot,
            static_cast<unsigned long long>(range.bufferSize));
        return fail();
      }
    }
  }
  return true;
}

uint32_t scriptDynamicOffsetAlignment(const Context* context)
{
  return context != nullptr && context->featuresKnown()
             ? context->features().minUniformBufferOffsetAlignment
             : Features{}.minUniformBufferOffsetAlignment;
}

static bool scriptGuardFailed(const char* message, std::string* outError)
{
  if (outError != nullptr)
  {
    *outError = message;
  }
  return false;
}

bool validateGeometryBuffer(
    const Buffer* buffer,
    BufferUsage usage,
    uint32_t offset,
    uint32_t alignment,
    std::string* outError)
{
  char message[96];
  if (!buffer->hasUsage(usage))
  {
    snprintf(
        message,
        sizeof(message),
        "the buffer was not made with %s usage",
        usage == BufferUsage::index ? "index" : "vertex");
    return scriptGuardFailed(message, outError);
  }
  if (offset > buffer->size())
  {
    snprintf(
        message,
        sizeof(message),
        "offset %u is past the buffer's %u bytes",
        offset,
        buffer->size());
    return scriptGuardFailed(message, outError);
  }
  if (offset % alignment != 0)
  {
    snprintf(
        message,
        sizeof(message),
        "offset %u is not a multiple of %u",
        offset,
        alignment);
    return scriptGuardFailed(message, outError);
  }
  return true;
}

bool validateSampleCount(
    const Context* context,
    uint32_t sampleCount,
    std::string* outError)
{
  char message[192];
  if (sampleCount > 1 && (sampleCount & (sampleCount - 1)) != 0)
  {
    snprintf(
        message,
        sizeof(message),
        "sampleCount must be a power of two (got %u)",
        sampleCount);
    return scriptGuardFailed(message, outError);
  }
  if (sampleCount <= 1 || context == nullptr || !context->featuresKnown())
    return true;
  const uint32_t maxSamples = context->features().maxSamples;
  if (sampleCount > maxSamples)
  {
    snprintf(
        message,
        sizeof(message),
        "sampleCount %u exceeds device maximum of %u; query "
        "features().maxSamples before creating MSAA textures",
        sampleCount,
        maxSamples);
    return scriptGuardFailed(message, outError);
  }
  // WebGPU has 1 and 4 alone, and a device can lack a count under its most.
  if (sampleCount != 4 && sampleCount != maxSamples)
  {
    snprintf(
        message,
        sizeof(message),
        "sampleCount %u is not 1, 4 or the device maximum of %u",
        sampleCount,
        maxSamples);
    return scriptGuardFailed(message, outError);
  }
  return true;
}

static const char* storageTextureEntryProblem(const BindGroupLayoutEntry& entry)
{
  if (entry.kind != BindingKind::storageTexture)
    return nullptr;
  // The bytes may be a script's own, so they are held to what a bake
  // writes.
  const TextureFormat format = storageTextureFormat(entry.minBindingSize);
  const uint32_t access = entry.minBindingSize >> 8;
  if (access < 1 || access > 3 || !textureFormatIsStorage(format))
  {
    return "the layout's storage texture is not of an access and a format "
           "every WebGPU device takes";
  }
  if (access == 3 && format != TextureFormat::r32float &&
      format != TextureFormat::r32uint)
  {
    return "a read_write storage texture is of format r32float or r32uint";
  }
  if (entry.textureViewDim == TextureViewDimension::cube ||
      entry.textureViewDim == TextureViewDimension::cubeArray)
  {
    return "WebGPU has no cube storage texture";
  }
  return nullptr;
}

bool validateStorageTextureEntries(
    const BindGroupLayoutDesc& desc,
    std::string* outError)
{
  for (uint32_t i = 0; i < desc.entryCount; ++i)
  {
    const char* problem = storageTextureEntryProblem(desc.entries[i]);
    if (problem == nullptr)
      continue;
    if (outError != nullptr)
    {
      *outError = "@binding(" + std::to_string(desc.entries[i].binding) +
                  "): " + problem;
    }
    return false;
  }
  return true;
}

bool validateStorageTextureLayouts(
    const Context* context,
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    std::string* outError)
{
  const bool known = context != nullptr && context->featuresKnown();
  const bool unsupported = known && !context->features().storageTextures;
  const bool noLoads = known && !context->features().storageTextureRead;
  for (uint32_t g = 0; g < layoutCount && layouts != nullptr; ++g)
  {
    if (layouts[g] == nullptr)
      continue;
    for (const BindGroupLayoutEntry& e : layouts[g]->entries())
    {
      if (e.kind != BindingKind::storageTexture)
        continue;
      const char* problem = storageTextureEntryProblem(e);
      if (unsupported)
      {
        problem = "storage textures require the storageTextures feature, "
                  "which the active backend does not support";
      }
      else if (
          problem == nullptr && noLoads &&
          storageTextureLoads(e.minBindingSize))
      {
        problem = "a read or read_write storage texture requires the "
                  "storageTextureRead feature, which this device does not "
                  "support";
      }
      if (problem == nullptr)
        continue;
      char message[192];
      snprintf(
          message,
          sizeof(message),
          "@group(%u) @binding(%u): %s",
          g,
          e.binding,
          problem);
      return scriptGuardFailed(message, outError);
    }
  }
  return true;
}

bool validateDrawStageStorage(
    const Context* context,
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    std::string* outError)
{
  if (context == nullptr || !context->featuresKnown())
    return true;
  const Features& f = context->features();
  struct Stage
  {
    uint8_t visibility;
    const char* name;
    uint32_t buffers;
    uint32_t textures;
  };
  const Stage stages[] = {
      {StageVisibility::kVertex,
       "vertex",
       f.maxStorageBuffersInVertexStage,
       f.maxStorageTexturesInVertexStage},
      {StageVisibility::kFragment,
       "fragment",
       f.maxStorageBuffersInFragmentStage,
       f.maxStorageTexturesInFragmentStage}};
  for (const Stage& stage : stages)
  {
    uint32_t counts[kStageLimitCount] = {};
    countStageBindings(layouts, layoutCount, stage.visibility, counts);
    const bool pastBuffers = counts[kStorageBuffers] > stage.buffers;
    if (!pastBuffers && counts[kStorageTextures] <= stage.textures)
      continue;
    char message[192];
    snprintf(
        message,
        sizeof(message),
        "the layouts give the %s stage %u storage %s, and this device binds "
        "%u in a %s stage",
        stage.name,
        counts[pastBuffers ? kStorageBuffers : kStorageTextures],
        pastBuffers ? "buffers" : "textures",
        pastBuffers ? stage.buffers : stage.textures,
        stage.name);
    return scriptGuardFailed(message, outError);
  }
  return true;
}

bool validateStorageTexture(
    const Context* context,
    TextureFormat format,
    uint32_t sampleCount,
    std::string* outError)
{
  if (!textureFormatIsStorage(format))
  {
    return scriptGuardFailed(
        "GPUTexture.new: storageBinding takes a format every WebGPU device "
        "stores to: rgba8unorm, rgba8snorm, rgba8uint, rgba16float, "
        "rgba32float, rg32float, rg32uint, r32float or r32uint",
        outError);
  }
  if (sampleCount > 1)
  {
    return scriptGuardFailed(
        "GPUTexture.new: storageBinding takes one sample",
        outError);
  }
  if (context != nullptr && context->featuresKnown() &&
      !context->features().storageTextures)
  {
    return scriptGuardFailed(
        "GPUTexture.new: storageBinding requires the storageTextures "
        "feature, which the active backend does not support",
        outError);
  }
  return true;
}

static bool integerFormatsUnsupported(const char* call, std::string* outError)
{
  char message[128];
  snprintf(
      message,
      sizeof(message),
      "%s: integer formats require the integerTextures feature, which the "
      "active backend does not support",
      call);
  return scriptGuardFailed(message, outError);
}

static bool blendsAlike(const ColorTargetState& a, const ColorTargetState& b)
{
  if (!a.blendEnabled || !b.blendEnabled)
    return a.blendEnabled == b.blendEnabled;
  return a.blend.srcColor == b.blend.srcColor &&
         a.blend.dstColor == b.blend.dstColor &&
         a.blend.colorOp == b.blend.colorOp &&
         a.blend.srcAlpha == b.blend.srcAlpha &&
         a.blend.dstAlpha == b.blend.dstAlpha &&
         a.blend.alphaOp == b.blend.alphaOp;
}

static bool targetStateUnsupported(
    uint32_t target,
    const char* state,
    const char* feature,
    std::string* outError)
{
  char message[192];
  snprintf(
      message,
      sizeof(message),
      "GPUPipeline.new: color target %u: %s unlike color target 0's requires "
      "the %s feature, which the active backend does not support",
      target,
      state,
      feature);
  return scriptGuardFailed(message, outError);
}

bool validateColorTargetFeatures(
    const Context* context,
    const PipelineDesc& desc,
    std::string* outError)
{
  if (context == nullptr || !context->featuresKnown())
  {
    return true;
  }
  const Features& features = context->features();
  const ColorTargetState& first = desc.colorTargets[0];
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const ColorTargetState& target = desc.colorTargets[i];
    if (textureFormatIsUint(target.format) && !features.integerTextures)
      return integerFormatsUnsupported("GPUPipeline.new", outError);
    if (!features.perTargetWriteMask && target.writeMask != first.writeMask)
    {
      return targetStateUnsupported(
          i,
          "a write mask",
          "perTargetWriteMask",
          outError);
    }
    if (!features.perTargetBlend && !blendsAlike(target, first))
      return targetStateUnsupported(i, "blending", "perTargetBlend", outError);
  }
  return true;
}

static const char* multiviewProblem(const Context* context, uint32_t views)
{
  if (views == 0 || context == nullptr)
  {
    return nullptr;
  }
  if (context->featuresKnown() && !context->features().multiview)
  {
    return kNoMultiview;
  }
  return views == kMultiviewViews ? nullptr : "multiview draws two views";
}

bool validateMultiview(
    const Context* context,
    const PipelineDesc& desc,
    std::string* outError)
{
  const char* problem = multiviewProblem(context, desc.multiview);
  return problem == nullptr ||
         scriptGuardFailed(
             (std::string("GPUPipeline.new: ") + problem).c_str(),
             outError);
}

bool validateMultiview(
    const Context* context,
    const RenderPassDesc& desc,
    std::string* outError)
{
  const char* problem = multiviewProblem(context, desc.multiview);
  auto spansViews = [&desc](const TextureView* view) {
    return view == nullptr ||
           (view->dimension() == TextureViewDimension::array2D &&
            view->layerCount() == desc.multiview);
  };
  if (problem == nullptr && desc.multiview != 0)
  {
    bool spans = spansViews(desc.depthStencil.view);
    for (uint32_t i = 0; i < desc.colorCount; ++i)
    {
      spans = spans && spansViews(desc.colorAttachments[i].view) &&
              spansViews(desc.colorAttachments[i].resolveTarget);
    }
    if (!spans)
    {
      problem = "every attachment of a multiview pass is a 2d-array view "
                "with a layer for each view";
    }
  }
  return problem == nullptr ||
         scriptGuardFailed(
             (std::string("beginRenderPass: ") + problem).c_str(),
             outError);
}

bool validateUnclippedDepth(
    const Context* context,
    const PipelineDesc& desc,
    std::string* outError)
{
  if (!desc.unclippedDepth || context == nullptr || !context->featuresKnown() ||
      context->features().depthClipControl)
  {
    return true;
  }
  return scriptGuardFailed(
      "GPUPipeline.new: unclippedDepth requires the depthClipControl "
      "feature, which the active backend does not support",
      outError);
}

// The bits of a channel of a float color format, zero for any other.
static uint32_t floatFormatBits(TextureFormat format)
{
  switch (format)
  {
    case TextureFormat::rgba16float:
    case TextureFormat::rg16float:
    case TextureFormat::r16float:
      return 16;
    case TextureFormat::rgba32float:
    case TextureFormat::rg32float:
    case TextureFormat::r32float:
      return 32;
    default:
      return 0;
  }
}

bool validateTextureFormat(
    const Context* context,
    TextureFormat format,
    bool renderTarget,
    uint32_t sampleCount,
    std::string* outError)
{
  // WebGPU multisamples rgba8uint alone, and GLES 3.0 no integer format.
  if (textureFormatIsUint(format) && sampleCount > 1)
  {
    return scriptGuardFailed(
        "GPUTexture.new: an integer format takes one sample",
        outError);
  }
  if (context == nullptr || !context->featuresKnown())
  {
    return true;
  }
  const Features& features = context->features();
  if (textureFormatIsUint(format) && !features.integerTextures)
  {
    return integerFormatsUnsupported("GPUTexture.new", outError);
  }
  if (textureFormatIsBC(format) && !features.bc)
  {
    return scriptGuardFailed(
        "GPUTexture.new: BC formats require the bc "
        "feature, which the active backend does not "
        "support",
        outError);
  }
  // Such a target drops the frame on WebGPU and draws nothing on GL.
  if (renderTarget && format == TextureFormat::r11g11b10float &&
      !features.colorBufferPackedFloat)
  {
    return scriptGuardFailed(
        "GPUTexture.new: r11g11b10float as a renderTarget requires the "
        "colorBufferPackedFloat feature, which the active backend does not "
        "support",
        outError);
  }
  // GL without the extension leaves every pass into one incomplete.
  const char* lacks = !renderTarget ? nullptr
                      : floatFormatBits(format) == 16 &&
                              !features.colorBufferHalfFloat
                          ? "colorBufferHalfFloat"
                      : floatFormatBits(format) == 32 &&
                              !features.colorBufferFloat
                          ? "colorBufferFloat"
                          : nullptr;
  if (lacks == nullptr)
    return true;
  char message[192];
  snprintf(
      message,
      sizeof(message),
      "GPUTexture.new: a %u bit float format as a renderTarget requires the "
      "%s feature, which the active backend does not support",
      floatFormatBits(format),
      lacks);
  return scriptGuardFailed(message, outError);
}

// Core WebGPU renders to neither rgba8snorm nor a compressed format.
static bool formatIsRenderable(TextureFormat format)
{
  switch (format)
  {
    case TextureFormat::rgba8snorm:
    case TextureFormat::bc1unorm:
    case TextureFormat::bc3unorm:
    case TextureFormat::bc7unorm:
    case TextureFormat::etc2rgb8:
    case TextureFormat::etc2rgba8:
    case TextureFormat::astc4x4:
    case TextureFormat::astc6x6:
    case TextureFormat::astc8x8:
      return false;
    default:
      return true;
  }
}

static bool formatHasAspect(TextureFormat format, TextureAspect aspect);

bool validateTextureDesc(
    const TextureDesc& desc,
    std::string* outError,
    const Context* context)
{
  if (desc.width == 0 || desc.height == 0)
  {
    return scriptGuardFailed(
        "GPUTexture.new: a texture is at least one texel wide and high",
        outError);
  }
  const bool layered = desc.type == TextureType::array2D ||
                       desc.type == TextureType::texture3D;
  if (layered && desc.depthOrArrayLayers == 0)
  {
    return scriptGuardFailed(
        "GPUTexture.new: an array or 3D texture has at least one layer or "
        "slice",
        outError);
  }
  if (desc.type == TextureType::array2D &&
      desc.depthOrArrayLayers > kMaxTextureArrayLayers)
  {
    char message[96];
    snprintf(
        message,
        sizeof(message),
        "GPUTexture.new: %u layers are more than the %u WebGPU allows",
        desc.depthOrArrayLayers,
        kMaxTextureArrayLayers);
    return scriptGuardFailed(message, outError);
  }
  if (desc.renderTarget && !formatIsRenderable(desc.format))
  {
    return scriptGuardFailed(
        "GPUTexture.new: renderTarget takes a format WebGPU renders to, which "
        "rgba8snorm and the compressed formats are not",
        outError);
  }
  // Every backend makes a cube from square faces.
  if (desc.type == TextureType::cube && desc.width != desc.height)
  {
    return scriptGuardFailed(
        "GPUTexture.new: a cube texture has square faces",
        outError);
  }
  if (desc.type == TextureType::texture3D &&
      (textureFormatBytesPerTexel(desc.format) == 0 ||
       formatHasAspect(desc.format, TextureAspect::depthOnly)))
  {
    return scriptGuardFailed(
        "GPUTexture.new: a 3D texture takes neither a compressed nor a depth "
        "format",
        outError);
  }
  const uint32_t block = textureFormatBlockSide(desc.format);
  if (desc.width % block != 0 || desc.height % block != 0)
  {
    return scriptGuardFailed(
        "GPUTexture.new: a compressed texture's width and height are whole "
        "blocks of its format",
        outError);
  }
  if (desc.numMipmaps == 0)
  {
    return scriptGuardFailed(
        "GPUTexture.new: a texture has at least one mip level",
        outError);
  }
  // The chain ends where the largest side reaches one texel.
  uint32_t side = std::max(desc.width, desc.height);
  if (desc.type == TextureType::texture3D)
    side = std::max(side, desc.depthOrArrayLayers);
  uint32_t chain = 1;
  while ((side >>= 1) != 0)
    ++chain;
  if (desc.numMipmaps > chain)
  {
    char message[96];
    snprintf(
        message,
        sizeof(message),
        "GPUTexture.new: %u mip levels are more than the %u its size has",
        desc.numMipmaps,
        chain);
    return scriptGuardFailed(message, outError);
  }
  if (desc.sampleCount <= 1)
  {
    return true;
  }
  const bool arrays = context != nullptr &&
                      (!context->featuresKnown() ||
                       context->features().multisampledArrays);
  const char* problem =
      desc.type == TextureType::array2D && !arrays ? kNoMultisampledArrays
      : desc.type != TextureType::texture2D && desc.type != TextureType::array2D
          ? "GPUTexture.new: a multisampled texture is a 2D one or a 2D array"
      : !desc.renderTarget
          ? "GPUTexture.new: a multisampled texture is made with renderTarget"
      : desc.numMipmaps > 1
          ? "GPUTexture.new: a multisampled texture has one mip level"
      : desc.format == TextureFormat::rgba32float ||
              desc.format == TextureFormat::rg32float
          ? "GPUTexture.new: a multisampled texture takes a format WebGPU "
            "multisamples, which rgba32float and rg32float are not"
          : nullptr;
  return problem == nullptr || scriptGuardFailed(problem, outError);
}

bool validateTextureSize(
    const Context* context,
    const TextureDesc& desc,
    std::string* outError)
{
  if (context == nullptr || !context->featuresKnown())
    return true;
  const Features& features = context->features();
  const bool volume = desc.type == TextureType::texture3D;
  const uint32_t limit = volume ? features.maxTextureSize3D
                         : desc.type == TextureType::cube
                             ? features.maxTextureSizeCube
                             : features.maxTextureSize2D;
  uint32_t side = std::max(desc.width, desc.height);
  if (volume)
    side = std::max(side, desc.depthOrArrayLayers);
  if (side <= limit)
    return true;
  char message[192];
  snprintf(
      message,
      sizeof(message),
      "GPUTexture.new: a side of %u is past the device's %u for this kind of "
      "texture; query features().maxTextureSize%s before making one",
      side,
      limit,
      volume                           ? "3D"
      : desc.type == TextureType::cube ? "Cube"
                                       : "2D");
  return scriptGuardFailed(message, outError);
}

bool validateScriptTexture(
    const Context* context,
    const TextureDesc& desc,
    std::string* outError)
{
  return validateSampleCount(context, desc.sampleCount, outError) &&
         validateTextureFormat(
             context,
             desc.format,
             desc.renderTarget,
             desc.sampleCount,
             outError) &&
         (!desc.storageBinding || validateStorageTexture(
                                      context,
                                      desc.format,
                                      desc.sampleCount,
                                      outError)) &&
         validateTextureDesc(desc, outError, context) &&
         validateTextureSize(context, desc, outError);
}

// The layers a view of `dimension` spans, zero for as many as it is given.
static uint32_t viewLayerCount(TextureViewDimension dimension)
{
  switch (dimension)
  {
    case TextureViewDimension::cube:
      return 6;
    case TextureViewDimension::array2D:
      return 0;
    default:
      return 1;
  }
}

static bool formatHasAspect(TextureFormat format, TextureAspect aspect)
{
  switch (format)
  {
    case TextureFormat::depth24plusStencil8:
    case TextureFormat::depth32floatStencil8:
      return true;
    case TextureFormat::depth16unorm:
    case TextureFormat::depth32float:
      return aspect != TextureAspect::stencilOnly;
    default:
      return aspect == TextureAspect::all;
  }
}

// `call` and a colon, then the formatted reason.
static bool refusedV(
    const char* call,
    std::string* outError,
    const char* format,
    va_list args)
{
  char message[224];
  const int prefix = snprintf(message, sizeof(message), "%s: ", call);
  vsnprintf(message + prefix, sizeof(message) - prefix, format, args);
  return scriptGuardFailed(message, outError);
}

static bool viewRefused(std::string* outError, const char* format, ...)
{
  va_list args;
  va_start(args, format);
  const bool refused = refusedV("GPUTexture.view", outError, format, args);
  va_end(args);
  return refused;
}

bool validateTextureViewDesc(TextureViewDesc* desc, std::string* outError)
{
  const Texture* tex = desc->texture;
  if (tex == nullptr)
    return viewRefused(outError, "texture is null");
  const TextureViewDimension dimension = desc->dimension;
  const char* name = viewDimensionName(dimension);
  // No shader of ours declares a cube array, and Vulkan views one only with
  // a feature we do not ask for.
  if (dimension == TextureViewDimension::cubeArray)
    return viewRefused(outError, "cube array views are not supported");
  if ((dimension == TextureViewDimension::texture3D) !=
      (tex->type() == TextureType::texture3D))
  {
    return viewRefused(
        outError,
        "a 3D texture takes a 3d view and no other texture does (asked for "
        "%s)",
        name);
  }
  // A cube view of an array would need the array made cube compatible.
  if (dimension == TextureViewDimension::cube &&
      tex->type() != TextureType::cube)
  {
    return viewRefused(outError, "a cube view needs a cube texture");
  }
  // A multisampled array is only ever drawn whole, by a multiview pass.
  if (tex->sampleCount() > 1 &&
      dimension != (tex->type() == TextureType::array2D
                        ? TextureViewDimension::array2D
                        : TextureViewDimension::texture2D))
  {
    return viewRefused(
        outError,
        "a multisampled texture takes only a 2d view, or a 2d-array view "
        "where it is an array (asked for %s)",
        name);
  }
  if (!formatHasAspect(tex->format(), desc->aspect))
  {
    return viewRefused(
        outError,
        "the texture's format has no %s aspect",
        desc->aspect == TextureAspect::depthOnly ? "depth" : "stencil");
  }
  const uint32_t mips = tex->numMipmaps();
  const uint32_t layers = tex->arrayLayers();
  if (desc->baseMipLevel >= mips)
  {
    return viewRefused(
        outError,
        "baseMipLevel %u exceeds %u levels",
        desc->baseMipLevel,
        mips);
  }
  if (desc->baseLayer >= layers)
  {
    return viewRefused(
        outError,
        "baseLayer %u exceeds %u layers",
        desc->baseLayer,
        layers);
  }
  const uint32_t spans = viewLayerCount(dimension);
  if (desc->mipCount == 0)
    desc->mipCount = mips - desc->baseMipLevel;
  if (desc->layerCount == 0)
    desc->layerCount = spans != 0 ? spans : layers - desc->baseLayer;
  if (desc->mipCount > mips - desc->baseMipLevel)
  {
    return viewRefused(
        outError,
        "mip range [%u, %u) exceeds %u levels",
        desc->baseMipLevel,
        desc->baseMipLevel + desc->mipCount,
        mips);
  }
  if (desc->layerCount > layers - desc->baseLayer)
  {
    return viewRefused(
        outError,
        "layer range [%u, %u) exceeds %u layers",
        desc->baseLayer,
        desc->baseLayer + desc->layerCount,
        layers);
  }
  if (spans != 0 && desc->layerCount != spans)
  {
    return viewRefused(
        outError,
        "a %s view cannot span %u layers",
        name,
        desc->layerCount);
  }
  return true;
}

static bool passRefused(std::string* outError, const char* format, ...)
{
  va_list args;
  va_start(args, format);
  const bool refused = refusedV("beginRenderPass", outError, format, args);
  va_end(args);
  return refused;
}

const char* depthSliceMismatch(bool volume, bool sliced)
{
  if (volume == sliced)
    return nullptr;
  return sliced ? "depthSlice is only for a view of a 3D texture"
                : "a color attachment's view of a 3D texture needs a "
                  "depthSlice";
}

// A multiview attachment writes `span` layers from its own.
static bool sameLevelLayer(
    const TextureView* view,
    uint32_t layer,
    const TextureView* other,
    uint32_t otherLayer,
    uint32_t span)
{
  return view->texture() == other->texture() &&
         view->baseMipLevel() == other->baseMipLevel() &&
         layer < otherLayer + span && otherLayer < layer + span;
}

// Whether an attachment renders or resolves into a layer or slice of a view's
// mip level.
static bool writesTo(
    const ColorAttachment& color,
    const TextureView* view,
    uint32_t layer,
    uint32_t span)
{
  const TextureView* resolve = color.resolveTarget;
  return color.view != nullptr &&
         (sameLevelLayer(
              color.view,
              attachmentLayer(color),
              view,
              layer,
              span) ||
          (resolve != nullptr &&
           sameLevelLayer(resolve, resolve->baseLayer(), view, layer, span)));
}

static const char
    kNoDepthSlice[] = "this device cannot render into a slice of a 3D texture";

bool Context::refusesDepthSlice(
    const RenderPassDesc& desc,
    std::string* outError)
{
  if (m_features.depthSlice)
    return false;
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    if (desc.colorAttachments[i].depthSlice != kDepthSliceUndefined)
    {
      refuse("beginRenderPass", kNoDepthSlice, outError);
      return true;
    }
  }
  return false;
}

bool validateColorAttachments(
    const Context* context,
    const RenderPassDesc& desc,
    std::string* outError)
{
  for (uint32_t i = 0; i < desc.colorCount; ++i)
  {
    const ColorAttachment& color = desc.colorAttachments[i];
    if (color.view == nullptr)
      continue;
    if (!color.view->texture()->isRenderTarget() ||
        (color.resolveTarget != nullptr &&
         !color.resolveTarget->texture()->isRenderTarget()))
    {
      return passRefused(
          outError,
          "a color attachment's texture is made with renderTarget");
    }
    const uint32_t slices = color.view->depthSlices();
    const bool sliced = color.depthSlice != kDepthSliceUndefined;
    if (const char* mismatch = depthSliceMismatch(slices != 0, sliced))
      return passRefused(outError, "%s", mismatch);
    if (sliced && context != nullptr && context->featuresKnown() &&
        !context->features().depthSlice)
    {
      return passRefused(outError, "%s", kNoDepthSlice);
    }
    if (sliced && color.depthSlice >= slices)
    {
      return passRefused(
          outError,
          "depthSlice %u exceeds the %u slices of the view's mip level",
          color.depthSlice,
          slices);
    }
    if (color.resolveTarget != nullptr &&
        color.resolveTarget->depthSlices() != 0)
    {
      return passRefused(
          outError,
          "a resolveTarget cannot be a view of a 3D texture");
    }
    if (color.resolveTarget != nullptr &&
        color.view->texture()->sampleCount() <= 1)
    {
      return passRefused(outError, "a resolveTarget needs a multisampled view");
    }
    const TextureView* resolve = color.resolveTarget;
    const uint32_t span = std::max(1u, desc.multiview);
    for (uint32_t j = 0; j < i; ++j)
    {
      const ColorAttachment& earlier = desc.colorAttachments[j];
      if (writesTo(earlier, color.view, attachmentLayer(color), span) ||
          (resolve != nullptr &&
           writesTo(earlier, resolve, resolve->baseLayer(), span)))
      {
        return passRefused(
            outError,
            "two color attachments render into the same %s of a texture",
            sliced ? "slice" : "layer");
      }
    }
  }
  return true;
}

static const char kTextureCopy[] = "GPUTexture.copyTo";
static const char kTextureToBufferCopy[] = "GPUTexture.copyToBuffer";

// `call` and a colon, then the formatted reason.
static bool callRefused(
    const char* call,
    std::string* outError,
    const char* format,
    ...)
{
  va_list args;
  va_start(args, format);
  const bool refused = refusedV(call, outError, format, args);
  va_end(args);
  return refused;
}

static bool copyRefused(std::string* outError, const char* format, ...)
{
  va_list args;
  va_start(args, format);
  const bool refused = refusedV(kTextureCopy, outError, format, args);
  va_end(args);
  return refused;
}

// What a mip level holds: its sides in texels, a compressed one's last block
// counted whole, then its slices or the texture's layers.
static void copyLevelExtent(
    const Texture* texture,
    uint32_t mipLevel,
    uint64_t extent[3])
{
  const uint32_t block = textureFormatBlockSide(texture->format());
  const uint32_t sides[2] = {texture->width(), texture->height()};
  for (int axis = 0; axis < 2; ++axis)
  {
    extent[axis] = (std::max(1u, sides[axis] >> mipLevel) + block - 1) / block *
                   uint64_t(block);
  }
  extent[2] = texture->type() == TextureType::texture3D
                  ? std::max(1u, texture->depthOrArrayLayers() >> mipLevel)
                  : texture->arrayLayers();
}

void fillTextureCopySize(const TextureCopySide& source, TextureCopySize* size)
{
  if (source.texture == nullptr ||
      source.mipLevel >= source.texture->numMipmaps())
  {
    return;
  }
  uint64_t extent[3];
  copyLevelExtent(source.texture, source.mipLevel, extent);
  const uint32_t origin[3] = {source.x, source.y, source.z};
  uint32_t* box[3] = {&size->width, &size->height, &size->depthOrArrayLayers};
  for (int axis = 0; axis < 3; ++axis)
  {
    if (*box[axis] == 0 && origin[axis] < extent[axis])
      *box[axis] = static_cast<uint32_t>(extent[axis] - origin[axis]);
  }
}

// One side's level and box, `which` naming it in the message.
static bool copySideFits(
    const char* call,
    const char* which,
    const TextureCopySide& side,
    const TextureCopySize& size,
    std::string* outError)
{
  const Texture* texture = side.texture;
  if (texture == nullptr)
    return callRefused(call, outError, "the %s texture is null", which);
  if (side.mipLevel >= texture->numMipmaps())
  {
    return callRefused(
        call,
        outError,
        "%s mip level %u exceeds %u levels",
        which,
        side.mipLevel,
        texture->numMipmaps());
  }
  const uint32_t block = textureFormatBlockSide(texture->format());
  uint64_t extent[3];
  copyLevelExtent(texture, side.mipLevel, extent);
  const uint64_t origin[3] = {side.x, side.y, side.z};
  const uint64_t box[3] = {size.width, size.height, size.depthOrArrayLayers};
  for (int axis = 0; axis < 3; ++axis)
  {
    if (origin[axis] + box[axis] > extent[axis])
    {
      return callRefused(
          call,
          outError,
          "the %s box of %ux%ux%u at (%u, %u, %u) reaches outside mip level "
          "%u",
          which,
          size.width,
          size.height,
          size.depthOrArrayLayers,
          side.x,
          side.y,
          side.z,
          side.mipLevel);
    }
  }
  if (side.x % block != 0 || side.y % block != 0 || size.width % block != 0 ||
      size.height % block != 0)
  {
    return callRefused(
        call,
        outError,
        "the %s box is not made of whole %ux%u blocks of its compressed "
        "format",
        which,
        block,
        block);
  }
  if ((texture->sampleCount() > 1 ||
       formatHasAspect(texture->format(), TextureAspect::depthOnly)) &&
      (side.x != 0 || side.y != 0 || box[0] != extent[0] ||
       box[1] != extent[1]))
  {
    return callRefused(
        call,
        outError,
        "a depth, stencil or multisampled %s is copied a whole mip level at a "
        "time",
        which);
  }
  return true;
}

bool validateTextureCopy(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size,
    std::string* outError)
{
  if (!copySideFits(kTextureCopy, "source", source, size, outError) ||
      !copySideFits(kTextureCopy, "destination", destination, size, outError))
  {
    return false;
  }
  const Texture* texture = source.texture;
  if (texture->format() != destination.texture->format())
    return copyRefused(outError, "the two textures differ in format");
  if (texture->sampleCount() != destination.texture->sampleCount())
    return copyRefused(outError, "the two textures differ in sample count");
  if (texture != destination.texture || source.mipLevel != destination.mipLevel)
    return true;
  // Within one level only an array's or a cube's separate layers are apart.
  const uint64_t count = size.depthOrArrayLayers;
  const bool apart = texture->type() != TextureType::texture3D &&
                     (source.z + count <= destination.z ||
                      destination.z + count <= source.z);
  return apart ||
         copyRefused(
             outError,
             "the source and the destination overlap in mip level %u of one "
             "texture",
             source.mipLevel);
}

bool textureCopyPassesLevelEdge(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size)
{
  if (size.empty())
    return false;
  const TextureCopySide* sides[2] = {&source, &destination};
  uint32_t clipped[2][2];
  for (int side = 0; side < 2; ++side)
  {
    const Texture* texture = sides[side]->texture;
    const uint32_t level = sides[side]->mipLevel;
    clipped[side][0] = std::min(
        size.width,
        std::max(1u, texture->width() >> level) - sides[side]->x);
    clipped[side][1] = std::min(
        size.height,
        std::max(1u, texture->height() >> level) - sides[side]->y);
  }
  return clipped[0][0] != clipped[1][0] || clipped[0][1] != clipped[1][1];
}

// `which` names the buffer in the message.
static bool bufferRangeFits(
    const char* call,
    const char* which,
    const Buffer* buffer,
    uint32_t offset,
    uint32_t size,
    std::string* outError)
{
  if (static_cast<uint64_t>(offset) + size <= buffer->size())
    return true;
  return callRefused(
      call,
      outError,
      "%u bytes at %u reach past the %s's %u bytes",
      size,
      offset,
      which,
      buffer->size());
}

bool validateBufferCopy(
    const Buffer* source,
    uint32_t sourceOffset,
    const Buffer* destination,
    uint32_t destinationOffset,
    uint32_t size,
    std::string* outError)
{
  static const char call[] = "GPUBuffer.copyTo";
  if (source == nullptr || destination == nullptr)
    return callRefused(call, outError, "a buffer is null");
  if (source == destination)
    return callRefused(call, outError, "a buffer cannot be copied to itself");
  if (!source->gpuOwned())
  {
    return callRefused(
        call,
        outError,
        "only a storage or an indirect buffer can be copied from");
  }
  if (!destination->gpuOwned() && !destination->hasUsage(BufferUsage::readback))
  {
    return callRefused(
        call,
        outError,
        "only a storage, an indirect or a readback buffer can be copied into");
  }
  // A host checks such a buffer's draws against the bytes it was updated
  // with, which a copy would leave behind.
  if (destination->hasUsage(BufferUsage::indirect) &&
      !destination->hasUsage(BufferUsage::storage))
  {
    return callRefused(
        call,
        outError,
        "an indirect buffer takes a copy only when it is a storage buffer too");
  }
  if (sourceOffset % 4 != 0 || destinationOffset % 4 != 0 || size % 4 != 0)
  {
    return callRefused(
        call,
        outError,
        "the offsets and the size must be multiples of 4 (got %u, %u and %u)",
        sourceOffset,
        destinationOffset,
        size);
  }
  if (!bufferRangeFits(call, "source", source, sourceOffset, size, outError) ||
      !bufferRangeFits(
          call,
          "destination",
          destination,
          destinationOffset,
          size,
          outError))
  {
    return false;
  }
  if (destination->readPending())
  {
    return callRefused(
        call,
        outError,
        "the destination's read has not settled");
  }
  return true;
}

bool validateTextureToBufferCopy(
    const TextureCopySide& source,
    const TextureCopySize& size,
    const Buffer* destination,
    const TextureBufferLayout& layout,
    std::string* outError)
{
  static const char* const call = kTextureToBufferCopy;
  const Texture* texture = source.texture;
  if (texture == nullptr)
    return callRefused(call, outError, "the source texture is null");
  if (destination == nullptr)
    return callRefused(call, outError, "the buffer is null");
  const uint32_t texelBytes = textureFormatBytesPerTexel(texture->format());
  if (texelBytes == 0)
  {
    return callRefused(
        call,
        outError,
        "a compressed texture is not copied to a buffer");
  }
  if (formatHasAspect(texture->format(), TextureAspect::depthOnly) ||
      formatHasAspect(texture->format(), TextureAspect::stencilOnly))
  {
    return callRefused(
        call,
        outError,
        "a depth or stencil texture is not copied to a buffer");
  }
  if (texture->sampleCount() > 1)
  {
    return callRefused(
        call,
        outError,
        "a multisampled texture is not copied to a buffer");
  }
  if (!copySideFits(call, "source", source, size, outError))
    return false;
  if (!destination->hasUsage(BufferUsage::readback))
  {
    return callRefused(
        call,
        outError,
        "only a readback buffer takes a texture's texels");
  }
  if (layout.offset % texelBytes != 0)
  {
    return callRefused(
        call,
        outError,
        "the buffer offset %u is not a multiple of the format's %u bytes a "
        "texel",
        layout.offset,
        texelBytes);
  }
  if (layout.bytesPerRow % 256 != 0)
  {
    return callRefused(
        call,
        outError,
        "bytesPerRow must be a multiple of 256 (got %u)",
        layout.bytesPerRow);
  }
  if (layout.bytesPerRow == 0 &&
      (size.height > 1 || size.depthOrArrayLayers > 1))
  {
    return callRefused(
        call,
        outError,
        "more than one row is copied, so bytesPerRow must be given");
  }
  if (layout.rowsPerImage == 0 && size.depthOrArrayLayers > 1)
  {
    return callRefused(
        call,
        outError,
        "more than one layer or slice is copied, so rowsPerImage must be "
        "given");
  }
  const uint64_t rowBytes = uint64_t(size.width) * texelBytes;
  if (layout.bytesPerRow != 0 && rowBytes > layout.bytesPerRow)
  {
    return callRefused(
        call,
        outError,
        "a row of %u texels takes %llu bytes, more than the bytesPerRow of "
        "%u",
        size.width,
        static_cast<unsigned long long>(rowBytes),
        layout.bytesPerRow);
  }
  if (layout.rowsPerImage != 0 && size.height > layout.rowsPerImage)
  {
    return callRefused(
        call,
        outError,
        "the box's %u rows are more than the rowsPerImage of %u",
        size.height,
        layout.rowsPerImage);
  }
  // To the last texel, as in WebGPU, which counts the rows of a box no texel
  // wide. Past this check the sum cannot wrap.
  const uint64_t imageBytes = uint64_t(layout.bytesPerRow) *
                              layout.rowsPerImage;
  if (size.depthOrArrayLayers != 0 &&
      imageBytes > UINT64_MAX / size.depthOrArrayLayers)
  {
    return callRefused(
        call,
        outError,
        "bytesPerRow times rowsPerImage is too many bytes for %u layers or "
        "slices",
        size.depthOrArrayLayers);
  }
  uint64_t needed = 0;
  if (size.depthOrArrayLayers != 0)
  {
    needed = imageBytes * (size.depthOrArrayLayers - 1);
    if (size.height != 0)
      needed += uint64_t(layout.bytesPerRow) * (size.height - 1) + rowBytes;
  }
  if (layout.offset > destination->size() ||
      needed > destination->size() - layout.offset)
  {
    return callRefused(
        call,
        outError,
        "the texels take %llu bytes at %u, past the buffer's %u bytes",
        static_cast<unsigned long long>(needed),
        layout.offset,
        destination->size());
  }
  if (destination->readPending())
  {
    return callRefused(
        call,
        outError,
        "the destination's read has not settled");
  }
  return true;
}

bool validateBufferRead(
    const Buffer* buffer,
    uint32_t offset,
    uint32_t size,
    std::string* outError)
{
  static const char call[] = "GPUBuffer.read";
  if (buffer == nullptr)
    return callRefused(call, outError, "the buffer is null");
  if (!buffer->hasUsage(BufferUsage::readback))
    return callRefused(call, outError, "only a readback buffer can be read");
  if (offset % 8 != 0 || size % 4 != 0)
  {
    return callRefused(
        call,
        outError,
        "the offset must be a multiple of 8 and the size a multiple of 4 (got "
        "%u and %u)",
        offset,
        size);
  }
  if (size == 0)
    return callRefused(call, outError, "the range is empty");
  if (!bufferRangeFits(call, "buffer", buffer, offset, size, outError))
    return false;
  if (buffer->readPending())
  {
    return callRefused(
        call,
        outError,
        "an earlier read of this buffer has not settled");
  }
  return true;
}

bool validateSamplerDesc(
    const Context* context,
    const SamplerDesc& desc,
    std::string* outError)
{
  char message[192];
  if (desc.minLod > desc.maxLod)
  {
    snprintf(
        message,
        sizeof(message),
        "GPUSampler.new: minLod (%g) > maxLod (%g)",
        desc.minLod,
        desc.maxLod);
    return scriptGuardFailed(message, outError);
  }
  // Every backend caps anisotropy at 16 and takes only powers of two.
  const uint32_t a = desc.maxAnisotropy;
  if (a < 1 || a > 16 || (a & (a - 1)) != 0)
  {
    snprintf(
        message,
        sizeof(message),
        "GPUSampler.new: maxAnisotropy must be a power of two in "
        "[1, 16] (got %u)",
        a);
    return scriptGuardFailed(message, outError);
  }
  // WebGPU refuses anisotropy unless every filter is linear.
  if (a > 1 &&
      (desc.minFilter != Filter::linear || desc.magFilter != Filter::linear ||
       desc.mipmapFilter != Filter::linear))
  {
    snprintf(
        message,
        sizeof(message),
        "GPUSampler.new: maxAnisotropy=%u needs linear min, mag and "
        "mipmap filters",
        a);
    return scriptGuardFailed(message, outError);
  }
  if (a > 1 && context != nullptr && context->featuresKnown() &&
      !context->features().anisotropicFiltering)
  {
    snprintf(
        message,
        sizeof(message),
        "GPUSampler.new: maxAnisotropy=%u requires "
        "anisotropicFiltering feature, which the active backend does "
        "not support",
        a);
    return scriptGuardFailed(message, outError);
  }
  return true;
}

bool validateVertexLayout(
    const Context* context,
    const PipelineDesc& desc,
    std::string* outError)
{
  char message[192];
  if (desc.vertexBufferCount > kMaxVertexBufferSlots)
  {
    snprintf(
        message,
        sizeof(message),
        kGuardVertexLayoutCountFormat,
        desc.vertexBufferCount,
        kMaxVertexBufferSlots);
    return scriptGuardFailed(message, outError);
  }
  // Backends index a fixed attribute table by slot, so an unknown device
  // still gets the portable count rather than no check.
  const uint32_t maxAttributes = context != nullptr && context->featuresKnown()
                                     ? context->features().maxVertexAttributes
                                     : Features{}.maxVertexAttributes;
  for (uint32_t b = 0; b < desc.vertexBufferCount; ++b)
  {
    const VertexBufferLayout& buffer = desc.vertexBuffers[b];
    for (uint32_t i = 0; i < buffer.attributeCount; ++i)
    {
      if (buffer.attributes[i].shaderSlot >= maxAttributes)
      {
        snprintf(
            message,
            sizeof(message),
            "GPUPipeline.new: attribute slot must be 0-%u (got "
            "%u)",
            maxAttributes - 1,
            buffer.attributes[i].shaderSlot);
        return scriptGuardFailed(message, outError);
      }
    }
  }
  return true;
}

bool validateScriptPipeline(
    const Context* context,
    const PipelineDesc& desc,
    std::string* outError)
{
  return validateSampleCount(context, desc.sampleCount, outError) &&
         validateVertexLayout(context, desc, outError) &&
         validateColorTargetFeatures(context, desc, outError) &&
         validateStorageTextureLayouts(
             context,
             desc.bindGroupLayouts,
             desc.bindGroupLayoutCount,
             outError) &&
         validateDrawStageStorage(
             context,
             desc.bindGroupLayouts,
             desc.bindGroupLayoutCount,
             outError) &&
         validateUnclippedDepth(context, desc, outError) &&
         validateMultiview(context, desc, outError);
}

bool validateDrawBase(
    const Context* context,
    const char* call,
    int32_t baseVertex,
    uint32_t firstInstance,
    std::string* outError)
{
  if (context == nullptr || !context->featuresKnown() ||
      context->features().drawBaseInstance ||
      (baseVertex == 0 && firstInstance == 0))
  {
    return true;
  }
  char message[160];
  if (baseVertex != 0)
  {
    snprintf(
        message,
        sizeof(message),
        kGuardBaseVertexFormat,
        call,
        baseVertex);
  }
  else
  {
    snprintf(
        message,
        sizeof(message),
        kGuardFirstInstanceFormat,
        call,
        firstInstance);
  }
  return scriptGuardFailed(message, outError);
}

bool validateComputePipelineDesc(
    const Context* context,
    const ComputePipelineDesc& desc,
    std::string* outError)
{
  if (!validateStorageTextureLayouts(
          context,
          desc.bindGroupLayouts,
          desc.bindGroupLayoutCount,
          outError))
  {
    return false;
  }
  // A recording context learns its device later, which checks again.
  const bool known = context->featuresKnown();
  const Features& features = context->features();
  if (known && !features.computeShaders)
  {
    return scriptGuardFailed(
        "compute shaders are not supported on this device",
        outError);
  }
  if (desc.module == nullptr || desc.entryPoint == nullptr)
  {
    return scriptGuardFailed(
        "a compute pipeline needs a shader module and an entry point",
        outError);
  }
  if (desc.bindGroupLayoutCount > 0 && desc.bindGroupLayouts == nullptr)
  {
    return scriptGuardFailed(
        "a compute pipeline's layout count names layouts it was not given",
        outError);
  }
  char message[192];
  const RstbWorkgroup* workgroup = desc.module->workgroup(desc.entryPoint);
  if (workgroup == nullptr)
  {
    snprintf(
        message,
        sizeof(message),
        "the shader has no compute entry point '%s' with a workgroup",
        desc.entryPoint);
    return scriptGuardFailed(message, outError);
  }
  const uint32_t maxSize[3] = {
      features.maxComputeWorkgroupSizeX,
      features.maxComputeWorkgroupSizeY,
      features.maxComputeWorkgroupSizeZ};
  uint64_t invocations = 1;
  for (int i = 0; i < 3; ++i)
  {
    invocations *= workgroup->size[i];
    if (workgroup->size[i] == 0)
    {
      snprintf(message, sizeof(message), "@workgroup_size %c is 0", 'x' + i);
      return scriptGuardFailed(message, outError);
    }
    if (known && workgroup->size[i] > maxSize[i])
    {
      snprintf(
          message,
          sizeof(message),
          "@workgroup_size %c=%u exceeds the device's %u",
          'x' + i,
          workgroup->size[i],
          maxSize[i]);
      return scriptGuardFailed(message, outError);
    }
  }
  if (known && invocations > features.maxComputeInvocationsPerWorkgroup)
  {
    snprintf(
        message,
        sizeof(message),
        "@workgroup_size makes %llu invocations, past the device's %u",
        static_cast<unsigned long long>(invocations),
        features.maxComputeInvocationsPerWorkgroup);
    return scriptGuardFailed(message, outError);
  }
  // WebGPU counts each variable rounded up to 16, as Metal allocates it.
  uint64_t memory = 0;
  for (uint32_t bytes : workgroup->memory)
    memory += (static_cast<uint64_t>(bytes) + 15u) & ~uint64_t(15);
  if (known && memory > features.maxComputeWorkgroupStorageSize)
  {
    snprintf(
        message,
        sizeof(message),
        "'%s' uses %llu bytes of workgroup variables, past the device's %u",
        desc.entryPoint,
        static_cast<unsigned long long>(memory),
        features.maxComputeWorkgroupStorageSize);
    return scriptGuardFailed(message, outError);
  }
  return validateStageLimits(
             desc.bindGroupLayouts,
             desc.bindGroupLayoutCount,
             outError) &&
         validateLayoutsAgainstBindingMap(
             bindingMapForComputeEntry(desc.module, desc.entryPoint),
             desc.bindGroupLayouts,
             desc.bindGroupLayoutCount,
             outError);
}

// A buffer made with indirect usage that holds `bytes` at `offset`, in whole
// words.
static bool validateIndirectArgs(
    const Buffer* args,
    uint32_t offset,
    uint32_t bytes,
    std::string* outError)
{
  if (args == nullptr || !args->hasUsage(BufferUsage::indirect))
  {
    return scriptGuardFailed(
        "the buffer was made without indirect usage",
        outError);
  }
  char message[128];
  if (offset % 4 != 0)
  {
    snprintf(
        message,
        sizeof(message),
        "offset %u is not a multiple of 4",
        offset);
    return scriptGuardFailed(message, outError);
  }
  if (offset > args->size() || args->size() - offset < bytes)
  {
    snprintf(
        message,
        sizeof(message),
        "the arguments take %u bytes at offset %u, past the buffer's %u",
        bytes,
        offset,
        args->size());
    return scriptGuardFailed(message, outError);
  }
  return true;
}

bool validateDrawIndirect(
    const Context* context,
    const Buffer* args,
    uint32_t offset,
    bool indexed,
    std::string* outError)
{
  if (context->featuresKnown() && !context->features().indirectDraw)
  {
    return scriptGuardFailed(
        "indirect draws are not supported on this device",
        outError);
  }
  return validateIndirectArgs(args, offset, indexed ? 20 : 16, outError);
}

bool validateDispatchIndirect(
    const Context* context,
    const Buffer* counts,
    uint32_t offset,
    std::string* outError)
{
  if (context->featuresKnown() && !context->features().indirectDispatch)
  {
    return scriptGuardFailed(
        "indirect dispatches are not supported on this device",
        outError);
  }
  return validateIndirectArgs(counts, offset, 12, outError);
}

bool validateDispatch(
    const Context* context,
    uint32_t x,
    uint32_t y,
    uint32_t z,
    std::string* outError)
{
  if (!context->featuresKnown())
    return true;
  const uint32_t limit = context->features().maxComputeWorkgroupsPerDimension;
  const uint32_t counts[3] = {x, y, z};
  for (int i = 0; i < 3; ++i)
  {
    if (counts[i] > limit)
    {
      char message[96];
      snprintf(
          message,
          sizeof(message),
          "workgroup count %c=%u exceeds the device's %u",
          'x' + i,
          counts[i],
          limit);
      return scriptGuardFailed(message, outError);
    }
  }
  return true;
}

} // namespace rive::ore
