#pragma once

#include <atomic>
#include <mutex>

namespace rive
{
namespace detail
{
// Shared across engine types. Two loaders that wait on one another's
// once_flags would deadlock even if they started on different threads.
inline thread_local bool loadingScriptEngine = false;

struct ScriptEngineLoadScope
{
  ScriptEngineLoadScope() { loadingScriptEngine = true; }
  ~ScriptEngineLoadScope() { loadingScriptEngine = false; }
};
} // namespace detail

/// One immutable binding per engine. A loader returns a process-lifetime
/// implementation or nullptr. Loaders must not depend on another import
/// completing or wait for a thread that can itself request an engine.
template <typename Engine> class EngineProvider
{
public:
  using Loader = Engine* (*)();

  /// Statically linked engines are available even to callers that create VMs
  /// directly, without importing a file through this provider.
  explicit EngineProvider(Engine& linked) : m_active(&linked) {}

  /// Optional engines are resolved once, including an unsuccessful lookup.
  explicit EngineProvider(Loader loader) : m_loader(loader) {}

  /// Returns the engine if loaded. Polling must never initiate a load.
  Engine* active() const { return m_active.load(std::memory_order_acquire); }

  /// Returns the engine, loading it on first demand. Concurrent imports wait
  /// for the same result. A lookup re-entering from a loader can only use
  /// an already published engine. A nested miss does not consume its lookup.
  Engine* resolve()
  {
    if (!m_loader || detail::loadingScriptEngine)
    {
      return active();
    }
    std::call_once(m_once, [this] {
      detail::ScriptEngineLoadScope scope;
      m_active.store(m_loader(), std::memory_order_release);
    });
    return active();
  }

  /// A lazy provider defers default VM creation until a file needs it.
  bool lazy() const { return m_loader != nullptr; }

private:
  Loader const m_loader = nullptr;
  std::atomic<Engine*> m_active{nullptr};
  std::once_flag m_once;
};
} // namespace rive
