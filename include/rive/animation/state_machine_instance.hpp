#ifndef _RIVE_STATE_MACHINE_INSTANCE_HPP_
#define _RIVE_STATE_MACHINE_INSTANCE_HPP_

#include <string>
#include <stddef.h>
#include <utility>
#include <vector>
#include <unordered_map>
#include "rive/advancing_component.hpp"
#include "rive/animation/gamepad_listener_group.hpp"
#include "rive/animation/keyboard_listener_group.hpp"
#include "rive/animation/semantic_listener_group.hpp"
#include "rive/animation/linear_animation_instance.hpp"
#include "rive/animation/state_instance.hpp"
#include "rive/animation/state_transition.hpp"
#include "rive/core/field_types/core_callback_type.hpp"
#include "rive/hit_result.hpp"
#include "rive/listener_type.hpp"
#include "rive/nested_animation.hpp"
#include "rive/scene.hpp"
#include "rive/data_bind/bindable_property_number.hpp"
#include "rive/data_bind/data_bind_container.hpp"
#include "rive/input/focusable.hpp"
#include "rive/input/focus_manager.hpp"
#include "rive/lazy_vector.hpp"
#include "rive/semantic/semantic_manager.hpp"
#include "rive/sidecar.hpp"
#include "rive/span.hpp"

namespace rive
{
class FocusData;
class FocusListenerGroup;
class StateMachine;
class LayerState;
class SMIInput;
class ArtboardInstance;
class SMIBool;
class SMINumber;
class SMITrigger;
class Shape;
class StateMachineLayerInstance;
class HitComponent;
class Text;
class TextStyleReference;
class HitShape;
class ListenerGroup;
class NestedArtboard;
class NestedEventListener;
class NestedEventNotifier;
class Event;
class KeyedProperty;
class EventReport;
class DataBind;
class BindableProperty;
class ViewModelInstanceValue;
class StateInstance;
class HitDrawable;
class HitNestedArtboard;
class HitComponentList;
class HostDispatchScope;
class DraggableConstraintListenerGroup;
class DraggableProxy;
class ListenerViewModel;
class ScriptedListenerAction;
class ScriptedDrawable;
class ScriptedObject;
struct PointerLock;
// Cold state clusters, defined in state_machine_instance_clusters.hpp. Each is
// reached through a Sidecar below and stays unallocated until the feature it
// covers is actually used by the file. Left as forward declarations here so the
// cluster header's includes stay out of this one.
struct SMIReporting;
struct SMIBindables;
struct SMIInputExtras;
struct ListenerEvent;
struct SMIScripting;
class BlendAccumulator;
typedef void (*DataBindChanged)();

#ifdef WITH_RIVE_TOOLS
class StateMachineInstance;
typedef void (*InputChanged)(StateMachineInstance*, uint64_t);
#endif

class StateMachineInstance : public Scene,
                             public NestedEventNotifier,
                             public NestedEventListener,
                             public DataBindContainer
{
  friend class SMIInput;
  friend class KeyedProperty;
  friend class HitComponent;
  friend class HitNestedArtboard;
  friend class HitComponentList;
  friend class HostDispatchScope;
  friend class StateMachineLayerInstance;

private:
  /// Provide a hitListener if you want to process a down or an up for the
  /// pointer position too.
  HitResult updateListeners(
      Vec2D position,
      ListenerType hitListener,
      int pointerId = 0,
      float timeStamp = 0,
      PointerButton button = PointerButton::primary);
  // A down or an up, sent to where an engaged pointer lock has the pointer.
  HitResult pointerPress(
      Vec2D position,
      ListenerType hitType,
      int pointerId,
      PointerButton button);
  // The lock for the event under way on the machine the host drives, null
  // when its host can't lock or another holds it.
  static rcp<PointerLock> beginPointerLock();
  void dropPointerLock();
  // updateListeners in its three steps. Walking the drawing passes, the
  // middle one runs once per pass, and a host's machines take one pass of
  // the event per call (see listenerPass).
  void beginListeners(ListenerEvent& event);
  HitResult processListeners(
      ListenerEvent& event,
      int8_t pass,
      int8_t firstPass,
      bool covered);
  HitResult endListeners(ListenerEvent& event);
  // The pass a host is walking, of an event it walks a pass at a time:
  // begins the event on this machine's first pass and ends it on its last.
  // Covered, its hit components see the pass as under an opaque hit.
  HitResult listenerPass(
      Vec2D position,
      ListenerType hitType,
      int pointerId,
      float timeStamp,
      PointerButton button,
      bool covered);
  // For an exit or a miss a host sends on every pass: true when this machine
  // has nothing in the pass, or took the event whole on an earlier one;
  // otherwise records that it takes it whole now.
  bool tookEventWhole();
  // Ends an event a host stopped walking before this machine's last pass.
  void endStalePassEvent();
  // The passes the hit components draw in: pass 0 alone until a pass is used,
  // 0 without an artboard, and the pass a host is walking while it draws
  // nothing.
  uint32_t hitDrawingPasses();

  template <typename SMType, typename InstType>
  InstType* getNamedInput(const std::string& name) const;
  void notifyEventListeners(
      const std::vector<EventReport>& events,
      NestedArtboard* source);
  void sortHitComponents();
  /// Maps a host-space position into artboard content space. False when a
  /// degenerate self transform has collapsed the contents.
  bool mapToContentSpace(Vec2D& position, Vec2D* delta = nullptr) const;
  double randomValue();
  StateTransition* findRandomTransition(
      StateInstance* stateFromInstance,
      StateMachineLayerInstance* layerInstance);
  StateTransition* findAllowedTransition(
      StateInstance* stateFromInstance,
      StateMachineLayerInstance* layerInstance);

  // Ensures the current data context holds an instance for the artboard's
  // main view model and for every global view model in the file, creating
  // (completing) any that are missing before the context is applied.
  void completeViewModelInstances();
  /// With captureHits, the hit drawables the target resolves to are
  /// collected there instead of taking listenerGroup as a normal listener.
  void addToHitLookup(
      Component* target,
      bool isLayoutComponent,
      std::unordered_map<Component*, HitDrawable*>& hitLookup,
      ListenerGroup* listenerGroup,
      bool isOpaque,
      std::vector<HitDrawable*>* captureHits = nullptr);
  /// This machine's own capture listeners, see capturePointer.
  HitResult captureLocalPointer(
      Vec2D position,
      ListenerType hitType,
      int pointerId,
      float timeStamp,
      PointerButton button,
      bool collapsed);
  /// A capture listener on scope took a press: turns off, for pointerId,
  /// everything under scope until that pointer's release.
  void claimPointer(Component* scope, int pointerId, PointerButton button);
  /// Lets go of pointerId's claims here (only those taken with button,
  /// unless anyButton), turning back on what they turned off. True if
  /// there were any.
  bool releasePointerClaims(
      int pointerId,
      PointerButton button,
      bool anyButton);
  /// Turns off again what pointerId's claims still hold, after something
  /// turned on more than a released claim had (enablePointerEvents, or a
  /// claim on the same scope for another button). Everything, while the
  /// pointer is off from outside (isPointerDisabled).
  void applyPointerClaims(int pointerId);
  /// Lets go of whatever turned pointerId off, here and in every machine
  /// this one hosts: claims for every button, and from outside (a drag).
  void releaseHostedPointer(int pointerId);
  /// Calls visit with each machine this one hosts, once each: the ones it
  /// passes pointer events on to (see HitComponent::hostedMachines), and
  /// its Texts' styles'.
  template <typename F> void forEachHostedMachine(F&& visit);
  /// Calls visit(other, inside) with each scroll view pointerId is pressed
  /// on that is nested with group's: inside it, or around it, here and in
  /// the machines hosted in it and hosting this one.
  /// One walk for every caller: a template here costs its whole body
  /// again for each of them.
  using DragRivalVisitor = void (*)(
      void* context,
      DraggableConstraintListenerGroup* other,
      bool inside);
  void forEachDragRival(
      int pointerId,
      DraggableConstraintListenerGroup* group,
      DragRivalVisitor visit,
      void* context,
      bool anyPress = false);
  /// Applies what this machine and the machines it hosts have pending,
  /// deepest first. True if there was anything.
  bool applyHostedReports();

public:
  StateMachineInstance(const StateMachine* machine, ArtboardInstance* instance);
  StateMachineInstance(StateMachineInstance const&) = delete;
  ~StateMachineInstance() override;

  void markNeedsAdvance();
  // Advance the state machine by the specified time. Returns true if the
  // state machine will continue to animate after this advance.
  bool advance(float seconds, bool newFrame);

  bool advance(float seconds) { return advance(seconds, true); }

  // Returns true when the StateMachineInstance has more data to process.
  bool needsAdvance() const;

  // Starts over from each layer's entry state, as a list does reusing this
  // instance for another item. With enterEntry false, the layers are left in
  // no state until enterEntryStates(), so that entry's actions, which
  // entering runs, can wait for the new item.
  void resetState(bool enterEntry = true);
  void enterEntryStates();

  // Returns a pointer to the instance's stateMachine
  const StateMachine* stateMachine() const { return m_machine; }

  size_t inputCount() const override { return m_inputInstances.size(); }
  SMIInput* input(size_t index) const override;
  SMIBool* getBool(const std::string& name) const override;
  SMINumber* getNumber(const std::string& name) const override;
  SMITrigger* getTrigger(const std::string& name) const override;
  void bindViewModelInstance(rcp<ViewModelInstance> viewModelInstance) override;
  // Sets the main (non-global) view model instance in the data context
  // without rebinding. Call bind() to apply. A global instance is routed to
  // setGlobalViewModelInstance.
  void setViewModelInstance(rcp<ViewModelInstance> viewModelInstance);
  // Sets/replaces the global view model instance bound under the given global
  // view model name without rebinding, preserving the main instance and the
  // other globals' order. Returns false if the name does not match the
  // instance's global view model. Call bind() to apply.
  bool setGlobalViewModelInstance(
      const std::string& name,
      rcp<ViewModelInstance> viewModelInstance);
  // Applies the current data context: rebinds artboard + state machine data
  // binds in a single pass. No-op if nothing has been set.
  void bind();
  // @returns the global view model instance currently bound under the given
  // name, or nullptr if none has been set. Never creates.
  rcp<ViewModelInstance> globalViewModelInstance(const std::string& name);
  void bindDataContext(rcp<DataContext> dataContext);
  void inheritDataContext(rcp<DataContext> dataContext);
  void dataContext(rcp<DataContext> dataContext);
  /// Starts its scripts over (scripted listener actions and conditions):
  /// each gets a new instance, whose init runs against the data context and
  /// input values it has now. See Artboard::restartScripts.
  void restartScripts();
  rcp<DataContext> dataContext() const { return dataBindContext(); }
  void rebind() override;

  size_t currentAnimationCount() const;
  const LinearAnimationInstance* currentAnimationByIndex(size_t index) const;

  // The number of state changes that occurred across all layers on the
  // previous advance.
  std::size_t stateChangedCount() const;

  // Returns the state name for states that changed in layers on the
  // previously called advance. If the index of out of range, it returns
  // the empty string.
  const LayerState* stateChangedByIndex(size_t index) const;

  bool advanceAndApply(float secs) override;
  // Advances without playing the file's watermark, for a script driving a
  // nested scripted artboard. advanceViewModels no longer changes anything:
  // nothing consumes view model values at the end of a frame any more.
  bool advanceAndApply(float secs, bool advanceViewModels);
  // Does nothing: nothing resets at the end of a frame any more. Kept for
  // callers outside the runtime.
  void reset();
  std::string name() const override;
  HitResult pointerMove(Vec2D position, float timeStamp = 0, int pointerId = 0)
      override;
  HitResult pointerDown(
      Vec2D position,
      int pointerId = 0,
      PointerButton button = PointerButton::primary) override;
  HitResult pointerUp(
      Vec2D position,
      int pointerId = 0,
      PointerButton button = PointerButton::primary) override;
  HitResult pointerExit(Vec2D position, int pointerId = 0) override;
  /// End all presses for this pointer without releasing on a target.
  /// Existing listeners receive exit at the last known position.
  /// Does nothing if the pointer has no outstanding press.
  void pointerCancel(Vec2D position, int pointerId = 0);
  /// A down, up or move at `position` that can't land on anything here, as
  /// when a host draws this artboard through a mesh and the pointer is past
  /// its edge. Hover unwinds and presses miss, but a drag in progress keeps
  /// following `position`. A dragStart or dragEnd, from a host's drag, still
  /// turns this machine's pointers off or back on, and misses the same way.
  HitResult pointerMiss(
      Vec2D position,
      ListenerType hitType,
      float timeStamp = 0,
      int pointerId = 0,
      PointerButton button = PointerButton::primary);
  /// Whether a pointerMiss is being processed, including the drag passes it
  /// sets off. Hosted machines then miss too rather than see the pointer
  /// exit, which would end their drags.
  bool inPointerMiss() const { return m_inPointerMiss; }
  /// Whether a hoverExit is running for a pointer that hasn't lifted.
  bool inHoverExit() const { return m_inHoverExit; }
  HitResult dragStart(
      Vec2D position,
      float timeStamp = 0,
      bool disablePointer = true,
      int pointerId = 0,
      PointerButton button = PointerButton::primary);
  HitResult dragEnd(
      Vec2D position,
      float timeStamp = 0,
      int pointerId = 0,
      PointerButton button = PointerButton::primary);
  /// Set by a host that locks the pointer when asked. Every ask is refused
  /// without it.
  void canLockPointer(bool value);
  /// Polled by such a host after a pointer or key event and an advance. It
  /// locks the pointer while wanted and frees it once not.
  struct PointerLockState
  {
    bool wanted = false;
    int pointerId = 0;
    /// Whether the lock is better given the device's own movement, without
    /// the system's acceleration. A host that can't locks all the same.
    bool unadjusted = false;
  };
  PointerLockState pointerLockState() const;
  /// The host's answer to a wanted lock: it holds the pointer, or it can't,
  /// or no longer does.
  void pointerLockChanged(bool locked);
  /// Moves the locked pointer by `delta`, in artboard units, past any edge.
  /// Nothing else is hit, and nothing happens without a lock for `pointerId`.
  /// A wanted lock is taken as held.
  HitResult pointerMoveRelative(
      Vec2D delta,
      float timeStamp = 0,
      int pointerId = 0);
  /// The host's pixels per artboard unit, which scripts need to read a
  /// pointer's movement on screen. Until set it is the artboard's display
  /// scale, right for a layout fit alone.
  void deviceScale(Vec2D scale) { m_deviceScale = scale; }
  /// The pointer event under way, as the host sent it to the machine it
  /// drives.
  struct RootPointer
  {
    Vec2D position = Vec2D(0.0f, 0.0f);
    Vec2D deviceScale = Vec2D(1.0f, 1.0f);
  };
  static RootPointer rootPointer();
  /// The lock asked of the machine the host drives, null when it has none.
  static rcp<PointerLock> rootPointerLock();
  /// Asks for the lock for a drag with `button`, from inside a pointer event.
  /// The first to ask keeps it, a drag until its press ends.
  static void requestPointerLock(PointerButton button, bool unadjusted = false);
  /// Asks for the lock for a script, which keeps it until it lets go. False
  /// when refused outright.
  static bool requestPointerLock(ScriptedObject* owner, bool unadjusted = true);
  HitResult pointerScroll(
      Vec2D position,
      const ScrollEvent& event,
      float timeStamp = 0,
      int pointerId = 0) override;
  /// Whether anything under position would move for this scroll event. Lets
  /// a caller chain outward without committing the event first.
  bool wantsScroll(Vec2D position, const ScrollEvent& event);
  /// Whether a scroll gesture is latched here or in a nested artboard.
  bool hasScrollLatch();
  /// Whether an interactive scroll view sits under position at all, even
  /// one that cannot move. Keeps a gesture from escaping to the host.
  bool hasScrollTargetAt(Vec2D position);
  /// Whether an opaque hit that cannot scroll sits under position. It
  /// blocks scroll to whatever lies behind it, as hitOpaque does for
  /// pointer events.
  bool scrollOccludedAt(Vec2D position);
  /// Ends any scroll gesture in flight here, latch included.
  void cancelScroll();
  /// Whether a listener under position responds to presses of button,
  /// looking through nested artboards. Lets a host keep a mouse button for
  /// its own use wherever nothing in the scene wants it.
  bool listensToButtonAt(Vec2D position, PointerButton button);

  /// The capture phase of a pointer event: this machine's capture listeners
  /// and then those of every machine nested in it, outermost first, all
  /// ahead of the normal phase. A capture listener that includes a press
  /// type, stops propagation and is hovered on a down claims that pointer's
  /// gesture: until its release, normal handling under the listener's target
  /// -- its hit components and whole nested machines -- is off for that
  /// pointer. Without stopPropagation it only observes the press, though a
  /// drag type still takes the gesture once it starts dragging, as any drag
  /// listener here does.
  /// A capture target under an opaque hit drawn above it, from outside its
  /// own target, doesn't fire.
  ///
  /// The pointer methods run this themselves, once, at the root of the
  /// dispatch; a host only calls it when it runs the top level's normal
  /// phase itself (see captureRunByHost). Returns hit when a capture
  /// listener was under the pointer.
  HitResult capturePointer(
      Vec2D position,
      ListenerType hitType,
      int pointerId = 0,
      float timeStamp = 0,
      PointerButton button = PointerButton::primary);
  /// Whether this machine, or one nested in it, has a capture-phase
  /// pointer listener.
  bool hasCaptureListeners();
  /// Whether an opaque hit under position hides what lies below it from
  /// capture listeners, looking through nested artboards.
  bool pointerOccludedAt(Vec2D position);
  /// For a host that runs this machine's capture phase from its own top
  /// level, as the editor does from Dart: the pointer methods then never
  /// start one here.
  void captureRunByHost(bool value) { m_captureRunByHost = value; }
  /// Live instances, process-wide, with a capture-phase pointer listener of
  /// their own. While it is 0 no machine runs a capture phase, so a host
  /// running its own can skip reaching into nested machines.
  static uint32_t liveCaptureMachines();
  /// Tells every machine that the trees holding capture listeners may have
  /// changed, so the next dispatch from a root asks its tree again. Building
  /// or destroying a machine with one already does this; a host that puts
  /// an existing machine back into a tree (a list reusing a pooled row) has
  /// to.
  static void captureTopologyChanged();
  /// For a host outside the runtime that walks a pointer event's drawing
  /// passes itself, as the editor does from Dart: starts a dispatch, whose
  /// id the host hands hostHitPass with each pass it walks, highest first.
  /// The machines it reaches meanwhile walk that pass, as under a runtime
  /// host. drawing_pass::none ends the walk.
  static uint32_t beginHostHitDispatch();
  static void hostHitPass(int8_t pass, uint32_t dispatch);
  /// The passes such a host's capture listeners are drawn under an opaque
  /// hit in, for the machines it hosts, while it runs their capture phase.
  static void hostCaptureCoveredPasses(uint32_t passes);

  bool tryChangeState();
  /// Makes this (a text style's state machine, instanced for one Text)
  /// serve the runs of [text] drawn with [style]: its pointer listeners
  /// with no target listen to all of them as one target, and pointers
  /// arrive in the Text's artboard space, unmapped (the style artboard's
  /// own origin and transform mean nothing for a run).
  void serveTextStyle(Text* text, const TextStyleReference* style);
  bool hitTest(Vec2D position) const;
  /// hitTest, except that a scripted layout counts only inside its own
  /// box. Scripts are handed every pointer event and bounds-check
  /// themselves, so hitTest has to say yes everywhere once one listens;
  /// a host deciding whether a press is the scene's at all (or the
  /// window's, say) wants the box. A scripted drawable with no box still
  /// counts everywhere.
  bool hitTestBounded(Vec2D position) const;

private:
  bool hitTestInternal(Vec2D position, bool bounded) const;
  /// hasCaptureListeners for the root of a dispatch, cached until
  /// captureTopologyChanged: the uncached walk visits every machine in the
  /// tree, on every pointer event.
  bool treeHasCaptureListeners();

public:
  float durationSeconds() const override { return -1; }
  Loop loop() const override { return Loop::oneShot; }
  bool isTranslucent() const override { return true; }

  /// Allow anything referencing a concrete StateMachineInstace access to
  /// the backing artboard (explicitly not allowed on Scenes).
  Artboard* artboard() const { return m_artboardInstance; }

  void setParentStateMachineInstance(StateMachineInstance* instance)
  {
    m_parentStateMachineInstance = instance;
  }
  StateMachineInstance* parentStateMachineInstance()
  {
    return m_parentStateMachineInstance;
  }

  void setParentNestedArtboard(NestedArtboard* artboard)
  {
    m_parentNestedArtboard = artboard;
  }
  NestedArtboard* parentNestedArtboard() { return m_parentNestedArtboard; }
  void notify(const std::vector<EventReport>& events, NestedArtboard* context)
      override;
  void notifyListenerViewModels(const std::vector<ListenerViewModel*>& events);

  /// Tracks an event that reported, will be cleared at the end of the next
  /// advance.
  void reportEvent(Event* event, float secondsDelay = 0.0f) override;

  void applyEvents();

  void reportListenerViewModel(ListenerViewModel*);

  /// Gets the number of events that reported since the last advance.
  std::size_t reportedEventCount() const;

  /// Gets a reported event at an index < reportedEventCount().
  const EventReport reportedEventAt(std::size_t index) const;
  bool playsAudio() override { return true; }
  BindableProperty* bindablePropertyInstance(
      BindableProperty* bindableProperty) const;
  DataBind* bindableDataBindToSource(BindableProperty* bindableProperty) const;
  DataBind* bindableDataBindToTarget(BindableProperty* bindableProperty) const;

  /// Whether a change to `value` (a trigger fire, or any change a "changed"
  /// condition reads) is still pending for `layer`. A change is pending for
  /// one frame: until the end of the first frame in which `layer` searched
  /// its transitions after it happened, so it is gone even if no transition
  /// could take it then. A layer searched before a later one made the change
  /// gets it in its next search. And within that frame only until a
  /// transition `layer` takes has read the value (useViewModelValue).
  /// Changes made before this instance was created or reset, or while a host
  /// above it was collapsed or paused, are never pending for it. Except when
  /// it is created or reset while another machine advances (a list making
  /// its rows' machines): what is pending for that machine then is pending
  /// for it too.
  bool viewModelValueChanged(
      const ViewModelInstanceValue* value,
      const StateMachineLayerInstance* layer) const;
  /// Whether a fire of `trigger` happened after this instance last handled
  /// its view model listeners' reports (or was created or reset). A listener
  /// that binds then reports it, so a fire made before it was listening, by a
  /// script's init() or the host, still reaches it, while one a listener
  /// would already have handled isn't replayed.
  bool viewModelTriggerPendingForListeners(
      const ViewModelInstanceValue* trigger) const;
  /// Whether a change at `changeSequence` (ViewModelInstanceValue's change
  /// sequence) is still pending for `layer`'s transitions: the frame window
  /// of viewModelValueChanged, without its per-layer use. How a component's
  /// trigger compared as a number in a condition reads as fired. Without a
  /// layer, the window of the instance's earliest layer.
  bool changePending(
      uint64_t changeSequence,
      const StateMachineLayerInstance* layer = nullptr) const;
  /// Records that a transition `layer` took read `value`, so its pending
  /// change can't satisfy another of the layer's transitions this frame.
  void useViewModelValue(
      const ViewModelInstanceValue* value,
      const StateMachineLayerInstance* layer) const;

  /// Find the per-instance BindablePropertyNumber for the given shared
  /// StateTransition and property key (e.g. durationPropertyKey).
  /// Returns nullptr if no binding exists.
  BindablePropertyNumber* findTransitionPropertyInstance(
      const StateTransition* transition,
      uint32_t propertyKey) const;

  bool hasListeners() { return m_hitComponents.size() > 0; }
  bool hasFocusNodes();
  bool focusNext();
  bool focusPrevious();
  /// Move focus to the nearest focus stop in the given direction from the
  /// primary focus. Returns false when nothing is focused or no candidate
  /// lies that way.
  bool focusLeft();
  bool focusRight();
  bool focusUp();
  bool focusDown();
  void clearFocus();

  /// Route a key event to the focused element via the active focus manager.
  /// Returns true if the event was handled.
  bool keyInput(Key key, KeyModifiers modifiers, bool isPressed, bool isRepeat);

  /// A key a script hosting this artboard forwards (artboard:keyboardEvent):
  /// the focused element first, as keyInput, then a Tab it didn't take moves
  /// focus to the next stop (Shift+Tab the previous), as a host app does for
  /// a top-level artboard. A Tab that runs off either end clears focus and
  /// is left to the host, so focus can leave the artboard by keyboard. Only
  /// the first press moves; its repeats and its release are taken while
  /// focus is still in the artboard, so the host doesn't act on them.
  /// Returns true if the event was handled.
  bool hostedKeyInput(
      Key key,
      KeyModifiers modifiers,
      bool isPressed,
      bool isRepeat);

  /// Route committed text (a typed character, an Input Method Editor (IME)
  /// commit, a paste) to the focused element via the active focus manager.
  /// Returns true if the text was handled.
  bool textInput(const std::string& text);

  /// The selected text of the focused element, via the active focus manager.
  /// Empty when nothing with a selection is focused.
  std::string selectedText() const;

  void clearDataContext();
  void relinkDataContext() override;
  void rebuildDataBind(DataBind*) override;
  // The artboard bound through this machine is not a dependent of the
  // context itself, so context hooks reach it from here.
  void mainViewModelInstanceChanged() override;
  void updateDataBinds(bool applyTargetToSource = true) override;
  void addDirtyDataBind(DataBind* dataBind) override;
  void dataContextChanged() override;
  /// Whether this machine's per-frame work as a list row (advance,
  /// tryChangeState and updateDataBinds) would currently do nothing. See
  /// Artboard::rowQuietState.
  AdvancingComponent::QuietState rowQuietState();
  // Something may have changed this machine: wake its artboard if a host
  // had it quiet.
  void wakeRow();
  void dropInstanceValueBindsTargeting(Core* target) override;
  void internalDataContext(rcp<DataContext> dataContext);
  ScriptedObject* scriptedObject(const ScriptedObject*) const;

  /// Queue a focus event for deferred execution during advance().
  void queueFocusEvent(FocusListenerGroup* group, bool isFocus);

  /// Queue a semantic event for deferred execution during advance().
  void queueSemanticEvent(
      SemanticListenerGroup* group,
      SemanticActionType actionType);

  /// Fire a semantic action on the SemanticData with the given node ID.
  void fireSemanticAction(
      uint32_t semanticNodeId,
      SemanticActionType actionType);

  FocusManager* focusManager();

  /// Const overload of [focusManager], used by read-only consumers such as
  /// condition evaluation.
  const FocusManager* focusManager() const;

  /// Parses embedder gamepad batch bytes (same format as JS
  /// `GAMEPAD_BATCH_VERSION` in `registerGamepadInteractions`). Invokes
  /// `focusManager()->gamepadDispatch` for each record. Returns false if the
  /// buffer is invalid or truncated.
  bool submitGamepadsFromBuffer(const uint8_t* data, size_t length);

  /// Stores `snapshot` as the state of gamepad `snapshot.deviceId`, replacing
  /// any state already stored for it, and dispatches a connected event.
  /// `buttonMask` is derived from `buttonValues`. Rejects a snapshot with
  /// more than `kGamepadBatchMaxButtons` buttons or `kGamepadBatchMaxAxes`
  /// axes (see `rive/input/gamepad_batch.hpp`). When `needsAdvance` is
  /// given, it is set to whether a script received the connected event or
  /// the state machine needs an advance, which is how a listener reports
  /// receipt. It is false whenever the call is rejected.
  GamepadInputResult gamepadConnected(
      GamepadSnapshot snapshot,
      bool* needsAdvance = nullptr);

  /// Applies `changes` to the stored state of gamepad `deviceId`, then
  /// dispatches one event per change, each carrying the fully updated state.
  /// Rejects the whole call, applying nothing, if the device is not
  /// connected or any index is past the counts it connected with. When
  /// `pressOrReleaseNeedsAdvance` is given, it is set as `needsAdvance` is
  /// above, counting only changes that pressed or released a button.
  GamepadInputResult gamepadInputChanged(
      int32_t deviceId,
      Span<const GamepadInputChange> changes,
      bool* pressOrReleaseNeedsAdvance = nullptr);

  /// Removes the stored state of gamepad `deviceId` and dispatches a
  /// disconnected event. Rejects a device that is not connected, dispatching
  /// nothing. When `needsAdvance` is given, it is set as it is by
  /// `gamepadConnected`.
  GamepadInputResult gamepadDisconnected(
      int32_t deviceId,
      bool* needsAdvance = nullptr);

  /// Forward `invocation` to every `ScriptedDrawable` in this state machine
  /// whose script declares a gamepad handler (`wantsGamePad()`), skipping
  /// `alreadyDispatched` (typically the focus-tree recipient) so a script
  /// is never invoked twice for the same event. Used by gamepad dispatch
  /// after the focus bubble so non-focused scripts can still react.
  HitResult broadcastGamepadToScriptedDrawables(
      const ListenerInvocation& invocation,
      ScriptedDrawable* alreadyDispatched);

  /// Set an external focus manager to use instead of the internal one.
  /// This is used when a nested artboard should share focus with its parent.
  /// If the focus tree was already built with a different manager, it will
  /// be rebuilt with the new manager. With [buildTree] false the new tree is
  /// left to the caller, which builds it where it belongs (see
  /// Artboard::adoptFocusManager).
  void setExternalFocusManager(FocusManager* manager, bool buildTree = true);

  /// Set focus to a specific FocusData's node.
  void setFocus(FocusData* focusData);

  /// Queue a focus change requested by a FocusAction, to be applied once the
  /// artboard's components are up to date for the frame. See
  /// FocusManager::PendingFocusRequest for why this is deferred rather than
  /// applied where the action runs.
  void queueFocusTarget(FocusData* focusData);
  void queueClearFocus();
  /// [traversalKind]: 0=next, 1=previous, 2=up, 3=down, 4=left, 5=right
  /// (sync with FocusActionTraversal's traversalKind property).
  void queueFocusTraversal(uint32_t traversalKind);

  /// Snapshot of the current focus state. Designed for host polling (e.g.
  /// deciding whether to show a soft keyboard / IME). Cheap to query;
  /// future fields (e.g. keyboard type) will be added additively.
  struct FocusState
  {
    /// True if any element currently holds focus in this state machine's
    /// active focus manager (internal or external).
    bool hasFocus = false;
    /// True if the focused element accepts keyboard input — i.e. a
    /// TextInput, or a FocusData target with registered key/text-input
    /// listeners. False when nothing is focused.
    bool expectsKeyboardInput = false;
    /// True if the focused element or an ancestor takes typed text.
    bool expectsTextInput = false;
  };
  FocusState focusState() const;

  /// Get the semantic manager for this state machine instance.
  /// Returns the external manager if set, otherwise the internal one.
  /// Returns nullptr if semantics has not been enabled. Out of line because
  /// both managers live in the SMIInputExtras cluster.
  SemanticManager* semanticManager() const;

  /// Enable semantics for this state machine instance. Creates the
  /// internal SemanticManager (if no external one was set) and builds
  /// the semantic tree. This is a no-op if semantics is already enabled.
  void enableSemantics();

  /// Set an external semantic manager to use instead of the internal one.
  /// Used when a nested artboard should share the parent's semantic tree.
  /// Rebuilds the semantic tree with the new manager if already built.
  /// @param parentNode If provided, the rebuilt tree is attached under it;
  /// nullptr attaches at the manager root.
  void setExternalSemanticManager(
      SemanticManager* manager,
      rcp<SemanticNode> parentNode = nullptr);

  // Whether instances made from here on collect the properties several of
  // their layers key and set each once a frame (see
  // StateMachine::layerConflicts). On by default; off applies each layer's
  // writes straight to the objects, as before.
  static bool sm_layerAccumulatorEnabled;

#ifdef TESTING
  // Whether instances made from here on share one bindable among the binds
  // that always hold the same value (see StateMachine::bindableTwins). On by
  // default.
  static bool sm_shareBindables;
  // Whether a layer whose held pose a change unsettled searches before it
  // re-applies the pose, and stays as it is when the search changes
  // nothing. On by default.
  static bool sm_searchBeforeReapply;
  // Whether a layer going back to the state it just left reuses that
  // state's instance (see StateInstance::restart). On by default.
  static bool sm_reuseStateInstances;
  // State instances reused that way, across every machine.
  static uint64_t sm_reusedStateInstances;
  // Whether this instance collects its layers' shared writes.
  bool hasLayerAccumulator() const { return m_layerWrites.get() != nullptr; }
  size_t hitComponentsCount() { return m_hitComponents.size(); };
  HitComponent* hitComponent(size_t index)
  {
    if (index < m_hitComponents.size())
    {
      return m_hitComponents[index].get();
    }
    return nullptr;
  }
  const LayerState* layerState(size_t index);
  /// The embedder gamepad state submitted for deviceId, or null when no
  /// such device is connected. Defined in gamepad_batch.cpp, where
  /// SMIInputExtras is complete.
  const GamepadSnapshot* testing_getGamepadSnapshot(int32_t deviceId) const;
  // Whether the layer would skip its next advance (see
  // StateMachineLayerInstance::isFrozen), given nothing changes before it.
  bool isLayerFrozen(size_t index) const;
  // Whether the layer is mixing a transition in, or still applies the values
  // one mixes from.
  bool isLayerMixing(size_t index) const;
  // Whether this instance tracks view model changes at all, and whether it
  // keeps a change window per layer (see SMIBindables::layerChanges).
  bool tracksViewModelChanges() const { return bindables() != nullptr; }
  bool hasLayerChangeWindows() const;
  // Transition searches skipped because the layer had settled, across every
  // instance (see StateMachineLayerInstance::updateState).
  static thread_local uint64_t sm_settledLayerSkips;
  // Layer advances skipped because the layer was frozen: settled in a state
  // that keys nothing and waits on no exit time.
  static thread_local uint64_t sm_frozenLayerAdvances;
  // The subset of those resting on a pose whose values were already in place
  // (each one verified against the artboard).
  static thread_local uint64_t sm_frozenPoseAdvances;
  // Machines visited by capturePointer, across every instance. Stays put
  // while nothing in the process has a capture listener.
  static thread_local uint64_t sm_capturePassVisits;
  // Advances advanceAndApply(float) skipped, across every instance, because
  // the machine had settled with only its scripts' async work outstanding
  // and nothing woke it since (see Artboard::markQuietAwaitingAsync).
  static thread_local uint64_t sm_asyncSkips;
  // Whether each skipped advance runs anyway and stops loudly if it did
  // work, as ArtboardComponentList::sm_verifyQuietRows does for quiet rows.
  // On by default.
  static bool sm_verifyAsyncSkips;
#endif
  void enablePointerEvents(int pointerId = 0);
  void disablePointerEvents(int pointerId = 0);
  /// Whether disablePointerEvents turned pointerId off from outside this
  /// machine (a host's drag or capture claim, or the embedder), and
  /// nothing has turned it back on.
  bool isPointerDisabled(int pointerId) const;
  /// The exit a host sends when something it draws above this machine's
  /// contents covers the pointer, which hasn't left. Unlike pointerExit, it
  /// leaves the pointer off if it was: the drag or claim that turned it off
  /// still holds.
  /// Pass lifted for an up under the cover: a script's press then ends.
  HitResult hoverExit(Vec2D position, int pointerId = 0, bool lifted = false);
  /// The exit a host sends a machine it is about to stop showing (a list
  /// row going). Unlike pointerExit, nothing that turned the pointer off
  /// for this machine or a machine it hosts (a drag, a capture claim) keeps
  /// a listener from seeing the pointer leave: there is no release to wait
  /// for.
  HitResult dropPointer(Vec2D position, int pointerId = 0);
  /// Nested drag arbitration, for a scroll view's listener group (see
  /// DraggableConstraintListenerGroup::DragRole). travel and delta are in
  /// the group's own space.
  ///
  /// Whether group, past its threshold, should leave the drag to a view it
  /// is nested with: one scrolling the axis most of travel is on, or one
  /// around it that can move when it can't.
  bool deferDrag(
      int pointerId,
      DraggableConstraintListenerGroup* group,
      Vec2D travel);
  /// Makes group the one view pointerId drags.
  void claimDrag(int pointerId, DraggableConstraintListenerGroup* group);
  /// Whether a view group is nested with, with pointerId pressed on it, has
  /// the drag.
  bool dragOwnedAround(int pointerId, DraggableConstraintListenerGroup* group);
  /// Has the views group is nested with follow toPointerId in place of
  /// fromPointerId, for a finger that took group's drag.
  void passDrag(
      int fromPointerId,
      int toPointerId,
      DraggableConstraintListenerGroup* group);
  /// Delivers what this machine and the machines it hosts reported since
  /// their advances (events, view model listener reports), deepest first as
  /// their advances would, for a machine its host is about to drop or reset
  /// while it is still bound to the data those reports act on.
  void applyPendingReports();
  /// Runs the focus and blur listeners queued since the last advance, on
  /// this machine and the machines it hosts, for the same host: a row that
  /// gives up focus as its list recycles it gets no advance to run them in,
  /// and the focus may have been in an artboard or a list the row hosts.
  void applyQueuedFocusEvents();
  void dispose();

private:
  const StateMachine* m_machine;
  std::vector<SMIInput*> m_inputInstances; // we own each pointer
  StateMachineLayerInstance* m_layers = nullptr;
  // Set once from machine->layerCount() and never mutated; a machine has far
  // fewer than 65536 layers. Kept adjacent to the other scalars so they
  // share one 8 B slot with m_advanceChangeSerial instead of opening more.
  uint16_t m_layerCount = 0;
  uint8_t m_drawOrderChangeCounter = 0;
  // One bit each, sharing the byte after m_drawOrderChangeCounter; bit-fields
  // can't have default member initializers before C++20, so the constructor
  // sets them.
  bool m_needsAdvance : 1;
  // Settled layers, see StateMachineLayerInstance::updateState: a bind was
  // dirtied and not yet applied, so bindables may still hold old values.
  bool m_bindsPending : 1;
  // Some layer is settled, so unsettleLayers has work to do.
  bool m_anySettled : 1;
  // Set as the destructor starts. The artboard may already be gone (a host
  // can destroy it first), so nothing may wake its row from then on.
  bool m_destroying : 1;
  // Pointer positions arrive in the space of the Text this state machine
  // serves (see serveTextStyle), not mapped into the artboard's content.
  bool m_hostSpacePointers : 1;
  // Set while a host machine forwards a pointer event here: the host already
  // ran the capture phase over this machine, so updateListeners doesn't.
  bool m_hostDispatching : 1;
  // See captureRunByHost.
  bool m_captureRunByHost : 1;
  // See inPointerMiss.
  bool m_inPointerMiss : 1;
  // See inHoverExit.
  bool m_inHoverExit : 1;
  // The last advanceAndApply(float) settled with only its scripts' async
  // work outstanding and marked the artboard quiet, so frames skip the
  // advance until something wakes it (see skipWhileAwaitingAsync).
  bool m_awaitingAsync : 1;
  // The artboard's changeSerial() when the last advance started. A layer
  // resting on a pose re-applies it only if the serial moved since then
  // (see StateMachineLayerInstance::isFrozen).
  uint32_t m_advanceChangeSerial = 0;
  std::vector<std::unique_ptr<HitComponent>> m_hitComponents;
  std::vector<std::unique_ptr<ListenerGroup>> m_listenerGroups;
  // Owns the in-flight scroll gesture. Latched for the whole gesture:
  // re-picking per event would hand a flick's tail to the outer view.
  HitComponent* m_scrollLatch = nullptr;
  // Pointers disablePointerEvents turned off. A hover exit keeps them off;
  // a real exit forgets them, as it does every other per-pointer state.
  LazyVector<int> m_disabledPointerIds;
  // Tracks outstanding presses by pointer ID and button so pointerCancel
  // is a no-op unless the pointer still has at least one button down.
  // Track presses where the high-level runtime delivers input, not in each
  // nested state machine. A state machine with only scripted drawables may
  // have no listener groups to track them.
  LazyVector<std::pair<int, PointerButton>> m_pressedButtons;
  /// Zero until the host says.
  Vec2D m_deviceScale = Vec2D(0.0f, 0.0f);
  StateMachineInstance* m_parentStateMachineInstance = nullptr;
  NestedArtboard* m_parentNestedArtboard = nullptr;

  void unbind();
  void removeEventListeners();
  void initScriptedObjects();
  // Something a settled layer's conditions read may have changed: search
  // every layer again on its next update.
  void unsettleLayers();
  // `layer` is about to search its transitions: view model changes made from
  // here on are new to it. See viewModelValueChanged.
  void markViewModelChangesSearched(const StateMachineLayerInstance* layer);
  // A frozen `layer` skipped its advance without searching. It still had
  // its frame, so changes made so far aren't pending for it when it next
  // searches: a fire on an instance this machine binds later must not
  // replay. Without a host loop that searches it (tryChangeState), nothing
  // else would move its window.
  void markFrozenLayerSearched(const StateMachineLayerInstance* layer);
  // Where `layer` sits in m_layers, or m_layerCount if it isn't one of them.
  size_t layerIndex(const StateMachineLayerInstance* layer) const;
  // The baseline of `layer`'s change window: where changes pending for it
  // this frame start. The earliest layer's without a layer.
  uint64_t changeBaselineFor(const StateMachineLayerInstance* layer) const;
  // No view model change made so far is pending for this instance any more.
  void forgetViewModelChanges();

  // Cold clusters. See state_machine_instance_clusters.hpp.
  Sidecar<SMIReporting> m_reporting;
  Sidecar<SMIBindables> m_bindables;
  Sidecar<SMIInputExtras> m_inputExtras;
  Sidecar<SMIScripting> m_scripting;
  // What the layers apply to the properties several of them key, set when
  // they have all applied. Only for a machine that has such properties (see
  // StateMachine::layerConflicts).
  Sidecar<BlendAccumulator> m_layerWrites;
  // Sets everything the layers wrote to m_layerWrites. Before anything
  // else could read or write those properties: an action, a reset or hold,
  // a transition search reading objects, the instance's binds.
  void flushLayerWrites();

  // Read accessors — null when the cluster's feature is unused, which every
  // caller must handle. The ensure...() variants allocate and are defined in
  // the .cpp, where the cluster types are complete.
  const SMIReporting* reporting() const { return m_reporting.get(); }
  SMIReporting* reporting() { return m_reporting.get(); }
  SMIReporting& ensureReporting();
  const SMIBindables* bindables() const { return m_bindables.get(); }
  SMIBindables& ensureBindables();
  const SMIInputExtras* inputExtras() const { return m_inputExtras.get(); }
  SMIInputExtras* inputExtras() { return m_inputExtras.get(); }
  SMIInputExtras& ensureInputExtras();
  const SMIScripting* scripting() const { return m_scripting.get(); }
  SMIScripting& ensureScripting();

  // True while any reported event or viewModel listener is still waiting to
  // be delivered — the "keep advancing" condition for advance() and
  // advanceAndApply(). One null check on the cold cluster replaces two
  // .empty() probes on containers that were inline for every instance.
  bool hasPendingReports() const;

  void processFocusEvents();

  // Root artboard of this instance's tree, used to tag deferred focus
  // requests so a manager shared across independent roots drains each root's
  // requests only after that root has updated. See
  // FocusManager::PendingFocusRequest.
  const Artboard* rootArtboard() const;

  void processSemanticEvents();

public:
  // Whether a transition condition of this machine runs a script. Its
  // answer reads script state that changes without any dirt or report, so
  // its layers search every frame (see StateMachine::readsPendingChanges'
  // settle-safety) and nothing could wake a skipped one.
  bool ownsScriptedConditions() const;

private:
  // advanceAndApply(float) settled with only its scripts' async work
  // keeping it going: marks the artboard so any change wakes it.
  void armAwaitingAsync();
  // Whether advanceAndApply(float) can skip this frame's advance: armed, and
  // nothing woke the artboard, queued work here or moved the view model
  // change sequence since, while the async work is still out.
  bool skipWhileAwaitingAsync(float seconds);

#ifdef WITH_RIVE_TOOLS
public:
  void onInputChanged(InputChanged callback)
  {
    m_inputChangedCallback = callback;
  }
  void onDataBindChanged(DataBindChanged callback);
  InputChanged m_inputChangedCallback = nullptr;

  /// Nested scroll drag arbitration (see DraggableConstraintListenerGroup)
  /// with a host that isn't a StateMachineInstance: the editor, whose own
  /// artboard runs in Dart and hosts this machine. The host describes its
  /// scroll views around this machine that could still take the drag before
  /// each pointer event it passes in, and asks after it whether a view in
  /// here did. Travel and directions cross as they are, as between machines.
  struct HostDragRival
  {
    // A DraggableConstraintDirection.
    uint8_t direction;
    // The ways the view can still move: bits for right, left, down and up,
    // as the pointer travels.
    uint8_t ways;
    float threshold;
  };
  void clearHostDragRivals() { m_hostDragRivals.clear(); }
  void addHostDragRival(uint8_t direction, uint8_t ways, float threshold)
  {
    m_hostDragRivals.push_back({direction, ways, threshold});
  }
  /// Whether a view in here claimed the drag since the last call, which
  /// locks the host's.
  bool takeHostDragClaim()
  {
    bool claimed = m_hostDragClaimed;
    m_hostDragClaimed = false;
    return claimed;
  }
  /// Whether a host view scrolling direction, past its threshold, should
  /// leave the drag to a view in here (deferDrag, for the host's view).
  bool hostDragDefers(int pointerId, uint8_t direction, Vec2D travel);
  /// A host view claimed the drag (claimDrag).
  void hostDragClaimed(int pointerId);

  /// Calls visit with each scroll view here pointerId is pressed on, and
  /// adds the machines hosted here to machines.
  template <typename F>
  void visitDragParticipants(
      int pointerId,
      F&& visit,
      std::vector<StateMachineInstance*>& machines);

private:
  // The machine the host passes events to, which holds its views.
  StateMachineInstance* hostDragRoot();
  LazyVector<HostDragRival> m_hostDragRivals;
  bool m_hostDragClaimed = false;
#endif
};

class HitComponent
{
public:
  Component* component() const { return m_component; }
  HitComponent(Component* component, StateMachineInstance* stateMachineInstance)
      : m_component(component)
      , m_stateMachineInstance(stateMachineInstance)
  {}
  virtual ~HitComponent() {}
  virtual HitResult processEvent(
      Vec2D position,
      ListenerType hitType,
      bool canHit,
      float timeStamp = 0,
      int pointerId = 0,
      PointerButton button = PointerButton::primary) = 0;
  virtual HitResult processGamepadInvocation(
      const ListenerInvocation& invocation,
      ScriptedDrawable* alreadyDispatched) = 0;
  virtual void prepareEvent(
      Vec2D position,
      ListenerType hitType,
      int pointerId) = 0;
  virtual bool hitTest(Vec2D position) const = 0;
  /// The drawing passes this draws in, which order it among everything
  /// else hit. 0 when it isn't drawn, as for an artboard's own listeners:
  /// those go first, as without passes.
  virtual uint32_t drawingPasses();
  /// See StateMachineInstance::hitTestBounded; the same as hitTest for
  /// everything but scripted drawables.
  virtual bool hitTestBounded(Vec2D position) const
  {
    return hitTest(position);
  }
  virtual void enablePointerEvents(int pointerId = 0) {}
  virtual void disablePointerEvents(int pointerId = 0) {}
  /// Appends the state machines this component passes pointer events on
  /// to: a nested artboard's, the rows a list shows, a Text's style runs'.
  virtual void hostedMachines(std::vector<StateMachineInstance*>& out) {}
  /// Scroll dispatch. wantsScroll is the interest test; scrollGestureActive
  /// keeps the latch alive between events.
  virtual bool wantsScroll(Vec2D position, const ScrollEvent& event)
  {
    return false;
  }
  virtual bool scrollGestureActive() { return false; }
  /// Ends any scroll gesture this component owns.
  virtual void cancelScroll() {}
  /// Whether an interactive scroll view sits under position at all, even
  /// one that cannot move right now.
  virtual bool hasScrollTarget(Vec2D position) { return false; }
  /// Whether an opaque hit that cannot scroll sits under position. Ends
  /// the walk: nothing behind it may take the event, as with hitOpaque.
  virtual bool occludesScroll(Vec2D position) { return false; }
  /// Whether a listener under position responds to presses of button.
  virtual bool listensToButtonAt(Vec2D position, PointerButton button)
  {
    return false;
  }
  /// Whether an opaque hit sits under position, blocking presses from
  /// reaching whatever lies behind it, as hitOpaque does in processEvent.
  virtual bool occludesPointer(Vec2D position) { return false; }
  virtual HitResult processScroll(
      Vec2D position,
      const ScrollEvent& event,
      float timeStamp,
      int pointerId)
  {
    return HitResult::none;
  }
  /// Whether a machine this hosts, or one nested in it, has a capture
  /// listener: the capture phase only descends where one does.
  virtual bool hasCaptureListeners() { return false; }
  /// The capture phase, for hit components that host other machines.
  virtual HitResult capturePointer(
      Vec2D position,
      ListenerType hitType,
      int pointerId,
      float timeStamp,
      PointerButton button)
  {
    return HitResult::none;
  }
  /// Whether an opaque hit under position hides capture listeners drawn
  /// below it. Unlike occludesPointer it looks into nested artboards, whose
  /// opaque contents (a text input, say) cover what lies under them too.
  virtual bool blocksCapture(Vec2D position)
  {
    return occludesPointer(position);
  }
#ifdef TESTING
  int earlyOutCount = 0;
#endif

protected:
  Component* m_component;
  StateMachineInstance* m_stateMachineInstance;
};

} // namespace rive
#endif
