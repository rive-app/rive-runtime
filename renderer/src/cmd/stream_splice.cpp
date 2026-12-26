/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/cmd/stream_splice.hpp"

#include "rive/math/raw_path.hpp"
#include "rive/math/vec2d.hpp"
#include "rive/shapes/paint/color.hpp"
#include <algorithm>
#include <cstring>

#ifdef RIVE_SPLICED_SCENES
namespace rive::cmd
{
namespace
{
template <typename POD>
void put(std::vector<uint8_t>& out, RenderCmd cmd, const POD& pod)
{
  size_t at = out.size();
  out.resize(at + 1 + sizeof(POD));
  out[at] = static_cast<uint8_t>(cmd);
  std::memcpy(out.data() + at + 1, &pod, sizeof(POD));
}

void put(std::vector<uint8_t>& out, RenderCmd cmd)
{
  out.push_back(static_cast<uint8_t>(cmd));
}
} // namespace

RenderHandle SplicedStream::hostId(ResourceKind kind, RenderHandle source) const
{
  const auto& ids = m_ids[static_cast<size_t>(kind)];
  return source < ids.size() ? ids[source].id : kInvalidRenderHandle;
}

// A canvas of the stream's has one of the host's. Any other foreign image
// lives in tables the splice doesn't carry.
RenderHandle SplicedStream::hostImage(
    RenderHandle source,
    gpu::RenderCanvas** canvas)
{
  *canvas = nullptr;
  if (source != kInvalidRenderHandle && (source & kHandleForeignFlag) != 0)
  {
    RenderHandle at = source & kCanvasHandleMask;
    *canvas = at < m_frameCanvases.size() ? m_frameCanvases[at] : nullptr;
    RenderHandle id = *canvas != nullptr ? canvasDrawId(*canvas)
                                         : kInvalidRenderHandle;
    m_lostContent = m_lostContent || id == kInvalidRenderHandle;
    return id;
  }
  return hostId(ResourceKind::image, source);
}

RenderHandle SplicedStream::canvasDrawId(gpu::RenderCanvas* canvas) const
{
  ForeignImageRegistry* registry = m_host.canvasRegistry();
  return registry != nullptr ? registry->imageDrawId(canvas->renderImage())
                             : kInvalidRenderHandle;
}

template <typename POD>
void SplicedStream::keepDraw(
    Kept& kept,
    RenderCmd cmd,
    const POD& pod,
    gpu::RenderCanvas* canvas)
{
  put(kept.draws, cmd, pod);
  if (canvas != nullptr)
  {
    // The image id leads every draw that can name a canvas.
    kept.canvasDraws.push_back({kept.draws.size() - sizeof(POD), canvas});
  }
}

void SplicedStream::submit(const SplicedFrame::View& frame)
{
  supersede();
  takeCanvases(frame);
  // Before its GPU work, which may wrap an image this makes. Replay orders
  // the two by what each samples, not by which was recorded first.
  transcode(frame);
  recordGpu(frame);
  RenderCommandBuffer& out = m_host.commandBuffer();
  for (const ResourceRefPOD& ref : m_versioned)
  {
    out.append(static_cast<uint8_t>(RenderCmd::retainVersions), ref);
  }
}

void SplicedStream::takeCanvases(const SplicedFrame::View& frame)
{
  for (uint64_t serial : frame.retired)
  {
    m_canvases.erase(serial);
  }
  m_frameCanvases.clear();
  DeferredCanvasHost* canvasHost = m_host.deferredCanvasHost();
  for (const SplicedFrame::Canvas& image : frame.images)
  {
    gpu::RenderCanvas* canvas = nullptr;
    if (image.serial != 0 && canvasHost != nullptr)
    {
      rcp<gpu::RenderCanvas>& held = m_canvases[image.serial];
      if (held == nullptr)
      {
        held = canvasHost->makeUnboundContentCanvas(image.width, image.height);
      }
      canvas = held.get();
    }
    m_frameCanvases.push_back(canvas);
  }
}

// Replayed into the host's recorder, the stream's GPU work is recorded again
// under ids of the host's.
void SplicedStream::recordGpu(const SplicedFrame::View& frame)
{
  if (frame.oreCommands.empty())
  {
    return;
  }
#ifdef RIVE_DEFERRED_ORE
  using namespace ore::cmd;
  ore::Context* gpu = m_host.ore();
  if (gpu == nullptr)
  {
    m_lostContent = true;
    return;
  }
  auto resolve = [&](ResourceHandle h, OreKind kind) {
    return resolveOre(m_ore, nullptr, h, kind);
  };
  auto describe = [&](ResourceHandle h) -> const char* {
    return (h & kRealResourceFlag) ? nullptr : m_ore.failureNote(h);
  };
  auto canvasAt = [this](uint32_t id) {
    return id < m_frameCanvases.size() ? m_frameCanvases[id] : nullptr;
  };
  pollPendingPipelines(*gpu, m_ore);
  OreCommandReader reader(frame.oreCommands, frame.oreBlobs);
  std::unique_ptr<ore::RenderPass> pass;
  std::unique_ptr<ore::ComputePass> computePass;
  bool dropDraws = false;
  CommandType type;
  while (reader.next(type))
  {
    if (type == CommandType::wrapCanvasView)
    {
      OreCommandReader ahead = reader;
      auto wrap = ahead.read<WrapCanvasViewPOD>();
      if (wrap.mode == static_cast<uint32_t>(WrapCanvasViewMode::targetView))
      {
        // What the stream calls the target is the host's own, which its
        // recorder reserves; replay would look for a device's.
        reader = ahead;
        m_ore.set(
            wrap.id,
            gpu->targetView(),
            wrap.generation,
            OreKind::textureView);
        continue;
      }
      if (wrap.mode >= static_cast<uint32_t>(WrapCanvasViewMode::outputView))
      {
        // A numbered output of the stream's is the host's of that number,
        // as its target is the host's target.
        reader = ahead;
        const uint32_t numbered = wrap.mode -
                                  static_cast<uint32_t>(
                                      WrapCanvasViewMode::outputView);
        rcp<ore::TextureView> view = (numbered & 1) != 0
                                         ? gpu->outputDepthView(numbered / 2)
                                         : gpu->outputView(numbered / 2);
        m_lostContent = m_lostContent || view == nullptr;
        m_ore.set(
            wrap.id,
            std::move(view),
            wrap.generation,
            OreKind::textureView);
        continue;
      }
      if (wrap.mode == static_cast<uint32_t>(WrapCanvasViewMode::imageView))
      {
        // Replay wraps an image's texture, which a recorder has none of:
        // the host's image is named by its id instead.
        reader = ahead;
        rcp<ore::TextureView> view;
        if ((wrap.canvasId & kHandleForeignFlag) != 0)
        {
          if (gpu::RenderCanvas* canvas = canvasAt(
                  wrap.canvasId & kCanvasHandleMask))
          {
            view = gpu->recordWrapForeignImageView(
                canvas->renderImage(),
                canvas->width(),
                canvas->height());
          }
        }
        else if (RenderHandle image = hostId(
                     ResourceKind::image,
                     wrap.canvasId);
                 image != kInvalidRenderHandle)
        {
          // Its size is what a pass drawing into the view would be checked
          // against, and nothing draws into an image.
          view = gpu->recordWrapImageView(image, 1, 1);
        }
        m_lostContent = m_lostContent || view == nullptr;
        m_ore.set(
            wrap.id,
            std::move(view),
            wrap.generation,
            OreKind::textureView);
        continue;
      }
    }
    if (!replayOreLifecycle(*gpu, m_ore, type, reader, resolve, canvasAt) &&
        !replayPassCommand(
            *gpu,
            pass,
            computePass,
            dropDraws,
            type,
            reader,
            resolve,
            describe,
            &m_ore))
    {
      // The payload was not consumed, so later reads would be off.
      m_lostContent = true;
      break;
    }
  }
#else
  m_lostContent = true;
#endif
}

void SplicedStream::draw(Renderer& renderer, uint32_t group)
{
  auto found = m_kept.find(group);
  if (found == m_kept.end() || found->second.draws.empty())
  {
    return;
  }
  Kept& kept = found->second;
  for (const CanvasDraw& draw : kept.canvasDraws)
  {
    RenderHandle id = canvasDrawId(draw.canvas);
    std::memcpy(kept.draws.data() + draw.at, &id, sizeof(id));
  }
  // The stream's draws leave the renderer as they found it.
  renderer.save();
  m_host.commandBuffer().appendCommands(kept.draws);
  renderer.restore();
  holdHostFrame();
}

void SplicedStream::holdHostFrame()
{
  m_drew = true;
  m_drewFrame = m_host.commandBuffer().frameId();
}

void SplicedStream::supersede()
{
  RenderCommandBuffer& out = m_host.commandBuffer();
  for (const ResourceRefPOD& ref : m_versioned)
  {
    out.append(static_cast<uint8_t>(RenderCmd::releaseVersions), ref);
  }
  m_versioned.clear();
  freeDying();
  m_kept.clear();
}

// At the head of the host's next frame, as the host's own frees go: the frame
// it is recording may hold draws of what dies, and may not retake its id.
void SplicedStream::freeDying()
{
  RenderCommandBuffer& out = m_host.commandBuffer();
  for (const Held& held : m_dying)
  {
    out.queueDestroy(
        static_cast<uint8_t>(held.kind),
        held.id,
        held.generation,
        &m_host.idAllocator(held.kind));
  }
  m_dying.clear();
}

std::vector<SplicedStream::Sized> SplicedStream::takeSized()
{
  std::vector<Sized> sized;
  for (size_t i = m_decoding.size(); i-- > 0;)
  {
    const RenderImage& image = *m_decoding[i].image;
    if (image.width() > 0)
    {
      sized.push_back(
          {m_decoding[i].id,
           m_decoding[i].generation,
           static_cast<uint32_t>(image.width()),
           static_cast<uint32_t>(image.height())});
      m_decoding.erase(m_decoding.begin() + i);
    }
  }
  return sized;
}

void SplicedStream::forgetDecoding(RenderHandle id)
{
  for (size_t i = 0; i < m_decoding.size(); i++)
  {
    if (m_decoding[i].id == id)
    {
      m_decoding.erase(m_decoding.begin() + i);
      return;
    }
  }
}

void SplicedStream::release()
{
  for (size_t kind = 0; kind < kKinds; kind++)
  {
    for (Mapped& mapped : m_ids[kind])
    {
      if (mapped.id != kInvalidRenderHandle)
      {
        m_dying.push_back(
            {static_cast<ResourceKind>(kind), mapped.id, mapped.generation});
      }
    }
    m_ids[kind].clear();
  }
  // Their destroys let go of the versions too, a host frame later: this one
  // may hold draws of them.
  m_versioned.clear();
  supersede();
#ifdef RIVE_DEFERRED_ORE
  m_ore = ore::cmd::OreResident();
#endif
  m_frameCanvases.clear();
  m_canvases.clear();
  m_decoding.clear();
}

void SplicedStream::transcode(const SplicedFrame::View& frame)
{
  RenderCommandBuffer& out = m_host.commandBuffer();
  RenderCommandReader reader(frame.commands, frame.blobs);
  uint32_t saves = 0;
  // Draws inside a canvas bracket are that canvas's, not the screen's.
  uint32_t canvasDepth = 0;
  // Nothing this frame draws can name what it frees before its first draw.
  bool drew = false;

  // Gives a resource the other recorder made an id of the host's.
  auto make = [&](ResourceKind kind, RenderHandle source, uint32_t generation) {
    auto& ids = m_ids[static_cast<size_t>(kind)];
    // Ids are minted in order, so one further ahead is a corrupt stream.
    if (source > ids.size())
    {
      m_lostContent = true;
      return IdAllocator<RenderHandle>::Allocation{kInvalidRenderHandle, 0};
    }
    if (source == ids.size())
    {
      ids.emplace_back();
    }
    Mapped& mapped = ids[source];
    if (mapped.id != kInvalidRenderHandle)
    {
      m_dying.push_back({kind, mapped.id, mapped.generation});
    }
    auto made = m_host.idAllocator(kind).alloc();
    mapped = {made.id, made.generation, generation};
    return made;
  };
  auto blob = [&](uint64_t offset, uint64_t size) {
    Span<const uint8_t> bytes = reader.blobAt(
        offset,
        size > UINT32_MAX ? 0 : static_cast<uint32_t>(size));
    return out.appendBlob(bytes.data(), static_cast<uint32_t>(bytes.size()));
  };
  auto emit = [&](uint8_t type, const auto& pod) { out.append(type, pod); };
  auto path = [&](RenderHandle id) { return hostId(ResourceKind::path, id); };
  auto paint = [&](RenderHandle id) { return hostId(ResourceKind::paint, id); };
  auto buffer = [&](RenderHandle id) {
    return hostId(ResourceKind::buffer, id);
  };
  constexpr RenderHandle kNone = kInvalidRenderHandle;
  // The canvas the command at hand names, when it names one, and the host's
  // canvas the run at hand draws into.
  gpu::RenderCanvas* canvas = nullptr;
  gpu::RenderCanvas* into = nullptr;
  DeferredCanvasHost* canvasHost = m_host.deferredCanvasHost();
  size_t canvasRun = 0;
  // Whose the screen draws at hand are: null past the last group named.
  size_t run = 0;
  auto groupAt = [&]() -> Kept* {
    if (frame.groups.empty())
    {
      return &m_kept[0];
    }
    return run < frame.groups.size() ? &m_kept[frame.groups[run]] : nullptr;
  };
  Kept* kept = groupAt();
  // The screen's draws are kept for every host frame. A canvas keeps what
  // is drawn into it, so those are recorded there now.
  auto draw = [&](RenderCmd drawn, const auto& pod, bool draws = true) {
    if (canvasDepth == 0)
    {
      drew = drew || draws;
      if (kept != nullptr)
      {
        keepDraw(*kept, drawn, pod, canvas);
      }
    }
    else if (into != nullptr)
    {
      out.append(static_cast<uint8_t>(drawn), pod);
    }
  };

  uint8_t type;
  while (reader.next(type))
  {
    if (type > static_cast<uint8_t>(RenderCmd::lastRenderCmd))
    {
      // The payload's size is unknown, so every later read would be off.
      m_lostContent = true;
      break;
    }
    const auto cmd = static_cast<RenderCmd>(type);
    const bool screen = canvasDepth == 0;
    canvas = nullptr;
    switch (cmd)
    {
      // ---- creates ----
      case RenderCmd::makePath:
      {
        auto c = reader.read<MakePathPOD>();
        auto made = make(ResourceKind::path, c.id, c.generation);
        if (made.id == kNone)
        {
          break;
        }
        c.id = made.id;
        c.generation = made.generation;
        c.blobOffset = blob(
            c.blobOffset,
            uint64_t(c.verbCount) * sizeof(PathVerb));
        c.pointsOffset = blob(
            c.pointsOffset,
            uint64_t(c.pointCount) * sizeof(Vec2D));
        emit(type, c);
        break;
      }
      case RenderCmd::makeEmptyPath:
      case RenderCmd::makePaint:
      {
        auto c = reader.read<MakeIdPOD>();
        auto made = make(
            cmd == RenderCmd::makePaint ? ResourceKind::paint
                                        : ResourceKind::path,
            c.id,
            c.generation);
        if (made.id == kNone)
        {
          break;
        }
        c.id = made.id;
        c.generation = made.generation;
        emit(type, c);
        break;
      }
      case RenderCmd::makeLinearGradient:
      {
        auto c = reader.read<LinearGradientPOD>();
        auto made = make(ResourceKind::shader, c.id, c.generation);
        if (made.id == kNone)
        {
          break;
        }
        c.id = made.id;
        c.generation = made.generation;
        c.blobOffset = blob(c.blobOffset, uint64_t(c.count) * sizeof(ColorInt));
        c.stopsOffset = blob(c.stopsOffset, uint64_t(c.count) * sizeof(float));
        emit(type, c);
        break;
      }
      case RenderCmd::makeRadialGradient:
      {
        auto c = reader.read<RadialGradientPOD>();
        auto made = make(ResourceKind::shader, c.id, c.generation);
        if (made.id == kNone)
        {
          break;
        }
        c.id = made.id;
        c.generation = made.generation;
        c.blobOffset = blob(c.blobOffset, uint64_t(c.count) * sizeof(ColorInt));
        c.stopsOffset = blob(c.stopsOffset, uint64_t(c.count) * sizeof(float));
        emit(type, c);
        break;
      }
      case RenderCmd::makeAngularGradient:
      {
        auto c = reader.read<AngularGradientPOD>();
        auto made = make(ResourceKind::shader, c.id, c.generation);
        if (made.id == kNone)
        {
          break;
        }
        c.id = made.id;
        c.generation = made.generation;
        c.blobOffset = blob(c.blobOffset, uint64_t(c.count) * sizeof(ColorInt));
        c.stopsOffset = blob(c.stopsOffset, uint64_t(c.count) * sizeof(float));
        emit(type, c);
        break;
      }
      case RenderCmd::decodeImage:
      {
        auto c = reader.read<DecodeImagePOD>();
        auto made = make(ResourceKind::image, c.id, c.generation);
        if (made.id == kNone)
        {
          break;
        }
        // Only this splice names an image for the replay to keep.
        c.adopted = 0;
        rcp<RenderImage> image;
        if (m_host.decodesLaneImages())
        {
          image = m_host.decodeImage(reader.blobAt(c.blobOffset, c.byteCount));
        }
        if (image != nullptr)
        {
          c.adopted = m_host.canvasRegistry()->imageDrawId(image.get());
          c.byteCount = 0;
          m_decoding.push_back({c.id, c.generation, std::move(image)});
        }
        c.id = made.id;
        c.generation = made.generation;
        c.blobOffset = blob(c.blobOffset, c.byteCount);
        emit(type, c);
        break;
      }
      case RenderCmd::makeImageFromPixels:
      {
        auto c = reader.read<MakeImageFromPixelsPOD>();
        auto made = make(ResourceKind::image, c.id, c.generation);
        if (made.id == kNone)
        {
          break;
        }
        c.id = made.id;
        c.generation = made.generation;
        c.blobOffset = blob(c.blobOffset, uint64_t(c.width) * c.height * 4);
        emit(type, c);
        break;
      }
      case RenderCmd::makeBuffer:
      {
        auto c = reader.read<MakeBufferPOD>();
        auto made = make(ResourceKind::buffer, c.id, c.generation);
        if (made.id == kNone)
        {
          break;
        }
        c.id = made.id;
        c.generation = made.generation;
        emit(type, c);
        break;
      }
      case RenderCmd::makeImageMeshInstances:
      {
        auto c = reader.read<MakeImageMeshInstancesPOD>();
        auto made = make(ResourceKind::imageMeshInstances, c.id, c.generation);
        if (made.id == kNone)
        {
          break;
        }
        c.id = made.id;
        c.generation = made.generation;
        emit(type, c);
        break;
      }

      // ---- changes ----
      case RenderCmd::bufferData:
      {
        auto c = reader.read<BufferDataPOD>();
        c.buffer = buffer(c.buffer);
        if (c.buffer != kNone)
        {
          c.blobOffset = blob(c.blobOffset, c.size);
          emit(type, c);
        }
        break;
      }
      case RenderCmd::imageMeshInstancesData:
      {
        auto c = reader.read<ImageMeshInstancesDataPOD>();
        c.id = hostId(ResourceKind::imageMeshInstances, c.id);
        if (c.id != kNone)
        {
          c.blobOffset = blob(
              c.blobOffset,
              uint64_t(c.count) * sizeof(ImageMeshInstanceData));
          emit(type, c);
        }
        break;
      }
      case RenderCmd::pathRewind:
      {
        auto c = reader.read<ResIdPOD>();
        c.id = path(c.id);
        if (c.id != kNone)
        {
          emit(type, c);
        }
        break;
      }
      case RenderCmd::pathFillRule:
      {
        auto c = reader.read<PathFillRulePOD>();
        c.path = path(c.path);
        if (c.path != kNone)
        {
          emit(type, c);
        }
        break;
      }
      case RenderCmd::pathAddRawPath:
      {
        auto c = reader.read<PathRawPOD>();
        c.path = path(c.path);
        if (c.path != kNone)
        {
          c.blobOffset = blob(
              c.blobOffset,
              uint64_t(c.verbCount) * sizeof(PathVerb));
          c.pointsOffset = blob(
              c.pointsOffset,
              uint64_t(c.pointCount) * sizeof(Vec2D));
          emit(type, c);
        }
        break;
      }
      case RenderCmd::pathAddRenderPath:
      {
        auto c = reader.read<PathAddPathPOD>();
        c.path = path(c.path);
        c.src = path(c.src);
        if (c.path != kNone && c.src != kNone)
        {
          emit(type, c);
        }
        break;
      }
      case RenderCmd::paintStyle:
      case RenderCmd::paintJoin:
      case RenderCmd::paintCap:
      case RenderCmd::paintStrokePosition:
      case RenderCmd::paintInkbleed:
      case RenderCmd::paintBlendMode:
      {
        auto c = reader.read<PaintU8POD>();
        c.paint = paint(c.paint);
        if (c.paint != kNone)
        {
          emit(type, c);
        }
        break;
      }
      case RenderCmd::paintColor:
      {
        auto c = reader.read<PaintColorPOD>();
        c.paint = paint(c.paint);
        if (c.paint != kNone)
        {
          emit(type, c);
        }
        break;
      }
      case RenderCmd::paintThickness:
      case RenderCmd::paintFeather:
      case RenderCmd::paintAdditiveness:
      {
        auto c = reader.read<PaintFloatPOD>();
        c.paint = paint(c.paint);
        if (c.paint != kNone)
        {
          emit(type, c);
        }
        break;
      }
      case RenderCmd::paintShader:
      {
        auto c = reader.read<PaintShaderPOD>();
        c.paint = paint(c.paint);
        // No shader stays none: it clears the paint's.
        c.shader = hostId(ResourceKind::shader, c.shader);
        if (c.paint != kNone)
        {
          emit(type, c);
        }
        break;
      }
      case RenderCmd::paintShaderTransform:
      {
        auto c = reader.read<PaintMat2DPOD>();
        c.paint = paint(c.paint);
        if (c.paint != kNone)
        {
          emit(type, c);
        }
        break;
      }
      case RenderCmd::paintModulatedImage:
      {
        auto c = reader.read<PaintModulatedImagePOD>();
        c.paint = paint(c.paint);
        c.image = hostImage(c.image, &canvas);
        if (c.paint != kNone)
        {
          emit(type, c);
        }
        break;
      }
      case RenderCmd::paintInvalidateStroke:
      {
        auto c = reader.read<ResIdPOD>();
        c.id = paint(c.id);
        if (c.id != kNone)
        {
          emit(type, c);
        }
        break;
      }
      case RenderCmd::resourceNewVersion:
      {
        auto c = reader.read<ResourceVersionPOD>();
        if (c.kind >= kKinds)
        {
          break;
        }
        c.id = hostId(static_cast<ResourceKind>(c.kind), c.id);
        if (c.id == kNone)
        {
          break;
        }
        emit(type, c);
        // Its draws may pin a version that is not the last.
        bool known = std::any_of(
            m_versioned.begin(),
            m_versioned.end(),
            [&](const ResourceRefPOD& r) {
              return r.kind == c.kind && r.id == c.id;
            });
        if (!known)
        {
          ResourceRefPOD ref{};
          ref.kind = c.kind;
          ref.id = c.id;
          m_versioned.push_back(ref);
        }
        break;
      }
      case RenderCmd::retainVersions:
      case RenderCmd::releaseVersions:
      {
        auto c = reader.read<ResourceRefPOD>();
        if (c.kind >= kKinds)
        {
          break;
        }
        c.id = hostId(static_cast<ResourceKind>(c.kind), c.id);
        if (c.id != kNone)
        {
          emit(type, c);
        }
        break;
      }

      // ---- frees ----
      case RenderCmd::destroyResource:
      {
        auto c = reader.read<DestroyResourcePOD>();
        if (c.kind >= kKinds)
        {
          break;
        }
        auto& ids = m_ids[c.kind];
        if (c.id < ids.size() && ids[c.id].id != kNone &&
            ids[c.id].sourceGeneration == c.generation)
        {
          m_dying.push_back(
              {static_cast<ResourceKind>(c.kind),
               ids[c.id].id,
               ids[c.id].generation});
          ids[c.id] = Mapped();
          if (c.kind == static_cast<uint8_t>(ResourceKind::image))
          {
            forgetDecoding(c.id);
          }
          if (!drew)
          {
            freeDying();
          }
        }
        break;
      }

      // ---- draws ----
      case RenderCmd::save:
        if (screen)
        {
          // The save and restore around a group are draw()'s to give.
          if (kept != nullptr && (saves > 0 || frame.groups.empty()))
          {
            put(kept->draws, cmd);
          }
          saves++;
        }
        else if (into != nullptr)
        {
          out.appendType(type);
        }
        break;
      case RenderCmd::restore:
        // One with no save of the stream's would pop the host's state.
        if (screen && saves > 0)
        {
          saves--;
          if (kept != nullptr && (saves > 0 || frame.groups.empty()))
          {
            put(kept->draws, cmd);
          }
          if (saves == 0 && !frame.groups.empty())
          {
            run++;
            kept = groupAt();
          }
        }
        else if (into != nullptr)
        {
          out.appendType(type);
        }
        break;
      case RenderCmd::transform:
        draw(cmd, reader.read<TransformPOD>(), false);
        break;
      case RenderCmd::modulateOpacity:
        draw(cmd, reader.read<OpacityPOD>(), false);
        break;
      case RenderCmd::modulateColor:
        draw(cmd, reader.read<ModulateColorPOD>(), false);
        break;
      case RenderCmd::drawPath:
      {
        auto c = reader.read<DrawPathPOD>();
        c.path = path(c.path);
        c.paint = paint(c.paint);
        if (c.path != kNone && c.paint != kNone)
        {
          draw(cmd, c);
        }
        break;
      }
      case RenderCmd::clipPath:
      {
        auto c = reader.read<ClipPathPOD>();
        c.path = path(c.path);
        if (c.path != kNone)
        {
          draw(cmd, c);
        }
        break;
      }
      case RenderCmd::clipStroke:
      {
        auto c = reader.read<ClipStrokePOD>();
        c.path = path(c.path);
        if (c.path != kNone)
        {
          draw(cmd, c);
        }
        break;
      }
      case RenderCmd::drawImage:
      {
        auto c = reader.read<DrawImagePOD>();
        c.image = hostImage(c.image, &canvas);
        if (c.image != kNone)
        {
          draw(cmd, c);
        }
        break;
      }
      case RenderCmd::drawImageMesh:
      {
        auto c = reader.read<DrawImageMeshPOD>();
        c.image = hostImage(c.image, &canvas);
        c.vertices = buffer(c.vertices);
        c.uvCoords = buffer(c.uvCoords);
        c.indices = buffer(c.indices);
        if (c.image != kNone && c.vertices != kNone && c.uvCoords != kNone &&
            c.indices != kNone)
        {
          draw(cmd, c);
        }
        break;
      }
      case RenderCmd::drawImageMeshInstanced:
      {
        auto c = reader.read<DrawImageMeshInstancedPOD>();
        c.image = hostImage(c.image, &canvas);
        c.vertices = buffer(c.vertices);
        c.uvCoords = buffer(c.uvCoords);
        c.indices = buffer(c.indices);
        c.instances = hostId(ResourceKind::imageMeshInstances, c.instances);
        if (c.image != kNone && c.vertices != kNone && c.uvCoords != kNone &&
            c.indices != kNone && c.instances != kNone)
        {
          draw(cmd, c);
        }
        break;
      }
      case RenderCmd::canvasSample:
      {
        auto c = reader.read<ResIdPOD>();
        c.id = hostImage(c.id, &canvas);
        if (c.id != kNone)
        {
          draw(cmd, c, false);
        }
        break;
      }

      // ---- 2D drawn into a canvas: recorded into the host's, once ----
      case RenderCmd::canvasContentBegin:
      {
        auto c = reader.read<CanvasContentPOD>();
        hostImage(c.canvasId, &into);
        const bool starts = canvasRun >= frame.canvasStarts.size() ||
                            frame.canvasStarts[canvasRun] != 0;
        canvasRun++;
        canvasDepth++;
        DeferredRouteHost* routes = m_host.routeHost();
        if (into == nullptr || canvasHost == nullptr || routes == nullptr)
        {
          into = nullptr;
          m_lostContent = true;
        }
        else
        {
          if (starts)
          {
            canvasHost->beginCanvasContent(into, c.clearColor);
          }
          else
          {
            routes->routeTo(canvasDrawId(into) & kCanvasHandleMask);
          }
          holdHostFrame();
        }
        break;
      }
      case RenderCmd::canvasContentEnd:
        reader.read<ResIdPOD>();
        if (into != nullptr)
        {
          // Ends the run and goes back to what the host was recording.
          canvasHost->endCanvasContent(into);
          into = nullptr;
        }
        if (canvasDepth > 0)
        {
          canvasDepth--;
        }
        break;
      case RenderCmd::composeLayerMask:
      {
        auto c = reader.read<ComposeLayerMaskPOD>();
        gpu::RenderCanvas* content = nullptr;
        gpu::RenderCanvas* coverage = nullptr;
        gpu::RenderCanvas* result = nullptr;
        hostImage(c.content, &content);
        hostImage(c.coverage, &coverage);
        hostImage(c.result, &result);
        // Its recorder counted it as a run that starts its result's frame.
        canvasRun++;
        // Not inside a run, whose draws would follow it into the wrong range,
        // nor into a canvas it samples.
        if (screen && canvasHost != nullptr && content != nullptr &&
            coverage != nullptr && result != nullptr && content != result &&
            coverage != result &&
            canvasHost->composeLayerMask(
                content,
                coverage,
                result,
                static_cast<LayerMaskMode>(c.mode)))
        {
          holdHostFrame();
        }
        else
        {
          m_lostContent = true;
        }
        break;
      }
    }
  }
  if (into != nullptr)
  {
    canvasHost->endCanvasContent(into);
  }
  if (reader.overrun())
  {
    m_lostContent = true;
  }
  // A group cut short lacks only the restores inside its own.
  if (!frame.groups.empty() && saves > 0)
  {
    saves--;
  }
  for (; saves > 0 && kept != nullptr; saves--)
  {
    put(kept->draws, RenderCmd::restore);
  }
}
} // namespace rive::cmd
#endif
