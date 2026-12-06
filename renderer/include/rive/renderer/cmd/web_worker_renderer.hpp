/*
 * Copyright 2026 Rive
 */

#pragma once

#if defined(__EMSCRIPTEN_PTHREADS__)

#include "rive/renderer.hpp"
#include "rive/renderer/cmd/deferred_host.hpp"
#include "rive/renderer/cmd/deferred_replayer.hpp"
#include "rive/renderer/cmd/web_replay_worker.hpp"
#include <memory>
#include <optional>
#include <utility>

namespace rive::cmd
{

// Records on the page for a canvas the replay worker draws, so a frame's
// advance and recording overlap the previous frame's replay. Draws go to the
// session's recorder while a frame is open and are dropped otherwise.
//
// Surface is the backend's worker canvas. The page reads its lost(), state(),
// caps(), renderContext(), canInkbleed(), framesInFlight() and generation(),
// and counts frames with noteFrameQueued(); the worker runs its claim(),
// replay(), release() and setInkbleed(). Surface::pageCaps() is the
// worker's caps measured once per page, or null when there are none, and
// Surface::screenTarget() the canvas target scripts may draw into (zero
// width keeps it hidden). Session is the backend's deferred session.
template <class Surface, class Session>
class WebWorkerRenderer : public Renderer, public DeferredSessionAttachment
{
public:
  // The frame the GPU is drawing and the next. A third draws no more frames
  // once the GPU is behind, and holds up the page's own.
  static constexpr uint32_t kMaxFramesInFlight = 2;

  WebWorkerRenderer(rcp<Surface> surface, int width, int height, bool inkbleed)
      : m_surface(std::move(surface))
      , m_owner(++s_owners)
      , m_generation(m_surface->generation())
      , m_width(width)
      , m_height(height)
      , m_inkbleed(inkbleed)
  {
    WebReplayWorker::Instance().post(
        [surface = m_surface, owner = m_owner] { surface->claim(owner); });
  }

  ~WebWorkerRenderer() override { detachSession(); }

  // A reference for whoever holds the surface past this renderer: the
  // canvas, and the message that carries it to the worker.
  uintptr_t surfaceRef()
  {
    m_surface->ref();
    return reinterpret_cast<uintptr_t>(m_surface.get());
  }

  bool acceptsFrame() const
  {
    switch (m_surface->state())
    {
      case Surface::State::pending:
        return false;
      case Surface::State::ready:
        return m_surface->framesInFlight() < kMaxFramesInFlight;
      case Surface::State::failed:
        // Nothing will replay, so holding the page back gains nothing.
        return true;
    }
    return true;
  }

  bool contextRestored() const
  {
    return m_surface->generation() != m_generation;
  }

  uint32_t pendingShaderBuilds() const
  {
    return canReplay() ? m_session->pendingShaderBuilds() : 0;
  }
  bool needsFrames() const { return canReplay() && m_session->needsFrames(); }

  void resize(int width, int height)
  {
    m_width = width;
    m_height = height;
  }

  bool setInkbleed(bool enabled)
  {
    m_inkbleed = enabled;
    // Until the worker makes the context, the attributes asked for answer.
    return !enabled || m_surface->state() != Surface::State::ready ||
           m_surface->canInkbleed();
  }

  // "clear()" is our hook for the beginning of a frame.
  void clear()
  {
    m_target = nullptr;
    if (m_session == nullptr || !bindReplayDevice())
    {
      return;
    }
    sendInkbleed();
    m_host.beginRecord(
        /*clear=*/true,
        /*color=*/0,
        Surface::screenTarget(m_width, m_height));
    m_session->beginTargetFrame(m_screenTarget);
    m_target = m_host.screenRenderer();
  }

  void flush()
  {
    if (m_target == nullptr)
    {
      return;
    }
    m_target = nullptr;
    if (!m_session->endTargetFrame(m_screenTarget) ||
        !m_session->recordedThisFrame())
    {
      return;
    }
    const bool replayOre = m_host.replayOre();
    auto frame = std::make_shared<DeferredFrame>(takeFrame(*m_session));
    m_surface->noteFrameQueued();
    WebReplayWorker::Instance().post(
        [surface = m_surface,
         frame = std::move(frame),
         owner = m_owner,
         generation = m_generation,
         target = m_screenTarget,
         width = m_width,
         height = m_height,
         clear = m_host.doClear(),
         color = m_host.clearColor(),
         replayOre]() mutable {
          surface->replay(
              std::move(frame),
              owner,
              generation,
              target,
              width,
              height,
              clear,
              color,
              replayOre);
        },
        reinterpret_cast<uintptr_t>(m_surface.get()));
  }

  // Same contract as the page renderers' attachSession.
  bool attachSession(Session* session)
  {
    if (session == nullptr)
    {
      return false;
    }
    if (m_session == session)
    {
      return true;
    }
    if (m_session != nullptr || session->everBound())
    {
      return false;
    }
    session->claim();
    session->attach(this);
    m_screenTarget = session->acquireScreenTarget();
    m_host.bindSession(session, m_screenTarget);
    m_session = session;
    m_deviceBound = false;
    // Scripts init before the surface is ready, so they answer from the
    // caps the page awaited once.
    if (const ore::ReplayCaps* pageCaps = Surface::pageCaps())
    {
      bindCapsIfUnknown(*pageCaps);
    }
    bindReplayDevice();
    return true;
  }

  void detachSession()
  {
    if (m_session == nullptr)
    {
      return;
    }
    DeferredSession* session = m_session;
    session->detach(this);
    session->discardTargetFrame(m_screenTarget);
    auto leftover = std::make_shared<DeferredFrame>(takeFrame(*session));
    session->releaseScreenTarget(m_screenTarget);
    // The worker frees this context once we let go of the session.
    session->bindRenderContext(nullptr);
    forgetSession();
    releaseOnWorker(std::move(leftover));
  }

  bool deferredActive() const { return m_session != nullptr; }

  // Called from inside ~DeferredSession, whose members are still alive.
  void deferredSessionDestroyed() override
  {
    auto leftover = std::make_shared<DeferredFrame>(takeFrame(*m_session));
    forgetSession();
    releaseOnWorker(std::move(leftover));
  }

  void save() override
  {
    if (m_target != nullptr)
    {
      m_target->save();
    }
  }
  void restore() override
  {
    if (m_target != nullptr)
    {
      m_target->restore();
    }
  }
  void transform(const Mat2D& matrix) override
  {
    if (m_target != nullptr)
    {
      m_target->transform(matrix);
    }
  }
  void drawPath(RenderPath* path, RenderPaint* paint) override
  {
    if (m_target != nullptr)
    {
      m_target->drawPath(path, paint);
    }
  }
  void clipPath(RenderPath* path) override
  {
    if (m_target != nullptr)
    {
      m_target->clipPath(path);
    }
  }
  void clipStroke(RenderPath* path, const StrokeParams& params) override
  {
    if (m_target != nullptr)
    {
      m_target->clipStroke(path, params);
    }
  }
  void drawImage(
      const RenderImage* image,
      ImageSampler sampler,
      BlendMode blendMode,
      float opacity) override
  {
    if (m_target != nullptr)
    {
      m_target->drawImage(image, sampler, blendMode, opacity);
    }
  }
  void drawImage(
      const RenderImage* image,
      ImageSampler sampler,
      BlendMode blendMode,
      float opacity,
      float additiveness) override
  {
    if (m_target != nullptr)
    {
      m_target->drawImage(image, sampler, blendMode, opacity, additiveness);
    }
  }
  void drawImageMesh(
      const RenderImage* image,
      ImageSampler sampler,
      rcp<RenderBuffer> vertices_f32,
      rcp<RenderBuffer> uvCoords_f32,
      rcp<RenderBuffer> indices_u16,
      uint32_t vertexCount,
      uint32_t indexCount,
      BlendMode blendMode,
      float opacity) override
  {
    if (m_target != nullptr)
    {
      m_target->drawImageMesh(
          image,
          sampler,
          std::move(vertices_f32),
          std::move(uvCoords_f32),
          std::move(indices_u16),
          vertexCount,
          indexCount,
          blendMode,
          opacity);
    }
  }
  void drawImageMesh(
      const RenderImage* image,
      ImageSampler sampler,
      rcp<RenderBuffer> vertices_f32,
      rcp<RenderBuffer> uvCoords_f32,
      rcp<RenderBuffer> indices_u16,
      uint32_t vertexCount,
      uint32_t indexCount,
      BlendMode blendMode,
      float opacity,
      float additiveness) override
  {
    if (m_target != nullptr)
    {
      m_target->drawImageMesh(
          image,
          sampler,
          std::move(vertices_f32),
          std::move(uvCoords_f32),
          std::move(indices_u16),
          vertexCount,
          indexCount,
          blendMode,
          opacity,
          additiveness);
    }
  }
  void drawImageMeshInstanced(
      const RenderImage* image,
      ImageSampler sampler,
      rcp<RenderBuffer> vertices_f32,
      rcp<RenderBuffer> uvCoords_f32,
      rcp<RenderBuffer> indices_u16,
      uint32_t vertexCount,
      uint32_t indexCount,
      rcp<ImageMeshInstances> instances) override
  {
    if (m_target != nullptr)
    {
      m_target->drawImageMeshInstanced(
          image,
          sampler,
          std::move(vertices_f32),
          std::move(uvCoords_f32),
          std::move(indices_u16),
          vertexCount,
          indexCount,
          std::move(instances));
    }
  }
  void modulateOpacity(float opacity) override
  {
    if (m_target != nullptr)
    {
      m_target->modulateOpacity(opacity);
    }
  }
  void modulateColor(ColorInt color, bool replace) override
  {
    if (m_target != nullptr)
    {
      m_target->modulateColor(color, replace);
    }
  }
  bool currentTransform(Mat2D* out) const override
  {
    return m_target != nullptr && m_target->currentTransform(out);
  }
  bool currentModulatedOpacity(float* out) const override
  {
    return m_target != nullptr && m_target->currentModulatedOpacity(out);
  }

private:
  bool canReplay() const
  {
    return m_session != nullptr &&
           m_surface->state() != Surface::State::failed && !m_surface->lost() &&
           !contextRestored();
  }

  // The handshake: the worker's context answers the replay caps, so the
  // page never touches the device it records for.
  bool bindReplayDevice()
  {
    if (m_surface->state() != Surface::State::ready)
    {
      return false;
    }
    if (!m_deviceBound)
    {
      // Caps scripts already recorded against stay, so replay checks
      // them against this device.
      bindCapsIfUnknown(m_surface->caps());
      m_session->bindRenderContext(m_surface->renderContext());
      m_deviceBound = true;
    }
    return true;
  }

  void bindCapsIfUnknown(const ore::ReplayCaps& caps)
  {
    if (!m_session->oreContext().caps().featuresKnown)
    {
      m_session->bindReplayCaps(caps);
    }
  }

  // Queued ahead of the frame it applies to. The first frame sends it, since
  // an earlier renderer may have left the surface otherwise.
  void sendInkbleed()
  {
    if (m_sentInkbleed != m_inkbleed)
    {
      m_sentInkbleed = m_inkbleed;
      WebReplayWorker::Instance().post(
          [surface = m_surface, enabled = m_inkbleed] {
            surface->setInkbleed(enabled);
          });
    }
  }

  void forgetSession()
  {
    m_session = nullptr;
    m_target = nullptr;
    m_screenTarget = 0;
    m_host.bindSession(nullptr);
  }

  // Queued behind every frame that may still reference those resources.
  void releaseOnWorker(std::shared_ptr<DeferredFrame> leftover)
  {
    WebReplayWorker::Instance().post(
        [surface = m_surface,
         owner = m_owner,
         leftover = std::move(leftover)]() mutable {
          surface->release(owner, std::move(leftover));
        });
  }

  // Page only.
  static inline uint32_t s_owners = 0;
  const rcp<Surface> m_surface;
  const uint32_t m_owner;
  const uint32_t m_generation;
  DeferredSession* m_session = nullptr;
  DeferredInlineHost m_host;
  uint64_t m_screenTarget = 0;
  Renderer* m_target = nullptr;
  bool m_deviceBound = false;
  int m_width;
  int m_height;
  bool m_inkbleed;
  std::optional<bool> m_sentInkbleed;
};

} // namespace rive::cmd

#endif
