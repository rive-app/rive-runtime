#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/wasm/ffi_abi.h"
#include "rive/wasm/wasm_lane.hpp"
#include "rive/wasm/wasm_parallel.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"
#include "rive/wasm/wasm_workers.hpp"
#include "wasm_ffi_internal.hpp"

#ifndef __EMSCRIPTEN__
#include "wasm_export.h"
#else
#include "rive/wasm/browser_scripting_vm.hpp"
#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace rive;

#ifdef __EMSCRIPTEN__
// On the web, grant sets live in the script runner (rive_script_runner.mjs),
// whose ids FileImportOptions::ffiGrants carries; the C ABI forwards to it so
// there is one id space.
// clang-format off
EM_JS_DEPS(riveWebFfiGrants,
           "$UTF8ToString,$lengthBytesUTF8,$stringToUTF8,malloc");

EM_JS(uint32_t, riveWebFfiCreateGrantSet, (const void* grants, uint32_t count), {
    const runner = Module['riveScripting'];
    if (!runner || typeof runner['createGrantSet'] !== 'function') {
        return 0;
    }
    const list = [];
    for (let i = 0; i < count; i++) {
        const namePtr = HEAPU32[(grants >>> 2) + i * 2];
        const configPtr = HEAPU32[(grants >>> 2) + i * 2 + 1];
        if (namePtr === 0) {
            continue;
        }
        list.push({
            'name': UTF8ToString(namePtr),
            'config': configPtr === 0 ? "" : UTF8ToString(configPtr),
        });
    }
    return runner['createGrantSet'](list) >>> 0;
});

// No ?. or ?? in inline JS, the emscripten Unity up to 6.4 links cannot parse them.
EM_JS(void, riveWebFfiRetainGrantSet, (uint32_t id), {
    const runner = Module['riveScripting'];
    if (runner && runner['retainGrantSet']) {
        runner['retainGrantSet'](id >>> 0);
    }
});

EM_JS(void, riveWebFfiReleaseGrantSet, (uint32_t id), {
    const runner = Module['riveScripting'];
    if (runner && runner['releaseGrantSet']) {
        runner['releaseGrantSet'](id >>> 0);
    }
});

// A malloc'd run of name and config pairs, each zero terminated, for the
// grants a VM made now would hold. Null when it would hold none.
EM_JS(char*, riveWebFfiGrantList, (uint32_t id, uint32_t* outSize), {
    const runner = Module['riveScripting'];
    const pairs = (runner && runner['ffiGrantList'] && runner['ffiGrantList'](id >>> 0)) || [];
    // As a C string ends: at its first zero.
    const cut = (part) => part.split("\0")[0];
    let text = "";
    for (const pair of pairs) {
        text += cut(pair[0]) + "\0" + cut(pair[1]) + "\0";
    }
    const size = lengthBytesUTF8(text);
    HEAPU32[outSize >>> 2] = size;
    if (size === 0) {
        return 0;
    }
    const ptr = _malloc(size + 1);
    if (ptr !== 0) {
        stringToUTF8(text, ptr, size + 1);
    }
    return ptr;
});

// The memory of the module whose call into an extension runs on this thread,
// which only its runner reaches. A null dst or src only checks the range.
EM_JS(int, riveWebFfiRead, (uint32_t appAddr, void* dst, uint32_t size, int staged), {
    return Module['riveScripting']['ffiNativeRead'](appAddr >>> 0, dst, size >>> 0, staged);
});

EM_JS(int, riveWebFfiWrite, (uint32_t appAddr, const void* src, uint32_t size), {
    return Module['riveScripting']['ffiNativeWrite'](appAddr >>> 0, src, size >>> 0);
});

// Throws message from the import the module called, once the call returns.
EM_JS(void, riveWebFfiTrap, (const char* message), {
    Module['riveScripting']['ffiNativeTrap'](UTF8ToString(message));
});
// clang-format on
#endif

namespace
{

// --- Call context ------------------------------------------------------------

// Entered with rive_ffi_enter_vm, or rive_ffi_enter_lane_or_vm on the main
// lane: the VM's in-call guard is armed and leave must disarm it.
constexpr uint32_t kCtxVmGuard = 1u << 0;
// Entered with rive_ffi_enter_worker_async: lane is a WasmWorker.
constexpr uint32_t kCtxWorker = 1u << 1;
// Entered with rive_ffi_enter_vm: rive_ffi_async_start may use it.
constexpr uint32_t kCtxEnteredVm = 1u << 2;
// A worker-posted call's main thunk: no script is running, so traps reject
// the call's completion instead.
constexpr uint32_t kCtxThunk = 1u << 3;

constexpr uint32_t kCtxMagic = 0x31464652u; // "RFF1"
constexpr uint32_t kCtxV1Size = (uint32_t)sizeof(rive_ffi_call_ctx);

struct FfiThunkState
{
  bool trapped = false;
  std::string message;
};

// What rive_ffi_call_ctx's opaque storage holds.
struct FfiCallCtx
{
  uint32_t magic;
  uint32_t flags;
  uint32_t extId;
  uint32_t reserved;
  void* execEnv;
  WasmScriptingVM* vm;
  // The calling lane (a WasmWorker under kCtxWorker), null on the main lane.
  WasmLane* lane;
  void* moduleInst;
  // The caller's grant snapshot, kept alive by its VM or lane for the call.
  const FfiGrantSnapshot* grants;
  const void* vmId;
  FfiThunkState* thunk;
};
static_assert(
    sizeof(FfiCallCtx) <= sizeof(rive_ffi_call_ctx::opaque),
    "FfiCallCtx must fit rive_ffi_call_ctx::opaque");
static_assert(
    alignof(FfiCallCtx) <= alignof(uint64_t),
    "FfiCallCtx must align within rive_ffi_call_ctx::opaque");
static_assert(
    std::is_trivially_destructible<FfiCallCtx>::value,
    "FfiCallCtx lives in caller-owned storage");

FfiCallCtx* fillCtx(rive_ffi_call_ctx* ctx)
{
  return new (static_cast<void*>(ctx->opaque)) FfiCallCtx{
      kCtxMagic,
      0,
      0,
      0,
      nullptr,
      nullptr,
      nullptr,
      nullptr,
      nullptr,
      nullptr,
      nullptr};
}

// The context's runtime state, or null for a context that is too small or
// was never entered (or already left).
FfiCallCtx* ctxOf(const rive_ffi_call_ctx* ctx)
{
  if (ctx == nullptr || ctx->structSize < kCtxV1Size)
  {
    return nullptr;
  }
  uint32_t magic = 0;
  memcpy(&magic, ctx->opaque, sizeof(magic));
  if (magic != kCtxMagic)
  {
    return nullptr;
  }
  return std::launder(reinterpret_cast<FfiCallCtx*>(
      const_cast<uint64_t*>(static_cast<const uint64_t*>(ctx->opaque))));
}

void retireCtx(FfiCallCtx* c)
{
  if (c != nullptr)
  {
    c->magic = 0;
  }
}

std::string trapText(const char* fnName, const char* message)
{
  const char* msg = message != nullptr ? message : "ffi error";
  if (fnName != nullptr && fnName[0] != '\0')
  {
    return std::string(fnName) + ": " + msg;
  }
  return msg;
}

// How an adapter reaches the module that called it: WAMR's instance, or on
// the web the runner, which copies module memory in and out.
#ifndef __EMSCRIPTEN__
void* moduleInstOf(void* execEnv)
{
  return wasm_runtime_get_module_inst(
      reinterpret_cast<wasm_exec_env_t>(execEnv));
}

// The VM of a call on the main lane, null in a lane.
WasmScriptingVM* mainVmOf(void* execEnv)
{
  auto env = reinterpret_cast<wasm_exec_env_t>(execEnv);
  auto* vm = static_cast<WasmScriptingVM*>(wasm_runtime_get_user_data(env));
  return vm != nullptr ? vm : WasmScriptingVM::fromExecEnv(execEnv, true);
}

// Traps the script call once the adapter returns. The first trap wins.
void trapScript(void* moduleInst, const char* fnName, const char* message)
{
  if (moduleInst == nullptr)
  {
    return;
  }
  auto inst = reinterpret_cast<wasm_module_inst_t>(moduleInst);
  if (wasm_runtime_get_exception(inst) != nullptr)
  {
    return;
  }
  wasm_runtime_set_exception(inst, trapText(fnName, message).c_str());
}

bool moduleHolds(void* moduleInst, uint32_t addr, uint32_t size)
{
  return uint64_t(addr) + uint64_t(size) <= 0xffffffffull &&
         wasm_runtime_validate_app_addr(
             reinterpret_cast<wasm_module_inst_t>(moduleInst),
             addr,
             size);
}

// The bytes at addr for the length of the call. False out of range.
bool moduleView(
    void* moduleInst,
    uint32_t addr,
    uint32_t size,
    const void** out)
{
  if (!moduleHolds(moduleInst, addr, size))
  {
    return false;
  }
  *out = wasm_runtime_addr_app_to_native(
      reinterpret_cast<wasm_module_inst_t>(moduleInst),
      addr);
  return true;
}

bool moduleRead(void* moduleInst, uint32_t addr, void* dst, uint32_t size)
{
  const void* src = nullptr;
  if (!moduleView(moduleInst, addr, size, &src))
  {
    return false;
  }
  memcpy(dst, src, size);
  return true;
}

bool moduleWrite(
    void* moduleInst,
    uint32_t addr,
    const void* src,
    uint32_t size)
{
  const void* dst = nullptr;
  if (!moduleView(moduleInst, addr, size, &dst))
  {
    return false;
  }
  // The data may be a view of the same module memory.
  memmove(const_cast<void*>(dst), src, size);
  return true;
}
#else
// An adapter's execEnv is its VM on the main lane and this in a lane, which
// its thread knows.
constexpr uintptr_t kWebLaneEnv = 1;
// Stands for the module instance where a call has script memory.
void* const kWebModule = reinterpret_cast<void*>(uintptr_t(1));
// A script picks a view's size, so a larger one is checked before it is
// allocated here.
constexpr uint32_t kStageUnchecked = 64 * 1024;
// Module memory copied into librive for the calls running on this thread. The
// runner counts the copies and drops a call's own once its function returns.
thread_local std::vector<std::unique_ptr<uint8_t[]>> t_staged;

void* moduleInstOf(void*) { return kWebModule; }

WasmScriptingVM* mainVmOf(void* execEnv)
{
  return reinterpret_cast<uintptr_t>(execEnv) == kWebLaneEnv
             ? nullptr
             : static_cast<BrowserScriptingVM*>(execEnv);
}

void trapScript(void* moduleInst, const char* fnName, const char* message)
{
  if (moduleInst != nullptr)
  {
    riveWebFfiTrap(trapText(fnName, message).c_str());
  }
}

bool moduleHolds(void*, uint32_t addr, uint32_t size)
{
  return riveWebFfiRead(addr, nullptr, size, 0) != 0;
}

bool moduleView(
    void* moduleInst,
    uint32_t addr,
    uint32_t size,
    const void** out)
{
  if (size == 0 || size > kStageUnchecked)
  {
    if (!moduleHolds(moduleInst, addr, size))
    {
      return false;
    }
    if (size == 0)
    {
      static const uint8_t kEmpty = 0;
      *out = &kEmpty;
      return true;
    }
  }
  std::unique_ptr<uint8_t[]> bytes(new (std::nothrow) uint8_t[size]);
  if (bytes == nullptr)
  {
    riveWebFfiTrap("FFI call ran out of memory copying script memory");
    return false;
  }
  if (riveWebFfiRead(addr, bytes.get(), size, 1) == 0)
  {
    return false;
  }
  *out = bytes.get();
  t_staged.push_back(std::move(bytes));
  return true;
}

bool moduleRead(void*, uint32_t addr, void* dst, uint32_t size)
{
  return riveWebFfiRead(addr, dst, size, 0) != 0;
}

bool moduleWrite(void*, uint32_t addr, const void* src, uint32_t size)
{
  return riveWebFfiWrite(addr, src, size) != 0;
}
#endif

void trapCtx(const FfiCallCtx* c, const char* fnName, const char* message)
{
  if (c == nullptr)
  {
    return;
  }
  if (c->thunk != nullptr)
  {
    if (!c->thunk->trapped)
    {
      c->thunk->trapped = true;
      c->thunk->message = trapText(fnName, message);
    }
    return;
  }
  trapScript(c->moduleInst, fnName, message);
}

// --- Per-thread sync result slot
// ----------------------------------------------

// Per-thread overflow result slot for synchronous FFI calls returning text or
// byte/typed arrays larger than the caller's scratch buffer. Tagged with the
// ffiOwnerId of the VM or lane that produced it, never its address, so
// take(0) from any other module on the same thread reads nothing, even one
// built where the producer was freed. Cleared whenever an FFI call is
// entered.
thread_local std::vector<uint8_t> t_ffiResultSlot;
thread_local bool t_ffiHasResult = false;
thread_local uint64_t t_ffiResultOwner = 0;

void clearThreadResult()
{
  t_ffiResultSlot.clear();
  t_ffiResultSlot.shrink_to_fit();
  t_ffiHasResult = false;
  t_ffiResultOwner = 0;
}

// The VM or lane a call context belongs to, matching ffiTakeImpl's lookup.
uint64_t ctxResultOwner(const FfiCallCtx* c)
{
  if (c->vm != nullptr)
  {
    return c->vm->ffiOwnerId();
  }
  return c->lane != nullptr ? c->lane->ffiOwnerId() : 0;
}

// --- Registry
// ------------------------------------------------------------------

#ifdef __EMSCRIPTEN__
using NativeRow = rive_ffi_native_entry;

NativeRow nativeRow(const char* field, void* func, const char* signature)
{
  return {field, func, signature};
}
#else
using NativeRow = NativeSymbol;

NativeRow nativeRow(const char* field, void* func, const char* signature)
{
  return {field, func, signature, (void*)&wasm_runtime_rive_leaf_native};
}
#endif

struct ResourceType
{
  void (*destroy)(void*) = nullptr;
  uint32_t extId = 0;
};

struct RegisteredExtension
{
  // Copies of what the runtime needs from the descriptor. A deque keeps each
  // string where it is, so the c_str()s handed to WAMR stay valid.
  std::deque<std::string> strings;
  std::string name;
  std::string mainModuleName;
  std::string laneModuleName;
  uint32_t extId = 0;
  // False when WAMR refused its natives: its imports stay unlinked.
  bool available = true;
  std::unordered_set<std::string> mainFields;
  std::unordered_set<std::string> laneFields;
  // Base function names (before @digest) to diagnose digest mismatches.
  std::unordered_set<std::string> mainBaseNames;
  std::unordered_set<std::string> laneBaseNames;
  // Immortal writable tables: WAMR is handed them and sorts them in place,
  // and the web's runner links its imports from them.
  std::vector<NativeRow> mainSymbols;
  std::vector<NativeRow> laneSymbols;
};

struct GrantSetRecord
{
  uint32_t refCount = 1;
  std::vector<std::pair<std::string, std::string>> grants;
};

struct FfiRegistry
{
  std::mutex mutex;
  bool closed = false;
  // Deque keeps RegisteredExtension addresses stable forever (immortal).
  std::deque<RegisteredExtension> extensions;
  std::unordered_map<std::string, uint32_t> extByName;
  std::unordered_set<const rive_ffi_extension_state*> states;
  // Resource types indexed by type id (1-based; slot 0 unused).
  std::vector<ResourceType> resourceTypes{ResourceType{}};
  uint32_t nextGrantSetId = 1;
  std::unordered_map<uint32_t, GrantSetRecord> grantSets;
};

// Leaked intentionally so immortal WAMR descriptors outlive static destructors.
FfiRegistry& registry()
{
  static FfiRegistry* reg = new FfiRegistry();
  return *reg;
}

std::string_view fieldBaseName(std::string_view field)
{
  size_t at = field.rfind('@');
  return at == std::string_view::npos ? field : field.substr(0, at);
}

bool validExtensionName(const char* name)
{
  if (name == nullptr || name[0] == '\0')
  {
    return false;
  }
  for (const char* p = name; *p != '\0'; ++p)
  {
    char c = *p;
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    if (!ok)
    {
      return false;
    }
  }
  return true;
}

// Why a descriptor is malformed, or null when it is well formed.
const char* descriptorDefect(const rive_ffi_extension_desc* desc)
{
  if (desc->structSize < (uint32_t)sizeof(rive_ffi_extension_desc))
  {
    return "structSize is smaller than rive_ffi_extension_desc v1";
  }
  if (!validExtensionName(desc->name))
  {
    return "name must be a non-empty [A-Za-z0-9._-]+";
  }
  if (desc->state == nullptr)
  {
    return "state is null";
  }
  auto checkEntries = [](const rive_ffi_native_entry* entries,
                         uint32_t count) -> const char* {
    if (count == 0)
    {
      return nullptr;
    }
    if (entries == nullptr)
    {
      return "a native entry array is null with a non-zero count";
    }
    std::unordered_set<std::string_view> seen;
    for (uint32_t i = 0; i < count; ++i)
    {
      const rive_ffi_native_entry& e = entries[i];
      if (e.name == nullptr || e.name[0] == '\0' || e.func == nullptr ||
          e.signature == nullptr)
      {
        return "a native entry has a null name, func or signature";
      }
      if (!seen.insert(e.name).second)
      {
        return "a native entry name repeats";
      }
    }
    return nullptr;
  };
  if (const char* defect = checkEntries(
          desc->mainNatives,
          desc->mainNativeCount))
  {
    return defect;
  }
  if (const char* defect = checkEntries(
          desc->laneNatives,
          desc->laneNativeCount))
  {
    return defect;
  }
  if (desc->resourceCount > 0)
  {
    if (desc->resources == nullptr)
    {
      return "resources is null with a non-zero resourceCount";
    }
    for (uint32_t i = 0; i < desc->resourceCount; ++i)
    {
      if (desc->resources[i].name == nullptr ||
          desc->resources[i].destroy == nullptr)
      {
        return "a resource has a null name or destroy";
      }
    }
  }
  return nullptr;
}

// Decodes UTF-8 to UTF-16LE in a single pass. The output never has more
// code units than the input has bytes.
void utf8ToUtf16(const char* utf8, uint32_t utf8Len, std::vector<uint16_t>& out)
{
  out.clear();
  if (utf8 == nullptr || utf8Len == 0)
  {
    return;
  }
  out.reserve(utf8Len);
  const auto* p = reinterpret_cast<const uint8_t*>(utf8);
  size_t n = utf8Len;
  size_t i = 0;
  while (i < n)
  {
    uint32_t cp = 0xfffd;
    uint8_t b0 = p[i];
    if (b0 < 0x80)
    {
      cp = b0;
      i += 1;
    }
    else if ((b0 & 0xe0) == 0xc0 && i + 1 < n && (p[i + 1] & 0xc0) == 0x80)
    {
      cp = ((b0 & 0x1fu) << 6) | (p[i + 1] & 0x3fu);
      i += 2;
    }
    else if (
        (b0 & 0xf0) == 0xe0 && i + 2 < n && (p[i + 1] & 0xc0) == 0x80 &&
        (p[i + 2] & 0xc0) == 0x80)
    {
      cp = ((b0 & 0x0fu) << 12) | ((p[i + 1] & 0x3fu) << 6) |
           (p[i + 2] & 0x3fu);
      i += 3;
    }
    else if (
        (b0 & 0xf8) == 0xf0 && i + 3 < n && (p[i + 1] & 0xc0) == 0x80 &&
        (p[i + 2] & 0xc0) == 0x80 && (p[i + 3] & 0xc0) == 0x80)
    {
      cp = ((b0 & 0x07u) << 18) | ((p[i + 1] & 0x3fu) << 12) |
           ((p[i + 2] & 0x3fu) << 6) | (p[i + 3] & 0x3fu);
      i += 4;
    }
    else
    {
      i += 1;
    }
    if (cp <= 0xffff)
    {
      out.push_back(static_cast<uint16_t>(cp));
    }
    else if (cp <= 0x10ffff)
    {
      cp -= 0x10000;
      out.push_back(static_cast<uint16_t>(0xd800u | (cp >> 10)));
      out.push_back(static_cast<uint16_t>(0xdc00u | (cp & 0x3ffu)));
    }
    else
    {
      out.push_back(0xfffdu);
    }
  }
}

// The largest UTF-16 result, in code units, whose byte length is not
// RIVE_FFI_NULL_SIZE and fits in uint32.
constexpr size_t kMaxResultCodeUnits = (RIVE_FFI_NULL_SIZE - 1u) / 2u;

// --- Live resource objects ---------------------------------------------------

struct PinMap
{
  std::mutex mutex;
  std::unordered_map<void*, FfiResourcePin*> live;
};

PinMap& pinMap()
{
  static PinMap* map = new PinMap();
  return *map;
}

// --- Completions
// -----------------------------------------------------------------

struct CompletionState
{
  uint32_t token = 0;
  bool isWorker = false;
  bool cancelled = false;
  std::shared_ptr<FfiVmBridge> bridge;
  rcp<WasmWorker> worker;
  rcp<FfiResourcePin> resourcePin;
};

struct CompletionSlot
{
  // Never 0, so an id is never 0.
  uint32_t generation = 1;
  bool live = false;
  CompletionState state;
};

// Completion ids are (generation << 32) | (slot + 1). A settled slot bumps
// its generation, so an id that was settled never names a live completion
// again (until its 32-bit generation wraps).
struct CompletionRegistry
{
  std::mutex mutex;
  std::vector<CompletionSlot> slots;
  std::vector<uint32_t> freeSlots;
  size_t liveCount = 0;

  CompletionSlot* find(rive_ffi_completion id)
  {
    uint32_t index = static_cast<uint32_t>(id & 0xffffffffu);
    uint32_t generation = static_cast<uint32_t>(id >> 32);
    if (index == 0 || index > slots.size())
    {
      return nullptr;
    }
    CompletionSlot& slot = slots[index - 1];
    return slot.live && slot.generation == generation ? &slot : nullptr;
  }

  rive_ffi_completion add(CompletionState state)
  {
    uint32_t index;
    if (!freeSlots.empty())
    {
      index = freeSlots.back();
      freeSlots.pop_back();
    }
    else
    {
      if (slots.size() >= 0xfffffffeu)
      {
        return 0;
      }
      slots.emplace_back();
      index = static_cast<uint32_t>(slots.size() - 1);
    }
    CompletionSlot& slot = slots[index];
    slot.live = true;
    slot.state = std::move(state);
    ++liveCount;
    return (uint64_t(slot.generation) << 32) | uint64_t(index + 1u);
  }

  // Removes the live completion `id` names, if any, into *out.
  bool take(rive_ffi_completion id, CompletionState* out)
  {
    CompletionSlot* slot = find(id);
    if (slot == nullptr)
    {
      return false;
    }
    *out = std::move(slot->state);
    slot->state = CompletionState{};
    slot->live = false;
    if (++slot->generation == 0)
    {
      slot->generation = 1;
    }
    freeSlots.push_back(static_cast<uint32_t>(slot - slots.data()));
    --liveCount;
    return true;
  }
};

CompletionRegistry& completions()
{
  static CompletionRegistry* reg = new CompletionRegistry();
  return *reg;
}

rive_ffi_completion addCompletion(CompletionState state)
{
  CompletionRegistry& reg = completions();
  std::lock_guard<std::mutex> lock(reg.mutex);
  return reg.add(std::move(state));
}

// Settles a completion at most once: the first call delivers (unless it was
// cancelled), any later call with the same id finds nothing and is ignored.
void settleCompletion(
    rive_ffi_completion id,
    double status,
    std::vector<uint8_t> bytes)
{
  if (id == 0)
  {
    return;
  }
  CompletionState state;
  {
    CompletionRegistry& reg = completions();
    std::lock_guard<std::mutex> lock(reg.mutex);
    if (!reg.take(id, &state))
    {
      return;
    }
  }
  if (!state.cancelled)
  {
    if (state.isWorker)
    {
      if (state.worker != nullptr)
      {
        state.worker->settleFfiWait(state.token, status, std::move(bytes));
      }
    }
    else if (state.bridge != nullptr)
    {
      std::lock_guard<std::mutex> lock(state.bridge->mutex);
      if (state.bridge->vm != nullptr)
      {
        state.bridge->mainSettled.push_back(
            {state.token, status, std::move(bytes)});
      }
    }
  }
  // The resource pin (and its destroy, with the last reference) goes here,
  // outside every lock, on the settling thread.
}

void rejectCompletion(rive_ffi_completion id, std::string_view message)
{
  std::vector<uint16_t> units;
  utf8ToUtf16(
      message.data(),
      static_cast<uint32_t>(
          std::min<size_t>(message.size(), kMaxResultCodeUnits)),
      units);
  if (units.size() > kMaxResultCodeUnits)
  {
    units.resize(kMaxResultCodeUnits);
  }
  uint32_t byteLen = static_cast<uint32_t>(units.size() * 2u);
  std::vector<uint8_t> bytes(byteLen);
  if (byteLen > 0)
  {
    memcpy(bytes.data(), units.data(), byteLen);
  }
  settleCompletion(id, -static_cast<double>(byteLen) - 1.0, std::move(bytes));
}

} // namespace

// --- Internal runtime hooks --------------------------------------------------

FfiResourcePin::~FfiResourcePin()
{
  if (tracked)
  {
    PinMap& map = pinMap();
    std::lock_guard<std::mutex> lock(map.mutex);
    auto it = map.live.find(object);
    if (it == map.live.end() || it->second != this)
    {
      // A newer pin took the object over and destroys it.
      return;
    }
    map.live.erase(it);
  }
  if (object != nullptr && destroy != nullptr)
  {
    destroy(object);
  }
}

rcp<FfiResourcePin> rive::ffiAcquireResourcePin(
    void* object,
    uint32_t typeId,
    void (*destroy)(void*),
    const char** outError)
{
  if (outError != nullptr)
  {
    *outError = nullptr;
  }
  PinMap& map = pinMap();
  std::unique_lock<std::mutex> lock(map.mutex);
  auto it = map.live.find(object);
  if (it != map.live.end())
  {
    FfiResourcePin* live = it->second;
    if (live->tryRef())
    {
      if (live->typeId != typeId)
      {
        // The last reference takes the lock as it goes.
        lock.unlock();
        live->unref();
        if (outError != nullptr)
        {
          *outError =
              "extension returned a live resource under a different type";
        }
        return nullptr;
      }
      return rcp<FfiResourcePin>(live);
    }
    // Its last reference is going on another thread, before its destroy, so
    // a new pin takes the object over.
    map.live.erase(it);
  }
  auto* pin = new FfiResourcePin(object, destroy, typeId);
  pin->tracked = true;
  map.live[object] = pin;
  return rcp<FfiResourcePin>(pin);
}

size_t rive::ffiLiveResourceCount()
{
  PinMap& map = pinMap();
  std::lock_guard<std::mutex> lock(map.mutex);
  return map.live.size();
}

#ifndef __EMSCRIPTEN__
void rive::registerFfiExtensionsWithWamr()
{
  FfiRegistry& reg = registry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  if (reg.closed)
  {
    return;
  }
  reg.closed = true;
  for (RegisteredExtension& ext : reg.extensions)
  {
    bool mainOk = ext.mainSymbols.empty() ||
                  wasm_runtime_register_natives(
                      ext.mainModuleName.c_str(),
                      ext.mainSymbols.data(),
                      static_cast<uint32_t>(ext.mainSymbols.size()));
    bool laneOk = mainOk &&
                  (ext.laneSymbols.empty() ||
                   wasm_runtime_register_natives(
                       ext.laneModuleName.c_str(),
                       ext.laneSymbols.data(),
                       static_cast<uint32_t>(ext.laneSymbols.size())));
    if (mainOk && laneOk)
    {
      continue;
    }
    if (mainOk && !ext.mainSymbols.empty())
    {
      wasm_runtime_unregister_natives(
          ext.mainModuleName.c_str(),
          ext.mainSymbols.data());
    }
    ext.available = false;
    fprintf(
        stderr,
        "rive_ffi: the script VM refused the natives of extension '%s'; "
        "its functions stay unlinked\n",
        ext.name.c_str());
  }
}
#endif

#ifdef __EMSCRIPTEN__
void rive::closeFfiRegistration()
{
  FfiRegistry& reg = registry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  reg.closed = true;
}

namespace
{
// The grants the runner holds under id.
std::vector<std::pair<std::string, std::string>> webGrants(uint32_t id)
{
  std::vector<std::pair<std::string, std::string>> grants;
  uint32_t size = 0;
  char* list = riveWebFfiGrantList(id, &size);
  if (list == nullptr)
  {
    return grants;
  }
  for (const char* at = list; at < list + size;)
  {
    std::string name(at);
    at += name.size() + 1;
    std::string config(at);
    at += config.size() + 1;
    grants.emplace_back(std::move(name), std::move(config));
  }
  free(list);
  return grants;
}
} // namespace
#endif

std::shared_ptr<const FfiGrantSnapshot> rive::ffiSnapshotGrants(
    uint32_t grantSetId,
    const void* vmId)
{
  if (grantSetId == 0)
  {
    return nullptr;
  }
  FfiRegistry& reg = registry();
#ifdef __EMSCRIPTEN__
  // Asked before the lock, as the answer comes from JS.
  auto grants = webGrants(grantSetId);
  if (grants.empty())
  {
    return nullptr;
  }
  std::lock_guard<std::mutex> lock(reg.mutex);
#else
  std::lock_guard<std::mutex> lock(reg.mutex);
  auto setIt = reg.grantSets.find(grantSetId);
  if (setIt == reg.grantSets.end())
  {
    return nullptr;
  }
  const auto& grants = setIt->second.grants;
#endif
  auto snapshot = std::make_shared<FfiGrantSnapshot>();
  snapshot->grantSetId = grantSetId;
  snapshot->vmId = vmId;
  for (const auto& grant : grants)
  {
    auto extIt = reg.extByName.find(grant.first);
    if (extIt == reg.extByName.end() ||
        !reg.extensions[extIt->second - 1].available)
    {
      snapshot->unresolved.push_back(grant.first);
      continue;
    }
    uint32_t extId = extIt->second;
    size_t word = extId >> 6;
    if (snapshot->bits.size() <= word)
    {
      snapshot->bits.resize(word + 1, 0);
    }
    snapshot->bits[word] |= uint64_t(1) << (extId & 63);
    if (!grant.second.empty())
    {
      snapshot->configs.emplace(extId, grant.second);
    }
  }
  return snapshot;
}

uint32_t rive::ffiGrantSetRefCount(uint32_t grantSetId)
{
  FfiRegistry& reg = registry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  auto it = reg.grantSets.find(grantSetId);
  return it == reg.grantSets.end() ? 0u : it->second.refCount;
}

uint32_t rive::ffiHasQuery(
    const FfiGrantSnapshot* grants,
    std::string_view module,
    std::string_view field,
    bool laneOnly)
{
  if (grants == nullptr || module.empty())
  {
    return 0;
  }
  // Allow callers to pass either "acme.store" or
  // "ffi:acme.store"/"ffi-lane:acme.store".
  if (module.size() > 4 && module.substr(0, 4) == "ffi:")
  {
    if (laneOnly)
    {
      return 0;
    }
    module = module.substr(4);
  }
  else if (module.size() > 9 && module.substr(0, 9) == "ffi-lane:")
  {
    module = module.substr(9);
  }
  FfiRegistry& reg = registry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  auto extIt = reg.extByName.find(std::string(module));
  if (extIt == reg.extByName.end())
  {
    return 0;
  }
  uint32_t extId = extIt->second;
  const RegisteredExtension& ext = reg.extensions[extId - 1];
  if (!ext.available || !grants->has(extId))
  {
    return 0;
  }
  if (field.empty())
  {
    // A lane reaches only an extension's lane functions.
    return laneOnly ? (!ext.laneFields.empty() ? 1u : 0u) : 1u;
  }
  std::string fieldStr(field);
  if (laneOnly)
  {
    return ext.laneFields.count(fieldStr) != 0 ? 1u : 0u;
  }
  return (ext.mainFields.count(fieldStr) != 0 ||
          ext.laneFields.count(fieldStr) != 0)
             ? 1u
             : 0u;
}

std::string rive::ffiDiagnoseImport(
    const FfiGrantSnapshot* grants,
    std::string_view module,
    std::string_view field,
    bool linked)
{
  bool isMain = module.size() > 4 && module.substr(0, 4) == "ffi:";
  bool isLane = module.size() > 9 && module.substr(0, 9) == "ffi-lane:";
  if (!isMain && !isLane)
  {
    return {};
  }
  std::string_view extName = isMain ? module.substr(4) : module.substr(9);
  std::string prefix = std::string(module) + "." + std::string(field);

  FfiRegistry& reg = registry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  auto extIt = reg.extByName.find(std::string(extName));
  if (extIt == reg.extByName.end())
  {
    return prefix + " (ffi extension '" + std::string(extName) +
           "' not registered)";
  }
  uint32_t extId = extIt->second;
  const RegisteredExtension& ext = reg.extensions[extId - 1];
  if (!ext.available)
  {
    return prefix + " (ffi extension '" + std::string(extName) +
           "' could not register its natives with the script VM)";
  }
  if (!linked)
  {
    const auto& baseNames = isMain ? ext.mainBaseNames : ext.laneBaseNames;
    if (baseNames.count(std::string(fieldBaseName(field))) != 0)
    {
      return prefix + " (ffi digest mismatch: host and script were built from "
                      "different declarations)";
    }
    return prefix + " (ffi function not found in '" + std::string(extName) +
           "')";
  }
  if (grants == nullptr || !grants->has(extId))
  {
    return prefix + " (ffi extension '" + std::string(extName) +
           "' not granted to this file)";
  }
  return {};
}

void rive::ffiDestroyResourcePin(void* pinPtr)
{
  if (pinPtr != nullptr)
  {
    static_cast<FfiResourcePin*>(pinPtr)->unref();
  }
}

void rive::ffiReleaseResourceHandle(WasmScriptingVM* vm, uint32_t handle)
{
  if (vm == nullptr || handle == 0)
  {
    return;
  }
  void* raw = vm->handles().resolve(
      handle,
      WasmScriptingVM::HandleTable::Tag::ffiResource);
  if (raw == nullptr)
  {
    return;
  }
  auto* pin = static_cast<FfiResourcePin*>(raw);
  vm->handles().release(handle, WasmScriptingVM::HandleTable::Tag::ffiResource);
  // The object leaves the live map only with its pin (~FfiResourcePin), so
  // an async call still pinning it keeps it shared.
  pin->unref();
}

uint32_t rive::ffiTakeThreadResult(
    uint64_t owner,
    uint8_t* out,
    uint32_t outCap)
{
  if (!t_ffiHasResult || owner == 0 || owner != t_ffiResultOwner)
  {
    return 0;
  }
  uint32_t size = static_cast<uint32_t>(t_ffiResultSlot.size());
  if (size > outCap || (size > 0 && out == nullptr))
  {
    // Too small: keep the result so the caller can retry.
    return size;
  }
  if (size > 0)
  {
    memcpy(out, t_ffiResultSlot.data(), size);
  }
  clearThreadResult();
  return size;
}

uint32_t rive::ffiTakeHeldBytes(
    std::unordered_map<uint32_t, std::vector<uint8_t>>& slots,
    uint32_t token,
    uint8_t* out,
    uint32_t outCap)
{
  auto it = slots.find(token);
  if (it == slots.end())
  {
    return 0;
  }
  const std::vector<uint8_t>& bytes = it->second;
  uint32_t size = static_cast<uint32_t>(bytes.size());
  if (size > outCap || (size > 0 && out == nullptr))
  {
    return size;
  }
  if (size > 0)
  {
    memcpy(out, bytes.data(), size);
  }
  slots.erase(it);
  return size;
}

rive_ffi_completion rive::ffiCreateMainCompletion(
    std::shared_ptr<FfiVmBridge> bridge,
    uint32_t token,
    rcp<FfiResourcePin> pin)
{
  CompletionState state;
  state.token = token;
  state.isWorker = false;
  state.bridge = std::move(bridge);
  state.resourcePin = std::move(pin);
  return addCompletion(std::move(state));
}

void rive::ffiSetCompletionToken(rive_ffi_completion completion, uint32_t token)
{
  CompletionRegistry& reg = completions();
  std::lock_guard<std::mutex> lock(reg.mutex);
  if (CompletionSlot* slot = reg.find(completion))
  {
    slot->state.token = token;
  }
}

void rive::ffiCancelCompletion(rive_ffi_completion completion)
{
  std::shared_ptr<FfiVmBridge> droppedBridge;
  rcp<WasmWorker> droppedWorker;
  {
    CompletionRegistry& reg = completions();
    std::lock_guard<std::mutex> lock(reg.mutex);
    CompletionSlot* slot = reg.find(completion);
    if (slot == nullptr)
    {
      return;
    }
    slot->state.cancelled = true;
    droppedBridge = std::move(slot->state.bridge);
    droppedWorker = std::move(slot->state.worker);
  }
  // Dropped outside the registry lock.
}

size_t rive::ffiLiveCompletionCount()
{
  CompletionRegistry& reg = completions();
  std::lock_guard<std::mutex> lock(reg.mutex);
  return reg.liveCount;
}

void rive::ffiAbandonBridge(const std::shared_ptr<FfiVmBridge>& bridge)
{
  if (bridge == nullptr)
  {
    return;
  }
  std::vector<FfiVmBridge::WorkerCall> droppedCalls;
  {
    std::lock_guard<std::mutex> lock(bridge->mutex);
    bridge->vm = nullptr;
    droppedCalls.swap(bridge->workerCalls);
    bridge->mainSettled.clear();
  }
  for (auto& call : droppedCalls)
  {
    // Abandoned before its thunk ran: the payload is still the runtime's.
    if (call.destroyPayload != nullptr)
    {
      call.destroyPayload(call.payload);
    }
    rejectCompletion(call.completion, "VM closed");
  }
}

void rive::ffiDrainBridgeOnMain(
    WasmScriptingVM* vm,
    const std::shared_ptr<FfiVmBridge>& bridge)
{
  if (vm == nullptr || bridge == nullptr)
  {
    return;
  }
  std::vector<FfiVmBridge::WorkerCall> calls;
  std::vector<FfiVmBridge::SettledOutcome> settled;
  {
    std::lock_guard<std::mutex> lock(bridge->mutex);
    calls.swap(bridge->workerCalls);
    settled.swap(bridge->mainSettled);
  }
  for (auto& call : calls)
  {
    if (rive_ffi_async_is_cancelled(call.completion) != 0)
    {
      // The worker stopped (or the call was otherwise abandoned) before its
      // thunk ran: the payload is still the runtime's to free.
      if (call.destroyPayload != nullptr)
      {
        call.destroyPayload(call.payload);
      }
      rive_ffi_async_drop(call.completion);
      continue;
    }
    // The thunk runs outside any script call, so a trap it raises rejects
    // the call's completion (a no-op once the thunk settled it).
    FfiThunkState thunk;
    rive_ffi_call_ctx ctx = RIVE_FFI_CALL_CTX_INIT;
    FfiCallCtx* c = fillCtx(&ctx);
    c->flags = kCtxThunk;
    c->extId = call.extId;
    c->vm = vm;
    c->grants = vm->ffiGrantSnapshot();
    c->vmId = vm;
    c->thunk = &thunk;
    vm->enterFfiCall();
    clearThreadResult();
    // The thunk owns the payload from here on.
    call.mainThunk(&ctx, call.payload, call.completion);
    vm->leaveFfiCall();
    retireCtx(c);
    if (thunk.trapped)
    {
      rejectCompletion(call.completion, thunk.message);
    }
  }
  for (auto& outcome : settled)
  {
    vm->ffiDeliverMainSettled(
        outcome.token,
        outcome.status,
        std::move(outcome.bytes));
  }
}

bool rive::ffiHasPendingBridgeWork(const std::shared_ptr<FfiVmBridge>& bridge)
{
  if (bridge == nullptr)
  {
    return false;
  }
  std::lock_guard<std::mutex> lock(bridge->mutex);
  return !bridge->workerCalls.empty() || !bridge->mainSettled.empty();
}

bool WasmScriptingVM::hasFfiGrant(uint32_t extId) const
{
  return m_ffiSnapshot != nullptr && m_ffiSnapshot->has(extId);
}

bool WasmLane::hasFfiGrant(uint32_t extId) const
{
  return m_ffiSnapshot != nullptr && m_ffiSnapshot->has(extId);
}

#ifdef __EMSCRIPTEN__
// --- For the web's runner ----------------------------------------------------

// An extension's main or lane rows, for the runner to bind imports to: out
// takes the first row and the count. 0 when no extension has the name.
extern "C" EMSCRIPTEN_KEEPALIVE int rive_web_ffi_natives(
    const char* name,
    uint32_t lane,
    uint32_t* out)
{
  FfiRegistry& reg = registry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  auto it = reg.extByName.find(name);
  if (it == reg.extByName.end())
  {
    return 0;
  }
  const RegisteredExtension& ext = reg.extensions[it->second - 1];
  const std::vector<NativeRow>& rows = lane != 0 ? ext.laneSymbols
                                                 : ext.mainSymbols;
  out[0] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rows.data()));
  out[1] = static_cast<uint32_t>(rows.size());
  return 1;
}

// Drops this thread's staged copies past the first count, and says how many
// there were.
extern "C" EMSCRIPTEN_KEEPALIVE uint32_t rive_web_ffi_unstage(uint32_t count)
{
  uint32_t held = static_cast<uint32_t>(t_staged.size());
  if (count < held)
  {
    t_staged.resize(count);
  }
  return held;
}

// A lane's take(0): the result its last call left on this thread.
extern "C" EMSCRIPTEN_KEEPALIVE uint32_t
rive_web_ffi_lane_take(uint8_t* out, uint32_t outCap)
{
  WasmLane* lane = WasmLane::current();
  return lane != nullptr ? ffiTakeThreadResult(lane->ffiOwnerId(), out, outCap)
                         : 0;
}
#endif

// --- Public C Support API (ffi_abi.h) ----------------------------------------

extern "C"
{

  rive_ffi_status rive_ffi_register_extension(
      const rive_ffi_extension_desc* desc)
  {
    if (desc == nullptr)
    {
      fprintf(stderr, "rive_ffi_register_extension: descriptor is null\n");
      return RIVE_FFI_ERR_INVALID_DESCRIPTOR;
    }
    if (desc->abiVersion != RIVE_FFI_ABI_VERSION)
    {
      return RIVE_FFI_ERR_ABI_VERSION;
    }
    if (const char* defect = descriptorDefect(desc))
    {
      fprintf(
          stderr,
          "rive_ffi_register_extension(%s): %s\n",
          validExtensionName(desc->name) ? desc->name : "?",
          defect);
      return RIVE_FFI_ERR_INVALID_DESCRIPTOR;
    }
    FfiRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    if (reg.states.count(desc->state) != 0)
    {
      return RIVE_FFI_ERR_ALREADY_REGISTERED;
    }
    std::string name(desc->name);
    if (reg.extByName.count(name) != 0)
    {
      return RIVE_FFI_ERR_DUPLICATE_NAME;
    }
    if (reg.closed)
    {
      return RIVE_FFI_ERR_CLOSED;
    }
    if (reg.resourceTypes.size() + desc->resourceCount > 0xffffffffu)
    {
      return RIVE_FFI_ERR_INVALID_DESCRIPTOR;
    }

    uint32_t extId = static_cast<uint32_t>(reg.extensions.size()) + 1u;
    reg.extensions.emplace_back();
    RegisteredExtension& ext = reg.extensions.back();
    ext.name = name;
    ext.mainModuleName = "ffi:" + name;
    ext.laneModuleName = "ffi-lane:" + name;
    ext.extId = extId;

    auto addEntries = [&ext](
                          const rive_ffi_native_entry* entries,
                          uint32_t count,
                          std::unordered_set<std::string>& fields,
                          std::unordered_set<std::string>& baseNames,
                          std::vector<NativeRow>& symbols) {
      for (uint32_t i = 0; i < count; ++i)
      {
        const rive_ffi_native_entry& e = entries[i];
        const std::string& field = ext.strings.emplace_back(e.name);
        fields.insert(field);
        baseNames.insert(std::string(fieldBaseName(field)));
        const std::string& signature = ext.strings.emplace_back(e.signature);
        symbols.push_back(nativeRow(field.c_str(), e.func, signature.c_str()));
      }
    };
    addEntries(
        desc->mainNatives,
        desc->mainNativeCount,
        ext.mainFields,
        ext.mainBaseNames,
        ext.mainSymbols);
    addEntries(
        desc->laneNatives,
        desc->laneNativeCount,
        ext.laneFields,
        ext.laneBaseNames,
        ext.laneSymbols);

    uint32_t typeBase = static_cast<uint32_t>(reg.resourceTypes.size());
    for (uint32_t i = 0; i < desc->resourceCount; ++i)
    {
      reg.resourceTypes.push_back({desc->resources[i].destroy, extId});
    }

    reg.extByName[name] = extId;
    reg.states.insert(desc->state);
    // The only write the runtime makes: into the extension's own state.
    desc->state->extId = extId;
    desc->state->resourceTypeBase = typeBase;
    return RIVE_FFI_OK;
  }

  uint32_t rive_ffi_create_grant_set(
      const rive_ffi_grant* grants,
      uint32_t count)
  {
    if (grants == nullptr || count == 0)
    {
      return 0;
    }
#ifdef __EMSCRIPTEN__
    return riveWebFfiCreateGrantSet(grants, count);
#else
    GrantSetRecord set;
    for (uint32_t i = 0; i < count; ++i)
    {
      const rive_ffi_grant& grant = grants[i];
      if (grant.name == nullptr || grant.name[0] == '\0')
      {
        continue;
      }
      std::string name(grant.name);
      bool repeated = false;
      for (const auto& existing : set.grants)
      {
        if (existing.first == name)
        {
          repeated = true;
          break;
        }
      }
      if (repeated)
      {
        continue;
      }
      set.grants.emplace_back(
          std::move(name),
          grant.config != nullptr ? grant.config : "");
    }
    if (set.grants.empty())
    {
      return 0;
    }
    FfiRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    uint32_t id = 0;
    do
    {
      id = reg.nextGrantSetId++;
    } while (id == 0 || reg.grantSets.count(id) != 0);
    reg.grantSets.emplace(id, std::move(set));
    return id;
#endif
  }

  void rive_ffi_retain_grant_set(uint32_t grantSetId)
  {
    if (grantSetId == 0)
    {
      return;
    }
#ifdef __EMSCRIPTEN__
    riveWebFfiRetainGrantSet(grantSetId);
#else
    FfiRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.grantSets.find(grantSetId);
    if (it != reg.grantSets.end() && it->second.refCount < 0xffffffffu)
    {
      ++it->second.refCount;
    }
#endif
  }

  void rive_ffi_release_grant_set(uint32_t grantSetId)
  {
    if (grantSetId == 0)
    {
      return;
    }
#ifdef __EMSCRIPTEN__
    riveWebFfiReleaseGrantSet(grantSetId);
#else
    FfiRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.grantSets.find(grantSetId);
    if (it != reg.grantSets.end() && --it->second.refCount == 0)
    {
      reg.grantSets.erase(it);
    }
#endif
  }

  const void* rive_ffi_call_vm_id(const rive_ffi_call_ctx* ctx)
  {
    const FfiCallCtx* c = ctxOf(ctx);
    return c != nullptr ? c->vmId : nullptr;
  }

  uint32_t rive_ffi_call_grant_config(
      const rive_ffi_call_ctx* ctx,
      const char** outUtf8)
  {
    if (outUtf8 != nullptr)
    {
      *outUtf8 = nullptr;
    }
    const FfiCallCtx* c = ctxOf(ctx);
    if (c == nullptr || c->grants == nullptr || outUtf8 == nullptr)
    {
      return 0;
    }
    const std::string* config = c->grants->config(c->extId);
    if (config == nullptr || config->size() > 0xffffffffu)
    {
      return 0;
    }
    *outUtf8 = config->c_str();
    return static_cast<uint32_t>(config->size());
  }

  int rive_ffi_enter_vm(
      void* execEnv,
      uint32_t extId,
      rive_ffi_call_ctx* ctx,
      const char* fnName)
  {
    if (execEnv == nullptr)
    {
      return 0;
    }
    void* inst = moduleInstOf(execEnv);
    if (ctx == nullptr || ctx->structSize < kCtxV1Size)
    {
      trapScript(
          inst,
          fnName,
          "call context is smaller than this runtime needs "
          "(rebuild the extension)");
      return 0;
    }
#ifdef RIVE_WASM_PARALLEL
    if (WasmParallel::runningParts())
    {
      trapScript(
          inst,
          fnName,
          "FFI calls are not allowed during a parallel call");
      return 0;
    }
#endif
    WasmScriptingVM* vm = mainVmOf(execEnv);
    if (vm == nullptr)
    {
      trapScript(inst, fnName, "FFI call requires the main lane VM");
      return 0;
    }
    if (!vm->hasFfiGrant(extId))
    {
      trapScript(inst, fnName, "extension is not granted to this file");
      return 0;
    }
    vm->enterFfiCall();
    clearThreadResult();
    FfiCallCtx* c = fillCtx(ctx);
    c->flags = kCtxVmGuard | kCtxEnteredVm;
    c->extId = extId;
    c->execEnv = execEnv;
    c->vm = vm;
    c->moduleInst = inst;
    c->grants = vm->ffiGrantSnapshot();
    c->vmId = vm;
    return 1;
  }

  void rive_ffi_leave_vm(rive_ffi_call_ctx* ctx, const char* fnName)
  {
    (void)fnName;
    FfiCallCtx* c = ctxOf(ctx);
    if (c == nullptr)
    {
      return;
    }
    if ((c->flags & kCtxVmGuard) != 0 && c->vm != nullptr)
    {
      c->vm->leaveFfiCall();
    }
    retireCtx(c);
  }

  int rive_ffi_enter_lane_or_vm(
      void* execEnv,
      uint32_t extId,
      rive_ffi_call_ctx* ctx,
      const char* fnName)
  {
    if (execEnv == nullptr)
    {
      return 0;
    }
    void* inst = moduleInstOf(execEnv);
    if (ctx == nullptr || ctx->structSize < kCtxV1Size)
    {
      trapScript(
          inst,
          fnName,
          "call context is smaller than this runtime needs "
          "(rebuild the extension)");
      return 0;
    }
#ifdef RIVE_WASM_PARALLEL
    if (WasmParallel::runningParts())
    {
      trapScript(
          inst,
          fnName,
          "FFI calls are not allowed during a parallel call");
      return 0;
    }
#endif
    WasmScriptingVM* vm = mainVmOf(execEnv);
    if (vm != nullptr)
    {
      if (!vm->hasFfiGrant(extId))
      {
        trapScript(inst, fnName, "extension is not granted to this file");
        return 0;
      }
      vm->enterFfiCall();
      clearThreadResult();
      FfiCallCtx* c = fillCtx(ctx);
      c->flags = kCtxVmGuard;
      c->extId = extId;
      c->execEnv = execEnv;
      c->vm = vm;
      c->moduleInst = inst;
      c->grants = vm->ffiGrantSnapshot();
      c->vmId = vm;
      return 1;
    }
    WasmLane* lane = WasmLane::current();
    if (lane == nullptr)
    {
      trapScript(inst, fnName, "FFI call has no VM or lane context");
      return 0;
    }
    if (!lane->hasFfiGrant(extId))
    {
      trapScript(inst, fnName, "extension is not granted to this file");
      return 0;
    }
    clearThreadResult();
    const FfiGrantSnapshot* grants = lane->ffiGrantSnapshot();
    FfiCallCtx* c = fillCtx(ctx);
    c->flags = 0;
    c->extId = extId;
    c->execEnv = execEnv;
    c->lane = lane;
    c->moduleInst = inst;
    c->grants = grants;
    c->vmId = grants != nullptr ? grants->vmId : nullptr;
    return 1;
  }

  void rive_ffi_leave_lane_or_vm(rive_ffi_call_ctx* ctx, const char* fnName)
  {
    rive_ffi_leave_vm(ctx, fnName);
  }

  int rive_ffi_enter_worker_async(
      void* execEnv,
      uint32_t extId,
      rive_ffi_call_ctx* ctx,
      const char* fnName)
  {
    if (execEnv == nullptr)
    {
      return 0;
    }
    void* inst = moduleInstOf(execEnv);
    if (ctx == nullptr || ctx->structSize < kCtxV1Size)
    {
      trapScript(
          inst,
          fnName,
          "call context is smaller than this runtime needs "
          "(rebuild the extension)");
      return 0;
    }
    WasmWorker* worker = WasmWorker::current();
    if (worker == nullptr)
    {
      trapScript(inst, fnName, "worker async FFI call requires a worker lane");
      return 0;
    }
    if (!worker->hasFfiGrant(extId))
    {
      trapScript(inst, fnName, "extension is not granted to this file");
      return 0;
    }
    if (worker->ffiBridge() == nullptr)
    {
      trapScript(inst, fnName, "worker async FFI call has no owning VM");
      return 0;
    }
    clearThreadResult();
    const FfiGrantSnapshot* grants = worker->ffiGrantSnapshot();
    FfiCallCtx* c = fillCtx(ctx);
    c->flags = kCtxWorker;
    c->extId = extId;
    c->execEnv = execEnv;
    c->lane = worker;
    c->moduleInst = inst;
    c->grants = grants;
    c->vmId = grants != nullptr ? grants->vmId : nullptr;
    return 1;
  }

  void rive_ffi_trap(
      const rive_ffi_call_ctx* ctx,
      const char* fnName,
      const char* message)
  {
    trapCtx(ctxOf(ctx), fnName, message);
  }

  // The module instance of a call that reads or writes script memory, or
  // null after trapping (a thunk has none).
  static void* memoryInst(const FfiCallCtx* c, const char* fnName)
  {
    if (c == nullptr)
    {
      return nullptr;
    }
    if (c->moduleInst == nullptr)
    {
      trapCtx(c, fnName, "this call has no script memory");
    }
    return c->moduleInst;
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
    const FfiCallCtx* c = ctxOf(ctx);
    if (c == nullptr)
    {
      return 0;
    }
    if (ptr == 0)
    {
      if (nullable)
      {
        if (outIsNull != nullptr)
        {
          *outIsNull = 1;
        }
        return 1;
      }
      trapCtx(c, fnName, "null managed pointer");
      return 0;
    }
    void* inst = memoryInst(c, fnName);
    if (inst == nullptr)
    {
      return 0;
    }
    uint32_t rtSize = 0;
    if (ptr < 4 || (align > 1 && (ptr % align) != 0) ||
        !moduleRead(inst, ptr - 4, &rtSize, sizeof(rtSize)))
    {
      trapCtx(c, fnName, "invalid or unaligned managed pointer");
      return 0;
    }
    const void* data = nullptr;
    if ((elemSize > 1 && (rtSize % elemSize) != 0) ||
        !moduleView(inst, ptr, rtSize, &data))
    {
      trapCtx(c, fnName, "managed length out of bounds or misaligned");
      return 0;
    }
    if (outData != nullptr)
    {
      *outData = rtSize == 0 ? nullptr : data;
    }
    if (outByteLen != nullptr)
    {
      *outByteLen = rtSize;
    }
    return 1;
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
    const FfiCallCtx* c = ctxOf(ctx);
    if (c == nullptr)
    {
      return 0;
    }
    if (viewPtr == 0)
    {
      if (nullable)
      {
        if (outIsNull != nullptr)
        {
          *outIsNull = 1;
        }
        return 1;
      }
      trapCtx(c, fnName, "null typed array");
      return 0;
    }
    void* inst = memoryInst(c, fnName);
    if (inst == nullptr)
    {
      return 0;
    }
    uint8_t raw[16];
    if (viewPtr < 4 || (viewPtr % 4) != 0 ||
        !moduleRead(inst, viewPtr - 4, raw, sizeof(raw)))
    {
      trapCtx(c, fnName, "invalid typed array view pointer");
      return 0;
    }
    uint32_t headerSize = 0;
    uint32_t bufferPtr = 0;
    uint32_t dataStart = 0;
    uint32_t byteLength = 0;
    memcpy(&headerSize, raw, 4);
    memcpy(&bufferPtr, raw + 4, 4);
    memcpy(&dataStart, raw + 8, 4);
    memcpy(&byteLength, raw + 12, 4);
    if (headerSize != 12)
    {
      trapCtx(c, fnName, "invalid typed array view header");
      return 0;
    }
    const void* data = nullptr;
    if ((align > 1 && (dataStart % align) != 0) ||
        (elemSize > 1 && (byteLength % elemSize) != 0) ||
        !moduleView(inst, dataStart, byteLength, &data))
    {
      trapCtx(c, fnName, "typed array range out of bounds or misaligned");
      return 0;
    }
    if (bufferPtr != 0)
    {
      uint32_t bufLen = 0;
      if (bufferPtr < 4 ||
          !moduleRead(inst, bufferPtr - 4, &bufLen, sizeof(bufLen)))
      {
        trapCtx(c, fnName, "typed array backing buffer out of bounds");
        return 0;
      }
      if (!moduleHolds(inst, bufferPtr, bufLen) || dataStart < bufferPtr ||
          uint64_t(dataStart) + uint64_t(byteLength) >
              uint64_t(bufferPtr) + uint64_t(bufLen))
      {
        trapCtx(c, fnName, "typed array view exceeds backing buffer");
        return 0;
      }
    }
    if (outData != nullptr)
    {
      *outData = byteLength == 0 ? nullptr : data;
    }
    if (outByteLen != nullptr)
    {
      *outByteLen = byteLength;
    }
    return 1;
  }

  int rive_ffi_read_struct(
      const rive_ffi_call_ctx* ctx,
      uint32_t ptr,
      uint32_t size,
      uint32_t align,
      const void** outData,
      const char* fnName)
  {
    if (outData != nullptr)
    {
      *outData = nullptr;
    }
    const FfiCallCtx* c = ctxOf(ctx);
    void* inst = memoryInst(c, fnName);
    if (inst == nullptr)
    {
      return 0;
    }
    const void* data = nullptr;
    if (ptr == 0 || (align > 1 && (ptr % align) != 0) ||
        !moduleView(inst, ptr, size, &data))
    {
      trapCtx(c, fnName, "invalid or out-of-bounds struct pointer");
      return 0;
    }
    if (outData != nullptr)
    {
      *outData = data;
    }
    return 1;
  }

  void* rive_ffi_resolve_resource(
      const rive_ffi_call_ctx* ctx,
      uint32_t handle,
      uint32_t typeId,
      int nullable,
      const char* fnName)
  {
    const FfiCallCtx* c = ctxOf(ctx);
    if (c == nullptr)
    {
      return nullptr;
    }
    if (handle == 0)
    {
      if (!nullable)
      {
        trapCtx(c, fnName, "null or released resource handle");
      }
      return nullptr;
    }
    if (c->vm == nullptr || (c->flags & kCtxThunk) != 0)
    {
      trapCtx(c, fnName, "resources are only reachable from the main lane");
      return nullptr;
    }
    void* raw = c->vm->handles().resolveFfi(handle, typeId);
    if (raw == nullptr)
    {
      trapCtx(c, fnName, "invalid, stale, or mismatched resource handle");
      return nullptr;
    }
    return static_cast<FfiResourcePin*>(raw)->object;
  }

  uint32_t rive_ffi_mint_resource(
      const rive_ffi_call_ctx* ctx,
      void* object,
      uint32_t typeId,
      int nullable,
      const char* fnName)
  {
    const FfiCallCtx* c = ctxOf(ctx);
    if (c == nullptr)
    {
      return 0;
    }
    if (object == nullptr)
    {
      if (!nullable)
      {
        trapCtx(c, fnName, "extension returned null for non-nullable resource");
      }
      return 0;
    }
    if (c->vm == nullptr || (c->flags & kCtxThunk) != 0)
    {
      // A worker call's result goes to a lane, which has no handle table.
      trapCtx(c, fnName, "resources can only be minted on the main lane");
      return 0;
    }
    void (*destroyFn)(void*) = nullptr;
    {
      FfiRegistry& reg = registry();
      std::lock_guard<std::mutex> lock(reg.mutex);
      if (typeId > 0 && typeId < reg.resourceTypes.size() &&
          reg.resourceTypes[typeId].extId == c->extId)
      {
        destroyFn = reg.resourceTypes[typeId].destroy;
      }
    }
    if (destroyFn == nullptr)
    {
      trapCtx(c, fnName, "unknown resource type id");
      return 0;
    }
    const char* error = nullptr;
    rcp<FfiResourcePin> pin = ffiAcquireResourcePin(
        object,
        typeId,
        destroyFn,
        &error);
    if (pin == nullptr)
    {
      trapCtx(c, fnName, error != nullptr ? error : "cannot mint resource");
      return 0;
    }
    uint32_t handle = c->vm->handles().mintFfi(pin.get(), typeId);
    if (handle == 0)
    {
      trapCtx(c, fnName, "handle table full");
      return 0;
    }
    // The handle table holds the pin's reference from here on.
    pin.release();
    return handle;
  }

  uint32_t rive_ffi_write_result_bytes(
      const rive_ffi_call_ctx* ctx,
      uint32_t outPtr,
      uint32_t outCap,
      const void* data,
      uint32_t byteLen,
      const char* fnName)
  {
    // Overwrite any leftover result slot from an earlier trapped call on
    // this thread.
    clearThreadResult();
    const FfiCallCtx* c = ctxOf(ctx);
    if (c == nullptr)
    {
      return RIVE_FFI_NULL_SIZE;
    }
    bool noStash = (outCap & RIVE_FFI_OUT_NO_STASH) != 0;
    outCap &= ~RIVE_FFI_OUT_NO_STASH;
    if (byteLen == 0)
    {
      return 0;
    }
    if (byteLen == RIVE_FFI_NULL_SIZE)
    {
      trapCtx(c, fnName, "result too large");
      return RIVE_FFI_NULL_SIZE;
    }
    if (data == nullptr)
    {
      trapCtx(c, fnName, "result data is null");
      return RIVE_FFI_NULL_SIZE;
    }
    if (byteLen <= outCap)
    {
      void* inst = memoryInst(c, fnName);
      if (inst == nullptr)
      {
        return RIVE_FFI_NULL_SIZE;
      }
      if (!moduleWrite(inst, outPtr, data, byteLen))
      {
        trapCtx(c, fnName, "output buffer out of bounds");
        return RIVE_FFI_NULL_SIZE;
      }
      return byteLen;
    }
    if (noStash)
    {
      // The caller supplied its own buffer (`*Into`): report the size it
      // needs and keep nothing behind for take(0).
      return byteLen;
    }
    const auto* src = static_cast<const uint8_t*>(data);
    t_ffiResultSlot.assign(src, src + byteLen);
    t_ffiHasResult = true;
    t_ffiResultOwner = ctxResultOwner(c);
    return byteLen;
  }

  uint32_t rive_ffi_write_result_utf16(
      const rive_ffi_call_ctx* ctx,
      uint32_t outPtr,
      uint32_t outCap,
      const uint16_t* utf16,
      uint32_t codeUnits,
      const char* fnName)
  {
    if (codeUnits > kMaxResultCodeUnits)
    {
      clearThreadResult();
      trapCtx(ctxOf(ctx), fnName, "result too large");
      return RIVE_FFI_NULL_SIZE;
    }
    return rive_ffi_write_result_bytes(
        ctx,
        outPtr,
        outCap,
        utf16,
        codeUnits * 2u,
        fnName);
  }

  uint32_t rive_ffi_write_result_utf8(
      const rive_ffi_call_ctx* ctx,
      uint32_t outPtr,
      uint32_t outCap,
      const char* utf8,
      uint32_t utf8Len,
      const char* fnName)
  {
    std::vector<uint16_t> units;
    utf8ToUtf16(utf8, utf8Len, units);
    if (units.size() > kMaxResultCodeUnits)
    {
      clearThreadResult();
      trapCtx(ctxOf(ctx), fnName, "result too large");
      return RIVE_FFI_NULL_SIZE;
    }
    return rive_ffi_write_result_utf16(
        ctx,
        outPtr,
        outCap,
        units.empty() ? nullptr : units.data(),
        static_cast<uint32_t>(units.size()),
        fnName);
  }

  uint32_t rive_ffi_async_start(
      const rive_ffi_call_ctx* ctx,
      uint32_t resourceHandle,
      uint32_t resourceTypeId,
      rive_ffi_completion* outCompletion,
      const char* fnName)
  {
    if (outCompletion != nullptr)
    {
      *outCompletion = 0;
    }
    const FfiCallCtx* c = ctxOf(ctx);
    if (c == nullptr)
    {
      return 0;
    }
    if ((c->flags & kCtxEnteredVm) == 0 || c->vm == nullptr)
    {
      trapCtx(
          c,
          fnName,
          "async FFI call requires a context from rive_ffi_enter_vm");
      return 0;
    }
    if (outCompletion == nullptr)
    {
      trapCtx(c, fnName, "async FFI call has nowhere to put its completion");
      return 0;
    }
    WasmScriptingVM* vm = c->vm;
    rcp<FfiResourcePin> pin;
    if (resourceHandle != 0)
    {
      void* raw = vm->handles().resolveFfi(resourceHandle, resourceTypeId);
      if (raw == nullptr)
      {
        trapCtx(c, fnName, "invalid or stale resource handle");
        return 0;
      }
      pin = ref_rcp(static_cast<FfiResourcePin*>(raw));
    }
    rive_ffi_completion completion = ffiCreateMainCompletion(
        vm->ffiBridge(),
        0,
        std::move(pin));
    if (completion == 0)
    {
      trapCtx(c, fnName, "too many pending async FFI calls");
      return 0;
    }
    uint32_t token = vm->ffiRegisterMainAsync(completion);
    // No one else has the id yet, so nothing can settle it before this.
    ffiSetCompletionToken(completion, token);
    *outCompletion = completion;
    return token;
  }

  uint32_t rive_ffi_worker_post_async(
      const rive_ffi_call_ctx* ctx,
      void (*mainThunk)(rive_ffi_call_ctx*, void*, rive_ffi_completion),
      void* payload,
      void (*destroyPayload)(void*),
      const char* fnName)
  {
    auto abandonPayload = [&]() {
      if (destroyPayload != nullptr)
      {
        destroyPayload(payload);
      }
    };
    const FfiCallCtx* c = ctxOf(ctx);
    if (c == nullptr)
    {
      abandonPayload();
      return 0;
    }
    if ((c->flags & kCtxWorker) == 0 || c->lane == nullptr)
    {
      abandonPayload();
      trapCtx(
          c,
          fnName,
          "worker async FFI call requires a context from "
          "rive_ffi_enter_worker_async");
      return 0;
    }
    if (mainThunk == nullptr)
    {
      abandonPayload();
      trapCtx(c, fnName, "worker async FFI call has no main thunk");
      return 0;
    }
    // kCtxWorker is only set by rive_ffi_enter_worker_async, on a worker.
    auto* worker = static_cast<WasmWorker*>(c->lane);
    auto bridge = std::static_pointer_cast<FfiVmBridge>(worker->ffiBridge());
    uint32_t token = worker->addFfiWait();
    CompletionState state;
    state.token = token;
    state.isWorker = true;
    state.worker = ref_rcp(worker);
    rive_ffi_completion completion = addCompletion(std::move(state));
    if (completion == 0)
    {
      abandonPayload();
      trapCtx(c, fnName, "too many pending async FFI calls");
      return 0;
    }
    worker->attachFfiCompletion(token, completion);

    bool queued = false;
    if (bridge != nullptr)
    {
      std::lock_guard<std::mutex> lock(bridge->mutex);
      if (bridge->vm != nullptr)
      {
        bridge->workerCalls.push_back(
            {c->extId, mainThunk, payload, destroyPayload, completion});
        queued = true;
      }
    }
    if (!queued)
    {
      abandonPayload();
      rejectCompletion(completion, "VM closed");
    }
    return token;
  }

  void rive_ffi_async_resolve_void(rive_ffi_completion completion)
  {
    settleCompletion(completion, 0.0, {});
  }

  void rive_ffi_async_resolve_bool(rive_ffi_completion completion, int value)
  {
    settleCompletion(completion, value != 0 ? 1.0 : 0.0, {});
  }

  void rive_ffi_async_resolve_bytes(
      rive_ffi_completion completion,
      const void* data,
      uint32_t byteLen)
  {
    if (byteLen == RIVE_FFI_NULL_SIZE)
    {
      rejectCompletion(completion, "result too large");
      return;
    }
    std::vector<uint8_t> bytes;
    if (byteLen > 0)
    {
      if (data == nullptr)
      {
        rejectCompletion(completion, "result data is null");
        return;
      }
      const auto* src = static_cast<const uint8_t*>(data);
      bytes.assign(src, src + byteLen);
    }
    settleCompletion(
        completion,
        static_cast<double>(byteLen),
        std::move(bytes));
  }

  void rive_ffi_async_resolve_null(rive_ffi_completion completion)
  {
    settleCompletion(completion, static_cast<double>(RIVE_FFI_NULL_SIZE), {});
  }

  void rive_ffi_async_resolve_utf16(
      rive_ffi_completion completion,
      const uint16_t* utf16,
      uint32_t codeUnits)
  {
    if (codeUnits > kMaxResultCodeUnits)
    {
      rejectCompletion(completion, "result too large");
      return;
    }
    rive_ffi_async_resolve_bytes(completion, utf16, codeUnits * 2u);
  }

  void rive_ffi_async_resolve_utf8(
      rive_ffi_completion completion,
      const char* utf8,
      uint32_t utf8Len)
  {
    std::vector<uint16_t> units;
    utf8ToUtf16(utf8, utf8Len, units);
    if (units.size() > kMaxResultCodeUnits)
    {
      rejectCompletion(completion, "result too large");
      return;
    }
    rive_ffi_async_resolve_utf16(
        completion,
        units.empty() ? nullptr : units.data(),
        static_cast<uint32_t>(units.size()));
  }

  void rive_ffi_async_reject_utf8(
      rive_ffi_completion completion,
      const char* utf8,
      uint32_t utf8Len)
  {
    rejectCompletion(
        completion,
        std::string_view(
            utf8 != nullptr ? utf8 : "",
            utf8 != nullptr ? utf8Len : 0));
  }

  int rive_ffi_async_is_cancelled(rive_ffi_completion completion)
  {
    if (completion == 0)
    {
      return 1;
    }
    CompletionRegistry& reg = completions();
    std::lock_guard<std::mutex> lock(reg.mutex);
    CompletionSlot* slot = reg.find(completion);
    return slot == nullptr || slot->state.cancelled ? 1 : 0;
  }

  void rive_ffi_async_drop(rive_ffi_completion completion)
  {
    rejectCompletion(completion, "ffi async call was abandoned");
  }

} // extern "C"

#endif // WITH_RIVE_SCRIPTING_WASM
