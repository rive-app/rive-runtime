// Runs the FFI conformance module against the C++ extension linked into
// librive, in steps so pool threads and lanes get their turns in between.
#include "../ffi_conformance/conformance_impl.hpp"
#include "rive/async/work_pool.hpp"
#include "rive/wasm/browser_scripting_vm.hpp"
#include "rive/wasm/wasm_jobs.hpp"
#include "rive/wasm/wasm_workers.hpp"
#include "utils/no_op_factory.hpp"

#include <emscripten/emscripten.h>

#include <cmath>
#include <cstdio>
#include <iterator>

namespace
{

const bool kConformanceRegistered = rive::ffi::registerExtension(
                                        test_conformance::extension())
                                        .ok();

using Outcome = WasmScriptingVM::CallOutcome;

#define EXPECT(condition) expect((condition), #condition)

struct Conformance
{
  std::vector<uint8_t> module;
  std::vector<uint8_t> laneModule;
  std::vector<uint8_t> mistypedModule;
  NoOpFactory factory;
  ffi::GrantSetId grants = 0;
  std::unique_ptr<BrowserScriptingVM> vm;
  std::unique_ptr<BrowserScriptingVM> laneVm;
  std::unique_ptr<BrowserScriptingVM> deniedVm;
  rcp<WasmJob> job;
  rcp<WasmWorker> worker;
  std::string lastTrap;
  size_t stage = 0;
  double deadline = 0;
  int failures = 0;

  void expect(bool met, const char* what)
  {
    if (!met)
    {
      printf("ffi conformance failed: %s\n", what);
      failures++;
    }
  }

  // True once met, or once the stage ran out of time waiting for it.
  bool reached(bool met, const char* what)
  {
    if (!met && emscripten_get_now() < deadline)
    {
      return false;
    }
    expect(met, what);
    return true;
  }

  std::unique_ptr<BrowserScriptingVM> makeVm(
      const std::vector<uint8_t>& bytes,
      ffi::GrantSetId grantSet)
  {
    auto made = BrowserScriptingVM::make(
        Span<const uint8_t>(bytes.data(), bytes.size()),
        &factory,
        grantSet);
    if (made == nullptr || made->start() != BrowserScriptingVM::Start::started)
    {
      printf(
          "ffi conformance could not start a script VM: %s\n",
          made != nullptr ? made->lastError().c_str() : "no runner");
      abort();
    }
    return made;
  }

  double call(WasmScriptingVM* on, const char* name, double arg = NAN)
  {
    double result = NAN;
    Outcome
        outcome = callExport(on, name, &arg, std::isnan(arg) ? 0 : 1, &result);
    expect(outcome == Outcome::ok, name);
    return result;
  }

  bool traps(WasmScriptingVM* on, const char* name)
  {
    return callExport(on, name) == Outcome::trapped;
  }

  uint32_t asyncMask() { return (uint32_t)call(vm.get(), "getAsyncMask"); }

  bool startSync()
  {
    testState().reset();
    EXPECT(kConformanceRegistered);
    EXPECT(!rive::ffi::registerExtension(test_conformance::extension()).ok());
    grants = ffi::createGrantSet({"test.conformance"});
    EXPECT(grants != 0);

    vm = makeVm(module, grants);
    vm->onError([this](const std::string& message) { lastTrap = message; });

    static rive_ffi_extension_state lateState{};
    rive_ffi_extension_desc late{};
    late.structSize = (uint32_t)sizeof(late);
    late.abiVersion = RIVE_FFI_ABI_VERSION;
    late.name = "late.ext";
    late.state = &lateState;
    EXPECT(!rive::ffi::registerExtension(late).ok());

    EXPECT(call(vm.get(), "getTopHas") == 1.0);
    EXPECT(call(vm.get(), "getTopAdd") == 42.0);
    EXPECT(call(vm.get(), "checkHas", 1.0) == 1.0);

    EXPECT(call(vm.get(), "runSyncConformance") == 0.0);
    EXPECT(testState().storeDestroyed("main"));
    EXPECT(testState().destroyedTokens == 1);

    lastTrap.clear();
    EXPECT(traps(vm.get(), "testReleasedHandleTraps"));
    EXPECT(lastTrap.find("Store.getNumber") != std::string::npos);

    EXPECT(call(vm.get(), "testGcReapAlloc") == 1.0);
    EXPECT(!testState().storeDestroyed("gc_reap"));
    vm->frameBoundary();
    EXPECT(testState().storeDestroyed("gc_reap"));

    testState().activeVmForReenter = vm.get();
    EXPECT(call(vm.get(), "testReenterRefused") == 0.0);
    testState().activeVmForReenter = nullptr;

    EXPECT(traps(vm.get(), "attackForgedHandle"));
    EXPECT(traps(vm.get(), "attackWrongResourceType"));
    EXPECT(traps(vm.get(), "attackOobPointer"));
    EXPECT(traps(vm.get(), "attackCorruptViewHeader"));

    // A trap and not a host fault, so the VM still runs.
    auto mistyped = makeVm(mistypedModule, grants);
    EXPECT(traps(mistyped.get(), "addWide"));
    EXPECT(call(mistyped.get(), "add") == 3.0);

    EXPECT(call(vm.get(), "startAsyncConformance") == 1.0);
    EXPECT(vm->hasPendingAsyncWork());
    return true;
  }

  bool settleAsync()
  {
    if (!reached(asyncMask() == 0xffu, "the first async calls settle"))
    {
      return false;
    }
    EXPECT(call(vm.get(), "getAsyncError") == 0.0);
    // Its sync() is still pending, which keeps it alive.
    EXPECT(!testState().storeDestroyed("deferred"));

    EXPECT(testState().heldCancelable.size() == 1);
    for (auto& held : testState().heldCancelable)
    {
      EXPECT(held.cancelled());
      held.resolve(std::string("should_not_arrive"));
    }
    testState().heldCancelable.clear();

    EXPECT(testState().deferredSyncs.size() == 1);
    for (auto& deferred : testState().deferredSyncs)
    {
      settleLater(
          [done = std::move(deferred)]() mutable { done.resolve(true); });
    }
    testState().deferredSyncs.clear();
    return true;
  }

  bool settleDeferred()
  {
    if (!reached(asyncMask() == 0x1ffu, "the deferred sync settles"))
    {
      return false;
    }
    EXPECT(call(vm.get(), "getAsyncError") == 0.0);
    EXPECT(testState().storeDestroyed("deferred"));
    call(vm.get(), "releaseAsyncStore");
    EXPECT(testState().storeDestroyed("async"));

    auto ungranted = makeVm(module, 0);
    EXPECT(call(ungranted.get(), "getTopHas") == 0.0);
    EXPECT(call(ungranted.get(), "getTopAdd") == -1.0);
    EXPECT(call(ungranted.get(), "checkHas", 0.0) == 1.0);
    std::string ungrantedTrap;
    ungranted->onError(
        [&](const std::string& message) { ungrantedTrap = message; });
    EXPECT(traps(ungranted.get(), "callUngranted"));
    EXPECT(ungrantedTrap.find("not granted") != std::string::npos);

    // An oversized result read with RIVE_FFI_OUT_NO_STASH leaves nothing
    // to take.
    EXPECT(call(vm.get(), "leakViaReadInto") == 2048.0);
    EXPECT(call(vm.get(), "takeLeftover") == 0.0);
    // A raw read's leftover belongs to the VM that made the call.
    EXPECT(call(vm.get(), "leakViaRawRead") == 2048.0);
    EXPECT(call(ungranted.get(), "takeLeftover") == 0.0);
    EXPECT(call(vm.get(), "takeLeftover") == 2048.0);
    // The next FFI call drops it.
    call(vm.get(), "leakViaRawRead");
    EXPECT(call(vm.get(), "callAdd") == 3.0);
    EXPECT(call(vm.get(), "takeLeftover") == 0.0);

    {
      auto nullVm = makeVm(module, grants);
      std::string nullTrap;
      nullVm->onError([&](const std::string& message) { nullTrap = message; });
      EXPECT(traps(nullVm.get(), "repeatNull"));
      EXPECT(nullTrap.find("expected non-null result") != std::string::npos);
    }
    {
      auto leaver = makeVm(module, grants);
      EXPECT(call(leaver.get(), "leakViaRawRead") == 2048.0);
      uint64_t leaverId = leaver->ffiOwnerId();
      leaver.reset();
      auto successor = makeVm(module, 0);
      EXPECT(successor->ffiOwnerId() != leaverId);
      EXPECT(call(successor.get(), "takeLeftover") == 0.0);
    }
    ungranted.reset();

    // A VM released under its own pending calls.
    testState().reset();
    auto closing = makeVm(module, grants);
    call(closing.get(), "startAsyncConformance");
    closing.reset();
    EXPECT(!testState().storeDestroyed("async"));
    EXPECT(!testState().storeDestroyed("deferred"));
    for (auto& deferred : testState().deferredSyncs)
    {
      deferred.resolve(true);
    }
    testState().deferredSyncs.clear();
    testState().heldCancelable.clear();
    return true;
  }

  bool settleReleased()
  {
    if (!reached(
            testState().storeDestroyed("async"),
            "a released VM's calls let go of their store"))
    {
      return false;
    }
    EXPECT(testState().storeDestroyed("deferred"));

    testState().reset();
    laneVm = makeVm(laneModule, grants);
    laneVm->watchLanes();
    EXPECT(laneVm->jobs() != nullptr && laneVm->workers() != nullptr);
    job = laneVm->jobs()->run(0, {}, {}, 0);
    return true;
  }

  bool joinJob()
  {
    if (!reached(job->over(), "a job calling the extension ends"))
    {
      return false;
    }
    if (job->state() != LaneState::done)
    {
      printf("job failed: %s\n", job->failure().c_str());
    }
    EXPECT(job->state() == LaneState::done);
    EXPECT(jobResult(job->output()) == 1);
    worker = laneVm->workers()->spawn(0, {}, {}, 0);
    return true;
  }

  bool joinWorker()
  {
    if (!reached(worker->over(), "a worker calling the extension ends"))
    {
      return false;
    }
    if (worker->state() != LaneState::done)
    {
      printf("worker failed: %s\n", worker->failure().c_str());
    }
    EXPECT(worker->state() == LaneState::done);
    // Its async calls ran on the main thread.
    EXPECT(testState().asyncWorkerMainCalls.load() >= 2);
    std::string ascii;
    const auto& result = worker->result();
    for (size_t i = 0; i + 1 < result.size(); i += 2)
    {
      if (result[i + 1] == 0 && result[i] >= 32 && result[i] < 127)
      {
        ascii.push_back((char)result[i]);
      }
    }
    EXPECT(ascii.find("1:42:eq:echo: worker ") != std::string::npos);

    deniedVm = makeVm(laneModule, 0);
    job = deniedVm->jobs()->run(0, {}, {}, 0);
    return true;
  }

  bool joinDenied()
  {
    if (!reached(job->over(), "a job without the grant ends"))
    {
      return false;
    }
    EXPECT(job->state() == LaneState::failed);
    EXPECT(job->failure().find("not granted") != std::string::npos);
    job = nullptr;
    worker = nullptr;
    deniedVm.reset();
    laneVm.reset();

    bench();
    vm.reset();
    ffi::releaseGrantSet(grants);
    return true;
  }

  double benchNs(const char* name)
  {
    constexpr double kIterations = 20000;
    call(vm.get(), name, 1000.0);
    double best = INFINITY;
    for (int run = 0; run < 8; run++)
    {
      double start = emscripten_get_now();
      call(vm.get(), name, kIterations);
      best = std::min(best, emscripten_get_now() - start);
    }
    return best * 1e6 / kIterations;
  }

  void bench()
  {
    call(vm.get(), "benchSetup");
    double empty = benchNs("benchEmpty");
    double features = benchNs("benchCoreFeatures") - empty;
    double now = benchNs("benchCoreNow") - empty;
    double add = benchNs("benchFfiAdd") - empty;
    double method = benchNs("benchFfiResourceMethod") - empty;
    double crc = benchNs("benchFfiCrc32") - empty;
    call(vm.get(), "benchTeardown");
    printf(
        "ffi bench, ns a call above an empty loop: core.features=%.1f "
        "core.now=%.1f ffi.add=%.1f ffi.getNumber=%.1f "
        "ffi.crc32(64B)=%.1f\n",
        features,
        now,
        add,
        method,
        crc);
  }

  bool step()
  {
    static bool (Conformance::* const kStages[])() = {
        &Conformance::startSync,
        &Conformance::settleAsync,
        &Conformance::settleDeferred,
        &Conformance::settleReleased,
        &Conformance::joinJob,
        &Conformance::joinWorker,
        &Conformance::joinDenied,
    };
    settleQueued();
    rive_pollAsyncWork(64);
    if (stage < std::size(kStages) && (this->*kStages[stage])())
    {
      stage++;
      deadline = emscripten_get_now() + 5000;
    }
    return stage < std::size(kStages);
  }
};

Conformance s_conformance;

} // namespace

extern "C"
{
  // The conformance module, the same with its lane modules attached, and one
  // importing add with an i64 for its first i32.
  EMSCRIPTEN_KEEPALIVE void harness_ffi_load(
      const uint8_t* module,
      uint32_t moduleSize,
      const uint8_t* laneModule,
      uint32_t laneModuleSize,
      const uint8_t* mistypedModule,
      uint32_t mistypedModuleSize)
  {
    s_conformance.module.assign(module, module + moduleSize);
    s_conformance.laneModule.assign(laneModule, laneModule + laneModuleSize);
    s_conformance.mistypedModule.assign(
        mistypedModule,
        mistypedModule + mistypedModuleSize);
  }

  // Whether there is more to run.
  EMSCRIPTEN_KEEPALIVE int harness_ffi_step() { return s_conformance.step(); }

  EMSCRIPTEN_KEEPALIVE int harness_ffi_failures()
  {
    return s_conformance.failures;
  }
}
