/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/cmd/canvas_schedule.hpp"
#include "rive/renderer/cmd/deferred_session.hpp"
#include "rive/renderer/cmd/gpu_census.hpp"
#include "rive/renderer/cmd/render_replay.hpp"
#include "rive/renderer/ore/cmd/ore_capture.hpp"
#include "rive/renderer/ore/cmd/ore_replay.hpp"
#ifdef RIVE_SESSION_LAYER_MASK
#include "rive/renderer/ore/layer_mask_compositor.hpp"
#endif
#include "rive/renderer/render_context_impl.hpp"
#include "rive/renderer/render_target.hpp"
#include <algorithm>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

// DeferredReplayer consumes a recorded deferred frame, replaying the 2D and
// Ore streams against real resources through a DeferredFrameSink. Reusing one
// replayer keeps resources resident frame to frame. It makes no thread
// assumptions; the sink is the threading seam.
namespace rive::cmd
{

// Host supplied GPU frame operations, kept behind an interface so the replayer
// stays backend and window agnostic.
class DeferredFrameSink
{
public:
  virtual ~DeferredFrameSink() = default;

  // The real Factory resources replay against.
  virtual Factory* factory() = 0;

  // Defaults to the factory's ore context; hosts whose factory does not own
  // one override it.
  virtual ore::Context* oreContext() { return factory()->ore(); }
  // The ore context the host already has, never made here, which polls
  // builds in frames with no ore.
  virtual ore::Context* existingOreContext() { return nullptr; }

  // Backs canvases at replay. Pure because null drops all canvas content,
  // so only a sink with no device should choose it.
  virtual gpu::RenderContext* renderContext() = 0;

  // Open the screen frame for one render target and return its renderer.
  // A session drives every target its render context owns, so replay asks
  // once per target it recorded for. Left open for the caller to present.
  virtual Renderer* beginScreenFrame(uint64_t target) = 0;

  // Which target claims work no screen segment attributed, such as an Ore
  // only or canvas only frame. A sink serving one texture answers with that
  // texture's target, since target 0 may belong to a different one.
  virtual uint64_t defaultScreenTarget() { return 0; }

  // Bracket the recorded Ore passes with the backend's Ore frame. A frame can
  // hold several, some opening before the screen frame.
  virtual void beginOreFrame() {}
  virtual void endOreFrame() {}
  // Backend state fix up after an Ore frame, such as a GL state invalidate.
  virtual void afterOreFrame() {}
  // False keeps every Ore pass in the screen frame, so canvases sample it a
  // frame late.
  virtual bool canOpenOreFrameEarly() { return true; }

  // The render target Ore's target view wraps this frame, null where the
  // host exposes none to scripts.
  virtual gpu::RenderTarget* targetRenderTarget() { return nullptr; }
  // The render target a numbered output wraps this frame, null where the
  // host has none in that slot.
  virtual gpu::RenderTarget* outputRenderTarget(uint32_t /*slot*/)
  {
    return nullptr;
  }
  // A numbered output the host hands over as a view of the replaying Ore
  // context instead, as it must for one of several layers.
  virtual rcp<ore::TextureView> outputColorView(uint32_t /*slot*/)
  {
    return nullptr;
  }
  // The host's depth image for a numbered output, already a view of the
  // replaying Ore context, null where the output has none.
  virtual rcp<ore::TextureView> outputDepthView(uint32_t /*slot*/)
  {
    return nullptr;
  }
  // Script GPU work drew into the target under Rive's content, so the
  // screen frame loads it rather than clearing. Told before it opens.
  virtual void setTargetPreserved(bool) {}

  // Open the canvas's own frame and return the renderer its draws route
  // into, or null to drop them. endCanvasContent flushes it.
  virtual Renderer* beginCanvasContent(
      gpu::RenderCanvas* /*canvas*/,
      uint32_t /*clearColor*/)
  {
    return nullptr;
  }
  virtual void endCanvasContent() {}

  // The image a paint samples or a GPU view wraps, uploaded where a backend's
  // images upload lazily. Null means not ready this frame.
  virtual RenderImage* prepForeignImage(RenderImage* image) { return image; }
};

// Immutable snapshot of one recorded frame so the producer can record the next
// frame while this one replays on a render thread.
struct DeferredFrame
{
  std::vector<uint8_t> commands, blobs;       // 2D ordered stream
  std::vector<uint8_t> oreCommands, oreBlobs; // Ore ordered stream
  std::vector<rcp<RenderImage>> canvasImages; // unflagged canvas id -> image
  std::unordered_map<RenderHandle, rcp<gpu::RenderCanvas>> contentCanvases;
  // Dropped where the frame is destroyed, which is the replay thread.
  std::vector<RetiredCanvasBacking> retiredCanvasBackings;
  std::vector<rcp<rive::gpu::GPUResource>> oreReals; // unflagged real id
  // Assembled scheduler segments; byte ranges index the streams above.
  std::vector<DeferredSegment> segments;
  std::vector<DeferredOreSegment> oreSegments;
  // The caps the recording answered with, so a replay far from the session
  // can still verify it runs on the device the stream was declared for.
  ore::ReplayCaps oreCaps;
  // The packed size of the target scripts drew into, or 0.
  uint32_t oreTargetSize = 0;
  // A bit per output slot scripts drew into.
  uint32_t outputsDrawn = 0;
  // A lane that draws the outputs was late: show them as they last were.
  bool outputsHeld = false;
  bool replaysOre = false;
  std::shared_ptr<std::atomic<bool>> layerMaskFailed;
  std::shared_ptr<ore::PendingBuilds> pendingBuilds;
  std::shared_ptr<ore::ReplayFailures> replayFailures;
  uint32_t pipelinesMade = 0;
};

// What a frame carries besides its byte streams.
inline void snapshotFrameState(DeferredSession& session, DeferredFrame& f)
{
  f.canvasImages = session.canvases().images();
  f.contentCanvases = session.contentCanvases();
  f.retiredCanvasBackings = session.takeRetiredCanvasBackings();
  f.oreReals = session.oreContext().realResources();
  f.segments = session.schedulerSegments();
  f.oreSegments = session.oreSegments();
  f.oreCaps = session.oreContext().caps();
  f.oreTargetSize = session.oreContext().drawnTargetSize();
  f.outputsDrawn = session.oreContext().drawnOutputs();
  f.outputsHeld = session.outputsHeld();
  f.replaysOre = session.replaysOre();
  f.layerMaskFailed = session.layerMaskFailed();
  f.pendingBuilds = session.oreContext().pendingBuilds();
  f.replayFailures = session.oreContext().replayFailures();
  f.pipelinesMade = f.pendingBuilds->made;
}

inline DeferredFrame snapshotFrame(DeferredSession& session)
{
  // An errored script can leave a canvas range open; close it before the
  // bytes are copied.
  session.closeOpenRange();
  auto copy = [](Span<const uint8_t> s) {
    return std::vector<uint8_t>(s.data(), s.data() + s.size());
  };
  DeferredFrame f;
  f.commands = copy(session.commandBuffer().commandBytes());
  f.blobs = copy(session.commandBuffer().blobBytes());
  f.oreCommands = copy(session.oreContext().stream().commandBytes());
  f.oreBlobs = copy(session.oreContext().stream().blobBytes());
  snapshotFrameState(session, f);
  return f;
}

// Snapshot and clear as one step. A session hands over exactly one frame per
// rendered frame however many targets it drove, so the reset that ends the
// recording window belongs with the capture that reads it, not with any one
// target's flush.
// The bytes move out rather than copy: a frame can carry megabytes of image
// data, and a copy would hold it twice while the consumer decodes it.
inline DeferredFrame takeFrame(DeferredSession& session)
{
  session.closeOpenRange();
  DeferredFrame frame;
  snapshotFrameState(session, frame);
  session.commandBuffer().takeBytes(frame.commands, frame.blobs);
  session.oreContext().takeStreamBytes(frame.oreCommands, frame.oreBlobs);
  session.resetFrame();
  return frame;
}

class DeferredReplayer
{
public:
  // Inline zero copy form: replay straight out of the session. Leaves the
  // screen frame open for the caller to present.
  void replayFrame(DeferredSession& session, DeferredFrameSink& sink)
  {
    m_outputsHeld = session.outputsHeld();
    session.closeOpenRange();
    replay(
        session.commandBuffer().commandBytes(),
        session.commandBuffer().blobBytes(),
        session.oreContext().stream().commandBytes(),
        session.oreContext().stream().blobBytes(),
        [&](RenderHandle id) { return session.canvasImageAt(id); },
        [&](RenderHandle id) { return session.contentCanvasAt(id); },
        session.oreContext().realResources(),
        sink,
        session.schedulerSegments(),
        session.oreSegments(),
        session.oreContext().caps(),
        session.oreContext().drawnTargetSize(),
        session.layerMaskFailed().get(),
        session.oreContext().pendingBuilds().get(),
        session.oreContext().pendingBuilds()->made,
        session.oreContext().replayFailures().get());
  }

  // Snapshot form: replay an owned frame, independent of the session.
  void replayFrame(const DeferredFrame& frame, DeferredFrameSink& sink)
  {
    m_outputsHeld = frame.outputsHeld;
    replay(
        toSpan(frame.commands),
        toSpan(frame.blobs),
        toSpan(frame.oreCommands),
        toSpan(frame.oreBlobs),
        [&](RenderHandle id) -> RenderImage* {
          return id < frame.canvasImages.size() ? frame.canvasImages[id].get()
                                                : nullptr;
        },
        [&](RenderHandle id) -> gpu::RenderCanvas* {
          auto it = frame.contentCanvases.find(id);
          return it == frame.contentCanvases.end() ? nullptr : it->second.get();
        },
        frame.oreReals,
        sink,
        frame.segments,
        frame.oreSegments,
        frame.oreCaps,
        frame.oreTargetSize,
        frame.layerMaskFailed.get(),
        frame.pendingBuilds.get(),
        frame.pipelinesMade,
        frame.replayFailures.get());
  }

  // Drop the resident tables so the next replay recreates everything.
  void reset()
  {
    m_2d = ResourceTable{};
    m_ore = ore::cmd::OreResident{};
    m_oreReplayed = false;
    m_pipelinesSeen = 0;
#ifdef RIVE_SESSION_LAYER_MASK
    m_layerMaskCompositor = nullptr;
#endif
  }

  ResourceTable& table() { return m_2d; }

  // Bind before the first frame: the tap cannot recreate what it never saw
  // made.
  void setOreCaptureTap(ore::cmd::OreCaptureTap* tap) { m_oreCaptureTap = tap; }

  // What the resident tables are holding on the GPU. Walks on demand and
  // costs the record and replay paths nothing, but reads the tables, so the
  // caller owes it a quiescent replayer.
  GpuCensus gpuCensus() const { return takeGpuCensus(m_2d, m_ore); }

private:
  static Span<const uint8_t> toSpan(const std::vector<uint8_t>& v)
  {
    return Span<const uint8_t>(v.data(), v.size());
  }

  template <typename CanvasImageFn, typename ContentCanvasFn>
  void replay(
      Span<const uint8_t> commands,
      Span<const uint8_t> blobs,
      Span<const uint8_t> oreCommands,
      Span<const uint8_t> oreBlobs,
      CanvasImageFn canvasImage,
      ContentCanvasFn contentCanvas,
      const std::vector<rcp<rive::gpu::GPUResource>>& oreReals,
      DeferredFrameSink& sink,
      const std::vector<DeferredSegment>& segments,
      const std::vector<DeferredOreSegment>& oreSegments,
      const ore::ReplayCaps& oreCaps,
      uint32_t oreTargetSize,
      std::atomic<bool>* layerMaskFailed,
      ore::PendingBuilds* pendingBuilds,
      uint32_t pipelinesMade,
      ore::ReplayFailures* replayFailures)
  {
    m_stats = ReplayStats{};
    m_ore.failures = replayFailures;
    // A host submits a frame before it replays the next, which settles what
    // earlier ones read back. Only where Ore has replayed and so exists.
    if (m_oreReplayed)
    {
      ore::Context* ore = sink.existingOreContext();
      if (ore == nullptr)
      {
        ore = sink.oreContext();
      }
      if (ore != nullptr)
      {
        ore->earlierFramesSubmitted();
      }
    }
    m_ore.outputsBegun = 0;
    // Every run holds together: one can sample or draw over what another wrote.
    bool holdPasses = false;
    ore::Context* builds = nullptr;
#ifdef RIVE_DEFERRED_ORE
    ore::Context* realOre = oreCommands.empty() ? nullptr : sink.oreContext();
    builds = realOre != nullptr ? realOre : sink.existingOreContext();
    const bool madePipelines = pipelinesMade != m_pipelinesSeen;
    m_pipelinesSeen = pipelinesMade;
    if (builds != nullptr && builds->neverWaitsOnBuilds())
    {
      const size_t pending = m_ore.pendingPipelines.size();
      if (realOre != nullptr)
      {
        holdPasses = ore::cmd::bindsBuildingPipeline(
            *realOre,
            m_ore,
            oreCommands,
            oreBlobs,
            madePipelines);
      }
      else if (pending != 0 || builds->hasParkedBuilds())
      {
        ore::cmd::pollPendingPipelines(*builds, m_ore);
      }
      // A finished link rebinds programs outside any ore frame.
      if (m_ore.pendingPipelines.size() < pending)
        sink.afterOreFrame();
    }
#endif
    // Load only a target this frame's ore drew, or the screen shows it stale.
    gpu::RenderTarget* target = oreTargetSize != 0 &&
                                        sink.oreContext() != nullptr &&
                                        !holdPasses
                                    ? sink.targetRenderTarget()
                                    : nullptr;
    sink.setTargetPreserved(
        target != nullptr &&
        ore::cmd::packTargetSize(target->width(), target->height()) ==
            oreTargetSize);
    m_2d.clearVersionAliases();
    ReplayHooks hooks;
    hooks.stats = &m_stats;
    hooks.prepImage = [&](RenderImage* image) {
      return sink.prepForeignImage(image);
    };
    // A target's segments replay in separate calls into one renderer.
    std::unordered_map<const Renderer*, uint32_t> openSaves;
    hooks.openSaves = &openSaves;
    // Recording allocates no canvas backing, so every path that resolves
    // one here allocates it on this device first. A sink with no render
    // context leaves it unbacked and drops the content rather than
    // drawing into whatever the producer's texture id happens to name.
    auto resolveCanvas = [&](RenderHandle id) -> gpu::RenderCanvas* {
      gpu::RenderCanvas* canvas = contentCanvas(id);
#ifdef RIVE_CANVAS
      if (canvas != nullptr && !canvas->isBacked())
      {
        if (auto* rc = sink.renderContext())
        {
          rc->impl()->ensureCanvasBacking(canvas);
        }
        else
        {
          RIVE_WARN_THROTTLED(
              "rive deferred: canvas %u has no backing and the sink "
              "returned no renderContext(); its content is "
              "dropped\n",
              id);
        }
      }
#endif
      return canvas;
    };
    // Paint mutations resolve canvas images in the resources pass, ahead of
    // every canvas segment, and the paint keeps the texture it reads then.
    // Back the canvas first, or one sampled on the frame it is first drawn
    // reads as having no image.
    hooks.canvasImage = [&](RenderHandle id) -> RenderImage* {
      resolveCanvas(id);
      return canvasImage(id);
    };
    // A canvas's content may span several ranges; its real frame opens at
    // the first range and flushes once its group ends below.
    Renderer* openContentRenderer = nullptr;
    RenderHandle openContentId = kInvalidRenderHandle;
    hooks.beginCanvasContent = [&](RenderHandle id,
                                   uint32_t clearColor) -> Renderer* {
      if (id == openContentId)
      {
        return openContentRenderer; // later range, frame already open
      }
      gpu::RenderCanvas* canvas = resolveCanvas(id);
      openContentRenderer = canvas != nullptr && canvas->isBacked()
                                ? sink.beginCanvasContent(canvas, clearColor)
                                : nullptr;
      openContentId = id;
      return openContentRenderer;
    };
#ifdef RIVE_SESSION_LAYER_MASK
    hooks.composeLayerMask = [&](const ComposeLayerMaskPOD& c) {
      composeLayerMask(
          sink,
          resolveCanvas(c.content & kCanvasHandleMask),
          resolveCanvas(c.coverage & kCanvasHandleMask),
          resolveCanvas(c.result & kCanvasHandleMask),
          static_cast<LayerMaskMode>(c.mode),
          layerMaskFailed);
    };
#else
    (void)layerMaskFailed;
#endif
    // A stale ore replay marker in the 2D stream replays as a no-op.

    auto subSpan = [](Span<const uint8_t> s, uint32_t begin, uint32_t end) {
      return Span<const uint8_t>(s.data() + begin, end - begin);
    };

    // Ore runs replay in record order, so creates still precede their uses.
    // An early run replays before the screen frame, so it gets no host target.
    auto replayOre = [&](uint32_t begin, uint32_t end, bool early) {
      if (begin >= end)
      {
        return;
      }
#ifdef RIVE_DEFERRED_ORE
      ore::Context* realOre = sink.oreContext();
      if (realOre == nullptr)
      {
        // One shot content like a canvas wrap never re-records, so a
        // skipped stream is permanent loss, never silent.
        m_ore.fail(
            "no GPU context to replay a script's GPU work on, so what it "
            "drew is lost");
        return;
      }
      // A host that declared caps recorded against them; a replay
      // device that disagrees executes a stream recorded for other
      // hardware.
      if (oreCaps.featuresKnown && !oreCaps.matchesReplayDevice(*realOre))
      {
        fprintf(
            stderr,
            "rive deferred: TRIPWIRE replay device disagrees with "
            "the declared ReplayCaps\n");
        assert(false && "replay device does not match declared caps");
      }
      m_oreReplayed = true;
      sink.beginOreFrame();
      realOre->setRenderTarget(early ? nullptr : sink.targetRenderTarget());
      if (!early)
      {
        m_ore.outputTarget = [&sink](uint32_t slot) {
          return sink.outputRenderTarget(slot);
        };
        m_ore.outputDepth = [&sink](uint32_t slot) {
          return sink.outputDepthView(slot);
        };
        m_ore.outputColor = [&sink](uint32_t slot) {
          return sink.outputColorView(slot);
        };
      }
      ore::cmd::replayOreStream(
          *realOre,
          subSpan(oreCommands, begin, end),
          oreBlobs,
          m_ore,
          [&](ore::cmd::ResourceHandle h) -> rive::gpu::GPUResource* {
            ore::cmd::ResourceHandle i = h & ore::cmd::kRealResourceMask;
            return i < oreReals.size() ? oreReals[i].get() : nullptr;
          },
          [&](uint32_t canvasId) -> gpu::RenderCanvas* {
            gpu::RenderCanvas* canvas = resolveCanvas(canvasId);
            return canvas != nullptr && canvas->isBacked() ? canvas : nullptr;
          },
          [&](uint32_t imageId) -> RenderImage* {
            // A flagged id is a foreign image the recorder was handed
            // rather than created, so it lives in the registry, not
            // the 2D mint space. Same convention drawImage uses.
            if (imageId & kCanvasHandleFlag)
            {
              RenderImage* foreign = canvasImage(imageId & kCanvasHandleMask);
              return foreign != nullptr ? sink.prepForeignImage(foreign)
                                        : nullptr;
            }
            // Resident 2D image, created by the hoisted create pass
            // or an earlier frame.
            RenderImage* resident = m_2d.images.get(imageId);
            return resident != nullptr ? sink.prepForeignImage(resident)
                                       : nullptr;
          },
          holdPasses);
      realOre->setRenderTarget(nullptr);
      m_ore.outputTarget = nullptr;
      m_ore.outputDepth = nullptr;
      m_ore.outputColor = nullptr;
      sink.endOreFrame();
      if (!early)
      {
        m_ore.releaseFrameTargets();
      }
      sink.afterOreFrame();
#else
      (void)early;
#endif
    };

    // A paint whose image was still decoding when it was set takes it now
    // if it has landed. Before the resource pass, so a version minted
    // below cannot strand the live paint, which an earlier draw this
    // frame may still pin, without its image. A decode lands between
    // replays, never during one, so nothing is left to retry after.
    retryPendingPaintImages(m_2d, hooks);

    // Creates and mutations replay first over the whole stream in record
    // order; draws pin the version they recorded against, so the segment
    // partition below cannot misorder state or break mint order.
    hooks.filter = ReplayFilter::resources;
    replayRenderCommands(sink.factory(), nullptr, commands, blobs, m_2d, hooks);
    hooks.filter = ReplayFilter::draws;

    // Partition the 2D segments canvas before screen; the backend allows
    // one open frame at a time.
    const std::vector<DeferredSegment> live = liveSegments(segments);
    std::vector<const DeferredSegment*> screenSegments;
    std::unordered_map<uint64_t, std::vector<const DeferredSegment*>>
        canvasRanges;
    for (const DeferredSegment& s : live)
    {
      if (s.target == DeferredSegment::Target::screen)
      {
        screenSegments.push_back(&s);
        continue;
      }
      canvasRanges[s.targetId].push_back(&s);
    }
    // Canvas groups replay in dependency order, so a sampler sees this
    // frame's content regardless of record order. Cycles keep record
    // order on the back edge: previous frame sampling, by contract.
    static const std::vector<DeferredOreSegment> kNoOreSegments;
    const bool oreEarly = !oreSegments.empty() && sink.canOpenOreFrameEarly();
    CanvasSchedule schedule = scheduleCanvases(
        commands,
        live,
        oreEarly ? oreSegments : kNoOreSegments);
    if (schedule.hadCycle)
    {
      RIVE_WARN_THROTTLED("rive deferred: canvas sample cycle, the "
                          "back edge samples the previous frame\n");
    }
    if (schedule.orePinned)
    {
      RIVE_WARN_THROTTLED("rive deferred: a canvas samples ore output "
                          "recorded after a host target pass, so it "
                          "samples the previous frame\n");
    }
    const std::vector<uint64_t>& canvasOrder = schedule.order;
    // The Ore a canvas samples runs ahead of it in its own Ore frame. The
    // rest replays once for the whole session frame, inside the first
    // screen frame opened. A script writes canvases, which reach a target
    // through 2D draws that sample them, and the host's one target view,
    // which lands under every draw. Running it in whichever screen frame
    // opens first therefore orders it ahead of every target's draws
    // without attributing it to any one of them. The decision is owned
    // here, at session frame scope, so per target sinks cannot disagree
    // about whether Ore ran at all.
    bool oreReplayed = false;
    std::unordered_map<uint64_t, Renderer*> openScreens;
    auto openScreenAndOre = [&](uint64_t target) -> Renderer* {
      auto entry = openScreens.try_emplace(target, nullptr);
      if (entry.second)
      {
        entry.first->second = sink.beginScreenFrame(target);
      }
      // Ore commands may depend on this frame's screen command buffer.
      // Never consume them when the host failed to open that screen.
      if (entry.first->second != nullptr && !oreReplayed)
      {
        replayOre(
            schedule.lateOreBegin,
            static_cast<uint32_t>(oreCommands.size()),
            false);
        oreReplayed = true;
      }
      return entry.first->second;
    };
    size_t nextOreRun = 0;
    for (size_t i = 0; i <= canvasOrder.size(); i++)
    {
      for (; nextOreRun < schedule.earlyOre.size() &&
             schedule.earlyOre[nextOreRun].before == i;
           nextOreRun++)
      {
        const CanvasSchedule::OreRun& run = schedule.earlyOre[nextOreRun];
        replayOre(run.begin, run.end, true);
      }
      if (i == canvasOrder.size())
      {
        break;
      }
      const uint64_t canvasId = canvasOrder[i];
      for (const DeferredSegment* seg : canvasRanges[canvasId])
      {
        replayRenderCommands(
            sink.factory(),
            nullptr,
            subSpan(commands, seg->begin, seg->end),
            blobs,
            m_2d,
            hooks);
      }
      if (openContentRenderer != nullptr)
      {
        sink.endCanvasContent(); // flush once per canvas
        // The next canvas's renderer can take its address.
        openSaves.erase(openContentRenderer);
      }
      openContentRenderer = nullptr;
      openContentId = kInvalidRenderHandle;
    }
    for (const DeferredSegment* seg : screenSegments)
    {
      // Target's frame open, Ore inside the first of them, then draw.
      Renderer* screen = openScreenAndOre(seg->targetId);
      replayRenderCommands(
          sink.factory(),
          screen,
          subSpan(commands, seg->begin, seg->end),
          blobs,
          m_2d,
          hooks);
    }
    // Work no screen segment claimed still falls to the default target:
    // ore has nowhere else to run, and a canvas only frame still owes the
    // host the screen frame its clear and present live in.
    if (openScreens.empty())
    {
      const bool lateOre = oreCommands.size() > schedule.lateOreBegin;
      if (lateOre || !canvasRanges.empty())
      {
        openScreenAndOre(sink.defaultScreenTarget());
      }
    }
    // Destroys replay last so a destroy recorded in a screen gap cannot
    // free a resource a reordered canvas segment still draws.
    hooks.filter = ReplayFilter::destroys;
    replayRenderCommands(sink.factory(), nullptr, commands, blobs, m_2d, hooks);
#ifdef RIVE_DEFERRED_ORE
    if (m_oreCaptureTap != nullptr)
    {
      // Last, so a canvas the frame made has its backing and its size.
      m_oreCaptureTap->onFrame(
          oreCommands,
          oreBlobs,
          [&](const ore::cmd::WrapCanvasViewPOD& wrap,
              uint32_t& width,
              uint32_t& height) {
            if (wrap.mode ==
                static_cast<uint32_t>(ore::cmd::WrapCanvasViewMode::imageView))
            {
              RenderImage* image = (wrap.canvasId & kCanvasHandleFlag)
                                       ? canvasImage(
                                             wrap.canvasId & kCanvasHandleMask)
                                       : m_2d.images.get(wrap.canvasId);
              if (image == nullptr)
              {
                return false;
              }
              width = image->width();
              height = image->height();
              return true;
            }
            gpu::RenderCanvas* canvas = contentCanvas(wrap.canvasId);
            if (canvas == nullptr)
            {
              return false;
            }
            width = canvas->width();
            height = canvas->height();
            return true;
          },
          builds != nullptr ? builds->shaderTarget() : oreCaps.shaderTarget);
    }
#endif
    if (pendingBuilds != nullptr)
    {
      pendingBuilds->owed.store(holdPasses, std::memory_order_relaxed);
      pendingBuilds->parked.store(
          builds != nullptr && builds->hasParkedBuilds(),
          std::memory_order_relaxed);
      pendingBuilds->resolved.store(
          pipelinesMade - static_cast<uint32_t>(m_ore.pendingPipelines.size()),
          std::memory_order_release);
    }
  }

public:
  // Replays DeferredSession::takePendingDestroys bytes outside any frame.
  // Destroys touch neither factory nor renderer, so no sink is needed. Runs
  // wherever this replayer's frames do, the tables stay single threaded.
  void replayDestroys(
      Span<const uint8_t> commands,
      Span<const uint8_t> oreCommands)
  {
    ReplayHooks hooks;
    hooks.filter = ReplayFilter::destroys;
    replayRenderCommands(
        nullptr,
        nullptr,
        commands,
        Span<const uint8_t>(),
        m_2d,
        hooks);
    if (m_oreCaptureTap != nullptr)
    {
      m_oreCaptureTap->onDestroys(oreCommands);
    }
    ore::cmd::OreCommandReader reader(oreCommands, Span<const uint8_t>());
    ore::cmd::CommandType type;
    while (reader.next(type))
    {
      if (type != ore::cmd::CommandType::destroyResource)
      {
        // Only destroys were drained; anything else would desync.
        assert(false);
        break;
      }
      auto pod = reader.read<ore::cmd::DestroyResourcePOD>();
      m_ore.destroy(pod.handle, pod.generation);
    }
  }

private:
#ifdef RIVE_SESSION_LAYER_MASK
  // A failed composite clears the result, so the layer draws empty, not stale.
  void composeLayerMask(
      DeferredFrameSink& sink,
      gpu::RenderCanvas* content,
      gpu::RenderCanvas* coverage,
      gpu::RenderCanvas* result,
      LayerMaskMode mode,
      std::atomic<bool>* failed)
  {
    if (result == nullptr || !result->isBacked())
    {
      return;
    }
    ore::Context* ore = sink.oreContext();
    bool composed = false;
    if (ore != nullptr && content != nullptr && coverage != nullptr &&
        sink.canOpenOreFrameEarly())
    {
      if (m_layerMaskCompositor == nullptr)
      {
        m_layerMaskCompositor = std::make_unique<ore::LayerMaskCompositor>();
      }
      sink.beginOreFrame();
      ore->setRenderTarget(nullptr);
      composed = m_layerMaskCompositor
                     ->compose(*ore, content, coverage, result, mode);
      sink.endOreFrame();
      sink.afterOreFrame();
      if (failed != nullptr && m_layerMaskCompositor->failed())
      {
        failed->store(true, std::memory_order_relaxed);
      }
    }
    if (composed)
    {
      return;
    }
    RIVE_WARN_THROTTLED("rive deferred: a layer mask could not composite, "
                        "so its layer draws empty\n");
    if (sink.beginCanvasContent(result, 0) != nullptr)
    {
      sink.endCanvasContent();
    }
  }
  std::unique_ptr<ore::LayerMaskCompositor> m_layerMaskCompositor;
#endif

  ResourceTable m_2d;          // resident 2D resources
  ore::cmd::OreResident m_ore; // resident Ore resources
  bool m_outputsHeld = false;
  bool m_oreReplayed = false;
  ore::cmd::OreCaptureTap* m_oreCaptureTap = nullptr;
  ReplayStats m_stats;
  // The session's make count at the last replay.
  uint32_t m_pipelinesSeen = 0;

public:
  // Draws dropped in the last replayFrame. Nonzero means mixed factory
  // recording or a replay bug the host should surface.
  uint32_t droppedDraws() const { return m_stats.droppedDraws; }
  // A bit per output slot a pass of the last replayed frame began on. A
  // frame's outputsDrawn says what was recorded, and a pass held for a
  // pipeline or an image the host could not give leaves its bit unset here.
  uint32_t replayedOutputs() const { return m_ore.outputsBegun; }
  // Whether the frame last replayed asked for its outputs to be shown as
  // they last were.
  bool outputsHeld() const { return m_outputsHeld; }
};

} // namespace rive::cmd
