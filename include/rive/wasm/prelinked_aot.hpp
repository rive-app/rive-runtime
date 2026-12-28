/*
 * Copyright 2026 Rive
 */

// Registry of wasm modules whose AOT code was compiled offline and linked
// into this binary. Platforms without runtime executable memory load these
// through wasm_runtime_load_from_sections, pointing the text section at the
// linked copy; everything else falls back to the interpreter.

#ifndef _RIVE_PRELINKED_AOT_HPP_
#define _RIVE_PRELINKED_AOT_HPP_

#include <cstddef>
#include <cstdint>

namespace rive
{

struct PrelinkedAotModule
{
  // FNV-1a 64 of the wasm module bytes, matching WasmScriptingVM's key.
  uint64_t moduleKey;
  // The full .aot container; metadata sections are read from here.
  const uint8_t* aot;
  size_t aotSize;
  // The linked, executable copy of the container's text payload.
  const uint8_t* text;
  size_t textSize;
  // Byte length of the wasm module the key was computed from; checked at
  // lookup so a hash collision cannot select the wrong module's code.
  size_t wasmSize;
  // Skips bounds checks, so it runs only over a hardware bounds reservation.
  bool hardwareBounds;
};

// What RiveScripts.framework exports per module, under aotFrameworkSymbol().
struct AotFrameworkModule
{
  uint32_t version;
  PrelinkedAotModule module;
};
// Raise when code compiled for an earlier runtime can no longer run here, or
// when either struct above changes.
constexpr uint32_t kAotFrameworkVersion = 1;

void registerPrelinkedAotModule(const PrelinkedAotModule& module);
const PrelinkedAotModule* findPrelinkedAotModule(
    uint64_t moduleKey,
    size_t wasmSize,
    bool hardwareBounds);
/// Loads a registered module into WAMR as its wasm_module_t; null with error
/// written when the container does not fit this runtime.
void* loadPrelinkedAotModule(
    const PrelinkedAotModule& module,
    char* error,
    uint32_t errorSize);

} // namespace rive

#endif
