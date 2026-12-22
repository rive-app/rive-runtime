#if defined(WITH_RIVE_SCRIPTING_WASM) && defined(__EMSCRIPTEN__)

#include "rive/wasm/browser_scripting_vm.hpp"
#include "rive/wasm/wasm_workers.hpp"
#include "wasm_ffi_internal.hpp"

#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#include <emscripten/eventloop.h>
#include <emscripten/stack.h>

#include <cassert>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace rive;

// clang-format off
// Unity up to 6.4 links us with an emscripten before 4. It cannot parse ?. or
// ?? in inline JS and names no library symbol for the stack and table helpers.
#if __EMSCRIPTEN_major__ >= 4
EM_JS_DEPS(riveWebScripting,
           "$UTF8ToString,$stringToUTF8,$stringToNewUTF8,"
           "$stackSave,$stackAlloc,$stackRestore,$wasmTable,malloc,free");
#else
EM_JS_DEPS(riveWebScripting,
           "$UTF8ToString,$stringToUTF8,$stringToNewUTF8,malloc,free");
#endif

EM_JS(double, riveWebTimeOrigin, (), { return performance.timeOrigin; });

// The runner is web/rive_script_runner.mjs, installed on each thread; only
// librive sees its heap and exports, so they are handed over here.
EM_JS(int, riveWebAttachRunner, (double pageOrigin), {
    const runner = Module['riveScripting'];
    if (!runner)
    {
        return 0;
    }
    const withUtf8 = (text, fn) => {
        const ptr = stringToNewUTF8(text);
        fn(ptr);
        _free(ptr);
    };
    runner.attach({
        exports: Module,
        hostCall: (index) => {
            const fn = HEAPU32[(_rive_web_calls() >> 2) + index];
            return fn === 0 ? undefined : wasmTable.get(fn);
        },
        // A C++ extension's function, by its pointer.
        tableFunction: (fn) => wasmTable.get(fn),
        heapU8: () => HEAPU8,
        heapF64: () => HEAPF64,
        stackSave: stackSave,
        stackAlloc: stackAlloc,
        stackRestore: stackRestore,
        malloc: _malloc,
        free: _free,
        utf8: (ptr) => UTF8ToString(ptr),
        writeUtf8: (text, ptr, capacity) => stringToUTF8(text, ptr, capacity),
        memory: () => wasmMemory,
        // Builds that cannot play processors leave this export out.
        processorEvent: (processor, kind, text) =>
            withUtf8(text, (ptr) => Module['_rive_web_processor_event'](processor, kind, ptr)),
        laneLog: (lane, text) => withUtf8(text, (ptr) => _rive_web_lane_log(lane, ptr)),
        laneFail: (lane, text) => withUtf8(text, (ptr) => _rive_web_lane_fail(lane, ptr)),
        laneStop: (lane) => {
            const text = _rive_web_lane_fuel(lane);
            return text === 0 ? null : UTF8ToString(text);
        },
        pageOrigin: pageOrigin,
    });
    return 1;
});

#ifdef __EMSCRIPTEN_PTHREADS__
// The page hands the lane modules it compiles to its idle threads, as a
// running one never takes a message and would only pin them. Its parallel
// team are threads it started, whose workers it reaches by thread. It
// listens to every thread, those made later too, for the async FFI calls
// their worker lanes post to it.
EM_JS(void, riveWebAttachThreads, (), {
    Module['riveScripting'].attachThreads(
        () => PThread.unusedWorkers,
        (thread) => PThread.pthreads[thread],
        () => PThread.unusedWorkers.concat(PThread.runningWorkers),
        (watch) => {
            const load = PThread.loadWasmModuleToWorker;
            PThread.loadWasmModuleToWorker = (worker) => {
                watch(worker);
                return load(worker);
            };
        });
});

#endif

EM_JS(void, riveWebRegister,
      (uint32_t vm, const uint8_t* bytes, uint32_t size, uint32_t ffiGrants), {
    Module['riveScripting'].register(
        vm, HEAPU8.subarray(bytes, bytes + size), ffiGrants >>> 0);
});

EM_JS(void, riveWebFfiCancelWait, (uint32_t vm, uint32_t token), {
    const runner = Module['riveScripting'];
    if (runner && runner['ffiCancelWait']) {
        runner['ffiCancelWait'](vm >>> 0, token >>> 0);
    }
});

EM_JS(void, riveWebFfiFinishWake, (uint32_t vm, uint32_t token), {
    const runner = Module['riveScripting'];
    if (runner && runner['ffiFinishWake']) {
        runner['ffiFinishWake'](vm >>> 0, token >>> 0);
    }
});

EM_JS(void, riveWebRelease, (uint32_t vm), {
    const runner = Module['riveScripting'];
    if (runner) {
        runner.release(vm);
    }
});

// Null when the VM has an instance, else a malloc'd error.
EM_JS(char*, riveWebStart, (uint32_t vm), {
    const error = Module['riveScripting'].start(vm);
    return error === null ? 0 : stringToNewUTF8(error);
});

EM_JS(int, riveWebPreparing, (uint32_t vm), {
    return Module['riveScripting'].preparing(vm);
});

EM_JS(int, riveWebHasExport, (uint32_t vm, const char* name), {
    return Module['riveScripting'].hasExport(vm, name);
});

EM_JS(int, riveWebCall,
      (uint32_t vm, const char* name, uint32_t argc, const double* argv,
       double* result, char* trap, uint32_t trapCapacity), {
    return Module['riveScripting'].call(
        vm, name, argc, argv, result, trap, trapCapacity);
});

EM_JS(void, riveWebRaise, (uint32_t vm, const char* message), {
    Module['riveScripting'].raise(vm, message);
});

// A uint32_t arrives in JS signed.
EM_JS(int, riveWebReadMemory,
      (uint32_t vm, uint32_t appAddr, uint8_t* dst, uint32_t size), {
    return Module['riveScripting'].read(vm, appAddr >>> 0, dst, size >>> 0);
});

EM_JS(int, riveWebWriteMemory,
      (uint32_t vm, uint32_t appAddr, const uint8_t* src, uint32_t size), {
    return Module['riveScripting'].write(vm, appAddr >>> 0, src, size >>> 0);
});

EM_JS(int, riveWebStringLength, (uint32_t vm, uint32_t appAddr), {
    return Module['riveScripting'].stringLength(vm, appAddr >>> 0);
});

EM_JS(uint32_t, riveWebMemoryPages, (uint32_t vm), {
    return Module['riveScripting'].pages(vm);
});
// clang-format on

// Static init runs only on the page's thread, so pool threads see its origin.
static const double s_pageOrigin = riveWebTimeOrigin();

extern "C" int riveWebAttach() { return riveWebAttachRunner(s_pageOrigin); }

#ifdef __EMSCRIPTEN_PTHREADS__
// A thread of the page's parallel team runs no C++ of its own. It stays alive
// in its worker's event loop, where the runner's team loop runs once the page
// sends it the team's words, and where it can still take each new module's
// memory.
extern "C" EMSCRIPTEN_KEEPALIVE uint32_t rive_web_parallel_team_thread()
{
  pthread_t thread;
  auto enter = [](void*) -> void* {
    emscripten_runtime_keepalive_push();
    return nullptr;
  };
  if (pthread_create(&thread, nullptr, enter, nullptr) != 0)
  {
    return 0;
  }
  pthread_detach(thread);
  return (uint32_t)(uintptr_t)thread;
}
#endif

extern "C" EMSCRIPTEN_KEEPALIVE void rive_web_vm_module_export(
    uint32_t vm,
    const char* name)
{
  ((BrowserScriptingVM*)(uintptr_t)vm)->noteModuleExport(name);
}

// Pages print what this returns as warnings.
extern "C" EMSCRIPTEN_KEEPALIVE const char* rive_web_vm_frame_boundary(
    uint32_t vm)
{
  return ((BrowserScriptingVM*)(uintptr_t)vm)->frameBoundaryWarnings();
}

extern "C" EMSCRIPTEN_KEEPALIVE uint32_t rive_web_ffi_mint_wait(uint32_t vm)
{
  return ((BrowserScriptingVM*)(uintptr_t)vm)->ffiMintWebWait();
}

extern "C" EMSCRIPTEN_KEEPALIVE void rive_web_ffi_settle_wait(
    uint32_t vm,
    uint32_t token,
    double status)
{
  ((BrowserScriptingVM*)(uintptr_t)vm)->ffiSettleWebWait(token, status);
}

// A JS extension's synchronous call on the VM's thread, so the VM's own
// guard sees it: a module call or frame collection it reaches refuses as
// for a native extension.
extern "C" EMSCRIPTEN_KEEPALIVE void rive_web_ffi_enter(uint32_t vm)
{
  ((BrowserScriptingVM*)(uintptr_t)vm)->enterFfiCall();
}

extern "C" EMSCRIPTEN_KEEPALIVE void rive_web_ffi_leave(uint32_t vm)
{
  ((BrowserScriptingVM*)(uintptr_t)vm)->leaveFfiCall();
}

// Whether a throw out of a C++ extension's function unwound it mid call.
extern "C" EMSCRIPTEN_KEEPALIVE int rive_web_ffi_in_call(uint32_t vm)
{
  return ((BrowserScriptingVM*)(uintptr_t)vm)->inFfiCall();
}

// --- JS FFI across threads ---------------------------------------------------
//
// Each thread runs its own copy of the page runner, so JS extensions and
// grant sets, which live in the page's, reach pool threads through here: the
// page puts each grant set (by id) and how pool threads load each extension
// (key 0) as JSON, and a pool thread reads them as its lanes start.

namespace
{
struct FfiStore
{
  std::mutex mutex;
  std::unordered_map<uint32_t, std::string> values;
};

// Leaked, as pool threads may read it during static destruction.
FfiStore& ffiStore()
{
  static FfiStore* store = new FfiStore();
  return *store;
}

// A pool thread worker's async call running on the page. It holds the
// worker until the page settles it or the worker drops it as it ends.
struct FfiWorkerCall
{
  rcp<WasmWorker> worker;
  uint32_t token = 0;
};

struct FfiWorkerCalls
{
  std::mutex mutex;
  std::unordered_map<uint32_t, FfiWorkerCall> live;
  uint32_t next = 1;
};

FfiWorkerCalls& ffiWorkerCalls()
{
  static FfiWorkerCalls* calls = new FfiWorkerCalls();
  return *calls;
}

// The runner names a lane by its WasmLane.
WasmWorker* ffiWorkerOfLane(uint32_t lane)
{
  auto* base = (WasmLane*)(uintptr_t)lane;
  return base != nullptr && base->kind() == LaneKind::worker
             ? static_cast<WasmWorker*>(base)
             : nullptr;
}

// Removes the call; its worker reference goes with the caller's copy,
// outside the lock.
FfiWorkerCall ffiTakeWorkerCall(uint32_t callId)
{
  FfiWorkerCalls& calls = ffiWorkerCalls();
  std::lock_guard<std::mutex> lock(calls.mutex);
  auto it = calls.live.find(callId);
  if (it == calls.live.end())
  {
    return {};
  }
  FfiWorkerCall call = std::move(it->second);
  calls.live.erase(it);
  return call;
}
} // namespace

extern "C" EMSCRIPTEN_KEEPALIVE void rive_web_ffi_store_put(
    uint32_t key,
    const char* json)
{
  FfiStore& store = ffiStore();
  std::lock_guard<std::mutex> lock(store.mutex);
  store.values[key] = json != nullptr ? json : "";
}

extern "C" EMSCRIPTEN_KEEPALIVE void rive_web_ffi_store_drop(uint32_t key)
{
  FfiStore& store = ffiStore();
  std::lock_guard<std::mutex> lock(store.mutex);
  store.values.erase(key);
}

// A malloc'd copy the caller frees, or null.
extern "C" EMSCRIPTEN_KEEPALIVE char* rive_web_ffi_store_get(uint32_t key)
{
  FfiStore& store = ffiStore();
  std::lock_guard<std::mutex> lock(store.mutex);
  auto it = store.values.find(key);
  if (it == store.values.end())
  {
    return nullptr;
  }
  char* copy = (char*)malloc(it->second.size() + 1);
  if (copy != nullptr)
  {
    memcpy(copy, it->second.c_str(), it->second.size() + 1);
  }
  return copy;
}

// On the worker's thread, inside its call: a call id for the page, or 0 when
// the worker is ending.
extern "C" EMSCRIPTEN_KEEPALIVE uint32_t
rive_web_ffi_worker_call_begin(uint32_t lane, uint32_t token)
{
  WasmWorker* worker = ffiWorkerOfLane(lane);
  if (worker == nullptr || worker->over() || worker->stopping())
  {
    return 0;
  }
  FfiWorkerCalls& calls = ffiWorkerCalls();
  std::lock_guard<std::mutex> lock(calls.mutex);
  uint32_t id;
  do
  {
    id = calls.next++;
  } while (id == 0 || calls.live.count(id) != 0);
  calls.live.emplace(id, FfiWorkerCall{ref_rcp(worker), token});
  return id;
}

// On the page: the call's outcome, which wakes the worker with status and
// keeps bytes for its take(). A call already settled or dropped is ignored.
extern "C" EMSCRIPTEN_KEEPALIVE void rive_web_ffi_worker_call_settle(
    uint32_t callId,
    double status,
    const uint8_t* bytes,
    uint32_t size)
{
  FfiWorkerCall call = ffiTakeWorkerCall(callId);
  if (call.worker == nullptr)
  {
    return;
  }
  std::vector<uint8_t> payload;
  if (bytes != nullptr && size > 0)
  {
    payload.assign(bytes, bytes + size);
  }
  call.worker->settleFfiWait(call.token, status, std::move(payload));
}

// On the worker's thread as it ends: the page's result, if it comes, goes
// nowhere, and the worker is not held for it.
extern "C" EMSCRIPTEN_KEEPALIVE void rive_web_ffi_worker_call_drop(
    uint32_t callId)
{
  ffiTakeWorkerCall(callId);
}

// On the page: whether the worker still waits for the call, for the call's
// cancellation signal.
extern "C" EMSCRIPTEN_KEEPALIVE uint32_t
rive_web_ffi_worker_call_live(uint32_t callId)
{
  FfiWorkerCalls& calls = ffiWorkerCalls();
  std::lock_guard<std::mutex> lock(calls.mutex);
  auto it = calls.live.find(callId);
  return it != calls.live.end() && !it->second.worker->over() &&
                 !it->second.worker->stopping()
             ? 1
             : 0;
}

// On the worker's thread, inside the wake that delivered token: the bytes the
// page settled it with. Without room it copies nothing and reports the size.
extern "C" EMSCRIPTEN_KEEPALIVE uint32_t rive_web_ffi_worker_take(
    uint32_t lane,
    uint32_t token,
    uint8_t* out,
    uint32_t outCap)
{
  WasmWorker* worker = ffiWorkerOfLane(lane);
  return worker != nullptr ? worker->takeFfiWaitBytes(token, out, outCap) : 0;
}

// The runner's outcome when JS unwound librive frames.
static constexpr int kHostFault = 3;

// Script and host calls nest on librive's small stack, which release builds
// never check, so a call needs this much left to cross and come back.
static constexpr size_t kCallStackReserve = 32 * 1024;

static uint32_t handleOf(const BrowserScriptingVM* vm)
{
  return (uint32_t)(uintptr_t)vm;
}

std::unique_ptr<BrowserScriptingVM> BrowserScriptingVM::make(
    Span<const uint8_t> module,
    Factory* factory,
    uint32_t ffiGrants)
{
  std::unique_ptr<BrowserScriptingVM> vm(new BrowserScriptingVM());
  vm->m_factory = factory;
  vm->setFfiGrants(ffiGrants);
#ifdef __EMSCRIPTEN_PTHREADS__
  vm->m_owner = pthread_self();
#endif
  if (!riveWebAttach())
  {
    fprintf(
        stderr,
        "wasm script module skipped: the page has not installed the "
        "rive script runner\n");
    return nullptr;
  }
#ifdef __EMSCRIPTEN_PTHREADS__
  riveWebAttachThreads();
#endif
  // Before the lanes attach, which copy the snapshot.
  closeFfiRegistration();
  vm->setFfiGrantSnapshot(ffiSnapshotGrants(ffiGrants, vm.get()));
  riveWebRegister(
      handleOf(vm.get()),
      module.data(),
      (uint32_t)module.size(),
      ffiGrants);
#ifdef WITH_RIVE_TOOLS
  vm->readSites(module);
#endif
  vm->attachLanes(module);
  return vm;
}

BrowserScriptingVM::~BrowserScriptingVM()
{
  assertOwnerThread();
  riveWebRelease(handleOf(this));
}

void BrowserScriptingVM::assertOwnerThread() const
{
#ifdef __EMSCRIPTEN_PTHREADS__
  assert(pthread_equal(m_owner, pthread_self()));
#endif
}

BrowserScriptingVM::Start BrowserScriptingVM::start()
{
  if (m_started)
  {
    return m_L != 0 ? Start::started : Start::failed;
  }
  if (char* error = riveWebStart(handleOf(this)))
  {
    m_lastError = std::string("module instantiate failed: ") + error;
    free(error);
#ifdef WITH_RIVE_TOOLS
    keepSiteFrames();
    nameTrapFrames();
    m_lastError += trapFrames();
#endif
    return riveWebPreparing(handleOf(this)) ? Start::preparing : Start::failed;
  }
  m_started = true;
  return bootModule() ? Start::started : Start::failed;
}

bool BrowserScriptingVM::valid() const
{
  return m_started && m_L != 0 && !m_hostFault && !poisoned();
}

void* BrowserScriptingVM::outOfBounds()
{
  if (m_callDepth != 0)
  {
    raiseModuleError("out of bounds memory access");
  }
  return nullptr;
}

void* BrowserScriptingVM::resolveModulePtr(uint32_t appAddr, uint32_t size)
{
  if (!fitsModule(appAddr, size))
  {
    return outOfBounds();
  }
  std::vector<uint8_t> bytes(size);
  if (!riveWebReadMemory(handleOf(this), appAddr, bytes.data(), size))
  {
    return outOfBounds();
  }
  m_staged.push_back({appAddr, bytes, std::move(bytes)});
  return m_staged.back().bytes.data();
}

void* BrowserScriptingVM::resolveModuleWritePtr(uint32_t appAddr, uint32_t size)
{
  if (!fitsModule(appAddr, size))
  {
    return outOfBounds();
  }
  // An empty original never matches, so the whole range is written back.
  m_staged.push_back({appAddr, std::vector<uint8_t>(size), {}});
  return m_staged.back().bytes.data();
}

// A script picks the size, so check it fits before allocating it here.
bool BrowserScriptingVM::fitsModule(uint32_t appAddr, uint32_t size)
{
  uint64_t limit = (uint64_t)riveWebMemoryPages(handleOf(this)) * 65536;
  return (uint64_t)appAddr + size <= limit;
}

bool BrowserScriptingVM::copyToModule(
    uint32_t appAddr,
    const void* src,
    uint32_t size)
{
  if (riveWebWriteMemory(handleOf(this), appAddr, (const uint8_t*)src, size))
  {
    return true;
  }
  outOfBounds();
  return false;
}

const char* BrowserScriptingVM::resolveModuleString(uint32_t appAddr)
{
  int length = riveWebStringLength(handleOf(this), appAddr);
  return length < 0
             ? (const char*)outOfBounds()
             : (const char*)resolveModulePtr(appAddr, (uint32_t)length + 1);
}

WasmScriptingVM::CallOutcome BrowserScriptingVM::callF64(
    const char* name,
    const double* args,
    uint32_t argc,
    double* result)
{
  assertOwnerThread();
  if (m_hostFault || poisoned())
  {
    return CallOutcome::trapped;
  }
  // As natively, and a JS extension's call holds views into module memory.
  if (inFfiCall())
  {
    recordTrap(name, "cannot re-enter script module during an FFI call");
    return CallOutcome::trapped;
  }
  // Writes through staged pointers must land before the module runs.
  for (StagedRange& range : m_staged)
  {
    if (range.bytes == range.original)
    {
      continue;
    }
    riveWebWriteMemory(
        handleOf(this),
        range.appAddr,
        range.bytes.data(),
        (uint32_t)range.bytes.size());
  }
  m_staged.clear();
  if (emscripten_stack_get_free() < kCallStackReserve)
  {
    recordTrap(name, "script calls nest too deep for the host stack");
    return CallOutcome::trapped;
  }

  char trap[512];
  trap[0] = 0;
  int outcome;
  {
    ScriptCallScope callScope(this);
    outcome = riveWebCall(
        handleOf(this),
        name,
        argc,
        args,
        result,
        trap,
        sizeof(trap));
    callScope.ended(outcome != (int)CallOutcome::trapped);
  }
  if (outcome == kHostFault)
  {
    m_hostFault = true;
    poison();
    m_lastError = std::string("librive faulted in a host call, so its "
                              "script module stops: ") +
                  trap;
    recordTrap(name, m_lastError.c_str());
    return CallOutcome::trapped;
  }
  if (outcome == (int)CallOutcome::trapped)
  {
    recordTrap(name, trap);
  }
  return (CallOutcome)outcome;
}

WasmScriptingVM::CallOutcome BrowserScriptingVM::callModuleChecked(
    const char* name,
    uint32_t argc,
    uint32_t* argv,
    uint32_t* result)
{
  double args[8];
  assert(argc <= 8);
  for (uint32_t i = 0; i < argc; i++)
  {
    args[i] = argv[i];
  }
  double value = 0;
  CallOutcome outcome = callF64(name, args, argc, &value);
  if (outcome == CallOutcome::ok)
  {
    *result = (uint32_t)(int64_t)value;
  }
  return outcome;
}

bool BrowserScriptingVM::hasExport(const char* name)
{
  if (!m_started)
  {
    return false;
  }
  auto it = m_exports.find(name);
  if (it == m_exports.end())
  {
    it = m_exports.emplace(name, riveWebHasExport(handleOf(this), name) != 0)
             .first;
  }
  return it->second;
}

void BrowserScriptingVM::raiseModuleError(const char* message)
{
  m_moduleErrorDetail = message;
  riveWebRaise(handleOf(this), message);
}

bool BrowserScriptingVM::memoryLimits(uint32_t* pages, uint32_t* maxPages) const
{
  *pages = riveWebMemoryPages(handleOf(this));
  // The declared ceiling is not readable from the page.
  *maxPages = 0;
  return *pages != 0;
}

#endif
