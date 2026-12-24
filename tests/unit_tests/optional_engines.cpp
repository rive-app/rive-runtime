// A host with lazy providers. Run in a fresh process per configuration so no
// test needs to reset a provider or unload code that owns live objects.
#include "catch.hpp"
#include "rive/async/work_pool.hpp"
#include "rive/assets/script_asset.hpp"
#include "rive/assets/script_module_asset.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/viewmodel/viewmodel_instance_number.hpp"
#include "rive/command_queue.hpp"
#include "rive/command_server.hpp"
#include "rive/lua/luau_runtime.hpp"
#include "rive/wasm/wasm_jobs.hpp"
#include "rive/wasm/wasm_runtime.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"
#include "rive_file_reader.hpp"
#include <atomic>
#include <cstdlib>
#include <string>
#include <thread>

using namespace rive;

namespace
{
unsigned luauLoads = 0;
unsigned wasmLoads = 0;

/// Simulates discovery of an installed feature while using real VMs.
bool installed(const char* name)
{
  const char* value = std::getenv("RIVE_TEST_ENGINES");
  // The general runtime suite exercises both engines by default.
  return !value || std::string(value) == name || std::string(value) == "both";
}
} // namespace

EngineProvider<LuauRuntime>& rive::luauProvider()
{
  static EngineProvider<LuauRuntime> provider([] {
    ++luauLoads;
    return installed("luau") ? &linkedLuauRuntime() : nullptr;
  });
  return provider;
}

EngineProvider<WasmRuntime>& rive::wasmProvider()
{
  static EngineProvider<WasmRuntime> provider([] {
    ++wasmLoads;
    return installed("wasm") ? &linkedWasmRuntime() : nullptr;
  });
  return provider;
}

TEST_CASE("Nested discovery only sees published engines", "[engine-provider]")
{
  static int firstEngine;
  static long secondEngine;
  EngineProvider<long> second([] { return &secondEngine; });
  static EngineProvider<int>* self;
  static EngineProvider<long>* other;
  EngineProvider<int> first([] {
    CHECK(self->resolve() == nullptr);
    CHECK(other->resolve() == nullptr);
    return &firstEngine;
  });
  self = &first;
  other = &second;
  CHECK(first.resolve() == &firstEngine);
  CHECK(second.active() == nullptr);
  // The nested miss did not poison the other engine's first real lookup.
  CHECK(second.resolve() == &secondEngine);
  EngineProvider<int> third([] {
    CHECK(other->resolve() == &secondEngine);
    return &firstEngine;
  });
  CHECK(third.resolve() == &firstEngine);
  self = nullptr;
  other = nullptr;
}

#ifndef __EMSCRIPTEN__
TEST_CASE("Concurrent imports share one loader result", "[engine-provider]")
{
  static int engine;
  static int* result;
  SECTION("installed") { result = &engine; }
  SECTION("absent") { result = nullptr; }

  // Keep the loader in progress while another thread polls the provider.
  static std::atomic<unsigned> loads;
  static std::atomic<bool> publish;
  loads = 0;
  publish = false;
  EngineProvider<int> provider([] {
    ++loads;
    while (!publish.load())
    {
      std::this_thread::yield();
    }
    return result;
  });
  constexpr unsigned callers = 8;
  std::thread threads[callers];
  int* results[callers] = {};
  std::atomic<unsigned> started{0};
  for (unsigned i = 0; i < callers; ++i)
  {
    threads[i] = std::thread([&, i] {
      ++started;
      results[i] = provider.resolve();
    });
  }
  while (started.load() != callers || loads.load() == 0)
  {
    std::this_thread::yield();
  }
  auto* duringLoad = provider.active();
  publish = true;
  for (auto& thread : threads)
  {
    thread.join();
  }
  CHECK(duringLoad == nullptr);
  for (auto* observed : results)
  {
    CHECK(observed == result);
  }
  CHECK(provider.active() == result);
  CHECK(provider.resolve() == result);
  CHECK(loads.load() == 1);
}
#endif

#ifndef __EMSCRIPTEN__
// Start with a cold provider, as in an editor that supplies its own VM.
TEST_CASE("Direct AnimaScript VMs participate in polling", "[.][direct-wasm]")
{
  WasmScriptingVM::startModules(false);
  auto file = ReadRiveFile("assets/animascript.riv");
  WasmScriptingVM::startModules(true);
  REQUIRE(file);
  REQUIRE_FALSE(file->wasmScriptingVM());
  Span<const uint8_t> module;
  for (auto& asset : file->assets())
  {
    if (asset->is<ScriptModuleAsset>())
    {
      module = asset->as<ScriptModuleAsset>()->module();
      break;
    }
  }
  REQUIRE(module.size() > 0);
  rive_pollAsyncWork();
  REQUIRE(wasmLoads == 0);

  std::string error;
  auto vm = WasmScriptingVM::make(module, &gNoOpFactory, error);
  if (!installed("wasm"))
  {
    CHECK_FALSE(vm);
    CHECK_FALSE(error.empty());
    return;
  }
  INFO(error);
  REQUIRE(vm);
  CHECK(wasmProvider().active() != nullptr);

  // With no worker threads only polling can run these tasks.
  struct Task : JobTask
  {
    void run() override {}
  };
  WasmJobs::configurePool(0);
  auto checkPoll = [] {
    auto task = make_rcp<Task>();
    WasmJobs::pool().submit(task);
    CHECK(task->state() == JobTask::State::pending);
    rive_pollAsyncWork();
    CHECK(task->state() == JobTask::State::done);
  };
  checkPoll();
  file->adoptWasmScriptingVM(std::move(vm));
  checkPoll();
  CHECK(wasmLoads == 1);
}
#endif

// Run explicitly in a fresh process. Earlier imports in the full suite
// permanently resolve the providers and invalidate the cold-start checks.
TEST_CASE("Optional engines resolve independently", "[.][optional-engines]")
{
  auto queue = make_rcp<CommandQueue>();
  CommandServer server(queue, &gNoOpFactory);
  auto load = [&](const char* path) {
    auto bytes = ReadFile(path);
    auto handle = queue->loadFile(bytes);
    REQUIRE(server.processCommands());
    auto* file = server.getFile(handle);
    REQUIRE(file != nullptr);
    return file;
  };

  auto* ordinary = load("assets/ball_test.riv");
  CHECK(ordinary->scriptingVM() == nullptr);
  CHECK(ordinary->wasmScriptingVM() == nullptr);
  rive_pollAsyncWork();
  CHECK(luauLoads == 0);
  CHECK(wasmLoads == 0);

  // Suppressing script startup is a host policy, independent of installation.
  WasmScriptingVM::startModules(false);
  auto* suppressed = load("assets/script_advance_test.riv");
  WasmScriptingVM::startModules(true);
  CHECK(suppressed->scriptingVM() == nullptr);
  CHECK(luauLoads == 0);
  CHECK(wasmLoads == 0);

  // Try AnimaScript first so a cached failure must still allow Luau.
  for (int i = 0; i < 2; ++i)
  {
    auto* wasm = load("assets/animascript.riv");
    CHECK((wasm->wasmScriptingVM() != nullptr) == installed("wasm"));
    CHECK(wasm->scriptingVM() == nullptr);
    if (const char* tier = std::getenv("RIVE_TEST_WASM_TIER"))
    {
      auto* vm = wasm->wasmScriptingVM();
      REQUIRE(vm != nullptr);
      REQUIRE((std::string(tier) == "aot" || std::string(tier) == "interp"));
      INFO(vm->interpReason());
      REQUIRE(
          vm->executionTier() ==
          (std::string(tier) == "aot"
               ? WasmScriptingVM::ExecutionTier::aotO3
               : WasmScriptingVM::ExecutionTier::interp));
      // Requiring a protocol script runs its module and returns a generator.
      bool ran = false;
      for (const auto& asset : wasm->assets())
      {
        if (asset->is<ScriptAsset>() && !asset->as<ScriptAsset>()->isModule())
        {
          REQUIRE(asset->as<ScriptAsset>()->generatorFunctionRef() != 0);
          ran = true;
        }
      }
      REQUIRE(ran);
    }
    if (i == 0)
    {
      CHECK(luauLoads == 0);
    }
    auto* luau = load("assets/script_advance_test.riv");
    CHECK((luau->scriptingVM() != nullptr) == installed("luau"));
    CHECK(luau->wasmScriptingVM() == nullptr);
    auto artboard = luau->artboardDefault();
    REQUIRE(artboard);
    auto machine = artboard->stateMachineAt(0);
    REQUIRE(machine);
    auto data = luau->createDefaultViewModelInstance(artboard.get());
    REQUIRE(data);
    machine->bindViewModelInstance(data);
    auto* count = data->propertyValue("advanceCount")
                      ->as<ViewModelInstanceNumber>();
    machine->advanceAndApply(0.016f);
    CHECK(count->propertyValue() == (installed("luau") ? 1 : 0));
    rive_pollAsyncWork();
  }
  CHECK(luauLoads == 1);
  CHECK(wasmLoads == 1);
}
