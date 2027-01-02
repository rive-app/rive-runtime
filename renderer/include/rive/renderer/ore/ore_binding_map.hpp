/*
 * Copyright 2026 Rive
 */

#pragma once

// Portable C++ binding map matching the on-disk RSTB schema. Runtime
// parses one of these out of an RSTB sidecar via `fromBlob`; the
// editor-side toolchain produces the blob via `toBlob`.
//
// Usage pattern:
//   ore::BindingMap bm;
//   ore::BindingMap::fromBlob(bytes, size, &bm);
//   uint32_t metalSlot = bm.lookup(group, binding,
//                                  ore::ResourceKind::UniformBuffer,
//                                  ore::BindingMap::Stage::VS);
//
// BindingMap is owned by `ore::Pipeline` — populated at pipeline creation
// from the RSTB sidecar, consumed by each flatten backend's
// `makeBindGroup`. Vulkan/WebGPU construct it for reflection parity but
// never read it at bind time.

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace rive::ore
{

// The cbuffer register a compute shader baked to HLSL reads its workgroup
// count from, which the backend fills at each dispatch. D3D11's last.
constexpr uint32_t kHlslWorkgroupCountRegister = 13;

// ----------------------------------------------------------------------------
// Reserved native slots
//
// Ore reserves a small number of native slots in each backend's slot
// namespace for its own internal machinery (push-constant emulation,
// dynamic-sized storage-buffer length arrays). The binding-map
// allocator must never hand out a user binding at one of these slots, so
// that machinery cannot collide with a slot a user shader has already
// allocated.
//
// Values must agree with the RSTB-emit path in scripting_workspace.
// ----------------------------------------------------------------------------

// Metal `[[buffer(30)]]` reservation. Metal's hardware buffer table is 31
// slots (`MTLBufferTableSize`); reserving the topmost matches Dawn's MSL
// backend convention (`kImmediateBlockBufferSlot`). It holds the sizes of
// runtime sized arrays, see `BindingMap::sizedBindings`, so push constants
// emulated as a buffer would need a slot of their own.
constexpr uint32_t kMetalReservedBufferSlot = 30;

// Maximum buffer slot the binding-map allocator may assign to a user
// binding on Metal. Allocator stops at this; overflow is a hard error.
constexpr uint32_t kMetalMaxUserBufferSlot = kMetalReservedBufferSlot - 1;

// ----------------------------------------------------------------------------
// ResourceKind
//
// Numeric values are the frozen on-disk RSTB schema. Never renumber
// existing variants; new variants append at the next integer.
// ----------------------------------------------------------------------------

enum class ResourceKind : uint8_t
{
  UniformBuffer = 0,
  StorageBufferRO = 1,
  StorageBufferRW = 2,
  SampledTexture = 3,
  StorageTexture = 4,
  Sampler = 5,
  ComparisonSampler = 6,
};

// ----------------------------------------------------------------------------
// TextureViewDim / TextureSampleType
//
// Mirror Dawn's `wgpu::TextureViewDimension` and `wgpu::TextureSampleType`
// (matching numeric values) so the WebGPU backend can cast straight into
// the Dawn enums when building `BindGroupLayoutEntry.texture`. The values
// are what Dawn's frontend validator compares against the shader's reflected
// `BindingInfo` (see `ValidateCompatibilityOfSingleBindingWithLayout` in
// Dawn's `ShaderModule.cpp`).
//
// Carried per-entry in `BindingMap::Entry` for every backend — non-WebGPU
// backends ignore these fields since VK/D3D/Metal descriptor types are
// dimension-agnostic.
//
// Numeric values are frozen on-disk RSTB schema.
// ----------------------------------------------------------------------------

enum class TextureViewDim : uint8_t
{
  Undefined = 0,
  D1 = 1,
  D2 = 2,
  D2Array = 3,
  Cube = 4,
  CubeArray = 5,
  D3 = 6,
};

enum class TextureSampleType : uint8_t
{
  Undefined = 0,
  Float = 1,
  UnfilterableFloat = 2,
  Depth = 3,
  Sint = 4,
  Uint = 5,
};

// ----------------------------------------------------------------------------
// BindingMap
// ----------------------------------------------------------------------------

class BindingMap
{
public:
  // Shader stage index for per-stage slot lookup. Order matches the
  // fixed-width per-stage backend-slot fields in the on-disk RSTB row.
  enum class Stage : uint8_t
  {
    VS = 0,
    FS = 1,
    CS = 2,
  };

  // Stage bitmask bits, frozen RSTB schema.
  static constexpr uint32_t kStageVertex = 1u << 0;
  static constexpr uint32_t kStageFragment = 1u << 1;
  static constexpr uint32_t kStageCompute = 1u << 2;

  // Sentinel for a per-stage slot that the resource is not visible to.
  // The 16-bit width fits every real slot on every backend
  // (Metal: 31, D3D11: 128, GL: ~64).
  static constexpr uint16_t kAbsent = UINT16_MAX;

  // Published files hold this version, so never bump it. A new schema takes
  // an RSTB target id of its own, which older runtimes skip.
  static constexpr uint8_t kBlobVersion = 3;

  // Never bumped either, as above.
  //
  // WebGPU-aligned global-counter-per-kind allocation. v2 made SPIR-V
  // numbering identity — a binding keeps its `@binding` — so two files
  // compiled apart agree on a binding they share.
  static constexpr uint8_t kAllocatorVersion = 2;

  // One row of the binding map. Layout matches the on-disk RSTB row
  // but packed tighter (fewer bits where the semantics allow).
  struct Entry
  {
    uint8_t group;
    uint8_t binding;
    ResourceKind kind;
    uint8_t stageMask;    // Bitwise-OR of kStage* bits.
    uint8_t backendSpace; // D3D12 register space / Vulkan set = group.
    uint16_t backendSlot[3] = {kAbsent, kAbsent, kAbsent}; // [VS, FS, CS]
    // Texture reflection — populated for SampledTexture /
    // StorageTexture kinds; `Undefined` / `false` elsewhere. Consumed
    // by the WebGPU backend's BGL builder to feed Dawn's frontend
    // shader-vs-layout compatibility check. Ignored by VK / D3D /
    // Metal which bind textures via dimension-agnostic descriptors.
    TextureViewDim textureViewDim = TextureViewDim::Undefined;
    TextureSampleType textureSampleType = TextureSampleType::Undefined;
    bool textureMultisampled = false;
    // Buffers only: WGSL size of the block, the smallest range a bind
    // group may bind here. 0 = no minimum.
    uint32_t minBindingSize = 0;
  };

  // Equal ids share one `BindGroupLayout`. Backend scoped, since the id
  // covers native slots.
  struct GroupLayout
  {
    uint8_t group;
    uint64_t layoutId;
  };

  // No baked identity, so the caller derives at runtime.
  static constexpr uint64_t kNoLayoutId = 0;

  // A buffer holding a runtime sized array.
  struct SizedBinding
  {
    uint8_t group;
    uint8_t binding;
  };

  BindingMap() = default;

  // Parse a blob produced by `toBlob` (or by the RSTB-emit path in
  // scripting_workspace). Returns a populated `BindingMap` + `true` on
  // success; empty map + `false` on any size/version mismatch, unless a map
  // of another version lists no entries, which binds nothing. The
  // caller is expected to surface a clear error on failure — never
  // fall back to a different layout silently.
  //
  // First two bytes of the blob are `kBlobVersion` and
  // `kAllocatorVersion`.
  // Serialization (`toBlob`) lives in the tooling-gated portion of the API.
  static bool fromBlob(const uint8_t* data, size_t size, BindingMap* out);

  // Take everything `stage` needs from `other`, dropping what this map
  // held for it. Slots are allocated per module, so a pipeline whose
  // stages compile from different modules can only bind correctly if each
  // stage's rows come from the module that emitted its source.
  //
  // Clears the baked group layout ids, which described the map before the
  // swap and would otherwise intern this as a layout it no longer is.
  enum class StageRows : uint8_t
  {
    // A stage's row joins the first row of its binding.
    perBinding,
    // It joins a row one layout entry can describe with it, else stays apart.
    perResource,
  };
  void replaceStage(
      const BindingMap& other,
      Stage stage,
      StageRows rows = StageRows::perBinding);

  // Per-stage backend-slot lookup. Returns kAbsent when the resource
  // is not in the map, or not visible to the requested stage, or the
  // map entry's kind doesn't match the caller's expected kind.
  //
  // `Sampler` and `ComparisonSampler` are treated as interchangeable
  // — the runtime binding API (both Luau-facing `GPUSampler` and the
  // C++ `BindGroupDesc::SampEntry`) is a single "sampler" category,
  // so the caller can't distinguish them at bind time. The allocator
  // stores whichever kind was declared in WGSL; this helper accepts
  // either side's query.
  //
  // A binding can have several entries; the first of `kind` is used.
  //
  // The single hot path the flatten-backend `makeBindGroup` calls at
  // pipeline-binding time.
  uint16_t lookup(
      uint32_t group,
      uint32_t binding,
      ResourceKind kind,
      Stage stage) const
  {
    const Entry* end = m_entries.data() + m_entries.size();
    for (const Entry* e = findEntry(group, binding);
         e != nullptr && e != end && e->group == group && e->binding == binding;
         ++e)
    {
      const bool kindMatches = e->kind == kind ||
                               ((kind == ResourceKind::Sampler ||
                                 kind == ResourceKind::ComparisonSampler) &&
                                (e->kind == ResourceKind::Sampler ||
                                 e->kind == ResourceKind::ComparisonSampler));
      if (!kindMatches)
        continue;
      const uint32_t stageBit = 1u << static_cast<uint32_t>(stage);
      if ((e->stageMask & stageBit) == 0)
        return kAbsent;
      return e->backendSlot[static_cast<size_t>(stage)];
    }
    return kAbsent;
  }

  size_t size() const { return m_entries.size(); }
  bool empty() const { return m_entries.empty(); }

  // Iteration accessor. Used by every flatten backend's layout
  // builder at pipeline creation time (Vulkan DSL, D3D12 root sig,
  // WebGPU BGL) to walk the map's entries and emit one layout
  // entry per binding. Runtime-available because those builders
  // ship in non-tooling runtimes (`rive_native` without
  // `WITH_RIVE_TOOLS`).
  const Entry& at(size_t i) const { return m_entries[i]; }

  bool declares(ResourceKind kind) const
  {
    for (const Entry& e : m_entries)
    {
      if (e.kind == kind)
        return true;
    }
    return false;
  }

  // Key the runtime's layout intern cache off this.
  uint64_t layoutIdForGroup(uint32_t group) const
  {
    for (const GroupLayout& g : m_groupLayouts)
    {
      if (g.group == group)
        return g.layoutId;
    }
    return kNoLayoutId;
  }

  // Index of entry `i` among the entries sharing its (group, binding).
  uint32_t rowAt(size_t i) const
  {
    uint32_t row = 0;
    while (row < i && m_entries[i - row - 1].group == m_entries[i].group &&
           m_entries[i - row - 1].binding == m_entries[i].binding)
      ++row;
    return row;
  }

  // Keeps the entries `keep(entry, rowAt)` accepts. A group that loses any
  // gets a new layout id derived from the ones kept.
  template <typename Keep> void narrow(Keep&& keep)
  {
    std::vector<uint8_t> changed;
    std::vector<Entry> kept;
    std::vector<uint32_t> keptRows;
    kept.reserve(m_entries.size());
    for (size_t i = 0; i < m_entries.size(); ++i)
    {
      const Entry& e = m_entries[i];
      const uint32_t row = rowAt(i);
      if (keep(e, row))
      {
        kept.push_back(e);
        keptRows.push_back(row);
      }
      else if (
          std::find(changed.begin(), changed.end(), e.group) == changed.end())
        changed.push_back(e.group);
    }
    m_entries = std::move(kept);
    std::vector<GroupLayout> groups;
    for (GroupLayout g : m_groupLayouts)
    {
      const bool lost = g.layoutId != kNoLayoutId &&
                        std::find(changed.begin(), changed.end(), g.group) !=
                            changed.end();
      bool hasRows = false;
      for (size_t i = 0; i < m_entries.size(); ++i)
      {
        const Entry& e = m_entries[i];
        if (e.group != g.group)
          continue;
        hasRows = true;
        if (lost)
          g.layoutId = (g.layoutId ^ (keptRows[i] << 9 | 0x100u | e.binding)) *
                       0x100000001b3ull;
      }
      if (!hasRows)
        continue;
      if (lost && g.layoutId == kNoLayoutId)
        g.layoutId = 1;
      groups.push_back(g);
    }
    m_groupLayouts = std::move(groups);
  }

  // Keeps what `stage` reads, at that stage's slot alone. Group layout ids
  // change, so the clamped map never interns as the layout it came from.
  void clampToStage(Stage stage);

  // Takes `stage` out of the storage rows another stage reads too, for a
  // pipeline that does not run it. Their groups' layout ids change.
  void dropStorageStage(Stage stage);

  // Numbers `kind`'s bindings from 0 in binding order, for a backend that sets
  // them per pipeline. Clears the baked layout ids, which cover the old ones.
  void renumber(ResourceKind kind);

  // The entry of `kind` some stage reads at `slot`, or null.
  const Entry* entryAtSlot(ResourceKind kind, uint16_t slot) const;

  // First entry in `group` whose kind or texture shape differs from another
  // entry on its binding, or null.
  const Entry* sharedBindingConflict(uint32_t group) const;

  // Merges entries on one binding that differ only in block size, keeping the
  // largest.
  void foldSharedBindings();

  // Metal: buffers whose bound sizes this module's shaders read at
  // kMetalReservedBufferSlot, in order. Take each stage's from its own module.
  const std::vector<SizedBinding>& sizedBindings() const
  {
    return m_sizedBindings;
  }

  size_t groupLayoutCount() const { return m_groupLayouts.size(); }
  const GroupLayout& groupLayoutAt(size_t i) const { return m_groupLayouts[i]; }

  // ----------------------------------------------------------------
  // Tooling-only API. Compiled only in builds that define
  // WITH_RIVE_TOOLS (editor, scripting_workspace, unit_tests). The
  // shipped runtime binary has none of this — no std::sort, no
  // serialization, no state flag.
  // ----------------------------------------------------------------
#if defined(WITH_RIVE_TOOLS) || defined(RIVE_ORE_BINDING_MAP_TOOLS)
  // Serialize to the on-disk RSTB sidecar format. Consumed by the
  // RSTB emit path in scripting_workspace; mirrored by fromBlob
  // which is always available at runtime.
  std::vector<uint8_t> toBlob() const;

  // Test / tooling construction: push entries in any order, then
  // finalize to sort into the canonical (group, binding) order.
  void push(const Entry& e)
  {
    m_entries.push_back(e);
    m_finalized = false;
  }

  void finalize();

  void setSizedBindings(std::vector<SizedBinding> sized)
  {
    m_sizedBindings = std::move(sized);
  }

  // Requires `finalize()` first, since the id hashes entries in sorted
  // order. Excludes hasDynamicOffset, which the toolchain cannot see.
  void computeLayoutIds();

  bool isFinalized() const { return m_finalized; }

  // Iteration accessor returning the backing vector — tooling-only
  // because raw vector access is used by RSTB emit / inspectors
  // that may modify via const_cast patterns. Runtime code uses
  // `at(i)` + `size()` above.
  const std::vector<Entry>& entries() const { return m_entries; }

#endif

  // Slot-unaware lookup for callers that want the full entry, e.g. the
  // depth-only sampler pairing scan in the layout builder.
  const Entry* lookupEntry(uint32_t group, uint32_t binding) const
  {
    return findEntry(group, binding);
  }

private:
  // Internal binary search — not tooling-gated because lookup() uses it
  // on the hot runtime path.
  const Entry* findEntry(uint32_t group, uint32_t binding) const
  {
#if defined(WITH_RIVE_TOOLS) || defined(RIVE_ORE_BINDING_MAP_TOOLS)
    assert(m_finalized && "BindingMap::lookup before finalize");
#endif
    auto it = std::lower_bound(
        m_entries.begin(),
        m_entries.end(),
        std::pair<uint32_t, uint32_t>{group, binding},
        [](const Entry& e, const std::pair<uint32_t, uint32_t>& key) {
          return std::pair<uint32_t, uint32_t>{e.group, e.binding} < key;
        });
    if (it == m_entries.end() || it->group != group || it->binding != binding)
    {
      return nullptr;
    }
    return &*it;
  }

  std::vector<Entry> m_entries;
  std::vector<GroupLayout> m_groupLayouts;
  std::vector<SizedBinding> m_sizedBindings;
#if defined(WITH_RIVE_TOOLS) || defined(RIVE_ORE_BINDING_MAP_TOOLS)
  bool m_finalized = false;
#endif
};

// Shared helper for flatten-backend `makeBindGroup` implementations.
// Asserts on missing binding in debug builds; returns kAbsent in release
// so the caller can recover / skip the invalid bind (matches how D3D12
// handles "slot not set" via its slot-mask bitmap).
inline uint16_t lookupBackendSlot(
    const BindingMap& map,
    uint32_t group,
    uint32_t binding,
    ResourceKind kind,
    BindingMap::Stage stage)
{
  uint16_t slot = map.lookup(group, binding, kind, stage);
  assert(
      slot != BindingMap::kAbsent &&
      "BindingMap lookup failed for (group, binding, kind, stage)");
  return slot;
}

// A texture the shader samples through a sampler, from the RSTB's
// texture-sampler pair section.
struct TextureSamplerPair
{
  uint8_t textureGroup;
  uint8_t textureBinding;
  uint8_t samplerGroup;
  uint8_t samplerBinding;

  bool operator==(const TextureSamplerPair& o) const
  {
    return textureGroup == o.textureGroup &&
           textureBinding == o.textureBinding &&
           samplerGroup == o.samplerGroup && samplerBinding == o.samplerBinding;
  }
};

// Samplers whose every pairing reads a depth texture, which WebGPU requires to
// be non-filtering. The WGSL linter shares this so it cannot disagree.
std::vector<uint32_t> depthOnlySamplerBindings(
    const BindingMap& bm,
    const std::vector<TextureSamplerPair>* vertexPairs,
    const std::vector<TextureSamplerPair>* fragmentPairs,
    uint32_t groupIndex);

// Float textures that no sampler reads, which take the unfilterable sample
// type as WebGPU's auto layout gives them, so 32 bit float views can bind.
std::vector<uint32_t> unsampledFloatTextureBindings(
    const BindingMap& bm,
    const std::vector<TextureSamplerPair>* vertexPairs,
    const std::vector<TextureSamplerPair>* fragmentPairs,
    uint32_t groupIndex);

// Pairs WebGPU rejects under that inference: a depth or unfilterable texture
// read through a filtering sampler.
std::vector<TextureSamplerPair> filteringSamplerConflicts(
    const BindingMap& bm,
    const std::vector<TextureSamplerPair>* vertexPairs,
    const std::vector<TextureSamplerPair>* fragmentPairs);

} // namespace rive::ore
