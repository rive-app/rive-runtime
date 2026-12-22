/*
 * Copyright 2026 Rive
 */

// Compiled by an app that shows through OpenXR, which has its headers.
#ifdef RIVE_OPENXR

#include "rive/xr/openxr_session.hpp"

// clang-format off: the Vulkan types have to come before what names them.
#include <vulkan/vulkan.h>
#include "rive_vk_bootstrap/vulkan_device.hpp"
#include "rive_vk_bootstrap/vulkan_instance.hpp"
// clang-format on
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/ore/ore_context_vulkan.hpp"
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/vulkan/render_context_vulkan_impl.hpp"
#include "rive/renderer/vulkan/render_target_vulkan.hpp"
#include "rive/renderer/vulkan/vulkan_context.hpp"
#include "rive/xr/xr_presenter.hpp"
#include "rive/xr/xr_host.hpp"

#ifdef __ANDROID__
#include <android/log.h>
#include <android/native_activity.h>
#include <jni.h>
#define XR_USE_PLATFORM_ANDROID
#endif
#define XR_USE_GRAPHICS_API_VULKAN
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifdef __ANDROID__
#define XR_LOG(...)                                                            \
  __android_log_print(ANDROID_LOG_INFO, "rive-xr", __VA_ARGS__)
#define XR_ERROR(...)                                                          \
  __android_log_print(ANDROID_LOG_ERROR, "rive-xr", __VA_ARGS__)
#else
// Standard output is what the headset's log keeps.
#define XR_LOG(...) (printf("rive-xr: " __VA_ARGS__), puts(""), fflush(stdout))
#define XR_ERROR(...) XR_LOG("error: " __VA_ARGS__)
#endif

namespace rive
{
namespace
{
OpenXRSession* g_session = nullptr;
// From a connect that failed, kept for `disconnect` to destroy.
XrInstance g_unused = XR_NULL_HANDLE;

bool failed(XrResult result, const char* what)
{
  if (XR_FAILED(result))
  {
    XR_ERROR("%s failed: %d", what, (int)result);
    return true;
  }
  // A frame the runtime discards succeeds, and shows nothing.
  static int odd = 0;
  if (result != XR_SUCCESS && odd < 32)
  {
    odd++;
    XR_LOG("%s answered %d", what, (int)result);
  }
  return false;
}

// The runtime hands back extension names as one space separated string.
template <typename Call> std::vector<std::string> namesFrom(Call call)
{
  uint32_t size = 0;
  if (XR_FAILED(call(0, &size, nullptr)) || size == 0)
  {
    return {};
  }
  std::string joined(size, '\0');
  if (XR_FAILED(call(size, &size, joined.data())))
  {
    return {};
  }
  std::vector<std::string> names;
  std::istringstream stream(joined.c_str());
  for (std::string name; stream >> name;)
  {
    names.push_back(name);
  }
  return names;
}
} // namespace

// A hand, or what it holds: the spaces and the joint tracker the runtime
// answers for it, and what was read from them for the frame being drawn.
struct HandInput
{
  XrPath path = XR_NULL_PATH;
  XrSpace aim = XR_NULL_HANDLE;
  XrSpace grip = XR_NULL_HANDLE;
  XrHandTrackerEXT tracker = XR_NULL_HANDLE;
  bool present = false;
  // Whether what is in it has a stick and face buttons to ask after.
  bool hasButtons = true;
  XRInputState state;
  XRJointState joints[kXRJointCount];
};

// One eye's images: the runtime's swapchain, and what wraps its current
// image for our renderer.
struct EyeSwapchain
{
  XrSwapchain swapchain = XR_NULL_HANDLE;
  std::vector<VkImage> images;
  std::vector<VkImageView> views;
  rcp<gpu::RenderTargetVulkanImpl> target;
  rcp<ore::TextureView> depth;
  // For the swapchain of both eyes: each image as a view of its two layers.
  std::vector<rcp<ore::TextureView>> layered;
  // Each image's fragment density map, where the swapchain is foveated,
  // and the level the runtime was last told.
  std::vector<VkImageView> densityMaps;
  uint32_t foveation = 0;
  // The level last asked of it, so one the runtime refuses is asked once.
  uint32_t foveationAsked = 0;
  // The image taken for this frame, and whether one was.
  uint32_t current = 0;
  bool acquired = false;
  // Taken, with the wait for it still owed: it cannot be released before.
  bool waiting = false;
};

struct OpenXRSession::Impl : public XRPresenter, public XRHost
{
  XrInstance instance = XR_NULL_HANDLE;
  XrSystemId system = XR_NULL_SYSTEM_ID;
  XrSession session = XR_NULL_HANDLE;
  XrSpace origin = XR_NULL_HANDLE;
  XrSessionState state = XR_SESSION_STATE_UNKNOWN;
  bool running = false;
  XrFrameState frame = {XR_TYPE_FRAME_STATE};
  // The runtime's frame was waited for and is not yet queued or replayed.
  bool waited = false;
  std::chrono::steady_clock::time_point waitedAt;
  double waitMs = 0;

  // What a frame was recorded with, for whichever thread replays it.
  struct Latched
  {
    // False when no frame of the runtime's goes with it.
    bool waited = false;
    XrFrameState frame = {XR_TYPE_FRAME_STATE};
    XrView located[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    XrSpace origin = XR_NULL_HANDLE;
    XrEnvironmentBlendMode blend = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    bool seesRoom = false;
    uint32_t foveation = 0;
    // How long the runtime held the wait, and recording then took.
    double waitMs = 0;
    double latchMs = 0;
    double recordMs = 0;
  };
  // Frames queued for replay, oldest first, and whether one is replaying.
  std::mutex laneMutex;
  std::condition_variable laneChanged;
  std::deque<Latched> queued;
  bool replaying = false;
  // A frame taken from the queue that the runtime has not yet begun.
  bool beginning = false;
  // The frame being replayed. It, the swapchains and what is shown of them
  // belong to the thread that replays until waitForLane returns.
  Latched current;
  // The two places the world's origin can be, and the one in use.
  XrSpace floorSpace = XR_NULL_HANDLE;
  XrSpace headSpace = XR_NULL_HANDLE;
  // Camera passthrough, where the headset has it, and whether what the
  // file's scripts asked for has been settled and it is on.
  bool hasPassthrough = false;
  bool hasRefreshRates = false;
  bool hasFoveation = false;
  // The rate last asked of the display, so it is asked once.
  float askedRate = 0;
  float rateDecidedFor = 0;
  bool hasLocalFloor = false;
  XrPassthroughFB passthrough = XR_NULL_HANDLE;
  XrPassthroughLayerFB passthroughLayer = XR_NULL_HANDLE;
  bool modeDecided = false;
  // How the display mixes with the world, the runtime's favorite first.
  std::vector<XrEnvironmentBlendMode> displayBlends;
  XrEnvironmentBlendMode displayBlend = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
  std::optional<BlendMode> decidedBlend;
  std::optional<Space> decidedSpace;
  bool seesRoom = false;
  // The Vulkan extensions the runtime needs the context made with.
  std::vector<std::string> instanceExtensions;
  std::vector<std::string> deviceExtensions;

  // Which optional parts of the runtime the instance was made with.
  bool formatList = false;
  bool handTracking = false;
  bool handInteraction = false;
  XrActionSet actionSet = XR_NULL_HANDLE;
  XrAction aimAction = XR_NULL_HANDLE;
  XrAction gripAction = XR_NULL_HANDLE;
  XrAction selectAction = XR_NULL_HANDLE;
  XrAction squeezeAction = XR_NULL_HANDLE;
  XrAction stickAction = XR_NULL_HANDLE;
  // In the order of XRInputState::Button's bits.
  XrAction buttonActions[4] = {};
  XrAction hapticAction = XR_NULL_HANDLE;
  PFN_xrLocateHandJointsEXT locateHandJoints = nullptr;
  HandInput hands[2];

  std::optional<OpenXRGraphics> graphics;
  bool floorOrigin = true;
  uint32_t viewWidth = 0;
  uint32_t viewHeight = 0;
  EyeSwapchain eyes[2];
  // Both eyes as the layers of one image, made when a file first draws them
  // together. The frame shows whichever way it drew.
  EyeSwapchain stereo;
  bool stereoFailed = false;
  // Set by a change of file until the new one first uses the image.
  std::atomic<bool> stereoStale{false};
  // Whether it is made, and foveated, for the recording thread to read.
  std::atomic<bool> stereoMade{false};
  std::atomic<bool> stereoFoveated{false};
  bool eyesFailed = false;
  bool stereoShown = false;
  // Its image has been drawn, with these poses.
  bool stereoValid = false;
  XrView stereoPoses[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
  bool srgbSwapchains = false;
  // The panel's own images, and where it was last shown.
  EyeSwapchain panel;
  uint32_t panelWidth = 0;
  uint32_t panelHeight = 0;
  bool panelFailed = false;
  bool panelHasImage = false;
  XRPanelState shownPanel;
  // The eyes for the frame being drawn. `shown` is the last frame that drew
  // them all, put up again on a frame that draws nothing.
  XrView located[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
  bool everLocated = false;
  // When this session's views were first valid, and what the runtime last
  // said of them, to say it again only on a change.
  std::optional<std::chrono::steady_clock::time_point> validSince;
  // Some runtimes never say which profile a hand started with.
  bool profilesRead = false;
  XrViewStateFlags saidFlags = 0;
  float latchedNearZ = 0.1f;
  float latchedFarZ = 1000;
  XrView shown[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
  bool shownValid[2] = {false, false};
  // Whether this frame was drawn at all, and whether it drew any view.
  bool finished = false;
  bool drewViews = false;
  // An ANativeActivity on Android, nothing elsewhere.
  void* activity = nullptr;
  bool exitRequested = false;
  std::chrono::steady_clock::time_point frameStarted;
  double frameMsTotal = 0;
  double frameMsWorst = 0;
  // How long the runtime held us in xrWaitFrame, and since the last report.
  double waitMsTotal = 0;
  double recordMsTotal = 0;
  double latchMsTotal = 0;
  // Of a frame's time, how long beginning it and taking its images took:
  // both are the runtime's, and the rest is our replay and submit.
  double beginMsTotal = 0;
  double takeMsTotal = 0;
  // And how long releasing the images and ending the frame took, where a
  // runtime that waits for the GPU there holds us.
  double handMsTotal = 0;
  std::chrono::steady_clock::time_point
      reported = std::chrono::steady_clock::now();
  uint32_t framesTimed = 0;
  uint32_t latches = 0;
  // The latch at which a file last read an input, and a hand's joints. What
  // nobody reads is asked of the runtime only now and then: each is several
  // calls into it a frame, which cost most where the runtime is another
  // process.
  static constexpr uint32_t kInputKeepFrames = 8;
  static constexpr uint32_t kInputProbeFrames = 16;
  mutable std::atomic<uint32_t> inputsRead{0};
  mutable std::atomic<uint32_t> jointsRead{0};
  // How long the last latch took.
  double latchMs = 0;

  // XRHost
  SessionState sessionState() const override
  {
    switch (state)
    {
      case XR_SESSION_STATE_FOCUSED:
        return SessionState::focused;
      case XR_SESSION_STATE_VISIBLE:
        return SessionState::visible;
      case XR_SESSION_STATE_READY:
      case XR_SESSION_STATE_SYNCHRONIZED:
        return SessionState::hidden;
      default:
        return SessionState::none;
    }
  }
  BlendMode blendMode() const override
  {
    if (seesRoom || displayBlend == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND)
    {
      return BlendMode::alphaBlend;
    }
    return displayBlend == XR_ENVIRONMENT_BLEND_MODE_ADDITIVE
               ? BlendMode::additive
               : BlendMode::opaque;
  }
  Space space() const override
  {
    return floorOrigin ? Space::floor : Space::headStart;
  }
  uint32_t frameId() const override { return latches; }
  double displayTime() const override
  {
    return (double)frame.predictedDisplayTime * 1e-9;
  }
  // Tracking lost for a moment is not the session ending: the views stay
  // where they last were.
  uint32_t viewCount() const override { return running && everLocated ? 2 : 0; }
  XRViewState view(uint32_t index) const override
  {
    const XrView& from = located[index];
    XRViewState view;
    view.eye = index == 0 ? XRViewState::Eye::left : XRViewState::Eye::right;
    view.position[0] = from.pose.position.x;
    view.position[1] = from.pose.position.y;
    view.position[2] = from.pose.position.z;
    view.orientation[0] = from.pose.orientation.x;
    view.orientation[1] = from.pose.orientation.y;
    view.orientation[2] = from.pose.orientation.z;
    view.orientation[3] = from.pose.orientation.w;
    view.fovLeft = from.fov.angleLeft;
    view.fovRight = from.fov.angleRight;
    view.fovUp = from.fov.angleUp;
    view.fovDown = from.fov.angleDown;
    view.nearZ = latchedNearZ;
    view.farZ = latchedFarZ;
    return view;
  }

  uint32_t inputCount() const override
  {
    return (hands[0].present ? 1u : 0u) + (hands[1].present ? 1u : 0u);
  }
  // The inputs are the hands that are there, left before right.
  const HandInput& handAt(uint32_t index) const
  {
    return hands[index == 0 && hands[0].present ? 0 : 1];
  }
  // Null where the runtime has no such function.
  template <typename Function> Function function(const char* name) const
  {
    Function found = nullptr;
    xrGetInstanceProcAddr(instance, name, (PFN_xrVoidFunction*)&found);
    return found;
  }

  float refreshRate() const override
  {
    auto get = hasRefreshRates && running
                   ? function<PFN_xrGetDisplayRefreshRateFB>(
                         "xrGetDisplayRefreshRateFB")
                   : nullptr;
    float rate = 0;
    return get != nullptr && XR_SUCCEEDED(get(session, &rate)) ? rate : 0;
  }

  uint32_t refreshRates(float* out, uint32_t room) const override
  {
    auto enumerate = hasRefreshRates && running
                         ? function<PFN_xrEnumerateDisplayRefreshRatesFB>(
                               "xrEnumerateDisplayRefreshRatesFB")
                         : nullptr;
    uint32_t count = 0;
    if (enumerate != nullptr)
    {
      enumerate(session, 0, &count, nullptr);
      count = std::min(count, room);
      if (XR_FAILED(enumerate(session, count, &count, out)))
      {
        count = 0;
      }
    }
    return count;
  }

  // Moves the display to the rate scripts asked for, once for each ask.
  void decideRefreshRate()
  {
    if (preferredRefreshRate() == rateDecidedFor)
    {
      return;
    }
    rateDecidedFor = preferredRefreshRate();
    float rates[16];
    const uint32_t count = refreshRates(rates, 16);
    const float wanted = nearestPreferredRate(rates, count);
    if (wanted == askedRate)
    {
      return;
    }
    askedRate = wanted;
    waitForLane();
    if (auto request = function<PFN_xrRequestDisplayRefreshRateFB>(
            "xrRequestDisplayRefreshRateFB"))
    {
      // Zero hands the choice back to the runtime.
      const XrResult result = request(session, wanted);
      XR_LOG(
          "display refresh rate %.0f of %u, asked %.0f: %d",
          wanted,
          count,
          preferredRefreshRate(),
          (int)result);
    }
  }

  void vibrate(uint32_t index, float amplitude, float seconds, float frequency)
      override
  {
    if (index >= inputCount() || hapticAction == XR_NULL_HANDLE)
    {
      return;
    }
    const HandInput* hand = &handAt(index);
    XrHapticVibration vibration = {XR_TYPE_HAPTIC_VIBRATION};
    vibration.amplitude = amplitude;
    // Too short to count in nanoseconds is the shortest the motor has.
    const XrDuration duration = (XrDuration)(seconds * 1e9);
    vibration.duration = duration > 0 ? duration : XR_MIN_HAPTIC_DURATION;
    vibration.frequency = frequency;
    XrHapticActionInfo info = {XR_TYPE_HAPTIC_ACTION_INFO};
    info.action = hapticAction;
    info.subactionPath = hand->path;
    xrApplyHapticFeedback(session, &info, (XrHapticBaseHeader*)&vibration);
  }

  XRInputState input(uint32_t index) const override
  {
    inputsRead = latches;
    return handAt(index).state;
  }
  bool inputJoints(uint32_t index, XRJointState* out) const override
  {
    jointsRead = latches;
    const HandInput& hand = handAt(index);
    if (hand.state.hasJoints)
    {
      memcpy(out, hand.joints, sizeof(hand.joints));
    }
    return hand.state.hasJoints;
  }

  // XRPresenter
  XRHost* host() override { return this; }
  void viewSize(uint32_t* width, uint32_t* height) const override
  {
    *width = viewWidth;
    *height = viewHeight;
  }

  void latch() override
  {
    const auto began = std::chrono::steady_clock::now();
    latchNow();
    latchMs = std::chrono::duration<double, std::milli>(
                  std::chrono::steady_clock::now() - began)
                  .count();
  }

  void latchNow()
  {
    latches++;
    latchedNearZ = nearZ();
    latchedFarZ = farZ();
    if (!running)
    {
      everLocated = false;
      validSince.reset();
      return;
    }
    decideMode();
    decideRefreshRate();
    refreshStereo();
    decideFoveation();
    XrViewLocateInfo locateInfo = {XR_TYPE_VIEW_LOCATE_INFO};
    locateInfo
        .viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    locateInfo.displayTime = frame.predictedDisplayTime;
    locateInfo.space = origin;
    XrViewState viewState = {XR_TYPE_VIEW_STATE};
    XrView fresh[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    uint32_t count = 0;
    const XrResult result = xrLocateViews(
        session,
        &locateInfo,
        &viewState,
        2,
        &count,
        fresh);
    const XrViewStateFlags valid = XR_VIEW_STATE_POSITION_VALID_BIT |
                                   XR_VIEW_STATE_ORIENTATION_VALID_BIT;
    const XrViewStateFlags tracked = XR_VIEW_STATE_POSITION_TRACKED_BIT |
                                     XR_VIEW_STATE_ORIENTATION_TRACKED_BIT;
    const XrViewStateFlags flags = XR_SUCCEEDED(result) && count == 2
                                       ? viewState.viewStateFlags
                                       : 0;
    if (flags != saidFlags)
    {
      saidFlags = flags;
      XR_LOG(
          "views valid %d tracked %d, head at %.2f %.2f %.2f",
          (int)((flags & valid) == valid),
          (int)((flags & tracked) == tracked),
          fresh[0].pose.position.x,
          fresh[0].pose.position.y,
          fresh[0].pose.position.z);
    }
    if ((flags & valid) == valid)
    {
      const auto now = std::chrono::steady_clock::now();
      if (!validSince)
      {
        validSince = now;
      }
      // A valid pose may only be a guess until the headset is tracking, and
      // what a script places by one lands in the wrong spot. Not waited on
      // forever: some devices never track position.
      if (everLocated || (flags & tracked) == tracked ||
          now - *validSince > std::chrono::seconds(2))
      {
        located[0] = fresh[0];
        located[1] = fresh[1];
        everLocated = true;
      }
    }
    else if (!everLocated)
    {
      // The wait is for poses that stay valid.
      validSince.reset();
    }
    latchInputs();
  }

  void fileChanged() override
  {
    // A frame of the last file still to replay would pass for the new
    // one's first use of the image.
    waitForLane();
    modeDecided = false;
    stereoStale = true;
  }

  // Lets a new file choose again whether the image of both eyes is
  // foveated, until its first use of it.
  void refreshStereo()
  {
    if (!stereoStale || !stereoMade ||
        stereoFoveated == (preferredFoveation() != 0 && canFoveate()))
    {
      return;
    }
    waitForLane();
    // A frame replayed meanwhile may have been that first use.
    if (!stereoStale)
    {
      return;
    }
    graphics->finishFrames();
    closeSwapchain(stereo);
    stereoFailed = stereoShown = stereoValid = false;
    stereoMade = stereoFoveated = false;
  }

  // Every queued frame has been handed back when this returns, so the
  // caller may change what a replay reads. Never called during a replay.
  void waitForLane()
  {
    std::unique_lock<std::mutex> lock(laneMutex);
    laneChanged.wait(lock, [this] { return queued.empty() && !replaying; });
  }

  // The frame being recorded, as its replay needs it. Ends its record time.
  Latched takeLatched()
  {
    Latched latched;
    latched.waited = std::exchange(waited, false);
    latched.frame = frame;
    latched.located[0] = located[0];
    latched.located[1] = located[1];
    latched.origin = origin;
    latched.blend = displayBlend;
    latched.seesRoom = seesRoom;
    latched.foveation = preferredFoveation();
    latched.waitMs = waitMs;
    latched.latchMs = latchMs;
    latched.recordMs = std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - waitedAt)
                           .count();
    return latched;
  }

  void frameQueued() override
  {
    const Latched latched = takeLatched();
    std::lock_guard<std::mutex> lock(laneMutex);
    queued.push_back(latched);
  }

  void beginReplay() override
  {
    {
      std::lock_guard<std::mutex> lock(laneMutex);
      // None queued is the recording thread replaying its own frame.
      if (queued.empty())
      {
        current = takeLatched();
      }
      else
      {
        current = queued.front();
        queued.pop_front();
      }
      replaying = beginning = true;
    }
    finished = false;
    drewViews = false;
    frameStarted = std::chrono::steady_clock::now();
    frameOpen = current.waited &&
                !failed(xrBeginFrame(session, nullptr), "xrBeginFrame");
    beginMsTotal += std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - frameStarted)
                        .count();
    {
      std::lock_guard<std::mutex> lock(laneMutex);
      beginning = false;
    }
    laneChanged.notify_all();
  }

  void endReplay() override
  {
    if (std::exchange(frameOpen, false))
    {
      handBack();
    }
    {
      std::lock_guard<std::mutex> lock(laneMutex);
      replaying = false;
    }
    laneChanged.notify_all();
  }

  void closeSwapchain(EyeSwapchain& chain)
  {
    rive_vkb::VulkanDevice* device = graphics->device;
    auto destroyImageView = device->loadDeviceFunc<PFN_vkDestroyImageView>(
        "vkDestroyImageView");
    for (VkImageView view : chain.views)
    {
      destroyImageView(device->vkDevice(), view, nullptr);
    }
    for (VkImageView map : chain.densityMaps)
    {
      destroyImageView(device->vkDevice(), map, nullptr);
    }
    chain.layered.clear();
    if (chain.swapchain != XR_NULL_HANDLE)
    {
      xrDestroySwapchain(chain.swapchain);
    }
    chain = {};
  }

  // Settles what the file's scripts asked for, again when they ask anew:
  // the room unless VR, and the floor unless where the head started.
  void decideMode()
  {
    if (modeDecided && decidedBlend == preferredBlendMode() &&
        decidedSpace == preferredSpace())
    {
      return;
    }
    waitForLane();
    modeDecided = true;
    decidedBlend = preferredBlendMode();
    decidedSpace = preferredSpace();
    // A display that mixes on its own takes the file's mode where it has
    // it. One with camera passthrough shows the room as a layer instead.
    XrEnvironmentBlendMode blend = displayBlends.front();
    if (decidedBlend && passthrough == XR_NULL_HANDLE)
    {
      const XrEnvironmentBlendMode
          wanted = *decidedBlend == BlendMode::opaque
                       ? XR_ENVIRONMENT_BLEND_MODE_OPAQUE
                   : *decidedBlend == BlendMode::additive
                       ? XR_ENVIRONMENT_BLEND_MODE_ADDITIVE
                       : XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND;
      if (std::find(displayBlends.begin(), displayBlends.end(), wanted) !=
          displayBlends.end())
      {
        blend = wanted;
      }
    }
    displayBlend = blend;
    const bool wantsRoom = decidedBlend != BlendMode::opaque;
    if (passthrough != XR_NULL_HANDLE && wantsRoom != seesRoom)
    {
      PFN_xrPassthroughStartFB start = nullptr;
      PFN_xrPassthroughPauseFB pause = nullptr;
      xrGetInstanceProcAddr(
          instance,
          "xrPassthroughStartFB",
          (PFN_xrVoidFunction*)&start);
      xrGetInstanceProcAddr(
          instance,
          "xrPassthroughPauseFB",
          (PFN_xrVoidFunction*)&pause);
      const XrResult result = wantsRoom ? start(passthrough)
                                        : pause(passthrough);
      XR_LOG("passthrough %s: %d", wantsRoom ? "on" : "off", (int)result);
      seesRoom = wantsRoom && XR_SUCCEEDED(result);
    }
    const bool wantsHead = preferredSpace() == Space::headStart;
    floorOrigin = floorSpace != XR_NULL_HANDLE && !wantsHead;
    const XrSpace chosen = floorOrigin ? floorSpace : headSpace;
    if (chosen != origin)
    {
      origin = chosen;
      // The views found from the old origin are not where the new one has
      // them.
      everLocated = false;
      validSince.reset();
      shownValid[0] = shownValid[1] = stereoValid = false;
    }
  }

  static bool poseOf(
      XrSpace from,
      XrSpace base,
      XrTime time,
      float position[3],
      float orientation[4])
  {
    XrSpaceLocation location = {XR_TYPE_SPACE_LOCATION};
    const XrSpaceLocationFlags valid = XR_SPACE_LOCATION_POSITION_VALID_BIT |
                                       XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    if (from == XR_NULL_HANDLE ||
        XR_FAILED(xrLocateSpace(from, base, time, &location)) ||
        (location.locationFlags & valid) != valid)
    {
      return false;
    }
    position[0] = location.pose.position.x;
    position[1] = location.pose.position.y;
    position[2] = location.pose.position.z;
    orientation[0] = location.pose.orientation.x;
    orientation[1] = location.pose.orientation.y;
    orientation[2] = location.pose.orientation.z;
    orientation[3] = location.pose.orientation.w;
    return true;
  }

  float floatOf(XrAction action, XrPath hand) const
  {
    XrActionStateGetInfo getInfo = {XR_TYPE_ACTION_STATE_GET_INFO};
    getInfo.action = action;
    getInfo.subactionPath = hand;
    XrActionStateFloat value = {XR_TYPE_ACTION_STATE_FLOAT};
    return XR_SUCCEEDED(xrGetActionStateFloat(session, &getInfo, &value)) &&
                   value.isActive
               ? value.currentState
               : 0;
  }

  // Where each hand or controller is for the frame being drawn.
  // A bare hand has no stick or buttons, so none are asked after.
  void readProfiles()
  {
    const XrPath controller = pathOf(
        "/interaction_profiles/oculus/touch_controller");
    for (HandInput& hand : hands)
    {
      XrInteractionProfileState profile = {XR_TYPE_INTERACTION_PROFILE_STATE};
      hand.hasButtons = XR_FAILED(xrGetCurrentInteractionProfile(
                            session,
                            hand.path,
                            &profile)) ||
                        profile.interactionProfile == controller;
    }
  }

  void latchInputs()
  {
    if (actionSet == XR_NULL_HANDLE || state != XR_SESSION_STATE_FOCUSED)
    {
      hands[0].present = hands[1].present = false;
      return;
    }
    // Read within the last few frames, each is asked for every frame. Else
    // only often enough that a file sees a hand arrive or go.
    const bool probe = latches % kInputProbeFrames == 0;
    const bool inputsInUse = latches - inputsRead.load() < kInputKeepFrames;
    const bool wantInputs = probe || inputsInUse;
    const bool wantJoints = probe ||
                            latches - jointsRead.load() < kInputKeepFrames;
    if (!inputsInUse)
    {
      // A press nothing read is old news to whoever reads next.
      for (HandInput& hand : hands)
      {
        hand.state.select = hand.state.squeeze = 0;
        hand.state.stick[0] = hand.state.stick[1] = 0;
        hand.state.buttons = 0;
      }
    }
    if (!wantInputs && !wantJoints)
    {
      return;
    }
    XrActiveActionSet active = {actionSet, XR_NULL_PATH};
    XrActionsSyncInfo syncInfo = {XR_TYPE_ACTIONS_SYNC_INFO};
    syncInfo.countActiveActionSets = 1;
    syncInfo.activeActionSets = &active;
    xrSyncActions(session, &syncInfo);
    if (!std::exchange(profilesRead, true))
    {
      readProfiles();
    }

    const XrTime time = frame.predictedDisplayTime;
    for (uint32_t i = 0; i < 2; i++)
    {
      HandInput& hand = hands[i];
      XRInputState& input = hand.state;
      const bool hadJoints = input.hasJoints;
      input = {};
      input.handedness = i == 0 ? XRInputState::Handedness::left
                                : XRInputState::Handedness::right;
      input.hasAim = poseOf(
          hand.aim,
          origin,
          time,
          input.aimPosition,
          input.aimOrientation);
      input.hasGrip = poseOf(
          hand.grip,
          origin,
          time,
          input.gripPosition,
          input.gripOrientation);
      input.select = inputsInUse ? floatOf(selectAction, hand.path) : 0;
      input.squeeze = inputsInUse ? floatOf(squeezeAction, hand.path) : 0;
      XrActionStateGetInfo getInfo = {XR_TYPE_ACTION_STATE_GET_INFO};
      getInfo.subactionPath = hand.path;
      getInfo.action = stickAction;
      XrActionStateVector2f stick = {XR_TYPE_ACTION_STATE_VECTOR2F};
      const bool wantButtons = hand.hasButtons && inputsInUse;
      const bool hasStick = wantButtons &&
                            XR_SUCCEEDED(xrGetActionStateVector2f(
                                session,
                                &getInfo,
                                &stick)) &&
                            stick.isActive;
      input.stick[0] = hasStick ? stick.currentState.x : 0;
      input.stick[1] = hasStick ? stick.currentState.y : 0;
      input.buttons = 0;
      for (uint32_t bit = 0; wantButtons && bit < 4; bit++)
      {
        getInfo.action = buttonActions[bit];
        XrActionStateBoolean pressed = {XR_TYPE_ACTION_STATE_BOOLEAN};
        if (XR_SUCCEEDED(
                xrGetActionStateBoolean(session, &getInfo, &pressed)) &&
            pressed.isActive && pressed.currentState)
        {
          input.buttons |= 1u << bit;
        }
      }

      if (!wantJoints)
      {
        // As they last were: a first read is a few frames old.
        input.hasJoints = hadJoints;
      }
      else if (hand.tracker != XR_NULL_HANDLE && locateHandJoints != nullptr)
      {
        XrHandJointLocationEXT located[XR_HAND_JOINT_COUNT_EXT];
        XrHandJointLocationsEXT locations = {XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
        locations.jointCount = XR_HAND_JOINT_COUNT_EXT;
        locations.jointLocations = located;
        XrHandJointsLocateInfoEXT locateInfo = {
            XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
        locateInfo.baseSpace = origin;
        locateInfo.time = time;
        if (XR_SUCCEEDED(
                locateHandJoints(hand.tracker, &locateInfo, &locations)) &&
            locations.isActive)
        {
          // OpenXR's joints are in the order scripts read them.
          input.hasJoints = true;
          for (uint32_t joint = 0; joint < kXRJointCount; joint++)
          {
            const XrHandJointLocationEXT& from = located[joint];
            XRJointState& to = hand.joints[joint];
            to.position[0] = from.pose.position.x;
            to.position[1] = from.pose.position.y;
            to.position[2] = from.pose.position.z;
            to.orientation[0] = from.pose.orientation.x;
            to.orientation[1] = from.pose.orientation.y;
            to.orientation[2] = from.pose.orientation.z;
            to.orientation[3] = from.pose.orientation.w;
            to.radius = from.radius;
          }
        }
      }
      input.kind = input.hasJoints ? XRInputState::Kind::hand
                                   : XRInputState::Kind::controller;
      hand.present = input.hasAim || input.hasGrip || input.hasJoints;
    }
    static int logged = 0;
    if (logged < 600 && logged++ % 120 == 0)
    {
      XR_LOG(
          "inputs left %d aim %d joints %d select %.2f, right %d aim %d joints %d select %.2f",
          (int)hands[0].present,
          (int)hands[0].state.hasAim,
          (int)hands[0].state.hasJoints,
          hands[0].state.select,
          (int)hands[1].present,
          (int)hands[1].state.hasAim,
          (int)hands[1].state.hasJoints,
          hands[1].state.select);
    }
  }

  XrPath pathOf(const char* text) const
  {
    XrPath path = XR_NULL_PATH;
    xrStringToPath(instance, text, &path);
    return path;
  }

  XrAction makeAction(const char* name, XrActionType type) const
  {
    const XrPath both[2] = {hands[0].path, hands[1].path};
    XrActionCreateInfo createInfo = {XR_TYPE_ACTION_CREATE_INFO};
    createInfo.actionType = type;
    strcpy(createInfo.actionName, name);
    strcpy(createInfo.localizedActionName, name);
    createInfo.countSubactionPaths = 2;
    createInfo.subactionPaths = both;
    XrAction action = XR_NULL_HANDLE;
    failed(xrCreateAction(actionSet, &createInfo, &action), "xrCreateAction");
    return action;
  }

  // Controllers and bare hands both map to aim, grip, select and squeeze.
  void createInputs()
  {
    // The actions belong to the instance and outlive a session. The spaces,
    // the attachment and the hand trackers are the session's.
    if (actionSet == XR_NULL_HANDLE)
    {
      createActions();
    }
    if (actionSet == XR_NULL_HANDLE)
    {
      return;
    }
    for (HandInput& hand : hands)
    {
      XrActionSpaceCreateInfo spaceInfo = {XR_TYPE_ACTION_SPACE_CREATE_INFO};
      spaceInfo.subactionPath = hand.path;
      spaceInfo.poseInActionSpace.orientation.w = 1;
      spaceInfo.action = aimAction;
      xrCreateActionSpace(session, &spaceInfo, &hand.aim);
      spaceInfo.action = gripAction;
      xrCreateActionSpace(session, &spaceInfo, &hand.grip);
    }
    XrSessionActionSetsAttachInfo attachInfo = {
        XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    attachInfo.countActionSets = 1;
    attachInfo.actionSets = &actionSet;
    failed(
        xrAttachSessionActionSets(session, &attachInfo),
        "xrAttachSessionActionSets");

    if (handTracking)
    {
      PFN_xrCreateHandTrackerEXT createTracker = nullptr;
      xrGetInstanceProcAddr(
          instance,
          "xrCreateHandTrackerEXT",
          (PFN_xrVoidFunction*)&createTracker);
      xrGetInstanceProcAddr(
          instance,
          "xrLocateHandJointsEXT",
          (PFN_xrVoidFunction*)&locateHandJoints);
      for (uint32_t i = 0; i < 2 && createTracker != nullptr; i++)
      {
        XrHandTrackerCreateInfoEXT trackerInfo = {
            XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
        trackerInfo.hand = i == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT;
        trackerInfo.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
        const XrResult result = createTracker(
            session,
            &trackerInfo,
            &hands[i].tracker);
        XR_LOG("hand tracker %u: %d", i, (int)result);
      }
    }
  }

  void createActions()
  {
    hands[0].path = pathOf("/user/hand/left");
    hands[1].path = pathOf("/user/hand/right");
    XrActionSetCreateInfo setInfo = {XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy(setInfo.actionSetName, "rive");
    strcpy(setInfo.localizedActionSetName, "Rive");
    if (failed(
            xrCreateActionSet(instance, &setInfo, &actionSet),
            "xrCreateActionSet"))
    {
      return;
    }
    aimAction = makeAction("aim", XR_ACTION_TYPE_POSE_INPUT);
    gripAction = makeAction("grip", XR_ACTION_TYPE_POSE_INPUT);
    selectAction = makeAction("select", XR_ACTION_TYPE_FLOAT_INPUT);
    squeezeAction = makeAction("squeeze", XR_ACTION_TYPE_FLOAT_INPUT);
    stickAction = makeAction("stick", XR_ACTION_TYPE_VECTOR2F_INPUT);
    const char* buttonNames[4] =
        {"stick_press", "primary", "secondary", "menu"};
    for (uint32_t bit = 0; bit < 4; bit++)
    {
      buttonActions[bit] = makeAction(
          buttonNames[bit],
          XR_ACTION_TYPE_BOOLEAN_INPUT);
    }
    hapticAction = makeAction("haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT);

    auto suggest = [&](const char* profile,
                       const char* select,
                       const char* squeeze,
                       bool touch = false) {
      std::vector<XrActionSuggestedBinding> bindings;
      if (touch)
      {
        // A touch controller's stick, face buttons and motor. Only the left
        // one's menu button is the app's.
        auto bind = [&](XrAction action, const char* path) {
          bindings.push_back({action, pathOf(path)});
        };
        for (const std::string hand : {"/user/hand/left", "/user/hand/right"})
        {
          bind(stickAction, (hand + "/input/thumbstick").c_str());
          bind(buttonActions[0], (hand + "/input/thumbstick/click").c_str());
          bind(hapticAction, (hand + "/output/haptic").c_str());
        }
        bind(buttonActions[1], "/user/hand/left/input/x/click");
        bind(buttonActions[2], "/user/hand/left/input/y/click");
        bind(buttonActions[3], "/user/hand/left/input/menu/click");
        bind(buttonActions[1], "/user/hand/right/input/a/click");
        bind(buttonActions[2], "/user/hand/right/input/b/click");
      }
      for (const char* hand : {"/user/hand/left", "/user/hand/right"})
      {
        const std::string base = hand;
        bindings.push_back(
            {aimAction, pathOf((base + "/input/aim/pose").c_str())});
        bindings.push_back(
            {gripAction, pathOf((base + "/input/grip/pose").c_str())});
        bindings.push_back({selectAction, pathOf((base + select).c_str())});
        if (squeeze != nullptr)
        {
          bindings.push_back({squeezeAction, pathOf((base + squeeze).c_str())});
        }
      }
      XrInteractionProfileSuggestedBinding suggested = {
          XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
      suggested.interactionProfile = pathOf(profile);
      suggested.countSuggestedBindings = (uint32_t)bindings.size();
      suggested.suggestedBindings = bindings.data();
      const XrResult result = xrSuggestInteractionProfileBindings(
          instance,
          &suggested);
      XR_LOG("bindings for %s: %d", profile, (int)result);
    };
    suggest(
        "/interaction_profiles/khr/simple_controller",
        "/input/select/click",
        nullptr);
    suggest(
        "/interaction_profiles/oculus/touch_controller",
        "/input/trigger/value",
        "/input/squeeze/value",
        true);
    if (handInteraction)
    {
      suggest(
          "/interaction_profiles/ext/hand_interaction_ext",
          "/input/pinch_ext/value",
          "/input/grasp_ext/value");
    }
  }

  gpu::RenderTarget* viewTarget(uint32_t slot) override
  {
    return slot < 2 && ensureEyes() ? acquire(eyes[slot]) : nullptr;
  }

  rcp<ore::TextureView> viewDepth(uint32_t slot) override
  {
    if (slot == 2)
    {
      return ensureStereo() ? stereo.depth : nullptr;
    }
    return slot < 2 && ensureEyes() ? eyes[slot].depth : nullptr;
  }

  bool multiview() const override
  {
    auto* ore = graphics ? graphics->ore : nullptr;
    return ore != nullptr && ore->features().multiview;
  }

  rcp<ore::TextureView> viewLayers(uint32_t slot) override
  {
    if (slot == 2)
    {
      stereoStale = false;
    }
    return slot == 2 && ensureStereo() && take(stereo)
               ? stereo.layered[stereo.current]
               : nullptr;
  }

  void finish(uint32_t drawn, void* commandBuffer, bool held) override
  {
    gpu::VulkanContext*
        vk = graphics->renderContext
                 ->static_impl_cast<gpu::RenderContextVulkanImpl>()
                 ->vulkanContext();
    for (uint32_t i = 0; i < 2; i++)
    {
      EyeSwapchain& eye = eyes[i];
      if (eye.acquired && eye.target->targetLastAccess() != kAttachment)
      {
        eye.target->updateLastAccess(vk->simpleImageMemoryBarrier(
            (VkCommandBuffer)commandBuffer,
            eye.target->targetLastAccess(),
            kAttachment,
            eye.images[eye.current]));
      }
      // Each view is shown with the pose it was drawn for.
      if ((drawn & (1u << i)) != 0)
      {
        shown[i] = current.located[i];
        shownValid[i] = true;
      }
    }
    if (panel.acquired && panel.target->targetLastAccess() != kAttachment)
    {
      panel.target->updateLastAccess(vk->simpleImageMemoryBarrier(
          (VkCommandBuffer)commandBuffer,
          panel.target->targetLastAccess(),
          kAttachment,
          panel.images[panel.current]));
    }
    // A frame that drew the eyes together shows those, whatever else it
    // drew one at a time.
    if ((drawn & 4) != 0)
    {
      stereoShown = stereoValid = true;
      stereoPoses[0] = current.located[0];
      stereoPoses[1] = current.located[1];
    }
    else if ((drawn & 3) != 0)
    {
      stereoShown = false;
    }
    // Held views go back as they were, with the poses they were drawn for,
    // which is the same as a frame that was not drawn at all.
    drewViews = (drawn & 7) != 0;
    finished = drewViews || !held;
  }

  static constexpr gpu::vkutil::ImageAccess kAttachment = {
      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  bool frameOpen = false;

  // A swapchain of the runtime's and its images.
  bool openSwapchain(
      EyeSwapchain& chain,
      uint32_t width,
      uint32_t height,
      uint32_t layers,
      bool foveated = false)
  {
    XrSwapchainCreateInfo createInfo = {XR_TYPE_SWAPCHAIN_CREATE_INFO};
    createInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT |
                            XR_SWAPCHAIN_USAGE_SAMPLED_BIT |
                            XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT |
                            XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    createInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
    const VkFormat viewFormats[] = {
        VK_FORMAT_R8G8B8A8_SRGB,
        VK_FORMAT_R8G8B8A8_UNORM};
    XrVulkanSwapchainFormatListCreateInfoKHR formatInfo = {
        XR_TYPE_VULKAN_SWAPCHAIN_FORMAT_LIST_CREATE_INFO_KHR};
    formatInfo.viewFormatCount = 2;
    formatInfo.viewFormats = viewFormats;
    if (srgbSwapchains)
    {
      // Mutable so the image may be viewed as the plain format, which the
      // format list, where the runtime has it, also names.
      createInfo.format = VK_FORMAT_R8G8B8A8_SRGB;
      createInfo.usageFlags |= XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
      if (formatList)
      {
        createInfo.next = &formatInfo;
      }
    }
    // The runtime makes a fragment density map beside each image.
    XrSwapchainCreateInfoFoveationFB foveationInfo = {
        XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB};
    foveationInfo
        .flags = XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB;
    foveated = foveated && canFoveate();
    if (foveated)
    {
      foveationInfo.next = const_cast<void*>(createInfo.next);
      createInfo.next = &foveationInfo;
    }
    createInfo.sampleCount = 1;
    createInfo.width = width;
    createInfo.height = height;
    createInfo.faceCount = 1;
    createInfo.arraySize = layers;
    createInfo.mipCount = 1;
    if (failed(
            xrCreateSwapchain(session, &createInfo, &chain.swapchain),
            "xrCreateSwapchain"))
    {
      return false;
    }
    uint32_t imageCount = 0;
    xrEnumerateSwapchainImages(chain.swapchain, 0, &imageCount, nullptr);
    std::vector<XrSwapchainImageVulkanKHR> images(
        imageCount,
        {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
    std::vector<XrSwapchainImageFoveationVulkanFB> maps(
        imageCount,
        {XR_TYPE_SWAPCHAIN_IMAGE_FOVEATION_VULKAN_FB});
    for (uint32_t i = 0; i < imageCount && foveated; i++)
    {
      images[i].next = &maps[i];
    }
    xrEnumerateSwapchainImages(
        chain.swapchain,
        imageCount,
        &imageCount,
        (XrSwapchainImageBaseHeader*)images.data());
    rive_vkb::VulkanDevice* device = graphics->device;
    auto createImageView = device->loadDeviceFunc<PFN_vkCreateImageView>(
        "vkCreateImageView");
    for (uint32_t i = 0; i < imageCount; i++)
    {
      chain.images.push_back(images[i].image);
      VkImageView map = VK_NULL_HANDLE;
      if (foveated && maps[i].image != VK_NULL_HANDLE)
      {
        VkImageViewCreateInfo viewInfo = {
            VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = maps[i].image;
        viewInfo.viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                       : VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = VK_FORMAT_R8G8_UNORM;
        viewInfo
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
        createImageView(device->vkDevice(), &viewInfo, nullptr, &map);
      }
      chain.densityMaps.push_back(map);
    }
    XR_LOG(
        "swapchain of %u layers, %u images, density map %ux%u",
        layers,
        imageCount,
        foveated && imageCount != 0 ? maps[0].width : 0,
        foveated && imageCount != 0 ? maps[0].height : 0);
    return true;
  }

  bool canFoveate() const
  {
    return hasFoveation && graphics &&
           graphics->device->vulkanFeatures().fragmentDensityMap;
  }

  uint32_t foveation() const override { return stereo.foveation; }

  // Tells the runtime how far to foveate the swapchain of both eyes, once
  // for each change of what scripts ask.
  void decideFoveation()
  {
    const uint32_t level = preferredFoveation();
    if (!stereoFoveated || level == stereo.foveationAsked)
    {
      return;
    }
    waitForLane();
    stereo.foveationAsked = level;
    auto createProfile = function<PFN_xrCreateFoveationProfileFB>(
        "xrCreateFoveationProfileFB");
    auto destroyProfile = function<PFN_xrDestroyFoveationProfileFB>(
        "xrDestroyFoveationProfileFB");
    auto update = function<PFN_xrUpdateSwapchainFB>("xrUpdateSwapchainFB");
    if (createProfile == nullptr || destroyProfile == nullptr ||
        update == nullptr)
    {
      return;
    }
    // XrFoveationLevelFB counts as scripts do: none, low, medium, high.
    XrFoveationLevelProfileCreateInfoFB levelInfo = {
        XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB};
    levelInfo.level = (XrFoveationLevelFB)level;
    levelInfo.dynamic = XR_FOVEATION_DYNAMIC_DISABLED_FB;
    XrFoveationProfileCreateInfoFB profileInfo = {
        XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB};
    profileInfo.next = &levelInfo;
    XrFoveationProfileFB profile = XR_NULL_HANDLE;
    if (failed(
            createProfile(session, &profileInfo, &profile),
            "xrCreateFoveationProfileFB"))
    {
      return;
    }
    XrSwapchainStateFoveationFB state = {XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB};
    state.profile = profile;
    const XrResult result = update(
        stereo.swapchain,
        (XrSwapchainStateBaseHeaderFB*)&state);
    destroyProfile(profile);
    XR_LOG("foveation %u: %d", level, (int)result);
    if (XR_SUCCEEDED(result))
    {
      stereo.foveation = level;
    }
  }

  // A swapchain of the runtime's, each image wrapped for our renderer.
  bool makeSwapchain(EyeSwapchain& chain, uint32_t width, uint32_t height)
  {
    if (!openSwapchain(chain, width, height, 1))
    {
      return false;
    }
    rive_vkb::VulkanDevice* device = graphics->device;
    auto createImageView = device->loadDeviceFunc<PFN_vkCreateImageView>(
        "vkCreateImageView");
    for (VkImage image : chain.images)
    {
      VkImageViewCreateInfo viewInfo = {
          VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      viewInfo.image = image;
      viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
      viewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
      viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      VkImageView view = VK_NULL_HANDLE;
      if (createImageView(device->vkDevice(), &viewInfo, nullptr, &view) !=
          VK_SUCCESS)
      {
        XR_ERROR("vkCreateImageView failed for a swapchain's image");
        return false;
      }
      chain.views.push_back(view);
    }
    chain.target = graphics->renderContext
                       ->static_impl_cast<gpu::RenderContextVulkanImpl>()
                       ->makeRenderTarget(
                           width,
                           height,
                           VK_FORMAT_R8G8B8A8_UNORM,
                           VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                               VK_IMAGE_USAGE_SAMPLED_BIT |
                               VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                               VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    return true;
  }

  // Takes the swapchain's next image for this frame, once. False when the
  // runtime gives none.
  bool take(EyeSwapchain& chain)
  {
    if (chain.swapchain == XR_NULL_HANDLE || !frameOpen)
    {
      return false;
    }
    if (chain.acquired)
    {
      return true;
    }
    XrSwapchainImageWaitInfo waitInfo = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    waitInfo.timeout = XR_INFINITE_DURATION;
    const auto asked = std::chrono::steady_clock::now();
    chain.waiting = chain.waiting || !failed(
                                         xrAcquireSwapchainImage(
                                             chain.swapchain,
                                             nullptr,
                                             &chain.current),
                                         "xrAcquireSwapchainImage");
    if (chain.waiting)
    {
      chain.acquired = !failed(
          xrWaitSwapchainImage(chain.swapchain, &waitInfo),
          "xrWaitSwapchainImage");
      chain.waiting = !chain.acquired;
    }
    takeMsTotal += std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - asked)
                       .count();
    return chain.acquired;
  }

  // Points the swapchain's render target at this frame's image. Null when
  // the runtime gives none.
  gpu::RenderTarget* acquire(EyeSwapchain& chain)
  {
    const bool taken = chain.acquired;
    if (!take(chain))
    {
      return nullptr;
    }
    if (!taken)
    {
      // The runtime hands an image over ready to be drawn into, and wants
      // it back the same way.
      chain.target->setTargetImageView(
          chain.views[chain.current],
          chain.images[chain.current],
          kAttachment);
    }
    return chain.target.get();
  }

  // The swapchain of both eyes, with each image and a depth image wrapped
  // as array textures for a multiview pass.
  bool ensureStereo()
  {
    if (stereo.swapchain != XR_NULL_HANDLE || stereoFailed)
    {
      return !stereoFailed;
    }
    auto* ore = static_cast<ore::ContextVulkan*>(graphics->ore);
    ore::TextureDesc desc{};
    desc.width = viewWidth;
    desc.height = viewHeight;
    desc.depthOrArrayLayers = 2;
    desc.type = ore::TextureType::array2D;
    desc.renderTarget = true;
    desc.numMipmaps = 1;
    ore::TextureViewDesc view{};
    view.dimension = ore::TextureViewDimension::array2D;
    view.mipCount = 1;
    view.layerCount = 2;
    // A foveated swapchain costs the runtime a quarter of a millisecond a
    // frame at any level, so only a file that asked by now gets one.
    stereoFailed = !openSwapchain(
        stereo,
        viewWidth,
        viewHeight,
        2,
        current.foveation != 0);
    if (stereoFailed)
    {
      return false;
    }
    stereoFoveated = !stereo.densityMaps.empty() &&
                     stereo.densityMaps[0] != VK_NULL_HANDLE;
    stereoMade = true;
    desc.format = ore::TextureFormat::rgba8unorm;
    desc.label = "xr_views";
    for (VkImage image : stereo.images)
    {
      rcp<ore::Texture> texture = ore->wrapAttachmentImage(
          image,
          desc,
          stereo.densityMaps[stereo.layered.size()]);
      view.texture = texture.get();
      stereo.layered.push_back(ore->makeTextureView(view));
      stereoFailed = stereoFailed || stereo.layered.back() == nullptr;
    }
    desc.format = ore::TextureFormat::depth32float;
    desc.label = "xr_views_depth";
    if (auto texture = ore->makeTexture(desc))
    {
      view.texture = texture.get();
      stereo.depth = ore->makeTextureView(view);
    }
    stereoFailed = stereoFailed || stereo.depth == nullptr;
    XR_LOG(
        "made a swapchain of both eyes, %zu images, ok %d",
        stereo.images.size(),
        (int)!stereoFailed);
    return !stereoFailed;
  }

  // The headset's compositor shows this image itself, which is sharper than
  // laying the panel into the views.
  gpu::RenderTarget* panelTarget(uint32_t width, uint32_t height) override
  {
    if (panel.swapchain == XR_NULL_HANDLE && frameOpen && !panelFailed)
    {
      panelWidth = width;
      panelHeight = height;
      panelFailed = !makeSwapchain(panel, width, height);
      if (panelFailed)
      {
        closeSwapchain(panel);
      }
    }
    return width == panelWidth && height == panelHeight ? acquire(panel)
                                                        : nullptr;
  }

  void showPanel(const XRPanelState& state, bool drawn) override
  {
    shownPanel = state;
    panelHasImage = panelHasImage || drawn;
  }

  // Made paused: it is turned on once the file has said what it wants.
  void createPassthrough()
  {
    PFN_xrCreatePassthroughFB create = nullptr;
    PFN_xrCreatePassthroughLayerFB createLayer = nullptr;
    xrGetInstanceProcAddr(
        instance,
        "xrCreatePassthroughFB",
        (PFN_xrVoidFunction*)&create);
    xrGetInstanceProcAddr(
        instance,
        "xrCreatePassthroughLayerFB",
        (PFN_xrVoidFunction*)&createLayer);
    XrPassthroughCreateInfoFB createInfo = {XR_TYPE_PASSTHROUGH_CREATE_INFO_FB};
    if (create == nullptr || createLayer == nullptr ||
        XR_FAILED(create(session, &createInfo, &passthrough)))
    {
      passthrough = XR_NULL_HANDLE;
      return;
    }
    XrPassthroughLayerCreateInfoFB layerInfo = {
        XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB};
    layerInfo.passthrough = passthrough;
    layerInfo.flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB;
    layerInfo.purpose = XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB;
    const XrResult result = createLayer(session, &layerInfo, &passthroughLayer);
    XR_LOG("passthrough layer: %d", (int)result);
    if (XR_FAILED(result))
    {
      passthrough = XR_NULL_HANDLE;
    }
  }

  // The size and format of the eyes' images, as the runtime recommends them.
  bool createEyes()
  {
    XrViewConfigurationView configs[2] = {
        {XR_TYPE_VIEW_CONFIGURATION_VIEW},
        {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    uint32_t count = 0;
    if (failed(
            xrEnumerateViewConfigurationViews(
                instance,
                system,
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                2,
                &count,
                configs),
            "xrEnumerateViewConfigurationViews") ||
        count != 2)
    {
      return false;
    }
    viewWidth = configs[0].recommendedImageRectWidth;
    viewHeight = configs[0].recommendedImageRectHeight;

    uint32_t formatCount = 0;
    xrEnumerateSwapchainFormats(session, 0, &formatCount, nullptr);
    std::vector<int64_t> formats(formatCount);
    xrEnumerateSwapchainFormats(
        session,
        formatCount,
        &formatCount,
        formats.data());
    bool hasUnorm = false;
    bool hasSrgb = false;
    std::string offered;
    for (int64_t format : formats)
    {
      hasUnorm = hasUnorm || format == VK_FORMAT_R8G8B8A8_UNORM;
      hasSrgb = hasSrgb || format == VK_FORMAT_R8G8B8A8_SRGB;
      offered += " " + std::to_string(format);
    }
    // The compositor treats a plain image as linear and brightens it, so the
    // swapchain is sRGB and written through a plain view to keep our values.
    // RIVE_XR_PLAIN_SWAPCHAINS trades that for a compositor's faster path.
    const bool plain = hasUnorm &&
                       getenv("RIVE_XR_PLAIN_SWAPCHAINS") != nullptr;
    const bool encoded = hasSrgb && !plain;
    if (!encoded)
    {
      XR_ERROR(
          "%s: colors will look washed out",
          plain ? "plain swapchains asked for"
                : "no sRGB swapchain to write through");
    }
    XR_LOG(
        "views %ux%u, swapchain formats%s",
        viewWidth,
        viewHeight,
        offered.c_str());
    if (!hasUnorm && !hasSrgb)
    {
      XR_ERROR("the runtime offers no RGBA8 swapchain");
      return false;
    }

    srgbSwapchains = encoded;
    return true;
  }

  // An image for each eye, made when a file first draws them one at a time:
  // one that draws them together never needs them.
  bool ensureEyes()
  {
    if (eyes[0].swapchain != XR_NULL_HANDLE || eyesFailed)
    {
      return !eyesFailed;
    }
    auto* ore = graphics->ore;
    for (EyeSwapchain& eye : eyes)
    {
      eyesFailed = eyesFailed || !makeSwapchain(eye, viewWidth, viewHeight);
      if (ore != nullptr)
      {
        ore::TextureDesc desc{};
        desc.width = viewWidth;
        desc.height = viewHeight;
        desc.format = ore::TextureFormat::depth32float;
        desc.renderTarget = true;
        desc.numMipmaps = 1;
        desc.label = "xr_view_depth";
        if (auto texture = ore->makeTexture(desc))
        {
          ore::TextureViewDesc view{};
          view.texture = texture.get();
          view.mipCount = 1;
          view.layerCount = 1;
          eye.depth = ore->makeTextureView(view);
        }
      }
    }
    XR_LOG(
        "made two swapchains of %zu images, ok %d",
        eyes[0].images.size(),
        (int)!eyesFailed);
    return !eyesFailed;
  }

  // Reaches the runtime and asks what Vulkan it needs. Runs before any
  // graphics exist.
  bool connect(void* nativeActivity)
  {
    activity = nativeActivity;
#ifdef __ANDROID__
    // The loader finds the runtime through Java.
    ANativeActivity* android = (ANativeActivity*)activity;
    JNIEnv* env = nullptr;
    android->vm->AttachCurrentThread(&env, nullptr);

    PFN_xrInitializeLoaderKHR initializeLoader = nullptr;
    xrGetInstanceProcAddr(
        XR_NULL_HANDLE,
        "xrInitializeLoaderKHR",
        (PFN_xrVoidFunction*)&initializeLoader);
    XrLoaderInitInfoAndroidKHR loaderInfo = {
        XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
    loaderInfo.applicationVM = android->vm;
    loaderInfo.applicationContext = android->clazz;
    if (initializeLoader == nullptr ||
        failed(
            initializeLoader((XrLoaderInitInfoBaseHeaderKHR*)&loaderInfo),
            "xrInitializeLoaderKHR"))
    {
      return false;
    }
#endif

    // Hands are taken where the runtime has them.
    uint32_t offeredCount = 0;
    xrEnumerateInstanceExtensionProperties(nullptr, 0, &offeredCount, nullptr);
    std::vector<XrExtensionProperties> offered(
        offeredCount,
        {XR_TYPE_EXTENSION_PROPERTIES});
    xrEnumerateInstanceExtensionProperties(
        nullptr,
        offeredCount,
        &offeredCount,
        offered.data());
    auto has = [&](const char* name) {
      for (const XrExtensionProperties& extension : offered)
      {
        if (strcmp(extension.extensionName, name) == 0)
        {
          return true;
        }
      }
      return false;
    };
    formatList = has(XR_KHR_VULKAN_SWAPCHAIN_FORMAT_LIST_EXTENSION_NAME);
    hasPassthrough = has(XR_FB_PASSTHROUGH_EXTENSION_NAME);
    hasLocalFloor = has(XR_EXT_LOCAL_FLOOR_EXTENSION_NAME);
    hasRefreshRates = has(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    hasFoveation = has(XR_FB_FOVEATION_EXTENSION_NAME) &&
                   has(XR_FB_FOVEATION_CONFIGURATION_EXTENSION_NAME) &&
                   has(XR_FB_FOVEATION_VULKAN_EXTENSION_NAME) &&
                   has(XR_FB_SWAPCHAIN_UPDATE_STATE_EXTENSION_NAME);
    handTracking = has(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    handInteraction = has(XR_EXT_HAND_INTERACTION_EXTENSION_NAME);
    XR_LOG(
        "hand tracking %d, hand interaction %d, swapchain format list %d, "
        "passthrough %d, local floor %d",
        (int)handTracking,
        (int)handInteraction,
        (int)formatList,
        (int)hasPassthrough,
        (int)hasLocalFloor);
    std::vector<const char*> extensions = {
#ifdef __ANDROID__
        XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
#endif
        XR_KHR_VULKAN_ENABLE_EXTENSION_NAME,
    };
    if (formatList)
    {
      extensions.push_back(XR_KHR_VULKAN_SWAPCHAIN_FORMAT_LIST_EXTENSION_NAME);
    }
    if (hasPassthrough)
    {
      extensions.push_back(XR_FB_PASSTHROUGH_EXTENSION_NAME);
    }
    if (hasRefreshRates)
    {
      extensions.push_back(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    }
    if (hasFoveation)
    {
      extensions.push_back(XR_FB_FOVEATION_EXTENSION_NAME);
      extensions.push_back(XR_FB_FOVEATION_CONFIGURATION_EXTENSION_NAME);
      extensions.push_back(XR_FB_FOVEATION_VULKAN_EXTENSION_NAME);
      extensions.push_back(XR_FB_SWAPCHAIN_UPDATE_STATE_EXTENSION_NAME);
    }
    if (hasLocalFloor)
    {
      extensions.push_back(XR_EXT_LOCAL_FLOOR_EXTENSION_NAME);
    }
    if (handTracking)
    {
      extensions.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    }
    if (handInteraction)
    {
      extensions.push_back(XR_EXT_HAND_INTERACTION_EXTENSION_NAME);
    }
    XrInstanceCreateInfo createInfo = {XR_TYPE_INSTANCE_CREATE_INFO};
#ifdef __ANDROID__
    XrInstanceCreateInfoAndroidKHR androidInfo = {
        XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    androidInfo.applicationVM = android->vm;
    androidInfo.applicationActivity = android->clazz;
    createInfo.next = &androidInfo;
#endif
    strcpy(createInfo.applicationInfo.applicationName, "Rive");
    strcpy(createInfo.applicationInfo.engineName, "Rive");
    createInfo.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    createInfo.enabledExtensionCount = (uint32_t)extensions.size();
    createInfo.enabledExtensionNames = extensions.data();
    if (failed(xrCreateInstance(&createInfo, &instance), "xrCreateInstance"))
    {
      return false;
    }

    XrSystemGetInfo systemInfo = {XR_TYPE_SYSTEM_GET_INFO};
    systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (failed(xrGetSystem(instance, &systemInfo, &system), "xrGetSystem"))
    {
      return false;
    }
    XrSystemProperties properties = {XR_TYPE_SYSTEM_PROPERTIES};
    xrGetSystemProperties(instance, system, &properties);
    XR_LOG(
        "system %s, views up to %ux%u",
        properties.systemName,
        properties.graphicsProperties.maxSwapchainImageWidth,
        properties.graphicsProperties.maxSwapchainImageHeight);

    uint32_t blendCount = 0;
    xrEnumerateEnvironmentBlendModes(
        instance,
        system,
        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
        0,
        &blendCount,
        nullptr);
    displayBlends.resize(blendCount);
    xrEnumerateEnvironmentBlendModes(
        instance,
        system,
        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
        blendCount,
        &blendCount,
        displayBlends.data());
    if (displayBlends.empty())
    {
      displayBlends.push_back(XR_ENVIRONMENT_BLEND_MODE_OPAQUE);
    }
    displayBlend = displayBlends.front();
    XR_LOG("display blend mode %d of %u", (int)displayBlend, blendCount);

    PFN_xrGetVulkanGraphicsRequirementsKHR requirements = nullptr;
    PFN_xrGetVulkanInstanceExtensionsKHR getInstanceExtensions = nullptr;
    PFN_xrGetVulkanDeviceExtensionsKHR getDeviceExtensions = nullptr;
    xrGetInstanceProcAddr(
        instance,
        "xrGetVulkanGraphicsRequirementsKHR",
        (PFN_xrVoidFunction*)&requirements);
    xrGetInstanceProcAddr(
        instance,
        "xrGetVulkanInstanceExtensionsKHR",
        (PFN_xrVoidFunction*)&getInstanceExtensions);
    xrGetInstanceProcAddr(
        instance,
        "xrGetVulkanDeviceExtensionsKHR",
        (PFN_xrVoidFunction*)&getDeviceExtensions);
    if (requirements == nullptr || getInstanceExtensions == nullptr ||
        getDeviceExtensions == nullptr)
    {
      XR_ERROR("the runtime has no XR_KHR_vulkan_enable");
      return false;
    }
    // The runtime refuses a session unless this was asked first.
    XrGraphicsRequirementsVulkanKHR needs = {
        XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
    requirements(instance, system, &needs);

    instanceExtensions = namesFrom(
        [&](uint32_t capacity, uint32_t* size, char* out) {
          return getInstanceExtensions(instance, system, capacity, size, out);
        });
    deviceExtensions = namesFrom(
        [&](uint32_t capacity, uint32_t* size, char* out) {
          return getDeviceExtensions(instance, system, capacity, size, out);
        });
    for (const std::string& name : instanceExtensions)
    {
      XR_LOG("vulkan instance extension %s", name.c_str());
    }
    for (const std::string& name : deviceExtensions)
    {
      XR_LOG("vulkan device extension %s", name.c_str());
    }
    return true;
  }

  bool begin(const OpenXRGraphics& context)
  {
    graphics = context;
    floorOrigin = true;
    VkInstance vkInstance = graphics->instance->vkInstance();
    rive_vkb::VulkanDevice* device = graphics->device;

    // The context picked its own GPU. A headset has the one, but say so if
    // the runtime ever means another.
    PFN_xrGetVulkanGraphicsDeviceKHR graphicsDevice = nullptr;
    xrGetInstanceProcAddr(
        instance,
        "xrGetVulkanGraphicsDeviceKHR",
        (PFN_xrVoidFunction*)&graphicsDevice);
    VkPhysicalDevice wanted = VK_NULL_HANDLE;
    if (graphicsDevice == nullptr ||
        failed(
            graphicsDevice(instance, system, vkInstance, &wanted),
            "xrGetVulkanGraphicsDeviceKHR"))
    {
      return false;
    }
    if (wanted != device->vkPhysicalDevice())
    {
      XR_ERROR("the runtime wants a GPU other than the one the context chose");
      return false;
    }

    XrGraphicsBindingVulkanKHR binding = {XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
    binding.instance = vkInstance;
    binding.physicalDevice = device->vkPhysicalDevice();
    binding.device = device->vkDevice();
    binding.queueFamilyIndex = device->graphicsQueueFamilyIndex();
    binding.queueIndex = 0;
    XrSessionCreateInfo sessionInfo = {XR_TYPE_SESSION_CREATE_INFO};
    sessionInfo.next = &binding;
    sessionInfo.systemId = system;
    if (failed(
            xrCreateSession(instance, &sessionInfo, &session),
            "xrCreateSession"))
    {
      return false;
    }

    // The floor under where the wearer started where the runtime has that,
    // else the middle of their play area, and always where the head was.
    XrReferenceSpaceCreateInfo spaceInfo = {
        XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    spaceInfo.poseInReferenceSpace.orientation.w = 1;
    spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    if (failed(
            xrCreateReferenceSpace(session, &spaceInfo, &headSpace),
            "xrCreateReferenceSpace"))
    {
      return false;
    }
    spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR_EXT;
    if (!hasLocalFloor ||
        XR_FAILED(xrCreateReferenceSpace(session, &spaceInfo, &floorSpace)))
    {
      spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
      if (XR_FAILED(xrCreateReferenceSpace(session, &spaceInfo, &floorSpace)))
      {
        floorSpace = XR_NULL_HANDLE;
      }
    }
    origin = floorSpace != XR_NULL_HANDLE ? floorSpace : headSpace;
    floorOrigin = floorSpace != XR_NULL_HANDLE;
    if (hasPassthrough)
    {
      createPassthrough();
    }
    XR_LOG("session created");
    if (!createEyes())
    {
      return false;
    }
    createInputs();
    graphics->present(this);
    return true;
  }

  void pollEvents()
  {
    XrEventDataBuffer event = {XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance, &event) == XR_SUCCESS)
    {
      // One left over from a session since ended says nothing of this one.
      if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED &&
          ((XrEventDataSessionStateChanged*)&event)->session == session)
      {
        state = ((XrEventDataSessionStateChanged*)&event)->state;
        XR_LOG("session state %d", (int)state);
        // The session neither begins nor ends under a frame being replayed.
        waitForLane();
        if (state == XR_SESSION_STATE_READY)
        {
          XrSessionBeginInfo beginInfo = {XR_TYPE_SESSION_BEGIN_INFO};
          beginInfo.primaryViewConfigurationType =
              XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
          running = !failed(
              xrBeginSession(session, &beginInfo),
              "xrBeginSession");
          // A session begun again may have gone back to its own rate.
          askedRate = 0;
          rateDecidedFor = 0;
          // Its views are held back afresh.
          everLocated = false;
          validSince.reset();
          // The time before it is not part of its frame rate.
          restartTimes(std::chrono::steady_clock::now());
        }
        else if (state == XR_SESSION_STATE_STOPPING)
        {
          xrEndSession(session);
          running = false;
        }
        else if (
            state == XR_SESSION_STATE_EXITING ||
            state == XR_SESSION_STATE_LOSS_PENDING)
        {
          // The wearer quit, or the runtime is going away: so does the app.
          running = false;
          closeApp();
        }
      }
      else if (event.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED)
      {
        readProfiles();
      }
      else if (event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING)
      {
        // We do nothing for it yet: what scripts placed moves with it.
        const auto*
            change = (const XrEventDataReferenceSpaceChangePending*)&event;
        XR_LOG(
            "reference space %d moves, its old origin at %.2f %.2f %.2f",
            (int)change->referenceSpaceType,
            change->poseInPreviousSpace.position.x,
            change->poseInPreviousSpace.position.y,
            change->poseInPreviousSpace.position.z);
      }
      event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
  }

  // Hands the wearer back to the system.
  void closeApp()
  {
    exitRequested = true;
#ifdef __ANDROID__
    if (activity != nullptr)
    {
      ANativeActivity_finish((ANativeActivity*)activity);
    }
#endif
  }

  // Waits for the runtime's frame, which whoever replays it then begins.
  bool beginFrame()
  {
    pollEvents();
    if (!running)
    {
      // Nothing paces the loop while no session runs.
      usleep(11000);
      return false;
    }
    {
      // A runtime need not hold a wait until the frame before it has begun,
      // and one that does not would pair the frames wrongly.
      std::unique_lock<std::mutex> lock(laneMutex);
      laneChanged.wait(lock, [this] { return queued.empty() && !beginning; });
    }
    frame = {XR_TYPE_FRAME_STATE};
    const auto asked = std::chrono::steady_clock::now();
    const XrResult result = xrWaitFrame(session, nullptr, &frame);
    waitedAt = std::chrono::steady_clock::now();
    waitMs = std::chrono::duration<double, std::milli>(waitedAt - asked)
                 .count();
    if (result == XR_ERROR_SESSION_LOST)
    {
      running = false;
      closeApp();
    }
    if (failed(result, "xrWaitFrame"))
    {
      usleep(11000);
      return false;
    }
    static int frames = 0;
    if (frames < 3 || frames % 600 == 0)
    {
      XR_LOG(
          "frame %d shouldRender %d period %lld ns",
          frames,
          (int)frame.shouldRender,
          (long long)frame.predictedDisplayPeriod);
    }
    frames++;
    waited = true;
    return true;
  }

  // A frame waited for and never replayed is begun and ended here, behind
  // every frame queued before it.
  void endFrame()
  {
    if (!waited)
    {
      return;
    }
    waitForLane();
    beginReplay();
    endReplay();
  }

  void restartTimes(std::chrono::steady_clock::time_point now)
  {
    framesTimed = 0;
    frameMsTotal = frameMsWorst = 0;
    waitMsTotal = recordMsTotal = latchMsTotal = handMsTotal = 0;
    beginMsTotal = takeMsTotal = 0;
    reported = now;
  }

  // Releases the frame's images and ends it, on the thread that began it.
  void handBack()
  {
    // How long replaying a frame takes, from beginning the runtime's frame
    // to handing it back, beside how long the runtime made the recording
    // thread wait, how long recording took, how long handing back took and
    // the rate that came to: said every few seconds. A long hand back is a
    // runtime that waits there for the GPU.
    const auto now = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(
                          now - frameStarted)
                          .count();
    frameMsTotal += ms;
    frameMsWorst = std::max(frameMsWorst, ms);
    waitMsTotal += current.waitMs;
    recordMsTotal += current.recordMs;
    latchMsTotal += current.latchMs;
    for (EyeSwapchain* chain : {&eyes[0], &eyes[1], &stereo, &panel})
    {
      if (chain->acquired)
      {
        xrReleaseSwapchainImage(chain->swapchain, nullptr);
        chain->acquired = false;
      }
    }
    // Back to front: the room, the views, then the panel over them.
    const XrCompositionLayerBaseHeader* layers[3];
    uint32_t layerCount = 0;
    XrCompositionLayerPassthroughFB room = {
        XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB};
    room.layerHandle = passthroughLayer;
    if (current.seesRoom && current.frame.shouldRender)
    {
      layers[layerCount++] = (XrCompositionLayerBaseHeader*)&room;
    }
    // The views as they were drawn, or as they last were on a frame that
    // drew none: the runtime moves them to where the head is now.
    XrCompositionLayerProjectionView views[2] = {
        {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
        {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    for (uint32_t i = 0; i < 2; i++)
    {
      const XrView& view = stereoShown ? stereoPoses[i] : shown[i];
      views[i].pose = view.pose;
      views[i].fov = view.fov;
      views[i].subImage.swapchain = stereoShown ? stereo.swapchain
                                                : eyes[i].swapchain;
      views[i].subImage.imageArrayIndex = stereoShown ? i : 0;
      views[i].subImage.imageRect.extent = {
          (int32_t)viewWidth,
          (int32_t)viewHeight};
    }
    // Our images hold premultiplied alpha, which is what the blend flag
    // alone says.
    XrCompositionLayerProjection layer = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    layer.space = current.origin;
    layer.viewCount = 2;
    layer.views = views;
    // A frame that was drawn and put nothing in the views has nothing to
    // show. One that was not drawn at all shows the last again.
    const bool valid = stereoShown ? stereoValid
                                   : shownValid[0] && shownValid[1];
    if (valid && current.frame.shouldRender && (drewViews || !finished))
    {
      layers[layerCount++] = (XrCompositionLayerBaseHeader*)&layer;
    }
    XrCompositionLayerQuad quad = {XR_TYPE_COMPOSITION_LAYER_QUAD};
    quad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    quad.space = current.origin;
    quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad.subImage.swapchain = panel.swapchain;
    quad.subImage.imageRect.extent = {
        (int32_t)panelWidth,
        (int32_t)panelHeight};
    quad.pose.position = {
        shownPanel.position[0],
        shownPanel.position[1],
        shownPanel.position[2]};
    quad.pose.orientation = {
        shownPanel.orientation[0],
        shownPanel.orientation[1],
        shownPanel.orientation[2],
        shownPanel.orientation[3]};
    quad.size = {shownPanel.width, shownPanel.height};
    if (panelHasImage && shownPanel.visible && current.frame.shouldRender)
    {
      layers[layerCount++] = (XrCompositionLayerBaseHeader*)&quad;
    }
    XrFrameEndInfo endInfo = {XR_TYPE_FRAME_END_INFO};
    endInfo.displayTime = current.frame.predictedDisplayTime;
    endInfo.environmentBlendMode = current.blend;
    endInfo.layerCount = layerCount;
    endInfo.layers = layers;
    failed(xrEndFrame(session, &endInfo), "xrEndFrame");
    const auto done = std::chrono::steady_clock::now();
    handMsTotal += std::chrono::duration<double, std::milli>(done - now)
                       .count();
    const double sinceReport = std::chrono::duration<double>(done - reported)
                                   .count();
    if (++framesTimed == 720 || sinceReport > 10)
    {
      XR_LOG(
          "frame time mean %.2f ms, worst %.2f ms, of %.2f ms, %.2f of it "
          "beginning and %.2f taking images; waited %.2f ms; recorded in "
          "%.2f ms, %.2f of it reading poses; handed back in %.2f ms; "
          "%.1f fps",
          frameMsTotal / framesTimed,
          frameMsWorst,
          (double)current.frame.predictedDisplayPeriod * 1e-6,
          beginMsTotal / framesTimed,
          takeMsTotal / framesTimed,
          waitMsTotal / framesTimed,
          recordMsTotal / framesTimed,
          latchMsTotal / framesTimed,
          handMsTotal / framesTimed,
          framesTimed / sinceReport);
      restartTimes(done);
    }
  }

  void end()
  {
    waitForLane();
    if (graphics)
    {
      graphics->present(nullptr);
      // Frames are no longer waited for one by one, so what still draws
      // into these images is waited for here.
      graphics->finishFrames();
      for (EyeSwapchain* chain : {&eyes[0], &eyes[1], &stereo, &panel})
      {
        closeSwapchain(*chain);
      }
      panelFailed = panelHasImage = false;
      stereoFailed = stereoShown = stereoValid = eyesFailed = false;
      stereoMade = stereoFoveated = false;
      graphics.reset();
    }
    // The session takes its spaces and hand trackers with it.
    for (HandInput& hand : hands)
    {
      hand.aim = hand.grip = XR_NULL_HANDLE;
      hand.tracker = XR_NULL_HANDLE;
      hand.present = false;
    }
    shownValid[0] = shownValid[1] = false;
    everLocated = false;
    // The session takes the passthrough with it as well.
    passthrough = XR_NULL_HANDLE;
    passthroughLayer = XR_NULL_HANDLE;
    seesRoom = modeDecided = false;
    for (XrSpace* each : {&floorSpace, &headSpace})
    {
      if (*each != XR_NULL_HANDLE)
      {
        xrDestroySpace(*each);
        *each = XR_NULL_HANDLE;
      }
    }
    origin = XR_NULL_HANDLE;
    if (session != XR_NULL_HANDLE)
    {
      xrDestroySession(session);
      session = XR_NULL_HANDLE;
    }
    running = false;
    state = XR_SESSION_STATE_UNKNOWN;
  }
};

OpenXRSession* OpenXRSession::get() { return g_session; }

void OpenXRSession::begin(const OpenXRGraphics& graphics)
{
  if (m_impl->begin(graphics))
  {
    return;
  }
  // Nothing would reach the wearer's eyes, so hand them back to the system.
  XR_ERROR("no session, closing");
  m_impl->end();
  m_impl->closeApp();
}

bool OpenXRSession::beginFrame() { return m_impl->beginFrame(); }
bool OpenXRSession::shouldRender() const
{
  return m_impl->waited && m_impl->frame.shouldRender;
}
void OpenXRSession::endFrame() { m_impl->endFrame(); }
void OpenXRSession::end() { m_impl->end(); }
bool OpenXRSession::exitRequested() const { return m_impl->exitRequested; }

void OpenXRSession::disconnect()
{
  if (g_unused != XR_NULL_HANDLE)
  {
    xrDestroyInstance(g_unused);
    g_unused = XR_NULL_HANDLE;
  }
  if (g_session == nullptr)
  {
    return;
  }
  Impl* old = g_session->m_impl;
  old->end();
  xrDestroyInstance(old->instance);
  delete old;
  delete g_session;
  g_session = nullptr;
}

bool OpenXRSession::connect(void* activity, OpenXRVulkanNeeds* needs)
{
  // An instance belongs to the activity it was made for, and a launch into
  // a process Android kept brings a new one.
  disconnect();
  auto* impl = new Impl();
  if (!impl->connect(activity))
  {
    g_unused = impl->instance;
    delete impl;
#ifdef __ANDROID__
    disconnect();
#endif
    return false;
  }
  g_session = new OpenXRSession(impl);
  needs->instanceExtensions = impl->instanceExtensions;
  needs->deviceExtensions = impl->deviceExtensions;
  needs->fragmentDensityMap = impl->hasFoveation;
  return true;
}
} // namespace rive

#endif
