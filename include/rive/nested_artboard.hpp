#ifndef _RIVE_NESTED_ARTBOARD_HPP_
#define _RIVE_NESTED_ARTBOARD_HPP_

#include "rive/generated/nested_artboard_base.hpp"
#include "rive/artboard_host.hpp"
#include "rive/artboard_referencer.hpp"
#include "rive/data_bind_path_referencer.hpp"
#include "rive/data_bind/data_context.hpp"
#include "rive/viewmodel/viewmodel_instance_value.hpp"
#include "rive/hit_info.hpp"
#include "rive/input/focusable.hpp"
#include "rive/animation/listener_invocation.hpp"
#include "rive/span.hpp"
#include "rive/advancing_component.hpp"
#include "rive/resetting_component.hpp"
#include "rive/viewmodel/viewmodel_instance_artboard.hpp"
#include "rive/input/focus_node.hpp"
#include "rive/nested_artboard_host_flags.hpp"
#include "rive/refcnt.hpp"
#include "rive/file.hpp"
#include <stdio.h>

namespace rive
{

class ArtboardInstance;
class FocusManager;
class NestedAnimation;
class ComponentOrigin;
class NestedEventListener;
class NestedEventNotifier;
class NestedInput;
class NestedStateMachine;
class StateMachineInstance;
class MeshDrawable;
class NestedArtboardMeshHost;
class NestedArtboard : public NestedArtboardBase,
                       public AdvancingComponent,
                       public ResettingComponent,
                       public ArtboardHost,
                       public ArtboardReferencer,
                       public Focusable
{
protected:
  // The bindable m_Instance was cloned from, when a view model artboard
  // property supplied one. The clone shares the definitions of the file
  // the bindable pins, which may be a different file with no other owner,
  // so the bindable is released only after m_Instance is gone. Declared
  // before m_Instance so it is also destroyed after it.
  rcp<BindableArtboard> m_mountedBindable;
  std::unique_ptr<ArtboardInstance> m_Instance;                  // may be null
  std::unique_ptr<NestedStateMachine> m_boundNestedStateMachine; // may be null
  std::vector<NestedAnimation*> m_NestedAnimations;
  File* m_file = nullptr;
  rcp<ViewModelInstance> m_viewModelInstance = nullptr;
  rcp<DataContext> m_dataContext = nullptr;
  // Supplied with the mounted artboard by its property; kept on every
  // non-stateful bind.
  rcp<ViewModelInstance> m_ownViewModelInstance;
  // VMI actively used for binding. Either the stateful child VMI (borrowed
  // from children(); freed by the parent Artboard's m_Objects teardown) or a
  // dynamically-created bound VMI for a different ViewModel (owned here, see
  // m_ownsActiveVmi).
  ViewModelInstance* m_activeViewModelInstance = nullptr;
  // Global ViewModelInstance children — appended to the data context passed
  // down to the wrapped artboard. The artboard's m_Objects owns the
  // construction ref; this list holds an extra ref (see ref_rcp in
  // onAddedClean) so it stays valid regardless of teardown ordering.
  std::vector<rcp<ViewModelInstance>> m_globalViewModelInstances;
  /// Structural scope for data-bound hosts only
  rcp<FocusNode> m_focusScope;
  void cloneReferencesInto(NestedArtboard* clone) const;

private:
  friend class NestedArtboardMeshHost;
  // Null until a mesh or N-Slice attaches, so other instances pay a pointer.
  std::unique_ptr<NestedArtboardMeshHost> m_meshHost;
  // Null until a state machine registers for the events of a deferred
  // host's nested animations (deferNestedEventListener).
  std::unique_ptr<NestedEventNotifier> m_deferredEventListeners;
  // The artboard a deferred host mounts: what its source host references.
  Artboard* deferredSource() const;
  // The nested inputs back to their source's values, with no trigger held:
  // what a value set while the host was deferred left behind (remount).
  void resetHeldInputs();
  // A deferred host lets go of the data context it would bind on mounting
  // (clearDataContext, unbind).
  void forgetDeferredDataContext();
  MeshDrawable* hostedMesh() const;
  float m_cumulatedSeconds = 0;
  // True if m_activeViewModelInstance is a dynamically-created bound VMI
  // that must be unref'd by this NestedArtboard.
  bool m_ownsActiveVmi = false;
  NestedArtboardHostFlags m_hostFlags = NestedArtboardHostFlags::none;
  // The mounted instance's changeSerial() when this host last told its layer
  // masks about it. See syncLayerMasks.
  uint32_t m_layerMaskSerial = 0;
  // Something may have changed this host: wake the artboard it is in if a
  // host had it quiet.
  void wakeRow();
  // The referenced artboard is about to be replaced or dropped: a
  // transition that lent its nodes to a script ends that loan first.
  void artboardReplacing();
  void nest(Artboard* artboard);
  void syncLayerMasks();
  void invalidateLayerMasks();
  void detectArtboardDataBinding();
  bool tryScheduleBindStateful();
  void bindStateful();
  // Walks children() for the first ViewModelInstance child (the stateful
  // component VMI authored in the editor). Returns nullptr if none.
  ViewModelInstance* findStatefulChildVmi() const;
  // Releases the current active VMI if owned, then assigns the new one.
  void setActiveViewModelInstance(ViewModelInstance* vmi, bool owns);
  /// Create/attach this host's persistent focus scope (data-bound hosts
  /// only). With `place` true (full build pass) the scope is re-appended
  /// under `parentNode` so append order matches the hierarchy walk; with
  /// `place` false an already-registered scope is never moved.
  void registerFocusScope(
      FocusManager* focusManager,
      rcp<FocusNode> parentNode,
      bool place);

public:
#ifdef WITH_RIVE_EDITOR
  void editorPrepareForDestruction() override;
#endif
#ifdef TESTING
  /// How many times any host has put its nested inputs back to their
  /// source's values (remount), each a lookup per input.
  static int testing_heldInputResets;
  /// Bind walks skipped for having no bind work below (updateDataBinds).
  /// Atomic: separate artboards can update on several threads at once.
  static std::atomic<uint64_t> sm_bindWalkSkips;
#endif
  /// True when this host can receive runtime artboard swaps and therefore
  /// owns (or will own) a persistent focus scope.
  bool isArtboardDataBound() const
  {
    return enums::is_flag_set(
        m_hostFlags,
        NestedArtboardHostFlags::artboardDataBound);
  }

  /// The structural focus scope a data-bound host builds what it shows
  /// under, once it has been registered with a manager; null otherwise.
  FocusNode* focusScope() const { return m_focusScope.get(); }

  /// Register this host's focus scope (if data-bound) and rebuild the nested
  /// instance focus tree under the parent FocusManager. Called from the
  /// hierarchical focus-tree build (Artboard::buildFocusTree) and from the
  /// data-bound artboard swap path.
  /// @param fallbackParent Parent used when the host has no closest ancestor
  ///        FocusNode.
  /// @param placeScope True only from the full build pass, which is the
  ///        ordering authority: the scope is re-appended at the walk's
  ///        current position. All other callers leave placement untouched.
  /// @param forceRebuild When true (the default), always tear down and
  ///        rebuild the nested instance's focus subtree. When false, skip the
  ///        rebuild if the subtree already shares this manager, preserving
  ///        focus resting inside an untouched instance. The full build pass
  ///        passes false unless it just re-wired the manager (which rebuilds
  ///        at the root and requires re-homing).
  void syncNestedFocusTree(
      rcp<FocusNode> fallbackParent,
      bool placeScope = false,
      bool forceRebuild = true);

  NestedArtboard();
  ~NestedArtboard() override;

  // Creates the mesh host on first use; only MeshHost::from should call it.
  NestedArtboardMeshHost* meshHost();
  NestedArtboardMeshHost* meshHostIfAny() const { return m_meshHost.get(); }
  StatusCode onAddedClean(CoreContext* context) override;
  void draw(Renderer* renderer) override;
  bool willDraw() override;
  Core* hitTest(HitInfo*, const Mat2D&) override;
  void addNestedAnimation(NestedAnimation* nestedAnimation);
  void clearNestedAnimations();
#ifdef WITH_RIVE_EDITOR
  /// Idempotent add — `NestedAnimation::editorParentChanged`
  /// calls this when transitioning into us as the parent.
  void addNestedAnimationForEditor(NestedAnimation* nestedAnimation);
  /// Remove if present — `editorParentChanged` calls this when
  /// transitioning away (re-parent or unregister).
  void removeNestedAnimationForEditor(NestedAnimation* nestedAnimation);
#endif
  void updateArtboard(
      ViewModelInstanceArtboard* viewModelInstanceArtboard) override;
  /// With mount false, only lets go of the artboard the value replaces, for
  /// a later call to mount the new one.
  virtual void swapArtboard(
      ViewModelInstanceArtboard* viewModelInstanceArtboard,
      bool mount);
  /// Whether remount() would bring this host back to how it was instanced:
  /// it mounts the artboard it was authored with. One bound to an artboard
  /// property mounts whatever that names, and a stateful one keeps view model
  /// instances of its own.
  bool canRemount() const { return !isArtboardDataBound() && !isStateful(); }
  /// Replaces the mounted instance with a new one of the same artboard, and
  /// the nested animations' instances with new ones on it, as if this host
  /// had just been instanced. A list does this for the rows it hands to
  /// another item, before binding them to it.
  virtual void remount();
  /// Whether this host was cloned collapsed and has not mounted its artboard
  /// yet (File::defersCollapsedNestedArtboards).
  bool isInstanceDeferred() const
  {
    return enums::is_flag_set(
        m_hostFlags,
        NestedArtboardHostFlags::deferredInstance);
  }
  /// Mounts the artboard a deferred host was cloned without, as instancing
  /// would have: its nested animations' instances, the data context it was
  /// handed, its focus and semantic trees. No-op when nothing is deferred.
  virtual void mountDeferred();
  /// Holds [listener] for the instances of the nested animations a deferred
  /// host creates when it mounts. A state machine on the artboard this host
  /// sits in registers here while there is nothing to register with.
  void deferNestedEventListener(NestedEventListener* listener);
  int referencedArtboardId() override;
  void referencedArtboard(Artboard* artboard) override;
  size_t artboardCount() override { return 1; }
  int type() const override { return coreType(); }
  ArtboardInstance* artboardInstance(int index = 0) override
  {
    return m_Instance.get();
  }
  BoundsFidelity paintedWorldBounds(AABB* out) override;
  /// The box of the artboard it shows, in its own space, where it draws
  /// it; empty with nothing mounted.
  AABB localBounds() const override;

  /// The artboard this one nests, decoded if the import deferred its body
  /// (Artboard::decoded; it may not have been instanced yet).
  Artboard* sourceArtboard();
#ifdef WITH_RIVE_EDITOR
  /// Shows nothing, for a source that went or that shows this in turn.
  void clearSourceForEditor() { m_referencedArtboard = nullptr; }
#endif

  // Pushes the optional ComponentOrigin child's origin (if any) onto the
  // mounted artboard instance. No-op when there is no override child, so
  // nested artboards without an override carry no per-instance origin state.
  void applyOriginOverride();

  StatusCode import(ImportStack& importStack) override;
  Core* clone() const override;
  bool collapse(bool value) override;
  void update(ComponentDirt value) override;

  bool hasNestedStateMachines() const;
  Span<NestedAnimation*> nestedAnimations();
  NestedArtboard* nestedArtboard(std::string name) const;
  NestedStateMachine* stateMachine(std::string name) const;
  NestedInput* input(std::string name) const;
  NestedInput* input(std::string name, std::string stateMachineName) const;

  Vec2D measureLayout(
      float width,
      LayoutMeasureMode widthMode,
      float height,
      LayoutMeasureMode heightMode) override;
  void controlSize(
      Vec2D size,
      LayoutScaleType widthScaleType,
      LayoutScaleType heightScaleType,
      LayoutDirection direction) override;

  /// Convert a world space (relative to the artboard that this
  /// NestedArtboard is a child of) to the local space of the Artboard
  /// nested within. Returns true when the conversion succeeds, and false
  /// when one is not possible. When the artboard is drawn through a mesh
  /// the point follows its deformation, and `offMesh` is set when it falls
  /// past the mesh's edge. `toLocal`, when given, is set to the affine map
  /// used there: through a mesh, that of the triangle under `world`.
  bool worldToLocal(
      Vec2D world,
      Vec2D* local,
      bool* offMesh = nullptr,
      Mat2D* toLocal = nullptr);
  void decodeDataBindPathIds(Span<const uint8_t> value) override;
  void copyDataBindPathIds(const NestedArtboardBase& object) override;
  void bindViewModelInstance(
      rcp<ViewModelInstance> viewModelInstance,
      rcp<DataContext> parent) override;
  void internalDataContext(rcp<DataContext> dataContext) override;
  void relinkDataContext(rcp<ViewModelInstance> viewModelInstance) override;
  void clearDataContext() override;
  void unbind() override;
  void updateDataBinds() override;
  bool hasBindWork() override;

  float calculateLocalElapsedSeconds(float elapsedSeconds);
  bool advanceComponent(
      float elapsedSeconds,
      AdvanceFlags flags = AdvanceFlags::Animate |
                           AdvanceFlags::NewFrame) override;
  QuietState quietState() override;
  // Whether, collapsed and marked, this host can skip its advances (see
  // quietState): no machine in it, or in what it hosts, reads pending
  // changes.
  bool skippableWhileCollapsed();
  // The mounted instance, marked quiet with the row hosting this (see
  // Artboard::markHostedQuiet), saw something that may change it.
  void hostedRowWoke(Artboard* artboard, uint32_t row) override;
  // Both change what quietState answers.
  void isPausedChanged() override;
  void quantizeChanged() override;
  void reset() override;
  Artboard* parentArtboard() override { return artboard(); }
  Artboard* nestingArtboard() override { return artboard(); }
  Vec2D hostTransformPoint(const Vec2D&, ArtboardInstance*) override;
  Mat2D worldTransformForArtboard(ArtboardInstance*) override;
  bool hitTestHost(
      const Vec2D& position,
      bool skipOnUnclipped,
      ArtboardInstance* artboard) override;
  void markHostTransformDirty() override { markTransformDirty(); }
  void file(File*) override;
  File* file() const override;
  const File* foreignFile() const override;
  Component* hostComponent() override { return this; }
  /// Under the structural scope when this host has one in a manager, else
  /// under the closest focus node around this host, beside its own
  /// FocusData: where syncNestedFocusTree builds it.
  bool hostedFocusParent(const Artboard* hosted, rcp<FocusNode>* parent)
      override;
  // This one or the artboard it hosts scopes its passes.
  bool scopesHostedDrawingPasses() override;

protected:
  uint32_t hostedDrawingPasses() override;
  void scopesDrawingPassesChanged() override;

private:
  // The pass hosted content inherits: this one's, or 0 inside a scope.
  int8_t drawingPassForHosted();

public:
  // Focusable interface - delegates to nested state machines
  bool keyInput(Key, KeyModifiers, bool, bool) override { return false; };
  bool textInput(const std::string&) override { return false; };
  bool gamepadDispatch(const ListenerInvocation&, ScriptedDrawable** = nullptr)
      override
  {
    return false;
  }
  void focused() override {}
  void blurred() override {}
  Artboard* focusableArtboard() const override { return artboard(); }
};
} // namespace rive

#endif
