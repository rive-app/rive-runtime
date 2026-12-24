#if !defined(WITH_RIVE_SCRIPTING_LUAU) || !defined(WITH_RIVE_SCRIPTING_WASM)
#error "The link check needs both scripting engines enabled"
#endif
#include "rive/lua/luau_runtime.hpp"
#include "rive/wasm/wasm_runtime.hpp"
#include "rive/command_queue.hpp"
#include "rive/command_server.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/assets/script_asset.hpp"
#include "rive/async/work_pool.hpp"
#include "rive/file.hpp"
#include "rive/viewmodel/viewmodel_instance_number.hpp"
#include "utils/no_op_factory.hpp"
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

using namespace rive;

static unsigned luauLoads = 0;
static unsigned wasmLoads = 0;

/// Only the Luau consumers reference its implementation.
EngineProvider<LuauRuntime>& rive::luauProvider()
{
  static EngineProvider<LuauRuntime> provider([]() -> LuauRuntime* {
    ++luauLoads;
#ifdef TEST_LINK_LUAU
    return &linkedLuauRuntime();
#else
    return nullptr;
#endif
  });
  return provider;
}

/// Only the AnimaScript consumers reference its implementation.
EngineProvider<WasmRuntime>& rive::wasmProvider()
{
  static EngineProvider<WasmRuntime> provider([]() -> WasmRuntime* {
    ++wasmLoads;
#ifdef TEST_LINK_ANIMASCRIPT
    return &linkedWasmRuntime();
#else
    return nullptr;
#endif
  });
  return provider;
}

enum class Script
{
  none,
  luau,
  animascript
};

/// Import through the command server and verify only the intended VM ran.
static bool play(
    CommandQueue& queue,
    CommandServer& server,
    const char* path,
    Script script)
{
  std::ifstream input(path, std::ios::binary);
  std::vector<uint8_t> bytes(std::istreambuf_iterator<char>{input}, {});
  if (bytes.empty())
  {
    return false;
  }
  auto handle = queue.loadFile(bytes);
  if (!server.processCommands())
  {
    return false;
  }
  auto* file = server.getFile(handle);
  bool expectLuau = false;
  bool expectWasm = false;
#ifdef TEST_LINK_LUAU
  expectLuau = script == Script::luau;
#endif
#ifdef TEST_LINK_ANIMASCRIPT
  expectWasm = script == Script::animascript;
#endif
  if (!file || (file->scriptingVM() != nullptr) != expectLuau ||
      (file->wasmScriptingVM() != nullptr) != expectWasm)
  {
    return false;
  }
  auto artboard = file->artboardDefault();
  if (!artboard)
  {
    return false;
  }
  if (script == Script::luau)
  {
    auto machine = artboard->stateMachineAt(0);
    auto data = file->createDefaultViewModelInstance(artboard.get());
    if (!machine || !data)
    {
      return false;
    }
    machine->bindViewModelInstance(data);
    auto* value = data->propertyValue("advanceCount");
    if (!value || !value->is<ViewModelInstanceNumber>())
    {
      return false;
    }
    auto* count = value->as<ViewModelInstanceNumber>();
    machine->advanceAndApply(0.016f);
    if (count->propertyValue() != (expectLuau ? 1 : 0))
    {
      fprintf(stderr, "advanceCount = %g\n", count->propertyValue());
      return false;
    }
  }
  else
  {
    artboard->advance(1.0f / 60);
  }
  if (script == Script::animascript)
  {
    // Requiring the fixture's protocol script executes its module.
    bool registered = false;
    for (auto& asset : file->assets())
    {
      if (asset->is<ScriptAsset>() && !asset->as<ScriptAsset>()->isModule())
      {
        registered |= asset->as<ScriptAsset>()->generatorFunctionRef() != 0;
      }
    }
    if (registered != expectWasm)
    {
      return false;
    }
    file->frameBoundary();
  }
  rive_pollAsyncWork();
  return true;
}

/// Repeated imports must reuse both successful and unsuccessful lookups.
int main()
{
  NoOpFactory factory;
  auto queue = make_rcp<CommandQueue>();
  CommandServer server(queue, &factory);
  const struct
  {
    const char* asset;
    Script script;
    unsigned luau;
    unsigned wasm;
  } cases[] = {
      {"assets/ball_test.riv", Script::none, 0, 0},
      {"assets/animascript.riv", Script::animascript, 0, 1},
      {"assets/script_advance_test.riv", Script::luau, 1, 1},
      {"assets/animascript.riv", Script::animascript, 1, 1},
      {"assets/script_advance_test.riv", Script::luau, 1, 1},
  };
  for (const auto& test : cases)
  {
    if (!play(*queue, server, test.asset, test.script))
    {
      fprintf(stderr, "Failed to play %s\n", test.asset);
      return 1;
    }
    if (luauLoads != test.luau || wasmLoads != test.wasm)
    {
      fprintf(
          stderr,
          "%s: unexpected load counts (Luau %u, AnimaScript %u)\n",
          test.asset,
          luauLoads,
          wasmLoads);
      return 1;
    }
  }
  return 0;
}
