#ifndef _RIVE_WASM_RUNTIME_EXTENSION_HPP_
#define _RIVE_WASM_RUNTIME_EXTENSION_HPP_

#include "rive/span.hpp"
#include "rive/wasm/ffi.hpp"

#include <initializer_list>
#include <string_view>

namespace rive
{

/// Standard handle for a native Rive Runtime Extension.
///
/// Every Rive Runtime Extension exposes a plain C descriptor symbol
/// (`rive_ffi_extension_desc* rive_ext_<name>_descriptor(void)`) and a C++
/// helper returning `rive::RuntimeExtension` so embedders can register any
/// extension with a single call:
///
///   rive::registerRuntimeExtension(rive_filesystem::runtimeExtension("/path"));
struct RuntimeExtension
{
  const rive_ffi_extension_desc* descriptor = nullptr;

  RuntimeExtension() = default;
  RuntimeExtension(const rive_ffi_extension_desc* desc) : descriptor(desc) {}
  RuntimeExtension(const rive::ffi::Extension& ext) : descriptor(&ext) {}

  const char* name() const
  {
    return descriptor != nullptr && descriptor->name != nullptr
               ? descriptor->name
               : "";
  }
  bool valid() const { return descriptor != nullptr; }
};

/// Registers a Rive Runtime Extension with the runtime before any script VM
/// starts. Converts to false on failure; message() says why.
inline ffi::RegisterResult registerRuntimeExtension(RuntimeExtension extension)
{
  if (extension.descriptor == nullptr)
  {
    return ffi::RegisterResult{RIVE_FFI_ERR_INVALID_DESCRIPTOR};
  }
  return ffi::registerExtension(*extension.descriptor);
}

/// Creates a grant set authorizing the named runtime extensions for
/// File::import via FileImportOptions::ffiGrants (the file retains it). Release
/// your own reference with releaseRuntimeExtensionGrants.
inline ffi::GrantSetId grantRuntimeExtensions(
    std::initializer_list<std::string_view> names)
{
  return ffi::createGrantSet(names);
}

inline ffi::GrantSetId grantRuntimeExtensions(
    Span<const std::string_view> names)
{
  return ffi::createGrantSet(names);
}

/// Grants runtime extensions with per-extension config.
inline ffi::GrantSetId grantRuntimeExtensions(Span<const ffi::Grant> grants)
{
  return ffi::createGrantSet(grants);
}

inline ffi::GrantSetId grantRuntimeExtensions(
    std::initializer_list<ffi::Grant> grants)
{
  return ffi::createGrantSet(grants);
}

/// Drops the caller's reference to a grant set from grantRuntimeExtensions().
inline void releaseRuntimeExtensionGrants(ffi::GrantSetId grantSet)
{
  ffi::releaseGrantSet(grantSet);
}

} // namespace rive

#endif // _RIVE_WASM_RUNTIME_EXTENSION_HPP_
