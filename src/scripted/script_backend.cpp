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
    endHostedPointerLocks(object, nullptr);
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
  endHostedPointerLocks(nullptr, nullptr);
}

void ScriptBackend::forgetPointer(int pointerId)
{
  m_pointerTracks.erase(
      std::remove_if(
          m_pointerTracks.begin(),
          m_pointerTracks.end(),
          [pointerId](const PointerTrack& track) {
            return track.pointerId == pointerId;
          }),
      m_pointerTracks.end());
}

bool ScriptBackend::holdPointerLock(rcp<PointerLock> lock)
{
  if (m_pointerLock != nullptr && m_pointerLock->wanted)
  {
    return false;
  }
  m_pointerLock = std::move(lock);
  m_pointerLockHosted = false;
  return true;
}

static int ownerPointerId(const PointerLock& lock)
{
  return lock.ownerPointerId >= 0 ? lock.ownerPointerId : lock.pointerId;
}

void ScriptBackend::exitPointerLock(ScriptedObject* owner)
{
  if (m_pointerLock == nullptr || m_pointerLock->owner != owner)
  {
    return;
  }
  // The freed cursor is back where it froze, far from where the lock left
  // the pointer, which is no movement.
  forgetPointer(ownerPointerId(*m_pointerLock));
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
                 m_pointerLock->wanted &&
                 ownerPointerId(*m_pointerLock) == pointerId
             ? m_pointerLock.get()
             : nullptr;
}

bool ScriptBackend::pointerLockedTo(
    const ScriptedObject* owner,
    int pointerId,
    bool releasing)
{
  if (auto* lock = ownedPointerLock(owner, pointerId))
  {
    return lock->engaged;
  }
  bool locked = false;
  for (size_t i = m_hostedLocks.size(); i-- > 0;)
  {
    const HostedPointerLock& hosted = m_hostedLocks[i];
    if (hosted.via != owner)
    {
      continue;
    }
    const bool heard = hosted.lock->engaged && hosted.pointerId == pointerId;
    if (hosted.lock->wanted)
    {
      locked = locked || heard;
      continue;
    }
    // A drag's lock ends before its release is sent, which the hosting
    // script still has to forward.
    locked = locked || (heard && releasing && hosted.drag);
    // As in exitPointerLock, the freed cursor went nowhere.
    forgetPointer(hosted.pointerId);
    m_hostedLocks.erase(m_hostedLocks.begin() + i);
  }
  return locked;
}

struct PointerHandler
{
  ScriptedObject* object = nullptr;
  int pointerId = 0;
};
static thread_local PointerHandler s_pointerHandler;

ScriptBackend::PointerHandlerScope::PointerHandlerScope(
    ScriptedObject* object,
    int pointerId)
    : m_outer(s_pointerHandler.object)
    , m_outerPointerId(s_pointerHandler.pointerId)
{
  s_pointerHandler = {object, pointerId};
}

ScriptBackend::PointerHandlerScope::~PointerHandlerScope()
{
  s_pointerHandler = {m_outer, m_outerPointerId};
}

ScriptedObject* ScriptBackend::PointerHandlerScope::current()
{
  return s_pointerHandler.object;
}

int ScriptBackend::PointerHandlerScope::pointerId()
{
  return s_pointerHandler.pointerId;
}

void ScriptBackend::hostPointerLock(
    rcp<PointerLock> lock,
    const StateMachineInstance* hosted,
    int pointerId)
{
  auto* via = PointerHandlerScope::current();
  // A lock via asked for itself, called back from hosted, is its own.
  if (via == nullptr || m_scriptedObjects.count(via) == 0 || lock->owner == via)
  {
    return;
  }
  // The script nearest the owner is the first to hear of the lock.
  if (lock->ownerPointerId < 0)
  {
    lock->ownerPointerId = pointerId;
  }
  const bool drag = lock->owner == nullptr;
  m_hostedLocks.push_back(
      {std::move(lock),
       via,
       hosted,
       PointerHandlerScope::pointerId(),
       pointerId,
       drag});
}

rcp<PointerLock> ScriptBackend::requestHostedPointerLock()
{
  auto* via = PointerHandlerScope::current();
  if (via == nullptr || m_scriptedObjects.count(via) == 0 ||
      !StateMachineInstance::requestPointerLock(via))
  {
    return nullptr;
  }
  m_pointerLockHosted = true;
  return m_pointerLock;
}

bool ScriptBackend::hostsPointerLock(
    const StateMachineInstance* hosted,
    int pointerId) const
{
  for (const HostedPointerLock& held : m_hostedLocks)
  {
    if (held.hosted == hosted && held.lock->wanted && held.lock->engaged &&
        (pointerId < 0 || held.hostedPointerId == pointerId))
    {
      return true;
    }
  }
  return false;
}

void ScriptBackend::endHostedPointerLock(const StateMachineInstance* hosted)
{
  endHostedPointerLocks(nullptr, hosted);
}

void ScriptBackend::endHostedPointerLocks(
    const ScriptedObject* via,
    const StateMachineInstance* hosted)
{
  // Telling an owner runs its script, which may host or end a lock here.
  std::vector<HostedPointerLock> ended;
  for (size_t i = m_hostedLocks.size(); i-- > 0;)
  {
    const HostedPointerLock& held = m_hostedLocks[i];
    if ((via == nullptr || held.via == via) &&
        (hosted == nullptr || held.hosted == hosted))
    {
      ended.push_back(held);
      m_hostedLocks.erase(m_hostedLocks.begin() + i);
    }
  }
  for (const HostedPointerLock& held : ended)
  {
    PointerLock& lock = *held.lock;
    if (!lock.wanted)
    {
      continue;
    }
    forgetPointer(held.pointerId);
    if (lock.owner != nullptr)
    {
      lock.owner->pointerLockChanged(false);
    }
    // A drag's lock has no owner to tell, and a detached one hears nothing.
    lock.wanted = false;
    lock.owner = nullptr;
  }
}

void ScriptBackend::pointerLockChanged(ScriptedObject* owner, bool locked)
{
  const bool hosted = m_pointerLockHosted;
  if (!locked)
  {
    exitPointerLock(owner);
  }
  if (hosted)
  {
    hostedPointerLockChanged();
  }
  else if (valid())
  {
    callPointerLockChange(owner, owner->self(), locked);
  }
}
#endif
