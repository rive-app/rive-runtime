#include "rive/assets/script_module_asset.hpp"
#include "rive/file.hpp"
#include "rive/signed_content_header.hpp"
#include "rive/wasm/wasm_link.hpp"

using namespace rive;

#ifdef WITH_RIVE_SCRIPT_LIBRARIES
// A bundle holds no bundle, or a crafted file nests them without end.
static thread_local bool t_importingBundle = false;
#endif

bool ScriptModuleAsset::importingBundle()
{
#ifdef WITH_RIVE_SCRIPT_LIBRARIES
  return t_importingBundle;
#else
  return false;
#endif
}

// Out of line: the header only names File.
ScriptModuleAsset::ScriptModuleAsset() = default;
ScriptModuleAsset::~ScriptModuleAsset() = default;

bool ScriptModuleAsset::decode(SimpleArray<uint8_t>& data, Factory* factory)
{
  if (isBundle())
  {
#ifdef WITH_RIVE_SCRIPT_LIBRARIES
    if (t_importingBundle)
    {
      return false;
    }
    t_importingBundle = true;
    // A file of its own, so it is read and checked as any other.
    m_bundle = File::import(
        Span<const uint8_t>(data.data(), data.size()),
        factory,
        nullptr,
        (FileAssetLoader*)nullptr,
        nullptr,
        m_file != nullptr && m_file->requiresSignedScripts());
    t_importingBundle = false;
    // One a waiting module does not link with is refused as one unread.
    return m_bundle != nullptr &&
           (m_file == nullptr || m_file->startWaitingScripts());
#else
    return false;
#endif
  }
#ifdef WITH_RIVE_SCRIPTING
  SignedContentHeader header(Span<const uint8_t>(data.data(), data.size()));
  if (!header.isValid())
  {
    return false;
  }

  auto module = header.content();
  m_module = SimpleArray<uint8_t>(module.data(), module.size());
#endif
  return true;
}

bool ScriptModuleAsset::awaitsLibraries() const
{
#ifdef WITH_RIVE_SCRIPT_LIBRARIES
  if (!wasmModuleLinks(m_module))
  {
    return false;
  }
  for (const ScriptModuleAsset* bundle : m_bundles)
  {
    if (bundle->bundle() == nullptr)
    {
      return true;
    }
  }
#endif
  return false;
}

const ScriptModuleAsset* ScriptModuleAsset::library(
    const std::string& name) const
{
  for (const ScriptModuleAsset* bundle : m_bundles)
  {
    if (bundle->bundle() == nullptr)
    {
      continue;
    }
    for (const auto& asset : bundle->bundle()->assets())
    {
      if (asset->is<ScriptModuleAsset>() && asset->uniqueName() == name)
      {
        return asset->as<ScriptModuleAsset>();
      }
    }
  }
  return nullptr;
}

bool ScriptModuleAsset::link(std::string& error)
{
#ifdef WITH_RIVE_SCRIPTING
  if (!wasmModuleLinks(m_module))
  {
    return true;
  }
#ifdef WITH_RIVE_SCRIPT_LIBRARIES
  // Two bundles may hold one library, which links once.
  std::vector<WasmLibrary> modules;
  for (const WasmLibraryPin& pin : wasmModuleLibraries(m_module))
  {
    const ScriptModuleAsset* found = library(pin.name);
    if (found == nullptr)
    {
      error = "library " + pin.name + " is in none of the file's bundles";
      return false;
    }
    modules.push_back({found->module(), pin.name});
  }
  std::vector<uint8_t> linked;
  if (!linkWasmModules(
          m_module,
          Span<const WasmLibrary>(modules.data(), modules.size()),
          linked,
          error))
  {
    return false;
  }
  m_module = SimpleArray<uint8_t>(linked.data(), linked.size());
#else
  error = "it links libraries, which this runtime is built without";
  return false;
#endif
#endif
  return true;
}
