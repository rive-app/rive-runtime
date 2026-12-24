#pragma once

#include "rive/lua/scripting_vm.hpp"
#include "rive/scripted/engine_provider.hpp"

namespace rive
{
class Factory;

/// Creates Luau VMs. Once created, a VM dispatches its own operations.
class LuauRuntime
{
protected:
  // Providers borrow this process-lifetime interface. A trivial destructor
  // keeps the linked implementation callable during static teardown.
  ~LuauRuntime() = default;

public:
  /// Creates a VM with an optional host-provided scripting context.
  virtual rcp<ScriptingVM> create(
      Factory*,
      std::unique_ptr<ScriptingContext>,
      uint64_t endpoint) = 0;
};

/// Implementation supplied by the Luau engine.
LuauRuntime& linkedLuauRuntime();
/// Host binding, independent of the AnimaScript provider.
EngineProvider<LuauRuntime>& luauProvider();
} // namespace rive
