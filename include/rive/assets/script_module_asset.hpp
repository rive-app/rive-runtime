#ifndef _RIVE_SCRIPT_MODULE_ASSET_HPP_
#define _RIVE_SCRIPT_MODULE_ASSET_HPP_
#include "rive/generated/assets/script_module_asset_base.hpp"
#include "rive/refcnt.hpp"
#include "rive/simple_array.hpp"
#include <string>
#include <vector>

namespace rive
{
class File;

/// A self contained wasm module (VM + bindings + compiled scripts) for one
/// source language, produced by the scripting workspace's compileWasm link.
/// ScriptAssets reference into it by registered module name; the wasm backend
/// instantiates it per file instance.
class ScriptModuleAsset : public ScriptModuleAssetBase
{
public:
  enum class Language : uint32_t
  {
    luau = 0,
    animaScript = 1,
    // No module of its own: a .riv of a library's modules and shaders,
    // which loads from its own file.
    bundle = 2,
  };

  // What every writer names the AnimaScript module asset.
  static constexpr const char* animaScriptName = "scripts_as";

  ScriptModuleAsset();
  ~ScriptModuleAsset() override;

  bool decode(SimpleArray<uint8_t>& data, Factory* factory) override;
  std::string fileExtension() const override
  {
    return isBundle() ? "riv" : "wasm";
  }

  Span<const uint8_t> module() const { return m_module; }

  bool isBundle() const { return language() == (uint32_t)Language::bundle; }
  // Whether the file being read on this thread is a bundle's.
  static bool importingBundle();
  // The file a bundle loaded, null until it arrives.
  File* bundle() const { return m_bundle.get(); }
  // The file's bundles, which hold the libraries this module links to.
  void bundles(std::vector<ScriptModuleAsset*> value)
  {
    m_bundles = std::move(value);
  }
  // Whether a bundle this module may link to has yet to load.
  bool awaitsLibraries() const;
  // Links its libraries into this module, so module() is what runs. False
  // with the reason when one is missing or does not fit.
  bool link(std::string& error);
  // The file to tell when this bundle arrives after the file was read, so
  // the modules waiting on it start.
  void file(File* value) { m_file = value; }
  File* file() const { return m_file; }

private:
  // The module a bundle holds under a library's name, null when none does.
  const ScriptModuleAsset* library(const std::string& name) const;

  SimpleArray<uint8_t> m_module;
  rcp<File> m_bundle;
  std::vector<ScriptModuleAsset*> m_bundles;
  File* m_file = nullptr;
};
} // namespace rive

#endif
