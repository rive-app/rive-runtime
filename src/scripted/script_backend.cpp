#ifdef WITH_RIVE_SCRIPTING
#include "rive/scripted/script_backend.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/scripted/scripted_object.hpp"

#include <algorithm>
#include <vector>

using namespace rive;

ScriptBackend::~ScriptBackend() { detachScriptedObjects(); }

void ScriptBackend::displayScale(float scale)
{
  if (scale == m_displayScale)
  {
    return;
  }
  m_displayScale = scale;
  // The callback runs script code that can register or unregister objects
  // on this backend; walk a snapshot and skip anything since removed.
  std::vector<ScriptedObject*> objects(
      m_scriptedObjects.begin(),
      m_scriptedObjects.end());
  for (ScriptedObject* object : objects)
  {
    if (m_scriptedObjects.count(object) != 0)
    {
      object->displayScaleChanged();
    }
  }
}

float ScriptBackend::displayScaleFor(const ScriptedObject* object) const
{
  float reported = object != nullptr ? object->artboardDisplayScale() : 0.0f;
  return reported != 0.0f ? reported : m_displayScale;
}

void ScriptBackend::asyncWorkDelivered()
{
  // Unlike displayScale, no script runs here, so the set can't change while
  // it is walked.
  for (ScriptedObject* object : m_scriptedObjects)
  {
    object->asyncWorkDelivered();
  }
}

void ScriptBackend::registerScriptedObject(ScriptedObject* object)
{
  if (object != nullptr)
  {
    m_scriptedObjects.insert(object);
  }
}

void ScriptBackend::unregisterScriptedObject(ScriptedObject* object)
{
  if (object != nullptr)
  {
    m_scriptedObjects.erase(object);
    exitPointerLock(object);
    m_pointerTracks.erase(
        std::remove_if(
            m_pointerTracks.begin(),
            m_pointerTracks.end(),
            [object](const PointerTrack& track) {
              return track.object == object;
            }),
        m_pointerTracks.end());
  }
}

void ScriptBackend::detachScriptedObjects()
{
  for (ScriptedObject* object : m_scriptedObjects)
  {
    object->m_vm = nullptr;
  }
  m_scriptedObjects.clear();
  m_pointerTracks.clear();
  if (m_pointerLock != nullptr)
  {
    exitPointerLock(m_pointerLock->owner);
  }
}

bool ScriptBackend::holdPointerLock(rcp<PointerLock> lock)
{
  if (m_pointerLock != nullptr && m_pointerLock->wanted)
  {
    return false;
  }
  m_pointerLock = std::move(lock);
  return true;
}

void ScriptBackend::exitPointerLock(ScriptedObject* owner)
{
  if (m_pointerLock == nullptr || m_pointerLock->owner != owner)
  {
    return;
  }
  // The freed cursor is back where it froze, far from where the lock left
  // the pointer, which is no movement.
  const int pointerId = m_pointerLock->pointerId;
  m_pointerTracks.erase(
      std::remove_if(
          m_pointerTracks.begin(),
          m_pointerTracks.end(),
          [pointerId](const PointerTrack& track) {
            return track.pointerId == pointerId;
          }),
      m_pointerTracks.end());
  // The machine holding the other reference lets go when it next looks.
  m_pointerLock->wanted = false;
  m_pointerLock->owner = nullptr;
  m_pointerLock = nullptr;
}

ScriptBackend::PointerMovement ScriptBackend::trackPointer(
    const ScriptedObject* object,
    int pointerId,
    Vec2D localPosition,
    ListenerType hitType)
{
  auto pointer = StateMachineInstance::rootPointer();
  auto track = std::find_if(
      m_pointerTracks.begin(),
      m_pointerTracks.end(),
      [object, pointerId](const PointerTrack& track) {
        return track.object == object && track.pointerId == pointerId;
      });
  PointerMovement movement;
  const bool known = track != m_pointerTracks.end();
  // A press may be a new touch that took a lifted one's id.
  if (known && hitType != ListenerType::down)
  {
    Vec2D moved = pointer.position - track->root;
    movement.local = localPosition - track->local;
    movement.device = Vec2D(
        moved.x * pointer.deviceScale.x,
        moved.y * pointer.deviceScale.y);
  }
  if (hitType == ListenerType::exit)
  {
    if (known)
    {
      m_pointerTracks.erase(track);
    }
  }
  else if (known)
  {
    track->local = localPosition;
    track->root = pointer.position;
  }
  else
  {
    m_pointerTracks.push_back(
        {object, pointerId, localPosition, pointer.position});
  }
  return movement;
}

PointerLock* ScriptBackend::ownedPointerLock(
    const ScriptedObject* owner,
    int pointerId) const
{
  return m_pointerLock != nullptr && m_pointerLock->owner == owner &&
                 m_pointerLock->wanted && m_pointerLock->pointerId == pointerId
             ? m_pointerLock.get()
             : nullptr;
}

bool ScriptBackend::pointerLockedTo(const ScriptedObject* owner, int pointerId)
    const
{
  auto* lock = ownedPointerLock(owner, pointerId);
  return lock != nullptr && lock->engaged;
}

void ScriptBackend::pointerLockChanged(ScriptedObject* owner, bool locked)
{
  if (!locked)
  {
    exitPointerLock(owner);
  }
  if (valid())
  {
    callPointerLockChange(owner, owner->self(), locked);
  }
}
#endif
