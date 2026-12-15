/*
 * Copyright 2026 Rive
 */
#pragma once

#include "rive/renderer.hpp"
#include "rive/renderer/cmd/deferred_session.hpp"
#include "rive/renderer/cmd/scene_child.hpp"
#ifdef RIVE_DEFERRED_ORE
#include "rive/renderer/ore/cmd/ore_make_replay.hpp"
#endif
#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

#ifdef RIVE_SPLICED_SCENES
// Splices what another recorder recorded into a host recorder's stream, so a
// second thread can make part of a frame while the host keeps one ordered
// stream and replay needs no second target.
//
// The other recorder is a DeferredFactory of its own, on its own thread, with
// its own ids. Its frames are deltas, so the splice takes every one of them,
// in order: what a frame creates, changes and frees is recorded into the host
// once, under ids of the host's, and the newest frame's draws are recorded
// again on every host frame until a newer one arrives. Only its 2D draws are:
// a GPU pass it drew straight to the host's target is in the one host frame
// that took it, so a recorder draws its GPU work into a canvas.
namespace rive::cmd
{
// One frame of the other recorder, as its bytes.
struct SplicedFrame
{
  // The canvas behind a flagged image id of the frame. serial 0 is an image
  // that is no canvas of the recorder's.
  struct Canvas
  {
    uint64_t serial = 0;
    uint32_t width = 0;
    uint32_t height = 0;
  };

  // A frame's bytes, wherever they are held.
  struct View
  {
    Span<const uint8_t> commands, blobs, oreCommands, oreBlobs;
    Span<const Canvas> images;
    Span<const uint64_t> retired;
    Span<const uint8_t> canvasStarts;
    Span<const uint32_t> groups;
  };

  std::vector<uint8_t> commands, blobs;
  // What the frame recorded for the GPU, when its recorder is a session.
  std::vector<uint8_t> oreCommands, oreBlobs;
  // By unflagged image id.
  std::vector<Canvas> images;
  // Canvases that died since the frame before, by serial.
  std::vector<uint64_t> retired;
  // For each run of 2D drawn into a canvas, in stream order: 1 when it
  // starts the canvas's frame, 0 when it goes on with it.
  std::vector<uint8_t> canvasStarts;
  // Whose each top level save to restore run of screen draws is, in stream
  // order, when the recorder drew several things to be placed apart. Empty
  // when the whole frame is one, group 0.
  std::vector<uint32_t> groups;

  View view() const
  {
    auto bytes = [](const std::vector<uint8_t>& held) {
      return Span<const uint8_t>(held.data(), held.size());
    };
    return {
        bytes(commands),
        bytes(blobs),
        bytes(oreCommands),
        bytes(oreBlobs),
        Span<const Canvas>(images.data(), images.size()),
        Span<const uint64_t>(retired.data(), retired.size()),
        bytes(canvasStarts),
        Span<const uint32_t>(groups.data(), groups.size())};
  }
};

// Ends the frame a recorder holds and hands it over, on its recording thread.
inline SplicedFrame takeSplicedFrame(DeferredFactory& recorder)
{
  SplicedFrame frame;
  recorder.commandBuffer().takeBytes(frame.commands, frame.blobs);
  recorder.resetFrame();
  return frame;
}

// A session's frame carries its canvases and its GPU work too.
inline SplicedFrame takeSplicedFrame(DeferredSession& recorder)
{
  SplicedFrame frame;
  recorder.closeOpenRange();
  for (const rcp<RenderImage>& image : recorder.canvases().images())
  {
    frame.images.push_back(
        {recorder.canvasSerial(image.get()),
         static_cast<uint32_t>(image->width()),
         static_cast<uint32_t>(image->height())});
  }
  frame.retired = recorder.takeGoneCanvases();
  for (const DeferredSegment& segment : recorder.recordedSegments())
  {
    if (segment.target == DeferredSegment::Target::canvas)
    {
      frame.canvasStarts.push_back(segment.startsFrame);
    }
  }
  recorder.commandBuffer().takeBytes(frame.commands, frame.blobs);
  recorder.oreContext().takeStreamBytes(frame.oreCommands, frame.oreBlobs);
  recorder.resetFrame();
  return frame;
}

// Everything here runs on the host's recording thread, and host outlives it.
class SplicedStream
{
public:
  explicit SplicedStream(DeferredFactory& host) : m_host(host) {}

  // The other recorder's next frame. None may be skipped. Records into the
  // host what it creates, changes and frees, and keeps its draws.
  void submit(const SplicedFrame::View& frame);
  void submit(const SplicedFrame& frame) { submit(frame.view()); }

  // Records one group of the newest frame's draws at the renderer's place,
  // under its transform and clip. The renderer must be one of the host's.
  void draw(Renderer& renderer, uint32_t group = 0);

  // The host's frame already holds draws of the newest frame's, on its
  // screen or in a canvas. The frame after changes what those drew, so it
  // must wait for the host's next.
  bool drawn() const
  {
    return m_drew && m_drewFrame == m_host.commandBuffer().frameId();
  }

  // Frees in the host everything the stream still holds there.
  void release();

  // A frame carried what a splice can't: a layer mask its host cannot
  // compose, or an image that is neither decoded by its recorder nor a canvas
  // of its. Those draws were left out.
  bool lostContent() const { return m_lostContent; }

  // An image of the other recorder's, by its id there, and its size.
  struct Sized
  {
    RenderHandle id;
    uint32_t generation;
    uint32_t width;
    uint32_t height;
  };
  // Those the host has decoded since the last call. It decodes them in its
  // own time where decodesLaneImages, and their recorder waits to hear.
  std::vector<Sized> takeSized();

private:
  static constexpr size_t kKinds = 6;
  struct Mapped
  {
    RenderHandle id = kInvalidRenderHandle;
    uint32_t generation = 0;
    // The other recorder's generation, which its destroy has to name.
    uint32_t sourceGeneration = 0;
  };
  struct Held
  {
    ResourceKind kind;
    RenderHandle id;
    uint32_t generation;
  };

  // A draw kept for every host frame that names a canvas: the host's id for
  // a canvas image lasts one frame, so each draw() writes it anew.
  struct CanvasDraw
  {
    size_t at;
    gpu::RenderCanvas* canvas;
  };
  // One group's draws of the newest frame, in the host's ids.
  struct Kept
  {
    std::vector<uint8_t> draws;
    std::vector<CanvasDraw> canvasDraws;
  };

  RenderHandle hostId(ResourceKind kind, RenderHandle source) const;
  // canvas is set when source names one, and the answer then only says
  // whether the host has it.
  RenderHandle hostImage(RenderHandle source, gpu::RenderCanvas** canvas);
  // The host's id, this frame, for a canvas image of the stream's.
  RenderHandle canvasDrawId(gpu::RenderCanvas* canvas) const;
  template <typename POD>
  static void keepDraw(
      Kept& kept,
      RenderCmd cmd,
      const POD& pod,
      gpu::RenderCanvas* canvas);
  // Gives the frame's canvases ones of the host's.
  void takeCanvases(const SplicedFrame::View& frame);
  // Records the frame's GPU work into the host's.
  void recordGpu(const SplicedFrame::View& frame);
  void transcode(const SplicedFrame::View& frame);
  // The frame whose draws were kept never draws again: lets go of what was
  // held for it.
  void supersede();
  // Frees in the host what is held to die.
  void freeDying();
  // Stops waiting for the host's decode of an image its recorder freed.
  void forgetDecoding(RenderHandle id);
  // The host's frame now holds draws of the newest frame's.
  void holdHostFrame();

  DeferredFactory& m_host;
  std::array<std::vector<Mapped>, kKinds> m_ids;
  std::unordered_map<uint32_t, Kept> m_kept;
  // What that frame freed, kept while its draws may run again.
  std::vector<Held> m_dying;
  // What it drew at more than one version, which the host retains.
  std::vector<ResourceRefPOD> m_versioned;
  // The host's canvas for each of the stream's, by serial, and the newest
  // frame's by unflagged image id.
  std::unordered_map<uint64_t, rcp<gpu::RenderCanvas>> m_canvases;
  std::vector<gpu::RenderCanvas*> m_frameCanvases;
#ifdef RIVE_DEFERRED_ORE
  // The host's GPU resources for the stream's, by the stream's ids.
  ore::cmd::OreResident m_ore;
#endif
  // Images the host is still decoding, by the other recorder's id.
  struct Decoding
  {
    RenderHandle id;
    uint32_t generation;
    rcp<RenderImage> image;
  };
  std::vector<Decoding> m_decoding;
  bool m_lostContent = false;
  bool m_drew = false;
  uint32_t m_drewFrame = 0;
};
} // namespace rive::cmd
#endif
