// rive_ffi_v1 for builds whose scripts cannot reach runtime extensions, so
// every function in rive/wasm/ffi_abi.h links in every build and fails closed:
//
// - without the AnimaScript (WASM) VM (WITH_RIVE_SCRIPTING_WASM undefined):
//   registration reports RIVE_FFI_ERR_UNAVAILABLE, grant sets are 0, and
//   everything else is a no-op;
// - on the web, where scripts run on the browser's own wasm engine and host
//   extensions are JS (riveScripting.registerExtension): wasm_ffi.cpp keeps
//   registration, grant sets and completions, and only the functions a
//   native adapter calls from inside a script call live here. No script call
//   ever reaches them, so they enter nothing.
//
// rive_ffi_status_message and rive_ffi_utf16_to_utf8 live in
// wasm_ffi_common.cpp, built everywhere.

#include "rive/wasm/ffi_abi.h"

#if !defined(WITH_RIVE_SCRIPTING_WASM)

extern "C"
{
  rive_ffi_status rive_ffi_register_extension(
      const rive_ffi_extension_desc* desc)
  {
    (void)desc;
    return RIVE_FFI_ERR_UNAVAILABLE;
  }

  uint32_t rive_ffi_create_grant_set(
      const rive_ffi_grant* grants,
      uint32_t count)
  {
    (void)grants;
    (void)count;
    return 0;
  }

  void rive_ffi_retain_grant_set(uint32_t grantSetId) { (void)grantSetId; }

  void rive_ffi_release_grant_set(uint32_t grantSetId) { (void)grantSetId; }

  const void* rive_ffi_call_vm_id(const rive_ffi_call_ctx* ctx)
  {
    (void)ctx;
    return nullptr;
  }

  uint32_t rive_ffi_call_grant_config(
      const rive_ffi_call_ctx* ctx,
      const char** outUtf8)
  {
    (void)ctx;
    if (outUtf8 != nullptr)
    {
      *outUtf8 = nullptr;
    }
    return 0;
  }

  void rive_ffi_async_resolve_void(rive_ffi_completion completion)
  {
    (void)completion;
  }

  void rive_ffi_async_resolve_bool(rive_ffi_completion completion, int value)
  {
    (void)completion;
    (void)value;
  }

  void rive_ffi_async_resolve_bytes(
      rive_ffi_completion completion,
      const void* data,
      uint32_t byteLen)
  {
    (void)completion;
    (void)data;
    (void)byteLen;
  }

  void rive_ffi_async_resolve_null(rive_ffi_completion completion)
  {
    (void)completion;
  }

  void rive_ffi_async_resolve_utf8(
      rive_ffi_completion completion,
      const char* utf8,
      uint32_t utf8Len)
  {
    (void)completion;
    (void)utf8;
    (void)utf8Len;
  }

  void rive_ffi_async_resolve_utf16(
      rive_ffi_completion completion,
      const uint16_t* utf16,
      uint32_t codeUnits)
  {
    (void)completion;
    (void)utf16;
    (void)codeUnits;
  }

  void rive_ffi_async_reject_utf8(
      rive_ffi_completion completion,
      const char* utf8,
      uint32_t utf8Len)
  {
    (void)completion;
    (void)utf8;
    (void)utf8Len;
  }

  int rive_ffi_async_is_cancelled(rive_ffi_completion completion)
  {
    (void)completion;
    return 1;
  }

  void rive_ffi_async_drop(rive_ffi_completion completion) { (void)completion; }
} // extern "C"

#endif // !WITH_RIVE_SCRIPTING_WASM

#if !defined(WITH_RIVE_SCRIPTING_WASM) || defined(__EMSCRIPTEN__)

extern "C"
{
  int rive_ffi_enter_vm(
      void* execEnv,
      uint32_t extId,
      rive_ffi_call_ctx* ctx,
      const char* fnName)
  {
    (void)execEnv;
    (void)extId;
    (void)ctx;
    (void)fnName;
    return 0;
  }

  void rive_ffi_leave_vm(rive_ffi_call_ctx* ctx, const char* fnName)
  {
    (void)ctx;
    (void)fnName;
  }

  int rive_ffi_enter_lane_or_vm(
      void* execEnv,
      uint32_t extId,
      rive_ffi_call_ctx* ctx,
      const char* fnName)
  {
    (void)execEnv;
    (void)extId;
    (void)ctx;
    (void)fnName;
    return 0;
  }

  void rive_ffi_leave_lane_or_vm(rive_ffi_call_ctx* ctx, const char* fnName)
  {
    (void)ctx;
    (void)fnName;
  }

  int rive_ffi_enter_worker_async(
      void* execEnv,
      uint32_t extId,
      rive_ffi_call_ctx* ctx,
      const char* fnName)
  {
    (void)execEnv;
    (void)extId;
    (void)ctx;
    (void)fnName;
    return 0;
  }

  void rive_ffi_trap(
      const rive_ffi_call_ctx* ctx,
      const char* fnName,
      const char* message)
  {
    (void)ctx;
    (void)fnName;
    (void)message;
  }

  int rive_ffi_read_managed_bytes(
      const rive_ffi_call_ctx* ctx,
      uint32_t ptr,
      uint32_t align,
      uint32_t elemSize,
      int nullable,
      const void** outData,
      uint32_t* outByteLen,
      int* outIsNull,
      const char* fnName)
  {
    (void)ctx;
    (void)ptr;
    (void)align;
    (void)elemSize;
    (void)nullable;
    (void)fnName;
    if (outData != nullptr)
    {
      *outData = nullptr;
    }
    if (outByteLen != nullptr)
    {
      *outByteLen = 0;
    }
    if (outIsNull != nullptr)
    {
      *outIsNull = 0;
    }
    return 0;
  }

  int rive_ffi_read_typed_array(
      const rive_ffi_call_ctx* ctx,
      uint32_t viewPtr,
      uint32_t align,
      uint32_t elemSize,
      int nullable,
      const void** outData,
      uint32_t* outByteLen,
      int* outIsNull,
      const char* fnName)
  {
    (void)ctx;
    (void)viewPtr;
    (void)align;
    (void)elemSize;
    (void)nullable;
    (void)fnName;
    if (outData != nullptr)
    {
      *outData = nullptr;
    }
    if (outByteLen != nullptr)
    {
      *outByteLen = 0;
    }
    if (outIsNull != nullptr)
    {
      *outIsNull = 0;
    }
    return 0;
  }

  int rive_ffi_read_struct(
      const rive_ffi_call_ctx* ctx,
      uint32_t ptr,
      uint32_t size,
      uint32_t align,
      const void** outData,
      const char* fnName)
  {
    (void)ctx;
    (void)ptr;
    (void)size;
    (void)align;
    (void)fnName;
    if (outData != nullptr)
    {
      *outData = nullptr;
    }
    return 0;
  }

  void* rive_ffi_resolve_resource(
      const rive_ffi_call_ctx* ctx,
      uint32_t handle,
      uint32_t typeId,
      int nullable,
      const char* fnName)
  {
    (void)ctx;
    (void)handle;
    (void)typeId;
    (void)nullable;
    (void)fnName;
    return nullptr;
  }

  uint32_t rive_ffi_mint_resource(
      const rive_ffi_call_ctx* ctx,
      void* object,
      uint32_t typeId,
      int nullable,
      const char* fnName)
  {
    (void)ctx;
    (void)object;
    (void)typeId;
    (void)nullable;
    (void)fnName;
    return 0;
  }

  uint32_t rive_ffi_write_result_bytes(
      const rive_ffi_call_ctx* ctx,
      uint32_t outPtr,
      uint32_t outCap,
      const void* data,
      uint32_t byteLen,
      const char* fnName)
  {
    (void)ctx;
    (void)outPtr;
    (void)outCap;
    (void)data;
    (void)byteLen;
    (void)fnName;
    return RIVE_FFI_NULL_SIZE;
  }

  uint32_t rive_ffi_write_result_utf8(
      const rive_ffi_call_ctx* ctx,
      uint32_t outPtr,
      uint32_t outCap,
      const char* utf8,
      uint32_t utf8Len,
      const char* fnName)
  {
    (void)ctx;
    (void)outPtr;
    (void)outCap;
    (void)utf8;
    (void)utf8Len;
    (void)fnName;
    return RIVE_FFI_NULL_SIZE;
  }

  uint32_t rive_ffi_write_result_utf16(
      const rive_ffi_call_ctx* ctx,
      uint32_t outPtr,
      uint32_t outCap,
      const uint16_t* utf16,
      uint32_t codeUnits,
      const char* fnName)
  {
    (void)ctx;
    (void)outPtr;
    (void)outCap;
    (void)utf16;
    (void)codeUnits;
    (void)fnName;
    return RIVE_FFI_NULL_SIZE;
  }

  uint32_t rive_ffi_async_start(
      const rive_ffi_call_ctx* ctx,
      uint32_t resourceHandle,
      uint32_t resourceTypeId,
      rive_ffi_completion* outCompletion,
      const char* fnName)
  {
    (void)ctx;
    (void)resourceHandle;
    (void)resourceTypeId;
    (void)fnName;
    if (outCompletion != nullptr)
    {
      *outCompletion = 0;
    }
    return 0;
  }

  uint32_t rive_ffi_worker_post_async(
      const rive_ffi_call_ctx* ctx,
      void (*mainThunk)(
          rive_ffi_call_ctx* mainCtx,
          void* payload,
          rive_ffi_completion completion),
      void* payload,
      void (*destroyPayload)(void* payload),
      const char* fnName)
  {
    (void)ctx;
    (void)mainThunk;
    (void)fnName;
    // Abandoned before any thunk could run: the payload is freed here.
    if (destroyPayload != nullptr)
    {
      destroyPayload(payload);
    }
    return 0;
  }
} // extern "C"

#endif // !WITH_RIVE_SCRIPTING_WASM || __EMSCRIPTEN__
