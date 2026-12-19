#ifndef _RIVE_WASM_FFI_INTERNAL_HPP_
#define _RIVE_WASM_FFI_INTERNAL_HPP_

#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/refcnt.hpp"
#include "rive/wasm/ffi_abi.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rive
{
class WasmScriptingVM;
class WasmLane;
class WasmWorker;

/// Reference-counted owner of one C++ FFI extension object. Every handle
/// minted for the object (in any VM) and every in-flight async completion on
/// it holds a reference; the extension's destroy runs once, with the last.
///
/// Pins the runtime mints are tracked in a process-wide object -> pin map so
/// a second mint of a live object shares its pin; the map entry goes only
/// when the pin itself does.
struct FfiResourcePin
{
  void* object = nullptr;
  void (*destroy)(void*) = nullptr;
  uint32_t typeId = 0;
  /// Set while the pin is the object's entry in the live-object map.
  bool tracked = false;

  FfiResourcePin(void* obj, void (*dtor)(void*), uint32_t tid)
      : object(obj)
      , destroy(dtor)
      , typeId(tid)
  {}

  FfiResourcePin(const FfiResourcePin&) = delete;
  FfiResourcePin& operator=(const FfiResourcePin&) = delete;

  void ref() const { m_refs.fetch_add(1, std::memory_order_relaxed); }
  void unref() const
  {
    if (m_refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
    {
      delete this;
    }
  }
  /// Adds a reference unless the last one is already gone (the pin is being
  /// destroyed on another thread).
  bool tryRef() const
  {
    int32_t n = m_refs.load(std::memory_order_relaxed);
    while (n > 0)
    {
      if (m_refs.compare_exchange_weak(
              n,
              n + 1,
              std::memory_order_acq_rel,
              std::memory_order_relaxed))
      {
        return true;
      }
    }
    return false;
  }

  ~FfiResourcePin();

private:
  mutable std::atomic<int32_t> m_refs{1};
};

/// Returns a referenced pin owning `object` with type `typeId`: the live pin
/// when the object was already minted (from any VM), else a new tracked one.
/// Returns null with *outError set when the live pin has another type.
rcp<FfiResourcePin> ffiAcquireResourcePin(
    void* object,
    uint32_t typeId,
    void (*destroy)(void*),
    const char** outError);

/// Number of objects in the live-object map, for tests.
size_t ffiLiveResourceCount();

/// What a VM (and the lanes it starts) may call: the grant set resolved
/// against the registry when the VM started. Immutable once built, shared by
/// the VM and its lanes, so releasing the grant set afterwards changes
/// nothing.
struct FfiGrantSnapshot
{
  uint32_t grantSetId = 0;
  /// The VM the snapshot was taken for, reported by rive_ffi_call_vm_id
  /// from its lanes.
  const void* vmId = nullptr;
  std::vector<uint64_t> bits;
  std::unordered_map<uint32_t, std::string> configs;
  /// Granted names no registered extension answers to, for diagnostics.
  std::vector<std::string> unresolved;

  bool has(uint32_t extId) const
  {
    if (extId == 0)
    {
      return false;
    }
    size_t word = extId >> 6;
    return word < bits.size() && ((bits[word] >> (extId & 63)) & 1u) != 0;
  }

  /// The grant's config for extId, or null when it has none.
  const std::string* config(uint32_t extId) const
  {
    auto it = configs.find(extId);
    return it == configs.end() || it->second.empty() ? nullptr : &it->second;
  }
};

/// Resolves grantSetId against the registered extensions. Returns null for
/// grant set 0 or an unknown id (which grant nothing). On the web the
/// runner holds the grant sets, so this asks it on the calling thread.
std::shared_ptr<const FfiGrantSnapshot> ffiSnapshotGrants(
    uint32_t grantSetId,
    const void* vmId);

/// The grant set's reference count, 0 when it does not exist (tests).
uint32_t ffiGrantSetRefCount(uint32_t grantSetId);

/// Thread-safe bridge between a WasmScriptingVM and off-thread FFI completions
/// / worker-initiated async FFI calls. Held by shared_ptr so completions and
/// workers never dereference a destroyed VM.
struct FfiVmBridge
{
  struct WorkerCall
  {
    uint32_t extId = 0;
    void (*mainThunk)(rive_ffi_call_ctx*, void*, rive_ffi_completion) = nullptr;
    void* payload = nullptr;
    void (*destroyPayload)(void*) = nullptr;
    rive_ffi_completion completion = 0;
  };

  struct SettledOutcome
  {
    uint32_t token = 0;
    double status = 0;
    std::vector<uint8_t> bytes;
  };

  std::mutex mutex;
  WasmScriptingVM* vm = nullptr;
  std::vector<WorkerCall> workerCalls;
  std::vector<SettledOutcome> mainSettled;
};

#ifndef __EMSCRIPTEN__
/// Closes FFI extension registration and registers all queued extensions with
/// WAMR inside initRuntime(). An extension WAMR refuses is logged and left
/// unavailable (its imports stay unlinked); the others still register.
void registerFfiExtensionsWithWamr();
#else
/// Closes FFI extension registration as the first script VM is made. The
/// runner links each module's imports to the extensions registered by then.
void closeFfiRegistration();
#endif

/// Answers rive_ffi_v1.has(module, field) for WAMR / C++ extensions from the
/// caller's grant snapshot.
uint32_t ffiHasQuery(
    const FfiGrantSnapshot* grants,
    std::string_view module,
    std::string_view field,
    bool laneOnly);

/// Annotates an unresolved or ungranted ffi:/ffi-lane: import for tooling
/// builds; returns empty string if the import is not an FFI import.
std::string ffiDiagnoseImport(
    const FfiGrantSnapshot* grants,
    std::string_view module,
    std::string_view field,
    bool linked);

/// Destroys a Tag::ffiResource HandleTable object during VM teardown.
void ffiDestroyResourcePin(void* pinPtr);

/// Releases an extension resource handle from a VM's HandleTable.
void ffiReleaseResourceHandle(WasmScriptingVM* vm, uint32_t handle);

/// Copies the calling thread's sync overflow result slot (token == 0) into
/// out when `owner` (the ffiOwnerId of the calling VM, lane or worker) is
/// the one that stashed it; any other caller, and owner 0, reads nothing.
/// Returns the result's size. A buffer smaller than the result copies nothing
/// and keeps it, so the caller can retry with a larger one; a result that fits
/// is copied and dropped.
uint32_t ffiTakeThreadResult(uint64_t owner, uint8_t* out, uint32_t outCap);

/// Same short-buffer rule as ffiTakeThreadResult for settled async payloads
/// held in `slots` under `token`.
uint32_t ffiTakeHeldBytes(
    std::unordered_map<uint32_t, std::vector<uint8_t>>& slots,
    uint32_t token,
    uint8_t* out,
    uint32_t outCap);

/// Creates a main-lane completion delivering to `bridge` under `token`,
/// optionally pinning a resource until it settles.
rive_ffi_completion ffiCreateMainCompletion(
    std::shared_ptr<FfiVmBridge> bridge,
    uint32_t token,
    rcp<FfiResourcePin> pin);

/// Sets the wait token of a completion created before its token was known.
void ffiSetCompletionToken(rive_ffi_completion completion, uint32_t token);

/// Marks a live FFI completion cancelled: it delivers nothing, and the
/// extension sees rive_ffi_async_is_cancelled == 1 until it settles it.
void ffiCancelCompletion(rive_ffi_completion completion);

/// Number of completions not yet settled (tests).
size_t ffiLiveCompletionCount();

/// Detaches the bridge from a closing VM, dropping queued worker calls and
/// turning future settlements into no-ops.
void ffiAbandonBridge(const std::shared_ptr<FfiVmBridge>& bridge);

/// Runs queued worker async thunks on the main lane and wakes settled main
/// lane FFI tokens.
void ffiDrainBridgeOnMain(
    WasmScriptingVM* vm,
    const std::shared_ptr<FfiVmBridge>& bridge);

/// True when the bridge has queued worker calls or settled main outcomes.
bool ffiHasPendingBridgeWork(const std::shared_ptr<FfiVmBridge>& bridge);

} // namespace rive

#endif // WITH_RIVE_SCRIPTING_WASM
#endif // _RIVE_WASM_FFI_INTERNAL_HPP_
