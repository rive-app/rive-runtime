/*
 * Copyright 2026 Rive
 */

#pragma once

#if defined(__EMSCRIPTEN_PTHREADS__)

#include "rive/refcnt.hpp"
#include <GLES3/gl3.h>
#include <deque>
#include <functional>
#include <utility>
#include <emscripten/eventloop.h>
#include <emscripten/html5.h>

namespace rive::cmd
{

// Frames the replay worker submitted that the GPU has yet to run. Replay only
// queues GL commands, so a frame holds its slot until the GPU process has run
// them. Worker only.
class WebGPUFrames : public RefCnt<WebGPUFrames>
{
public:
  // Fences what the worker queued on contextGL and calls done once the GPU
  // has run it. False when there is no fence, so the caller frees the slot
  // itself.
  bool fence(
      EMSCRIPTEN_WEBGL_CONTEXT_HANDLE contextGL,
      std::function<void()> done)
  {
    if (m_fenceTimeouts >= kMaxFenceTimeouts && !probeSignaled(contextGL))
    {
      return false;
    }
    MakeCurrent makeCurrent(contextGL);
    GLsync sync = makeCurrent.ok()
                      ? glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0)
                      : nullptr;
    if (sync == nullptr)
    {
      return false;
    }
    glFlush();
    m_frames.push_back(
        {contextGL, sync, emscripten_get_now(), std::move(done)});
    if (m_frames.size() == 1)
    {
      schedulePoll();
    }
    return true;
  }

  // Frees every slot and the probe now, for a context that is going away.
  void retireAll()
  {
    while (!m_frames.empty())
    {
      MakeCurrent makeCurrent(m_frames.front().contextGL);
      retireFront(makeCurrent.ok());
    }
    if (m_probe != nullptr)
    {
      deleteProbe(MakeCurrent(m_probeContextGL));
    }
  }

private:
  struct Frame
  {
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE contextGL;
    GLsync sync;
    double fenced;
    std::function<void()> done;
  };

  class MakeCurrent
  {
  public:
    MakeCurrent(EMSCRIPTEN_WEBGL_CONTEXT_HANDLE contextGL)
        : m_previous(emscripten_webgl_get_current_context())
    {
      m_ok = contextGL != 0 && (contextGL == m_previous ||
                                emscripten_webgl_make_context_current(
                                    contextGL) == EMSCRIPTEN_RESULT_SUCCESS);
      m_restore = contextGL != m_previous && m_previous != 0;
    }
    // Failing on a destroyed context still unbinds the current one, so
    // restore it either way.
    ~MakeCurrent()
    {
      if (m_restore)
      {
        emscripten_webgl_make_context_current(m_previous);
      }
    }
    bool ok() const { return m_ok; }

  private:
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE m_previous;
    bool m_ok;
    bool m_restore;
  };

  // GL_WAIT_FAILED when the context is lost or gone.
  static GLenum Status(const MakeCurrent& makeCurrent, GLsync sync)
  {
    return makeCurrent.ok() ? glClientWaitSync(sync, 0, 0) : GL_WAIT_FAILED;
  }

  // With fencing off, one fence that holds no slot shows when the GPU
  // signals them again, which turns fencing back on.
  bool probeSignaled(EMSCRIPTEN_WEBGL_CONTEXT_HANDLE contextGL)
  {
    if (m_probe != nullptr)
    {
      MakeCurrent makeCurrent(m_probeContextGL);
      const GLenum status = Status(makeCurrent, m_probe);
      if (status == GL_TIMEOUT_EXPIRED)
      {
        return false;
      }
      deleteProbe(makeCurrent);
      if (status != GL_WAIT_FAILED)
      {
        m_fenceTimeouts = 0;
        return true;
      }
    }
    MakeCurrent makeCurrent(contextGL);
    if (makeCurrent.ok())
    {
      m_probe = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
      m_probeContextGL = contextGL;
      glFlush();
    }
    return false;
  }

  void deleteProbe(const MakeCurrent& makeCurrent)
  {
    if (makeCurrent.ok())
    {
      glDeleteSync(m_probe);
    }
    m_probe = nullptr;
  }

  void schedulePoll()
  {
    ref();
    emscripten_set_timeout(&Poll, 1, this);
  }

  // WebGL2 can only poll a fence, and only sees it signal between tasks.
  static void Poll(void* userData)
  {
    rcp<WebGPUFrames> self(static_cast<WebGPUFrames*>(userData));
    const double now = emscripten_get_now();
    while (!self->m_frames.empty())
    {
      const Frame& front = self->m_frames.front();
      MakeCurrent makeCurrent(front.contextGL);
      // A lost context fails the wait, which retires the frame too.
      const GLenum status = Status(makeCurrent, front.sync);
      if (status == GL_TIMEOUT_EXPIRED)
      {
        // A fence that never signals would hold its slot for good. A slow
        // frame trips this too, so only timeouts in a row turn fencing off.
        if (now - front.fenced > kFenceDeadlineMs)
        {
          ++self->m_fenceTimeouts;
          self->retireAll();
          return;
        }
        self->schedulePoll();
        return;
      }
      if (status != GL_WAIT_FAILED)
      {
        self->m_fenceTimeouts = 0;
      }
      self->retireFront(makeCurrent.ok());
    }
  }

  // With no context the sync died with it.
  void retireFront(bool contextOK)
  {
    Frame frame = std::move(m_frames.front());
    m_frames.pop_front();
    if (contextOK)
    {
      glDeleteSync(frame.sync);
    }
    frame.done();
  }

  static constexpr double kFenceDeadlineMs = 1000;
  static constexpr uint32_t kMaxFenceTimeouts = 3;

  std::deque<Frame> m_frames;
  uint32_t m_fenceTimeouts = 0;
  GLsync m_probe = nullptr;
  EMSCRIPTEN_WEBGL_CONTEXT_HANDLE m_probeContextGL = 0;
};

} // namespace rive::cmd

#endif
