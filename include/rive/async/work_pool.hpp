/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/async/work_task.hpp"
#include "rive/refcnt.hpp"
#include <atomic>
#include <deque>
#include <cstdint>

#ifdef WITH_RIVE_THREADING
#include <thread>
#include <mutex>
#include <condition_variable>
#include <vector>
#include <unordered_map>
#endif

namespace rive
{

/// A pool that executes WorkTasks.
///
/// WITH_RIVE_THREADING: spawns worker threads; submit() queues work;
/// pollCompletedWork() delivers callbacks on the main thread.
/// No build enables it yet; before one does, read the delivery note in the
/// threaded pollCompletedWork and fix the tests that assume a synchronous pool.
///
/// Without threading: submit() just enqueues; pollCompletedWork() dequeues,
/// calls execute() synchronously, then delivers callbacks — all on the main
/// thread.
class WorkPool : public RefCnt<WorkPool>
{
public:
  WorkPool();
  ~WorkPool();

  /// Submit a task for execution.  Returns a nonzero handle on success.
  uint64_t submit(rcp<WorkTask> task);

  /// Process up to maxCallbacks completed tasks on the main thread.
  /// Returns the number of tasks processed.
  uint32_t pollCompletedWork(uint32_t maxCallbacks = 16);

  /// Returns true if any tasks are queued, running, or
  /// completed-but-unpolled.
  bool hasPendingWork() const;

  /// hasPendingWork() for one owner's tasks: true until each one ownerId
  /// submitted has been delivered by pollCompletedWork().
  bool hasPendingWorkForOwner(uint64_t ownerId) const;

  /// Cancel all tasks belonging to the given owner.
  void cancelAllForOwner(uint64_t ownerId);

  /// Generate a unique owner ID for task tracking.
  static uint64_t nextOwnerId();

private:
  std::deque<rcp<WorkTask>> m_workQueue;

#ifdef WITH_RIVE_THREADING
  std::deque<rcp<WorkTask>> m_completedQueue;
  std::vector<std::thread> m_threads;
  std::mutex m_queueMutex;
  std::mutex m_completedMutex;
  std::condition_variable m_haveWork;
  // Maps ownerId → cancel generation. A task is owner-cancelled only if
  // its submit generation is less than the owner's cancel generation.
  std::unordered_map<uint64_t, uint64_t> m_cancelledOwners;
  // Submitted but not yet delivered, per owner (entries erased at zero), so
  // hasPendingWorkForOwner() sees tasks running on a worker too.
  std::unordered_map<uint64_t, uint32_t> m_undeliveredByOwner;
  std::atomic<int> m_inFlightCount{0};
  uint64_t m_cancelGeneration = 0;
  bool m_shutdown = false;

  void workerLoop();
#endif

  uint64_t m_nextHandle = 1;
  static std::atomic<uint64_t> s_nextOwnerId;
};

/// Returns the process-global WorkPool singleton. Creates it on first call.
rcp<WorkPool>& getGlobalWorkPool();

/// Returns the global WorkPool if it has been created, or an empty rcp if not.
rcp<WorkPool>& getGlobalWorkPoolIfExists();

/// Gives the calling thread a WorkPool of its own, which the two calls above
/// answer with on that thread from then on. For a thread that runs scripts
/// beside another that does: a poll runs the tasks it finds and their
/// callbacks, so on one shared pool either thread would run the other's.
void rive_useThreadWorkPool();

/// Delivers up to maxCallbacks async results, which it counts, then lane work.
/// Hosts that run scripts without advancing an artboard call it each frame.
uint32_t rive_pollAsyncWork(uint32_t maxCallbacks = 32);

/// True while any async result rive_pollAsyncWork() would deliver is pending.
bool rive_hasPendingAsyncWork();

} // namespace rive
