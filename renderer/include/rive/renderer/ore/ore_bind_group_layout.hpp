/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/gpu_resource.hpp"
#include "utils/lite_rtti.hpp"
#include "rive/renderer/ore/ore_types.hpp"
#include "rive/renderer/ore/ore_binding_map.hpp"

#include <string>
#include <vector>

namespace rive::ore
{

class Context;
class ContextMetal;
class ContextGL;
class ContextD3D11;
class ShaderModule;

// Public Ore type — created via `Context::makeBindGroupLayout`. Carries the
// user-supplied entries plus per-backend baked layout handles.
//
// Lifetime: outlives any `Pipeline` or `BindGroup` that references it.
// `Pipeline` holds `rcp<BindGroupLayout> m_layouts[kMaxBindGroups]`;
// `BindGroup` holds `rcp<BindGroupLayout> m_layoutRef`.
class BindGroupLayout : public rive::gpu::GPUResource,
                        public ENABLE_LITE_RTTI(BindGroupLayout)
{
public:
  uint32_t groupIndex() const { return m_groupIndex; }
  const std::vector<BindGroupLayoutEntry>& entries() const { return m_entries; }

  // True if entry for `binding` (within this layout's group) is a UBO
  // declared with `hasDynamicOffset = true`.
  bool hasDynamicOffset(uint32_t binding) const;

  // Find the entry for a given binding. Returns nullptr if not present.
  const BindGroupLayoutEntry* findEntry(uint32_t binding) const;

  virtual ~BindGroupLayout() = default;

protected:
  friend class Context;
  friend class ContextMetal;
  friend class ContextGL;
  friend class ContextD3D11;

  BindGroupLayout() : rive::gpu::GPUResource(nullptr) {}

  BindGroupLayout(rcp<rive::gpu::GPUResourceManager> manager)
      : rive::gpu::GPUResource(std::move(manager))
  {}

  uint32_t m_groupIndex = 0;
  std::vector<BindGroupLayoutEntry> m_entries;

  // Context back-pointer for deferred-destruction routing. Weak ref.
  Context* m_context = nullptr;
};

// A pipeline binds a group only where its layout has entries, as in WebGPU,
// where an empty layout counts as none.
inline bool hasEntries(const rcp<BindGroupLayout>& layout)
{
  return layout != nullptr && !layout->entries().empty();
}

// Binding map covering both stages of a pipeline. When the two stages come
// from different modules, each stage's rows come from the module that
// compiled it — a single module's map only describes its own slots, so
// taking the vertex module's word for the fragment stage misbinds it.
//
// Either module may be null (depth-only pipelines pass no fragment).
BindingMap bindingMapForStages(
    const ShaderModule* vertex,
    const ShaderModule* fragment);

// Whether both stages' modules record what their entry points bind; older
// bakes do not.
bool entryUseKnown(
    const ShaderModule* vertex,
    const char* vertexEntry,
    const ShaderModule* fragment,
    const char* fragmentEntry);

// What a pipeline's entry points statically bind, as WebGPU's layout 'auto'
// derives; whole files for modules baked without per entry use.
BindingMap bindingMapForEntries(
    const ShaderModule* vertex,
    const char* vertexEntry,
    const ShaderModule* fragment,
    const char* fragmentEntry);

// The stages whose slots in `bindingMapForEntries`' map are only what their
// entry point binds; an older bake's stage keeps its whole file's.
uint8_t stagesNarrowedToEntries(
    const ShaderModule* vertex,
    const char* vertexEntry,
    const ShaderModule* fragment,
    const char* fragmentEntry);

// Moves a pipeline's map from the file's numbers, which layouts keep, to the
// registers each stage's entry reads, where a bake numbered them per entry.
void applyEntryRegisters(
    BindingMap& map,
    const ShaderModule* vertex,
    const char* vertexEntry,
    const ShaderModule* fragment,
    const char* fragmentEntry,
    const ShaderModule* compute,
    const char* computeEntry);

// The pairs a pipeline's entry points sample, unioned since each GLSL entry
// point knows only its own.
std::vector<TextureSamplerPair> pipelineSamplerPairs(const PipelineDesc& desc);

// Walk a BindingMap for the given group, populating layout entries with
// kind / visibility / texture metadata / native slots.
//
// Returns what the group needs, which may exceed `maxEntries`. Nothing past
// that is written, so a short buffer must size up and call again.
//
// `dynamicUBOBindings` (optional): array of WGSL @binding values within
// `groupIndex` whose UBO entries should set `hasDynamicOffset = true`.
uint32_t populateBindGroupLayoutEntries(
    BindGroupLayoutEntry* entries,
    uint32_t maxEntries,
    const BindingMap& bindingMap,
    uint32_t groupIndex,
    const uint32_t* dynamicUBOBindings = nullptr,
    uint32_t dynamicUBOCount = 0);

uint32_t populateBindGroupLayoutEntriesFromShader(
    BindGroupLayoutEntry* entries,
    uint32_t maxEntries,
    const ShaderModule* shader,
    uint32_t groupIndex,
    const uint32_t* dynamicUBOBindings = nullptr,
    uint32_t dynamicUBOCount = 0);

// What a compute entry point binds, at its compute slots.
BindingMap bindingMapForComputeEntry(
    const ShaderModule* module,
    const char* entry);

// Derive the group's entries from a binding map and build the layout via
// `Context::makeBindGroupLayout`. Pass the map from `bindingMapForStages`
// for a pipeline whose stages live in different modules. The pair-source
// modules supply texture-sampler pairs so samplers used only on depth
// textures declare non-filtering, which WebGPU requires; pass every module
// the map was merged from, and the entry points it was narrowed to.
rcp<BindGroupLayout> makeBindGroupLayoutFromBindingMap(
    Context& ctx,
    const BindingMap& bindingMap,
    uint32_t groupIndex,
    const uint32_t* dynamicUBOBindings = nullptr,
    uint32_t dynamicUBOCount = 0,
    const ShaderModule* vertexPairSource = nullptr,
    const ShaderModule* fragmentPairSource = nullptr,
    const char* vertexEntry = nullptr,
    const char* fragmentEntry = nullptr);

// Whole file layout of one group; `fragment` is the fragment stage's file if
// separate. Null when variables sharing a binding differ in kind or shape.
rcp<BindGroupLayout> makeBindGroupLayoutFromShader(
    Context& ctx,
    const ShaderModule* shader,
    uint32_t groupIndex,
    const uint32_t* dynamicUBOBindings = nullptr,
    uint32_t dynamicUBOCount = 0,
    const ShaderModule* fragment = nullptr);

// Validate user-supplied layouts against the shader's reflected binding map.
//
// Walks every entry in `bindingMap` and confirms the layout for that group
// declares a matching entry: same WGSL @binding, kind, visibility >=
// shader's stageMask, texture dim/sample type compatible.
//
// Returns true on success. On failure, populates `*outError` with a human-
// readable diagnostic and returns false. Never asserts.
bool validateLayoutsAgainstBindingMap(
    const BindingMap& bindingMap,
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    std::string* outError);

// The same for a draw's layouts, held to the stages its own entry points read
// each binding from where the bake records them, as WebGPU holds them.
bool validatePipelineLayouts(
    const PipelineDesc& desc,
    const BindingMap& map,
    std::string* outError);

// Buffers, textures and samplers each number their native slots apart.
enum class SlotSpace : uint8_t
{
  none,
  buffer,
  texture,
  sampler,
};
SlotSpace slotSpace(BindingKind kind);
SlotSpace slotSpace(ResourceKind kind);

// Whether a backend binds at the layouts' native slots or resolves each
// binding through the bound pipeline.
enum class LayoutSlots : uint8_t
{
  bound,
  ignored,
};

// How many registers of `entry`'s kind a shader baked to HLSL can bind, by
// Direct3D 11's counts. Our own cbuffers take those from
// kHlslDrawBaseRegister up.
uint32_t hlslRegisterLimit(const BindingMap::Entry& entry);

// Past its kind's count a register binds nothing or collides with our own.
bool validateRegisterLimits(
    const BindingMap& map,
    uint32_t (*limitOf)(const BindingMap::Entry&),
    const char* backend,
    std::string* outError);

// How many binding points a GL context has for each kind our GLSL numbers.
struct GLBindingPoints
{
  uint32_t uniformBuffers = 0;
  uint32_t storageBuffers = 0;
  uint32_t textureUnits = 0;
  uint32_t imageUnits = 0;
};

// GL ignores a bind past its points, which leaves the shader reading what sits
// on point 0. Only the stages of `stageMask` are held to it.
bool validateGLBindingPoints(
    const BindingMap& map,
    const GLBindingPoints& points,
    uint8_t stageMask,
    std::string* outError);

// A layout reflected from another shader may number its slots differently
// from the pipeline's, which a backend binding layout slots cannot survive.
bool validateLayoutSlots(
    const BindingMap& bindingMap,
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    std::string* outError);

// How far a backend's native slot numbers reach: a stage on Metal and
// Direct3D, a descriptor set on Vulkan, a resource kind of the pipeline on GL.
enum class NativeSlotScope : uint8_t
{
  perStage,
  perGroup,
  perKind,
};

// A pipeline whose stages come from different modules draws its slots from
// two independent allocator runs, so where a backend shares a slot namespace
// across stages the two runs can put different bindings on the same slot.
// Nothing downstream can tell them apart, so reject it here naming both.
//
// No-op for single-module pipelines, whose one allocator run cannot collide.
bool validateSplitStageSlots(
    bool stagesCompiledApart,
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    NativeSlotScope scope,
    std::string* outError);

// The same check on the pipeline's map, for backends that bind through it.
bool validateSplitStageSlots(
    bool stagesCompiledApart,
    const BindingMap& mergedMap,
    NativeSlotScope scope,
    std::string* outError);

// Two files can declare one `(group, binding)` as different things — a UBO
// in the vertex, a texture in the fragment. Merging keeps one of them, and
// the layout is then built from a row the other stage disagrees with, so the
// stage that lost reads whatever the winner bound. Compare the maps before
// they are flattened and name the disagreement.
bool validateStagesAgree(
    const BindingMap& vertexMap,
    const BindingMap& fragmentMap,
    std::string* outError);

// Color outputs require a fragment shader.
bool validateColorRequiresFragment(
    uint32_t colorCount,
    bool hasFragmentModule,
    std::string* outError);

// WebGPU's rules for an integer color target: no blending, a u32 output of
// enough components, and no integer output to any other format. One sample,
// as GLES 3.0 multisamples no integer format.
bool validateColorTargets(const PipelineDesc& desc, std::string* outError);

// Whether a shader's binding map declares a storage texture a device with
// `features` lacks.
inline bool declaresMissingStorageTexture(
    const Features& features,
    const uint8_t* mapBytes,
    size_t mapSize)
{
  if (features.storageTextures && features.storageTextureRead)
    return false;
  BindingMap map;
  if (mapSize == 0 || !BindingMap::fromBlob(mapBytes, mapSize, &map))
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

// A layout declares an integer texture only where the pipeline's entry points
// do, and the same kind of one, and a storage texture of the format and access
// they declare.
bool validateTextureLayouts(const PipelineDesc& desc, std::string* outError);

// WebGPU's per stage limits, counted as Dawn counts them, and its ban on a
// writable storage buffer in the vertex stage. Also refuses a storage texture.
bool validateStageLimits(
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    std::string* outError);

// The device runs compute, the module has the entry point with a workgroup
// inside the device's limits, and the layouts cover what it binds.
bool validateComputePipelineDesc(
    const Context* context,
    const ComputePipelineDesc& desc,
    std::string* outError);

// Workgroup counts within the device's limit.
bool validateDispatch(
    const Context* context,
    uint32_t x,
    uint32_t y,
    uint32_t z,
    std::string* outError);

// A buffer made with indirect usage that holds a draw's arguments, 16 bytes
// or 20 when `indexed`, at `offset` in whole words. The counts in them are
// the GPU's to read, so nothing checks those.
bool validateDrawIndirect(
    const Context* context,
    const Buffer* args,
    uint32_t offset,
    bool indexed,
    std::string* outError);

// As validateDrawIndirect, for the 12 bytes of a dispatch's three counts.
bool validateDispatchIndirect(
    const Context* context,
    const Buffer* counts,
    uint32_t offset,
    std::string* outError);

// Every backend's `makePipeline` runs the same checks on the pipeline's
// `m_bindingMap`; only `scope` and `layoutSlots` differ.
bool validatePipelineDesc(
    const PipelineDesc& desc,
    const BindingMap& mergedMap,
    NativeSlotScope scope,
    LayoutSlots layoutSlots,
    std::string* outError);

// Whether the caller binds a group's storage buffers, or its storage
// textures. A backend that does not must refuse them, or the shader reads or
// writes one nobody bound.
enum class StorageBinding : uint8_t
{
  refused,
  bound,
};

// A layout holds a storage texture only as a bake declares one.
bool validateStorageTextureEntries(
    const BindGroupLayoutDesc& desc,
    std::string* outError);

// WebGPU's rules for a view, for every backend, the recorder and both script
// lanes. Fills a zero mip count with the rest of the texture and a zero layer
// count with one layer, a cube's six, or the rest of an array.
bool validateTextureViewDesc(TextureViewDesc* desc, std::string* outError);

// A zero in `size` becomes the rest of the source's level from its origin.
void fillTextureCopySize(const TextureCopySide& source, TextureCopySize* size);

// WebGPU's rules for copying a box of texels between two texture levels,
// for every backend, the recorder and the script lane.
bool validateTextureCopy(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size,
    std::string* outError);

// Whether a copy validateTextureCopy accepted takes in blocks that reach past
// one level's texels and not the other's, which needs
// features().textureCopyPastLevelEdge.
bool textureCopyPassesLevelEdge(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size);

// WebGPU's rules for copying bytes between two buffers, with our usages in
// place of its copy flags: out of a storage or an indirect buffer, into one
// of those or a readback buffer whose read is not pending.
bool validateBufferCopy(
    const Buffer* source,
    uint32_t sourceOffset,
    const Buffer* destination,
    uint32_t destinationOffset,
    uint32_t size,
    std::string* outError);

// WebGPU's rules for copying a box of texels into a buffer, of the formats and
// buffers Ore takes: an uncompressed color texture of one sample into a
// readback buffer with no read pending.
bool validateTextureToBufferCopy(
    const TextureCopySide& source,
    const TextureCopySize& size,
    const Buffer* destination,
    const TextureBufferLayout& layout,
    std::string* outError);

// WebGPU's rules for mapping a range to read: a readback buffer with no read
// pending, an offset on a multiple of 8 and a size on a multiple of 4. An
// empty range is refused as well.
bool validateBufferRead(
    const Buffer* buffer,
    uint32_t offset,
    uint32_t size,
    std::string* outError);

// Every backend's `makeBindGroup` runs this before touching native objects,
// so a group Dawn refuses, or a UBO shorter than its block, fails everywhere.
// `float32Filterable` is the device's feature, true where replay decides.
// `maxUniformBinding` is its `maxUniformBufferSize`, left out where not known.
bool validateBindGroupDesc(
    const BindGroupDesc& desc,
    std::string* outError,
    StorageBinding storageBinding = StorageBinding::refused,
    StorageBinding storageTextures = StorageBinding::refused,
    bool float32Filterable = false,
    uint32_t maxUniformBinding = UINT32_MAX);

} // namespace rive::ore
