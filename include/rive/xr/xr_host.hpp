/*
 * Copyright 2026 Rive
 */

#ifndef _RIVE_XR_HOST_HPP_
#define _RIVE_XR_HOST_HPP_

#include <cstdint>
#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace rive
{
// The camera one view is drawn for, in the host's world space: meters, right
// handed, +Y up.
struct XRViewState
{
  enum class Eye : uint32_t
  {
    none,
    left,
    right,
  };
  Eye eye = Eye::none;
  float position[3] = {0, 0, 0};
  // Quaternion as x, y, z, w.
  float orientation[4] = {0, 0, 0, 1};
  // Half angles in radians from the view axis, left and down negative.
  float fovLeft = 0;
  float fovRight = 0;
  float fovUp = 0;
  float fovDown = 0;
  float nearZ = 0.1f;
  float farZ = 1000;
};

// A flat surface of the real room. It faces along its pose's +Z, with its
// width along +X and its height along +Y, whatever the headset's own rule.
struct XRPlaneState
{
  enum class Alignment : uint32_t
  {
    other,
    horizontalUp,
    horizontalDown,
    vertical,
  };
  // Best effort: many headsets label nothing.
  enum class Kind : uint32_t
  {
    other,
    floor,
    ceiling,
    wall,
    table,
  };
  // From 1 to under 2^24. Never reused for another surface in a session,
  // though one surface may come back under a new id after a merge or rescan.
  uint32_t id = 0;
  Alignment alignment = Alignment::other;
  Kind kind = Kind::other;
  float position[3] = {0, 0, 0};
  float orientation[4] = {0, 0, 0, 1};
  float width = 0;
  float height = 0;
};

// Where a ray first meets one of the room's planes, from its front.
struct XRPlaneHit
{
  uint32_t plane = 0;
  float distance = 0;
  float position[3] = {0, 0, 0};
  float normal[3] = {0, 0, 1};
};

// The flat panel a file's 2D content shows on during a session. Scripts ask
// and the host reads this each frame.
struct XRPanelState
{
  bool visible = true;
  // Whether the host marks where the wearer points on the panel. A script
  // that draws a cursor of its own turns this off.
  bool cursor = true;
  // The pose is then relative to the head and not to the world.
  bool followsHead = false;
  // False while the host places the panel, which then writes the pose it
  // chose so scripts can read it.
  bool placed = false;
  // False while the host sizes it, likewise.
  bool sized = false;
  // Compared and sent as bytes, so no byte is left unnamed.
  uint8_t unused[3] = {0, 0, 0};
  // The panel's center. Its front faces along the pose's +Z.
  float position[3] = {0, 0, 0};
  float orientation[4] = {0, 0, 0, 1};
  // Meters.
  float width = 0;
  float height = 0;
};
static_assert(sizeof(XRPanelState) == 44, "no padding");

// Whether a panel that came from elsewhere, as off a lane's wire, can be
// taken as it is: every number finite and no size below zero.
inline bool xrPanelIsSound(const XRPanelState& panel)
{
  bool sound = panel.width >= 0 && panel.height >= 0 &&
               std::isfinite(panel.width) && std::isfinite(panel.height);
  for (float value : panel.position)
  {
    sound = sound && std::isfinite(value);
  }
  for (float value : panel.orientation)
  {
    sound = sound && std::isfinite(value);
  }
  return sound;
}

// One joint of a tracked hand, kXRJointCount per hand in OpenXR's order.
struct XRJointState
{
  float position[3] = {0, 0, 0};
  float orientation[4] = {0, 0, 0, 1};
  // How far the skin is from the joint's center, in meters.
  float radius = 0;
};
constexpr uint32_t kXRJointCount = 26;

// One thing the wearer points or grabs with: a hand, a controller, a gaze.
struct XRInputState
{
  enum class Handedness : uint32_t
  {
    none,
    left,
    right,
  };
  enum class Kind : uint32_t
  {
    other,
    hand,
    controller,
    gaze,
    screen,
  };
  Handedness handedness = Handedness::none;
  Kind kind = Kind::other;
  // A source may have no ray until it is pressed, and need not be held.
  bool hasAim = false;
  bool hasGrip = false;
  // A tracked hand also has joints, which XRHost::inputJoints answers.
  bool hasJoints = false;
  uint8_t unused = 0;
  float aimPosition[3] = {0, 0, 0};
  float aimOrientation[4] = {0, 0, 0, 1};
  float gripPosition[3] = {0, 0, 0};
  float gripOrientation[4] = {0, 0, 0, 1};
  // A pinch or trigger, and a fist or grip button, 0 to 1.
  float select = 0;
  float squeeze = 0;
  // A controller's thumbstick, right and forward positive, each -1 to 1.
  float stick[2] = {0, 0};
  enum Button : uint32_t
  {
    stickPress = 1 << 0,
    // The lower face button, A or X, and the upper, B or Y.
    primary = 1 << 1,
    secondary = 1 << 2,
    menu = 1 << 3,
  };
  uint32_t buttons = 0;
};
static_assert(sizeof(XRInputState) == 88, "no padding");

// What a head mounted host tells scripts besides the images it hands them to
// draw into. A factory with none is a flat host.
class XRHost
{
public:
  virtual ~XRHost() = default;

  enum class SessionState : uint32_t
  {
    none,
    hidden,
    visible,
    focused,
  };
  enum class BlendMode : uint32_t
  {
    opaque,
    additive,
    alphaBlend,
  };

  // Where the world's origin is. Every host has the floor under where the
  // wearer started.
  enum class Space : uint32_t
  {
    floor,
    headStart,
  };

  virtual SessionState sessionState() const = 0;
  virtual BlendMode blendMode() const = 0;
  virtual Space space() const { return Space::floor; }

  // Changes whenever the host latches new cameras, so a script reads them
  // again only then.
  virtual uint32_t frameId() const = 0;
  // When the latched frame is expected on screen, in seconds on the host's
  // clock.
  virtual double displayTime() const = 0;
  // The latched cameras, one per output slot of the host's Ore context.
  virtual uint32_t viewCount() const = 0;
  virtual XRViewState view(uint32_t index) const = 0;
  // The input sources latched with the cameras.
  virtual uint32_t inputCount() const { return 0; }
  virtual XRInputState input(uint32_t /*index*/) const { return {}; }
  // Shakes what the wearer holds: strength 0 to 1, for so many seconds, at
  // a frequency in hertz or the host's own at zero. Nothing where it cannot.
  virtual void vibrate(
      uint32_t /*index*/,
      float /*amplitude*/,
      float /*seconds*/,
      float /*frequency*/)
  {}
  // Writes an input's kXRJointCount joints. False when it has none.
  virtual bool inputJoints(uint32_t /*index*/, XRJointState* /*out*/) const
  {
    return false;
  }

  // The host builds its next latched cameras with these. Far may be infinite.
  // A pair not in order is refused.
  void setClipPlanes(float nearZ, float farZ)
  {
    if (nearZ > 0 && farZ > nearZ)
    {
      m_nearZ = nearZ;
      m_farZ = farZ;
    }
  }
  float nearZ() const { return m_nearZ; }
  float farZ() const { return m_farZ; }

  // False where scripts may look and draw and the session is another's.
  virtual bool configurable() const { return true; }

  // What the file's scripts would like the session to be, which the host
  // applies when it can. The last ask is kept; none hands it back to the host.
  void preferBlendMode(std::optional<BlendMode> mode)
  {
    m_preferredBlendMode = mode;
  }
  void preferSpace(std::optional<Space> space) { m_preferredSpace = space; }
  std::optional<BlendMode> preferredBlendMode() const
  {
    return m_preferredBlendMode;
  }
  std::optional<Space> preferredSpace() const { return m_preferredSpace; }

  // The display's refresh rate in hertz, zero where the host does not say,
  // and the rates it can run at, of which up to `room` are written.
  virtual float refreshRate() const { return 0; }
  virtual uint32_t refreshRates(float* /*out*/, uint32_t /*room*/) const
  {
    return 0;
  }
  // The rate scripts would like, which the host moves to the nearest of
  // what it has. Zero leaves it to the host. The last to ask is kept.
  void preferRefreshRate(float hertz)
  {
    if (hertz >= 0 && std::isfinite(hertz))
    {
      m_preferredRefreshRate = hertz;
    }
  }
  float preferredRefreshRate() const { return m_preferredRefreshRate; }
  // The one of `rates` nearest what scripts asked for, zero when they asked
  // for none or there are none.
  float nearestPreferredRate(const float* rates, uint32_t count) const
  {
    float nearest = 0;
    for (uint32_t i = 0; i < count && m_preferredRefreshRate > 0; i++)
    {
      if (nearest == 0 || std::abs(rates[i] - m_preferredRefreshRate) <
                              std::abs(nearest - m_preferredRefreshRate))
      {
        nearest = rates[i];
      }
    }
    return nearest;
  }

  // How far the views' edges drop in resolution, 0 for not at all to 3:
  // what scripts would like, and what the host gives, 0 where it cannot.
  static constexpr uint32_t kMostFoveation = 3;
  void preferFoveation(uint32_t level)
  {
    m_preferredFoveation = std::min(level, kMostFoveation);
  }
  uint32_t preferredFoveation() const { return m_preferredFoveation; }
  virtual uint32_t foveation() const { return 0; }

  // What the host knows of the real room. `none` where it never will.
  enum class RoomState : uint32_t
  {
    none,
    // The wearer is being asked, or the headset is starting up.
    pending,
    denied,
    // The headset wants the wearer to scan the room first.
    needsSetup,
    tracking,
    // Surfaces are known but not where they are right now.
    limited,
  };
  virtual RoomState roomState() const { return RoomState::none; }
  // Goes up whenever the set of planes changes.
  virtual uint32_t roomRevision() const { return 0; }
  virtual uint32_t planeCount() const { return 0; }
  virtual XRPlaneState plane(uint32_t /*index*/) const { return {}; }
  // Writes a plane's outer edge as x y pairs in its own pose, counter
  // clockwise, and answers how many points it has. Writes none past `room`.
  virtual uint32_t planeOutline(
      uint32_t /*index*/,
      float* /*out*/,
      uint32_t /*room*/) const
  {
    return 0;
  }
  // Has the headset walk the wearer through scanning the room.
  virtual void requestRoomSetup() {}
  // A file's scripts would like the room, so the host may ask the wearer.
  void requestRoom() { m_roomRequested = true; }
  bool roomRequested() const { return m_roomRequested; }
  // The nearest of the planes a ray meets from its front. `direction` need
  // not be unit length. False when it meets none.
  bool raycastPlanes(
      const float origin[3],
      const float direction[3],
      XRPlaneHit* hit) const;

  // A point the headset keeps fixed in the real room.
  enum class AnchorState : uint32_t
  {
    // Asked for and not yet placed.
    pending,
    tracked,
    // Out of sight for now.
    lost,
    // Released, refused or never coming back.
    gone,
  };
  // An id for a new anchor at a pose in the current space, zero where the
  // host has none to give.
  virtual uint32_t createAnchor(
      const float /*position*/[3],
      const float /*orientation*/[4])
  {
    return 0;
  }
  // Writes where a tracked anchor is now.
  virtual AnchorState anchor(
      uint32_t /*id*/,
      float /*position*/[3],
      float /*orientation*/[4]) const
  {
    return AnchorState::gone;
  }
  virtual void releaseAnchor(uint32_t /*id*/) {}

  XRPanelState& panel() { return m_panel; }
  const XRPanelState& panel() const { return m_panel; }

  // For a host about to load another file: forgets what its scripts asked.
  void clearPreferences()
  {
    m_preferredBlendMode.reset();
    m_preferredSpace.reset();
    m_preferredRefreshRate = 0;
    m_preferredFoveation = 0;
    m_roomRequested = false;
    m_nearZ = 0.1f;
    m_farZ = 1000;
    m_panel = {};
  }

private:
  std::optional<BlendMode> m_preferredBlendMode;
  std::optional<Space> m_preferredSpace;
  XRPanelState m_panel;
  float m_preferredRefreshRate = 0;
  uint32_t m_preferredFoveation = 0;
  bool m_roomRequested = false;
  float m_nearZ = 0.1f;
  float m_farZ = 1000;
};

// What a host said at one latch, copied for scripts that run where the host
// is not: on a lane's own thread or in its process.
class XRHostSnapshot : public XRHost
{
public:
  SessionState state = SessionState::none;
  BlendMode blend = BlendMode::opaque;
  Space origin = Space::floor;
  uint32_t frame = 0;
  double time = 0;
  bool configures = true;
  std::vector<XRViewState> views;
  std::vector<XRInputState> inputs;
  // kXRJointCount for every input, whether or not it has any.
  std::vector<XRJointState> joints;

  void copy(const XRHost& from)
  {
    state = from.sessionState();
    blend = from.blendMode();
    origin = from.space();
    frame = from.frameId();
    time = from.displayTime();
    views.resize(from.viewCount());
    for (uint32_t i = 0; i < views.size(); i++)
    {
      views[i] = from.view(i);
    }
    inputs.resize(from.inputCount());
    joints.resize(inputs.size() * kXRJointCount);
    for (uint32_t i = 0; i < inputs.size(); i++)
    {
      inputs[i] = from.input(i);
      inputs[i].hasJoints = from.inputJoints(
          i,
          joints.data() + i * kXRJointCount);
    }
  }

  bool configurable() const override { return configures; }
  SessionState sessionState() const override { return state; }
  BlendMode blendMode() const override { return blend; }
  Space space() const override { return origin; }
  uint32_t frameId() const override { return frame; }
  double displayTime() const override { return time; }
  uint32_t viewCount() const override { return (uint32_t)views.size(); }
  XRViewState view(uint32_t index) const override { return views[index]; }
  uint32_t inputCount() const override { return (uint32_t)inputs.size(); }
  XRInputState input(uint32_t index) const override { return inputs[index]; }
  bool inputJoints(uint32_t index, XRJointState* out) const override
  {
    if (!inputs[index].hasJoints)
    {
      return false;
    }
    std::copy_n(joints.data() + index * kXRJointCount, kXRJointCount, out);
    return true;
  }
};
inline bool XRHost::raycastPlanes(
    const float origin[3],
    const float direction[3],
    XRPlaneHit* hit) const
{
  // A unit quaternion x y z w turning a vector.
  auto turn = [](const float q[4], float x, float y, float z, float out[3]) {
    const float tx = 2 * (q[1] * z - q[2] * y);
    const float ty = 2 * (q[2] * x - q[0] * z);
    const float tz = 2 * (q[0] * y - q[1] * x);
    out[0] = x + q[3] * tx + (q[1] * tz - q[2] * ty);
    out[1] = y + q[3] * ty + (q[2] * tx - q[0] * tz);
    out[2] = z + q[3] * tz + (q[0] * ty - q[1] * tx);
  };
  auto dot = [](const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  };
  const float length = std::sqrt(dot(direction, direction));
  if (!(length > 0))
  {
    return false;
  }
  const float along[3] = {
      direction[0] / length,
      direction[1] / length,
      direction[2] / length};
  bool found = false;
  std::vector<float> outline;
  const uint32_t count = planeCount();
  for (uint32_t i = 0; i < count; i++)
  {
    const XRPlaneState surface = plane(i);
    float normal[3], right[3], up[3];
    turn(surface.orientation, 0, 0, 1, normal);
    const float facing = dot(along, normal);
    // From behind or edge on, a surface is not there to be hit.
    if (!(facing < -1e-6f))
    {
      continue;
    }
    const float to[3] = {
        surface.position[0] - origin[0],
        surface.position[1] - origin[1],
        surface.position[2] - origin[2]};
    const float distance = dot(to, normal) / facing;
    if (!(distance >= 0) || (found && distance >= hit->distance))
    {
      continue;
    }
    const float at[3] = {
        origin[0] + along[0] * distance,
        origin[1] + along[1] * distance,
        origin[2] + along[2] * distance};
    const float from[3] = {
        at[0] - surface.position[0],
        at[1] - surface.position[1],
        at[2] - surface.position[2]};
    turn(surface.orientation, 1, 0, 0, right);
    turn(surface.orientation, 0, 1, 0, up);
    const float x = dot(from, right);
    const float y = dot(from, up);
    // Its outline where it has one, or an L shaped floor would be hit
    // inside its walls. Else its rectangle.
    const uint32_t points = planeOutline(i, nullptr, 0);
    bool inside = std::abs(x) <= surface.width / 2 &&
                  std::abs(y) <= surface.height / 2;
    if (points >= 3)
    {
      outline.resize(points * 2);
      planeOutline(i, outline.data(), points);
      inside = false;
      for (uint32_t a = 0, b = points - 1; a < points; b = a++)
      {
        const float ax = outline[a * 2], ay = outline[a * 2 + 1];
        const float bx = outline[b * 2], by = outline[b * 2 + 1];
        if ((ay > y) != (by > y) && x < (bx - ax) * (y - ay) / (by - ay) + ax)
        {
          inside = !inside;
        }
      }
    }
    if (!inside)
    {
      continue;
    }
    found = true;
    hit->plane = surface.id;
    hit->distance = distance;
    std::copy_n(at, 3, hit->position);
    std::copy_n(normal, 3, hit->normal);
  }
  return found;
}

} // namespace rive

#endif
