#ifndef _RIVE_WASM_EDITOR_MODULE_CALLS_HPP_
#define _RIVE_WASM_EDITOR_MODULE_CALLS_HPP_

#ifdef WITH_RIVE_SCRIPTING_WASM

// How the edit-time hosts (editor_view_host.cpp and its subjects) pass
// strings and bytes across a call into an edit-time module.

#include "rive/wasm/wasm_scripting_vm.hpp"

#include <cstdint>
#include <string>

namespace rive
{
namespace editor_calls
{
// Bytes the host copies into the module, in the module's string encoding:
// UTF-16LE when the module says so (__riveUtf16HostStrings), else UTF-8, the
// same rule the runtime's driver follows for its own strings.
inline std::string moduleText(WasmScriptingVM& vm, const std::string& utf8)
{
  if (!vm.hasExport("__riveUtf16HostStrings"))
  {
    return utf8;
  }
  std::string out;
  out.reserve(utf8.size() * 2);
  auto emit = [&](uint32_t unit) {
    out.push_back((char)(unit & 0xff));
    out.push_back((char)((unit >> 8) & 0xff));
  };
  size_t i = 0;
  while (i < utf8.size())
  {
    unsigned char c = (unsigned char)utf8[i];
    uint32_t code = c;
    size_t extra = 0;
    if (c >= 0xf0)
    {
      code = c & 0x07;
      extra = 3;
    }
    else if (c >= 0xe0)
    {
      code = c & 0x0f;
      extra = 2;
    }
    else if (c >= 0xc0)
    {
      code = c & 0x1f;
      extra = 1;
    }
    i++;
    for (size_t k = 0; k < extra && i < utf8.size(); k++, i++)
    {
      code = (code << 6) | ((unsigned char)utf8[i] & 0x3f);
    }
    if (code >= 0x10000)
    {
      code -= 0x10000;
      emit(0xd800 + (code >> 10));
      emit(0xdc00 + (code & 0x3ff));
    }
    else
    {
      emit(code);
    }
  }
  return out;
}

// A buffer in the module's memory for one call, freed after it.
struct GuestBytes
{
  GuestBytes(WasmScriptingVM& vm, const std::string& bytes) : m_vm(vm)
  {
    uint32_t sizeArgs[1] = {(uint32_t)bytes.size() + 2};
    ptr = vm.callModule("malloc", 1, sizeArgs);
    size = (uint32_t)bytes.size();
    if (ptr != 0 && size != 0)
    {
      vm.copyToModule(ptr, bytes.data(), size);
    }
  }
  ~GuestBytes()
  {
    if (ptr != 0)
    {
      uint32_t args[1] = {ptr};
      m_vm.callModule("free", 1, args);
    }
  }
  GuestBytes(const GuestBytes&) = delete;
  GuestBytes& operator=(const GuestBytes&) = delete;

  WasmScriptingVM& m_vm;
  uint32_t ptr = 0;
  uint32_t size = 0;
};

// A string a registry export returned: rive/host's __riveGuestString lays
// out a 4-byte length, the UTF-8 bytes, then a NUL.
inline std::string guestString(WasmScriptingVM& vm, uint32_t ptr)
{
  if (ptr == 0)
  {
    return {};
  }
  const char* text = vm.resolveModuleString(ptr + 4);
  return text != nullptr ? std::string(text) : std::string();
}
} // namespace editor_calls
} // namespace rive

#endif
#endif
