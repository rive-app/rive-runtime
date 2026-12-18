#if defined(WITH_RIVE_SCRIPTING_WASM) && !defined(__EMSCRIPTEN__)

#include "catch.hpp"
#include "rive/async/work_pool.hpp"
#include "rive/wasm/wasm_jobs.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"
#include "rive/wasm/wasm_workers.hpp"
#include "utils/no_op_factory.hpp"
#include "../../ffi_conformance/conformance_ffi.h"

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

struct VmTestAccess : public WasmScriptingVM
{
  using WasmScriptingVM::callF64;
};

WasmScriptingVM::CallOutcome callExport(
    WasmScriptingVM* vm,
    const char* name,
    const double* args = nullptr,
    uint32_t argc = 0,
    double* result = nullptr)
{
  double unused = 0;
  return static_cast<VmTestAccess*>(vm)
      ->callF64(name, args, argc, result != nullptr ? result : &unused);
}

uint32_t computeCrc32(Span<const uint8_t> bytes)
{
  static uint32_t table[256];
  static bool init = false;
  if (!init)
  {
    for (uint32_t i = 0; i < 256; ++i)
    {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k)
      {
        c = (c & 1u) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
      }
      table[i] = c;
    }
    init = true;
  }
  uint32_t c = 0xffffffffu;
  for (uint8_t b : bytes)
  {
    c = table[(c ^ b) & 0xffu] ^ (c >> 8);
  }
  return c ^ 0xffffffffu;
}

struct ConformanceTestState
{
  std::mutex mutex;
  std::vector<std::string> destroyedStores;
  int destroyedTokens = 0;
  std::vector<rive::ffi::Completion<bool>> deferredSyncs;
  std::vector<rive::ffi::Completion<std::optional<std::string>>> heldCancelable;
  WasmScriptingVM* activeVmForReenter = nullptr;
  std::atomic<int> asyncWorkerMainCalls{0};
  std::thread::id mainThreadId;

  void reset()
  {
    std::lock_guard<std::mutex> lock(mutex);
    destroyedStores.clear();
    destroyedTokens = 0;
    deferredSyncs.clear();
    heldCancelable.clear();
    activeVmForReenter = nullptr;
    asyncWorkerMainCalls.store(0);
    mainThreadId = std::this_thread::get_id();
  }

  bool storeDestroyed(const std::string& name)
  {
    std::lock_guard<std::mutex> lock(mutex);
    return std::find(destroyedStores.begin(), destroyedStores.end(), name) !=
           destroyedStores.end();
  }
};

ConformanceTestState& testState()
{
  static ConformanceTestState* s = new ConformanceTestState();
  return *s;
}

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

// --- C++ implementation of generated test_conformance (conformance_ffi.h) ----

namespace test_conformance
{

struct Store
{
  std::string name;
  std::unordered_map<std::string, double> numbers;
  std::unordered_map<std::string, std::string> texts;
  std::unordered_map<std::string, rive::ffi::Bytes> bytes;
};

struct Token
{
  uint32_t id = 0;
};

void destroy(Store* s)
{
  if (s != nullptr)
  {
    {
      std::lock_guard<std::mutex> lock(testState().mutex);
      testState().destroyedStores.push_back(s->name);
    }
    delete s;
  }
}

void destroy(Token* t)
{
  if (t != nullptr)
  {
    {
      std::lock_guard<std::mutex> lock(testState().mutex);
      testState().destroyedTokens++;
    }
    delete t;
  }
}

namespace StoreApi
{

StorePtr open(rive::ffi::Call&, rive::ffi::Text name)
{
  std::string n = name.utf8();
  if (n.empty())
  {
    return nullptr;
  }
  StorePtr s(new Store());
  s->name = std::move(n);
  return s;
}

double getNumber(
    rive::ffi::Call&,
    Store& store,
    rive::ffi::Text key,
    double fallback)
{
  auto it = store.numbers.find(key.utf8());
  return it != store.numbers.end() ? it->second : fallback;
}

bool setNumber(
    rive::ffi::Call&,
    Store& store,
    rive::ffi::Text key,
    double value)
{
  store.numbers[key.utf8()] = value;
  return true;
}

void getText(
    rive::ffi::Call&,
    Store& store,
    rive::ffi::Text key,
    rive::ffi::Result& out)
{
  auto it = store.texts.find(key.utf8());
  if (it == store.texts.end())
  {
    out.setNull();
  }
  else
  {
    out.setText(it->second);
  }
}

bool setText(
    rive::ffi::Call&,
    Store& store,
    rive::ffi::Text key,
    rive::ffi::Text value)
{
  store.texts[key.utf8()] = value.utf8();
  return true;
}

void read(
    rive::ffi::Call&,
    Store& store,
    rive::ffi::Text key,
    rive::ffi::Result& out)
{
  auto it = store.bytes.find(key.utf8());
  if (it == store.bytes.end())
  {
    out.setNull();
  }
  else
  {
    out.setBytes(
        rive::Span<const uint8_t>(it->second.data(), it->second.size()));
  }
}

bool write(
    rive::ffi::Call&,
    Store& store,
    rive::ffi::Text key,
    rive::Span<const uint8_t> data)
{
  store.bytes[key.utf8()].assign(data.begin(), data.end());
  return true;
}

double sumF32(rive::ffi::Call&, Store&, rive::Span<const float> values)
{
  double sum = 0.0;
  for (float v : values)
  {
    sum += v;
  }
  return sum;
}

int32_t sumStatic(rive::ffi::Call&, Store&, rive::Span<const int32_t> values)
{
  int32_t sum = 0;
  for (int32_t v : values)
  {
    sum += v;
  }
  return sum;
}

Point transformPoint(rive::ffi::Call&, Store&, const Point& pt)
{
  Point out{};
  out.x = pt.x * 2.0;
  out.y = pt.y * 2.0f;
  out.tag = static_cast<uint16_t>(pt.tag + 1u);
  out.flag = !pt.flag;
  out.mode = pt.mode == Mode::Fast ? Mode::Accurate : Mode::Fast;
  return out;
}

void sync(rive::ffi::AsyncCall, Store& store, rive::ffi::Completion<bool> done)
{
  if (store.name == "deferred")
  {
    std::lock_guard<std::mutex> lock(testState().mutex);
    testState().deferredSyncs.push_back(std::move(done));
    return;
  }
  std::thread([done = std::move(done)]() mutable {
    done.resolve(true);
  }).detach();
}

void loadText(
    rive::ffi::AsyncCall,
    Store& store,
    rive::ffi::OwnedText key,
    rive::ffi::Completion<std::optional<std::string>> done)
{
  std::string k = key.view().utf8();
  if (k == "cancel_me")
  {
    std::lock_guard<std::mutex> lock(testState().mutex);
    testState().heldCancelable.push_back(std::move(done));
    return;
  }
  std::optional<std::string> found;
  auto it = store.texts.find(k);
  if (it != store.texts.end())
  {
    found = it->second;
  }
  std::thread([found = std::move(found), done = std::move(done)]() mutable {
    done.resolve(found);
  }).detach();
}

void loadBytes(
    rive::ffi::AsyncCall,
    Store& store,
    rive::ffi::OwnedText key,
    rive::ffi::Completion<std::optional<rive::ffi::Bytes>> done)
{
  std::optional<rive::ffi::Bytes> found;
  auto it = store.bytes.find(key.view().utf8());
  if (it != store.bytes.end())
  {
    found = it->second;
  }
  std::thread([found = std::move(found), done = std::move(done)]() mutable {
    done.resolve(found);
  }).detach();
}

void failAsync(
    rive::ffi::AsyncCall,
    Store&,
    rive::ffi::OwnedText msg,
    rive::ffi::Completion<int32_t> done)
{
  std::string m = msg.view().utf8();
  std::thread([m = std::move(m), done = std::move(done)]() mutable {
    done.reject(m);
  }).detach();
}

int32_t tryReenter(rive::ffi::Call&, Store&)
{
  WasmScriptingVM* vm = testState().activeVmForReenter;
  if (vm == nullptr)
  {
    return -1;
  }
  double out = -1.0;
  auto outcome = callExport(vm, "reenterTarget", nullptr, 0, &out);
  return outcome == WasmScriptingVM::CallOutcome::ok ? static_cast<int32_t>(out)
                                                     : 0;
}

} // namespace StoreApi

namespace TokenApi
{

TokenPtr create(rive::ffi::Call&, uint32_t id)
{
  TokenPtr t(new Token());
  t->id = id;
  return t;
}

uint32_t value(rive::ffi::Call&, Token& tok) { return tok.id; }

} // namespace TokenApi

int32_t add(int32_t a, int32_t b) { return a + b; }

uint32_t crc32(rive::Span<const uint8_t> bytes) { return computeCrc32(bytes); }

uint32_t sumBuffer(rive::Span<const uint8_t> buf)
{
  uint32_t sum = 0;
  for (uint8_t b : buf)
  {
    sum += b;
  }
  return sum;
}

void repeatText(rive::ffi::Text unit, uint32_t count, rive::ffi::Result& out)
{
  // A host bug the signature (`string`, not `string | null`) refuses.
  if (count == 0xFFFFFFFFu)
  {
    out.setNull();
    return;
  }
  std::u16string u = unit.copyUtf16();
  std::vector<uint16_t> full;
  full.reserve(u.size() * count);
  for (uint32_t i = 0; i < count; ++i)
  {
    for (char16_t ch : u)
    {
      full.push_back(static_cast<uint16_t>(ch));
    }
  }
  out.setTextUtf16(rive::Span<const uint16_t>(full.data(), full.size()));
}

void asyncHash(
    rive::ffi::AsyncCall,
    rive::ffi::Bytes copy,
    rive::ffi::Completion<uint32_t> done)
{
  if (std::this_thread::get_id() == testState().mainThreadId)
  {
    testState().asyncWorkerMainCalls.fetch_add(1);
  }
  std::thread([copy = std::move(copy), done = std::move(done)]() mutable {
    uint32_t h = computeCrc32(
        rive::Span<const uint8_t>(copy.data(), copy.size()));
    done.resolve(h);
  }).detach();
}

void asyncEcho(
    rive::ffi::AsyncCall,
    rive::ffi::OwnedText text,
    rive::ffi::Completion<std::string> done)
{
  if (std::this_thread::get_id() == testState().mainThreadId)
  {
    testState().asyncWorkerMainCalls.fetch_add(1);
  }
  std::string msg = "echo: " + text.view().utf8();
  std::thread([msg = std::move(msg), done = std::move(done)]() mutable {
    done.resolve(msg);
  }).detach();
}

} // namespace test_conformance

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
    // Send-encoded i32(1) ends in the i32 value 1.
    REQUIRE(job->output().size() >= 4);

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
