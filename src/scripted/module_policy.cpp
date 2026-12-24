#ifdef WITH_RIVE_SCRIPTING_WASM
#include "rive/wasm/wasm_scripting_vm.hpp"

using namespace rive;

namespace
{
// A host can suppress all scripts on this thread. Missing AnimaScript
// support must never suppress Luau or trigger a module load.
thread_local bool s_startModules = true;
} // namespace

void WasmScriptingVM::startModules(bool on) { s_startModules = on; }
bool WasmScriptingVM::startsModules() { return s_startModules; }

void WasmScriptingVM::joinFrameReport(
    std::string& joined,
    std::string_view report)
{
  if (!joined.empty())
  {
    joined += '\n';
  }
  joined += report;
}
#endif
