#ifdef WITH_RIVE_SCRIPTING_WASM
#include "rive/wasm/wasm_runtime.hpp"
#include "rive/wasm/ffi_abi.h"
#include "rive/wasm/wasm_jobs.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"

#include <type_traits>
#include <utility>

using namespace rive;

namespace
{
class WasmEngine final : public WasmRuntime
{
public:
#ifndef __EMSCRIPTEN__
  std::unique_ptr<WasmScriptingVM> create(
      Span<const uint8_t> module,
      Factory* factory,
      std::string& error,
      uint32_t ffiGrants) override
  {
    return WasmScriptingVM::make(module, factory, error, {}, ffiGrants);
  }
#endif

#ifdef __ANDROID__
  void provideAotArtifact(
      uint64_t moduleKey,
      bool hardwareBounds,
      std::vector<uint8_t> artifact) override
  {
    WasmScriptingVM::provideAotArtifact(
        moduleKey,
        hardwareBounds,
        std::move(artifact));
  }
#endif

  void poll() override { pollLinkedWasmRuntime(); }

  ffi::RegisterResult registerExtension(
      const ffi::Extension& extension) override
  {
    return ffi::registerExtension(extension);
  }

  ffi::GrantSetId createGrantSet(Span<const ffi::Grant> grants) override
  {
    return ffi::createGrantSet(grants);
  }

  void retainGrantSet(uint32_t id) override { rive_ffi_retain_grant_set(id); }
  void releaseGrantSet(uint32_t id) override { rive_ffi_release_grant_set(id); }
};
} // namespace

void rive::pollLinkedWasmRuntime()
{
  // A script advancing an artboard is mid call, so lanes wait for the frame.
  if (!WasmScriptingVM::inModuleCallOnThread())
  {
    WasmJobs::runQueuedInline();
    WasmScriptingVM::deliverAllLaneOutput();
    WasmScriptingVM::wakeSocketHolders();
  }
  WasmScriptingVM::deliverAllHeldOutcomes();
}

WasmRuntime& rive::linkedWasmRuntime()
{
  static_assert(std::is_trivially_destructible_v<WasmEngine>);
  static WasmEngine engine;
  return engine;
}
#endif
