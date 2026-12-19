/*
 * Copyright 2026 Rive
 */

#ifndef _RIVE_OPENXR_SESSION_HPP_
#define _RIVE_OPENXR_SESSION_HPP_

#include <functional>
#include <string>
#include <vector>

namespace rive_vkb
{
class VulkanDevice;
class VulkanInstance;
} // namespace rive_vkb

namespace rive
{
class XRPresenter;
namespace gpu
{
class RenderContext;
}
namespace ore
{
class Context;
}

// What the headset's runtime wants of the Vulkan device it is shown through.
struct OpenXRVulkanNeeds
{
  std::vector<std::string> instanceExtensions;
  std::vector<std::string> deviceExtensions;
  bool fragmentDensityMap = false;
};

// The app's graphics, made with those needs.
struct OpenXRGraphics
{
  rive_vkb::VulkanInstance* instance = nullptr;
  rive_vkb::VulkanDevice* device = nullptr;
  gpu::RenderContext* renderContext = nullptr;
  ore::Context* ore = nullptr;
  // Waits for every frame still drawing.
  std::function<void()> finishFrames;
  // Given the presenter while a session runs, and null when it ends.
  std::function<void(XRPresenter*)> present;
};

// The process's one OpenXR session. Made before the graphics, whose Vulkan
// extensions the runtime names.
class OpenXRSession
{
public:
  // Null when the app was not started for a headset.
  static OpenXRSession* get();

  // Reaches the headset's runtime, anew each time. Takes an ANativeActivity
  // on Android and nothing elsewhere. False with no runtime.
  static bool connect(void* activity, OpenXRVulkanNeeds* needs);
  // Ends the session and lets go of the runtime. Specs crashes unless this
  // is called from a thread other than the one that ran the session.
  static void disconnect();

  // Starts a session on graphics made with the runtime's needs and hands
  // over its presenter, or closes the app.
  void begin(const OpenXRGraphics& graphics);

  // Call first each frame. Waits for the runtime's frame, which the
  // presenter opens and closes around its replay. False when there is none.
  bool beginFrame();
  // Whether the waited frame will be shown. Not when the headset is off.
  bool shouldRender() const;
  // Call last each frame `beginFrame` waited for: closes one that was never
  // replayed, once every frame queued before it has been.
  void endFrame();

  void end();
  // The wearer quit or the runtime is going away.
  bool exitRequested() const;

private:
  struct Impl;
  explicit OpenXRSession(Impl* impl) : m_impl(impl) {}
  Impl* m_impl;
};
} // namespace rive

#endif
