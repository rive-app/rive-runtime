/*
 * Copyright 2026 Rive
 */

// For a head mounted host that draws the flat panel into each view itself.

#ifndef _RIVE_CMD_XR_PANEL_HPP_
#define _RIVE_CMD_XR_PANEL_HPP_

#include "rive/factory.hpp"
#include "rive/math/raw_path.hpp"
#include "rive/renderer.hpp"
#include "rive/xr/xr_host.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace rive::cmd
{
// A position and a unit quaternion, x y z w.
struct XRPose
{
  float position[3];
  float orientation[4];

  static XRPose of(const float position[3], const float orientation[4])
  {
    return {
        {position[0], position[1], position[2]},
        {orientation[0], orientation[1], orientation[2], orientation[3]}};
  }

  void rotate(const float in[3], float out[3]) const
  {
    const float* q = orientation;
    const float tx = q[1] * in[2] - q[2] * in[1] + q[3] * in[0];
    const float ty = q[2] * in[0] - q[0] * in[2] + q[3] * in[1];
    const float tz = q[0] * in[1] - q[1] * in[0] + q[3] * in[2];
    out[0] = in[0] + 2 * (q[1] * tz - q[2] * ty);
    out[1] = in[1] + 2 * (q[2] * tx - q[0] * tz);
    out[2] = in[2] + 2 * (q[0] * ty - q[1] * tx);
  }

  // A point of this pose's own space, in the space the pose is given in.
  void toParent(const float in[3], float out[3]) const
  {
    rotate(in, out);
    for (int i = 0; i < 3; i++)
    {
      out[i] += position[i];
    }
  }

  // The other way.
  void toLocal(const float in[3], float out[3]) const
  {
    const float moved[3] = {
        in[0] - position[0],
        in[1] - position[1],
        in[2] - position[2]};
    const XRPose inverse = {
        {0, 0, 0},
        {-orientation[0], -orientation[1], -orientation[2], orientation[3]}};
    inverse.rotate(moved, out);
  }

  // `child` is given in this pose's space; the result is in this pose's
  // parent space.
  XRPose compose(const XRPose& child) const
  {
    XRPose out;
    toParent(child.position, out.position);
    const float* a = orientation;
    const float* b = child.orientation;
    out.orientation[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    out.orientation[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    out.orientation[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    out.orientation[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    return out;
  }
};

// A panel shown on a surface of a fixed shape, such as a window or a canvas,
// keeps that shape, fitted in the size the host or a script gave it.
inline void fitPanel(XRPanelState& panel, float aspect)
{
  panel.width = std::min(panel.width, panel.height * aspect);
  panel.height = panel.width / aspect;
}

// Where the line from `from` through `through` meets the panel, as a point 0
// to 1 from its top left. False when the line misses or starts behind it.
inline bool xrPanelHit(
    const XRPose& panel,
    float width,
    float height,
    const float from[3],
    const float through[3],
    float out[2])
{
  float start[3];
  float towards[3];
  panel.toLocal(from, start);
  panel.toLocal(through, towards);
  const float fall = start[2] - towards[2];
  if (start[2] <= 0 || fall <= 0)
  {
    return false;
  }
  const float reach = start[2] / fall;
  out[0] = (start[0] + (towards[0] - start[0]) * reach) / width + 0.5f;
  out[1] = 0.5f - (start[1] + (towards[1] - start[1]) * reach) / height;
  return out[0] >= 0 && out[0] <= 1 && out[1] >= 0 && out[1] <= 1;
}

// Where one input points on the panel. `x` and `y` run 0 to 1 from the
// panel's top left.
struct XRPanelPointer
{
  bool over = false;
  float x = 0;
  float y = 0;
  bool pressed = false;
};

// `panel` is in the world and the shape it is shown.
inline XRPanelPointer xrPanelPointer(
    const XRPanelState& panel,
    const XRInputState& input)
{
  XRPanelPointer pointer;
  const XRPose aim = XRPose::of(input.aimPosition, input.aimOrientation);
  const float ahead[3] = {0, 0, -1};
  float through[3];
  float point[2];
  aim.toParent(ahead, through);
  if (panel.visible && input.hasAim &&
      xrPanelHit(
          XRPose::of(panel.position, panel.orientation),
          panel.width,
          panel.height,
          aim.position,
          through,
          point))
  {
    pointer.over = true;
    pointer.x = point[0];
    pointer.y = point[1];
    pointer.pressed = input.select > 0.5f;
  }
  return pointer;
}

// Every input's pointer. Panel events follow the hand that last pressed, so
// two hands never fight over one mouse.
struct XRPanelPointers
{
  std::vector<XRPanelPointer> all;
  uint32_t primary = 0;

  void latch(const XRPanelState& panel, const XRHost& host)
  {
    // Nothing points at a hidden panel, and a host asks its headset for the
    // inputs that are read.
    all.resize(panel.visible ? host.inputCount() : 0);
    for (uint32_t i = 0; i < all.size(); i++)
    {
      all[i] = xrPanelPointer(panel, host.input(i));
    }
    const bool leads = primary < all.size() && all[primary].over;
    const bool held = leads && all[primary].pressed;
    // A hand that was pressing lets go where it was before another takes
    // over, so a drag off the panel is not finished under the other hand.
    const bool letGo = m_held && !held;
    m_held = held;
    if (held || letGo)
    {
      m_leaving = letGo && !leads;
      return;
    }
    m_leaving = false;
    for (uint32_t i = 0; i < all.size(); i++)
    {
      // A press takes over; with none, the first hand pointing leads.
      const bool leading = primary < all.size() && all[primary].over;
      if (all[i].over && (all[i].pressed || !leading))
      {
        primary = i;
        if (all[i].pressed)
        {
          m_held = true;
          break;
        }
      }
    }
  }

  // What the panel's pointer events follow this frame.
  XRPanelPointer events() const
  {
    return primary < all.size() && !m_leaving ? all[primary] : XRPanelPointer{};
  }

private:
  bool m_held = false;
  bool m_leaving = false;
};

// The host's own mark of where the wearer points, for a file that draws
// none: a pale dot with a dark rim, smaller while pressed.
class XRPanelCursor
{
public:
  // The renderer's origin is the image's top left, `width` pixels across.
  // Draws nothing when the cursor is off or nothing points at the panel.
  void draw(
      Renderer* renderer,
      Factory* factory,
      const XRPanelState& panel,
      const XRPanelPointer& pointer,
      float width,
      float height)
  {
    if (!panel.cursor || !pointer.over || panel.width <= 0)
    {
      return;
    }
    if (m_dot == nullptr)
    {
      RawPath circle;
      circle.addOval({-1, -1, 1, 1});
      m_dot = factory->makeRenderPath(circle, FillRule::nonZero);
      m_rim = factory->makeRenderPaint();
      m_rim->color(0xC0101010);
      m_fill = factory->makeRenderPaint();
      m_fill->color(0xFFFFFFFF);
    }
    // The rim is 12 mm in radius on the panel, whatever its size in pixels.
    const float radius = 0.012f / panel.width * width;
    renderer->save();
    renderer->translate(pointer.x * width, pointer.y * height);
    renderer->scale(radius, radius);
    renderer->drawPath(m_dot.get(), m_rim.get());
    const float inner = pointer.pressed ? 0.45f : 0.7f;
    renderer->scale(inner, inner);
    renderer->drawPath(m_dot.get(), m_fill.get());
    renderer->restore();
  }

private:
  rcp<RenderPath> m_dot;
  rcp<RenderPaint> m_rim;
  rcp<RenderPaint> m_fill;
};

// One view looking at the panel. Points of the panel and of the view's image
// both run 0 to 1 from their top left.
class XRPanelSight
{
public:
  XRPanelSight(const XRPanelState& panel, const XRViewState& view)
      : m_panel(XRPose::of(panel.position, panel.orientation))
      , m_eye(XRPose::of(view.position, view.orientation))
      , m_width(panel.width)
      , m_height(panel.height)
      , m_left(tanf(view.fovLeft))
      , m_right(tanf(view.fovRight))
      , m_up(tanf(view.fovUp))
      , m_down(tanf(view.fovDown))
  {
    m_panel.toLocal(m_eye.position, m_eyeOnPanel);
    // Depth runs straight across the panel, so its corners are the extremes.
    m_shown = panel.visible && m_eyeOnPanel[2] > 0;
    for (int corner = 0; corner < 4 && m_shown; corner++)
    {
      float seen[3];
      see((float)(corner & 1), (float)(corner >> 1), seen);
      // The panel is not of the scene, so the scene's near plane does not
      // cut it: only a corner at or behind the eye does.
      m_shown = -seen[2] > 0.01f;
    }
  }

  // False when the panel is hidden, faces away or reaches behind the eye.
  bool shown() const { return m_shown; }

  // Where a point of the panel lands in the view's image.
  void toEye(float u, float v, float out[2]) const
  {
    float seen[3];
    see(u, v, seen);
    out[0] = (seen[0] / -seen[2] - m_left) / (m_right - m_left);
    out[1] = (m_up - seen[1] / -seen[2]) / (m_up - m_down);
  }

  // The point of the panel seen at a point of the view's image. False when
  // that line of sight misses it.
  bool toPanel(float x, float y, float out[2]) const
  {
    const float seen[3] = {
        m_left + x * (m_right - m_left),
        m_up - y * (m_up - m_down),
        -1};
    float along[3];
    m_eye.toParent(seen, along);
    return m_shown &&
           xrPanelHit(m_panel, m_width, m_height, m_eye.position, along, out);
  }

private:
  // A point of the panel in the eye's own space.
  void see(float u, float v, float seen[3]) const
  {
    const float onPanel[3] = {(u - 0.5f) * m_width, (0.5f - v) * m_height, 0};
    float world[3];
    m_panel.toParent(onPanel, world);
    m_eye.toLocal(world, seen);
  }

  XRPose m_panel;
  XRPose m_eye;
  float m_width;
  float m_height;
  float m_left;
  float m_right;
  float m_up;
  float m_down;
  float m_eyeOnPanel[3];
  bool m_shown;
};

// The wearer's head: midway between the views, turned as the first is.
inline XRPose xrHeadPose(const XRHost& host)
{
  const uint32_t count = host.viewCount();
  const XRViewState first = host.view(0);
  XRPose head = XRPose::of(first.position, first.orientation);
  for (uint32_t i = 1; i < count; i++)
  {
    const XRViewState view = host.view(i);
    for (int axis = 0; axis < 3; axis++)
    {
      head.position[axis] += view.position[axis];
    }
  }
  for (float& axis : head.position)
  {
    axis /= (float)count;
  }
  return head;
}

// What a host remembers of where it put the panel, new for each session.
struct XRPanelPlacement
{
  bool done = false;
  bool followsHead = false;
};

// Places a panel no script has placed, ahead of where the wearer first looked
// and level with the floor. Placed again only when followsHead changes.
inline void xrPlacePanel(
    XRPanelState& state,
    const XRHost& host,
    XRPanelPlacement& placement)
{
  if (!state.sized)
  {
    state.width = 1.6f;
    state.height = 0.9f;
  }
  if (state.placed || host.viewCount() == 0 ||
      (placement.done && placement.followsHead == state.followsHead))
  {
    return;
  }
  placement.done = true;
  placement.followsHead = state.followsHead;
  const float ahead[3] = {0, -0.2f, -1.5f};
  const float unturned[4] = {0, 0, 0, 1};
  if (state.followsHead)
  {
    memcpy(state.position, ahead, sizeof(ahead));
    memcpy(state.orientation, unturned, sizeof(unturned));
    return;
  }
  const XRPose head = xrHeadPose(host);
  const float forward[3] = {0, 0, -1};
  float facing[3];
  head.rotate(forward, facing);
  const float turn = atan2f(-facing[0], -facing[2]) * 0.5f;
  const XRPose level = {
      {head.position[0], head.position[1], head.position[2]},
      {0, sinf(turn), 0, cosf(turn)}};
  level.toParent(ahead, state.position);
  memcpy(state.orientation, level.orientation, sizeof(state.orientation));
}

// The panel in world space even when it follows the head, fitted to `aspect`.
inline XRPanelState xrWorldPanel(const XRHost& host, float aspect)
{
  XRPanelState shown = host.panel();
  fitPanel(shown, aspect);
  if (shown.followsHead && host.viewCount() != 0)
  {
    const XRPose world = xrHeadPose(host).compose(
        XRPose::of(shown.position, shown.orientation));
    memcpy(shown.position, world.position, sizeof(shown.position));
    memcpy(shown.orientation, world.orientation, sizeof(shown.orientation));
  }
  return shown;
}

// The renderer cannot draw a quad in perspective, so the panel is a grid fine
// enough to read true.
class XRPanelMesh
{
public:
  // The renderer's origin is the top left of the view's `width` by `height`
  // image. `slot` is the view's number.
  void draw(
      Renderer* renderer,
      Factory* factory,
      const RenderImage* image,
      const XRPanelSight& sight,
      float width,
      float height,
      uint32_t slot)
  {
    if (!sight.shown())
    {
      return;
    }
    ensure(factory, slot);
    float points[kVertices * 2];
    float* point = points;
    for (uint32_t row = 0; row <= kGrid; row++)
    {
      for (uint32_t column = 0; column <= kGrid; column++, point += 2)
      {
        sight.toEye((float)column / kGrid, (float)row / kGrid, point);
        point[0] *= width;
        point[1] *= height;
      }
    }
    memcpy(m_positions[slot]->map(), points, sizeof(points));
    m_positions[slot]->unmap();
    renderer->drawImageMesh(
        image,
        ImageSampler::LinearClamp(),
        m_positions[slot],
        m_uvs,
        m_triangles,
        kVertices,
        kIndices,
        BlendMode::srcOver,
        1);
  }

private:
  static constexpr uint32_t kGrid = 16;
  static constexpr uint32_t kVertices = (kGrid + 1) * (kGrid + 1);
  static constexpr uint32_t kIndices = kGrid * kGrid * 6;

  void ensure(Factory* factory, uint32_t slot)
  {
    if (m_positions.size() <= slot)
    {
      m_positions.resize(slot + 1);
    }
    if (m_positions[slot] == nullptr)
    {
      m_positions[slot] = factory->makeRenderBuffer(
          RenderBufferType::vertex,
          RenderBufferFlags::none,
          kVertices * 2 * sizeof(float));
    }
    if (m_uvs != nullptr)
    {
      return;
    }
    m_uvs = factory->makeRenderBuffer(
        RenderBufferType::vertex,
        RenderBufferFlags::mappedOnceAtInitialization,
        kVertices * 2 * sizeof(float));
    auto* uv = static_cast<float*>(m_uvs->map());
    for (uint32_t row = 0; row <= kGrid; row++)
    {
      for (uint32_t column = 0; column <= kGrid; column++)
      {
        *uv++ = (float)column / kGrid;
        *uv++ = (float)row / kGrid;
      }
    }
    m_uvs->unmap();
    m_triangles = factory->makeRenderBuffer(
        RenderBufferType::index,
        RenderBufferFlags::mappedOnceAtInitialization,
        kIndices * sizeof(uint16_t));
    auto* index = static_cast<uint16_t*>(m_triangles->map());
    for (uint32_t row = 0; row < kGrid; row++)
    {
      for (uint32_t column = 0; column < kGrid; column++)
      {
        const uint16_t corner = (uint16_t)(row * (kGrid + 1) + column);
        const uint16_t below = corner + kGrid + 1;
        *index++ = corner;
        *index++ = corner + 1;
        *index++ = below;
        *index++ = corner + 1;
        *index++ = below + 1;
        *index++ = below;
      }
    }
    m_triangles->unmap();
  }

  std::vector<rcp<RenderBuffer>> m_positions;
  rcp<RenderBuffer> m_uvs;
  rcp<RenderBuffer> m_triangles;
};
} // namespace rive::cmd

#endif
