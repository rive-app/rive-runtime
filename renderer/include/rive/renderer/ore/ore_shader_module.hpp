/*
 * Copyright 2025 Rive
 */

#pragma once

#include "rive/renderer/gpu_resource.hpp"
#include "utils/lite_rtti.hpp"
#include "rive/renderer/ore/ore_binding_map.hpp"
#include "rive/renderer/ore/ore_rstb_entry_bindings.hpp"
#include "rive/renderer/ore/ore_rstb_fragment_outputs.hpp"
#include "rive/renderer/ore/ore_rstb_workgroups.hpp"
#include "rive/renderer/ore/ore_types.hpp"

#include <cassert>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rive::ore
{

class Context;

class ShaderModule : public rive::gpu::GPUResource,
                     public ENABLE_LITE_RTTI(ShaderModule)
{
public:
  /// Texture-sampler pair from RSTB shader reflection.
  /// Records which texture binding is paired with which sampler binding
  /// in the shader's sampling expressions. Used by the GL backend to bind
  /// sampler objects to the correct texture unit.
  using TextureSamplerPair = ore::TextureSamplerPair;

  std::vector<TextureSamplerPair> m_textureSamplerPairs;
  std::vector<RstbEntryBindings> m_entryBindings;

  // What the named entry point binds, null without per entry use. A module
  // of one entry answers for any name, as GL compiles each one as main.
  const RstbEntryBindings* entryBindings(const char* name) const
  {
    if (m_entryBindings.size() == 1)
      return &m_entryBindings[0];
    if (name == nullptr)
      return nullptr;
    for (const RstbEntryBindings& e : m_entryBindings)
    {
      if (e.name == name)
        return &e;
    }
    return nullptr;
  }

  std::vector<RstbWorkgroup> m_workgroups;

  // The named compute entry point's workgroup, null when the bake carried
  // none for it.
  const RstbWorkgroup* workgroup(const char* name) const
  {
    if (name == nullptr)
      return nullptr;
    for (const RstbWorkgroup& w : m_workgroups)
    {
      if (w.name == name)
        return &w;
    }
    return nullptr;
  }

  std::vector<RstbFragmentOutputs> m_fragmentOutputs;

  // What the named fragment entry point writes, null when the bake recorded
  // none for it and its outputs are floats. A module of one answers for any
  // name, as entryBindings does.
  const RstbFragmentOutputs* fragmentOutputs(const char* name) const
  {
    if (m_fragmentOutputs.size() == 1)
      return &m_fragmentOutputs[0];
    if (name == nullptr)
      return nullptr;
    for (const RstbFragmentOutputs& e : m_fragmentOutputs)
    {
      if (e.name == name)
        return &e;
    }
    return nullptr;
  }

  // True when the bake recorded rows, as it does when variables share a
  // binding.
  bool entryRowsKnown() const
  {
    return !m_entryBindings.empty() && m_entryBindings[0].rowsKnown;
  }

  // What the named entry point samples, every entry's pairs without a name
  // or for older bakes.
  const std::vector<TextureSamplerPair>& samplerPairs(const char* entry) const
  {
    const RstbEntryBindings* use = entry != nullptr ? entryBindings(entry)
                                                    : nullptr;
    return use != nullptr && use->pairsKnown ? use->pairs
                                             : m_textureSamplerPairs;
  }

  // (group, binding) → per-backend native slot map for this shader's
  // resources. Parsed from the RSTB binding-map sidecar by each
  // backend's `makeShaderModule` (via `applyBindingMapFromDesc`
  // below). Consumed by `Pipeline`, which copies it from its vertex /
  // fragment modules at construction.
  BindingMap m_bindingMap;

  // Where an HLSL or GLSL compute entry reads its bindings, where its bake
  // numbered them per entry. Layouts still come from m_bindingMap, the file's.
  std::optional<BindingMap> m_entryRegisters;

  const BindingMap& hlslRegisters() const
  {
    return m_entryRegisters ? *m_entryRegisters : m_bindingMap;
  }

  // The slots each entry of an MSL module reads its bindings from, by the
  // entry's physical name, where its bake numbered them per entry.
  struct EntrySlots
  {
    std::string entry;
    BindingMap slots;
  };
  std::vector<EntrySlots> m_entrySlots;

  // Where `entry` reads its bindings in a bake numbered per entry, null
  // where it reads at m_bindingMap's.
  const BindingMap* entryRegisters(const char* entry) const
  {
    if (m_entryRegisters)
      return &*m_entryRegisters;
    for (const EntrySlots& e : m_entrySlots)
    {
      if (entry != nullptr && e.entry == entry)
        return &e.slots;
    }
    return nullptr;
  }

#ifdef TRACK_RIVE_SHADER_ID
  uint32_t m_shaderAssetId = 0;
  uint32_t shaderAssetId() const { return m_shaderAssetId; }
#endif

  // Helper for backend `makeShaderModule` paths: parse the binding-map
  // sidecar bytes (`desc.bindingMapBytes`) into `m_bindingMap`. The
  // sidecar is mandatory; runtime backends rely on it to translate
  // `@group/@binding` to native slots.
  void applyBindingMapFromDesc(const ShaderModuleDesc& desc)
  {
    assert(
        desc.bindingMapBytes != nullptr && desc.bindingMapSize > 0 &&
        "ShaderModuleDesc::bindingMapBytes is required");
    const bool ok = BindingMap::fromBlob(
        desc.bindingMapBytes,
        desc.bindingMapSize,
        &m_bindingMap);
    assert(ok && "binding-map sidecar failed to parse");
    (void)ok;
    if (desc.entryRegisterBytes != nullptr)
    {
      const bool parsed = BindingMap::fromBlob(
          desc.entryRegisterBytes,
          desc.entryRegisterSize,
          &m_entryRegisters.emplace());
      assert(parsed && "entry register sidecar failed to parse");
      (void)parsed;
    }
    std::vector<RstbEntryView> slots;
    parsePerEntryContainer(desc.entrySlotBytes, desc.entrySlotSize, slots);
    m_entrySlots.clear();
    for (const RstbEntryView& entry : slots)
    {
      EntrySlots& added = m_entrySlots.emplace_back();
      added.entry = entry.physical;
      const bool parsed = BindingMap::fromBlob(
          entry.source,
          entry.sourceSize,
          &added.slots);
      assert(parsed && "entry slot sidecar failed to parse");
      (void)parsed;
    }
    applyGLFixupFromDesc(desc);
    m_textureSamplerPairs.clear();
    for (uint32_t i = 0; i + 4 <= desc.texSamplerPairSize; i += 4)
    {
      const uint8_t* p = desc.texSamplerPairBytes + i;
      m_textureSamplerPairs.push_back({p[0], p[1], p[2], p[3]});
    }
    decodeEntryBindings(
        desc.entryBindingBytes,
        desc.entryBindingSize,
        m_entryBindings);
    decodeWorkgroups(
        desc.workgroupBytes,
        desc.workgroupBytesSize,
        m_workgroups);
    decodeFragmentOutputs(
        desc.fragmentOutputBytes,
        desc.fragmentOutputBytesSize,
        m_fragmentOutputs);
#ifdef TRACK_RIVE_SHADER_ID
    m_shaderAssetId = desc.shaderAssetId;
#endif
  }

  // One entry in the GL program-link fixup table: tells the runtime
  // which GL binding point / texture unit each named uniform should
  // land on, letting `oreGLFixupProgramBindings` call
  // `glUniformBlockBinding` / `glUniform1i` without parsing the
  // emitted GLSL names at runtime.
  struct GLFixupEntry
  {
    enum class Kind : uint8_t
    {
      UBOBlock = 0,
      SamplerUniform = 1,
      // One sampler's own uniform of a texture its entry point samples
      // through several.
      SamplerTwin = 2,
    };
    Kind kind;
    // As the file numbers it; each program maps it to a number of its own.
    uint8_t slot;
    std::string name;
    // What a sampler twin reads.
    TextureSamplerPair pair{};
  };

  // Parsed fixup table. Populated from the stage's RSTB sidecar (target
  // 14 = VS, target 15 = FS, target 24 = compute). Empty for non-GL backends,
  // where these sidecars are not part of the variant set.
  // `oreGLFixupProgramBindings` iterates both stages' tables at
  // `glLinkProgram` time.
  std::vector<GLFixupEntry> m_glFixup;

  // The RSTB GL fixup blob: version(u8) = 1, count(u16), then per entry
  // kind(u8), slot(u8), name_len(u16), name, and a sampler twin's four pair
  // bytes. Rows already decoded stay in `out` when the blob ends early.
  static bool parseGLFixup(
      const uint8_t* bytes,
      uint32_t size,
      std::vector<GLFixupEntry>* out)
  {
    if (bytes == nullptr || size < 3)
      return false;
    const uint8_t* p = bytes;
    const uint8_t* end = p + size;
    if (*p++ != 1) // version
      return false;
    uint16_t count = uint16_t(p[0]) | (uint16_t(p[1]) << 8);
    p += 2;
    if (out != nullptr)
      out->reserve(out->size() + count);
    for (uint16_t i = 0; i < count; ++i)
    {
      if (end - p < 4)
        return false;
      const auto kind = static_cast<GLFixupEntry::Kind>(p[0]);
      const uint8_t slot = p[1];
      const uint16_t nameLen = uint16_t(p[2]) | (uint16_t(p[3]) << 8);
      p += 4;
      const bool twin = kind == GLFixupEntry::Kind::SamplerTwin;
      const int rest = nameLen + (twin ? 4 : 0);
      if (kind > GLFixupEntry::Kind::SamplerTwin || end - p < rest)
        return false;
      if (out != nullptr)
      {
        GLFixupEntry e;
        e.kind = kind;
        e.slot = slot;
        e.name.assign(reinterpret_cast<const char*>(p), nameLen);
        if (twin)
        {
          const uint8_t* pair = p + nameLen;
          e.pair = {pair[0], pair[1], pair[2], pair[3]};
        }
        out->push_back(std::move(e));
      }
      p += rest;
    }
    return p == end;
  }

  static std::vector<uint8_t> encodeGLFixup(
      const std::vector<GLFixupEntry>& entries)
  {
    std::vector<uint8_t> blob;
    blob.push_back(1); // version
    uint16_t count = static_cast<uint16_t>(entries.size());
    blob.push_back(count & 0xFF);
    blob.push_back((count >> 8) & 0xFF);
    for (const GLFixupEntry& e : entries)
    {
      blob.push_back(static_cast<uint8_t>(e.kind));
      blob.push_back(e.slot);
      uint16_t nameLen = static_cast<uint16_t>(e.name.size());
      blob.push_back(nameLen & 0xFF);
      blob.push_back((nameLen >> 8) & 0xFF);
      blob.insert(blob.end(), e.name.begin(), e.name.end());
      if (e.kind == GLFixupEntry::Kind::SamplerTwin)
      {
        blob.insert(
            blob.end(),
            {e.pair.textureGroup,
             e.pair.textureBinding,
             e.pair.samplerGroup,
             e.pair.samplerBinding});
      }
    }
    return blob;
  }

  // Helper: parse `desc.glFixupBytes` into `m_glFixup`. No-op when the
  // sidecar is absent or malformed.
  void applyGLFixupFromDesc(const ShaderModuleDesc& desc)
  {
    const size_t kept = m_glFixup.size();
    if (!parseGLFixup(desc.glFixupBytes, desc.glFixupSize, &m_glFixup))
      m_glFixup.erase(m_glFixup.begin() + kept, m_glFixup.end());
  }

  virtual ~ShaderModule() = default;

protected:
  friend class Context;
  friend class Pipeline;

  ShaderModule() : rive::gpu::GPUResource(nullptr) {}
  ShaderModule(rcp<rive::gpu::GPUResourceManager> manager)
      : rive::gpu::GPUResource(std::move(manager))
  {}
};

} // namespace rive::ore
