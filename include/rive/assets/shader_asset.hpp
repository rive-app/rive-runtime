#ifndef _RIVE_SHADER_ASSET_HPP_
#define _RIVE_SHADER_ASSET_HPP_
#include "rive/generated/assets/shader_asset_base.hpp"
#include "rive/simple_array.hpp"
#include "rive/span.hpp"
#include <cstdint>
#include <unordered_map>

namespace rive
{
/// Asset holding one compiled shader in RSTB (Rive Shader Table Binary) v4.
/// Each ShaderAsset corresponds 1:1 to a WGSL source. The "table" is the
/// per-backend-target variant table (MSL, HLSL, GLSL, SPIR-V, WGSL passthrough)
/// plus the binding-map and GL-fixup sidecars.
///
/// RSTB v4 layout:
///   Header (8 bytes): magic(u32LE=0x52535442) + version(u16LE=4) +
///                     variant_count(u8) + section_count(u8)
///   Per variant: target(u8) + blob_offset(u32LE) + blob_size(u32LE)
///   Per section: tag(u8) + length(u16LE) + data[length]
///   Blob data section (blob_offset values are relative to this section)
///
/// v4 wraps each source variant in an entry-point container carrying the
/// @vertex/@fragment names (see ore_rstb_entry_container.hpp) so the runtime
/// resolves entry points by name instead of assuming vs_main/fs_main.
///
/// ShaderTarget enum (u8):
///   0 = WGSL passthrough, 1 = GLSL ES3, 2 = MSL, 3 = HLSL SM5, 5 = SPIR-V
///   10..13, 16 = binding-map sidecars (per source target)
///   14, 15 = GL program-link fixup tables (VS, FS)
///   18, 19 = HLSL SM5 numbered per entry point, and each entry's registers
///   20, 21 = MSL numbered per entry point, and each entry's slots
///   22 = each GLSL compute entry's own binding numbers
class ShaderAsset : public ShaderAssetBase
{
public:
  bool decode(SimpleArray<uint8_t>& data, Factory* factory) override
  {
    return decode(Span<const uint8_t>(data.data(), data.size()), factory);
  }

  /// An imported shader stays unindexed, its accessors empty like a missing
  /// shader's, until File::acceptsScript passes its signature.
  bool decode(Span<const uint8_t> data, Factory* factory);
  std::string fileExtension() const override { return "rstb"; }

#ifdef WITH_RIVE_SCRIPTING
  /// Judges the signature by File::acceptsScript from here on.
  void importedWith(bool requireSignedScripts)
  {
    m_imported = true;
    m_requireSignedScripts = requireSignedScripts;
  }

  /// Called once the file has checked every signature it carries; logs
  /// the shader if it stays refused.
  void finishImport();
#endif
  /// Indexes the content once it is accepted; false when malformed.
  bool admit();

  /// Replaces the shader with a bare RSTB container (no signature
  /// envelope) and counts the replacement: a host keeping the shader live
  /// from its source while an editor runs. Scripts see the count through
  /// `version` and build their modules again. False, with the asset
  /// unchanged, when the bytes do not index.
  bool replace(Span<const uint8_t> rstb);
  /// One plus the number of replacements since the file loaded.
  uint32_t version() const { return m_version; }

  /// Returns the blob for the given target, or an empty span if not present.
  /// The span is valid for the lifetime of this asset.
  Span<const uint8_t> findShader(uint8_t target) const;

  /// Texture-sampler pair from shader reflection.
  struct TextureSamplerPair
  {
    uint8_t texGroup;
    uint8_t texBinding;
    uint8_t sampGroup;
    uint8_t sampBinding;
  };

  /// Texture-sampler pairs decoded from the RSTB tagged-section payload.
  Span<const TextureSamplerPair> textureSamplerPairs() const
  {
    if (!m_indexed)
    {
      return {};
    }
    return Span<const TextureSamplerPair>(m_pairs.data(), m_pairs.size());
  }

  /// The RSTB entry bindings section: what each entry point statically
  /// binds, decoded by ore. Empty for bakes that predate it.
  Span<const uint8_t> entryBindings() const
  {
    if (!m_indexed || m_entryBindingsSize == 0)
    {
      return {};
    }
    return Span<const uint8_t>(
        m_bytes.data() + m_entryBindingsOffset,
        m_entryBindingsSize);
  }

  /// The RSTB binding names section: the WGSL name of each bound global,
  /// decoded by ore. Empty for bakes that predate it.
  Span<const uint8_t> bindingNames() const
  {
    if (!m_indexed || m_bindingNamesSize == 0)
    {
      return {};
    }
    return Span<const uint8_t>(
        m_bytes.data() + m_bindingNamesOffset,
        m_bindingNamesSize);
  }

  /// The RSTB workgroups section: each compute entry point's workgroup,
  /// decoded by ore. Empty for a shader without compute.
  Span<const uint8_t> workgroups() const
  {
    if (!m_indexed || m_workgroupsSize == 0)
    {
      return {};
    }
    return Span<const uint8_t>(
        m_bytes.data() + m_workgroupsOffset,
        m_workgroupsSize);
  }

  /// The RSTB fragment outputs section: what each fragment entry point
  /// writes, decoded by ore. Empty when every output is a float.
  Span<const uint8_t> fragmentOutputs() const
  {
    if (!m_indexed || m_fragmentOutputsSize == 0)
    {
      return {};
    }
    return Span<const uint8_t>(
        m_bytes.data() + m_fragmentOutputsOffset,
        m_fragmentOutputsSize);
  }

  /// The decoded RSTB container, for hosts that forward it across a
  /// process or module boundary.
  Span<const uint8_t> rstb() const
  {
    if (!m_indexed)
    {
      return {};
    }
    return Span<const uint8_t>(m_bytes.data(), m_bytes.size());
  }

private:
  bool accepted() const;
  bool index();
#ifdef WITH_RIVE_SCRIPTING
  void logRefusal();
#endif

  SimpleArray<uint8_t> m_bytes;
  bool m_indexed = false;
  uint32_t m_version = 1;
#ifdef WITH_RIVE_SCRIPTING
  bool m_imported = false;
  bool m_requireSignedScripts = false;
  bool m_importFinished = false;
  bool m_refusalLogged = false;
#endif

  struct ShaderVariant
  {
    uint32_t offset; // absolute byte offset into m_bytes
    uint32_t size;
  };
  // key = target
  std::unordered_map<uint8_t, ShaderVariant> m_index;

  std::vector<TextureSamplerPair> m_pairs;
  size_t m_entryBindingsOffset = 0;
  size_t m_entryBindingsSize = 0;
  size_t m_bindingNamesOffset = 0;
  size_t m_bindingNamesSize = 0;
  size_t m_workgroupsOffset = 0;
  size_t m_workgroupsSize = 0;
  size_t m_fragmentOutputsOffset = 0;
  size_t m_fragmentOutputsSize = 0;
};
} // namespace rive

#endif
