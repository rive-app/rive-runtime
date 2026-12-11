#ifndef _RIVE_SCRIPTED_DRAWABLE_HPP_
#define _RIVE_SCRIPTED_DRAWABLE_HPP_
#include "rive/generated/scripted/scripted_drawable_base.hpp"
#include "rive/animation/listener_invocation.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/advancing_component.hpp"
#include "rive/assets/script_asset.hpp"
#include "rive/lazy_vector.hpp"
#include "rive/listener_group.hpp"
#include "rive/scripted/scripted_object.hpp"
#include "rive/custom_property_group.hpp"
#include <stdio.h>
namespace rive
{
class Component;
class HitComponent;
class HitScriptedDrawable;

class ScriptedDrawable : public ScriptedDrawableBase,
                         public ScriptedObject,
                         public AdvancingComponent,
                         public ListenerGroupProvider
{
public:
#ifdef WITH_RIVE_SCRIPTING
  void didHydrateScriptInputs() override;
  void didReinit() override;
#endif
  void draw(Renderer* renderer) override;
  void update(ComponentDirt value) override;
  Core* hitTest(HitInfo*, const Mat2D&) override;
  uint32_t assetId() override { return scriptAssetId(); }
  StatusCode onAddedDirty(CoreContext* context) override;
  bool advanceComponent(
      float elapsedSeconds,
      AdvanceFlags flags = AdvanceFlags::Animate |
                           AdvanceFlags::NewFrame) override;
  // Quiet once its script's advance returned false: whatever runs it again
  // (an update, an input, a read that changed, async work) dirties it, which
  // wakes the row.
  QuietState quietState() override;
  StatusCode import(ImportStack& importStack) override;
  Core* clone() const override;
  const std::vector<Component*>& containerChildren() const override
  {
    return children();
  }
  void addProperty(CustomProperty* prop) override;
  bool addScriptedDirt(ComponentDirt value, bool recurse = false) override;
  rcp<DataContext> dataContext() override
  {
    if (artboard() != nullptr)
    {
      return artboard()->dataContext();
    }
    return nullptr;
  }
  ScriptProtocol scriptProtocol() override { return ScriptProtocol::node; }
  std::vector<ListenerGroupWithTargets*> listenerGroups() override
  {
    return {};
  }
  std::vector<HitComponent*> hitComponents(StateMachineInstance* sm) override;
  bool worldToLocal(Vec2D world, Vec2D* local);
  void markNeedsUpdate() override;
  bool willDraw() override;
#ifdef WITH_RIVE_SCRIPTING
  bool gamepadDispatch(const ListenerInvocation& invocation);
#endif
  // Whether the running script can take pointer events.
  bool hasPointerHandler();
  Component* component() override { return this; }
  bool keyInput(Key key, KeyModifiers modifiers, bool isPressed, bool isRepeat);
  bool textInput(const std::string& text);
  // Re-arm the advance loop after an input event is dispatched to the
  // script; the handler may have changed state (e.g. fired a trigger on a
  // scripted artboard) that only the next scriptAdvance can consume.
  void wakeAdvance();
  // A continuation is a handler too: what it stored only advance() and
  // draw() can show.
  void asyncWorkDelivered() override { wakeAdvance(); }
  // A parked advance runs again, to tell the artboards the script holds.
  void displayScaleChanged() override { wakeAdvance(); }
  bool tracksReads() override { return true; }
  void readsWokeAdvance() override
  {
    m_redrawAfterAdvance = true;
    wakeAdvance();
  }
  /// Whether a scroll gesture this script claimed is still in flight.
  bool scrollLatched() const { return m_scrollLatched; }
  void scrollLatched(bool value)
  {
    m_scrollLatched = value;
    m_scrollIdleSeconds = 0;
  }

private:
  bool m_isAdvanceActive = true;
  // Woken because what its last advance read changed: the next advance draws
  // again whatever it returns.
  bool m_redrawAfterAdvance = false;
  bool m_scrollLatched = false;
  float m_scrollIdleSeconds = 0;
  // One zero step after a reinit so advance driven content, like gpu
  // canvas fills, re-records while paused.
  bool m_forceAdvance = false;
};

class HitScriptedDrawable : public HitComponent
{
private:
  // A pointer a hosted node may still hear outside where its artboard shows:
  // its buttons pressed inside (1 << PointerButton), and an exit it's owed.
  struct HeldPointer
  {
    int id;
    uint8_t buttons;
    bool inside;
  };
  static_assert(sizeof(HeldPointer) == 8);
  LazyVector<HeldPointer> m_pointers;
  bool handlesEvent(bool canHit, ListenerType hitEvent);
  std::string methodName(bool canHit, ListenerType hitEvent);
  bool inArtboard(Vec2D position) const;
  bool showsAt(Vec2D position) const;

public:
  HitScriptedDrawable(
      ScriptedDrawable* drawable,
      StateMachineInstance* stateMachineInstance)
      : HitComponent(drawable, stateMachineInstance)
  {}

  bool hitTest(Vec2D position) const override
  {
    return m_component->as<ScriptedDrawable>()->hasPointerHandler();
  }
  bool hitTestBounded(Vec2D position) const override;
  bool withinBounds(Vec2D position) const;
  void prepareEvent(Vec2D position, ListenerType hitType, int pointerId)
      override
  {}

  HitResult processEvent(
      Vec2D position,
      ListenerType hitType,
      bool canHit,
      float timeStamp,
      int pointerId,
      PointerButton button) override;
  HitResult processGamepadInvocation(
      const ListenerInvocation& invocation,
      ScriptedDrawable* alreadyDispatched) override;
  bool hasScrollTarget(Vec2D position) override;
  bool wantsScroll(Vec2D position, const ScrollEvent& event) override
  {
    return hasScrollTarget(position);
  }
  bool scrollGestureActive() override;
  void cancelScroll() override
  {
    m_component->as<ScriptedDrawable>()->scrollLatched(false);
  }
  HitResult processScroll(
      Vec2D position,
      const ScrollEvent& event,
      float timeStamp,
      int pointerId) override;
};
} // namespace rive

#endif