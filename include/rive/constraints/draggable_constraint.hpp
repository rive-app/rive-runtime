#ifndef _RIVE_DRAGGABLE_CONSTRAINT_HPP_
#define _RIVE_DRAGGABLE_CONSTRAINT_HPP_
#include "rive/generated/constraints/draggable_constraint_base.hpp"
#include "rive/animation/state_machine_listener.hpp"
#include "rive/drawable.hpp"
#include "rive/listener_group.hpp"
#include "rive/math/vec2d.hpp"
#include "rive/process_event_result.hpp"
#include "rive/scroll_event.hpp"
#include <stdio.h>
namespace rive
{
class HitComponent;

enum class DraggableConstraintDirection : uint8_t
{
  horizontal,
  vertical,
  all
};

class DraggableProxy
{
protected:
  Drawable* m_hittable;

public:
  virtual ~DraggableProxy() {}
  virtual bool isOpaque() { return false; }
  virtual bool startDrag(Vec2D mousePosition, float timeStamp = 0) = 0;
  virtual bool drag(Vec2D mousePosition, float timeStamp = 0) = 0;
  virtual bool endDrag(Vec2D mousePosition, float timeStamp = 0) = 0;
  /// Starts the drag again at position, without the velocity it had.
  virtual void restartDrag(Vec2D position, float timeStamp)
  {
    startDrag(position, timeStamp);
  }
  /// Called after restartDrag when that came from another pointer pressing
  /// this proxy while it was already dragged, rather than from a move.
  virtual void pressedAgain(float timeStamp) {}
  /// Called once the last pointer pressed on this proxy has lifted or been
  /// cancelled, after any endDrag, whether or not it was the drag's pointer.
  virtual void lastPointerReleased(Vec2D position, float timeStamp) {}
  /// Nested drag arbitration (see DraggableConstraintListenerGroup). Only a
  /// proxy that arbitrates takes part; the rest drag as they always have.
  virtual bool arbitratesDrag() { return false; }
  /// Whether the pointer has travelled far enough to start the drag.
  virtual bool wantsDrag(Vec2D position) { return true; }
  /// The same for travel from where the proxy measures, for a view asking
  /// about another it is nested with.
  virtual bool wantsDragBy(Vec2D travel) { return true; }
  /// Travel since the last position the proxy measured from.
  virtual Vec2D dragDelta(Vec2D position) { return Vec2D(); }
  /// Whether a drag of delta would move what the proxy drags.
  virtual bool canDragBy(Vec2D delta) { return true; }
  /// Stops dragging where it is, with no velocity, and lets it settle.
  virtual void haltDrag() {}
  /// Whether this proxy would move for the event. One at its edge declines,
  /// handing the gesture to the next candidate under the cursor.
  virtual bool wantsScroll(const ScrollEvent& event) { return false; }
  /// Whether this proxy takes part in scroll gestures at all, even when it
  /// cannot move. Stops a gesture escaping to the host at the edges.
  virtual bool acceptsScroll() { return false; }

  /// Ends any scroll gesture on this proxy outright.
  virtual void cancelScroll() {}

  /// Whether a gesture still owns this proxy; the dispatcher latches on it.
  virtual bool isScrollGestureActive() { return false; }
  /// Applies a scroll event. Returns true when it moved.
  virtual bool scroll(const ScrollEvent& event, float timeStamp)
  {
    return false;
  }
  Drawable* hittable() { return m_hittable; }
};

class DraggableConstraint : public DraggableConstraintBase,
                            public ListenerGroupProvider
{
public:
  DraggableConstraint() {}
  virtual std::vector<DraggableProxy*> draggables() = 0;

  DraggableConstraintDirection direction()
  {
    return DraggableConstraintDirection(directionValue());
  }
  bool constrainsHorizontal()
  {
    auto dir = direction();
    return dir == DraggableConstraintDirection::horizontal ||
           dir == DraggableConstraintDirection::all;
  }
  bool constrainsVertical()
  {
    auto dir = direction();
    return dir == DraggableConstraintDirection::vertical ||
           dir == DraggableConstraintDirection::all;
  }
  std::vector<ListenerGroupWithTargets*> listenerGroups() override;
  std::vector<HitComponent*> hitComponents(StateMachineInstance* sm) override
  {
    return {};
  }
};

class DraggableConstraintListenerGroup : public ListenerGroup
{
public:
  DraggableConstraintListenerGroup(
      const StateMachineListener* listener,
      DraggableConstraint* constraint,
      DraggableProxy* draggable)
      : ListenerGroup(listener)
      , m_constraint(constraint)
      , m_draggable(draggable)
      , m_hasDragPointer(false)
      , m_dragRejoin(false)
      , m_dragCarried(false)
  {}
  ~DraggableConstraintListenerGroup()
  {
    delete listener();
    delete m_draggable;
  }

  void enable(int pointerId = 0) override {}
  void disable(int pointerId = 0) override {}

  DraggableConstraint* constraint() { return m_constraint; }
  DraggableProxy* scrollProxy() override { return m_draggable; }

  bool canEarlyOut(Component* drawable) override { return false; }

  bool needsDownListener(Component* drawable) override { return true; }

  bool needsUpListener(Component* drawable) override { return true; }
  ProcessEventResult processEvent(
      Component* component,
      Vec2D position,
      int pointerId,
      ListenerType hitEvent,
      PointerButton button,
      bool canHit,
      float timeStamp,
      StateMachineInstance* stateMachineInstance) override;

  bool cancelPointer(int pointerId, Vec2D position, float timeStamp) override;

  /// A pointer pressed on nested scroll views drags one of them at a time.
  /// The first view to pass its threshold owns the drag and keeps it until
  /// the pointer lifts; the rest are locked. A view at its end when the drag
  /// starts leaves it to a view around it that can move.
  ///
  /// The views follow one finger between them. A finger landing on any of
  /// them takes the drag for all of them, and they keep their roles until
  /// every finger on them has lifted: the newest finger drives whichever
  /// view the drag is with.
  enum class DragRole : uint8_t
  {
    undecided,
    owner,
    locked,
  };
  DragRole dragRole() const { return m_dragRole; }
  /// Whether this group takes part in arbitration for the pointer.
  bool arbitratesDrag(int pointerId);
  /// The component whose subtree this group's view covers.
  Component* dragScope() const;
  bool sharesDragAxis(DraggableConstraintListenerGroup* other) const;
  /// The part of a move this view answers to: travel along its own axis, or
  /// for a view that scrolls both, along the axis with more of it. A finger
  /// never travels dead straight, so the lesser part decides nothing.
  Vec2D dragMainTravel(Vec2D delta) const;
  /// Called on every other participant when one claims the drag.
  void dragClaimed();
  DraggableProxy* draggable() { return m_draggable; }
  /// Follows pointerId from its next move, for a finger that landed on a
  /// view this one is nested with. The pointer counts as pressed here too,
  /// though it may never have touched this view.
  void adoptDragPointer(int pointerId);
  /// Whether the roles were settled under a finger that has since handed
  /// the drag on.
  bool dragCarried() const { return m_dragCarried; }
  /// Whether pointerId is pressed on this view, the drag's finger or not.
  bool holdsDragPress(int pointerId);
  /// Keeps a view out of a drag that was settled before its finger landed.
  void lockDrag() { m_dragRole = DragRole::locked; }

private:
  bool isDragPointer(int pointerId) const
  {
    return m_hasDragPointer && m_dragPointerId == pointerId;
  }
  void endDragPointer()
  {
    m_hasDragPointer = false;
    m_dragRejoin = false;
    m_dragCarried = false;
    m_dragRole = DragRole::undecided;
  }
  // The drag's finger has gone with others still down: the first of them to
  // move takes the drag, in the role this view already has.
  void leaveDragPointer()
  {
    m_hasDragPointer = false;
    m_dragRejoin = false;
  }
  // Measures from position on, unless the view is locked.
  void anchorDrag(Vec2D position, float timeStamp);
  bool arbitrateDrag(
      Vec2D position,
      int pointerId,
      StateMachineInstance* stateMachineInstance);

  DraggableConstraint* m_constraint;
  DraggableProxy* m_draggable;
  // The pointer the drag follows: a proxy keeps one last position, so moves
  // from two pointers would measure the gap between them. -1 is a valid id.
  bool m_hasDragPointer : 1;
  // Set on a view handed a finger from another view's space: its next move
  // says where the finger is in this one's.
  bool m_dragRejoin : 1;
  bool m_dragCarried : 1;
  DragRole m_dragRole = DragRole::undecided;
  int m_dragPointerId = 0;
};
} // namespace rive

#endif