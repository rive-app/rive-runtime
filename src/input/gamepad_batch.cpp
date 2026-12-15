#include "rive/animation/listener_invocation.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/core/binary_reader.hpp"
#include "rive/input/focus_manager.hpp"
#include "rive/input/gamepad_batch.hpp"
#include "rive/input/gamepad_snapshot.hpp"
#include "rive/input/standard_gamepad.hpp"
#include "rive/scripted/scripted_drawable.hpp"
#include "rive/span.hpp"
// Defines StateMachineInstance's SMIInputExtras cluster, which owns the
// embedder gamepad snapshots and the gamepad-aware scripted drawables.
#include "rive/animation/state_machine_instance_clusters.hpp"

namespace rive
{

static void recomputeButtonMaskFromValues(GamepadSnapshot& s)
{
  s.buttonMask = 0;
  for (size_t i = 0; i < s.buttonValues.size(); i++)
  {
    if (s.buttonValues[i] >= 0.5f)
    {
      s.buttonMask |= (uint64_t(1) << i);
    }
  }
}

static void fillStandardIntent(
    const GamepadSnapshot& snap,
    GamepadEventInvocation& ev)
{
  ev.hasStandardButtonIntent = false;
  ev.hasStandardAxisIntent = false;
  if (snap.mapping != GamepadMappingKind::standard)
  {
    return;
  }
  if (ev.change.kind == GamepadInputChangeKind::button)
  {
    if (ev.change.index <= static_cast<uint8_t>(StandardGamepadButton::start))
    {
      ev.hasStandardButtonIntent = true;
      ev.standardButton = static_cast<StandardGamepadButton>(ev.change.index);
    }
  }
  else
  {
    if (ev.change.index <=
        static_cast<uint8_t>(StandardGamepadAxis::rightTrigger))
    {
      ev.hasStandardAxisIntent = true;
      ev.standardAxis = static_cast<StandardGamepadAxis>(ev.change.index);
    }
  }
}

static bool readConnectedPayload(
    BinaryReader& reader,
    GamepadSnapshot& outSnapshot)
{
  outSnapshot = GamepadSnapshot{};
  outSnapshot.deviceId = static_cast<int32_t>(reader.readUint32());
  const uint8_t mappingByte = reader.readByte();
  const uint8_t nButtons = reader.readByte();
  const uint8_t nAxes = reader.readByte();
  reader.readByte(); // 1-byte padding to align the float arrays.
  if (reader.hasError() || nButtons > kGamepadBatchMaxButtons ||
      nAxes > kGamepadBatchMaxAxes)
  {
    return false;
  }
  outSnapshot.mapping = mappingByte == 0 ? GamepadMappingKind::standard
                                         : GamepadMappingKind::unknown;
  outSnapshot.buttonValues.resize(nButtons);
  outSnapshot.axes.resize(nAxes);
  for (uint8_t b = 0; b < nButtons; b++)
  {
    outSnapshot.buttonValues[b] = reader.readFloat32();
  }
  for (uint8_t a = 0; a < nAxes; a++)
  {
    outSnapshot.axes[a] = reader.readFloat32();
  }
  // buttonMask is not on the wire; StateMachineInstance::gamepadConnected
  // derives it from the per-button values.
  return !reader.hasError();
}

// Whether `change` names a button or axis `snapshot` connected with.
static bool isChangeInRange(
    const GamepadSnapshot& snapshot,
    const GamepadInputChange& change)
{
  return change.kind == GamepadInputChangeKind::button
             ? change.index < snapshot.buttonValues.size()
             : change.index < snapshot.axes.size();
}

static void applyUpdateChange(
    GamepadSnapshot& snap,
    const GamepadInputChange& ch)
{
  if (ch.kind == GamepadInputChangeKind::button)
  {
    snap.buttonValues[ch.index] = ch.value;
  }
  else
  {
    snap.axes[ch.index] = ch.value;
  }
}

static GamepadEventInvocation makeEventInvocation(
    GamepadSnapshot afterApply,
    const GamepadInputChange& ch)
{
  GamepadEventInvocation ev;
  ev.fullState = std::move(afterApply);
  ev.change = ch;
  fillStandardIntent(ev.fullState, ev);
  return ev;
}

// Sends `invocation` up the focus chain, then to every gamepad-aware script
// the focus chain did not already reach. Returns whether a script received
// it or the state machine needs an advance. The second is how a state
// machine listener reports receipt: its return value stays false so every
// matching listener runs.
static bool dispatchGamepadInvocation(
    StateMachineInstance& stateMachine,
    const ListenerInvocation& invocation)
{
  ScriptedDrawable* dispatched = nullptr;
  bool received = false;
  if (FocusManager* focusManager = stateMachine.focusManager())
  {
    received = focusManager->gamepadDispatch(invocation, &dispatched);
  }
  const HitResult broadcastResult = stateMachine
                                        .broadcastGamepadToScriptedDrawables(
                                            invocation,
                                            dispatched);
  return received || broadcastResult != HitResult::none ||
         stateMachine.needsAdvance();
}

GamepadInputResult StateMachineInstance::gamepadConnected(
    GamepadSnapshot snapshot,
    bool* needsAdvance)
{
  if (needsAdvance != nullptr)
  {
    *needsAdvance = false;
  }
  if (snapshot.buttonValues.size() > kGamepadBatchMaxButtons ||
      snapshot.axes.size() > kGamepadBatchMaxAxes)
  {
    return GamepadInputResult::tooManyInputs;
  }
  recomputeButtonMaskFromValues(snapshot);
  GamepadSnapshot& stored = ensureInputExtras()
                                .embedderGamepads[snapshot.deviceId];
  stored = std::move(snapshot);
  const bool dispatchNeedsAdvance = dispatchGamepadInvocation(
      *this,
      ListenerInvocation::gamepadConnected(stored));
  if (needsAdvance != nullptr)
  {
    *needsAdvance = dispatchNeedsAdvance;
  }
  return GamepadInputResult::success;
}

GamepadInputResult StateMachineInstance::gamepadInputChanged(
    int32_t deviceId,
    Span<const GamepadInputChange> changes,
    bool* pressOrReleaseNeedsAdvance)
{
  if (pressOrReleaseNeedsAdvance != nullptr)
  {
    *pressOrReleaseNeedsAdvance = false;
  }
  SMIInputExtras* extras = inputExtras();
  if (extras == nullptr)
  {
    return GamepadInputResult::unknownDevice;
  }
  auto found = extras->embedderGamepads.find(deviceId);
  if (found == extras->embedderGamepads.end())
  {
    return GamepadInputResult::unknownDevice;
  }
  GamepadSnapshot& stored = found->second;
  for (const auto& change : changes)
  {
    if (!isChangeInRange(stored, change))
    {
      return GamepadInputResult::indexOutOfRange;
    }
  }
  // Apply all changes to the stored snapshot first so that every
  // dispatched event sees the same fully-updated `fullState`...
  const uint64_t previousButtonMask = stored.buttonMask;
  for (const auto& change : changes)
  {
    applyUpdateChange(stored, change);
  }
  recomputeButtonMaskFromValues(stored);
  // A button is pressed or released when its bit differs between the masks.
  const uint64_t flippedButtons = stored.buttonMask ^ previousButtonMask;
  // ...then dispatch one event per change carrying that final state plus the
  // specific change that occurred. Dispatch reads a copy, because a handler
  // may connect or disconnect a gamepad and invalidate the stored snapshot.
  // The last event takes the copy itself.
  GamepadSnapshot finalSnapshot = stored;
  bool anyPressOrReleaseNeedsAdvance = false;
  for (size_t i = 0; i < changes.size(); i++)
  {
    const GamepadInputChange& change = changes[i];
    const bool isLast = i + 1 == changes.size();
    const bool dispatchNeedsAdvance = dispatchGamepadInvocation(
        *this,
        ListenerInvocation::gamepadEvent(makeEventInvocation(
            isLast ? std::move(finalSnapshot) : finalSnapshot,
            change)));
    const bool pressesOrReleases = change.kind ==
                                       GamepadInputChangeKind::button &&
                                   (flippedButtons &
                                    (uint64_t(1) << change.index)) != 0;
    if (dispatchNeedsAdvance && pressesOrReleases)
    {
      anyPressOrReleaseNeedsAdvance = true;
    }
  }
  if (pressOrReleaseNeedsAdvance != nullptr)
  {
    *pressOrReleaseNeedsAdvance = anyPressOrReleaseNeedsAdvance;
  }
  return GamepadInputResult::success;
}

GamepadInputResult StateMachineInstance::gamepadDisconnected(
    int32_t deviceId,
    bool* needsAdvance)
{
  if (needsAdvance != nullptr)
  {
    *needsAdvance = false;
  }
  SMIInputExtras* extras = inputExtras();
  if (extras == nullptr || extras->embedderGamepads.erase(deviceId) == 0)
  {
    return GamepadInputResult::unknownDevice;
  }
  const bool dispatchNeedsAdvance = dispatchGamepadInvocation(
      *this,
      ListenerInvocation::gamepadDisconnected(deviceId));
  if (needsAdvance != nullptr)
  {
    *needsAdvance = dispatchNeedsAdvance;
  }
  return GamepadInputResult::success;
}

// Decode a little-endian binary batch of gamepad events produced by the
// embedder (e.g. the JS runtime — see registerGamepadInteractions.ts) and
// dispatch them through the focus manager.
//
// Wire format (all multi-byte values little-endian, fixed-width — no LEB128):
//   uint32  version  -- must equal kGamepadBatchWireVersion
//   then a stream of records, each starting with a 1-byte GamepadRecordType:
//
//     connected (0):
//       int32   deviceId
//       uint8   mapping           (0 = standard, else unknown)
//       uint8   nButtons          (<= kGamepadBatchMaxButtons)
//       uint8   nAxes             (<= kGamepadBatchMaxAxes)
//       uint8   padding           (alignment filler)
//       float32 buttonValues[nButtons]
//       float32 axes[nAxes]
//
//     update (1):
//       int32   deviceId
//       uint8   nChanges
//       repeated nChanges times:
//         uint8   kind            (0 = button, 1 = axis)
//         uint8   index
//         float32 value
//
//     disconnected (2):
//       int32   deviceId
//
// Returns false (and stops dispatching) on any malformed record: short read,
// wrong version, unknown device on update, out-of-range button/axis index,
// or unknown record type. A truncated batch leaves any records dispatched so
// far in place.
bool StateMachineInstance::submitGamepadsFromBuffer(
    const uint8_t* data,
    size_t n)
{
  if (data == nullptr)
  {
    return false;
  }
  BinaryReader reader(Span<const uint8_t>(data, n));
  const uint32_t version = reader.readUint32();
  if (reader.hasError() || version != kGamepadBatchWireVersion)
  {
    return false;
  }
  // The wire format rejects a batch for a state machine with no focus
  // manager, which the typed calls above don't need.
  if (focusManager() == nullptr)
  {
    return false;
  }
  // reachedEnd() returns true once the cursor hits end-of-buffer OR the
  // reader has flagged an overflow, so any partial-record read inside the
  // loop will both `return false` and naturally terminate iteration.
  while (!reader.reachedEnd())
  {
    const uint8_t typeByte = reader.readByte();
    if (reader.hasError())
    {
      return false;
    }
    const auto rec = static_cast<GamepadRecordType>(typeByte);
    switch (rec)
    {
      case GamepadRecordType::connected:
      {
        GamepadSnapshot snap;
        if (!readConnectedPayload(reader, snap) ||
            gamepadConnected(std::move(snap)) != GamepadInputResult::success)
        {
          return false;
        }
        break;
      }
      case GamepadRecordType::update:
      {
        const int32_t deviceId = static_cast<int32_t>(reader.readUint32());
        const uint8_t nChanges = reader.readByte();
        if (reader.hasError())
        {
          return false;
        }
        std::vector<GamepadInputChange> changes;
        changes.reserve(nChanges);
        for (uint8_t i = 0; i < nChanges; i++)
        {
          const uint8_t chKindB = reader.readByte();
          const uint8_t chIndex = reader.readByte();
          const float fval = reader.readFloat32();
          if (reader.hasError())
          {
            return false;
          }
          GamepadInputChange ch;
          ch.kind = chKindB == 0 ? GamepadInputChangeKind::button
                                 : GamepadInputChangeKind::axis;
          ch.index = chIndex;
          ch.value = fval;
          changes.push_back(ch);
        }
        if (gamepadInputChanged(deviceId, changes) !=
            GamepadInputResult::success)
        {
          return false;
        }
        break;
      }
      case GamepadRecordType::disconnected:
      {
        const int32_t deviceId = static_cast<int32_t>(reader.readUint32());
        if (reader.hasError())
        {
          return false;
        }
        // Unlike gamepadDisconnected, the wire format dispatches a
        // disconnect for any device ID, connected or not.
        if (SMIInputExtras* extras = inputExtras())
        {
          extras->embedderGamepads.erase(deviceId);
        }
        dispatchGamepadInvocation(
            *this,
            ListenerInvocation::gamepadDisconnected(deviceId));
        break;
      }
      default:
        // Unknown record type — wire format mismatch, bail out.
        return false;
    }
  }
  return true;
}

HitResult StateMachineInstance::broadcastGamepadToScriptedDrawables(
    const ListenerInvocation& invocation,
    ScriptedDrawable* alreadyDispatched)
{
  bool hitSomething = false;
  bool hitOpaque = false;
  // Walk m_hitComponents purely for the nested-propagation overrides
  // (HitNestedArtboard / HitArtboardComponentList recurse into their
  // child SMIs). HitScriptedDrawable's gamepad path is intentionally a
  // no-op — direct dispatch happens via gamepadScriptedDrawables below
  // so scripts without pointer handlers are still reached.
  for (const auto& hitShape : m_hitComponents)
  {
    HitResult hitResult = hitShape->processGamepadInvocation(
        invocation,
        alreadyDispatched);
    if (hitResult != HitResult::none)
    {
      hitSomething = true;
      if (hitResult == HitResult::hitOpaque)
      {
        hitOpaque = true;
      }
    }
  }

#ifdef WITH_RIVE_SCRIPTING
  // Null whenever no script in this artboard declared a gamepad handler,
  // which is the common case — nothing to broadcast to.
  if (auto* extras = inputExtras())
  {
    for (ScriptedDrawable* drawable : extras->gamepadScriptedDrawables)
    {
      if (drawable == nullptr || drawable == alreadyDispatched)
      {
        continue;
      }
      switch (invocation.kind())
      {
        case ListenerInvocationKind::gamepadConnected:
          if (!drawable->wantsGamePadConnect())
          {
            continue;
          }
          break;
        case ListenerInvocationKind::gamepadEvent:
          if (!drawable->wantsGamePadEvent())
          {
            continue;
          }
          break;
        case ListenerInvocationKind::gamepadDisconnected:
          if (!drawable->wantsGamePadDisconnect())
          {
            continue;
          }
          break;
        default:
          continue;
      }
      if (drawable->gamepadDispatch(invocation))
      {
        hitSomething = true;
      }
    }
  }
#endif

  return hitSomething ? hitOpaque ? HitResult::hitOpaque : HitResult::hit
                      : HitResult::none;
}

#ifdef TESTING
const GamepadSnapshot* StateMachineInstance::testing_getGamepadSnapshot(
    int32_t deviceId) const
{
  const SMIInputExtras* extras = inputExtras();
  if (extras == nullptr)
  {
    return nullptr;
  }
  auto found = extras->embedderGamepads.find(deviceId);
  return found != extras->embedderGamepads.end() ? &found->second : nullptr;
}
#endif
} // namespace rive
