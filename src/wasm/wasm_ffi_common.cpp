// The parts of rive_ffi_v1 that need no script VM, compiled into every build
// (with or without AnimaScript) so hosts can always explain a registration
// failure and extensions can always transcode text.

#include "rive/wasm/ffi_abi.h"
#include "wasm_utf16.hpp"

#include <cstring>

extern "C"
{
  const char* rive_ffi_status_message(rive_ffi_status status)
  {
    switch (status)
    {
      case RIVE_FFI_OK:
        return "ok";
      case RIVE_FFI_ERR_UNAVAILABLE:
        return "this runtime build does not include the AnimaScript (WASM) "
               "VM";
      case RIVE_FFI_ERR_CLOSED:
        return "extension registration closed when the first script VM "
               "started; register extensions before loading any file";
      case RIVE_FFI_ERR_ABI_VERSION:
        return "the extension was built for a different rive_ffi ABI "
               "version";
      case RIVE_FFI_ERR_INVALID_DESCRIPTOR:
        return "the extension descriptor is malformed (null or invalid "
               "name, a null array with a non-zero count, an entry with a "
               "null field, a resource without destroy, or no state)";
      case RIVE_FFI_ERR_DUPLICATE_NAME:
        return "another extension already registered this name";
      case RIVE_FFI_ERR_ALREADY_REGISTERED:
        return "this extension descriptor (its state) is already registered";
      default:
        return "unknown rive_ffi status";
    }
  }

  uint32_t rive_ffi_utf16_to_utf8(
      const uint16_t* utf16,
      uint32_t codeUnits,
      char* outBuf,
      uint32_t outCap)
  {
    if (utf16 == nullptr || codeUnits == 0 || outBuf == nullptr || outCap == 0)
    {
      return 0;
    }
    // Unit by unit, so no byte count (2 * codeUnits) can overflow; memcpy
    // as module memory need not be aligned.
    const auto* in = reinterpret_cast<const uint8_t*>(utf16);
    auto unitAt = [in](uint32_t i) {
      uint16_t unit;
      memcpy(&unit, in + size_t(i) * 2u, sizeof(unit));
      return uint32_t(unit);
    };
    uint32_t written = 0;
    for (uint32_t i = 0; i < codeUnits;)
    {
      uint32_t cp = unitAt(i++);
      if (cp >= 0xd800 && cp < 0xdc00 && i < codeUnits)
      {
        uint32_t low = unitAt(i);
        if (low >= 0xdc00 && low < 0xe000)
        {
          cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
          ++i;
        }
      }
      uint8_t tmp[4];
      uint32_t n = rive::utf8Of(cp, tmp);
      if (uint64_t(written) + n > outCap)
      {
        break;
      }
      memcpy(outBuf + written, tmp, n);
      written += n;
    }
    return written;
  }
} // extern "C"
