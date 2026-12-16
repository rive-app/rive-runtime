#ifndef _RIVE_WRITE_ATTRIBUTION_HPP_
#define _RIVE_WRITE_ATTRIBUTION_HPP_

#ifdef WITH_RIVE_TOOLS

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

struct lua_State;

namespace rive
{
class DataBind;
class LinearAnimation;
class StateMachineInstance;
class StateMachineLayer;
class StateMachineListener;
class WasmScriptingVM;

// What is writing view model values right now, innermost last, so a debugger
// stopped on a change can say where it came from. Tools only, and recorded
// only while a debugger has enabled it.
struct WriteSource
{
  enum class Kind : uint8_t
  {
    luau,
    wasm,
    layer,
    listener,
    dataBind,
    timeline,
  };
  Kind kind;
  // lua_State, WasmScriptingVM, StateMachineLayer, StateMachineListener,
  // DataBind or LinearAnimation, by kind.
  const void* object;
  const StateMachineInstance* machine;
};

// What was writing when a bind's target changed, for the bind's later write
// to its source. Good until what it names can be gone.
struct WriteCause
{
  std::vector<WriteSource> sources;
  uint32_t age = 0;
};

class WriteAttribution
{
public:
  static bool enabled() { return s_users.load(std::memory_order_relaxed) > 0; }
  // Counted, so one debugger letting go leaves it on for the others.
  static void retain() { s_users.fetch_add(1, std::memory_order_relaxed); }
  static void release() { s_users.fetch_sub(1, std::memory_order_relaxed); }
  static const std::vector<WriteSource>& sources() { return s_sources; }
  // At a frame boundary, where no scope is open.
  static void reset()
  {
    s_sources.clear();
    expireCauses();
  }
  // A cause names a state machine instance, so none outlives one.
  static void expireCauses() { s_age.fetch_add(1, std::memory_order_relaxed); }
  static void note(WriteCause& cause);
  // Whether what layers wrote earlier is being set, under whatever writes by
  // then.
  static bool settling() { return s_settling; }

private:
  friend class WriteAttributionScope;
  friend class WriteAttributionSettling;
  static thread_local bool s_settling;
  // A debugger counts itself from its thread while others run their scenes.
  static std::atomic<int> s_users;
  static thread_local std::vector<WriteSource> s_sources;
  static std::atomic<uint32_t> s_age;
};

class WriteAttributionScope
{
public:
  WriteAttributionScope(
      WriteSource::Kind kind,
      const void* object,
      const StateMachineInstance* machine = nullptr)
      : m_pushed(WriteAttribution::enabled())
      , m_depth(WriteAttribution::s_sources.size())
  {
    if (m_pushed)
    {
      WriteAttribution::s_sources.push_back({kind, object, machine});
    }
  }
  // A bind writing with nothing else under way stands on its cause.
  explicit WriteAttributionScope(WriteCause& cause)
      : m_pushed(
            WriteAttribution::enabled() &&
            WriteAttribution::s_sources.empty() &&
            cause.age ==
                WriteAttribution::s_age.load(std::memory_order_relaxed))
      , m_depth(0)
  {
    if (m_pushed)
    {
      WriteAttribution::s_sources.swap(cause.sources);
    }
    cause.sources.clear();
  }
  // Back to this scope's depth rather than one pop: a Luau error longjmps
  // past the destructors of the scopes inside it.
  ~WriteAttributionScope()
  {
    if (m_pushed)
    {
      WriteAttribution::s_sources.resize(m_depth);
    }
  }
  WriteAttributionScope(const WriteAttributionScope&) = delete;
  WriteAttributionScope& operator=(const WriteAttributionScope&) = delete;

private:
  bool m_pushed;
  size_t m_depth;
};

class WriteAttributionSettling
{
public:
  WriteAttributionSettling() : m_was(WriteAttribution::s_settling)
  {
    WriteAttribution::s_settling = true;
  }
  ~WriteAttributionSettling() { WriteAttribution::s_settling = m_was; }
  WriteAttributionSettling(const WriteAttributionSettling&) = delete;
  WriteAttributionSettling& operator=(const WriteAttributionSettling&) = delete;

private:
  bool m_was;
};

} // namespace rive

#define RIVE_WRITE_SOURCE_CAT2(a, b) a##b
#define RIVE_WRITE_SOURCE_CAT(a, b) RIVE_WRITE_SOURCE_CAT2(a, b)
#define RIVE_WRITE_SOURCE(kind, ...)                                           \
  rive::WriteAttributionScope RIVE_WRITE_SOURCE_CAT(                           \
      riveWriteSource,                                                         \
      __LINE__)(rive::WriteSource::Kind::kind, __VA_ARGS__)

#else

#define RIVE_WRITE_SOURCE(kind, ...)

#endif
#endif
