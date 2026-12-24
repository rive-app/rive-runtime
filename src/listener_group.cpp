#include "rive/animation/listener_invocation.hpp"
#include "rive/animation/state_machine_listener.hpp"
#include "rive/constraints/scrolling/scroll_bar_constraint.hpp"
#include "rive/constraints/scrolling/scroll_constraint.hpp"
#include "rive/listener_group.hpp"
#include "rive/profiler/rive_profile.hpp"
#include "rive/scripted/scripted_drawable.hpp"
#include "rive/scripted/scripted_layout.hpp"
#include "rive/scripted/scripted_transition.hpp"

using namespace rive;

ListenerGroup::~ListenerGroup()
{
  for (auto& pointerData : m_pointers)
  {
    delete pointerData.second;
  }
  for (auto& pointerData : m_pointersPool)
  {
    delete pointerData;
  }
}

_PointerData* ListenerGroup::pointerData(int id)
{
  if (m_pointers.find(id) == m_pointers.end())
  {
    if (m_pointersPool.size() > 0)
    {
      m_pointers[id] = m_pointersPool.back();
      m_pointersPool.pop_back();
    }
    else
    {
      m_pointers[id] = new _PointerData();
    }
  }
  return m_pointers[id];
}

void ListenerGroup::hover(int id)
{
  auto pointer = pointerData(id);
  // A disabled group's hover stays what its listeners last saw, as reset
  // leaves it, so the move that turns it back on can report what changed
  // meanwhile, enters included.
  if (pointer->phase == GestureClickPhase::disabled)
  {
    return;
  }
  pointer->isHovered = true;
}

void ListenerGroup::reset(int pointerId)
{
  m_isOpaqueHit = false;
  auto pointer = pointerData(pointerId);
  if (pointer->phase != GestureClickPhase::disabled)
  {
    m_isConsumed = false;
    pointer->isPrevHovered = pointer->isHovered;
    pointer->isHovered = false;
  }
  if (pointer->phase == GestureClickPhase::clicked)
  {
    pointer->phase = GestureClickPhase::out;
  }
}

_PointerData* ListenerGroup::findPointerData(int id)
{
  auto itr = m_pointers.find(id);
  return itr == m_pointers.end() ? nullptr : itr->second;
}

bool ListenerGroup::hasPressedPointer()
{
  for (auto& entry : m_pointers)
  {
    if (entry.second->phase == GestureClickPhase::down)
    {
      return true;
    }
  }
  return false;
}

bool ListenerGroup::hasPressedPointerOtherThan(int pointerId)
{
  for (auto& entry : m_pointers)
  {
    if (entry.first != pointerId &&
        entry.second->phase == GestureClickPhase::down)
    {
      return true;
    }
  }
  return false;
}

// Ends any gesture this pointer has in flight, for when the contents the group
// lives in stop existing mid-gesture (an artboard collapsed to a 0 scale).
// Being occluded doesn't do this -- a drag has to survive the pointer passing
// over other targets -- but content that isn't there can't hold a press.
//
// The dragEnd is reported rather than dispatched: StateMachineInstance::dragEnd
// re-enters updateListeners, which resets every group's phase, so dispatching
// from here would make the groups cancelled after this one look like they had
// nothing in flight and strand their state.
bool ListenerGroup::cancelPointer(
    int pointerId,
    Vec2D position,
    float timeStamp)
{
  auto pointer = findPointerData(pointerId);
  if (pointer == nullptr)
  {
    return false;
  }
  // disabled is disablePointerEvents' sticky state; it clears on enable().
  if (pointer->phase == GestureClickPhase::disabled ||
      pointer->phase == GestureClickPhase::out)
  {
    return false;
  }
  bool wasDragging = pointer->hasDragged &&
                     pointer->phase == GestureClickPhase::down;
  pointer->phase = GestureClickPhase::out;
  pointer->hasDragged = false;
  return wasDragging;
}

void ListenerGroup::cancelPointers(
    Vec2D position,
    float timeStamp,
    std::vector<std::pair<int, PointerButton>>& dragEnded)
{
  for (auto& entry : m_pointers)
  {
    auto button = entry.second->button;
    if (!cancelPointer(entry.first, position, timeStamp))
    {
      continue;
    }
    bool alreadyEnded = false;
    for (auto& ended : dragEnded)
    {
      if (ended.first == entry.first)
      {
        alreadyEnded = true;
        break;
      }
    }
    if (!alreadyEnded)
    {
      dragEnded.emplace_back(entry.first, button);
    }
  }
}

void ListenerGroup::releaseEvent(int pointerId)
{
  if (m_pointers.find(pointerId) != m_pointers.end())
  {
    // Reset pointer data before caching it
    auto pointerData = m_pointers[pointerId];
    if (pointerData->phase == GestureClickPhase::disabled &&
        m_disabledPointers > 0)
    {
      m_disabledPointers--;
    }
    pointerData->isHovered = false;
    pointerData->isPrevHovered = false;
    pointerData->hasDragged = false;
    pointerData->phase = GestureClickPhase::out;
    auto previousPosition = pointerData->previousPosition();
    previousPosition->x = 0;
    previousPosition->y = 0;

    m_pointersPool.push_back(m_pointers[pointerId]);
    m_pointers.erase(pointerId);
  }
}

void ListenerGroup::releaseAllPointers()
{
  while (!m_pointers.empty())
  {
    releaseEvent(m_pointers.begin()->first);
  }
}

void ListenerGroup::enable(int pointerId)
{
  auto pointer = pointerData(pointerId);
  if (pointer->phase == GestureClickPhase::disabled && m_disabledPointers > 0)
  {
    m_disabledPointers--;
  }
  pointer->phase = GestureClickPhase::out;
}

void ListenerGroup::disable(int pointerId)
{
  auto pointer = pointerData(pointerId);
  if (pointer->phase != GestureClickPhase::disabled)
  {
    m_disabledPointers++;
  }
  pointer->phase = GestureClickPhase::disabled;
  consume();
}

bool ListenerGroup::canEarlyOut(Component* drawable)
{
  return !(
      m_listener->hasListener(ListenerType::enter) ||
      m_listener->hasListener(ListenerType::exit) ||
      m_listener->hasListener(ListenerType::move) ||
      m_listener->hasListener(ListenerType::drag));
}

bool ListenerGroup::needsDownListener(Component* drawable)
{
  return m_listener->hasListener(ListenerType::down) ||
         m_listener->hasListener(ListenerType::click) ||
         m_listener->hasListener(ListenerType::drag);
}

bool ListenerGroup::needsUpListener(Component* drawable)
{
  return m_listener->hasListener(ListenerType::up) ||
         m_listener->hasListener(ListenerType::click) ||
         m_listener->hasListener(ListenerType::drag);
}

ProcessEventResult ListenerGroup::processEvent(
    Component* component,
    Vec2D position,
    int pointerId,
    ListenerType hitEvent,
    PointerButton button,
    bool canHit,
    float timeStamp,
    StateMachineInstance* stateMachineInstance)
{
  // Because each group is tested individually for its hover state, a
  // group could be marked "incorrectly" as hovered at this point. But
  // once we iterate each element in the drawing order, that group can be
  // occluded by an opaque target on top  of it. So although it is hovered
  // in isolation, it shouldn't be considered as hovered in the full
  // context. In this case, we unhover the group so it is not marked as
  // previously hovered.
  auto pointer = pointerData(pointerId);
  auto prevPhase = pointer->phase;
  if (!canHit && pointer->isHovered)
  {
    pointer->isHovered = false;
  }

  bool isGroupHovered = canHit ? pointer->isHovered : false;
  bool hoverChange = pointer->isPrevHovered != isGroupHovered;
  // If hover has changes, it means that the element is hovered for the
  // first time. Previous positions need to be reset to avoid jumps.
  auto previousPosition = pointer->previousPosition();
  if (hoverChange && isGroupHovered)
  {
    previousPosition->x = position.x;
    previousPosition->y = position.y;
  }

  // Handle click gesture phases. A click gesture has two phases.
  // First one attached to a pointer down actions, second one attached to
  // a pointer up action. Both need to act on a shape of the listener
  // group.
  if (isGroupHovered)
  {
    if (hitEvent == ListenerType::down)
    {
      if (pointer->phase != GestureClickPhase::down)
      {
        pointer->phase = GestureClickPhase::down;
        pointer->button = button;
      }
    }
    else if (
        hitEvent == ListenerType::up &&
        pointer->phase == GestureClickPhase::down && pointer->button == button)
    {
      pointer->phase = GestureClickPhase::clicked;
    }
  }
  else
  {
    if ((hitEvent == ListenerType::down || hitEvent == ListenerType::up) &&
        (pointer->phase != GestureClickPhase::down ||
         pointer->button == button))
    {
      pointer->phase = GestureClickPhase::out;
    }
  }
  if (prevPhase == GestureClickPhase::down &&
      (pointer->phase == GestureClickPhase::clicked ||
       pointer->phase == GestureClickPhase::out) &&
      pointer->hasDragged)
  {
    stateMachineInstance
        ->dragEnd(position, timeStamp, pointerId, pointer->button);
    pointer->hasDragged = false;
  }
  auto _listener = listener();
  bool shouldPerformChanges = false;
  auto listenerTypeMatched = hitEvent;
  auto buttonMatched = button;
  // Always update hover states regardless of which specific listener type
  // we're trying to trigger.
  // If hover has changed and:
  // - it's hovering and the listener is of type enter
  // - it's not hovering and the listener is of type exit
  if (hoverChange)
  {
    if (isGroupHovered && _listener->hasListener(ListenerType::enter))
    {
      shouldPerformChanges = true;
      listenerTypeMatched = ListenerType::enter;
    }
    else if ((!isGroupHovered && _listener->hasListener(ListenerType::exit)))
    {
      shouldPerformChanges = true;
      listenerTypeMatched = ListenerType::exit;
    }
  }
  // Perform changes if:
  // - the click gesture is complete and the listener is of type click
  // - the event type matches the listener type and it is hovering the
  // group
  if (pointer->phase == GestureClickPhase::clicked &&
      _listener->hasListener(ListenerType::click, pointer->button))
  {
    shouldPerformChanges = true;
    listenerTypeMatched = ListenerType::click;
    buttonMatched = pointer->button;
  }
  else if (isGroupHovered && _listener->hasListener(hitEvent, button))
  {
    shouldPerformChanges = true;
  }
  // Perform changes if:
  // - the listener type is drag
  // - the clickPhase is down
  // - the pointer type is move
  if (pointer->phase == GestureClickPhase::down &&
      _listener->hasListener(ListenerType::drag, pointer->button) &&
      hitEvent == ListenerType::move)
  {
    shouldPerformChanges = true;
    listenerTypeMatched = ListenerType::drag;
    buttonMatched = pointer->button;
    if (!pointer->hasDragged)
    {
      stateMachineInstance
          ->dragStart(position, timeStamp, false, pointerId, pointer->button);
      pointer->hasDragged = true;
      if (_listener->locksPointer())
      {
        StateMachineInstance::requestPointerLock(
            pointer->button,
            _listener->locksUnadjusted());
      }
    }
  }
  if (shouldPerformChanges)
  {
    auto invocation = ListenerInvocation::pointer(
        position,
        Vec2D(previousPosition->x, previousPosition->y),
        pointerId,
        listenerTypeMatched,
        timeStamp,
        buttonMatched);
    _listener->performChanges(stateMachineInstance, invocation);
    if (invocation.hitResult() == HitResult::hitOpaque)
    {
      m_isOpaqueHit = true;
    }
    stateMachineInstance->markNeedsAdvance();
    consume();

#ifdef RIVE_MICROPROFILE
    if (RiveProfile::instance().logFlags() & ProfileLogListenerPerformChanges)
    {
      RiveProfile::instance().recordListenerPerformChange(
          stateMachineInstance->artboard()->name(),
          stateMachineInstance->name(),
          _listener->name(),
          static_cast<uint32_t>(listenerTypeMatched),
          static_cast<uint32_t>(hitEvent),
          pointerId);
    }
#endif
  }
  previousPosition->x = position.x;
  previousPosition->y = position.y;
  return ProcessEventResult::pointer;
}

ListenerGroupProvider* ListenerGroupProvider::from(Core* component)
{
  switch (component->coreType())
  {
    case ScrollConstraint::typeKey:
      return component->as<ScrollConstraint>();
    case ScrollBarConstraint::typeKey:
      return component->as<ScrollBarConstraint>();
    case ScriptedLayout::typeKey:
      return component->as<ScriptedLayout>();
    case ScriptedDrawable::typeKey:
      return component->as<ScriptedDrawable>();
    case ScriptedTransition::typeKey:
      return component->as<ScriptedTransition>();
  }
  return nullptr;
}
