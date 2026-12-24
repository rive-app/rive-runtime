#pragma once

namespace rive
{
// Only the host compiles these calls. Keep the build choice out of public
// headers so the host and both engine archives share identical VM layouts.
namespace engine_dispatch
{
#ifdef RIVE_EXTERNAL_SCRIPT_PROVIDERS
constexpr bool external = true;
#else
constexpr bool external = false;
#endif

/// Linked hosts know the implementation of these VM operations. Qualifying
/// the call bypasses the vtable even without link-time optimization.
template <typename VM> bool hasPendingAsyncWork(VM& vm)
{
  if constexpr (external)
  {
    return vm.hasPendingAsyncWork();
  }
  else
  {
    return vm.VM::hasPendingAsyncWork();
  }
}

/// Collects the VM's heap and returns its report for the host.
template <typename VM> const char* frameBoundary(VM& vm)
{
  if constexpr (external)
  {
    return vm.frameBoundary();
  }
  else
  {
    return vm.VM::frameBoundary();
  }
}

/// Collects a decoded file's VM while suppressing routine GC notices.
template <typename VM> const char* frameBoundaryWarnings(VM& vm)
{
  if constexpr (external)
  {
    return vm.frameBoundaryWarnings();
  }
  else
  {
    return vm.VM::frameBoundaryWarnings();
  }
}
} // namespace engine_dispatch
} // namespace rive
