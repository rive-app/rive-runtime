/*
 * Copyright 2026 Rive
 */

#pragma once

#if defined(__EMSCRIPTEN_PTHREADS__)

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <utility>
#include <vector>
#include <emscripten/eventloop.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>
#include <pthread.h>

namespace rive::cmd
{

// Each web host installs its replay worker's message listener here. Runs once
// on the worker, before it hears any message.
void webReplayWorkerListen();

// The one web thread that owns every transferred canvas's GL context and
// replays what the page records for them. Leaky, it lives with the page.
class WebReplayWorker
{
public:
  static WebReplayWorker& Instance()
  {
    static WebReplayWorker* worker = new WebReplayWorker();
    return *worker;
  }

  pthread_t thread() const { return m_thread; }
  bool onWorker() const { return pthread_equal(pthread_self(), m_thread); }
  // Messages carrying canvases and images need the listener installed first.
  bool listening() const { return m_listening.load(std::memory_order_acquire); }

  // Runs on the worker, in the order posted. A job that draws a frame names
  // its canvas, which presents only when the worker returns to its event loop.
  void post(std::function<void()>&& job, uintptr_t canvas = 0)
  {
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      m_jobs.push_back({std::move(job), canvas});
    }
    m_queue.proxyAsync(m_thread, &Drain);
  }
  void postToMain(std::function<void()>&& job)
  {
    m_queue.proxyAsync(emscripten_main_runtime_thread_id(), std::move(job));
  }

private:
  WebReplayWorker()
  {
    pthread_create(&m_thread, nullptr, &WebReplayWorker::Main, this);
  }

  static void* Main(void* arg)
  {
    auto* self = static_cast<WebReplayWorker*>(arg);
    emscripten_set_thread_name(pthread_self(), "rive.deferred.replay");
    webReplayWorkerListen();
    self->m_listening.store(true, std::memory_order_release);
    emscripten_exit_with_live_runtime();
    return nullptr;
  }

  struct Job
  {
    std::function<void()> run;
    uintptr_t canvas;
  };

  static void Drain() { Instance().drain(); }

  static void NextTask(void*)
  {
    WebReplayWorker& self = Instance();
    self.m_drawn.clear();
    self.drain();
  }

  // A second frame for a canvas would replace the first before it is seen,
  // so it and every job behind it wait until the first has presented.
  void drain()
  {
    for (;;)
    {
      Job job;
      {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_jobs.empty() || drew(m_jobs.front().canvas))
        {
          return;
        }
        job = std::move(m_jobs.front());
        m_jobs.pop_front();
      }
      const bool firstDrawn = job.canvas != 0 && m_drawn.empty();
      if (job.canvas != 0)
      {
        m_drawn.push_back(job.canvas);
      }
      job.run();
      // Set after the draw, so it falls behind the canvas's own present.
      if (firstDrawn)
      {
        emscripten_set_timeout(&NextTask, 0, nullptr);
      }
    }
  }

  bool drew(uintptr_t canvas) const
  {
    return canvas != 0 &&
           std::find(m_drawn.begin(), m_drawn.end(), canvas) != m_drawn.end();
  }

  emscripten::ProxyingQueue m_queue;
  std::mutex m_mutex;
  std::deque<Job> m_jobs;
  // Canvases drawn since NextTask last ran. Worker only.
  std::vector<uintptr_t> m_drawn;
  pthread_t m_thread{};
  std::atomic<bool> m_listening{false};
};

} // namespace rive::cmd

#endif
