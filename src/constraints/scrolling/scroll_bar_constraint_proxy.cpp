#include "rive/constraints/scrolling/scroll_bar_constraint.hpp"
#include "rive/constraints/scrolling/scroll_bar_constraint_proxy.hpp"
#include "rive/math/vec2d.hpp"

using namespace rive;

void ThumbDraggableProxy::takeDrag(float timeStamp)
{
  m_ownsDrag = true;
  if (m_partner != nullptr)
  {
    m_partner->m_ownsDrag = false;
  }
  barDragging(true);
  auto scroll = m_constraint->scrollConstraint();
  if (scroll == nullptr)
  {
    return;
  }
  scroll->isScrollBarDragging(true);
  if (scroll->physics() != nullptr)
  {
    scroll->physics()->accumulate(Vec2D(), timeStamp);
  }
}

bool ThumbDraggableProxy::isPressed() const
{
  return m_listenerGroup != nullptr && m_listenerGroup->hasPressedPointer();
}

bool ThumbDraggableProxy::startDrag(Vec2D mousePosition, float timeStamp)
{
  m_lastPosition = mousePosition;
  takeDrag(timeStamp);
  return true;
}

void ThumbDraggableProxy::restartDrag(Vec2D position, float timeStamp)
{
  m_lastPosition = position;
  if (!partnerOwnsDrag())
  {
    takeDrag(timeStamp);
  }
}

bool ThumbDraggableProxy::drag(Vec2D mousePosition, float timeStamp)
{
  if (!m_ownsDrag)
  {
    // A press on the other proxy took the drag over: this pointer moves
    // the thumb again only once that one has lifted.
    if (partnerOwnsDrag())
    {
      m_lastPosition = mousePosition;
      return true;
    }
    takeDrag(timeStamp);
  }
  m_constraint->dragThumb(
      m_constraint->trackDelta(m_lastPosition, mousePosition),
      timeStamp);
  m_lastPosition = mousePosition;
  return true;
}

void ThumbDraggableProxy::endBarDrag()
{
  // The drag goes on while the other proxy still has a pointer down.
  if (!m_barDragging || partnerPressed())
  {
    return;
  }
  barDragging(false);
  auto scroll = m_constraint->scrollConstraint();
  if (scroll == nullptr)
  {
    return;
  }
  scroll->isScrollBarDragging(false);
  scroll->clearVelocity();
}

bool ThumbDraggableProxy::endDrag(Vec2D mousePosition, float timeStamp)
{
  m_ownsDrag = false;
  endBarDrag();
  return true;
}

void ThumbDraggableProxy::lastPointerReleased(Vec2D position, float timeStamp)
{
  m_ownsDrag = false;
  endBarDrag();
}

bool TrackDraggableProxy::startDrag(Vec2D mousePosition, float timeStamp)
{
  // With the thumb held, this press takes the drag over rather than moving
  // the thumb to it, as another finger on the thumb would.
  if (!partnerPressed())
  {
    m_constraint->centerThumbAt(mousePosition);
  }
  return ThumbDraggableProxy::startDrag(mousePosition, timeStamp);
}
