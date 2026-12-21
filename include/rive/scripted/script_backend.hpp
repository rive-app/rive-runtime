#ifndef _RIVE_SCRIPT_BACKEND_HPP_
#define _RIVE_SCRIPT_BACKEND_HPP_

#include <stdint.h>

#include "rive/hit_result.hpp"
#include "rive/input/focusable.hpp"
#include "rive/listener_type.hpp"
#include "rive/math/mat2d.hpp"
#include "rive/math/vec2d.hpp"
#include "rive/pointer_lock.hpp"
#include "rive/scroll_event.hpp"
#include "rive/span.hpp"

#include <string>
#include <unordered_set>
#include <vector>

namespace rive
{
class Artboard;
class DataValue;
class ListenerInvocation;
class RawPath;
class Renderer;
class ScriptedContext;
class ScriptedObject;
class ScriptedObjectLease;
class StateMachineInstance;
class ShapePaint;
class ViewModelInstanceValue;

/// The narrow waist between scripted core objects and a script execution
/// backend. Script values are held as opaque int refs minted and released by
/// the backend; ScriptedObject and friends never touch the engine directly.
/// Implementations: ScriptingVM (Luau) and, per the WAMR swap plan,
/// WasmScriptingVM.
class ScriptBackend
{
private:
  float m_displayScale = 1.0f;

public:
  virtual ~ScriptBackend();

  /// ScriptedObject holds a non-owning ScriptBackend*. The backend tracks
  /// which objects point at it so teardown can null those pointers before
  /// cascading destruction reaches them.
  void registerScriptedObject(ScriptedObject* object);
  void unregisterScriptedObject(ScriptedObject* object);

  virtual bool valid() const = 0;
  virtual void releaseRef(int ref) = 0;

  /// Device pixels per layout point of the presenting surface; the
  /// embedder reports it and layout resize callbacks pass it through so
  /// scripts can size render targets in pixels. A changed value
  /// re-announces every scripted layout's size, since a display hop
  /// changes scale without reflowing anything.
  virtual void displayScale(float scale);
  float displayScale() const { return m_displayScale; }
  /// What object's resize is told: its artboard's reported scale, else
  /// this backend's.
  float displayScaleFor(const ScriptedObject* object) const;

  /// Async work a script started on this backend (a fetch, an image decode,
  /// a lane's result) just settled its promise, outside any call into the
  /// objects. The continuation may have changed state an object reads, so
  /// each one runs what it would otherwise skip until something changed (see
  /// ScriptedObject::asyncWorkDelivered).
  void asyncWorkDelivered();

  /// The editor stores generator refs per context; backends without that
  /// remap return the ref unchanged.
  virtual int resolveGeneratorRef(int ref) const { return ref; }

  /// Runs the script's generator: creates the object's Context, calls
  /// generator(context), refs the returned table. Returns the self ref or 0
  /// on failure; outContextRef/outContextPtr carry the created Context.
  virtual int instantiate(
      int generatorRef,
      ScriptedObject* object,
      int* outContextRef,
      ScriptedContext** outContextPtr) = 0;

  enum class InitResult : uint8_t
  {
    /// init is optional and absent; the object counts as initialized.
    notImplemented,
    succeeded,
    /// init errored or returned false / requested missing data; the
    /// caller tears the instance down.
    failed,
  };
  virtual InitResult callUserInit(
      ScriptedObject* object,
      int selfRef,
      int contextRef) = 0;

  /// self:advance(elapsedSeconds) -> bool; false when not implemented or on
  /// error.
  virtual bool callAdvance(
      ScriptedObject* object,
      int selfRef,
      float elapsedSeconds) = 0;
  /// Whether callAdvance() has work of the backend's own, so it runs for
  /// objects that implement no advance too.
  virtual bool advancesEveryObject() const { return false; }
  virtual void callUpdate(ScriptedObject* object, int selfRef) = 0;
  /// True when self[name] is a function. Backends that can't check say
  /// true, so callers keep treating the method as present.
  virtual bool hasMethod(int selfRef, const char* name) { return true; }
  /// self[name](self), for triggers.
  virtual void callTrigger(
      ScriptedObject* object,
      int selfRef,
      const char* name) = 0;
  /// self[name](self, args...) -> number. Returns false when the method is
  /// not implemented or errors, leaving outResult untouched so the caller's
  /// fallback stands.
  virtual bool callNumberMethod(
      ScriptedObject* object,
      int selfRef,
      const char* name,
      const float* args,
      size_t argCount,
      float* outResult) = 0;
  /// self[name](self) -> bool; false unless the call succeeds and returns
  /// an actual boolean true.
  virtual bool callBooleanMethod(
      ScriptedObject* object,
      int selfRef,
      const char* name) = 0;
  /// Path effect protocol: self.update(self, pathData(source),
  /// node(shapePaint)) -> pathData appended into outPath. False on error.
  virtual bool callPathEffectUpdate(
      ScriptedObject* object,
      int selfRef,
      const RawPath& sourcePath,
      const ShapePaint* shapePaint,
      RawPath* outPath) = 0;

  /// A script data value copied out of the engine before its holder can be
  /// collected; kind none when the call produced nothing usable.
  struct ScriptDataResult
  {
    enum class Kind : uint8_t
    {
      none,
      number,
      string,
      boolean,
      color,
    };
    Kind kind = Kind::none;
    float number = 0.0f;
    std::string string;
    bool boolean = false;
    int color = 0;
  };
  /// Data converter protocol: self[method](self, dataValue(input)).
  /// Returns false when the method is not implemented, meaning the input
  /// passes through unchanged.
  virtual bool callDataConvert(
      ScriptedObject* object,
      int selfRef,
      const char* method,
      DataValue* input,
      ScriptDataResult* outResult) = 0;

  /// Listener protocol: self.performAction(self, invocation) when defined,
  /// else legacy self.perform(self, pointerEvent). Returns the hit result
  /// the script gave the pointer, key or text event it saw; none for other
  /// kinds.
  virtual HitResult callListenerPerform(
      ScriptedObject* object,
      int selfRef,
      const ListenerInvocation& invocation) = 0;

  /// Drawable protocol: self.draw(self, renderer(renderer)); the renderer
  /// wrapper is scoped to this call. The caller owns save/transform/restore.
  virtual void callDraw(
      ScriptedObject* object,
      int selfRef,
      Renderer* renderer) = 0;
  /// Head mounted hosts: self:xrDraw(views) and self:xrSessionChanged(views),
  /// where views is what the script's context hands out. A backend with no
  /// XR surface leaves both alone.
  virtual void callXRDraw(ScriptedObject* /*object*/, int /*selfRef*/) {}
  virtual void callXRSessionChanged(ScriptedObject* /*object*/, int /*selfRef*/)
  {}
  virtual bool xrSessionRunning() const { return false; }
  /// Drawable protocol: gamepad connected/event/disconnected dispatch by
  /// invocation kind; false when the method isn't implemented or the kind
  /// carries no gamepad payload.
  virtual bool callGamepadEvent(
      ScriptedObject* object,
      int selfRef,
      const char* method,
      const ListenerInvocation& invocation) = 0;
  /// Drawable protocol: self[method](self, pointerEvent(pointerId, local)).
  /// False when not implemented; outResult carries the event's hit result.
  virtual bool callPointerEvent(
      ScriptedObject* object,
      int selfRef,
      const char* method,
      int pointerId,
      Vec2D localPosition,
      ListenerType hitType,
      float timeStamp,
      HitResult* outResult) = 0;
  /// The same, with the button of the press (W3C: 0 primary, 1 middle, 2
  /// secondary) and the modifier keys held (bit 0 shift, 1 control, 2 alt,
  /// 3 meta). A backend that carries neither drops them.
  virtual bool callPointerEvent(
      ScriptedObject* object,
      int selfRef,
      const char* method,
      int pointerId,
      Vec2D localPosition,
      ListenerType hitType,
      float timeStamp,
      int button,
      uint32_t modifiers,
      HitResult* outResult)
  {
    return callPointerEvent(
        object,
        selfRef,
        method,
        pointerId,
        localPosition,
        hitType,
        timeStamp,
        outResult);
  }
  /// Drawable protocol: self.pointerScroll(self, scrollEvent), with
  /// localPosition and event.delta already in the drawable's space. False
  /// when not implemented; outResult carries the event's hit result.
  virtual bool callScrollEvent(
      ScriptedObject* object,
      int selfRef,
      int pointerId,
      Vec2D localPosition,
      const ScrollEvent& event,
      float timeStamp,
      HitResult* outResult) = 0;
  /// Drawable protocol: self.pointerLockChange(self, locked). A backend
  /// without pointer lock leaves this a no-op.
  virtual void callPointerLockChange(
      ScriptedObject* object,
      int selfRef,
      bool locked)
  {}
  /// Keeps the lock one of this backend's objects asked for. False while it
  /// keeps another.
  bool holdPointerLock(rcp<PointerLock> lock);
  /// owner gives up the lock it asked for, or dies holding it.
  void exitPointerLock(ScriptedObject* owner);
  /// The lock owner asked for on the pointer, null when it has none.
  PointerLock* ownedPointerLock(const ScriptedObject* owner, int pointerId)
      const;
  /// Whether the host holds the pointer for owner, or for an artboard owner
  /// hosts in process. releasing: the event is a button's release.
  bool pointerLockedTo(
      const ScriptedObject* owner,
      int pointerId,
      bool releasing);
  /// The object whose pointer handler runs on this thread, and its pointer.
  class PointerHandlerScope
  {
  public:
    PointerHandlerScope(ScriptedObject* object, int pointerId);
    ~PointerHandlerScope();
    static ScriptedObject* current();
    static int pointerId();

  private:
    ScriptedObject* m_outer;
    int m_outerPointerId;
  };
  /// hosted asked for the lock inside the pointer handler of the script that
  /// drives it in process, which goes on hearing the pointer to forward it.
  void hostPointerLock(
      rcp<PointerLock> lock,
      const StateMachineInstance* hosted,
      int pointerId);
  /// Whether the host holds the pointer for hosted, which hears it as
  /// pointerId. Negative is any pointer.
  bool hostsPointerLock(const StateMachineInstance* hosted, int pointerId = -1)
      const;
  /// The hosting script takes the lock back from hosted.
  void endHostedPointerLock(const StateMachineInstance* hosted);
  /// Asks for the lock for an artboard on a lane: the script whose pointer
  /// handler runs hears the pointer, not pointerLockChange. Null if refused.
  rcp<PointerLock> requestHostedPointerLock();
  /// The host answered that lock, or took it back.
  virtual void hostedPointerLockChanged() {}
  /// The host answered owner's ask, or took the lock back.
  void pointerLockChanged(ScriptedObject* owner, bool locked);
  /// How far a pointer went since object last heard it, in object's space
  /// and in the host's pixels. Zero for a pointer new to it and for a press.
  struct PointerMovement
  {
    Vec2D local = Vec2D(0.0f, 0.0f);
    Vec2D device = Vec2D(0.0f, 0.0f);
  };
  PointerMovement trackPointer(
      const ScriptedObject* object,
      int pointerId,
      Vec2D localPosition,
      ListenerType hitType);
  /// Drawable protocol: self.keyboardEvent(self, invocation) -> stop
  /// propagation.
  virtual bool callKeyboardEvent(
      ScriptedObject* object,
      int selfRef,
      Key key,
      KeyModifiers modifiers,
      bool isPressed,
      bool isRepeat) = 0;
  /// Drawable protocol: self.textEvent(self, invocation) -> stop
  /// propagation.
  virtual bool callTextEvent(
      ScriptedObject* object,
      int selfRef,
      const std::string& text) = 0;

  /// Transition protocol: one composited child — the artboard whose content
  /// the script draws, and the world transform that places it. A null
  /// artboard reaches the script as nil.
  struct TransitionChildRef
  {
    Artboard* artboard = nullptr;
    Mat2D transform;
    /// What the artboard is lent to the script under, owned by the
    /// transition: its TransitionChild.artboard view, and the nodes reached
    /// from it, hold it and go quiet once the transition ends it, when the
    /// transition completes, another starts, or a child's artboard is
    /// replaced. Null hands the script no view.
    ScriptedObjectLease* lease = nullptr;

    // Defined in transition_child_ref.hpp, shared by both backends.
    void draw(Renderer* renderer) const;
    float width() const;
    float height() const;
  };
  /// Transition protocol: self.managesTo, read as a field rather than
  /// called. A script opts out of compositing the incoming child with an
  /// explicit boolean false; absent/nil/anything else keeps the default.
  virtual bool transitionManagesTo(int selfRef) = 0;
  /// Transition protocol: self.changed(self, from, to, direction), where
  /// direction is 1 when the incoming child sits at a higher combined index
  /// than the outgoing one, -1 when lower, and 0 when unknown.
  virtual void callTransitionChanged(
      ScriptedObject* object,
      int selfRef,
      const TransitionChildRef& from,
      const TransitionChildRef& to,
      int direction) = 0;
  /// Transition protocol: self.draw(self, renderer(renderer), from, to).
  /// The child wrappers are scoped to this call; the caller owns
  /// save/restore. `to` carries a null artboard when the script opted out
  /// of managing the incoming child, which draws through the normal loop.
  virtual void callTransitionDraw(
      ScriptedObject* object,
      int selfRef,
      Renderer* renderer,
      const TransitionChildRef& from,
      const TransitionChildRef& to) = 0;

  /// Layout protocol: self.resize(self, size).
  virtual void callLayoutResize(
      ScriptedObject* object,
      int selfRef,
      Vec2D size) = 0;
  /// Layout protocol: self.measure(self) -> vector. False only when the
  /// method is not implemented; outSize is written only when the call
  /// returns an actual vector.
  virtual bool callLayoutMeasure(
      ScriptedObject* object,
      int selfRef,
      Vec2D* outSize) = 0;

  /// object is the script being set, the caller of a setter this runs.
  virtual void setInputBoolean(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      bool value) = 0;
  virtual void setInputNumber(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      float value) = 0;
  virtual void setInputUnsigned(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      uint32_t value) = 0;
  virtual void setInputString(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      const char* value) = 0;
  /// A buffer input's bytes (ScriptInputBytes). Only AnimaScript declares
  /// them; a backend without them ignores the call.
  virtual void setInputBytes(
      int selfRef,
      const char* name,
      Span<const uint8_t> bytes)
  {}
  /// A Vector input's components (ScriptInputVector). Only AnimaScript
  /// declares them; a backend without them ignores the call.
  virtual void setInputVector(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      float x,
      float y,
      float z)
  {}
  virtual void setInputArtboard(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      Artboard* artboard) = 0;
  virtual void setInputViewModel(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      ViewModelInstanceValue* value) = 0;
  /// self[name] becomes a NodeRef over id, 0 for none. The script reads the
  /// node through object's ScriptedObject::nodeRefTarget, so a backend
  /// without NodeRef inputs leaves this a no-op.
  virtual void setInputNodeRef(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      uint32_t id)
  {}

protected:
  /// Nulls every registered object's backend pointer, ahead of engine
  /// teardown cascades that would otherwise reach a freed backend.
  void detachScriptedObjects();

private:
  struct PointerTrack
  {
    const ScriptedObject* object;
    int pointerId;
    Vec2D local;
    Vec2D root;
  };
  std::unordered_set<ScriptedObject*> m_scriptedObjects;
  struct HostedPointerLock
  {
    rcp<PointerLock> lock;
    const ScriptedObject* via;
    const StateMachineInstance* hosted;
    // The pointer as via hears it, and as it forwards it to hosted.
    int pointerId;
    int hostedPointerId;
    bool drag;
  };
  void forgetPointer(int pointerId);
  // Ends the locks hosted through via, or for hosted. Null is any.
  void endHostedPointerLocks(
      const ScriptedObject* via,
      const StateMachineInstance* hosted);
  rcp<PointerLock> m_pointerLock;
  // See requestHostedPointerLock.
  bool m_pointerLockHosted = false;
  std::vector<HostedPointerLock> m_hostedLocks;
  std::vector<PointerTrack> m_pointerTracks;
};

} // namespace rive

#endif
