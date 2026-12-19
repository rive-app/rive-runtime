#if defined(WITH_RIVE_SCRIPTING_WASM) && !defined(__EMSCRIPTEN__)

#include "catch.hpp"
#include "rive/async/work_pool.hpp"
#include "rive/wasm/wasm_jobs.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"
#include "rive/wasm/wasm_workers.hpp"
#include "utils/no_op_factory.hpp"
#include "../../ffi_conformance/conformance_impl.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace rive;

namespace
{

std::vector<uint8_t> readFileBytes(const char* path)
{
  std::ifstream in(path, std::ios::binary);
  if (!in)
  {
    return {};
  }
  return std::vector<uint8_t>(
      std::istreambuf_iterator<char>(in),
      std::istreambuf_iterator<char>());
}

void writeUleb(std::vector<uint8_t>& out, uint32_t v)
{
  do
  {
    uint8_t byte = static_cast<uint8_t>(v & 0x7fu);
    v >>= 7;
    if (v != 0)
    {
      byte |= 0x80u;
    }
    out.push_back(byte);
  } while (v != 0);
}

void appendCustomSection(
    std::vector<uint8_t>& wasm,
    const char* name,
    Span<const uint8_t> payload)
{
  uint32_t nameLen = static_cast<uint32_t>(std::strlen(name));
  std::vector<uint8_t> body;
  writeUleb(body, nameLen);
  body.insert(body.end(), name, name + nameLen);
  body.insert(body.end(), payload.begin(), payload.end());
  wasm.push_back(0x00); // custom section id
  writeUleb(wasm, static_cast<uint32_t>(body.size()));
  wasm.insert(wasm.end(), body.begin(), body.end());
}

} // namespace

// Register the C++ conformance extension before WAMR initializes (static init).
namespace
{
const bool kConformanceRegistered = rive::ffi::registerExtension(
                                        test_conformance::extension())
                                        .ok();
} // namespace

TEST_CASE(
    "FFI end-to-end WAMR conformance, safety, lanes, and benchmark",
    "[wasm][ffi][conformance]")
{
  REQUIRE(kConformanceRegistered);
  testState().reset();

  // Duplicate registration is refused (and post-init registration is refused
  // below).
  CHECK_FALSE(rive::ffi::registerExtension(test_conformance::extension()).ok());

  std::vector<uint8_t> wasm = readFileBytes(
      "../ffi_conformance/conformance.wasm");
  REQUIRE(!wasm.empty());

  NoOpFactory factory;
  ffi::GrantSetId grantSet = ffi::createGrantSet({"test.conformance"});
  REQUIRE(grantSet != 0);

  // --- 1. Granted VM conformance ---
  std::string err;
  auto vm = WasmScriptingVM::make(
      Span<const uint8_t>(wasm.data(), wasm.size()),
      &factory,
      err,
      {},
      grantSet);
  REQUIRE(vm != nullptr);
  CHECK(err.empty());
  CHECK(vm->unresolvedImports().empty());

  std::string lastTrap;
  vm->onError([&](const std::string& msg) { lastTrap = msg; });

  // Registration MUST now be closed since WAMR initialized!
  static rive_ffi_extension_state lateState{};
  rive_ffi_extension_desc lateDesc{};
  lateDesc.structSize = static_cast<uint32_t>(sizeof(lateDesc));
  lateDesc.abiVersion = RIVE_FFI_ABI_VERSION;
  lateDesc.name = "late.ext";
  lateDesc.state = &lateState;
  CHECK_FALSE(rive::ffi::registerExtension(lateDesc).ok());

  // Top-level start ran with grants attached!
  double res = 0;
  REQUIRE(
      callExport(vm.get(), "getTopHas", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 1.0);
  REQUIRE(
      callExport(vm.get(), "getTopAdd", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 42.0);
  double one = 1.0;
  REQUIRE(
      callExport(vm.get(), "checkHas", &one, 1, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 1.0);

  // All 31 sync conformance checks (identical module to JS/Web!).
  REQUIRE(
      callExport(vm.get(), "runSyncConformance", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 0.0);
  CHECK(testState().storeDestroyed("main"));
  CHECK(testState().destroyedTokens == 1);

  // Released handle caught in binding naming Store.getNumber!
  lastTrap.clear();
  CHECK(
      callExport(vm.get(), "testReleasedHandleTraps", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::trapped);
  CHECK(lastTrap.find("Store.getNumber") != std::string::npos);

  // Frame GC automatically reaps forgotten Store at frameBoundary()!
  REQUIRE(
      callExport(vm.get(), "testGcReapAlloc", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 1.0);
  CHECK_FALSE(testState().storeDestroyed("gc_reap"));
  vm->frameBoundary();
  CHECK(testState().storeDestroyed("gc_reap"));

  // In-call re-entrancy guard refuses re-entry into module!
  testState().activeVmForReenter = vm.get();
  REQUIRE(
      callExport(vm.get(), "testReenterRefused", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 0.0);
  testState().activeVmForReenter = nullptr;

  // Adversarial safety probes (forged handle, wrong resource type, OOB pointer,
  // corrupt view header)!
  CHECK(
      callExport(vm.get(), "attackForgedHandle", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::trapped);
  CHECK(
      callExport(vm.get(), "attackWrongResourceType", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::trapped);
  CHECK(
      callExport(vm.get(), "attackOobPointer", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::trapped);
  CHECK(
      callExport(vm.get(), "attackCorruptViewHeader", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::trapped);

  // Async conformance (off-thread std::thread settlements + deferred destroy +
  // cancel)!
  REQUIRE(
      callExport(vm.get(), "startAsyncConformance", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 1.0);
  CHECK(vm->hasPendingAsyncWork());

  // Poll until first 8 async items (0xff) settle.
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  double mask = 0;
  while (std::chrono::steady_clock::now() < deadline)
  {
    rive_pollAsyncWork(64);
    REQUIRE(
        callExport(vm.get(), "getAsyncMask", nullptr, 0, &mask) ==
        WasmScriptingVM::CallOutcome::ok);
    if (static_cast<uint32_t>(mask) == 0xffu)
    {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(static_cast<uint32_t>(mask) == 0xffu);
  REQUIRE(
      callExport(vm.get(), "getAsyncError", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 0.0);
  // Deferred destroy: 'deferred' store MUST still be alive while its sync() is
  // pending!
  CHECK_FALSE(testState().storeDestroyed("deferred"));

  // Verify cancelled promise saw cancelled() == true!
  {
    std::lock_guard<std::mutex> lock(testState().mutex);
    REQUIRE(testState().heldCancelable.size() == 1);
    CHECK(testState().heldCancelable[0].cancelled());
    testState().heldCancelable[0].resolve(std::string("should_not_arrive"));
    testState().heldCancelable.clear();
  }
  // Now resolve the deferred sync() from a background thread!
  {
    std::vector<rive::ffi::Completion<bool>> deferred;
    {
      std::lock_guard<std::mutex> lock(testState().mutex);
      deferred.swap(testState().deferredSyncs);
    }
    REQUIRE(deferred.size() == 1);
    std::thread([c = std::move(deferred[0])]() mutable {
      c.resolve(true);
    }).detach();
  }

  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline)
  {
    rive_pollAsyncWork(64);
    REQUIRE(
        callExport(vm.get(), "getAsyncMask", nullptr, 0, &mask) ==
        WasmScriptingVM::CallOutcome::ok);
    if (static_cast<uint32_t>(mask) == 0x1ffu)
    {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(static_cast<uint32_t>(mask) == 0x1ffu);
  REQUIRE(
      callExport(vm.get(), "getAsyncError", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 0.0);
  CHECK(testState().storeDestroyed("deferred"));

  REQUIRE(
      callExport(vm.get(), "releaseAsyncStore", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(testState().storeDestroyed("async"));

  // --- 2. Ungranted VM isolation + tooling unresolved diagnostic ---
  std::string err2;
  auto ungrantedVm = WasmScriptingVM::make(
      Span<const uint8_t>(wasm.data(), wasm.size()),
      &factory,
      err2,
      {},
      0);
  REQUIRE(ungrantedVm != nullptr);
  // Tooling reports why ffi imports are unavailable (not granted)!
  bool sawNotGranted = false;
  for (const std::string& msg : ungrantedVm->unresolvedImports())
  {
    if (msg.find("not granted") != std::string::npos)
    {
      sawNotGranted = true;
      break;
    }
  }
  CHECK(sawNotGranted);
  REQUIRE(
      callExport(ungrantedVm.get(), "getTopHas", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 0.0);
  REQUIRE(
      callExport(ungrantedVm.get(), "getTopAdd", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == -1.0);
  double zero = 0.0;
  REQUIRE(
      callExport(ungrantedVm.get(), "checkHas", &zero, 1, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 1.0);
  std::string ungrantedTrap;
  ungrantedVm->onError([&](const std::string& msg) { ungrantedTrap = msg; });
  CHECK(
      callExport(ungrantedVm.get(), "callUngranted", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::trapped);
  CHECK(ungrantedTrap.find("not granted") != std::string::npos);

  // --- 2b. The take(0) overflow slot belongs to the module that filled it ---
  // readInto passes RIVE_FFI_OUT_NO_STASH: an oversized result only reports
  // its length and leaves nothing to take.
  REQUIRE(
      callExport(vm.get(), "leakViaReadInto", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 2048.0);
  REQUIRE(
      callExport(vm.get(), "takeLeftover", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 0.0);
  // A raw read leaves the granted file's bytes in the slot: another file on
  // the same thread reads nothing, while the owner still can.
  REQUIRE(
      callExport(vm.get(), "leakViaRawRead", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 2048.0);
  REQUIRE(
      callExport(ungrantedVm.get(), "takeLeftover", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 0.0);
  REQUIRE(
      callExport(vm.get(), "takeLeftover", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 2048.0);
  // The next FFI call on the thread clears any leftover result.
  REQUIRE(
      callExport(vm.get(), "leakViaRawRead", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  REQUIRE(
      callExport(vm.get(), "callAdd", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 3.0);
  REQUIRE(
      callExport(vm.get(), "takeLeftover", nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  CHECK(res == 0.0);
  // A host answering null for a result its signature says is not nullable
  // traps rather than reaching the script as an empty string.
  {
    std::string errNull;
    auto nullVm = WasmScriptingVM::make(
        Span<const uint8_t>(wasm.data(), wasm.size()),
        &factory,
        errNull,
        {},
        grantSet);
    REQUIRE(nullVm != nullptr);
    std::string nullTrap;
    nullVm->onError([&](const std::string& msg) { nullTrap = msg; });
    CHECK(
        callExport(nullVm.get(), "repeatNull", nullptr, 0, &res) ==
        WasmScriptingVM::CallOutcome::trapped);
    CHECK(nullTrap.find("expected non-null result") != std::string::npos);
  }
  // A VM freed with its result still in the slot: one made after it, with
  // no grant, reads nothing, even when the allocator hands it the freed
  // VM's address. The slot names its owner by an id no VM shares.
  {
    std::string errReuse;
    auto leaver = WasmScriptingVM::make(
        Span<const uint8_t>(wasm.data(), wasm.size()),
        &factory,
        errReuse,
        {},
        grantSet);
    REQUIRE(leaver != nullptr);
    REQUIRE(
        callExport(leaver.get(), "leakViaRawRead", nullptr, 0, &res) ==
        WasmScriptingVM::CallOutcome::ok);
    CHECK(res == 2048.0);
    const void* leaverAddress = leaver.get();
    uint64_t leaverId = leaver->ffiOwnerId();
    leaver.reset();
    auto successor = WasmScriptingVM::make(
        Span<const uint8_t>(wasm.data(), wasm.size()),
        &factory,
        errReuse,
        {},
        0);
    REQUIRE(successor != nullptr);
    INFO(
        "successor reuses the freed address: "
        << (successor.get() == leaverAddress));
    CHECK(successor->ffiOwnerId() != leaverId);
    REQUIRE(
        callExport(successor.get(), "takeLeftover", nullptr, 0, &res) ==
        WasmScriptingVM::CallOutcome::ok);
    CHECK(res == 0.0);
  }
  ungrantedVm.reset();

  // --- 3. VM teardown safety with outstanding async work & live resources ---
  {
    testState().reset();
    std::string err3;
    auto closingVm = WasmScriptingVM::make(
        Span<const uint8_t>(wasm.data(), wasm.size()),
        &factory,
        err3,
        {},
        grantSet);
    REQUIRE(closingVm != nullptr);
    REQUIRE(
        callExport(
            closingVm.get(),
            "startAsyncConformance",
            nullptr,
            0,
            &res) == WasmScriptingVM::CallOutcome::ok);
    // Destroy VM BEFORE deferred sync() and cancel_me settle!
    closingVm.reset();
    // Both 'async' (pinned by cancel_me) and 'deferred' (pinned by sync) stay
    // alive until their in-flight completions settle/drop!
    CHECK_FALSE(testState().storeDestroyed("async"));
    CHECK_FALSE(testState().storeDestroyed("deferred"));
    // Resolving leftover completions after VM close is a safe no-op AND
    // releases their pins so both stores are destroyed cleanly!
    {
      std::vector<rive::ffi::Completion<bool>> deferred;
      std::vector<rive::ffi::Completion<std::optional<std::string>>> cancelable;
      {
        std::lock_guard<std::mutex> lock(testState().mutex);
        deferred.swap(testState().deferredSyncs);
        cancelable.swap(testState().heldCancelable);
      }
      for (auto& c : deferred)
      {
        c.resolve(true);
      }
      deferred.clear();
      cancelable.clear();
    }
    // Wait for any detached background threads from startAsyncConformance to
    // finish settling and drop their pins on 'async'.
    auto closeDeadline = std::chrono::steady_clock::now() +
                         std::chrono::seconds(2);
    while (!testState().storeDestroyed("async") &&
           std::chrono::steady_clock::now() < closeDeadline)
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(testState().storeDestroyed("async"));
    CHECK(testState().storeDestroyed("deferred"));
  }

  // --- 4. Lanes (Jobs & Workers) FFI end-to-end on WAMR ---
  {
    testState().reset();
    std::vector<uint8_t> jobWasm = readFileBytes(
        "../ffi_conformance/conformance_job.wasm");
    std::vector<uint8_t> workerWasm = readFileBytes(
        "../ffi_conformance/conformance_worker.wasm");
    REQUIRE(!jobWasm.empty());
    REQUIRE(!workerWasm.empty());

    std::vector<uint8_t> laneMain = wasm;
    appendCustomSection(
        laneMain,
        "rive.jobs",
        Span<const uint8_t>(jobWasm.data(), jobWasm.size()));
    appendCustomSection(
        laneMain,
        "rive.workers",
        Span<const uint8_t>(workerWasm.data(), workerWasm.size()));

    std::string laneErr;
    auto laneVm = WasmScriptingVM::make(
        Span<const uint8_t>(laneMain.data(), laneMain.size()),
        &factory,
        laneErr,
        {},
        grantSet);
    REQUIRE(laneVm != nullptr);
    laneVm->watchLanes();
    REQUIRE(laneVm->jobs() != nullptr);
    REQUIRE(laneVm->workers() != nullptr);

    // Run @job on pool thread calling free sync FFI + overflow take(0)!
    auto job = laneVm->jobs()->run(0, {}, {}, 0);
    REQUIRE(job != nullptr);
    REQUIRE(laneVm->jobs()->join(job.get(), 10.0, INFINITY));
    CHECK(job->state() == LaneState::done);
    CHECK(jobResult(job->output()) == 1);

    // Run @worker calling free sync FFI AND free async FFI (hopped to main
    // lane)!
    auto worker = laneVm->workers()->spawn(0, {}, {}, 0);
    REQUIRE(worker != nullptr);
    auto laneDeadline = std::chrono::steady_clock::now() +
                        std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < laneDeadline)
    {
      rive_pollAsyncWork(64);
      if (worker->over())
      {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    INFO("worker failure: " << worker->failure());
    CHECK(worker->state() == LaneState::done);
    // Confirm worker's asyncHash & asyncEcho actually ran on the main thread!
    CHECK(testState().asyncWorkerMainCalls.load() >= 2);
    // Worker result contains UTF-16LE "1:42:eq:echo: worker 😀"
    const auto& wres = worker->result();
    REQUIRE(!wres.empty());
    // Verify expected ASCII marker "1:42:eq:echo: worker " appears in UTF-16LE
    // bytes.
    std::string extractedAscii;
    for (size_t i = 0; i + 1 < wres.size(); i += 2)
    {
      if (wres[i + 1] == 0 && wres[i] >= 32 && wres[i] < 127)
      {
        extractedAscii.push_back(static_cast<char>(wres[i]));
      }
    }
    CHECK(extractedAscii.find("1:42:eq:echo: worker ") != std::string::npos);

    // Ungranted VM's job MUST fail when calling FFI!
    auto ungrantedLaneVm = WasmScriptingVM::make(
        Span<const uint8_t>(laneMain.data(), laneMain.size()),
        &factory,
        laneErr,
        {},
        0);
    REQUIRE(ungrantedLaneVm != nullptr);
    REQUIRE(ungrantedLaneVm->jobs() != nullptr);
    auto deniedJob = ungrantedLaneVm->jobs()->run(0, {}, {}, 0);
    REQUIRE(deniedJob != nullptr);
    REQUIRE(ungrantedLaneVm->jobs()->join(deniedJob.get(), 10.0, INFINITY));
    CHECK(deniedJob->state() == LaneState::failed);
    CHECK(deniedJob->failure().find("not granted") != std::string::npos);
  }

  // --- 5. WAMR Benchmark: FFI vs Real Core Op ---
  {
    REQUIRE(
        callExport(vm.get(), "benchSetup", nullptr, 0, &res) ==
        WasmScriptingVM::CallOutcome::ok);
    constexpr int kIters = 20000;
    auto benchNs = [&](const char* name) {
      double warm = 1000.0;
      double dummy = 0;
      callExport(vm.get(), name, &warm, 1, &dummy);
      double iters = static_cast<double>(kIters);
      double bestNs = 1e18;
      for (int r = 0; r < 8; ++r)
      {
        auto t0 = std::chrono::steady_clock::now();
        callExport(vm.get(), name, &iters, 1, &dummy);
        auto dt = std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now() - t0)
                      .count();
        if (static_cast<double>(dt) < bestNs)
        {
          bestNs = static_cast<double>(dt);
        }
      }
      return bestNs / kIters;
    };
    double emptyNs = benchNs("benchEmpty");
    double coreFeatNs = benchNs("benchCoreFeatures") - emptyNs;
    double coreNowNs = benchNs("benchCoreNow") - emptyNs;
    double ffiAddNs = benchNs("benchFfiAdd") - emptyNs;
    double ffiResNs = benchNs("benchFfiResourceMethod") - emptyNs;
    double ffiCrcNs = benchNs("benchFfiCrc32") - emptyNs;
    callExport(vm.get(), "benchTeardown", nullptr, 0, &res);
    fprintf(
        stderr,
        "WAMR (%s) benchmark (ns/call above empty loop): "
        "core.features=%.1f core.now=%.1f ffi.add=%.1f "
        "ffi.getNumber=%.1f ffi.crc32(64B)=%.1f\n",
        vm->executionTier() == WasmScriptingVM::ExecutionTier::interp ? "interp"
                                                                      : "aot",
        coreFeatNs,
        coreNowNs,
        ffiAddNs,
        ffiResNs,
        ffiCrcNs);
  }

  vm.reset();
  ffi::releaseGrantSet(grantSet);
}

#endif // WITH_RIVE_SCRIPTING_WASM && !__EMSCRIPTEN__
