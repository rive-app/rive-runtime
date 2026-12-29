/*
 * Copyright 2026 Rive
 */

#pragma once

#include "ore_d3d_shader_cache.hpp"
#include <cstring>
#include <d3dcompiler.h>
#include <wrl/client.h>

namespace rive::ore
{
// Compiles HLSL the way both D3D backends do, through the store that keeps
// bytecode across launches. `key` is oreD3DShaderCacheKey for the source.
// On failure `error` holds fxc's log.
inline bool oreD3DCompile(
    const std::string& key,
    const std::string& source,
    const char* entry,
    const char* target,
    std::vector<uint8_t>* bytecode,
    std::string* error,
    UINT optimizationLevel = D3DCOMPILE_OPTIMIZATION_LEVEL3)
{
  static const D3DShaderDiskStore store;
  // Names how the bytecode was made, so a change here drops what an older
  // build stored.
  const std::string storeKey =
      (optimizationLevel == D3DCOMPILE_OPTIMIZATION_LEVEL1 ? "O1 ieee "
                                                          : "O3 ieee ") +
      key;
  // A file cut short would otherwise fail on this machine for good: a DXBC
  // container opens with its tag and holds its own size.
  uint32_t storedSize = 0;
  if (store.load(storeKey, bytecode) && bytecode->size() >= 28 &&
      memcmp(bytecode->data(), "DXBC", 4) == 0 &&
      (memcpy(&storedSize, bytecode->data() + 24, 4),
       storedSize == bytecode->size()))
  {
    return true;
  }

  Microsoft::WRL::ComPtr<ID3DBlob> compiled;
  Microsoft::WRL::ComPtr<ID3DBlob> errors;
  auto compile = [&](UINT optimization, ID3DBlob** log) {
    return D3DCompile(
        source.c_str(),
        source.size(),
        nullptr,
        nullptr,
        nullptr,
        entry,
        target,
        // Without IEEE strictness fxc copies an integer through a float
        // add of zero, which loses INT_MIN everywhere and small values
        // where denormals flush.
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_IEEE_STRICTNESS |
            optimization,
        0,
        compiled.ReleaseAndGetAddressOf(),
        log);
  };
  HRESULT hr = compile(optimizationLevel, errors.GetAddressOf());
  // fxc's optimizer aborts on some shaders it compiles fine without it, and
  // a slower shader beats a missing one.
  const bool unoptimized = FAILED(hr);
  if (unoptimized && FAILED(compile(D3DCOMPILE_SKIP_OPTIMIZATION, nullptr)))
  {
    char prefix[128];
    snprintf(
        prefix,
        sizeof(prefix),
        "D3DCompile failed (entry=%s target=%s hr=0x%08x): ",
        entry,
        target,
        static_cast<unsigned>(hr));
    // Unbounded tail: the compiler log carries the line numbers the author
    // needs and overflows any fixed buffer.
    *error = prefix;
    *error += errors ? static_cast<const char*>(errors->GetBufferPointer())
                     : "(no error log)";
    return false;
  }

  const uint8_t* bytes = static_cast<const uint8_t*>(
      compiled->GetBufferPointer());
  bytecode->assign(bytes, bytes + compiled->GetBufferSize());
  if (unoptimized)
  {
    // Not stored, so a failure that was only this run's does not last.
    fprintf(
        stderr,
        "Ore D3D: fxc failed optimizing %s %s, compiled it unoptimized\n",
        target,
        entry);
    return true;
  }
  store.save(storeKey, *bytecode);
  return true;
}
} // namespace rive::ore
