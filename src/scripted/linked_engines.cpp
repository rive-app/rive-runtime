// Default bindings. Hosts packaging engines separately replace this translation
// unit with providers constructed from their platform's loader functions.
#ifdef WITH_RIVE_SCRIPTING_LUAU
#include "rive/lua/luau_runtime.hpp"

rive::EngineProvider<rive::LuauRuntime>& rive::luauProvider()
{
  static EngineProvider<LuauRuntime> provider(linkedLuauRuntime());
  return provider;
}
#endif

#ifdef WITH_RIVE_SCRIPTING_WASM
#include "rive/wasm/wasm_runtime.hpp"

rive::EngineProvider<rive::WasmRuntime>& rive::wasmProvider()
{
  static EngineProvider<WasmRuntime> provider(linkedWasmRuntime());
  return provider;
}
#endif
