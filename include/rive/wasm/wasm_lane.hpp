#ifndef _RIVE_WASM_LANE_HPP_
#define _RIVE_WASM_LANE_HPP_

#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/refcnt.hpp"
#include "rive/span.hpp"
#include "rive/wasm/wasm_lane_layout_gen.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rive
{
struct FfiGrantSnapshot;

/// A number no other VM, lane or worker of this process has had or will
/// have. The FFI's per-thread overflow slot is tagged with it rather than an
/// address, so one built where a freed one stood never reads its leftovers.
inline uint64_t nextWasmFfiOwnerId()
{
  static std::atomic<uint64_t> next{1};
  return next.fetch_add(1, std::memory_order_relaxed);
}

/// What a kind of lane runs: the module section it rides in, its entries'
/// export prefix, and how its messages name its module and a trap.
struct LaneSpec
{
  const char* section;
  const char* prefix;
  const char* module;
  const char* trapped;
};
LaneSpec laneSpec(LaneKind kind);
/// How messages name a kind of lane.
const char* laneNoun(LaneKind kind);
/// A trap's text without the "Exception: " WAMR puts before it.
const char* trapText(const char* exception);

/// A loaded lane module, shared by every instance of it.
class WasmLaneModule : public RefCnt<WasmLaneModule>
{
public:
#ifdef __EMSCRIPTEN__
  std::vector<uint8_t> bytes;
#else
  struct Instance
  {
    void* instance = nullptr;
    void* execEnv = nullptr;
  };
  ~WasmLaneModule();
  static void destroy(Instance instance);
  /// Keeps an instance a job finished in for a later job to reset.
  void park(Instance instance);
  /// A parked instance, or an empty one when there is none.
  Instance unpark();
  /// The module on code that checks its bounds, loaded the first time an
  /// instance finds no address space for a hardware bounds memory.
  void* fallbackModule(const char* what);
  /// The tier its lanes run on, as a host's log names it, the fallback's
  /// once one loaded.
  const std::string& currentTier() const
  {
    return m_fellBack.load(std::memory_order_acquire) ? m_fallbackTier : tier;
  }
  bool runsCompiled() const
  {
    return m_fellBack.load(std::memory_order_acquire) ? m_fallbackCompiled
                                                      : compiled;
  }
  /// Whether its lanes run code that leaves bounds to guard pages, false
  /// once a fallback loaded.
  bool hardwareBounds() const;

  /// A lease on the WAMR module, which keeps it loaded.
  std::shared_ptr<void> module;
  /// Exports the reset that lets one job run in another's instance.
  bool resets = false;
  /// The tier the module loaded on.
  std::string tier;
#endif
  bool compiled = false;
  /// One past the highest entry index it exports under its prefix.
  uint32_t entryCount = 0;
  /// Each entry's processor class, or job or worker function, as the bake
  /// named it; empty for a bake that named none.
  std::vector<std::string> scriptNames;
  /// The page runner's cache key for its compiled module on each thread,
  /// the same for the same bytes.
  uint32_t id = 0;
  /// The most 64 KiB pages a job's instance may have grown to for another
  /// job to reuse it, as memory never shrinks.
  uint32_t reuseMaxPages = 0;
  /// The first module of its kind its VM loaded, which stands for the VM
  /// where lanes of every VM share threads. Compared, never read.
  const WasmLaneModule* vm = nullptr;
#ifndef __EMSCRIPTEN__
  /// Each entry's export name, so a run builds none.
  std::vector<std::string> entryNames;

private:
  // Whichever thread runs the next job takes one.
  std::mutex m_parkedMutex;
  std::vector<Instance> m_parked;
  std::mutex m_fallbackMutex;
  std::shared_ptr<void> m_fallback;
  std::string m_fallbackTier;
  bool m_fallbackCompiled = false;
  // Set once the fields above are written.
  std::atomic<bool> m_fellBack{false};
#endif
};

/// Console timers by label, at the steady clock's nanoseconds they started.
using ConsoleTimers = std::unordered_map<std::string, int64_t>;
void startConsoleTimer(ConsoleTimers& timers, const std::string& label);
/// What console.timeLog prints for label, or timeEnd with end, which drops it.
std::string reportConsoleTimer(
    ConsoleTimers& timers,
    const std::string& label,
    bool end);

/// Whether module itself exports a function named name, leaving out the
/// lane modules riding in its custom sections.
bool exportsFunction(Span<const uint8_t> module, std::string_view name);

/// The custom section of module called name, empty when absent.
Span<const uint8_t> findLaneSection(
    Span<const uint8_t> module,
    const char* name);
/// The lane modules a main module carries, each as hosts load it, so tools
/// compile the bytes the runtime looks artifacts up by.
std::vector<std::vector<uint8_t>> laneModules(Span<const uint8_t> mainModule);

/// A kind's lane modules from its main module's sections, in the order
/// their entries number: those of the libraries it was linked with, then its
/// own. None with no error without one, none with an error when one fails to
/// load. Each may import only what bindings.py allows its kind.
std::vector<rcp<WasmLaneModule>> loadLaneModules(
    Span<const uint8_t> mainModule,
    LaneKind kind,
    std::string& error);

/// Script running off its VM's thread in its kind's lane module, maybe on
/// the audio thread, so its lines and failure are written without waiting.
class WasmLane
{
public:
  WasmLane(
      LaneKind kind,
      rcp<WasmLaneModule> module,
      uint32_t entry,
      std::vector<uint8_t> input);
  virtual ~WasmLane();

  LaneKind kind() const { return m_kind; }
  LaneSpec spec() const { return laneSpec(m_kind); }
  /// How lines name the lane: its kind, then what it runs when the bake
  /// named its entries.
  std::string name() const;
  virtual LaneState state() const = 0;
  /// Asks the lane to end: a job not yet started is dropped, a worker's
  /// awaits settle as stopping, a processor leaves the mix.
  virtual void stop() = 0;
  /// Ended, so its set may drop it once no script holds it.
  virtual bool over() const { return state() >= LaneState::done; }

  /// A console line, cut to a bound; dropped when the reader is behind.
  void log(std::string_view line);
  void logUtf16(const uint8_t* text, uint32_t bytes);
  /// Why the lane failed; the first failure stays.
  void fail(std::string_view message);
  void failUtf16(const uint8_t* text, uint32_t bytes);

  /// Frees the ring, then hands deliver each console line since the last
  /// take, with the file and line its console call named, and a note of any
  /// it dropped. On the VM's thread, or the stall flusher's for a stalled VM.
  void takeLogs(
      void (*deliver)(
          void* context,
          std::string_view file,
          uint32_t line,
          std::string_view text),
      void* context);
  // On the VM's thread.
  std::string failure() const;
  /// Whether it failed, from any thread.
  bool hasFailure() const { return m_failureClaimed.load(); }
#if defined(WITH_RIVE_TOOLS) || defined(TESTING)
  /// The input bytes the host still holds for it, for tests to read once it
  /// started.
  size_t heldInputBytes() const { return m_input.capacity(); }
#endif
  /// Set once the VM reported the lane's failure.
  bool reportedFailure = false;

  static WasmLane* current();
  /// The current lane when it is a T, else null.
  template <class T> static T* currentOf()
  {
    WasmLane* lane = current();
    return lane != nullptr && lane->kind() == T::kKind ? static_cast<T*>(lane)
                                                       : nullptr;
  }
  /// Returns the lane it replaced, for a lane run nested inside another.
  static WasmLane* setCurrent(WasmLane* lane);

  /// The VM whose shared memory the lane holds, and a worker or a job
  /// creates.
  uint64_t sharedOwner() const { return m_sharedOwner; }
  void setSharedOwner(uint64_t owner) { m_sharedOwner = owner; }
  /// Copy of the owning VM's FFI grant set id (the web runner resolves it).
  uint32_t ffiGrants() const { return m_ffiGrants; }
  /// The owning VM's grant snapshot, checked by ffi-lane: adapters and
  /// rive_ffi_v1.has; null grants nothing.
  const FfiGrantSnapshot* ffiGrantSnapshot() const
  {
    return m_ffiSnapshot.get();
  }
  void setFfiGrants(
      uint32_t grants,
      std::shared_ptr<const FfiGrantSnapshot> snapshot)
  {
    m_ffiGrants = grants;
    m_ffiSnapshot = std::move(snapshot);
  }
  bool hasFfiGrant(uint32_t extId) const;
  /// This lane's nextWasmFfiOwnerId, for its FFI overflow results.
  uint64_t ffiOwnerId() const { return m_ffiOwnerId; }
  /// Weak/safe bridge to the owning VM for worker-initiated async FFI calls.
  const std::shared_ptr<void>& ffiBridge() const { return m_ffiBridge; }
  void setFfiBridge(std::shared_ptr<void> bridge)
  {
    m_ffiBridge = std::move(bridge);
  }
  /// How long a run of the lane may hold the page's thread, as a call may,
  /// 0 for no limit; only the web runs lanes there.
  uint32_t pageThreadBudgetMs() const { return m_pageThreadBudgetMs; }
  void setPageThreadBudgetMs(uint32_t ms) { m_pageThreadBudgetMs = ms; }
  /// Why a metered lane's fuel check must end it now, or null: a stop that
  /// is due, or a call past its deadline. Nothing ends a lane without fuel.
  const char* fuelStop() const;
#if defined(WITH_RIVE_TOOLS) || defined(TESTING)
  /// Tests stand in for a slow machine: every lane's stop and budget lands
  /// this much late.
  static void delayStops(uint32_t ms);
#endif
  /// Holds the shared objects it was started with. A lane holds each
  /// object at most once, until it releases it or is gone.
  void holdShared(Span<const uint32_t> ids);
  /// Takes over one hold on each of ids, giving back the ones it already
  /// holds.
  void adoptShared(Span<const uint32_t> ids);
  /// What a worker or a job created, which only it may release until it
  /// is gone.
  void addCreated(uint32_t id) { m_created.push_back(id); }
  /// Forgets one hold on id that it created or holds, for the caller to
  /// give back; false when it has none.
  bool dropShared(uint32_t id);

#ifndef __EMSCRIPTEN__
  /// The std's console string (UTF-16 after its byte length) as a line,
  /// named by the call site the std's console reported.
  void logConsole(
      void* execEnv,
      uint32_t text,
      std::string_view file,
      uint32_t line);
  /// The std's console string as UTF-8 into out, reusing its capacity so
  /// an audio thread's console call allocates once.
  void consoleText(void* execEnv, uint32_t text, std::string& out);
  /// console.time on the lane's own timers, or with report timeLog, and
  /// timeEnd with end too.
  void consoleTimer(void* execEnv, uint32_t label, bool report, bool end);
#endif

protected:
  /// Ends the call running on another thread at its next fuel check.
  void stopCall();
  /// Ends whatever call runs after ms at its next fuel check; once armed,
  /// later calls keep the first deadline.
  void stopCallAfter(uint32_t ms);
  /// Disarms what stopCallAfter armed.
  void dropCallStop();
  /// When a stop or a budget of ms from now is due.
  static std::chrono::steady_clock::time_point dueIn(uint32_t ms);
#ifndef __EMSCRIPTEN__
  /// A fresh instance of the lane module and its exec env; false, failed,
  /// when either fails.
  bool instantiate(uint32_t stackBytes);
  /// Takes an instance the module parked; false when it has none.
  bool reuse();
  /// Runs the lifted start or a reused instance's reset, then moves the input
  /// into the lane; false when a step fails, leaving any trap for failTrap.
  bool runStart(uint32_t* entry, bool reused = false);
  /// An export of the instance taking argc cells, its results fitting
  /// cells; null, failing the lane, when it is missing, unless optional, or
  /// takes other cells.
  void* lookup(
      const char* name,
      uint32_t argc,
      uint32_t cells,
      bool optional = false);
  /// Calls an export; false when lookup fails, or it trapped, which leaves
  /// the trap for failTrap.
  template <uint32_t N>
  bool call(const char* name, uint32_t argc, uint32_t (&argv)[N])
  {
    void* fn = lookup(name, argc, N);
    return fn != nullptr && call(fn, argc, argv);
  }
  /// Calls what lookup answered. Nothing puts call state back after a trap,
  /// so the instance must not run again.
  bool call(void* fn, uint32_t argc, uint32_t* argv);
  /// Fails with message, or with the trap the instance holds when it is
  /// empty, and clears the trap.
  void failTrap(std::string_view message = {});
  /// Whether the trap the instance holds is a fuel check ending a call past
  /// its thread's deadline.
  bool trappedPastDeadline() const;
  /// Takes the instance from the lane.
  WasmLaneModule::Instance detach();
  void teardown();

  void* m_instance = nullptr;
  void* m_execEnv = nullptr;
#else
  /// Fails with the text the page runner allocated, and frees it.
  void failTaken(char* text);
#endif
  /// Hands over the input for its one copy into the lane, so a kept handle
  /// does not pin the host's.
  std::vector<uint8_t> takeInput() { return std::exchange(m_input, {}); }
  rcp<WasmLaneModule> m_module;
  uint32_t m_entry;
  std::vector<uint8_t> m_input;

private:
  bool stopDue() const;
  struct Text;
  void writeLine(
      const Text& text,
      std::string_view file = {},
      uint32_t line = 0);
  void writeFailure(const Text& text);

  LaneKind m_kind;
  const uint64_t m_ffiOwnerId = nextWasmFfiOwnerId();
  uint64_t m_sharedOwner = 0;
  uint32_t m_ffiGrants = 0;
  std::shared_ptr<const FfiGrantSnapshot> m_ffiSnapshot;
  std::shared_ptr<void> m_ffiBridge;
  uint32_t m_pageThreadBudgetMs = 0;
  bool holds(uint32_t id) const;
  // Once its set adds the lane, only the thread running it touches these.
  std::vector<uint32_t> m_holds;
  std::vector<uint32_t> m_created;
  // Console lines, each a two byte length, a one byte file length (255 for
  // the previous line's file), a four byte line, the file, then its bytes:
  // one writer and one reader at a time, so the writer never waits.
  std::mutex m_logReaderMutex;
  const uint32_t m_logCapacity;
  std::unique_ptr<uint8_t[]> m_logBytes;
  std::atomic<uint32_t> m_logWrite{0};
  std::atomic<uint32_t> m_logRead{0};
  std::atomic<uint32_t> m_logsDropped{0};
  std::string m_logWriteFile;
  std::string m_logReadFile;
  // When a stop is due, in steady clock nanoseconds: a call ends only at
  // its own fuel check.
  static constexpr int64_t kNoStop = INT64_MAX;
  std::atomic<int64_t> m_stopAt{kNoStop};
#ifndef __EMSCRIPTEN__
  ConsoleTimers m_consoleTimers;
#endif
  // The first failure, published by its length once written.
  static constexpr uint32_t kFailureBytes = 1024;
  char m_failure[kFailureBytes];
  std::atomic<bool> m_failureClaimed{false};
  std::atomic<uint32_t> m_failureLength{0};
};

/// A VM's lanes of one kind: the modules its main module's sections carry,
/// and every lane the VM started.
template <class T> class WasmLaneSet
{
public:
  explicit WasmLaneSet(std::vector<rcp<WasmLaneModule>> modules)
      : m_modules(std::move(modules))
  {}

  /// On the VM's thread, the only one that adds or prunes them.
  const std::vector<rcp<T>>& lanes() const { return m_lanes; }
  /// Visits each lane from another thread.
  template <class F> void forEachLocked(F visit) const
  {
    std::lock_guard<std::mutex> lock(m_lanesMutex);
    for (const rcp<T>& lane : m_lanes)
    {
      visit(lane.get());
    }
  }
  /// The VM whose shared memory its lanes hold.
  void setSharedOwner(uint64_t owner) { m_sharedOwner = owner; }
  /// The owning VM's grant set id and snapshot, which each lane copies.
  void setFfiGrants(
      uint32_t grants,
      std::shared_ptr<const FfiGrantSnapshot> snapshot)
  {
    m_ffiGrants = grants;
    m_ffiSnapshot = std::move(snapshot);
  }
  void setFfiBridge(std::shared_ptr<void> bridge)
  {
    m_ffiBridge = std::move(bridge);
  }
#ifndef __EMSCRIPTEN__
  /// True when its lanes run compiled code rather than the interpreter.
  bool compiled() const { return every(&WasmLaneModule::runsCompiled); }
  /// The tier its lanes run on, as a host's log names it: its own module's.
  const std::string& tier() const { return m_modules.back()->currentTier(); }
  bool hardwareBounds() const { return every(&WasmLaneModule::hardwareBounds); }
#else
  bool compiled() const
  {
    for (const rcp<WasmLaneModule>& module : m_modules)
    {
      if (!module->compiled)
      {
        return false;
      }
    }
    return true;
  }
#endif
  /// Drops lanes that are over and that no script holds, once their
  /// output is out.
  void prune()
  {
    std::lock_guard<std::mutex> lock(m_lanesMutex);
    m_lanes.erase(
        std::remove_if(m_lanes.begin(), m_lanes.end(), &unneeded),
        m_lanes.end());
  }
  /// As prune, for one lane whose output is out.
  void prune(const WasmLane* lane)
  {
    std::lock_guard<std::mutex> lock(m_lanesMutex);
    auto found = std::find_if(
        m_lanes.begin(),
        m_lanes.end(),
        [lane](const rcp<T>& held) { return held.get() == lane; });
    if (found != m_lanes.end() && unneeded(*found))
    {
      m_lanes.erase(found);
    }
  }

protected:
  static bool unneeded(const rcp<T>& lane)
  {
    return lane->debugging_refcnt() == 1 && lane->over();
  }

  /// Holds what the lane was started with before anything can run it, so a
  /// release of its own finds the hold.
  rcp<T> add(rcp<T> lane, Span<const uint32_t> holds)
  {
    lane->setSharedOwner(m_sharedOwner);
    lane->setFfiGrants(m_ffiGrants, m_ffiSnapshot);
    lane->setFfiBridge(m_ffiBridge);
    lane->holdShared(holds);
    std::lock_guard<std::mutex> lock(m_lanesMutex);
    m_lanes.push_back(lane);
    return lane;
  }

  /// The module that holds an entry, which becomes its number there; null
  /// past the last entry.
  rcp<WasmLaneModule> owner(uint32_t& entry) const
  {
    for (const rcp<WasmLaneModule>& module : m_modules)
    {
      if (entry < module->entryCount)
      {
        return module;
      }
      entry -= module->entryCount;
    }
    return nullptr;
  }

#ifndef __EMSCRIPTEN__
  bool every(bool (WasmLaneModule::*holds)() const) const
  {
    for (const rcp<WasmLaneModule>& module : m_modules)
    {
      if (!(module.get()->*holds)())
      {
        return false;
      }
    }
    return true;
  }
#endif

  std::vector<rcp<WasmLaneModule>> m_modules;
  mutable std::mutex m_lanesMutex;
  std::vector<rcp<T>> m_lanes;
  uint64_t m_sharedOwner = 0;
  uint32_t m_ffiGrants = 0;
  std::shared_ptr<const FfiGrantSnapshot> m_ffiSnapshot;
  std::shared_ptr<void> m_ffiBridge;
};

#ifdef __EMSCRIPTEN__
/// Hands this thread's view of librive to its page runner; false when the
/// page installed none.
extern "C" int riveWebAttach();

/// Holds a lane's run on the page's thread to its page budget while this
/// lives, through the call deadline its fuel checks and region locks read.
class PageThreadBudget
{
public:
  explicit PageThreadBudget(const WasmLane& lane);
  ~PageThreadBudget();

private:
  std::chrono::steady_clock::time_point m_outer;
};
#else
/// Sets up WAMR on a thread it did not start. Hardware bounds checks trap
/// through WAMR's per thread signal state, and on Windows a wait in wasm code
/// parks on per thread data, so every thread sets it up before it runs wasm.
void ensureWasmThreadEnv();
/// The 32 bit cells a WAMR function's parameters take, or ~0u when its
/// parameters or results would not fit in limit cells, at most 8.
uint32_t wasmCallCells(void* instance, void* function, uint32_t limit);
/// Where size bytes at appAddr in an instance's memory are, null when they
/// fall outside it.
void* wasmAppBytes(void* instance, uint32_t appAddr, uint32_t size);
/// The std's console string at text, UTF-16 after its byte length, in an
/// instance's memory: empty when text is null, null when it falls outside it.
const uint8_t* wasmConsoleText(void* instance, uint32_t text, uint32_t& bytes);
/// The natives lane modules import. A main module that compiled a lane's
/// body in links them too, where no lane is current and they do nothing.
void registerLaneNatives();
void registerJobNatives();
void registerWorkerNatives();
#endif

} // namespace rive

#endif
#endif
