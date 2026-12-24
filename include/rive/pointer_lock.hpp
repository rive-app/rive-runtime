#ifndef _RIVE_POINTER_LOCK_HPP_
#define _RIVE_POINTER_LOCK_HPP_

#include "rive/math/vec2d.hpp"
#include "rive/pointer_button.hpp"
#include "rive/refcnt.hpp"

namespace rive
{
class ScriptedObject;

/// A pointer lock asked of the host, shared by the machine the host drives
/// and the script backend of the script that asked, if one did.
struct PointerLock : public RefCnt<PointerLock>
{
  /// Where the pointer would be had it kept moving, in that machine's space.
  Vec2D position;
  int pointerId = 0;
  /// The id its owner's machine hears the pointer under, when a script that
  /// hosts that machine forwards it under another. Negative: pointerId.
  int ownerPointerId = -1;
  /// The press a drag's lock ends with.
  PointerButton button = PointerButton::primary;
  /// The script that asked and hears the locked pointer, null for a drag's.
  ScriptedObject* owner = nullptr;
  bool wanted = true;
  /// It wants the device's own movement, without the system's acceleration.
  /// A script's does and a drag's does not, unless they say otherwise.
  bool unadjusted = false;
  /// The host locked: the pointer's events land at position, not under the
  /// cursor it froze.
  bool engaged = false;
};
} // namespace rive

#endif
