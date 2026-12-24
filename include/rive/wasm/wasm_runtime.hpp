#pragma once

#include "rive/scripted/engine_provider.hpp"
#include "rive/span.hpp"
#include <memory>
#include <string>

namespace rive
{
class Factory;
class WasmScriptingVM;

/// Engine operations without a live VM. Instance calls dispatch on the VM.
class WasmRuntime
{
protected:
  // Providers borrow this process-lifetime interface. A trivial destructor
  // keeps the linked implementation callable during static teardown.
  ~WasmRuntime() = default;

public:
#ifndef __EMSCRIPTEN__
  /// Starts a native module, reporting a startup failure through error.
  virtual std::unique_ptr<WasmScriptingVM> create(
      Span<const uint8_t> module,
      Factory* factory,
      std::string& error,
      uint32_t ffiGrants) = 0;
#endif

  /// Delivers work for all VMs on this thread, respecting nested calls.
  virtual void poll() = 0;

  /// Keeps the host's nonzero FFI grant set alive across deferred imports.
  virtual void retainGrantSet(uint32_t id) = 0;
  /// Releases the file's reference after its VMs have been destroyed.
  virtual void releaseGrantSet(uint32_t id) = 0;
};

/// Implemented by the engine. A dynamic module exports this via its entry
/// point.
WasmRuntime& linkedWasmRuntime();
/// Polls a statically linked engine without consulting a provider.
void pollLinkedWasmRuntime();
/// Implemented by the host. The default host links the engine directly.
EngineProvider<WasmRuntime>& wasmProvider();
} // namespace rive
