#ifndef _RIVE_SCROLL_BAR_CONSTRAINT_PROXY_HPP_
#define _RIVE_SCROLL_BAR_CONSTRAINT_PROXY_HPP_
#include <stdio.h>
#include "rive/constraints/draggable_constraint.hpp"
namespace rive
{
class ScrollBarConstraint;
class Drawable;

class ThumbDraggableProxy : public DraggableProxy
{
protected:
  ScrollBarConstraint* m_constraint;
  // The other proxy of the same bar, the track's for the thumb and the
  // thumb's for the track. They share one drag: a press on either takes it
  // over, and it ends when neither has a pointer down.
  ThumbDraggableProxy* m_partner = nullptr;
  // The group that owns this proxy, which knows the pointers down on it.
  // Its drag callbacks don't: the drag's pointer lifting ends the drag with
  // others still down.
  ListenerGroup* m_listenerGroup = nullptr;
  Vec2D m_lastPosition;
  // Whether this proxy's pointer is the one moving the thumb.
  bool m_ownsDrag = false;
  // Whether the bar has the scroll view in a scroll bar drag, kept the same
  // in both proxies.
  bool m_barDragging = false;

  void takeDrag(float timeStamp);
  void barDragging(bool value)
  {
    m_barDragging = value;
    if (m_partner != nullptr)
    {
      m_partner->m_barDragging = value;
    }
  }
  // Ends the bar's drag, unless the other proxy still has a pointer down.
  void endBarDrag();
  // Whether a pointer is down on this proxy, the drag's or not.
  bool isPressed() const;
  bool partnerPressed() const
  {
    return m_partner != nullptr && m_partner->isPressed();
  }
  bool partnerOwnsDrag() const
  {
    return m_partner != nullptr && m_partner->m_ownsDrag;
  }

public:
  ThumbDraggableProxy(ScrollBarConstraint* constraint, Drawable* hittable)
      : m_constraint(constraint)
  {
    m_hittable = hittable;
  }
  ~ThumbDraggableProxy()
  {
    if (m_partner != nullptr)
    {
      m_partner->m_partner = nullptr;
    }
  }
  static void pair(ThumbDraggableProxy* thumb, ThumbDraggableProxy* track)
  {
    thumb->m_partner = track;
    track->m_partner = thumb;
  }
  void listenerGroup(ListenerGroup* group) { m_listenerGroup = group; }
  bool isOpaque() override { return true; }
  bool startDrag(Vec2D mousePosition, float timeStamp = 0) override;
  // Measures from position on. Only a press takes the drag from the other
  // proxy: a pointer that moves to carry a drag on doesn't.
  void restartDrag(Vec2D position, float timeStamp) override;
  void pressedAgain(float timeStamp) override { takeDrag(timeStamp); }
  bool drag(Vec2D mousePosition, float timeStamp = 0) override;
  bool endDrag(Vec2D mousePosition, float timeStamp = 0) override;
  // A pointer that never drove the drag lifts without an endDrag, so the
  // bar's drag can end here too.
  void lastPointerReleased(Vec2D position, float timeStamp) override;
};

// A press on the track centres the thumb on the pointer, then the drag carries
// the thumb on as a drag of the thumb would, until the pointer lifts. A press
// while the thumb is held takes the drag over from where the thumb is. Opaque,
// so a track drawn over a scroll view doesn't also drag the view.
class TrackDraggableProxy : public ThumbDraggableProxy
{
public:
  TrackDraggableProxy(ScrollBarConstraint* constraint, Drawable* hittable)
      : ThumbDraggableProxy(constraint, hittable)
  {}
  ~TrackDraggableProxy() {}
  bool startDrag(Vec2D mousePosition, float timeStamp = 0) override;
};
} // namespace rive

#endif