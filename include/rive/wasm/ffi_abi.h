#ifndef _RIVE_WASM_FFI_ABI_H_
#define _RIVE_WASM_FFI_ABI_H_

// rive_ffi_v1: the C ABI between the Rive runtime and its Runtime Extensions.
//
// Extensions normally never call these functions directly: `rasc bindgen`
// generates the adapters that do, and rive/wasm/ffi.hpp wraps the rest. The
// ABI is designed to be extended without breaking built extensions:
// - every struct an extension hands the runtime starts with `structSize`,
//   so the runtime reads only the fields an older extension knows about;
// - descriptors are const: what the runtime learns at registration goes into
//   a separate, extension-owned rive_ffi_extension_state;
// - the call context is opaque storage the runtime fills, read through
//   accessor functions;
// - async completions are ids, so a late or repeated settle is harmless.

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define RIVE_FFI_ABI_VERSION 1u
#define RIVE_FFI_NULL_SIZE 0xffffffffu
/// Or'ed into a result's outCap by `*Into` helpers that pass their own
/// buffer: a result larger than the buffer is not stashed for take(0), and
/// the call only reports the byte length it needed.
#define RIVE_FFI_OUT_NO_STASH 0x80000000u

  // --- Status ---------------------------------------------------------------

  /// Result of registration and other fallible host-side calls. An int32 (not
  /// an enum) so its size is fixed across compilers and languages.
  typedef int32_t rive_ffi_status;
#define RIVE_FFI_OK 0
  /// This runtime build does not include the AnimaScript (WASM) VM.
#define RIVE_FFI_ERR_UNAVAILABLE 1
  /// Registration closed when the first script VM started.
#define RIVE_FFI_ERR_CLOSED 2
  /// The descriptor's abiVersion is not RIVE_FFI_ABI_VERSION.
#define RIVE_FFI_ERR_ABI_VERSION 3
  /// The descriptor is malformed: see rive_ffi_status_message.
#define RIVE_FFI_ERR_INVALID_DESCRIPTOR 4
  /// Another extension already registered this name.
#define RIVE_FFI_ERR_DUPLICATE_NAME 5
  /// This descriptor (its state) is already registered.
#define RIVE_FFI_ERR_ALREADY_REGISTERED 6

  /// A static, human-readable description of a status, for logs and errors.
  const char* rive_ffi_status_message(rive_ffi_status status);

  // --- Extension descriptors -------------------------------------------------

  typedef struct rive_ffi_native_entry
  {
    /// Import field, e.g. "Store.getText@6cf31952".
    const char* name;
    void* func;
    /// WAMR signature string, e.g. "(iiii)i".
    const char* signature;
  } rive_ffi_native_entry;

  typedef struct rive_ffi_resource_desc
  {
    const char* name;
    /// Destroys an object the extension handed the runtime. Required. Runs
    /// exactly once per object, on whichever thread drops the last reference
    /// (normally the file's main thread; an async completion holding the last
    /// pin can make it the thread that settles it).
    void (*destroy)(void* object);
  } rive_ffi_resource_desc;

  /// What the runtime learns about an extension at registration. Owned and
  /// zero-initialized by the extension, written only by the runtime, and
  /// read by generated adapters.
  typedef struct rive_ffi_extension_state
  {
    /// Non-zero once registered.
    uint32_t extId;
    /// Resource i of the descriptor has type id resourceTypeBase + i.
    uint32_t resourceTypeBase;
    uint32_t reserved[2];
  } rive_ffi_extension_state;

  typedef struct rive_ffi_extension_desc
  {
    /// sizeof(rive_ffi_extension_desc) as the extension was compiled.
    uint32_t structSize;
    /// RIVE_FFI_ABI_VERSION.
    uint32_t abiVersion;
    /// The @ffi id, e.g. "rive.filesystem": [A-Za-z0-9._-]+.
    const char* name;
    const rive_ffi_native_entry* mainNatives;
    uint32_t mainNativeCount;
    const rive_ffi_native_entry* laneNatives;
    uint32_t laneNativeCount;
    const rive_ffi_resource_desc* resources;
    uint32_t resourceCount;
    /// Required: where the runtime records the extension's ids.
    rive_ffi_extension_state* state;
  } rive_ffi_extension_desc;

  /// Registers an extension. Must run before the first script VM starts;
  /// after that registration is closed for the life of the process. The
  /// descriptor, its arrays and strings, and its state must stay alive and
  /// unchanged for the life of the process. A malformed descriptor (null
  /// name, null arrays with a non-zero count, an entry with a null field, a
  /// resource without destroy, no state) is rejected as a whole.
  rive_ffi_status rive_ffi_register_extension(
      const rive_ffi_extension_desc* desc);

  // --- Grants ---------------------------------------------------------------

  /// One extension granted to a file. `config` is optional extension-defined
  /// UTF-8 (NULL or "" for none) that the extension reads during calls with
  /// rive_ffi_call_grant_config, e.g. the mounts a filesystem may open.
  typedef struct rive_ffi_grant
  {
    const char* name;
    const char* config;
  } rive_ffi_grant;

  /// Creates a reference-counted grant set holding one reference for the
  /// caller. Names are resolved when a VM starts, so an extension registered
  /// after the set was created is still granted. Returns 0 (grants nothing)
  /// when count is 0 or the runtime has no AnimaScript VM.
  uint32_t rive_ffi_create_grant_set(
      const rive_ffi_grant* grants,
      uint32_t count);

  /// Adds a reference to a grant set. File::import retains the set in
  /// FileImportOptions::ffiGrants for the life of the file, so the host may
  /// release its own reference right after import.
  void rive_ffi_retain_grant_set(uint32_t grantSetId);

  /// Drops a reference; the set is freed with its last reference.
  void rive_ffi_release_grant_set(uint32_t grantSetId);

  // --- Call context ----------------------------------------------------------

  /// Per-call context. Adapters declare it with RIVE_FFI_CALL_CTX_INIT; the
  /// runtime fills the opaque storage in rive_ffi_enter_*, refusing a
  /// context whose structSize is smaller than it needs. Valid only for the
  /// call it was entered for.
  typedef struct rive_ffi_call_ctx
  {
    uint32_t structSize;
    uint32_t reserved;
    uint64_t opaque[12];
  } rive_ffi_call_ctx;

#define RIVE_FFI_CALL_CTX_INIT {(uint32_t)sizeof(rive_ffi_call_ctx), 0u, {0}}

  /// An opaque id of the script VM (one per file instance) the call came
  /// from, stable for that VM's life, for keying per-VM extension state.
  /// Calls from jobs and workers report their file's VM when it is known,
  /// NULL otherwise.
  const void* rive_ffi_call_vm_id(const rive_ffi_call_ctx* ctx);

  /// The config string the calling file's grant gave this extension. Returns
  /// its byte length and points *outUtf8 at it (valid for the call; copy it
  /// to keep it), or returns 0 with *outUtf8 = NULL when there is none.
  uint32_t rive_ffi_call_grant_config(
      const rive_ffi_call_ctx* ctx,
      const char** outUtf8);

  /// Enters a main-lane VM-bound FFI adapter (ffi:<ext>). Validates the
  /// context size, VM presence (including boot path), rejects parallel
  /// calls, checks the grant, arms the per-VM in-call guard and clears any
  /// result an earlier call left for take(0). Returns 1 on success, 0 after
  /// trapping.
  int rive_ffi_enter_vm(
      void* execEnv,
      uint32_t extId,
      rive_ffi_call_ctx* ctx,
      const char* fnName);

  /// Leaves a main-lane VM-bound FFI adapter, clearing the in-call guard.
  void rive_ffi_leave_vm(rive_ffi_call_ctx* ctx, const char* fnName);

  /// Enters a free synchronous FFI adapter (ffi-lane:<ext>), reachable from
  /// the main lane, jobs and workers. Fails closed without a VM or lane,
  /// rejects parallel calls, and checks grants on the VM or lane.
  int rive_ffi_enter_lane_or_vm(
      void* execEnv,
      uint32_t extId,
      rive_ffi_call_ctx* ctx,
      const char* fnName);

  /// Leaves a free synchronous FFI adapter.
  void rive_ffi_leave_lane_or_vm(rive_ffi_call_ctx* ctx, const char* fnName);

  /// Enters the worker-side adapter of a free async FFI function
  /// (ffi-lane:<ext>). Validates worker presence, grant, and owning VM.
  int rive_ffi_enter_worker_async(
      void* execEnv,
      uint32_t extId,
      rive_ffi_call_ctx* ctx,
      const char* fnName);

  /// Traps the calling wasm execution with "<fnName>: <message>". The first
  /// trap of a call wins.
  void rive_ffi_trap(
      const rive_ffi_call_ctx* ctx,
      const char* fnName,
      const char* message);

  // --- Arguments
  // ---------------------------------------------------------------

  /// Reads a managed string, ArrayBuffer, or StaticArray whose byte length is
  /// stored at (ptr - 4). Validates alignment, whole-element size, and bounds.
  /// The view is valid only until the adapter returns.
  int rive_ffi_read_managed_bytes(
      const rive_ffi_call_ctx* ctx,
      uint32_t ptr,
      uint32_t align,
      uint32_t elemSize,
      int nullable,
      const void** outData,
      uint32_t* outByteLen,
      int* outIsNull,
      const char* fnName);

  /// Reads an ArrayBufferView / TypedArray at viewPtr (header rtSize == 12;
  /// fields: buffer, dataStart, byteLength). Validates header, view bounds,
  /// alignment, whole-element size, and backing data bounds. The view is
  /// valid only until the adapter returns.
  int rive_ffi_read_typed_array(
      const rive_ffi_call_ctx* ctx,
      uint32_t viewPtr,
      uint32_t align,
      uint32_t elemSize,
      int nullable,
      const void** outData,
      uint32_t* outByteLen,
      int* outIsNull,
      const char* fnName);

  /// Reads a flat POD struct of `size` bytes with `align`-byte alignment.
  int rive_ffi_read_struct(
      const rive_ffi_call_ctx* ctx,
      uint32_t ptr,
      uint32_t size,
      uint32_t align,
      const void** outData,
      const char* fnName);

  // --- Resources
  // ---------------------------------------------------------------

  /// Resolves an extension resource handle checking its tag, generation and
  /// type id (state->resourceTypeBase + index). Traps on invalid, stale or
  /// wrong-type handles.
  void* rive_ffi_resolve_resource(
      const rive_ffi_call_ctx* ctx,
      uint32_t handle,
      uint32_t typeId,
      int nullable,
      const char* fnName);

  /// Mints a handle for `object`, whose ownership passes to the runtime.
  /// Minting an object that is already live (the same pointer, from any VM)
  /// shares that ownership instead: its destroy still runs once, after the
  /// last handle and pin are gone. Returning an object while its last handle
  /// or pin goes on another thread is unsafe. Returns 0 when object == NULL
  /// and nullable != 0; traps on NULL when !nullable, on an unknown type id, or
  /// on a live object minted under a different type.
  uint32_t rive_ffi_mint_resource(
      const rive_ffi_call_ctx* ctx,
      void* object,
      uint32_t typeId,
      int nullable,
      const char* fnName);

  // --- Synchronous results
  // -------------------------------------------------------

  /// Writes raw bytes to module memory [outPtr, outCap) if byteLen <= outCap,
  /// otherwise stashes a copy in the calling thread's result slot for take(0)
  /// (unless outCap carries RIVE_FFI_OUT_NO_STASH). The slot is owned by the
  /// calling VM or lane: take(0) from any other module reads nothing, and the
  /// next FFI call on the thread clears it. Returns byteLen (or
  /// RIVE_FFI_NULL_SIZE on trap).
  uint32_t rive_ffi_write_result_bytes(
      const rive_ffi_call_ctx* ctx,
      uint32_t outPtr,
      uint32_t outCap,
      const void* data,
      uint32_t byteLen,
      const char* fnName);

  /// Transcodes UTF-8 to UTF-16LE in one pass and writes to module memory or
  /// the calling thread's result slot. Returns UTF-16LE byte length.
  uint32_t rive_ffi_write_result_utf8(
      const rive_ffi_call_ctx* ctx,
      uint32_t outPtr,
      uint32_t outCap,
      const char* utf8,
      uint32_t utf8Len,
      const char* fnName);

  /// Writes UTF-16LE code units to module memory or the calling thread's
  /// result slot. Returns UTF-16LE byte length.
  uint32_t rive_ffi_write_result_utf16(
      const rive_ffi_call_ctx* ctx,
      uint32_t outPtr,
      uint32_t outCap,
      const uint16_t* utf16,
      uint32_t codeUnits,
      const char* fnName);

  /// Transcodes UTF-16LE to UTF-8 in a single pass. outCap must be at least
  /// 3 * codeUnits (worst-case bound). Returns bytes written.
  uint32_t rive_ffi_utf16_to_utf8(
      const uint16_t* utf16,
      uint32_t codeUnits,
      char* outBuf,
      uint32_t outCap);

  // --- Async
  // ---------------------------------------------------------------------

  /// An async call's pending result. 0 is never a valid completion.
  ///
  /// Contract: a completion is settled at most once. The first resolve_*,
  /// reject or drop consumes it; any later call with the same id is ignored,
  /// and is_cancelled reports 1 for it. All of these are safe from any
  /// thread, including after the calling VM is gone (the result is then
  /// discarded).
  typedef uint64_t rive_ffi_completion;

  /// Starts a main-lane async FFI call, minting a main-wait token and
  /// optionally pinning a resource so destroy waits until settlement.
  /// Requires a context entered with rive_ffi_enter_vm.
  uint32_t rive_ffi_async_start(
      const rive_ffi_call_ctx* ctx,
      uint32_t resourceHandle,
      uint32_t resourceTypeId,
      rive_ffi_completion* outCompletion,
      const char* fnName);

  /// Queues a worker-initiated free async FFI call onto its owning VM's main
  /// lane, minting and returning a worker wait token. Requires a context
  /// entered with rive_ffi_enter_worker_async.
  ///
  /// Payload ownership: when mainThunk runs, it owns `payload` and must free
  /// it (typically by moving its contents into the implementation). If the
  /// call is abandoned before mainThunk runs (VM closed, worker stopped), the
  /// runtime calls destroyPayload(payload) instead and rejects the call. If
  /// this call fails and returns 0 (bad context, no worker, null mainThunk,
  /// ...), the runtime calls destroyPayload(payload) before returning.
  uint32_t rive_ffi_worker_post_async(
      const rive_ffi_call_ctx* ctx,
      void (*mainThunk)(
          rive_ffi_call_ctx* mainCtx,
          void* payload,
          rive_ffi_completion completion),
      void* payload,
      void (*destroyPayload)(void* payload),
      const char* fnName);

  void rive_ffi_async_resolve_void(rive_ffi_completion completion);
  void rive_ffi_async_resolve_bool(rive_ffi_completion completion, int value);
  void rive_ffi_async_resolve_bytes(
      rive_ffi_completion completion,
      const void* data,
      uint32_t byteLen);
  void rive_ffi_async_resolve_null(rive_ffi_completion completion);
  void rive_ffi_async_resolve_utf8(
      rive_ffi_completion completion,
      const char* utf8,
      uint32_t utf8Len);
  void rive_ffi_async_resolve_utf16(
      rive_ffi_completion completion,
      const uint16_t* utf16,
      uint32_t codeUnits);
  void rive_ffi_async_reject_utf8(
      rive_ffi_completion completion,
      const char* utf8,
      uint32_t utf8Len);
  /// 1 when the script cancelled the call, or the completion is already
  /// settled, dropped or unknown; 0 while a result is still wanted.
  int rive_ffi_async_is_cancelled(rive_ffi_completion completion);
  /// Abandons a completion: the script's promise rejects as abandoned.
  void rive_ffi_async_drop(rive_ffi_completion completion);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // _RIVE_WASM_FFI_ABI_H_
