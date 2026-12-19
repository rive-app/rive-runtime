// The C++ side of the conformance extension, for the one source file of a
// test binary that registers it.
#ifndef _RIVE_FFI_CONFORMANCE_IMPL_HPP_
#define _RIVE_FFI_CONFORMANCE_IMPL_HPP_

#include "rive/wasm/wasm_scripting_vm.hpp"
#include "conformance_ffi.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace rive;

namespace
{

// settleLater settles an async call off its caller's stack: on a thread, or
// in a build without threads at the host's next settleQueued.
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
std::vector<std::function<void()>>& queuedSettlers()
{
  static std::vector<std::function<void()>> s;
  return s;
}

template <typename Fn> void settleLater(Fn fn)
{
  auto held = std::make_shared<Fn>(std::move(fn));
  queuedSettlers().push_back([held] { (*held)(); });
}

inline void settleQueued()
{
  std::vector<std::function<void()>> settlers;
  settlers.swap(queuedSettlers());
  for (auto& settle : settlers)
  {
    settle();
  }
}
#else
template <typename Fn> void settleLater(Fn fn)
{
  std::thread(std::move(fn)).detach();
}

inline void settleQueued() {}
#endif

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

// A job's i32 result, which ends its send encoded output.
int32_t jobResult(const std::vector<uint8_t>& output)
{
  int32_t result = 0;
  if (output.size() >= sizeof(result))
  {
    memcpy(
        &result,
        output.data() + output.size() - sizeof(result),
        sizeof(result));
  }
  return result;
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
  settleLater([done = std::move(done)]() mutable { done.resolve(true); });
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
  settleLater([found = std::move(found), done = std::move(done)]() mutable {
    done.resolve(found);
  });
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
  settleLater([found = std::move(found), done = std::move(done)]() mutable {
    done.resolve(found);
  });
}

void failAsync(
    rive::ffi::AsyncCall,
    Store&,
    rive::ffi::OwnedText msg,
    rive::ffi::Completion<int32_t> done)
{
  std::string m = msg.view().utf8();
  settleLater(
      [m = std::move(m), done = std::move(done)]() mutable { done.reject(m); });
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
  settleLater([copy = std::move(copy), done = std::move(done)]() mutable {
    uint32_t h = computeCrc32(
        rive::Span<const uint8_t>(copy.data(), copy.size()));
    done.resolve(h);
  });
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
  settleLater([msg = std::move(msg), done = std::move(done)]() mutable {
    done.resolve(msg);
  });
}

} // namespace test_conformance

#endif
