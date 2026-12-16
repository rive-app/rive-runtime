#ifndef _RIVE_SCROLL_CONSTRAINT_PROXY_HPP_
#define _RIVE_SCROLL_CONSTRAINT_PROXY_HPP_
#include <stdio.h>
#include "rive/constraints/draggable_constraint.hpp"
namespace rive
{
class ScrollConstraint;
class Drawable;

class ViewportDraggableProxy : public DraggableProxy
{
private:
  ScrollConstraint* m_constraint;
  Vec2D m_lastPosition;
  bool m_isDragging = false;

public:
  ViewportDraggableProxy(ScrollConstraint* constraint, Drawable* hittable)
      : m_constraint(constraint)
  {
    m_hittable = hittable;
  }
  ~ViewportDraggableProxy() {}
  bool isOpaque() override { return false; }
  bool startDrag(Vec2D mousePosition, float timeStamp = 0) override;
  bool drag(Vec2D mousePosition, float timeStamp = 0) override;
  bool endDrag(Vec2D mousePosition, float timeStamp = 0) override;
  // False while the view isn't interactive: it can't be dragged, so it must
  // not take the drag from a view that can.
  bool arbitratesDrag() override;
  bool wantsDrag(Vec2D position) override;
  bool wantsDragBy(Vec2D travel) override;
  Vec2D dragDelta(Vec2D position) override { return position - m_lastPosition; }
  bool canDragBy(Vec2D delta) override;
  void haltDrag() override;
  bool wantsScroll(const ScrollEvent& event) override;
  bool acceptsScroll() override;
  void cancelScroll() override;
  bool isScrollGestureActive() override;
  bool scroll(const ScrollEvent& event, float timeStamp) override;
};
} // namespace rive

#endif
