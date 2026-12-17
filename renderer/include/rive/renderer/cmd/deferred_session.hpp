/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/cmd/deferred_canvas.hpp"
#include "rive/renderer/cmd/foreign_image_registry.hpp"
#include "rive/xr/xr_host.hpp"
#include "rive/renderer/cmd/deferred_canvas_host.hpp"
#include "rive/renderer/cmd/deferred_render_factory.hpp"
#include "rive/renderer/cmd/render_replay.hpp"
#include "rive/renderer/ore/cmd/ore_deferred_context.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/render_context.hpp"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// DeferredSession owns a deferred frame: the 2D stream (it is a
// DeferredFactory), the Ore context, and the shared canvas registry.
// Everything records into one ordered 2D stream, so a single replay pass is
// byte identical by construction with no command reordering.

// Only scripts and canvas hosts record ore commands; without either, or with no
// ore backend to replay on, an always empty stand in records instead.
#if !defined(RIVE_DEFERRED_NO_ORE) &&                                          \
    (defined(WITH_RIVE_SCRIPTING) || defined(RIVE_ORE) ||                      \
     defined(RIVE_CANVAS))
#define RIVE_DEFERRED_ORE
#endif

// The layer mask compositor only builds with RIVE_CANVAS.
#if defined(RIVE_DEFERRED_ORE) && defined(RIVE_CANVAS)
#define RIVE_SESSION_LAYER_MASK
#endif

namespace rive::cmd
{

#ifndef RIVE_DEFERRED_ORE
class NoOreRecorder
{
public:
  explicit NoOreRecorder(const ore::ReplayCaps& caps) : m_caps(caps) {}
  void bindCaps(const ore::ReplayCaps& caps) { m_caps = caps; }
  const ore::ReplayCaps& caps() const { return m_caps; }
  const ore::cmd::OreCommandBuffer& stream() const { return m_stream; }
  void takeStreamBytes(
      std::vector<uint8_t>& commands,
      std::vector<uint8_t>& blobs)
  {
    m_stream.takeBytes(commands, blobs);
  }
  const std::vector<rcp<gpu::GPUResource>>& realResources() const
  {
    return m_realResources;
  }
  uint32_t drawnTargetSize() const { return 0; }
  uint32_t drawnOutputs() const { return 0; }
  void setTarget(const ore::Context::TargetDesc&) {}
  void setOutputs(Span<const ore::Context::OutputDesc>) {}
  void drainPendingDestroys() {}
  void finishOpenPassesFrom(uint64_t) {}
  void resetFrame() {}
  const std::shared_ptr<ore::PendingBuilds>& pendingBuilds() const
  {
    return m_pendingBuilds;
  }
  const std::shared_ptr<ore::ReplayFailures>& replayFailures() const
  {
    return m_replayFailures;
  }
  void onReplayFailure(std::function<void(const std::string&)>) {}
  void reportReplayFailures() {}

private:
  ore::ReplayCaps m_caps;
  ore::cmd::OreCommandBuffer m_stream;
  std::vector<rcp<gpu::GPUResource>> m_realResources;
  std::shared_ptr<ore::PendingBuilds>
      m_pendingBuilds = std::make_shared<ore::PendingBuilds>();
  std::shared_ptr<ore::ReplayFailures>
      m_replayFailures = std::make_shared<ore::ReplayFailures>();
};
#endif

// One scheduler segment: a canvas or screen run plus the byte range
// [begin, end) in the 2D stream. Replay runs each canvas's live segments
// before any screen segment.
struct DeferredSegment
{
  enum class Target : uint8_t
  {
    canvas, // offscreen, runs first
    screen, // main target, runs last
  };
  Target target;
  // Canvas id for a canvas run, screen target id for a screen one. A session
  // serves several screen targets, so a screen run names the one it feeds.
  uint64_t targetId;
  uint32_t begin;
  uint32_t end;
  // Opened by beginCanvasContent. Replay keeps a canvas's last frame only.
  bool startsFrame = false;
};

// A run of Ore passes, closed once none is open, with the canvases it samples
// and writes, so replay can move it ahead of a canvas that samples its output.
struct DeferredOreSegment
{
  uint32_t begin;
  uint32_t end;
  // The 2D stream size when it closed, which ranks it against canvases no
  // edge orders.
  uint32_t recordPos;
  std::vector<uint64_t> reads;
  std::vector<uint64_t> writes;
  // Touches the host target, which only exists inside the screen frame.
  bool pinned = false;
};

// A host that keeps a raw session pointer across frames. The session tells it
// when it dies, so the pointer never outlives what it names.
class DeferredSessionAttachment
{
public:
  virtual ~DeferredSessionAttachment() = default;
  virtual void deferredSessionDestroyed() = 0;
};

class DeferredSession : public DeferredFactory,
                        public DeferredCanvasHost,
                        public DeferredRouteHost
{
public:
  // Capability only construction: recording holds no device, so a host can
  // record on a thread or process the real context never visits. Web has no
  // caps at creation and late binds them via bindReplayCaps.
  explicit DeferredSession(const ore::ReplayCaps& caps) : m_ore(caps)
  {
    wireOreCanvases();
  }
  ~DeferredSession()
  {
    // Moved out so a host that detaches on the notice cannot edit the
    // list under the walk.
    auto attachments = std::move(m_attachments);
    for (auto* attachment : attachments)
    {
      attachment->deferredSessionDestroyed();
    }
    // Canvases outliving the session let their backing go on their own.
    m_canvasRetirer->close();
  }

  // ---- Attachments ----
  // A host registers so teardown reaches its raw pointer; one that dies
  // first detaches.
  void attach(DeferredSessionAttachment* attachment)
  {
    if (std::find(m_attachments.begin(), m_attachments.end(), attachment) ==
        m_attachments.end())
    {
      m_attachments.push_back(attachment);
    }
  }
  void detach(DeferredSessionAttachment* attachment)
  {
    auto it = std::find(m_attachments.begin(), m_attachments.end(), attachment);
    if (it != m_attachments.end())
    {
      m_attachments.erase(it);
    }
  }
  size_t attachmentCount() const { return m_attachments.size(); }

#ifdef RIVE_DEFERRED_ORE
  using OreRecorder = ore::cmd::DeferredOreContext;
#else
  using OreRecorder = NoOreRecorder;
#endif
  OreRecorder& oreContext() { return m_ore; }
  DeferredRouteHost* routeHost() override { return this; }
  void bindReplayCaps(const ore::ReplayCaps& caps)
  {
    m_ore.bindCaps(caps);
    // The failure belonged to the previous replay device.
    m_layerMaskFailed->store(false, std::memory_order_relaxed);
  }

  // Cross session image sharing lives here, not in an id space: the
  // registry carries a real rcp<RenderImage> through the frame snapshot, so
  // any number of sessions can name the same image without a shared table
  // to resolve it against, and re-registering per frame keeps the retained
  // set bounded. Everything else a render context decodes is already shared
  // because one session records it all.
  ForeignImageRegistry& canvases() { return m_canvases; }

#ifdef RIVE_DEFERRED_ORE
  // Hosts that import through this session get the recording ore context
  // automatically.
  rive::ore::Context* ore() override { return &m_ore; }
#endif

  // The context this session records for. Scripts imported through the
  // session talk to it directly for GPU state while their canvas work
  // records, so it has to be the real thing, not the session. Web has none
  // while the file imports, so the host binds the attaching texture's one
  // here alongside bindRealOre and a script that deferred its canvas backing
  // reads it again when the real size arrives.
  void bindRenderContext(gpu::RenderContext* renderContext)
  {
    m_renderContext = renderContext;
#if defined(RIVE_DEFERRED_ORE) && defined(RIVE_CANVAS)
    // Its scripts hear of a loss noted on the device they record for.
    m_ore.deviceLoss()->follow(
        renderContext != nullptr ? renderContext->deviceLoss() : nullptr);
#endif
  }
  Factory* renderContext() override { return m_renderContext; }

  // A lane binds no device: its host replays what it records, and says
  // what of its offscreen work that device draws.
  void replaysOnHost(bool canvases, bool layerMasks)
  {
    m_hostCanvases = canvases;
    m_hostLayerMasks = layerMasks;
  }

  // Masks composite in Ore with our embedded shaders, so the bound replay
  // device has to run them.
  bool supportsLayerMask() const override
  {
#ifdef RIVE_SESSION_LAYER_MASK
    if (m_renderContext == nullptr)
    {
      return m_hostLayerMasks;
    }
    const ore::ReplayCaps& caps = m_ore.caps();
    return caps.featuresKnown && caps.embeddedShaders &&
           !m_layerMaskFailed->load(std::memory_order_relaxed);
#else
    return false;
#endif
  }
#ifdef RIVE_SESSION_LAYER_MASK
  // Recorded as the result canvas's frame, not as Ore, so it runs after
  // content and coverage and before any sampler even when a script pins Ore.
  bool composeLayerMask(
      gpu::RenderCanvas* content,
      gpu::RenderCanvas* coverage,
      gpu::RenderCanvas* result,
      LayerMaskMode mode) override
  {
    const RenderHandle contentId = canvasIdOf(content->renderImage());
    const RenderHandle coverageId = canvasIdOf(coverage->renderImage());
    const RenderHandle resultId = canvasIdOf(result->renderImage());
    m_contentCanvases[resultId] = ref_rcp(result);
    closeActiveRange();
    m_activeRouted = false;
    const uint32_t begin = streamSize();
    for (RenderHandle id : {contentId, coverageId})
    {
      commandBuffer().append(
          static_cast<uint8_t>(RenderCmd::canvasSample),
          ResIdPOD{id | kCanvasHandleFlag});
    }
    commandBuffer().append(
        static_cast<uint8_t>(RenderCmd::composeLayerMask),
        ComposeLayerMaskPOD{
            contentId | kCanvasHandleFlag,
            coverageId | kCanvasHandleFlag,
            resultId | kCanvasHandleFlag,
            static_cast<uint32_t>(mode)});
    m_segments.push_back(
        {DeferredSegment::Target::canvas, resultId, begin, streamSize(), true});
    resumeInterruptedRange();
    m_composedLayerMask = true;
    return true;
  }
#endif
  cmd::DeferredCanvasHost* deferredCanvasHost() override { return this; }

  // Set before a file imports, since its scripts ask in init. The host
  // outlives the session.
  void setXRHost(XRHost* host) { m_xrHost = host; }
  XRHost* xrHost() override { return m_xrHost; }

  // Recording: the stream only names the canvas, and whoever replays
  // resolves it against its own device.
  rcp<RenderImage> contentCanvasImage(gpu::RenderCanvas* canvas) override
  {
    return canvas != nullptr ? ref_rcp<RenderImage>(canvas->renderImage())
                             : nullptr;
  }

  // The canvas needs no pixels here; whoever replays allocates them on the
  // context it replays against, so this only mints the identity the stream
  // refers to. That minting lives behind RIVE_CANVAS, so a build without it
  // reports "no canvas available" and the caller draws vectors instead, as
  // does a session with no device to replay on.
  rcp<gpu::RenderCanvas> makeContentCanvas(uint32_t width, uint32_t height)
      override
  {
    return m_renderContext != nullptr || m_hostCanvases
               ? makeUnboundContentCanvas(width, height)
               : nullptr;
  }
  rcp<gpu::RenderCanvas> makeUnboundContentCanvas(
      uint32_t width,
      uint32_t height) override
  {
#ifdef RIVE_CANVAS
    return make_rcp<DeferredRenderCanvas>(m_canvasRetirer, width, height);
#else
    (void)width;
    (void)height;
    return nullptr;
#endif
  }

  // Routed so a screen draw issued while a canvas range is open lands in a
  // screen range, not the canvas's.
  std::unique_ptr<DeferredRenderer> makeScreenRenderer(uint64_t target = 0)
  {
    return std::make_unique<DeferredRenderer>(
        &commandBuffer(),
        &m_canvases,
        this,
        screenTarget(target));
  }

  // Stable screen recorder for FFI hosts that hold a raw pointer across
  // frames, one per render target this session drives.
  Renderer* screenRenderer(uint64_t target = 0)
  {
    commandBuffer().checkRecordingThread();
    auto& recorder = m_screenRenderers[target];
    if (recorder == nullptr)
    {
      recorder = makeScreenRenderer(target);
    }
    return recorder.get();
  }

  // ---- Render targets ----
  // A host claims an id for its lifetime; ids are reused so a long lived
  // context churning textures does not grow the recorder map forever. The
  // first claim is 0, which is what a single host session records today.
  uint64_t acquireScreenTarget()
  {
    if (!m_freeScreenTargets.empty())
    {
      uint64_t id = m_freeScreenTargets.back();
      m_freeScreenTargets.pop_back();
      return id;
    }
    return m_nextScreenTarget++;
  }
  // The host is gone, so its recorder is too. A frame still queued for the
  // target holds bytes rather than the recorder.
  void releaseScreenTarget(uint64_t target)
  {
    m_screenRenderers.erase(target);
    m_freeScreenTargets.push_back(target);
  }
  // Hosts holding an id right now. Sizes anything that has to scale with the
  // targets sharing this session, such as the consumer's queue bound.
  size_t attachedTargetCount() const
  {
    return static_cast<size_t>(m_nextScreenTarget) - m_freeScreenTargets.size();
  }

  // ---- Frame boundary ----
  // A session serves every target its render context drives, so the frame
  // is a session-wide window: it opens when the first target starts
  // recording and closes when the last one finishes. Ending the window per
  // host would reset the stream underneath a target still recording.
  void beginTargetFrame(uint64_t target)
  {
    if (std::find(m_openTargets.begin(), m_openTargets.end(), target) ==
        m_openTargets.end())
    {
      m_openTargets.push_back(target);
    }
  }
  // True once this closes the last open target, meaning the caller may take
  // the frame. A target that never opened one closes nothing.
  bool endTargetFrame(uint64_t target)
  {
    auto it = std::find(m_openTargets.begin(), m_openTargets.end(), target);
    if (it == m_openTargets.end())
    {
      return m_openTargets.empty();
    }
    m_openTargets.erase(it);
    return m_openTargets.empty();
  }
  // A host that stops recording without finishing, such as one paused
  // mid frame, must not pin the window shut for everyone else. What it drew
  // in that frame goes too, so the frame that closes the window never
  // carries it to another target's replay.
  void abandonTargetFrame(uint64_t target)
  {
    auto it = std::find(m_openTargets.begin(), m_openTargets.end(), target);
    if (it != m_openTargets.end())
    {
      m_openTargets.erase(it);
      dropScreenSegments(target);
    }
  }
  // A host leaving the session: its frame never replays, whether still open
  // or finished while another target holds the window open. Its target id
  // is about to be released, and the next host to claim it would replay
  // what is left.
  void discardTargetFrame(uint64_t target)
  {
    auto it = std::find(m_openTargets.begin(), m_openTargets.end(), target);
    if (it != m_openTargets.end())
    {
      m_openTargets.erase(it);
    }
    dropScreenSegments(target);
  }
  // For a host that detaches off the recording thread: whatever it left
  // open is never going to close, so drop it all here first.
  void abandonOpenTargetFrames()
  {
    for (uint64_t target : m_openTargets)
    {
      dropScreenSegments(target);
    }
    m_openTargets.clear();
  }
  size_t openTargetCount() const { return m_openTargets.size(); }

  // ---- DeferredRouteHost ----
  // Splits the stream into per target scheduler ranges as the issuing
  // renderer changes.
  void routeTo(uint64_t target) override
  {
    if (m_activeRouted && target == m_activeTarget)
    {
      return;
    }
    closeActiveRange();
    m_activeTarget = target;
    m_activeRouted = true;
    m_activeBegin = streamSize();
    if (isScreenTarget(target))
    {
      m_openScreen = screenTargetId(target);
      m_hasOpenScreen = true;
      return;
    }
    RenderHandle id = static_cast<RenderHandle>(target);
    commandBuffer().append(
        static_cast<uint8_t>(RenderCmd::canvasContentBegin),
        CanvasContentPOD{id | kCanvasHandleFlag, m_canvasClear[target]});
    m_activeStartsFrame = false;
  }

  // Every capture calls this first, so a range or Ore pass left open lands in
  // the frame it reads.
  void closeOpenRange()
  {
    closeActiveRange();
    reopenUnroutedRange();
    m_ore.finishOpenPassesFrom(0);
  }

  // ---- DeferredCanvasHost ----
  // A canvas may record as several interleaved ranges; replay groups them
  // back into one real canvas frame.
  Renderer* beginCanvasContent(gpu::RenderCanvas* canvas, uint32_t clearColor)
      override
  {
    RenderHandle id = canvasIdOf(canvas->renderImage());
    assert(
        std::find(m_canvasStack.begin(), m_canvasStack.end(), id) ==
            m_canvasStack.end() &&
        "a canvas frame cannot open inside itself");
    m_contentCanvases[id] = ref_rcp(canvas);
    m_canvasClear[id] = clearColor;
    auto& recorder = m_canvasRenderers[id];
    if (recorder == nullptr)
    {
      recorder = std::make_unique<DeferredRenderer>(
          &commandBuffer(),
          &m_canvases,
          this,
          id);
    }
    else
    {
      // Each frame starts at identity, as live.
      recorder->resetTransform();
    }
    recorder->beginContent();
    // Stacked, not a single slot: a canvas bracket can open inside another
    // one -- a layer mask nested in a masked subtree, or any mask inside a
    // bitmap-cached artboard -- and the inner end has to resume the outer
    // canvas rather than jumping back to the screen, which would credit the
    // rest of the outer content to the wrong target.
    m_canvasStack.push_back(id);
    // Open the range now so a clear-only frame still clears at replay.
    if (m_activeRouted && m_activeTarget == id)
    {
      closeActiveRange(); // a new frame never extends an old range
      m_activeRouted = false;
    }
    routeTo(id);
    m_activeStartsFrame = true;
    return recorder.get();
  }
  void endCanvasContent(gpu::RenderCanvas* canvas) override
  {
    // A script's draw visit can end its frame while an artboard still
    // draws into it with saves open.
    const RenderHandle id = canvasIdOf(canvas->renderImage());
    auto recorder = m_canvasRenderers.find(id);
    if (recorder != m_canvasRenderers.end())
    {
      recorder->second->endContent();
    }
    // Scripts may end frames in any order.
    auto open = std::find(m_canvasStack.rbegin(), m_canvasStack.rend(), id);
    if (open != m_canvasStack.rend())
    {
      m_canvasStack.erase(std::next(open).base());
    }
    resumeInterruptedRange();
  }

#ifdef WITH_RIVE_TOOLS
  bool canvasContentOpen(gpu::RenderCanvas* canvas, const Renderer* reader)
      const override
  {
    for (uint64_t id : m_canvasStack)
    {
      auto it = m_contentCanvases.find(static_cast<RenderHandle>(id));
      if (it != m_contentCanvases.end() && it->second.get() == canvas)
      {
        // A canvas drawing itself reads its last frame by contract.
        auto own = m_canvasRenderers.find(static_cast<RenderHandle>(id));
        return own == m_canvasRenderers.end() || own->second.get() != reader;
      }
    }
    return false;
  }
#endif

  // Destroys enter the stream only at a frame boundary, so an idle session
  // strands them. Drains them now and returns a copy of just those bytes;
  // they stay in the stream too, a second replay is a generation no-op.
  struct PendingDestroyBytes
  {
    std::vector<uint8_t> commands, oreCommands;
    bool empty() const { return commands.empty() && oreCommands.empty(); }
  };
  PendingDestroyBytes takePendingDestroys()
  {
    auto tail = [](Span<const uint8_t> bytes, size_t begin) {
      return std::vector<uint8_t>(
          bytes.data() + begin,
          bytes.data() + bytes.size());
    };
    const size_t begin = commandBuffer().commandBytes().size();
    const size_t oreBegin = m_ore.stream().commandBytes().size();
    commandBuffer().drainDestroys();
    m_ore.drainPendingDestroys();
    // An idle session has no replay in flight to hand these to.
    m_canvasRetirer->take();
    return {
        tail(commandBuffer().commandBytes(), begin),
        tail(m_ore.stream().commandBytes(), oreBegin)};
  }

  // Replay bindings are per frame so the retained set stays bounded; each
  // frame's draws re-register what they reference.
  void holdOutputs() override { m_outputsHeld = true; }
  bool outputsHeld() const { return m_outputsHeld; }

  void resetFrame()
  {
    m_outputsHeld = false;
    DeferredFactory::resetFrame();
    m_ore.resetFrame();
    m_oreSegments.clear();
    m_oreSegmentBegin = 0;
    m_composedLayerMask = false;
    // A snapshot already carried these to its frame; an inline replay,
    // done on this thread, drops what is left here.
    m_canvasRetirer->take();
    if (!m_goneCanvasesTaken)
    {
      m_canvasRetirer->takeGone();
    }
    m_canvases.reset();
    m_contentCanvases.clear();
    m_canvasRenderers.clear();
    m_canvasClear.clear();
    m_activeTarget = kScreenTarget;
    m_activeRouted = false;
    m_activeBegin = 0;
    m_openScreen = 0;
    m_hasOpenScreen = false;
    // A host that stopped mid frame must not leave brackets pinned open
    // into the next one.
    m_canvasStack.clear();
    m_hasOreMarker = false;
    m_segments.clear();
    // Screen recorders are kept across frames (FFI hosts hold a raw
    // pointer), so their CTM shadow is ours to clear. Canvas recorders are
    // rebuilt above and start at identity already.
    for (auto& entry : m_screenRenderers)
    {
      static_cast<DeferredRenderer*>(entry.second.get())->resetTransform();
    }
  }

  // Physical bytes this session's producer streams hold. Computed on
  // demand so recording pays nothing; the frame boundary drains it, so it
  // only means anything read before a snapshot.
  uint64_t streamBytes() const
  {
    return commandBuffer().commandBytes().size() +
           commandBuffer().blobBytes().size() +
           m_ore.stream().commandBytes().size() +
           m_ore.stream().blobBytes().size();
  }

  // Nothing recorded: the host keeps its last presented frame up. Pending
  // ore content counts, since one shot content like a canvas wrap never
  // re-records and must not park behind the gate.
  bool recordedThisFrame() const
  {
    return m_hasOreMarker || !commandBuffer().empty() ||
           !m_ore.stream().empty();
  }

  // Closed segments in record order, canvas and screen alike.
  const std::vector<DeferredSegment>& recordedSegments() const
  {
    return m_segments;
  }
  // Full scheduler input: the closed segments plus the range still open.
  std::vector<DeferredSegment> schedulerSegments() const
  {
    std::vector<DeferredSegment> all = m_segments;
    if (m_activeRouted && isScreenTarget(m_activeTarget) &&
        streamSize() > m_activeBegin)
    {
      all.push_back(
          {DeferredSegment::Target::screen,
           screenTargetId(m_activeTarget),
           m_activeBegin,
           streamSize()});
    }
    return all;
  }

  // Ore replays via segment scheduling; the frame only needs to know Ore
  // content exists so an otherwise empty frame still replays.
  void recordOreReplayMarker() { m_hasOreMarker = true; }

  // Whether this frame's replay needs the real Ore context. A mask composite
  // needs it too, yet records in the 2D stream and leaves the Ore one empty.
  bool replaysOre() const
  {
    return !m_ore.stream().commandBytes().empty() || m_composedLayerMask;
  }

  // Set by replay, on its own thread, once the device cannot build the mask
  // pipelines, so later layers draw unmasked rather than empty.
  const std::shared_ptr<std::atomic<bool>>& layerMaskFailed() const
  {
    return m_layerMaskFailed;
  }

  // Pipelines the content made whose builds haven't finished; 0 where replay
  // doesn't hold frames for builds. Read on the recording thread.
  uint32_t pendingShaderBuilds() const
  {
    return m_ore.caps().neverWaitsOnBuilds ? m_ore.pendingBuilds()->count() : 0;
  }
  // Whether the host must keep drawing for replay: builds, a held frame's
  // redraw, or parked GL names. Not part of the count content reads.
  bool needsFrames() const
  {
    return m_ore.caps().neverWaitsOnBuilds &&
           m_ore.pendingBuilds()->needsFrames();
  }

  // Closed Ore runs in record order. Bytes past the last one replay in the
  // screen frame.
  const std::vector<DeferredOreSegment>& oreSegments() const
  {
    return m_oreSegments;
  }

  // Render thread lookups for the replay hooks.
  gpu::RenderCanvas* contentCanvasAt(RenderHandle id) const
  {
    auto it = m_contentCanvases.find(id);
    return it == m_contentCanvases.end() ? nullptr : it->second.get();
  }
  RenderImage* canvasImageAt(RenderHandle id) const
  {
    return m_canvases.imageAt(id);
  }
  // Retained content canvas bindings for the consumer snapshot.
  const std::unordered_map<RenderHandle, rcp<gpu::RenderCanvas>>&
  contentCanvases() const
  {
    return m_contentCanvases;
  }
  // Backings of canvases that died since the last frame, for the frame to
  // drop once it has replayed.
  std::vector<RetiredCanvasBacking> takeRetiredCanvasBackings()
  {
    return m_canvasRetirer->take();
  }
  // How a frame names a canvas to a replay that shares no objects with the
  // session (see CanvasRetirer::made).
  uint64_t canvasSerial(const RenderImage* image) const
  {
    return m_canvasRetirer->serialOf(image);
  }
  // Whoever asks once is told of every one that dies from then on, those a
  // frame's reset lets go of included.
  std::vector<uint64_t> takeGoneCanvases()
  {
    m_goneCanvasesTaken = true;
    return m_canvasRetirer->takeGone();
  }

private:
  RenderHandle canvasIdOf(RenderImage* image)
  {
    return m_canvases.imageDrawId(image) & kCanvasHandleMask;
  }

  std::vector<uint64_t> canvasIdsOf(const std::vector<rcp<RenderImage>>& images)
  {
    std::vector<uint64_t> ids;
    ids.reserve(images.size());
    for (const rcp<RenderImage>& image : images)
    {
      ids.push_back(canvasIdOf(image.get()));
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
  }

  void wireOreCanvases()
  {
#ifdef RIVE_DEFERRED_ORE
    // Register wrapped canvases under the shared 2D id space so the
    // consumer can perform the real wrap at replay.
    m_ore.canvasIdProvider = [this](gpu::RenderCanvas* canvas) -> uint32_t {
      RenderHandle id = canvasIdOf(canvas->renderImage());
      m_contentCanvases[id] = ref_rcp(canvas);
      return id;
    };
    // Lets view() on a canvas backed image resolve its canvas id off the
    // registry.
    m_ore.canvasRegistry = &m_canvases;
    m_ore.segmentObserver =
        [this](size_t end, OreRecorder::SegmentDeps&& deps) {
          m_oreSegments.push_back(
              {m_oreSegmentBegin,
               static_cast<uint32_t>(end),
               streamSize(),
               canvasIdsOf(deps.reads),
               canvasIdsOf(deps.writes),
               deps.pinned});
          m_oreSegmentBegin = static_cast<uint32_t>(end);
        };
#endif
    // The 2D stream shares the ore stream's single writer contract.
    commandBuffer().bindRecordingThread();
    // Lets a paint's modulatedImage resolve a foreign/canvas image off the
    // same registry (mirrors how DeferredRenderer resolves drawImage).
    m_canvasRegistry = &m_canvases;
  }

  uint32_t streamSize() const
  {
    return static_cast<uint32_t>(commandBuffer().commandBytes().size());
  }

  // Reopen the range no target has claimed. Bytes appended outside any
  // renderer - resource creates, drained destroys - belong to no target:
  // they replay from the whole stream in the create and destroy passes, so
  // crediting them to a screen would open that target's frame in a frame
  // where only other targets drew.
  void reopenUnroutedRange()
  {
    m_activeTarget = screenTarget(m_openScreen);
    m_activeRouted = m_hasOpenScreen;
    m_activeBegin = streamSize();
  }

  // Unroutes a screen target's draws from this frame, the range still open
  // included. The bytes stay in the stream, where only segments reach a
  // target; creates and destroys among them replay from the whole stream.
  void dropScreenSegments(uint64_t target)
  {
    if (m_activeRouted && m_activeTarget == screenTarget(target))
    {
      m_activeRouted = false;
    }
    if (m_hasOpenScreen && m_openScreen == target)
    {
      m_hasOpenScreen = false;
    }
    m_segments.erase(
        std::remove_if(
            m_segments.begin(),
            m_segments.end(),
            [target](const DeferredSegment& segment) {
              return segment.target == DeferredSegment::Target::screen &&
                     segment.targetId == target;
            }),
        m_segments.end());
  }

  // Resumes the canvas or screen range that a canvas frame or mask composite
  // interrupted. With neither open, the bytes that follow stay unrouted.
  void resumeInterruptedRange()
  {
    if (!m_canvasStack.empty())
    {
      routeTo(m_canvasStack.back());
      return;
    }
    if (m_hasOpenScreen)
    {
      routeTo(screenTarget(m_openScreen));
      return;
    }
    closeActiveRange();
    reopenUnroutedRange();
  }

  // Push the open range as a segment, closing a canvas one's bracket first.
  // An empty screen range is dropped: replaying it would open its target's
  // frame to draw nothing.
  void closeActiveRange()
  {
    if (!m_activeRouted)
    {
      return;
    }
    if (isScreenTarget(m_activeTarget))
    {
      if (streamSize() > m_activeBegin)
      {
        m_segments.push_back(
            {DeferredSegment::Target::screen,
             screenTargetId(m_activeTarget),
             m_activeBegin,
             streamSize()});
      }
      return;
    }
    RenderHandle id = static_cast<RenderHandle>(m_activeTarget);
    commandBuffer().append(
        static_cast<uint8_t>(RenderCmd::canvasContentEnd),
        ResIdPOD{id | kCanvasHandleFlag});
    // Push order of m_segments defines record order across both streams.
    m_segments.push_back(
        {DeferredSegment::Target::canvas,
         m_activeTarget,
         m_activeBegin,
         streamSize(),
         m_activeStartsFrame});
  }

  OreRecorder m_ore;
  // Set on texture attach, read by the producer's scripts. Written and read
  // on different threads in the worker build, exactly as m_ore's real
  // binding already is.
  Factory* m_renderContext = nullptr;
  bool m_hostCanvases = false;
  bool m_hostLayerMasks = false;
  ForeignImageRegistry m_canvases;
  // Canvas id to real canvas, retained so it lives to replay. Per frame.
  std::unordered_map<RenderHandle, rcp<gpu::RenderCanvas>> m_contentCanvases;
  rcp<CanvasRetirer> m_canvasRetirer = make_rcp<CanvasRetirer>();
  // Alive until resetFrame so scripted renderers stay valid across
  // interleaved canvas frames.
  std::unordered_map<uint64_t, std::unique_ptr<DeferredRenderer>>
      m_canvasRenderers;
  // Latest beginCanvasContent's clear; a frame's first range records it.
  std::unordered_map<uint64_t, uint32_t> m_canvasClear;
  // Deliberately outlives resetFrame, unlike m_canvasRenderers: FFI hosts
  // take these raw and keep drawing through them frame after frame.
  std::unordered_map<uint64_t, std::unique_ptr<Renderer>> m_screenRenderers;
  bool m_hasOreMarker = false;
  bool m_composedLayerMask = false;
  XRHost* m_xrHost = nullptr;
  bool m_outputsHeld = false;
  bool m_goneCanvasesTaken = false;
  std::shared_ptr<std::atomic<bool>>
      m_layerMaskFailed = std::make_shared<std::atomic<bool>>(false);
  // Scheduler segments recorded this frame, in script issue order.
  std::vector<DeferredSegment> m_segments;
  std::vector<DeferredOreSegment> m_oreSegments;
  uint32_t m_oreSegmentBegin = 0;
  uint64_t m_activeTarget = kScreenTarget; // target of the open range
  // False while the open range belongs to no target, which is how a frame
  // starts and where creates outside any renderer land.
  bool m_activeRouted = false;
  uint32_t m_activeBegin = 0; // open range's start offset
  // Screen target a closing canvas range hands the stream back to, unset
  // until a screen actually records.
  uint64_t m_openScreen = 0;
  bool m_hasOpenScreen = false;
  // Canvas content brackets currently open, innermost last.
  std::vector<uint64_t> m_canvasStack;
  bool m_activeStartsFrame = false;
  // Render targets attached to this session, and the ones still recording
  // this frame.
  uint64_t m_nextScreenTarget = 0;
  std::vector<uint64_t> m_freeScreenTargets;
  std::vector<uint64_t> m_openTargets;
  std::vector<DeferredSessionAttachment*> m_attachments;
};

} // namespace rive::cmd
