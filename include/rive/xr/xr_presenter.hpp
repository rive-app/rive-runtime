/*
 * Copyright 2026 Rive
 */

#ifndef _RIVE_XR_PRESENTER_HPP_
#define _RIVE_XR_PRESENTER_HPP_

#include "rive/refcnt.hpp"

#include <cstdint>

namespace rive
{
class XRHost;
struct XRPanelState;
namespace gpu
{
class RenderTarget;
}
namespace ore
{
class TextureView;
}

// A real headset an app shows a file's views through. Called on the thread
// that records, but for what is marked as called by the one that replays.
class XRPresenter
{
public:
  virtual ~XRPresenter() = default;
  // What scripts are told. Its view count is zero while no session runs.
  virtual XRHost* host() = 0;
  // The size of every view's image.
  virtual void viewSize(uint32_t* width, uint32_t* height) const = 0;
  // At the top of a frame, before anything is recorded: reads where the
  // wearer's eyes and hands will be when it shows.
  virtual void latch() = 0;
  // The latched frame goes to another thread to replay. Called before that
  // thread can see it, and not at all where the recording thread replays.
  virtual void frameQueued() {}
  // Around the replay of each frame, in the order they were queued. These
  // and all below but fileChanged are called by the thread that replays.
  virtual void beginReplay() {}
  virtual void endReplay() {}
  // The image a view's passes draw into this frame, and its depth.
  virtual gpu::RenderTarget* viewTarget(uint32_t slot) = 0;
  virtual rcp<ore::TextureView> viewDepth(uint32_t slot) = 0;
  // Whether the slot after the last view is every view as the layers of one
  // image, for a multiview pass: viewLayers its image, viewDepth its depth.
  virtual bool multiview() const { return false; }
  virtual rcp<ore::TextureView> viewLayers(uint32_t /*slot*/)
  {
    return nullptr;
  }
  // The image the panel's 2D content draws into when the headset shows the
  // panel itself. Null has the app lay the panel into the views.
  virtual gpu::RenderTarget* panelTarget(
      uint32_t /*width*/,
      uint32_t /*height*/)
  {
    return nullptr;
  }
  // Where the panel is this frame, in the world, and whether it was drawn
  // anew.
  virtual void showPanel(const XRPanelState& /*panel*/, bool /*drawn*/) {}
  // Another file is about to load: what the last asked of the headset is
  // forgotten.
  virtual void fileChanged() {}
  // Called after replay and before submit. `drawn` has a bit per view drawn.
  // `held` asks that views nothing drew be shown as they last were.
  virtual void finish(uint32_t drawn, void* commandBuffer, bool held) = 0;
};
} // namespace rive

#endif
