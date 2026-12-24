#ifdef WITH_RIVE_SCRIPTING_LUAU
#include "rive/lua/luau_runtime.hpp"
#include "rive/lua/rive_lua_libs.hpp"
#include "rive/file.hpp"

#include <type_traits>

using namespace rive;

namespace
{
class LuauEngine final : public LuauRuntime
{
public:
  /// Uses the host context when provided and otherwise owns the default runtime
  /// context.
  rcp<ScriptingVM> create(
      Factory* factory,
      std::unique_ptr<ScriptingContext> context,
      uint64_t endpoint) override
  {
    if (!context)
    {
      context = std::make_unique<CPPRuntimeScriptingContext>(factory);
      context->cloudEndpoint(endpoint);
    }
    return make_rcp<ScriptingVM>(std::move(context));
  }
};
} // namespace

LuauRuntime& rive::linkedLuauRuntime()
{
  static_assert(std::is_trivially_destructible_v<LuauEngine>);
  static LuauEngine engine;
  return engine;
}

bool ScriptingVM::hasPendingAsyncWork()
{
  return context() && context()->hasPendingAsyncWork(state());
}

/// Installs Data and registers scripts accepted by the importing file.
void ScriptingVM::registerScripts(
    const File& file,
    std::vector<ViewModel*>& models,
    const std::vector<ScriptAsset*>& scripts)
{
  // Set up the Data global (view model constructors) on the active
  // VM, whether it was created here or supplied externally (e.g. by
  // the CommandServer). Skip it when the VM's owner builds Data
  // itself, as the editor does in Dart.
  if (!this->context()->initializesDataGlobalExternally())
  {
    initializeLuaData(this->state(), models);
  }
  for (auto scriptAsset : scripts)
  {
    // At runtime, if the script is verified, add it to be
    // registered with the VM. At edit time, the script will
    // have already been registered, so this won't run.
    // WITH_RIVE_TOOLS allows unverified scripts for testing.
    if (file.acceptsScript(scriptAsset->verified()))
    {
      this->addModule(scriptAsset);
    }
  }
  // Perform registration - ScriptingContext will handle dependencies
  // and retries
  this->performRegistration();
}
#endif
