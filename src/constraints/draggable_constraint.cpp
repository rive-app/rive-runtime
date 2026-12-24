#include "rive/animation/state_machine_instance.hpp"
#include <cmath>
#include "rive/animation/state_machine_listener_single.hpp"
#include "rive/component.hpp"
#include "rive/constraints/draggable_constraint.hpp"

using namespace rive;

std::vector<ListenerGroupWithTargets*> DraggableConstraint::listenerGroups()
{
  std::vector<ListenerGroupWithTargets*> result;
  for (auto dragProxy : draggables())
  {
    auto listener = new StateMachineListenerSingle();
    listener->listenerTypeValue(
        static_cast<uint32_t>(ListenerType::componentProvided));
    auto* listenerGroup = new DraggableConstraintListenerGroup(
        listener,
        this,
        dragProxy);
    auto hittable = dragProxy->hittable();
    if (hittable != nullptr && hittable->is<Component>())
    {
      auto* target = new HitTarget(
          hittable->as<Component>(),
          dragProxy->isOpaque());
      auto* groupWithTargets = new ListenerGroupWithTargets(
          listenerGroup,
          std::vector<HitTarget*>{target});
      result.push_back(groupWithTargets);
    }
  }
  return result;
}

// Cancellation clears the phase before processEvent sees the release, so the
// drag ends here. A remaining finger can take over on its next move.
bool DraggableConstraintListenerGroup::cancelPointer(
    int pointerId,
    Vec2D position,
    float timeStamp)
{
  auto pointer = findPointerData(pointerId);
  bool wasDown = pointer != nullptr &&
                 pointer->phase == GestureClickPhase::down;
  bool wasDragging = ListenerGroup::cancelPointer(
      pointerId,
      position,
      timeStamp);
  if (wasDown)
  {
    const bool dragPointer = isDragPointer(pointerId);
    if (dragPointer)
    {
      // Discard release velocity, but let bounds and snap physics settle.
      m_draggable->restartDrag(position, timeStamp);
      m_draggable->endDrag(position, timeStamp);
    }
    // As for a lift: the roles hold until the last finger has gone.
    if (!hasPressedPointerOtherThan(pointerId))
    {
      endDragPointer();
      m_draggable->lastPointerReleased(position, timeStamp);
    }
    else if (dragPointer)
    {
      leaveDragPointer();
    }
  }
  return wasDragging;
}

bool DraggableConstraintListenerGroup::arbitratesDrag(int pointerId)
{
  if (!isDragPointer(pointerId) || !m_draggable->arbitratesDrag())
  {
    return false;
  }
  auto pointer = findPointerData(pointerId);
  return pointer != nullptr && pointer->phase == GestureClickPhase::down;
}

bool DraggableConstraintListenerGroup::holdsDragPress(int pointerId)
{
  if (!m_draggable->arbitratesDrag())
  {
    return false;
  }
  auto pointer = findPointerData(pointerId);
  return pointer != nullptr && pointer->phase == GestureClickPhase::down;
}

Component* DraggableConstraintListenerGroup::dragScope() const
{
  auto hittable = m_draggable->hittable();
  if (hittable != nullptr && hittable->isProxy())
  {
    return hittable->hittableComponent();
  }
  return hittable;
}

bool DraggableConstraintListenerGroup::sharesDragAxis(
    DraggableConstraintListenerGroup* other) const
{
  return (m_constraint->constrainsHorizontal() &&
          other->m_constraint->constrainsHorizontal()) ||
         (m_constraint->constrainsVertical() &&
          other->m_constraint->constrainsVertical());
}

Vec2D DraggableConstraintListenerGroup::dragMainTravel(Vec2D delta) const
{
  switch (m_constraint->direction())
  {
    case DraggableConstraintDirection::horizontal:
      return Vec2D(delta.x, 0.0f);
    case DraggableConstraintDirection::vertical:
      return Vec2D(0.0f, delta.y);
    case DraggableConstraintDirection::all:
      return std::abs(delta.x) >= std::abs(delta.y) ? Vec2D(delta.x, 0.0f)
                                                    : Vec2D(0.0f, delta.y);
  }
  return delta;
}

void DraggableConstraintListenerGroup::dragClaimed()
{
  // It may have been caught past its end by the press.
  m_draggable->haltDrag();
  m_dragRole = DragRole::locked;
}

void DraggableConstraintListenerGroup::anchorDrag(
    Vec2D position,
    float timeStamp)
{
  if (m_dragRole != DragRole::locked)
  {
    m_draggable->restartDrag(position, timeStamp);
  }
}

void DraggableConstraintListenerGroup::adoptDragPointer(int pointerId)
{
  // A view nothing was decided for stays with the finger pressed on it. It
  // may be a sibling of the view the new finger landed on, in a machine a
  // claim from that view never reaches, and would be dragged alongside it.
  if (isDragPointer(pointerId) || m_dragRole == DragRole::undecided)
  {
    return;
  }
  auto pointer = pointerData(pointerId);
  if (pointer->phase != GestureClickPhase::down)
  {
    pointer->phase = GestureClickPhase::down;
    pointer->button = PointerButton::primary;
    pointer->hasDragged = false;
  }
  m_hasDragPointer = true;
  m_dragPointerId = pointerId;
  m_dragRejoin = true;
  m_dragCarried = true;
}

// Decides whether the drag pointer's move drags this view, for a view that
// arbitrates with the ones it is nested with. False leaves the view still.
bool DraggableConstraintListenerGroup::arbitrateDrag(
    Vec2D position,
    int pointerId,
    StateMachineInstance* stateMachineInstance)
{
  if (m_dragRole != DragRole::undecided)
  {
    return m_dragRole == DragRole::owner;
  }
  if (!m_draggable->wantsDrag(position) ||
      stateMachineInstance
          ->deferDrag(pointerId, this, m_draggable->dragDelta(position)))
  {
    return false;
  }
  m_dragRole = DragRole::owner;
  stateMachineInstance->claimDrag(pointerId, this);
  return true;
}

ProcessEventResult DraggableConstraintListenerGroup::processEvent(
    Component* component,
    Vec2D position,
    int pointerId,
    ListenerType hitEvent,
    PointerButton button,
    bool canHit,
    float timeStamp,
    StateMachineInstance* stateMachineInstance)
{
  if ((hitEvent == ListenerType::down || hitEvent == ListenerType::up) &&
      button != PointerButton::primary)
  {
    return ProcessEventResult::none;
  }
  auto pointer = pointerData(pointerId);
  auto prevPhase = pointer->phase;
  bool hadDragged = pointer->hasDragged;
  // Dispatches the dragEnd for a pointer that had dragged and is now released.
  ListenerGroup::processEvent(
      component,
      position,
      pointerId,
      hitEvent,
      button,
      canHit,
      timeStamp,
      stateMachineInstance);
  // With another finger down, the drag's finger leaving ends the drag with no
  // velocity, and the first other finger to move takes it. A lone exit ends
  // nothing: it also comes for a pointer passing under something drawn above.
  if (hitEvent == ListenerType::exit && isDragPointer(pointerId) &&
      pointer->phase == GestureClickPhase::down)
  {
    if (hasPressedPointerOtherThan(pointerId))
    {
      m_draggable->restartDrag(position, timeStamp);
      m_draggable->endDrag(position, timeStamp);
      leaveDragPointer();
    }
  }
  else if (
      prevPhase == GestureClickPhase::down &&
      (pointer->phase == GestureClickPhase::clicked ||
       pointer->phase == GestureClickPhase::out))
  {
    // The roles hold until the last finger lifts.
    bool othersDown = hasPressedPointerOtherThan(pointerId);
    if (isDragPointer(pointerId))
    {
      if (othersDown)
      {
        m_draggable->restartDrag(position, timeStamp);
      }
      m_draggable->endDrag(position, timeStamp);
    }
    if (!othersDown)
    {
      endDragPointer();
      m_draggable->lastPointerReleased(position, timeStamp);
    }
    else if (isDragPointer(pointerId))
    {
      leaveDragPointer();
    }
    if (hadDragged)
    {
      return ProcessEventResult::scroll;
    }
  }
  else if (
      prevPhase != GestureClickPhase::down &&
      pointer->phase == GestureClickPhase::down)
  {
    // The newest finger takes the drag, from where it lands, and for the
    // views this one is nested with too. Nothing is decided again: only a
    // press with no drag to take starts over.
    auto owner = m_hasDragPointer && m_dragPointerId != pointerId
                     ? findPointerData(m_dragPointerId)
                     : nullptr;
    if (owner != nullptr && owner->phase == GestureClickPhase::down)
    {
      int from = m_dragPointerId;
      anchorDrag(position, timeStamp);
      m_draggable->pressedAgain(timeStamp);
      m_dragCarried = m_dragCarried || m_dragRole != DragRole::undecided;
      if (m_draggable->arbitratesDrag())
      {
        stateMachineInstance->passDrag(from, pointerId, this);
      }
    }
    else
    {
      m_draggable->startDrag(position, timeStamp);
      endDragPointer();
    }
    m_hasDragPointer = true;
    m_dragPointerId = pointerId;
    m_dragRejoin = false;
  }
  else if (
      hitEvent == ListenerType::down && m_dragRejoin &&
      isDragPointer(pointerId) && pointer->phase == GestureClickPhase::down)
  {
    // Handed this finger by a view its press reached first: it landed here
    // as well, so this is where it is.
    m_dragRejoin = false;
    anchorDrag(position, timeStamp);
  }
  else if (
      hitEvent == ListenerType::move &&
      pointer->phase == GestureClickPhase::down)
  {
    auto owner = m_hasDragPointer ? findPointerData(m_dragPointerId) : nullptr;
    if (owner == nullptr || owner->phase != GestureClickPhase::down)
    {
      m_hasDragPointer = true;
      m_dragPointerId = pointerId;
      m_dragRejoin = false;
      // The roles were kept for this finger, but it may not be down on the
      // view that had the drag: that one ended with the finger that left.
      // A view kept locked for it would never move again.
      if (m_dragRole == DragRole::locked &&
          !stateMachineInstance->dragOwnedAround(pointerId, this))
      {
        m_dragRole = DragRole::undecided;
        m_dragCarried = false;
      }
      anchorDrag(position, timeStamp);
      owner = pointer;
    }
    // Another finger that moves while the view scrolls stops pressing.
    bool hasDragged = false;
    if (m_dragPointerId != pointerId)
    {
      hasDragged = owner->hasDragged;
    }
    else if (m_dragRejoin)
    {
      m_dragRejoin = false;
      anchorDrag(position, timeStamp);
    }
    else
    {
      hasDragged = (!m_draggable->arbitratesDrag() ||
                    arbitrateDrag(position, pointerId, stateMachineInstance)) &&
                   m_draggable->drag(position, timeStamp);
    }
    if (hasDragged)
    {
      if (!pointer->hasDragged)
      {
        stateMachineInstance->dragStart(position, timeStamp, false, pointerId);
        pointer->hasDragged = true;
      }
      return ProcessEventResult::scroll;
    }
  }
  return ProcessEventResult::none;
}
