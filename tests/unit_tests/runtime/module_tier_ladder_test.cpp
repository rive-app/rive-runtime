#if defined(WITH_RIVE_SCRIPTING_WASM) && !defined(_WIN32)

#include "rive/wasm/aot_compile_process.hpp"
#include "rive/wasm/module_tier_ladder.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"

#include <catch.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <thread>
#include <unistd.h>
#ifdef RIVE_AOT_COMPILE_PROCESS
#include <sys/socket.h>
#endif

using namespace rive;

namespace
{

// (module (func (export "f") (result i32) i32.const 42))
static const uint8_t kTinyModule[] = {
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, // magic + version
    0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f,       // type () -> i32
    0x03, 0x02, 0x01, 0x00,                         // func 0 uses type 0
    0x07, 0x05, 0x01, 0x01, 0x66, 0x00, 0x00,       // export "f"
    0x0a, 0x06, 0x01, 0x04, 0x00, 0x41, 0x2a, 0x0b, // i32.const 42; end
};

} // namespace

TEST_CASE(
    "a boot compiles the top species unless asked for -O0",
    "[tier-ladder]")
{
  unsetenv("RIVE_WASM_AOT_SYNC");
#ifdef RIVE_WASM_HW_BOUNDS
  CHECK(bootTierSpecies() == TierSpecies::hw);
#else
  CHECK(bootTierSpecies() == TierSpecies::o3);
#endif
  setenv("RIVE_WASM_AOT_SYNC", "o0", 1);
  CHECK(bootTierSpecies() == TierSpecies::o0);
  unsetenv("RIVE_WASM_AOT_SYNC");
}

#ifndef __EMSCRIPTEN__
TEST_CASE(
    "AOT-only hosts reject non-bytecode before the loader and reject interpreter fallback",
    "[tier-ladder]")
{
  WasmScriptingVM::ExecutionTier tier;
  std::string reason, error;
  const uint8_t unsupported[] = {0, 0, 0, 0, 0, 0, 0, 0};
  WasmScriptingVM::requireAot(true);
  auto rejected = WasmScriptingVM::loadSharedModule(
      unsupported,
      tier,
      reason,
      error);
  CHECK_FALSE(rejected);
  CHECK(error.find("WebAssembly bytecode") != std::string::npos);
  setenv("RIVE_WASM_AOT_SYNC", "interp", 1);
  CHECK_FALSE(
      WasmScriptingVM::loadSharedModule(kTinyModule, tier, reason, error));
  CHECK(error.find("AOT required") == 0);
  WasmScriptingVM::requireAot(false);
  CHECK(WasmScriptingVM::loadSharedModule(kTinyModule, tier, reason, error));
  unsetenv("RIVE_WASM_AOT_SYNC");
}
#endif

// Hidden: needs a wamrc binary via RIVE_WAMRC, which CI and dev machines
// provide explicitly.
TEST_CASE("tier ladder compiles a module to an artifact", "[.][tier-ladder]")
{
  REQUIRE(getenv("RIVE_WAMRC") != nullptr);

  char dirTemplate[] = "/tmp/rive_tier_ladder_XXXXXX";
  char* cacheDir = mkdtemp(dirTemplate);
  REQUIRE(cacheDir != nullptr);

  auto& ladder = ModuleTierLadder::instance();
  ladder.configure(std::string(), cacheDir);
  REQUIRE(ladder.enabled());

  const TierSpecies kTopSpecies = bootTierSpecies();
  const uint64_t key = 0x1122334455667788ull;
  Span<const uint8_t> module(kTinyModule, sizeof(kTinyModule));
  CHECK(ladder.artifactPath(key, kTopSpecies).empty());
  TierCompile compile = ladder.compileSync(key, module, kTopSpecies);
  CHECK(compile.compiled);
  std::string path = compile.path;
  REQUIRE(!path.empty());
  CHECK(ladder.artifactPath(key, kTopSpecies) == path);
  CHECK(ladder.artifactPath(key, TierSpecies::o0).empty());

  std::ifstream artifact(path, std::ios::binary);
  char magic[4] = {0};
  artifact.read(magic, 4);
  CHECK(magic[0] == '\0');
  CHECK(magic[1] == 'a');
  CHECK(magic[2] == 'o');
  CHECK(magic[3] == 't');

  // A second compile of the same content is a cache hit.
  TierCompile hit = ladder.compileSync(key, module, kTopSpecies);
  CHECK(hit.path == path);
  CHECK(!hit.compiled);

  ladder.unconfigure();
}

#ifdef RIVE_WASM_TIER_LADDER
TEST_CASE("an app's compiler stands in for wamrc", "[tier-ladder]")
{
  char dirTemplate[] = "/tmp/rive_tier_ladder_XXXXXX";
  char* cacheDir = mkdtemp(dirTemplate);
  REQUIRE(cacheDir != nullptr);

  int calls = 0;
  std::string answer;
  std::vector<std::string> seenFlags;
  auto& ladder = ModuleTierLadder::instance();
  ladder.setCompiler(
      [&](const std::vector<std::string>& flags,
          Span<const uint8_t> module,
          const std::atomic<bool>*,
          std::vector<uint8_t>& artifact) {
        calls++;
        seenFlags = flags;
        artifact.assign(module.begin(), module.end());
        return answer;
      },
      "test build/1");
  ladder.configure(std::string(), cacheDir);
  REQUIRE(ladder.enabled());

  Span<const uint8_t> module(kTinyModule, sizeof(kTinyModule));
  TierCompile compile = ladder.compileSync(1, module, TierSpecies::o0);
  CHECK(compile.compiled);
  REQUIRE(!compile.path.empty());
  CHECK(compile.path.find("test-build-1") != std::string::npos);
  CHECK(
      std::find(seenFlags.begin(), seenFlags.end(), "--opt-level=0") !=
      seenFlags.end());
  std::ifstream file(compile.path, std::ios::binary);
  std::vector<uint8_t> artifact(
      (std::istreambuf_iterator<char>(file)),
      std::istreambuf_iterator<char>());
  CHECK(artifact == std::vector<uint8_t>(module.begin(), module.end()));

  CHECK(ladder.compileSync(1, module, TierSpecies::o0).path == compile.path);
  CHECK(calls == 1);
  CHECK(ladder.artifactPath(1, TierSpecies::o0) == compile.path);

  // A cancelled compile is no failure, so the module may compile later.
  answer = "stopped";
  std::atomic<bool> cancel{true};
  TierCompile cancelled = ladder.compileSync(
      2,
      module,
      TierSpecies::o0,
      std::string(),
      &cancel);
  CHECK(cancelled.path.empty());
  CHECK_FALSE(ladder.failed(2, TierSpecies::o0));

  answer = "no room";
  TierCompile failed = ladder.compileSync(3, module, TierSpecies::o0);
  CHECK(failed.path.empty());
  CHECK(failed.reason == "no room");
  CHECK(ladder.failed(3, TierSpecies::o0));

  // Which holds until the compile is asked for again.
  answer.clear();
  CHECK(ladder.compileSync(3, module, TierSpecies::o0).path.empty());
  ladder.forgetFailure(3, TierSpecies::o0);
  CHECK_FALSE(ladder.compileSync(3, module, TierSpecies::o0).path.empty());

  ladder.unconfigure();
  CHECK_FALSE(ladder.enabled());
}
#endif

#ifdef RIVE_AOT_COMPILE_PROCESS
namespace
{
std::atomic<bool> s_holdCompile{false};

// Answers with its flags joined and the module, or fails an empty module.
bool echoCompile(
    const uint8_t* wasm,
    uint32_t wasmSize,
    int argc,
    char* argv[],
    uint8_t** aot,
    uint32_t* aotSize,
    char* error,
    uint32_t errorSize)
{
  while (s_holdCompile.load())
  {
    std::this_thread::yield();
  }
  if (wasmSize == 0)
  {
    snprintf(error, errorSize, "empty module");
    return false;
  }
  std::string out;
  for (int i = 0; i < argc; i++)
  {
    out += argv[i];
    out += ' ';
  }
  out.append((const char*)wasm, wasmSize);
  *aotSize = (uint32_t)out.size();
  *aot = (uint8_t*)malloc(out.size());
  memcpy(*aot, out.data(), out.size());
  return true;
}

struct CompileProcess
{
  int sockets[2];
  std::thread thread;

  CompileProcess()
  {
    REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
    thread = std::thread([this] {
      serveAotCompile(sockets[1], echoCompile);
      close(sockets[1]);
    });
  }
  ~CompileProcess() { thread.join(); }
};
} // namespace

TEST_CASE("a compile crosses to its process and back", "[tier-ladder]")
{
  std::vector<uint8_t> module(300000);
  for (size_t i = 0; i < module.size(); i++)
  {
    module[i] = (uint8_t)(i * 7);
  }
  std::vector<uint8_t> artifact;
  {
    CompileProcess process;
    CHECK(requestAotCompile(
              process.sockets[0],
              {"--opt-level=3", "--bounds-checks=1"},
              module,
              nullptr,
              artifact)
              .empty());
  }
  std::string flags = "--opt-level=3 --bounds-checks=1 ";
  REQUIRE(artifact.size() == flags.size() + module.size());
  CHECK(memcmp(artifact.data(), flags.data(), flags.size()) == 0);
  CHECK(
      memcmp(artifact.data() + flags.size(), module.data(), module.size()) ==
      0);

  {
    CompileProcess process;
    CHECK(
        requestAotCompile(
            process.sockets[0],
            {},
            Span<const uint8_t>(),
            nullptr,
            artifact) == "wamrc: empty module");
  }

  // A cancel returns while the compile still runs.
  {
    s_holdCompile = true;
    CompileProcess process;
    std::atomic<bool> cancel{true};
    CHECK_FALSE(
        requestAotCompile(process.sockets[0], {}, module, &cancel, artifact)
            .empty());
    s_holdCompile = false;
  }

  // As does one of a process that never reads what it is asked.
  {
    int deaf[2];
    REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, deaf) == 0);
    std::vector<uint8_t> large(8 << 20);
    std::atomic<bool> cancel{false};
    std::thread later([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      cancel = true;
    });
    CHECK(
        requestAotCompile(deaf[0], {}, large, &cancel, artifact) ==
        "the compile was cancelled");
    later.join();
    close(deaf[1]);
  }

  // A process that dies leaves a reason, not a wait.
  int sockets[2];
  REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
  close(sockets[1]);
  CHECK_FALSE(
      requestAotCompile(sockets[0], {}, module, nullptr, artifact).empty());
}
#endif

#endif // WITH_RIVE_SCRIPTING_WASM
