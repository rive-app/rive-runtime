#include "rive/artboard.hpp"
#include "scripted/engine_dispatch.hpp"
#include "rive/math/bitwise.hpp"
#include "rive/artboard_clusters.hpp"
#include "rive/deferred_artboard_body.hpp"
#include "rive/data_bind/host_data_context_consumer.hpp"
#include "rive/file.hpp"
#ifdef WITH_RIVE_SCRIPTING_WASM
#include "rive/wasm/wasm_scripting_vm.hpp"
#endif
#include "rive/animation/keyframe_interpolator.hpp"
#include "rive/artboard_component_list.hpp"
#include "rive/backboard.hpp"
#include "rive/component.hpp"
#include "rive/container_component.hpp"
#include "rive/focus_data.hpp"
#include "rive/input/focus_manager.hpp"
#include "rive/semantic/semantic_data.hpp"
#include "rive/semantic/semantic_manager.hpp"
#include "rive/semantic/semantic_node.hpp"
#include "rive/input/focusable.hpp"
#include "rive/animation/linear_animation_instance.hpp"
#include "rive/custom_property_color.hpp"
#include "rive/custom_property_number.hpp"
#include "rive/custom_property_trigger.hpp"
#include "rive/math/math_types.hpp"
#include "rive/shapes/paint/color.hpp"
#include "rive/dependency_sorter.hpp"
#include "rive/data_bind/data_bind.hpp"
#include "rive/data_bind/data_bind_context.hpp"
#include "rive/draw_rules.hpp"
#include "rive/draw_target.hpp"
#include "rive/audio_event.hpp"
#include "rive/draw_target_placement.hpp"
#include "rive/drawable.hpp"
#include "rive/animation/keyed_object.hpp"
#include "rive/animation/keyframe.hpp"
#include "rive/factory.hpp"
#include "rive/renderer.hpp"
#include "rive/artboard_host.hpp"
#include "rive/span.hpp"
#include "rive/shapes/paint/shape_paint.hpp"
#include "rive/shapes/paint/paint_image.hpp"
#include "rive/watermark.hpp"
#include "rive/importers/import_stack.hpp"
#include "rive/importers/backboard_importer.hpp"
#include "rive/layout_component.hpp"
#include "rive/node.hpp"
#include "rive/foreground_layout_drawable.hpp"
#include "rive/nested_artboard.hpp"
#include "rive/nested_artboard_leaf.hpp"
#include "rive/nested_artboard_layout.hpp"
#include "rive/animation/nested_state_machine.hpp"
#include "rive/joystick.hpp"
#include "rive/data_bind/data_bind.hpp"
#include "rive/data_bind_flags.hpp"
#include "rive/animation/nested_bool.hpp"
#include "rive/animation/nested_number.hpp"
#include "rive/animation/nested_trigger.hpp"
#include "rive/viewmodel/viewmodel_instance.hpp"
#include "rive/viewmodel/viewmodel_instance_value.hpp"
#include "rive/viewmodel/viewmodel.hpp"
#include "rive/view_model_type.hpp"
#include "rive/data_bind/data_context.hpp"
#include "rive/animation/state_machine_input_instance.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/shapes/shape.hpp"
#include "rive/shapes/path_composer.hpp"
#include "rive/text/text_style.hpp"
#include "rive/text/text_variation_helper.hpp"
#include "rive/shapes/clipping_shape.hpp"
#include "rive/text/text_value_run.hpp"
#include "rive/event.hpp"
#include "rive/assets/audio_asset.hpp"
#include "rive/layout/layout_data.hpp"
#include "rive/profiler/profiler_macros.h"
#include "rive/scripted/scripted_object.hpp"
#include "rive/scripted/scripted_interpolator.hpp"
#include "rive/scripted/scripted_data_converter.hpp"
#include "rive/scripted/scripted_read_tracker.hpp"
#include "rive/data_bind/converters/data_converter_group.hpp"
#include "rive/data_bind/converters/data_converter_group_item.hpp"
#ifdef WITH_RIVE_SCRIPTING
#ifdef WITH_RIVE_SCRIPTING_LUAU
#include "rive/lua/rive_lua_libs.hpp"
#endif
#endif
#include "rive/async/work_pool.hpp"
#include "rive/bitmap_cache.hpp"
#include "rive/layer_mask.hpp"
#ifdef RIVE_CANVAS
#include "rive/offscreen_raster.hpp"
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/cmd/deferred_canvas_host.hpp"
#include "rive/shapes/paint/image_sampler.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#endif

#include <algorithm>
#include <functional>
#include <mutex>
#include <set>
#include <unordered_map>

using namespace rive;

namespace rive
{
// The live scripted interpolators an ArtboardInstance's layouts run, keyed by
// the source artboard's interpolator they were cloned from. See
// Artboard::statefulInterpolator.
struct ArtboardScriptedInterpolators
{
  std::unordered_map<
      const ScriptedInterpolator*,
      std::unique_ptr<StatefulScriptedInterpolator>>
      bySource;
};
} // namespace rive

thread_local uint64_t Artboard::sm_frameId = 0;

uint64_t Artboard::frameId() { return sm_frameId; }
#ifdef TESTING
thread_local uint64_t Artboard::sm_layoutPassCount = 0;
std::atomic<uint64_t> Artboard::sm_dirtNotifications{0};
std::atomic<uint64_t> Artboard::sm_updateComponentVisits{0};
std::atomic<uint64_t> Artboard::sm_focusTreeBuilds{0};
#endif

Artboard::Artboard()
{
  // Artboards need to override default clip value to true.
  m_Clip = true;
#ifdef WITH_RIVE_TOOLS
  callbackUserData = this;
#endif
}

#ifdef TESTING
Artboard::Artboard(Factory* factory) : m_Factory(factory) { m_Clip = true; }
#endif

Artboard::~Artboard()
{
  // A body the import deferred and nothing decoded: none of it was imported,
  // so only its bytes go. What stood in for a body that failed goes too.
  if (ArtboardSourceState* state = m_sourceState.get())
  {
    delete state->deferral.body.exchange(nullptr);
    delete state->deferral.standIn;
  }
  // The boundary node can outlive this artboard: a virtualized list row
  // destroyed from the pool never leaves the semantic tree. Flattening reads
  // this pointer to see whether the host is collapsed, so it must not dangle.
  if (m_semanticBoundaryNode != nullptr)
  {
    m_semanticBoundaryNode->boundaryArtboard(nullptr);
  }
#ifdef WITH_RIVE_EDITOR
  // Borrowed editor instances must retire their arena-owned children before
  // this destructor starts walking the graph. Owned arena entries have
  // already been detached and have no arena by this point.
  if (editorArena() != nullptr)
    editorArena()->ownerDestroyed(this);
#endif
  // Tear the focus tree down FIRST, while every component is still alive.
  // Detaching a focused node clears focus, and that runs blur callbacks
  // (FocusData::blurred walks parents and siblings) — which must not fire
  // once the m_Objects loop below has started deleting those siblings.
  //
  // Only when we own the manager: an adopted one belongs to a host artboard
  // or to Dart, either of which may already be gone by the time a finalizer
  // frees us, so m_activeFocusManager is not safe to touch. Those artboards
  // are cleaned up explicitly by whoever adopted them —
  // NestedArtboard::updateArtboard and ArtboardComponentList::removeArtboard
  // both call cleanupFocusTree() before teardown — and a host being torn
  // down has already run this same block against the shared manager, so
  // nothing in a nested subtree is still focused by the time we reach it.
  if (m_ownedFocusManager != nullptr &&
      m_activeFocusManager == m_ownedFocusManager.get())
  {
#ifdef WITH_RIVE_TOOLS
    m_ownedFocusManager->setFocusChangedCallback(nullptr);
    m_ownedFocusManager->setScrollIntoViewCallback(nullptr);
#endif
    cleanupFocusTree();
  }

#ifdef WITH_RIVE_AUDIO
  auto runtimeEngine = AudioEngine::RuntimeEngine(false);
  if (runtimeEngine)
  {
    runtimeEngine->stop(this);
  }
#ifdef EXTERNAL_RIVE_AUDIO_ENGINE
  // A script's sound plays on the runtime engine, not the artboard's own.
  if (m_audioEngine != nullptr && m_audioEngine != runtimeEngine)
  {
    m_audioEngine->stop(this);
  }
#endif
#endif
  // Layouts here, and in the nested artboards and list items below them,
  // only borrow these clones, and none of them calls an interpolator while
  // tearing down. Each clone pulls the input binds it parked on this
  // artboard before it dies, so do it while the bind list is intact.
  m_scriptedInterpolators.reset();
  unbind();

  // ViewModelInstance and ViewModelInstanceValue inherit from RefCnt.
  //
  // ViewModelInstance (VMI) ownership: the artboard releases every VMI in
  // its m_Objects via unref(). NestedArtboard borrows its stateful child VMI
  // without bumping the refcount; dynamically-created bound VMIs are not in
  // m_Objects and are released by NestedArtboard itself.
  //
  // ViewModelInstanceValue (VMV) ownership: always owned by their parent
  // ViewModelInstance via rcp<> in m_PropertyValues. When VMI is deleted,
  // its destructor clears m_PropertyValues, which unrefs and deletes VMVs.
  //
  // Strategy:
  // 1) Identify VMI/VMV objects by pointer (safe is<>() check BEFORE any
  // deletions).
  // 2) Delete everything else immediately, deferring VMI unref until after
  // hierarchy components are gone.
  std::set<Core*> vmObjects;
  std::set<ViewModelInstance*> deferredVmiUnrefs;

  // First pass: identify ViewModelInstance and ViewModelInstanceValue
  // objects while memory is valid (before any deletions). Precompute which
  // VMIs should be released so we never dereference pointers after deletes.
  // Also detach FocusData from their nodes: with an adopted manager the
  // focus tree above wasn't torn down, and deleting a focused node blurs the
  // chain, which must not call into components already deleted.
  auto preDeletePass = [&](Core* object) {
    if (object == nullptr || object == this)
    {
      return;
    }
    if (object->is<FocusData>())
    {
      object->as<FocusData>()->detachFocusable();
      return;
    }
    if (object->is<NestedArtboard>())
    {
      // Its destructor expects them alive, and a damaged file can list
      // one before it.
      object->as<NestedArtboard>()->clearNestedAnimations();
      return;
    }
    if (object->is<ViewModelInstance>())
    {
      vmObjects.insert(object);
      deferredVmiUnrefs.insert(object->as<ViewModelInstance>());
      return;
    }
    if (object->is<ViewModelInstanceValue>())
    {
      vmObjects.insert(object);
    }
  };
  for (auto object : m_Objects)
  {
    preDeletePass(object);
  }
  for (auto object : ownInvalidObjects())
  {
    preDeletePass(object);
  }

  auto isVmObject = [&](Core* object) -> bool {
    return vmObjects.count(object) != 0;
  };

  // Second pass: delete non-VM objects.
  for (auto object : m_Objects)
  {
    if (object == nullptr || object == this)
    {
      continue;
    }
    if (isVmObject(object))
    {
      continue;
    }
    delete object;
  }
  for (auto object : ownInvalidObjects())
  {
    if (object == nullptr)
    {
      continue;
    }
    if (isVmObject(object))
    {
      continue;
    }
    delete object;
  }

  // Now release deferred ViewModelInstances after hierarchy components have
  // been destroyed. Releasing via unref() keeps RefCnt ownership semantics
  // intact and cascades to VMVs via m_PropertyValues rcps.
  for (auto* vmi : deferredVmiUnrefs)
  {
    vmi->unref();
  }

  deleteDataBinds();

  // Instances reference back to the original artboard's animations and state
  // machines, so don't delete them here, they'll get cleaned up when the
  // source is deleted.
  // TODO: move this logic into ArtboardInstance destructor???
  if (!m_IsInstance)
  {
    for (auto object : ownAnimations())
    {
      delete object;
    }
    for (auto object : ownStateMachines())
    {
      delete object;
    }
  }
  leaveDirtyLayouts();
}

static bool canContinue(StatusCode code)
{
  // We currently only cease loading on invalid object.
  return code != StatusCode::InvalidObject;
}

bool Artboard::validateObjects()
{
  auto size = m_Objects.size();
  // Start every slot valid so an object that fails on the first cycle
  // registers as a change. Starting invalid meant an artboard whose objects
  // all fail never changed, so its orphans survived into initialize().
  std::vector<bool> valid(size, true);

  // A damaged file can loop a parent chain, and whatever walks it then never
  // ends. Drop every object whose chain leads into a loop.
  enum : uint8_t
  {
    unvisited,
    walking,
    ends,
    loops
  };
  std::vector<uint8_t> chains(size, unvisited);
  std::vector<size_t> walk;
  for (size_t i = 1; i < size; i++)
  {
    uint8_t chain = ends;
    for (size_t at = i;;)
    {
      if (chains[at] != unvisited)
      {
        chain = chains[at] == ends ? ends : loops;
        break;
      }
      chains[at] = walking;
      walk.push_back(at);
      auto object = m_Objects[at];
      if (at == 0 || object == nullptr || !object->is<Component>())
      {
        break;
      }
      uint32_t parent = object->as<Component>()->parentId();
      if (parent >= size)
      {
        break;
      }
      at = parent;
    }
    for (auto index : walk)
    {
      chains[index] = chain;
      if (chain == loops)
      {
        m_sourceState.ensureAllocated()->invalidObjects.push_back(
            m_Objects[index]);
        m_Objects[index] = nullptr;
      }
    }
    walk.clear();
  }

  // Each round that goes on drops an object, so this ends.
  std::vector<bool> settled;
  for (;;)
  {
    bool changed = false;
    for (size_t i = 1; i < size; i++)
    {
      auto object = m_Objects[i];
      if (object == nullptr)
      {
        // objects can be null if they were not understood by this
        // runtime.
        continue;
      }
      bool wasValid = valid[i];
      bool isValid = object->validate(this);
      if (wasValid != isValid)
      {
        changed = true;
        valid[i] = isValid;
      }
    }
    if (changed)
    {
      // A dropped object takes everything under it along, however deep.
      settled.assign(size, false);
      for (size_t i = 1; i < size; i++)
      {
        size_t at = i;
        while (at != 0 && valid[at] && !settled[at] &&
               m_Objects[at] != nullptr && m_Objects[at]->is<Component>())
        {
          walk.push_back(at);
          uint32_t parent = m_Objects[at]->as<Component>()->parentId();
          if (parent >= size)
          {
            break;
          }
          at = parent;
        }
        for (auto index : walk)
        {
          valid[index] = valid[at];
          settled[index] = true;
        }
        walk.clear();
      }
      // Delete invalid objects.
      for (size_t i = 1; i < size; i++)
      {
        if (valid[i])
        {
          continue;
        }
        // Instead of immediately deleting invalid objects, we keep them
        // around in case other objects are referencing them. One
        // example is the backboard_importer keeping a reference on its
        // m_FileAssetReferencers. So the invalid objects are taken out
        // of the objects list but only deleted when the artboard is
        // destroyed.
        m_sourceState.ensureAllocated()->invalidObjects.push_back(m_Objects[i]);
        m_Objects[i] = nullptr;
      }
    }
    else
    {
      break;
    }
  }

  return true;
}

void Artboard::reinstanceNestedArtboards(Factory* factory)
{
  for (auto object : m_Objects)
  {
    if (object == nullptr || !object->is<NestedArtboard>())
    {
      continue;
    }
    auto nested = object->as<NestedArtboard>();
    Artboard* current = nested->sourceArtboard();
    if (current == nullptr || !current->isInstance() ||
        current->m_artboardSource == nullptr)
    {
      continue;
    }
    auto replacement = current->m_artboardSource->instance<ArtboardInstance>(
        factory);
    if (replacement != nullptr)
    {
      nested->referencedArtboard(replacement.release());
    }
  }
}

StatusCode Artboard::initialize()
{
  StatusCode code;

  // these will be re-built in update() -- are they needed here?
  m_layout = Layout(0.0f, 0.0f, width(), height());

#ifdef WITH_RIVE_LAYOUT
  markLayoutDirty(this);
#endif
  // onAddedDirty guarantees that all objects are now available so they can be
  // looked up by index/id. This is where nodes find their parents, but they
  // can't assume that their parent's parent will have resolved yet.
  for (auto object : m_Objects)
  {
    if (object == nullptr)
    {
      // objects can be null if they were not understood by this runtime.
      continue;
    }
    if (!canContinue(code = object->onAddedDirty(this)))
    {
      return code;
    }
  }

  // Animations and StateMachines initialize only once on the source/origin
  // Artboard. Instances will hold references to the original Animations and
  // StateMachines, so running this code for instances will effectively
  // initialize them twice. This can lead to unpredictable behaviour. One such
  // example was that resolved objects like listener inputs were being added
  // to lists twice.
  if (!isInstance())
  {
    for (auto object : ownAnimations())
    {
      if (!canContinue(code = object->onAddedDirty(this)))
      {
        return code;
      }
    }

    for (auto object : ownStateMachines())
    {
      if (!canContinue(code = object->onAddedDirty(this)))
      {
        return code;
      }
    }
    for (auto animation : ownAnimations())
    {
      if (animation->hasKeyFrameBinds())
      {
        m_sourceState.ensureAllocated()->hasKeyFrameBinds = true;
        break;
      }
    }
    if (ownAnimations().empty() && ownStateMachines().empty())
    {
      auto sm = new StateMachine();
      sm->name("Auto Generated State Machine");
      m_sourceState.ensureAllocated()->stateMachines.push_back(sm);
    }
  }

  // Store a map of the drawRules to make it easier to lookup the matching
  // rule for a transform component.
  std::unordered_map<Core*, DrawRules*> componentDrawRules;
  // Each rule with the index of the component that owns it in m_Objects, so
  // the rules can be ordered by owner without looking up every object.
  std::vector<std::pair<size_t, DrawRules*>> ownedRules;

#ifdef WITH_RIVE_EDITOR
  // Editor builds move typed-child registration (paths on shapes,
  // nested animations on NestedArtboard, skins, constraints, ...) out
  // of onAdded* and into editorParentChanged, driven by the coop
  // hydration passes. initialize() only ever runs for .riv-imported
  // artboards, which never see those passes — run the registration
  // sweep here or the typed lists stay empty (frozen rigs, zero
  // bounds, unresolvable nested inputs). Must happen BEFORE the
  // onAddedClean walk below: consumers like NestedArtboard mount
  // their nested state machines from the typed lists inside
  // onAddedClean. Parent pointers and child lists are wired by the
  // onAddedDirty pass above. Registrations are contractually
  // idempotent on `to`, so the pump's hydrateRuntimeArtboard doing
  // this again is harmless.
  for (auto object : m_Objects)
  {
    if (object != nullptr && object->is<Component>())
    {
      auto* component = object->as<Component>();
      if (auto* componentParent = component->parent())
      {
        component->editorParentChanged(nullptr, componentParent);
      }
    }
  }
#endif

  // onAddedClean is called when all individually referenced components have
  // been found and so components can look at other components' references and
  // assume that they have resolved too. This is where the whole hierarchy is
  // linked up and we can traverse it to find other references (my parent's
  // parent should be type X can be checked now).
  for (auto object : m_Objects)
  {
    if (object == nullptr)
    {
      continue;
    }
    if (!canContinue(code = object->onAddedClean(this)))
    {
      return code;
    }
    switch (object->coreType())
    {
      case DrawRulesBase::typeKey:
      {
        DrawRules* rules = static_cast<DrawRules*>(object);
        Core* component = resolve(rules->parentId());
        if (component != nullptr)
        {
          componentDrawRules[component] = rules;
          size_t index = static_cast<uint32_t>(rules->parentId());
          if (index >= m_Objects.size() || m_Objects[index] != component)
          {
            // Resolved somewhere other than the index its id names (an
            // editor object), so find where it sits.
            index = std::find(m_Objects.begin(), m_Objects.end(), component) -
                    m_Objects.begin();
          }
          if (index < m_Objects.size())
          {
            ownedRules.emplace_back(index, rules);
          }
        }
        else
        {
          fprintf(
              stderr,
              "Artboard::initialize - Draw rule targets missing "
              "component width id %u\n",
              static_cast<uint32_t>(rules->parentId()));
        }
        break;
      }
      case NestedArtboardBase::typeKey:
      case NestedArtboardLeafBase::typeKey:
      case NestedArtboardLayoutBase::typeKey:
      {
        m_NestedArtboards.push_back(object->as<NestedArtboard>());
        m_ArtboardHosts.push_back(object->as<NestedArtboard>());
        break;
      }
      case ArtboardComponentListBase::typeKey:
        m_ComponentLists.push_back(object->as<ArtboardComponentList>());
        m_ArtboardHosts.push_back(object->as<ArtboardComponentList>());
        break;
      case PaintImageBase::typeKey:
        // Only a paint filled with an artboard hosts one (it passes
        // this artboard's data context to it). An image paint stays
        // out, so it keeps list rows free to go quiet.
        if (object->as<PaintImage>()->sourceArtboard() != nullptr)
        {
          m_ArtboardHosts.push_back(object->as<PaintImage>());
        }
        break;
      case JoystickBase::typeKey:
      {
        Joystick* joystick = object->as<Joystick>();
        if (!joystick->canApplyBeforeUpdate())
        {
          m_JoysticksApplyBeforeUpdate = false;
        }
        joystick->addDependents(this);
        m_Joysticks.push_back(joystick);
        break;
      }
      case BitmapCacheBase::typeKey:
        m_BitmapCache = object->as<BitmapCache>();
        break;
    }
    auto advancingComponent = AdvancingComponent::from(object);
    if (advancingComponent)
    {
      m_advancingComponents.push_back(advancingComponent);
    }
    auto hostDataContextConsumer = HostDataContextConsumer::from(object);
    if (hostDataContextConsumer)
    {
      m_hostDataContextConsumers.push_back(hostDataContextConsumer);
    }
  }

  if (!isInstance())
  {
    for (auto object : ownAnimations())
    {
      if (!canContinue(code = object->onAddedClean(this)))
      {
        return code;
      }
    }

    for (auto object : ownStateMachines())
    {
      if (!canContinue(code = object->onAddedClean(this)))
      {
        return code;
      }
    }
  }

  // Multi-level references have been built up, now we can
  // actually mark what's dependent on what.
  for (auto object : m_Objects)
  {
    if (object == nullptr)
    {
      continue;
    }
    if (object->is<Component>())
    {
      object->as<Component>()->buildDependencies();
    }
    if (object->is<Drawable>() && object != this)
    {
      Drawable* drawable = object->as<Drawable>();
      m_Drawables.push_back(drawable);
      // Move the foreground drawable before its parent. We traverse the
      // added list of drawables and swap their positions with the
      // foreground drawable until we find the parent
      if (drawable->is<ForegroundLayoutDrawable>())
      {
        auto parent = drawable->parent();
        auto index = m_Drawables.size() - 1;
        while (index >= 1)
        {
          auto swappingDrawable = m_Drawables[index - 1];
          std::swap(m_Drawables[index - 1], m_Drawables[index]);
          if (swappingDrawable == parent)
          {
            break;
          }
          index--;
        }
      }

      // Most artboards have no draw rules, so nothing to find.
      if (!componentDrawRules.empty())
      {
        for (ContainerComponent* parent = drawable; parent != nullptr;
             parent = parent->parent())
        {
          auto itr = componentDrawRules.find(parent);
          if (itr != componentDrawRules.end())
          {
            drawable->flattenedDrawRules = itr->second;
            break;
          }
        }
      }
    }
    else if (object->is<ClippingShape>())
    {
      m_clippingShapes.push_back(object->as<ClippingShape>());
    }
    else if (object->is<LayerMask>())
    {
      m_layerMasks.push_back(object->as<LayerMask>());
    }
  }
  insertLayoutProxies();

  sortDependencies();

  if (!ownedRules.empty())
  {
    // Build the rules in the order of the components that own them, from
    // parent to child. An owner given more than one rule keeps the last, as
    // componentDrawRules does.
    std::stable_sort(
        ownedRules.begin(),
        ownedRules.end(),
        [](const std::pair<size_t, DrawRules*>& a,
           const std::pair<size_t, DrawRules*>& b) {
          return a.first < b.first;
        });
    std::vector<DrawRules*> rulesList;
    rulesList.reserve(ownedRules.size());
    for (size_t i = 0; i < ownedRules.size(); i++)
    {
      if (i + 1 < ownedRules.size() &&
          ownedRules[i + 1].first == ownedRules[i].first)
      {
        continue;
      }
      rulesList.push_back(ownedRules[i].second);
    }
    DrawTarget root;
    // Build up the draw order. Look for draw targets and build
    // their dependencies.
    for (auto rules : rulesList)
    {
      for (auto child : rules->children())
      {
        if (!child->is<DrawTarget>())
        {
          continue;
        }
        auto target = child->as<DrawTarget>();
        root.addDependent(target);
        auto dependentRules = target->drawable()->flattenedDrawRules;
        if (dependentRules != nullptr)
        {
          // A rule's targets are its children.
          for (auto dependentChild : dependentRules->children())
          {
            if (dependentChild->is<DrawTarget>())
            {
              dependentChild->as<DrawTarget>()->addDependent(target);
            }
          }
        }
      }
    }
    DependencySorter sorter;
    std::vector<Component*> drawTargetOrder;
    sorter.sort(&root, drawTargetOrder);
    if (drawTargetOrder.size() > 0)
    {
      auto itr = drawTargetOrder.begin();
      itr++;
      while (itr != drawTargetOrder.end())
      {
        m_DrawTargets.push_back(static_cast<DrawTarget*>(*itr++));
      }
    }
  }

  initScriptedObjects();
  return StatusCode::Ok;
}

void Artboard::insertLayoutProxies()
{
  // A layout only needs a DrawableProxy if it paints, clips, can gain a clip
  // at runtime, or is an interaction/listener hit target. Those deferred
  // reasons are stamped as ForceDrawableProxy when their references resolve
  // (KeyedObject::onAddedDirty, DataBind::target, ScrollConstraint, and
  // StateMachineListener::onAddedClean; source-only ones are carried to
  // instances by LayoutComponent::clone) -- guaranteeing the proxy exists
  // before this first, one-time injection. See needsDrawableProxy.

  // Iterate over the drawables in order to inject proxies for layouts
  std::vector<LayoutComponent*> layouts;
  for (int i = 0; i < m_Drawables.size(); i++)
  {
    auto drawable = m_Drawables[i];
    LayoutComponent* currentLayout = nullptr;
    bool isInCurrentLayout = true;
    if (!layouts.empty())
    {
      currentLayout = layouts.back();
      isInCurrentLayout = drawable->isChildOfLayout(currentLayout);
    }
    // We inject a DrawableProxy after all of the children of a
    // LayoutComponent so that we can draw a stroke above and background
    // below the children This also allows us to clip the children. Layouts
    // that will never paint or clip skip the proxy entirely (it would draw
    // nothing) -- pure containers are the common case.
    if (currentLayout != nullptr && !isInCurrentLayout)
    {
      // This is the first item in the list of drawables that isn't a
      // child of the layout, so we insert a proxy before it
      do
      {
        if (currentLayout->needsDrawableProxy())
        {
          m_Drawables.insert(m_Drawables.begin() + i, currentLayout->proxy());
          i += 1;
        }
        layouts.pop_back();
        if (!layouts.empty())
        {
          currentLayout = layouts.back();
        }
      } while (!layouts.empty() && !drawable->isChildOfLayout(currentLayout));
    }
    if (drawable->is<LayoutComponent>())
    {
      layouts.push_back(drawable->as<LayoutComponent>());
    }
  }
  while (!layouts.empty())
  {
    auto layout = layouts.back();
    if (layout->needsDrawableProxy())
    {
      m_Drawables.push_back(layout->proxy());
    }
    layouts.pop_back();
  }
}

void Artboard::sortDrawOrder()
{
  m_drawOrderChangeCounter = m_drawOrderChangeCounter ==
                                     std::numeric_limits<uint8_t>::max()
                                 ? 0
                                 : m_drawOrderChangeCounter + 1;
  for (auto target : m_DrawTargets)
  {
    target->first = target->last = nullptr;
  }

  m_FirstDrawable = nullptr;
  Drawable* lastDrawable = nullptr;
  for (auto drawable : m_Drawables)
  {
    auto rules = drawable->flattenedDrawRules;
    if (rules != nullptr && rules->activeTarget() != nullptr)
    {

      auto target = rules->activeTarget();
      if (target->first == nullptr)
      {
        target->first = target->last = drawable;
        drawable->prev = drawable->next = nullptr;
      }
      else
      {
        target->last->next = drawable;
        drawable->prev = target->last;
        target->last = drawable;
        drawable->next = nullptr;
      }
    }
    else
    {
      drawable->prev = lastDrawable;
      drawable->next = nullptr;
      if (lastDrawable == nullptr)
      {
        lastDrawable = m_FirstDrawable = drawable;
      }
      else
      {
        lastDrawable->next = drawable;
        lastDrawable = drawable;
      }
    }
  }

  for (auto rule : m_DrawTargets)
  {
    if (rule->first == nullptr)
    {
      continue;
    }
    auto targetDrawable = rule->drawable();
    switch (rule->placement())
    {
      case DrawTargetPlacement::before:
      {
        if (targetDrawable->prev != nullptr)
        {
          targetDrawable->prev->next = rule->first;
          rule->first->prev = targetDrawable->prev;
        }
        if (targetDrawable == m_FirstDrawable)
        {
          m_FirstDrawable = rule->first;
        }
        targetDrawable->prev = rule->last;
        rule->last->next = targetDrawable;
        break;
      }
      case DrawTargetPlacement::after:
      {
        if (targetDrawable->next != nullptr)
        {
          targetDrawable->next->prev = rule->last;
          rule->last->next = targetDrawable->next;
        }
        if (targetDrawable == lastDrawable)
        {
          lastDrawable = rule->last;
        }
        targetDrawable->next = rule->first;
        rule->first->prev = targetDrawable;
        break;
      }
    }
  }

  m_FirstDrawable = lastDrawable;

  // Interleave clipping operations between drawables that share the same
  // common clippings. Each clipping operation has a start and an end.
  for (auto& clippingShape : m_clippingShapes)
  {
    clippingShape->resetDrawables();
  }
  Drawable* currentDrawable = m_FirstDrawable;
  Drawable* nextDrawable = nullptr;
  std::vector<ClippingShape*> _clippingStack;
  while (currentDrawable)
  {
    currentDrawable->needsSaveOperation(true);
    const auto& drawableClippingShapes = currentDrawable->clippingShapes();
    // Remove all clippings that are not part of the current drawable. Since
    // they are applied as a stack, if one clipping is removed, all
    // subsequent clippings from the stack need to be removed as well
    size_t removingIndex = _clippingStack.size();
    for (size_t i = 0; i < _clippingStack.size(); ++i)
    {
      auto& cl = _clippingStack[i];
      // Check if this clipping should stay (is in both stack and
      // drawable's clippings)
      bool shouldStay = std::find(
                            drawableClippingShapes.begin(),
                            drawableClippingShapes.end(),
                            cl) != drawableClippingShapes.end();
      if (!shouldStay)
      {
        removingIndex = i;
        break;
      }
    }

    // Remove all clippings from stack in the reverse order they were added
    if (_clippingStack.size() > 0 && removingIndex < _clippingStack.size())
    {

      size_t i = _clippingStack.size() - 1;
      while (i >= removingIndex)
      {
        auto& clippingShape = _clippingStack[i];
        // Insert in the drawing list a clipEnd for each clipping that
        // is removed
        auto proxyDrawable = clippingShape->createProxyDrawable(
            &clippingShape->clipEnd);
        if (nextDrawable)
        {
          proxyDrawable->next = nextDrawable;
          nextDrawable->prev = proxyDrawable;
        }
        else
        {
          fprintf(stderr, "Error - adding clip end as first operation\n");
        }
        proxyDrawable->prev = currentDrawable;
        currentDrawable->next = proxyDrawable;
        nextDrawable = proxyDrawable;
        if (i == 0)
        {
          break;
        }
        i--;
      }
      _clippingStack.erase(
          _clippingStack.begin() + removingIndex,
          _clippingStack.end());
    }
    // Find clippings that are applied to the drawable but are not on the
    // stack
    for (auto& clippingShape : drawableClippingShapes)
    {
      auto itr = std::find(
          _clippingStack.begin(),
          _clippingStack.end(),
          clippingShape);
      if (itr == _clippingStack.end())
      {
        auto proxyDrawable = clippingShape->createProxyDrawable(
            &clippingShape->clipStart);
        if (nextDrawable)
        {
          proxyDrawable->next = nextDrawable;
          nextDrawable->prev = proxyDrawable;
        }
        else
        {
          m_FirstDrawable = proxyDrawable;
        }
        proxyDrawable->prev = currentDrawable;
        currentDrawable->next = proxyDrawable;
        nextDrawable = proxyDrawable;
        _clippingStack.push_back(clippingShape);
      }
    }
    nextDrawable = currentDrawable;
    currentDrawable = currentDrawable->prev;
  }
  // Add closing calls to remaining clippings in the stack
  if (_clippingStack.size() > 0)
  {

    for (int i = (int)(_clippingStack.size() - 1); i >= 0; i--)
    {
      auto& clippingShape = _clippingStack[i];
      auto proxyDrawable = clippingShape->createProxyDrawable(
          &clippingShape->clipEnd);
      if (nextDrawable)
      {
        nextDrawable->prev = proxyDrawable;
        proxyDrawable->next = nextDrawable;
      }
      proxyDrawable->prev = nullptr; // End of list
      nextDrawable = proxyDrawable;
    }
  }
  interleaveLayerMasks();
  clearRedundantOperations();
  // The set is read off this list, and a drawable joining it in the pass it
  // started in never changes pass to say so.
  markDrawingPassesDirty();
}

// True when `d` belongs inside a bracket whose members are `members`. Pure
// bracket operations (clip and mask markers) are always allowed: they are
// nested structure, not content. A DrawableProxy is allowed when the component
// it stands in for is a member -- a LayoutComponent's proxy is injected by the
// artboard and so never appears in a subtree walk, but its save()+clipPath()
// has to sit inside the same bracket as the restore() in its draw().
static bool spansMember(
    Drawable* d,
    const std::unordered_set<Drawable*>& members)
{
  if (members.count(d) != 0)
  {
    return true;
  }
  if (!d->isProxy())
  {
    return false;
  }
  if (d->isClipStart() || d->isClipEnd() || d->isMaskStart() || d->isMaskEnd())
  {
    return true;
  }
  Drawable* stands = d->hittableComponent();
  return stands != nullptr && members.count(stands) != 0;
}

bool Artboard::spliceLayerMaskBracket(
    LayerMask* mask,
    const std::vector<Drawable*>& members,
    LayerMaskOp startOp,
    LayerMaskOp endOp,
    LayerMaskProxyDrawable** startOut)
{
  if (startOut != nullptr)
  {
    *startOut = nullptr;
  }
  if (members.empty())
  {
    return false;
  }
  std::unordered_set<Drawable*> memberSet(members.begin(), members.end());

  // `next` is earlier in draw order, `prev` later: the walk from
  // m_FirstDrawable follows prev, so first/last here are in draw order.
  Drawable* first = nullptr;
  Drawable* last = nullptr;
  for (auto d = m_FirstDrawable; d != nullptr; d = d->prev)
  {
    if (memberSet.count(d) != 0)
    {
      if (first == nullptr)
      {
        first = d;
      }
      last = d;
    }
  }
  if (first == nullptr)
  {
    // The members are not in this artboard's draw list at all (all hidden
    // behind a collapsed parent, say).
    return false;
  }

  // Our markers have to nest with every bracket already in the list, never
  // interleave: the draw walk is handed a [start, end) range and would run
  // off the list if an inner end marker escaped our outer one. The member
  // extremes are not necessarily balanced -- a mask processed before us may
  // have bracketed our first or last member -- so grow the range outward
  // until it is. Bracket markers are always allowed inside a span, so growing
  // can only make the contiguity check below easier.
  bool grew = true;
  while (grew)
  {
    grew = false;
    // Starts whose end is inside the range, and ends whose start is before
    // it.
    int clipDepth = 0, maskDepth = 0;
    int clipDeficit = 0, maskDeficit = 0;
    for (auto d = first;; d = d->prev)
    {
      if (d->isClipStart())
      {
        ++clipDepth;
      }
      else if (d->isClipEnd())
      {
        clipDepth > 0 ? --clipDepth : ++clipDeficit;
      }
      else if (d->isMaskStart())
      {
        ++maskDepth;
      }
      else if (d->isMaskEnd())
      {
        maskDepth > 0 ? --maskDepth : ++maskDeficit;
      }
      if (d == last)
      {
        break;
      }
    }
    // Pull the start back over the openers whose closers we contain.
    while (clipDeficit > 0 || maskDeficit > 0)
    {
      Drawable* before = first->next;
      if (before == nullptr)
      {
        break;
      }
      if (maskDeficit > 0 && before->isMaskStart())
      {
        --maskDeficit;
      }
      else if (clipDeficit > 0 && before->isClipStart())
      {
        --clipDeficit;
      }
      else
      {
        break;
      }
      first = before;
      grew = true;
    }
    // Push the end forward over the closers whose openers we contain.
    while (clipDepth > 0 || maskDepth > 0)
    {
      Drawable* after = last->prev;
      if (after == nullptr)
      {
        break;
      }
      if (maskDepth > 0 && after->isMaskEnd())
      {
        --maskDepth;
      }
      else if (clipDepth > 0 && after->isClipEnd())
      {
        --clipDepth;
      }
      else
      {
        break;
      }
      last = after;
      grew = true;
    }
    if (!grew &&
        (clipDeficit > 0 || maskDeficit > 0 || clipDepth > 0 || maskDepth > 0))
    {
      // Could not balance: some bracket genuinely half-overlaps this
      // range, and no placement of our markers avoids crossing it.
      return false;
    }
  }

  // Contiguity. A draw rule can lift an unrelated drawable into the middle of
  // a subtree's span; masking it too would be silently wrong, and splitting
  // into two brackets would composite the mask twice. Refuse instead, and let
  // the caller draw the content unmasked.
  for (auto d = first;; d = d->prev)
  {
    if (!spansMember(d, memberSet))
    {
      return false;
    }
    if (d == last)
    {
      break;
    }
  }

  auto* startMarker = mask->createProxyDrawable(startOp);
  auto* endMarker = mask->createProxyDrawable(endOp);

  // Insert startMarker immediately before `first` in draw order.
  Drawable* before = first->next;
  startMarker->next = before;
  startMarker->prev = first;
  if (before != nullptr)
  {
    before->prev = startMarker;
  }
  else
  {
    m_FirstDrawable = startMarker;
  }
  first->next = startMarker;

  // Insert endMarker immediately after `last` in draw order.
  Drawable* after = last->prev;
  endMarker->prev = after;
  endMarker->next = last;
  if (after != nullptr)
  {
    after->next = endMarker;
  }
  last->prev = endMarker;

  startMarker->pairedEnd(endMarker);
  if (startOut != nullptr)
  {
    *startOut = startMarker;
  }
  return true;
}

void Artboard::interleaveLayerMasks()
{
  if (m_layerMasks.empty())
  {
    return;
  }
  for (auto& mask : m_layerMasks)
  {
    mask->resetDrawables();
  }
  for (auto& mask : m_layerMasks)
  {
    // A self-referential mask is inert: its source sits inside the range it
    // would rasterize, so bracketing it would recurse forever.
    if (mask->isSelfReferential())
    {
      continue;
    }
    // Collect the drawables this mask applies to. Done per mask rather than
    // from one shared index because each splice shifts the list.
    std::vector<Drawable*> masked;
    for (auto d = m_FirstDrawable; d != nullptr; d = d->prev)
    {
      const auto& masks = d->layerMasks();
      if (std::find(masks.begin(), masks.end(), mask) != masks.end())
      {
        masked.push_back(d);
      }
    }
    LayerMaskProxyDrawable* start = nullptr;
    if (!spliceLayerMaskBracket(
            mask,
            masked,
            LayerMaskOp::maskStart,
            LayerMaskOp::maskEnd,
            &start))
    {
      continue;
    }
    // Only bracket the source once the masked range is genuinely bracketed:
    // suppressing the source while the content draws unmasked would just
    // make the mask art vanish for nothing.
    LayerMaskProxyDrawable* sourceStart = nullptr;
    if (spliceLayerMaskBracket(
            mask,
            mask->sourceDrawables(),
            LayerMaskOp::sourceStart,
            LayerMaskOp::sourceEnd,
            &sourceStart))
    {
      mask->sourceBracket(sourceStart, sourceStart->pairedEnd());
    }
  }
}

// Look for drawables that are preceeding and succeeding drawables that call
// save and restore. If found, the drawable does not need to call save and
// restore itself.
void Artboard::clearRedundantOperations()
{
  Drawable* currentDrawable = m_FirstDrawable;
  bool prevAppliedSave = false;
  // Keep a stack of clipStart operation results to apply the same operation
  // to its clipEnd
  std::vector<bool> appliedClippingSaveOperations;
  while (currentDrawable)
  {
    currentDrawable->needsSaveOperation(true);
    // If previous operation applied a save operation
    if (prevAppliedSave)
    {
      // With consecutive clippings, we can skip the save and restore
      // operation since the previous one has applied it
      if (currentDrawable->isClipStart())
      {
        appliedClippingSaveOperations.push_back(false);
        currentDrawable->needsSaveOperation(false);
      }
      else if (currentDrawable->isClipEnd())
      {
        // Apply or skip the clipEnd Restore operation matching its clip
        // start counterpart
        auto operationApplied = appliedClippingSaveOperations.back();
        appliedClippingSaveOperations.pop_back();
        currentDrawable->needsSaveOperation(operationApplied);
      }
      else
      {
        // Check if next is clip end, if it is, we can skip the drawable
        // save/restore because it is tightly wrapped in a clipping
        // operation
        auto nextDrawable = currentDrawable->prev;
        if (nextDrawable->isClipEnd())
        {
          currentDrawable->needsSaveOperation(false);
        }
      }
    }
    else if (currentDrawable->isClipStart())
    {
      appliedClippingSaveOperations.push_back(true);
    }
    else if (currentDrawable->isClipEnd())
    {
      // Apply or skip the clipEnd Restore operation matching its clip
      // start counterpart
      auto operationApplied = appliedClippingSaveOperations.back();
      currentDrawable->needsSaveOperation(operationApplied);
      appliedClippingSaveOperations.pop_back();
    }
    prevAppliedSave = currentDrawable->isClipStart() &&
                      (currentDrawable->willClip() || prevAppliedSave);
    currentDrawable = currentDrawable->prev;
  }
  assert(appliedClippingSaveOperations.size() == 0);
}

#ifdef WITH_RIVE_EDITOR
void Artboard::rebuildAdvancingForEditor(Span<Core*> objects)
{
  m_advancingComponents.clear();
  m_NestedArtboards.clear();
  m_ArtboardHosts.clear();
  m_ComponentLists.clear();
  for (auto* object : objects)
  {
    if (auto* advancing = AdvancingComponent::from(object))
      m_advancingComponents.push_back(advancing);
    if (object->is<NestedArtboard>())
    {
      m_NestedArtboards.push_back(object->as<NestedArtboard>());
      m_ArtboardHosts.push_back(object->as<NestedArtboard>());
    }
    else if (object->is<ArtboardComponentList>())
    {
      m_ComponentLists.push_back(object->as<ArtboardComponentList>());
      m_ArtboardHosts.push_back(object->as<ArtboardComponentList>());
    }
  }
}

void Artboard::initLayoutForEditor()
{
  m_layout = Layout(0.0f, 0.0f, width(), height());
  // NOTE: intentionally skipping `markLayoutDirty(this)` — the full
  // layout pipeline isn't wired for coop-loaded artboards yet (no
  // style / Yoga node setup), and running syncStyleChanges on a
  // partial state has been observed to crash. Phase 2.1 adds the
  // layout pipeline back behind the `#ifdef WITH_RIVE_LAYOUT` once
  // the missing setup is in place.
}
#endif

Component* Artboard::componentForOrderEntry(
    const DependencyOrderEntry& entry) const
{
  if (entry.objectIndex >= m_Objects.size())
  {
    return nullptr;
  }
  Core* object = m_Objects[entry.objectIndex];
  if (object == nullptr)
  {
    return nullptr;
  }
  if (entry.helperSlot == 0)
  {
    return object->is<Component>() ? object->as<Component>() : nullptr;
  }
  // Slot 1 is the single owned helper for the types that have one. Add
  // further slots here if another Component gains an owned graph node.
  if (entry.helperSlot == 1)
  {
    if (object->is<Shape>())
    {
      return object->as<Shape>()->pathComposer();
    }
    if (object->is<TextStyle>())
    {
      return object->as<TextStyle>()->variationHelper();
    }
  }
  return nullptr;
}

const std::vector<Artboard::DependencyOrderEntry>* Artboard::
    dependencyOrderRecipe() const
{
  // The first instance of a source builds its recipe, and instances of one
  // source can be made on several threads at once. Two builds sharing the
  // recipe would clear each other's entries and both take the unusable path,
  // one freeing the recipe while the other still writes into it. So builds
  // run one at a time, and the state is published only once a build is done.
  RecipeState state = m_RecipeState.load(std::memory_order_acquire);
  if (state == RecipeState::unbuilt)
  {
    static std::mutex buildMutex;
    std::lock_guard<std::mutex> lock(buildMutex);
    state = m_RecipeState.load(std::memory_order_relaxed);
    if (state == RecipeState::unbuilt)
    {
      state = buildDependencyOrderRecipe();
      m_RecipeState.store(state, std::memory_order_release);
    }
  }
  return state == RecipeState::valid ? m_DependencyOrderRecipe.get() : nullptr;
}

Artboard::RecipeState Artboard::buildDependencyOrderRecipe() const
{
  // No reverse Component* -> index map is needed: sortDependencies() has
  // already stamped every component in m_DependencyOrder with its position
  // via m_GraphOrder, so one walk of m_Objects can scatter each entry
  // straight into its slot. That keeps recipe construction allocation-free
  // beyond the result vector, which matters because the source artboard is
  // re-decoded (and so re-builds this) on every editor regeneration.
  const size_t count = m_DependencyOrder.size();
  constexpr uint32_t unset = ~(uint32_t)0;
  auto& recipe = *m_DependencyOrderRecipe.ensureAllocated();
  recipe.assign(count, {unset, 0});
  size_t filled = 0;

  auto stamp = [&](const Component* component, uint32_t index, uint8_t slot) {
    if (component == nullptr)
    {
      return;
    }
    const unsigned int position = component->graphOrder();
    // A component the sort never placed keeps Component's sentinel, which
    // no order can hand out. One that a *previous, longer* order placed
    // keeps that order's position, which this one may well have handed to
    // somebody else -- so the stamp alone is not proof. Confirm the order
    // really holds this component where it claims to be, which is an exact
    // membership test no stale stamp can pass.
    if (position >= count || m_DependencyOrder[position] != component)
    {
      return;
    }
    DependencyOrderEntry& entry = recipe[position];
    if (entry.objectIndex != unset)
    {
      // One component reachable through two slots. Leave the first.
      return;
    }
    entry = {index, slot};
    filled++;
  };

  for (size_t i = 0; i < m_Objects.size(); i++)
  {
    Core* object = m_Objects[i];
    if (object == nullptr || !object->is<Component>())
    {
      continue;
    }
    const uint32_t index = (uint32_t)i;
    stamp(object->as<Component>(), index, 0);
    if (object->is<Shape>())
    {
      stamp(object->as<Shape>()->pathComposer(), index, 1);
    }
    else if (object->is<TextStyle>())
    {
      stamp(object->as<TextStyle>()->variationHelper(), index, 1);
    }
  }

  if (filled != count)
  {
    // Something in the order isn't addressable as index/slot (or the
    // graph-order stamps disagree). Don't emit a partial order.
    m_DependencyOrderRecipe.reset();
    return RecipeState::unusable;
  }
  return RecipeState::valid;
}

bool Artboard::replaySourceDependencyOrder(const Artboard* source)
{
  if (source == nullptr || source == this ||
      source->m_Objects.size() != m_Objects.size())
  {
    return false;
  }
  const std::vector<DependencyOrderEntry>*
      recipe = source->dependencyOrderRecipe();
  if (recipe == nullptr)
  {
    return false;
  }
  std::vector<Component*> order;
  order.reserve(recipe->size());
  for (const DependencyOrderEntry& entry : *recipe)
  {
    Component* component = componentForOrderEntry(entry);
    if (component == nullptr)
    {
      // A helper the source had but this instance doesn't (they are
      // lazily created). Fall back rather than emit a short order.
      return false;
    }
    order.push_back(component);
  }
  m_DependencyOrder = std::move(order);
  return true;
}

void Artboard::sortDependencies()
{
  // An instance replays its source's order instead of re-walking the graph;
  // see DependencyOrderEntry. Falls back to sorting whenever anything about
  // the instance doesn't line up.
  bool replayed = replaySourceDependencyOrder(m_artboardSource);

  if (!replayed)
  {
    DependencySorter sorter;
    sorter.sort(this, m_DependencyOrder);
  }
  unsigned int graphOrder = 0;
  for (auto component : m_DependencyOrder)
  {
    component->m_GraphOrder = graphOrder++;
  }
  resetDirtyOrder();
  // This artboard isn't shared yet while it sorts (a source sorts as it
  // decodes, before anything instances it), so no lock is needed here.
  m_DependencyOrderRecipe.reset();
  m_RecipeState.store(RecipeState::unbuilt, std::memory_order_relaxed);
  m_Dirt |= ComponentDirt::Components;
#ifdef WITH_RIVE_SCRIPTING
  if (m_readTracker != nullptr)
  {
    m_readTracker->dependencyOrderChanged(m_DependencyOrder.size());
  }
#endif
}

void Artboard::addObject(Core* object) { m_Objects.push_back(object); }

void Artboard::addAnimation(LinearAnimation* object)
{
  m_sourceState.ensureAllocated()->animations.push_back(object);
}

void Artboard::addStateMachine(StateMachine* object)
{
  m_sourceState.ensureAllocated()->stateMachines.push_back(object);
}

void Artboard::addScriptedObject(ScriptedObject* object)
{
  m_ScriptedObjects.push_back(object);
}

static void xrCall(
    const LazyVector<ScriptedObject*>& scripted,
    const std::vector<ArtboardHost*>& hosts,
    void (ScriptedObject::*scriptCall)(),
    void (Artboard::*artboardCall)())
{
  for (auto* scriptedObject : scripted)
  {
    (scriptedObject->*scriptCall)();
  }
  for (ArtboardHost* host : hosts)
  {
    for (size_t i = 0; i < host->artboardCount(); i++)
    {
      if (auto* hosted = host->artboardInstance(static_cast<int>(i)))
      {
        (hosted->*artboardCall)();
      }
    }
  }
}

void Artboard::xrDraw()
{
  xrCall(
      m_ScriptedObjects,
      m_ArtboardHosts,
      &ScriptedObject::xrDraw,
      &Artboard::xrDraw);
}

void Artboard::xrSessionChanged()
{
  xrCall(
      m_ScriptedObjects,
      m_ArtboardHosts,
      &ScriptedObject::xrSessionChanged,
      &Artboard::xrSessionChanged);
}

#ifdef WITH_RIVE_SCRIPTING
ScriptedReadTracker* Artboard::makeReadTracker()
{
  if (m_readTracker == nullptr)
  {
    m_readTracker = std::unique_ptr<ScriptedReadTracker>(
        new ScriptedReadTracker(m_DependencyOrder.size()));
  }
  return m_readTracker.get();
}

void Artboard::scriptWroteWorldTransform(Component* component)
{
  // The update or advance running is due again once it finishes when it
  // read this before writing it.
  bool due = ScriptedObject::wroteAfterRead(
      component,
      ComponentDirt::WorldTransform);
  if (m_readTracker != nullptr)
  {
    m_readTracker->updated(
        component,
        ComponentDirt::WorldTransform,
        ++m_updateSerial);
    due = due || m_readTracker->hasDue();
  }
  // The next update pass runs them, when there is one to run; a write in
  // draw comes after this frame's.
  if (due)
  {
    m_Dirt |= ComponentDirt::Components;
  }
}
#endif

ScriptedInterpolator* Artboard::statefulInterpolator(
    const ScriptedInterpolator* source)
{
  // Only instances run layouts, and a clone parks its input binds on us.
  if (source == nullptr || !isInstance())
  {
    return nullptr;
  }
  if (m_scriptedInterpolators == nullptr)
  {
    m_scriptedInterpolators = std::unique_ptr<ArtboardScriptedInterpolators>(
        new ArtboardScriptedInterpolators());
  }
  auto& bySource = m_scriptedInterpolators->bySource;
  auto itr = bySource.find(source);
  if (itr != bySource.end())
  {
    return itr->second->get();
  }
  // Cache a failed clone too, so a runtime without scripting doesn't retry
  // every frame; get() stays null and callers fall back to the template.
  auto stateful = std::unique_ptr<StatefulScriptedInterpolator>(
      new StatefulScriptedInterpolator(source, this, dataContext()));
  auto* clone = stateful->get();
  bySource.emplace(source, std::move(stateful));
  return clone;
}

void Artboard::restartScripts()
{
  for (auto* scriptedObject : m_ScriptedObjects)
  {
    scriptedObject->restartScript();
  }
  initScriptedObjects();
  // A new instance hasn't built what update() builds, a drawable's content
  // or a path effect's geometry, and hydrating it asks only for a paint.
  for (auto* scriptedObject : m_ScriptedObjects)
  {
    scriptedObject->markNeedsUpdate();
  }
  if (m_scriptedInterpolators != nullptr)
  {
    auto context = dataContext();
    for (auto& pair : m_scriptedInterpolators->bySource)
    {
      if (auto* clone = pair.second->get())
      {
        clone->restartScript();
      }
      // Runs init on the new instance.
      pair.second->dataContext(context);
    }
  }
}

void Artboard::initScriptedObjects()
{
  if (isInstance())
  {
    for (auto obj : m_ScriptedObjects)
    {
      if (obj->scriptAsset() != nullptr)
      {
        if (!obj->userLuaInitDone())
        {
          obj->scriptAsset()->initScriptedObject(obj);
        }
        obj->hydrateScriptInputs();
      }
    }
  }
}

static bool converterRunsScript(DataConverter* converter)
{
  if (converter == nullptr)
  {
    return false;
  }
  if (converter->is<ScriptedDataConverter>())
  {
    return true;
  }
  if (converter->is<DataConverterGroup>())
  {
    for (auto* item : converter->as<DataConverterGroup>()->items())
    {
      if (converterRunsScript(item->converter()))
      {
        return true;
      }
    }
  }
  for (auto* dataBind : converter->dataBinds())
  {
    if (converterRunsScript(dataBind->converter()))
    {
      return true;
    }
  }
  return false;
}

bool Artboard::usesScripts() const
{
  const Artboard* source = decoded();
  if (source != this)
  {
    return source->usesScripts();
  }
  for (auto* object : m_Objects)
  {
    if (object != nullptr && ScriptedObject::from(object) != nullptr)
    {
      return true;
    }
  }
  for (auto* machine : animationSource()->ownStateMachines())
  {
    if (machine->hasScriptedObjects())
    {
      return true;
    }
    for (size_t i = 0; i < machine->dataBindCount(); i++)
    {
      if (converterRunsScript(machine->dataBind(i)->converter()))
      {
        return true;
      }
    }
  }
  for (auto* dataBind : dataBinds())
  {
    if (converterRunsScript(dataBind->converter()))
    {
      return true;
    }
  }
  for (auto* animation : animationSource()->ownAnimations())
  {
    // Without decoding a deferred body.
    if (animation->anyKeyFrameBindConverter(converterRunsScript))
    {
      return true;
    }
  }
  return false;
}

void Artboard::pollAsyncWork() { rive_pollAsyncWork(); }

#if defined(WITH_RIVE_SCRIPTING_LUAU) || defined(WITH_RIVE_SCRIPTING_WASM)
static bool fileHasPendingAsyncWork(const File* file)
{
#ifdef WITH_RIVE_SCRIPTING_LUAU
  if (auto vm = file->scriptingVM())
  {
    if (engine_dispatch::hasPendingAsyncWork(*vm))
    {
      return true;
    }
  }
#endif
#ifdef WITH_RIVE_SCRIPTING_WASM
  for (auto& vm : file->wasmVMs())
  {
    if (engine_dispatch::hasPendingAsyncWork(*vm))
    {
      return true;
    }
  }
#endif
  return false;
}
#endif

bool Artboard::hasPendingAsyncWork()
{
#if defined(WITH_RIVE_SCRIPTING_LUAU) || defined(WITH_RIVE_SCRIPTING_WASM)
  // Only roots carry their file, and nested artboards run on it unless they
  // were bound in from another one.
  auto file = artboardFile();
  if (file != nullptr && fileHasPendingAsyncWork(file.get()))
  {
    return true;
  }
  for (auto host : m_ArtboardHosts)
  {
    auto foreign = host->foreignFile();
    if (foreign != nullptr && fileHasPendingAsyncWork(foreign))
    {
      return true;
    }
    for (size_t i = 0; i < host->artboardCount(); i++)
    {
      auto instance = host->artboardInstance((int)i);
      if (instance != nullptr && instance->hasPendingAsyncWork())
      {
        return true;
      }
    }
  }
#endif
  return false;
}

Core* Artboard::resolve(Id id) const
{
#ifdef WITH_RIVE_EDITOR
  // Editor `Id` is `{client, object}` and objects come from two
  // sources that share the same namespace:
  //   • `.riv`-loaded objects — `CoreIdType::runtimeDeserialize`
  //     synthesizes `Id{0, runtime_index}` which indexes straight
  //     into `m_Objects` (same behavior as a runtime build).
  //   • Coop-delivered objects — stamped by the server with
  //     `client == 0` too, looked up via `m_editorResolver`'s
  //     CoopId map. Non-zero client always means a coop peer ID.
  // `m_Objects` first (runtime path) then fall through to the
  // resolver, so both sources resolve correctly without the caller
  // needing to know which. `kEmptyId == {0, 0}` is short-circuited
  // — `m_Objects[0]` is a legitimate object (the Artboard itself)
  // and would be a wrong answer for "no id set".
  if (id.empty())
    return nullptr;
  if (id.client == 0 && id.object < m_Objects.size())
  {
    if (auto* hit = m_Objects[id.object])
      return hit;
  }
  return m_editorResolver ? m_editorResolver->resolve(id) : nullptr;
#else
  // Runtime: single-source `Id` (a raw uint index) into `m_Objects`.
  return id < static_cast<int>(m_Objects.size()) ? m_Objects[id] : nullptr;
#endif
}

uint32_t Artboard::idOf(Core* object) const
{
  auto it = std::find(m_Objects.begin(), m_Objects.end(), object);

  if (it != m_Objects.end())
  {
    return castTo<uint32_t>(it - m_Objects.begin());
  }
  else
  {
    return 0;
  }
}

void Artboard::onComponentDirty(Component* component)
{
#ifdef TESTING
  sm_dirtNotifications++;
#endif
  wakeIfQuietRow();
  m_didChange = true;
  ++m_contentRevision;
  m_changeSerial++;
  m_Dirt |= ComponentDirt::Components;

  auto order = component->graphOrder();
  // Components outside the graph keep the unsorted order, whose block lies
  // past the last one, and are never visited by updateComponents.
  unsigned int block = order >> m_dirtyOrderShift;
  if (block < 64)
  {
    m_dirtyOrder |= uint64_t(1) << block;
  }

  /// If the order of the component is less than the current dirt
  /// depth, update the dirt depth so that the update loop can break
  /// out early and re-run (something up the tree is dirty).
  if (order < m_DirtDepth)
  {
    m_DirtDepth = order;
  }
}

void Artboard::forwardDirtToLayerRasters(Component* component)
{
  // Paint rather than whatever the component got: a layer raster acts on any
  // dirt, and only needs the update to run. Non-recursive, so this cannot
  // cascade any further than the raster itself, and addDirt's early-out makes
  // a second change before the next update free.
  for (Component* dependent : component->dependents())
  {
    if (dependent->is<LayerMask>())
    {
      dependent->addDirt(ComponentDirt::Paint);
    }
  }
}

void Artboard::collapseChanged(Component* component)
{
#ifdef WITH_RIVE_SCRIPTING
  // The update pass skips a collapsed component, so it never reports what
  // collapsing one changed: a collapsed shape measures without its paths,
  // and its path composer, where a read of its box is tracked too,
  // collapses with it and doesn't update either.
  if (m_readTracker != nullptr &&
      m_readTracker->isRead(component->graphOrder()))
  {
    m_readTracker->updated(
        component,
        ComponentDirt::Collapsed,
        ++m_updateSerial);
    if (m_readTracker->hasDue())
    {
      m_Dirt |= ComponentDirt::Components;
    }
  }
#endif
}

// Not in the dependency graph: draw and hit test read selfTransform(). Redraw
// without content dirt (a cascade hides children's same-frame dirt behind
// addDirt's dedupe); semantics re-read their bounds through the boundary.
void Artboard::selfTransformChanged()
{
  // Rasters leave self rotation/scale out of m_contentRevision, but a state
  // machine holding a pose that keys them has to hear about it, even on a
  // quiet list row.
  m_changeSerial++;
  wakeIfQuietRow();
  // Hosts cache mesh bounds and visibility from the pose. Only an update
  // pass clears the flag, and none follows without dirt: re-arm it, or the
  // host hears only the first change.
  m_hostTransformMarkedDirty = false;
  markHostTransformDirty();
  markSemanticBoundaryTransformDirty();
  if (!m_didChange)
  {
    m_didChange = true;
    if (parentArtboard())
    {
      parentArtboard()->changed();
    }
  }
}

void Artboard::rotationChanged() { selfTransformChanged(); }
void Artboard::scaleXChanged() { selfTransformChanged(); }
void Artboard::scaleYChanged() { selfTransformChanged(); }

void Artboard::onDirty(ComponentDirt dirt)
{
#ifdef TESTING
  sm_dirtNotifications++;
#endif
  wakeIfQuietRow();
  m_Dirt |= ComponentDirt::Components;
}

#ifdef WITH_RIVE_LAYOUT
void Artboard::propagateSize()
{
  addDirt(ComponentDirt::Path);
  if (sharesLayoutWithHost())
  {
    m_host->markHostTransformDirty();
  }
#ifdef WITH_RIVE_TOOLS
  if (m_layoutChangedCallback != nullptr)
  {
    m_layoutChangedCallback(callbackUserData);
  }
#endif
}
#endif

bool Artboard::sharesLayoutWithHost() const
{
  return m_host != nullptr && m_host->isLayoutProvider();
}

void Artboard::reserveLikeSource(Core* clone, const Core* source)
{
  if (!source->is<Component>() || !clone->is<Component>())
  {
    return;
  }
  clone->as<Component>()->reserveDependents(
      source->as<Component>()->dependents().size());
  if (source->is<ContainerComponent>() && clone->is<ContainerComponent>())
  {
    clone->as<ContainerComponent>()->reserveChildren(
        source->as<ContainerComponent>()->children().size());
  }
}

void Artboard::reserveListsLike(const Artboard& source)
{
  reserveDataBinds(source.dataBinds().size());
  // Initialize fills these an entry at a time. The source's already hold its
  // layout proxies, which the instance's get too.
  m_Drawables.reserve(source.m_Drawables.size());
  m_advancingComponents.reserve(source.m_advancingComponents.size());
  m_hostDataContextConsumers.reserve(source.m_hostDataContextConsumers.size());
  m_ArtboardHosts.reserve(source.m_ArtboardHosts.size());
  m_NestedArtboards.reserve(source.m_NestedArtboards.size());
  m_ComponentLists.reserve(source.m_ComponentLists.size());
  m_clippingShapes.reserve(source.m_clippingShapes.size());
  m_layerMasks.reserve(source.m_layerMasks.size());
  m_DrawTargets.reserve(source.m_DrawTargets.size());
  m_Joysticks.reserve(source.m_Joysticks.size());
}

// Up to this many binds, instance() keeps scanning them for each object: the
// scan is cheap at that size, and the common case allocates nothing.
static constexpr size_t kScannedDataBinds = 8;

static bool dataBindTargetLess(
    const std::pair<const Core*, uint32_t>& a,
    const std::pair<const Core*, uint32_t>& b)
{
  if (a.first != b.first)
  {
    return std::less<const Core*>()(a.first, b.first);
  }
  return a.second < b.second;
}

void Artboard::sortDataBindsByTarget(DataBindsByTarget& sorted) const
{
  const auto& binds = dataBinds();
  if (binds.size() <= kScannedDataBinds)
  {
    return;
  }
  sorted.reserve(binds.size());
  for (uint32_t i = 0; i < (uint32_t)binds.size(); i++)
  {
    sorted.emplace_back(binds[i]->target(), i);
  }
  std::sort(sorted.begin(), sorted.end(), dataBindTargetLess);
}

void Artboard::cloneObjectDataBinds(
    const DataBindsByTarget& sorted,
    const Core* object,
    Core* clone,
    Artboard* artboard) const
{
  const auto& binds = dataBinds();
  if (sorted.empty())
  {
    for (auto dataBind : binds)
    {
      if (dataBind->target() == object)
      {
        artboard->addDataBind(dataBind->cloneWithTarget(clone));
      }
    }
    return;
  }
  for (auto itr = std::lower_bound(
           sorted.begin(),
           sorted.end(),
           std::make_pair(object, (uint32_t)0),
           dataBindTargetLess);
       itr != sorted.end() && itr->first == object;
       ++itr)
  {
    artboard->addDataBind(binds[itr->second]->cloneWithTarget(clone));
  }
}

void Artboard::syncInstanceValueBinds()
{
  // Mid update the removes and adds would only queue, and a second change
  // in the same pass could not see them; coalesce until the pass drains.
  if (isProcessingDataBinds())
  {
    m_instanceValueBindsPending = true;
    return;
  }
  auto instance = dataBindContext() != nullptr
                      ? dataBindContext()->mainViewModelInstance()
                      : nullptr;
  if (instance == m_instanceValueBindsSource)
  {
    return;
  }
  // Snapshot: removing mutates the list we are walking.
  auto previous = dataBinds();
  for (auto dataBind : previous)
  {
    if (dataBind->isInstanceValueBind())
    {
      removeAndDeleteDataBind(dataBind);
    }
  }
  m_instanceValueBindsSource = instance;
  if (instance == nullptr)
  {
    return;
  }
  for (auto dataBind : instance->valueDataBinds())
  {
    auto dataBindClone = dataBind->cloneWithTarget(dataBind->target());
    dataBindClone->markInstanceValueBind();
    addDataBind(dataBindClone);
  }
}

void Artboard::mainViewModelInstanceChanged()
{
  wakeIfQuietRow();
  syncInstanceValueBinds();
}

void Artboard::dataContextChanged() { wakeIfQuietRow(); }

void Artboard::wakeQuietRow()
{
  auto row = m_quietHostRow;
  m_quietHostRow = kNoQuietRow;
  if (m_host != nullptr)
  {
    m_host->hostedRowWoke(this, row);
  }
  else if (m_quietOwner != nullptr)
  {
    m_quietOwner->wakeIfQuietRow();
  }
}

AdvancingComponent::QuietState Artboard::rowQuietState()
{
  using QuietState = AdvancingComponent::QuietState;
  // Work this check can't see into: joysticks. Hosted artboards, lists and
  // scripted drawables and path effects answer for themselves below, as
  // advancing components.
  if (!m_Joysticks.empty())
  {
    return QuietState::never;
  }
  // Cheapest first: a busy row is checked again every frame.
  if (hasDirt(ComponentDirt::Components) || !m_dirtyLayout.empty() ||
      m_hostTransformMarkedDirty || m_instanceValueBindsPending ||
      hasDataBindWork())
  {
    return QuietState::busy;
  }
  auto state = QuietState::quiet;
  for (auto advancing : m_advancingComponents)
  {
    switch (advancing->quietState())
    {
      case QuietState::never:
        return QuietState::never;
      case QuietState::busy:
        state = QuietState::busy;
        break;
      case QuietState::quiet:
        break;
    }
  }
  if (state == QuietState::quiet)
  {
    // Converters that advance say whether they would.
    return dataBindsQuietState();
  }
  return state;
}

void Artboard::markHostedQuiet()
{
  for (auto nestedArtboard : nestedArtboards())
  {
    if (auto instance = nestedArtboard->artboardInstance())
    {
      // A nested artboard hosts its one instance at row 0.
      instance->quietHostRow(0);
      instance->markHostedQuiet();
    }
  }
  // What components instance for themselves has no host to tell.
  for (auto consumer : m_hostDataContextConsumers)
  {
    consumer->markInstancesQuiet(this);
  }
}

bool Artboard::markQuietAwaitingAsync()
{
  // Settled, the scene's advance would do nothing, scripts included; what's
  // left is to hear every change that could undo that. A bind this polls,
  // or a change still waiting in a queue, would not wake it.
  if (m_host != nullptr || hasDirt(ComponentDirt::Components) ||
      !m_dirtyLayout.empty() || m_hostTransformMarkedDirty ||
      m_instanceValueBindsPending || hasDataBindWork() ||
      !hostedSkippableWhileCollapsed())
  {
    return false;
  }
  // Rows and collapsed nested artboards mark their trees the same way, so
  // the wakes already route here (see wakeQuietRow), and a root, with no
  // host to tell, just drops the mark.
  m_quietHostRow = 0;
  markHostedQuiet();
  return true;
}

bool Artboard::hostedSkippableWhileCollapsed() const
{
  // The hosts that aren't nested artboards or lists are artboard paints.
  if (m_ArtboardHosts.size() !=
      m_NestedArtboards.size() + m_ComponentLists.size())
  {
    return false;
  }
  for (auto list : artboardComponentLists())
  {
    if (!list->allRowsQuiet())
    {
      return false;
    }
  }
  for (auto nestedArtboard : nestedArtboards())
  {
    if (!nestedArtboard->skippableWhileCollapsed())
    {
      return false;
    }
  }
  return true;
}

void Artboard::dataBindsProcessed()
{
  if (m_instanceValueBindsPending)
  {
    m_instanceValueBindsPending = false;
    syncInstanceValueBinds();
  }
}

namespace
{
// One shared empty per element type, handed out whenever an artboard has no
// source state. Keeps every read branch-free at the call site.
template <typename T> const std::vector<T>& emptySourceList()
{
  static const std::vector<T> EMPTY;
  return EMPTY;
}
} // namespace

const std::vector<LinearAnimation*>& Artboard::ownAnimations() const
{
  RIVE_ASSERT_ARTBOARD_BODY();
  const ArtboardSourceState* state = m_sourceState.get();
  return state != nullptr ? state->animations
                          : emptySourceList<LinearAnimation*>();
}

const std::vector<StateMachine*>& Artboard::ownStateMachines() const
{
  RIVE_ASSERT_ARTBOARD_BODY();
  const ArtboardSourceState* state = m_sourceState.get();
  return state != nullptr ? state->stateMachines
                          : emptySourceList<StateMachine*>();
}

bool Artboard::hasDeferredBody() const
{
  const ArtboardSourceState* state = m_sourceState.get();
  return state != nullptr &&
         state->deferral.body.load(std::memory_order_acquire) != nullptr;
}

void Artboard::ensureDecoded() const
{
  if (hasDeferredBody())
  {
    // The decode checks again under its lock: another thread may be
    // decoding it right now.
    m_sourceState.get()->deferral.file->decodeArtboardBody(
        const_cast<Artboard*>(this));
  }
}

const Artboard* Artboard::decoded() const
{
  ensureDecoded();
  // Once decoded nothing changes it (a failed decode set it before
  // publishing the body as null), so it reads without the lock.
  const ArtboardSourceState* state = m_sourceState.get();
  return state != nullptr && state->deferral.standIn != nullptr
             ? state->deferral.standIn
             : this;
}

bool Artboard::handsOut(const Artboard* artboard) const
{
  if (artboard == this)
  {
    return true;
  }
  // The stand-in is set before the body is published as null.
  const ArtboardSourceState* state = m_sourceState.get();
  return artboard != nullptr && state != nullptr && !hasDeferredBody() &&
         state->deferral.standIn == artboard;
}

Artboard* Artboard::makeEmptyStandIn() const
{
  auto standIn = new Artboard();
  standIn->copy(*this);
  standIn->m_Factory = m_Factory;
  standIn->m_originalWidth = m_originalWidth;
  standIn->m_originalHeight = m_originalHeight;
#ifdef WITH_RIVE_TOOLS
  standIn->m_artboardId = m_artboardId;
  standIn->m_instanceCount = m_instanceCount;
#endif
  // Artboards are always their first object (Component::import).
  standIn->addObject(standIn);
  standIn->initialize();
  // Stands in for a body that failed to decode, so it reports the failure
  // too, as do its instances (see failedToDecode()).
  standIn->m_sourceState.ensureAllocated()->deferral.failed = true;
  return standIn;
}

bool Artboard::failedToDecode() const
{
  // Instances share their source's state, as they share its lists (see
  // animationSource()).
  const ArtboardSourceState* state = animationSource()->m_sourceState.get();
  return state != nullptr && state->deferral.failed;
}

bool Artboard::mayHaveTextStylePaint() const
{
  return !hasDeferredBody() || m_sourceState.get()->deferral.hasTextStylePaint;
}

bool Artboard::mayHaveStateMachineListener() const
{
  return !hasDeferredBody() ||
         m_sourceState.get()->deferral.hasStateMachineListener;
}

void Artboard::deferBody(
    File* file,
    DeferredArtboardBody* body,
    bool hasTextStylePaint,
    bool hasStateMachineListener)
{
  ArtboardDeferral& deferral = m_sourceState.ensureAllocated()->deferral;
  assert(deferral.body.load(std::memory_order_relaxed) == nullptr);
  deferral.file = file;
  deferral.hasTextStylePaint = hasTextStylePaint;
  deferral.hasStateMachineListener = hasStateMachineListener;
  deferral.body.store(body, std::memory_order_release);
}

void Artboard::discardBody()
{
  // The decode failed while reading, before anything was initialized, so
  // only what the importers handed the artboard needs to go. Objects are
  // owned by the artboard, keyed objects and layers by their animations and
  // state machines. View model instances (and their values) are ref counted,
  // so they stay for the destructor, which releases them with its rejected
  // objects the way it releases its own.
  ArtboardSourceState* state = m_sourceState.ensureAllocated();
  for (size_t i = 1; i < m_Objects.size(); i++)
  {
    Core* object = m_Objects[i];
    if (object == nullptr)
    {
      continue;
    }
    if (object->is<ViewModelInstance>() || object->is<ViewModelInstanceValue>())
    {
      state->invalidObjects.push_back(object);
      continue;
    }
    delete object;
  }
  m_Objects.resize(1);
  discardDataBinds();
  // A bind into the artboard itself had registered with it.
  clearCollapsables();
  for (auto animation : state->animations)
  {
    delete animation;
  }
  state->animations.clear();
  for (auto stateMachine : state->stateMachines)
  {
    delete stateMachine;
  }
  state->stateMachines.clear();
}

const Artboard*& Artboard::decodingArtboard()
{
  static thread_local const Artboard* artboard = nullptr;
  return artboard;
}

void Artboard::assertBodyAvailable() const
{
  assert(!hasDeferredBody() || decodingArtboard() == this);
}

const std::vector<Core*>& Artboard::ownInvalidObjects() const
{
  const ArtboardSourceState* state = m_sourceState.get();
  return state != nullptr ? state->invalidObjects : emptySourceList<Core*>();
}

#ifdef WITH_RIVE_EDITOR
void Artboard::clearAnimations()
{
  if (ArtboardSourceState* state = m_sourceState.get())
  {
    state->animations.clear();
  }
}

void Artboard::clearStateMachines()
{
  if (ArtboardSourceState* state = m_sourceState.get())
  {
    state->stateMachines.clear();
  }
}

void Artboard::removeAnimationOrMachineForEditor(const Core* object)
{
  if (ArtboardSourceState* state = m_sourceState.get())
  {
    auto drop = [object](auto& entries) {
      entries.erase(
          std::remove(entries.begin(), entries.end(), object),
          entries.end());
    };
    drop(state->animations);
    drop(state->stateMachines);
  }
}
#endif

bool Artboard::hasKeyFrameSourceBinds() const
{
  const ArtboardSourceState* state = animationSource()->m_sourceState.get();
  return state != nullptr && state->hasKeyFrameBinds;
}

void Artboard::host(ArtboardHost* artboardHost)
{
  addedToHost();
  if (m_listedInHostDirtyLayout && artboardHost != m_host)
  {
    if (Artboard* parent = parentArtboard())
    {
      parent->cleanLayout(this);
    }
  }
  m_host = artboardHost;
  // The artboards up the new host chain may have stopped visiting what they
  // host for having no bind work below: they have some if this one does.
  if (m_bindWorkBelow)
  {
    markBindWork();
  }
  markDrawingPassesDirty();
#ifdef EXTERNAL_RIVE_AUDIO_ENGINE
  // audioEngine(engine) only reaches artboards hosted at the time, so list
  // items and swapped nested artboards pick up their host's engine here.
  if (artboardHost != nullptr)
  {
    Artboard* parent = artboardHost->parentArtboard();
    if (parent != nullptr && parent->audioEngine() != nullptr)
    {
      audioEngine(parent->audioEngine());
    }
  }
#endif
#ifdef WITH_RIVE_LAYOUT
  if (!sharesLayoutWithHost())
  {
    return;
  }
  Artboard* parent = parentArtboard();
  if (parent != nullptr)
  {
    parent->markLayoutDirty(this);
    if (!m_host->syncsLayoutChildren())
    {
      parent->syncLayoutChildren();
    }
  }
#endif
}

ArtboardHost* Artboard::host() const { return m_host; }

StatusCode Artboard::onAddedClean(CoreContext* context)
{
  auto code = Super::onAddedClean(context);
  if (code != StatusCode::Ok)
  {
    return code;
  }
  NodeBase::x(0);
  NodeBase::y(0);
  return StatusCode::Ok;
}

Artboard* Artboard::parentArtboard() const
{
  if (m_host == nullptr)
  {
    return nullptr;
  }
  return m_host->parentArtboard();
}

float Artboard::layoutWidth() const
{
#ifdef WITH_RIVE_LAYOUT
  return m_layout.width();
#else
  return width();
#endif
}

float Artboard::layoutHeight() const
{
#ifdef WITH_RIVE_LAYOUT
  return m_layout.height();
#else
  return height();
#endif
}

float Artboard::layoutX() const
{
#ifdef WITH_RIVE_LAYOUT
  return m_layout.left();
#else
  return 0.0f;
#endif
}

float Artboard::layoutY() const
{
#ifdef WITH_RIVE_LAYOUT
  return m_layout.top();
#else
  return 0.0f;
#endif
}

void Artboard::updateRenderPath()
{
  AABB bg = AABB::fromLTWH(
      -layoutWidth() * originX(),
      -layoutHeight() * originY(),
      layoutWidth(),
      layoutHeight());
  AABB clip;
  if (m_FrameOrigin)
  {
    clip = {0.0f, 0.0f, layoutWidth(), layoutHeight()};
  }
  else
  {
    clip = bg;
  }
  auto& renderPaths = mutableRenderPaths();
  renderPaths.local.rewind();
  renderPaths.local.addRect(bg);
  renderPaths.world.rewind();
  renderPaths.world.addRect(clip);
}

void Artboard::update(ComponentDirt value)
{
  Super::update(value);
  if (hasDirt(value, ComponentDirt::DrawOrder))
  {
    sortDrawOrder();
  }
  if (hasDirt(value, ComponentDirt::Clipping))
  {
    clearRedundantOperations();
  }
#ifdef WITH_RIVE_LAYOUT
  if (hasDirt(value, ComponentDirt::LayoutStyle))
  {
    bool cascadeChanged = cascadeLayoutStyle(
        interpolation(),
        interpolator(),
        interpolationTime(),
        actualDirection());
    // TODO: Explore whether we can remove the syncStyleChanges call in
    // updatePass. Since updatePass calls updateComponents, where the first
    // component is the artboard itself, hence calling update, we end up
    // calling this twice. Although it is safe, because syncStyleChanges
    // checks for the list of dirty layouts that would be empty at this
    // point, it seems redundant.
    syncStyleChangesWithUpdate(cascadeChanged);
  }
#endif
  m_hostTransformMarkedDirty = false;
}

void Artboard::addDirtyDataBind(DataBind* dataBind)
{
  wakeIfQuietRow();
  // Most artboard data binds target Components and need the component graph
  // marked dirty. Keyframe value binds instead target transient
  // BindableProperty holders (see
  // LinearAnimationInstance::keyFrameValueHolder) that aren't in the
  // component graph — they're read directly during animation apply — so only
  // propagate component dirt for Component targets.
  auto target = dataBind->target();
  if (target != nullptr && target->is<Component>())
  {
    onComponentDirty(target->as<Component>());
  }
  DataBindContainer::addDirtyDataBind(dataBind);
}

void Artboard::markBindWork()
{
  m_bindWorkBelow = true;
  for (Artboard* artboard = parentArtboard();
       artboard != nullptr && !artboard->m_bindWorkBelow;
       artboard = artboard->parentArtboard())
  {
    artboard->m_bindWorkBelow = true;
  }
}

void Artboard::updateDataBinds(bool applyTargetToSource)
{
  // Cleared first: work queued here or below while this runs marks it again
  // (bindWorkQueued).
  m_bindWorkBelow = false;
  bool hostsKeepWork = false;
  for (auto artboardHost : m_ArtboardHosts)
  {
    artboardHost->updateDataBinds();
    // Work a host left (a collapsed or paused nested artboard skips its
    // binds), or can't rule out, keeps this artboard marked.
    hostsKeepWork = hostsKeepWork || artboardHost->hasBindWork();
  }
  DataBindContainer::updateDataBinds(applyTargetToSource);
  // After this artboard's own binds: values they just wrote (a text style's
  // exposed inputs, data a style reads) reach the styles this same frame.
  for (auto consumer : m_hostDataContextConsumers)
  {
    consumer->updateHostedDataBinds();
  }
  // Consumers' artboards are reached only through this one, whose flag can't
  // see their queues, so an artboard with consumers stays marked.
  if (hostsKeepWork || !m_hostDataContextConsumers.empty() ||
      hasDataBindWork(true))
  {
    markBindWork();
  }
}

#ifdef TESTING
void Artboard::verifyNoBindWorkBelow() const
{
  if (hasDataBindWork(true) || !m_hostDataContextConsumers.empty())
  {
    fprintf(
        stderr,
        "Artboard '%s' was skipped with bind work queued\n",
        name().c_str());
    abort();
  }
  for (auto artboardHost : m_ArtboardHosts)
  {
    for (size_t i = 0, count = artboardHost->artboardCount(); i < count; i++)
    {
      if (auto hosted = artboardHost->artboardInstance((int)i))
      {
        hosted->verifyNoBindWorkBelow();
      }
    }
  }
}
#endif

void Artboard::resetDirtyOrder()
{
  // The smallest power-of-two block that fits the order in 64 blocks.
  const size_t count = m_DependencyOrder.size();
  unsigned int shift = 0;
  while (((count + (size_t(1) << shift) - 1) >> shift) > 64)
  {
    shift++;
  }
  m_dirtyOrderShift = (uint8_t)shift;
  // Every block starts marked: the order may be new, and components start
  // filthy (or keep whatever dirt they had before the sort).
  m_dirtyOrder = ~uint64_t(0);
}

bool Artboard::updateComponents()
{
  if (!hasDirt(ComponentDirt::Components))
  {
    return false;
  }
  const int maxSteps = 100;
  int step = 0;
  auto count = m_DependencyOrder.size();
  bool didUpdate = false;
#ifdef WITH_RIVE_SCRIPTING
  if (m_readTracker != nullptr)
  {
    m_readTracker->beginUpdates();
  }
#endif
  while (hasDirt(ComponentDirt::Components) && step < maxSteps)
  {
    m_Dirt = m_Dirt & ~ComponentDirt::Components;

    // Track dirt depth here so that if something else marks
    // dirty, we restart. Each marked block is scanned in order, reading
    // every component's dirt as the whole order once was; a block an
    // update marks after the current one is reached when the walk gets
    // there.
    const unsigned int shift = m_dirtyOrderShift;
    uint64_t blocks = m_dirtyOrder;
    bool restart = false;
    while (blocks != 0)
    {
      // The lowest marked block.
      auto block = (unsigned int)(63 - math::clz64(blocks & (~blocks + 1)));
      unsigned int start = block << shift;
      if (start >= count)
      {
        // resetDirtyOrder marks the blocks past the order's end too.
        m_dirtyOrder &= ~(~uint64_t(0) << block);
        break;
      }
      unsigned int end = std::min((unsigned int)count, (block + 1) << shift);
      // A component that dirtied itself in its own update was marked after
      // the scan read it, so its block stays marked for the next pass.
      bool keepBlock = false;
      for (unsigned int i = start; i < end; i++)
      {
#ifdef TESTING
        sm_updateComponentVisits++;
#endif
        auto component = m_DependencyOrder[i];
        m_DirtDepth = i;
        auto d = component->m_Dirt;
        if ((d & ComponentDirt::Collapsed) == ComponentDirt::Collapsed)
        {
          // Collapsed components aren't updated. The dirt stays, and
          // uncollapsing marks the block again (Component::collapse).
          continue;
        }
        if (d == ComponentDirt::None)
        {
          continue;
        }
        component->m_Dirt = ComponentDirt::None;
#ifdef WITH_RIVE_SCRIPTING
        uint64_t serial = ++m_updateSerial;
#endif
        component->update(d);
        didUpdate = true;
#ifdef WITH_RIVE_SCRIPTING
        // Checked per component, as a scripted update earlier in this pass
        // can be what starts tracking.
        if (m_readTracker != nullptr && m_readTracker->isRead(i))
        {
          m_readTracker->updated(component, d, serial);
        }
#endif

        // If the update changed the dirt depth by adding dirt
        // to something before us (in the DAG), early out and
        // re-run the update. The block stays marked.
        if (m_DirtDepth < i)
        {
          restart = true;
          break;
        }
        if (component->m_Dirt != ComponentDirt::None)
        {
          keepBlock = true;
        }
      }
      if (restart)
      {
        break;
      }
      if (!keepBlock)
      {
        m_dirtyOrder &= ~(uint64_t(1) << block);
      }
      // Read again: the updates may have marked later blocks.
      blocks = m_dirtyOrder & (~uint64_t(1) << block);
    }
    step++;
#ifdef WITH_RIVE_SCRIPTING
    // Once the pass settles, the scripted updates that read something it
    // changed run again, with everything they read current.
    if (m_readTracker != nullptr && !hasDirt(ComponentDirt::Components))
    {
      m_readTracker->runDue();
    }
#endif
  }
#ifdef WITH_RIVE_SCRIPTING
  // Due again after running again in this call: they run in the next one,
  // which the artboard reports it needs.
  if (m_readTracker != nullptr && m_readTracker->hasDue())
  {
    m_Dirt |= ComponentDirt::Components;
  }
#endif
#ifdef TESTING
  // Settled: whatever still has dirt is collapsed, or its block is marked
  // for the next pass. A dirty component with neither was dirtied around
  // onComponentDirty, and the block scan above would never update it.
  if (!hasDirt(ComponentDirt::Components))
  {
    for (unsigned int i = 0; i < count; i++)
    {
      auto d = m_DependencyOrder[i]->m_Dirt;
      if (d != ComponentDirt::None &&
          (d & ComponentDirt::Collapsed) != ComponentDirt::Collapsed &&
          (m_dirtyOrder & (uint64_t(1) << (i >> m_dirtyOrderShift))) == 0)
      {
        fprintf(
            stderr,
            "updateComponents missed dirty component %u (type %u)\n",
            i,
            (unsigned)m_DependencyOrder[i]->coreType());
        abort();
      }
    }
  }
#endif
  if (didUpdate)
  {
    // A draw can consume the change notification before pending updates
    // apply. Request another draw if the updates did not already do so.
    if (!m_didChange)
    {
      changed();
    }
    // Applied values can make an earlier raster stale, even when a self
    // transform has already requested a composite-only redraw.
    ++m_contentRevision;
    // A cache hit can clear an ancestor's draw flag without visiting this
    // artboard. Invalidate every enclosing raster and re-arm any cleared
    // flags, including those beyond an ancestor that is already dirty.
    for (Artboard* ancestor = parentArtboard(); ancestor != nullptr;
         ancestor = ancestor->parentArtboard())
    {
      if (ancestor->m_didChange)
      {
        ++ancestor->m_contentRevision;
      }
      else
      {
        ancestor->changed();
      }
    }
  }
  return true;
}

LayoutData* Artboard::takeLayoutData()
{
#ifdef WITH_RIVE_LAYOUT
  if (m_updatesOwnLayout)
  {
    m_updatesOwnLayout = false;
    // Style changes made while we laid ourselves out, such as the size
    // overrides of the nested artboard hosting us, wait in our own dirty
    // list. A host only syncs that list for artboards whose layout it owns,
    // and a collapsed artboard never updates itself, so one collected only
    // now (a Solo option activated after load) would keep them unsynced and
    // lay out at zero size. Sync them as the host takes the node.
    if (!m_dirtyLayout.empty())
    {
      syncStyleChanges();
    }
  }
  return m_layoutData;
#else
  return nullptr;
#endif
}

void Artboard::cleanLayout(LayoutComponent* layoutComponent)
{
  assert(!m_isCleaningDirtyLayouts);
  if (m_isCleaningDirtyLayouts)
  {
    fprintf(
        stderr,
        "Artboard::cleanLayout - trying to remove a dirty layout "
        "during clean pass!\n");
    return;
  }

  if (listedAsDirty(layoutComponent))
  {
    listedAsDirty(layoutComponent, false);
    auto itr = std::find(
        m_dirtyLayout.begin(),
        m_dirtyLayout.end(),
        layoutComponent);
    if (itr != m_dirtyLayout.end())
    {
      m_dirtyLayout.erase(itr);
    }
  }
  // If we called cleanLayout on ourselves, make sure to also
  // call it on our parent artboard in case we were dirtied
  if (layoutComponent == this)
  {
    Artboard* parent = parentArtboard();
    if (parent != nullptr)
    {
      parent->cleanLayout(layoutComponent);
    }
  }
}

// An artboard is its own artboard(). Reading that tells a hosted artboard
// from a layout without is<Artboard>(), a virtual call, which every mark
// would make.
static bool isHostedArtboard(const Artboard* host, LayoutComponent* layout)
{
  return layout != host && layout->artboard() == layout;
}

// An artboard can be listed by its host and by itself at once, so one listed
// by its host says so on itself rather than in its layout flags.
bool Artboard::listedAsDirty(LayoutComponent* layout)
{
  if (isHostedArtboard(this, layout))
  {
    return static_cast<Artboard*>(layout)->m_listedInHostDirtyLayout;
  }
  return layout->dirtyLayoutListed();
}

void Artboard::listedAsDirty(LayoutComponent* layout, bool value)
{
  if (isHostedArtboard(this, layout))
  {
    static_cast<Artboard*>(layout)->m_listedInHostDirtyLayout = value;
  }
  else
  {
    layout->dirtyLayoutListed(value);
  }
}

// Called while the artboard is still whole: ~LayoutComponent skips an artboard,
// whose list is gone by then. The layouts it owned left as they were deleted.
void Artboard::leaveDirtyLayouts()
{
  if (m_listedInHostDirtyLayout)
  {
    if (Artboard* parent = parentArtboard())
    {
      parent->cleanLayout(this);
    }
  }
  for (auto* layout : m_dirtyLayout)
  {
    if (layout != nullptr)
    {
      listedAsDirty(layout, false);
    }
  }
  m_dirtyLayout.clear();
}

void Artboard::markLayoutDirty(LayoutComponent* layoutComponent)
{
  wakeIfQuietRow();
  assert(!m_isCleaningDirtyLayouts);
  if (m_isCleaningDirtyLayouts)
  {
    fprintf(
        stderr,
        "Artboard::markLayoutDirty - trying to mark a layout dirty "
        "during clean pass!\n");
    return;
  }
#ifdef WITH_RIVE_TOOLS
  if (m_dirtyLayout.empty() && m_layoutDirtyCallback != nullptr)
  {
    m_layoutDirtyCallback(callbackUserData);
  }
#endif
  if (!listedAsDirty(layoutComponent))
  {
    listedAsDirty(layoutComponent, true);
    m_dirtyLayout.push_back(layoutComponent);
  }
  if (isInstance())
  {
    if (sharesLayoutWithHost())
    {
      m_host->markHostingLayoutDirty(this->as<ArtboardInstance>());
    }
    else
    {
      markHostTransformDirty();
    }
  }
  addDirt(ComponentDirt::Components);
}

void Artboard::markHostTransformDirty()
{
  wakeIfQuietRow();
#ifdef WITH_RIVE_TOOLS
  if (!m_hostTransformMarkedDirty && m_transformDirtyCallback != nullptr)
  {
    m_transformDirtyCallback(callbackUserData);
  }
#endif
  m_hostTransformMarkedDirty = true;
  if (host())
  {
    host()->markHostTransformDirty();
  }
}

void Artboard::syncStyleChangesWithUpdate(bool forceUpdate)
{
#ifdef WITH_RIVE_LAYOUT
  if (syncStyleChanges() && (m_updatesOwnLayout || forceUpdate))
  {
    calculateLayout();
    updateLayoutBounds(/*animation*/ true); // maybe use a static to allow
                                            // the editor to set this.
  }
#endif
}

bool Artboard::syncStyleChanges()
{
  bool updated = false;
  m_isCleaningDirtyLayouts = true;
#ifdef WITH_RIVE_LAYOUT
  if (!m_dirtyLayout.empty())
  {
    for (auto layout : m_dirtyLayout)
    {
      if (layout == nullptr)
      {
        continue;
      }
      listedAsDirty(layout, false);
      switch (layout->coreType())
      {
        case ArtboardBase::typeKey:
        {
          auto artboard = layout->as<Artboard>();
          if (artboard == this)
          {
            artboard->syncStyle();
          }
          else
          {
            // This is a nested artboard, sync its changes too.
            if (!artboard->updatesOwnLayout())
            {
              artboard->syncStyleChanges();
            }
          }
          break;
        }

        default:
          layout->syncStyle();
          break;
      }
    }
    m_dirtyLayout.clear();
    updated = true;
  }
#endif
  m_isCleaningDirtyLayouts = false;
  return updated;
}

void Artboard::calculateLayout()
{
  // Always pass NAN and let calculateLayoutInternal decide whether to use
  // the intrinsic (hug) size or fall back to width()/height().
  //
  // This covers all cases:
  // - Runtime:
  //   - Top level artboards: intrinsically sized artboards get NAN so Yoga
  //     computes from children; fixed-size artboards fall back to
  //     width()/height() inside calculateLayoutInternal.
  //   - Nested node/leaf artboards (m_updatesOwnLayout == true): same as
  //     top-level, calculateLayoutInternal handles the distinction.
  //   - Nested layout-mode artboards (NestedArtboardLayout): their layout
  //     node is owned by the parent via takeLayoutData(), which sets
  //     m_updatesOwnLayout = false. syncStyleChangesWithUpdate() gates on
  //     that flag, so calculateLayout() is not reached for these.
  // - Editor:
  //   - Top level artboards: are handled on the Dart side so don't take
  //     this code path
  //   - Nested node/leaf artboards (m_updatesOwnLayout == true):
  //     same as runtime, calculateLayoutInternal handles the distinction.
  //   - Nested layout-mode artboards (NestedArtboardLayout): same
  //     as runtime, their layout node is owned by the Dart parent
  //     which sets m_updatesOwnLayout = false
#ifdef TESTING
  sm_layoutPassCount++;
#endif
  calculateLayoutInternal(NAN, NAN);
}

#ifdef WITH_RIVE_TOOLS
namespace
{
size_t s_settlePasses = 0;

void settlePass(Artboard* artboard)
{
  s_settlePasses++;
  artboard->updatePass(true);
}

template <typename Visit> void forEachHosted(Artboard* artboard, Visit visit)
{
  for (ArtboardHost* host : artboard->artboardHosts())
  {
    for (size_t i = 0; i < host->artboardCount(); i++)
    {
      if (ArtboardInstance* instance = host->artboardInstance((int)i))
      {
        visit(instance);
      }
    }
  }
}

void settleBottomUp(Artboard* artboard)
{
  forEachHosted(artboard, [](ArtboardInstance* hosted) {
    settleBottomUp(hosted);
  });
  settlePass(artboard);
}

void flushHostedTopDown(Artboard* artboard)
{
  forEachHosted(artboard, [](ArtboardInstance* hosted) {
    settlePass(hosted);
    flushHostedTopDown(hosted);
  });
}
} // namespace

void Artboard::settleAfterImageReveal()
{
  settleBottomUp(this);
  flushHostedTopDown(this);
}

size_t Artboard::settlePassesForTesting() { return s_settlePasses; }
void Artboard::resetSettlePassesForTesting() { s_settlePasses = 0; }

void Artboard::settleIfImagesRevealed()
{
  // Only an artboard that has been updated has layout to correct; one a
  // script never advanced draws as it would have without the reveal.
  uint32_t generation = RenderImage::revealGeneration();
  if (m_hasUpdated && m_seenImageRevealGeneration != generation)
  {
    m_seenImageRevealGeneration = generation;
    settleAfterImageReveal();
  }
}
#endif

bool Artboard::updatePass(bool isRoot)
{
#ifdef WITH_RIVE_TOOLS
  m_hasUpdated = true;
#endif
  RIVE_PROF_SCOPE()
  updateDataBinds();
  bool didUpdate = false;
  syncStyleChangesWithUpdate();
  m_hostTransformMarkedDirty = false;

  if (m_JoysticksApplyBeforeUpdate)
  {
    for (auto joystick : m_Joysticks)
    {
      joystick->apply(this);
    }
  }
  if (updateComponents())
  {
    didUpdate = true;
  }
  if (!m_JoysticksApplyBeforeUpdate)
  {
    for (auto joystick : m_Joysticks)
    {
      if (!joystick->canApplyBeforeUpdate())
      {
        updateDataBinds();
        if (updateComponents())
        {
          didUpdate = true;
        }
      }
      joystick->apply(this);
    }
    updateDataBinds();
    if (updateComponents())
    {
      didUpdate = true;
    }
  }
  if (didUpdate)
  {
    updateDataBinds();
  }
  return didUpdate;
}

bool Artboard::advanceInternal(float elapsedSeconds, AdvanceFlags flags)
{
  RIVE_PROF_SCOPE()
  bool didUpdate = false;

  for (auto adv : m_advancingComponents)
  {
    if (adv->advanceComponent(elapsedSeconds, flags))
    {
      didUpdate = true;
    }
  }
  if (advanceDataBinds(elapsedSeconds))
  {
    didUpdate = true;
  }

  return didUpdate;
}

void Artboard::reset() {}

bool Artboard::advance(float elapsedSeconds, AdvanceFlags flags)
{
  // Poll async work (image decodes, etc.) so promises resolve before
  // script advance() callbacks run.
  pollAsyncWork();

  AdvanceFlags advancingFlags = flags;
  advancingFlags |= AdvanceFlags::IsRoot;
  bool didUpdate = advanceInternal(elapsedSeconds, advancingFlags);
  if (updatePass(true))
  {
    didUpdate = true;
  }
  return didUpdate || hasDirt(ComponentDirt::Components);
}

Core* Artboard::hitTest(HitInfo* hinfo, const Mat2D& xform)
{
  if (clip())
  {
    // TODO: can we get the rawpath for the clip?
  }

  auto mx = xform;
  if (m_FrameOrigin)
  {
    mx *= Mat2D::fromTranslate(
        layoutWidth() * originX(),
        layoutHeight() * originY());
  }
  // Mirror drawInternal's own rotation/scale so hit-testing matches what is
  // drawn. This single spot also covers nested instances, since
  // NestedArtboard::hitTest re-enters Artboard::hitTest.
  if (hasSelfTransform())
  {
    mx *= selfTransform();
  }

  Drawable* last = m_FirstDrawable;
  if (last)
  {
    // walk to the end, so we can visit in reverse-order
    while (last->prev)
    {
      last = last->prev;
    }
  }
  for (auto drawable = last; drawable; drawable = drawable->next)
  {
    if (drawable->isHidden())
    {
      continue;
    }
    if (auto c = drawable->hitTest(hinfo, mx))
    {
      return c;
    }
  }

  // TODO: should we hit-test the background?

  return nullptr;
}

Vec2D Artboard::rootTransform(const Vec2D& point)
{
  // When this artboard is nested, its own rotation/scale (applied about the
  // origin at draw time) is part of how its contents land in the parent, so
  // fold it in before mapping through the host. Top-level artboards are the
  // root coordinate space, so their own transform is not applied here.
  if (host())
  {
    auto local = hasSelfTransform() ? selfTransform() * point : point;
    return host()->hostTransformPoint(local, this->as<ArtboardInstance>());
  }
#ifdef WITH_RIVE_TOOLS
  // Editor artboards don't have a host, so we expose a function that calls
  // the host in dart. The callback is only wired up for mounted (nested)
  // instances, so applying the self transform here matches the host() path.
  if (m_rootTransformCallback != nullptr)
  {
    auto local = hasSelfTransform() ? selfTransform() * point : point;
    auto x = m_rootTransformCallback(callbackUserData, local.x, local.y, true);
    auto y = m_rootTransformCallback(callbackUserData, local.x, local.y, false);
    return Vec2D(x, y);
  }
#endif
  return point;
}

bool Artboard::rootToLocal(const Vec2D& rootPosition, Vec2D* outLocal)
{
  // rootTransform is affine but only exposed as a point map (the editor
  // routes it through a callback), so rebuild its matrix from three points.
  Vec2D origin = rootTransform(Vec2D(0.0f, 0.0f));
  Vec2D xAxis = rootTransform(Vec2D(1.0f, 0.0f)) - origin;
  Vec2D yAxis = rootTransform(Vec2D(0.0f, 1.0f)) - origin;
  Mat2D toRoot(xAxis.x, xAxis.y, yAxis.x, yAxis.y, origin.x, origin.y);
  Mat2D toLocal;
  if (!toRoot.invert(&toLocal))
  {
    return false;
  }
  *outLocal = toLocal * rootPosition;
  return true;
}

bool Artboard::isRoot() const
{
  if (m_host != nullptr)
  {
    return false;
  }
#ifdef WITH_RIVE_TOOLS
  if (m_rootTransformCallback != nullptr)
  {
    return false;
  }
#endif
  return true;
}

bool Artboard::hitTestPoint(
    const Vec2D& position,
    bool skipOnUnclipped,
    bool isPrimaryHit)
{
  if (host() != nullptr && isInstance())
  {
    if (!host()->hitTestHost(
            position,
            skipOnUnclipped,
            this->as<ArtboardInstance>()))
    {
      return false;
    }
  }
#ifdef WITH_RIVE_TOOLS
  // Editor artboards don't have a host, so we expose a function that calls
  // the host in dart.
  if (m_testBoundsCallback != nullptr)
  {
    // Dart can't return booleans to cpp, so we use a uint_8 instead
    auto didHit = m_testBoundsCallback(
        callbackUserData,
        position.x,
        position.y,
        skipOnUnclipped);
    if (didHit == 0)
    {
      return false;
    }
  }
#endif
  return LayoutComponent::hitTestPoint(position, skipOnUnclipped, isPrimaryHit);
}

void Artboard::watermark(std::unique_ptr<Watermark> watermark)
{
  m_watermark = std::move(watermark);
}

bool Artboard::advanceWatermark(float elapsedSeconds)
{
  if (m_watermark == nullptr)
  {
    return false;
  }
  if (!m_watermark->advance(elapsedSeconds))
  {
    m_watermark = nullptr;
    return false;
  }
  return true;
}

void Artboard::draw(Renderer* renderer)
{
  sm_frameId++;
  // Nested artboards and component lists draw through drawInternal, so only a
  // top level draw can be diverted to the watermark. isPlaying() keeps an
  // artboard that is never advanced through a state machine (and so never
  // starts its watermark) drawing itself rather than freezing on a pre-roll
  // that would never end.
  if (m_watermark != nullptr && m_watermark->isPlaying())
  {
    m_watermark->draw(renderer, bounds());
    return;
  }
  // A standalone/root artboard is never cached as a bitmap: it is already the
  // top-level render target, and a host can skip drawing entirely via
  // didChange(). Only nested/instanced draws (which reach drawInternal
  // directly) participate in cache-as-bitmap.
  drawContent(renderer);
}

struct ModulatedDraw
{
  uint32_t propertyKey;
  // Alpha, red, green, blue of the tags above, multiplied in float so
  // depth does not round.
  std::array<float, 4> level = {1.0f, 1.0f, 1.0f, 1.0f};
};

static void modulatedDrawVisitor(
    void* context,
    Drawable* drawable,
    Renderer* renderer)
{
  auto modulated = static_cast<ModulatedDraw*>(context);
  auto property = drawable->customProperty(modulated->propertyKey);
  std::array<float, 4> own;
  if (property != nullptr && property->is<CustomPropertyNumber>())
  {
    float value = math::clamp(
        property->as<CustomPropertyNumber>()->propertyValue(),
        0.0f,
        1.0f);
    own = {1.0f, value, value, value};
  }
  else if (property != nullptr && property->is<CustomPropertyColor>())
  {
    ColorInt color = property->as<CustomPropertyColor>()->propertyValue();
    own = {
        colorOpacity(color),
        colorRed(color) / 255.0f,
        colorGreen(color) / 255.0f,
        colorBlue(color) / 255.0f};
  }
  else
  {
    // Tagged, but not with this key.
    drawable->draw(renderer);
    return;
  }
  std::array<float, 4> outer = modulated->level;
  unsigned int channels[4];
  for (size_t i = 0; i < own.size(); i++)
  {
    modulated->level[i] = outer[i] * own[i];
    channels[i] = (unsigned int)std::lround(modulated->level[i] * 255.0f);
  }
  renderer->modulateColor(
      colorARGB(channels[0], channels[1], channels[2], channels[3]),
      true);
  drawable->draw(renderer);
  modulated->level = outer;
}

void Artboard::drawModulated(
    Renderer* renderer,
    uint32_t propertyKey,
    const File* keysFile)
{
  ModulatedDraw modulated = {propertyKey};
  drawInternal(renderer, modulatedDrawVisitor, &modulated, keysFile);
}

void Artboard::drawDrawingPass(Renderer* renderer, int8_t pass)
{
  // Nothing draws in a pass the content isn't in, and a cached raster made
  // for one would be empty.
  if (pass < drawing_pass::min || pass > drawing_pass::max ||
      (contentDrawingPasses() & drawing_pass::bit(pass)) == 0)
  {
    return;
  }
  const int8_t outer = m_activeDrawingPass;
  m_activeDrawingPass = pass;
  drawInternal(renderer);
  m_activeDrawingPass = outer;
}

void Artboard::drawPasses(
    Renderer* renderer,
    DrawingPassVisitor visitor,
    void* visitorContext)
{
  // Read once: a visit may draw, which may change what draws next frame,
  // but not which passes this one visits.
  for (uint32_t remaining = contentDrawingPasses(); remaining != 0;
       remaining &= remaining - 1)
  {
    visitor(visitorContext, this, drawing_pass::lowest(remaining), renderer);
  }
}

const File* Artboard::drawVisitorFile() const
{
  return m_drawVisitorFile != nullptr ? m_drawVisitorFile
                                      : artboardFile().get();
}

void Artboard::drawHosted(
    Artboard* hosted,
    Renderer* renderer,
    bool bypassCache,
    bool flattenPasses)
{
  const int8_t hostedPass = hosted->m_activeDrawingPass;
  hosted->m_activeDrawingPass = flattenPasses ? drawing_pass::none
                                              : m_activeDrawingPass;
  drawHostedContent(hosted, renderer, bypassCache);
  hosted->m_activeDrawingPass = hostedPass;
}

void Artboard::drawHostedContent(
    Artboard* hosted,
    Renderer* renderer,
    bool bypassCache)
{
  DrawVisitor visitor = m_drawVisitor;
  if (visitor != nullptr)
  {
    // Name ids are per file, so a key means nothing in an artboard bound
    // in from another one.
    const File* file = drawVisitorFile();
    const File* hostedFile = hosted->artboardFile().get();
    if (hostedFile != nullptr && hostedFile != file)
    {
      visitor = nullptr;
    }
    hosted->m_drawVisitorFile = file;
  }
  if (bypassCache)
  {
    hosted->drawContent(renderer, visitor, m_drawVisitorContext);
    return;
  }
  hosted->drawInternal(renderer, visitor, m_drawVisitorContext);
}

void Artboard::drawInternal(
    Renderer* renderer,
    DrawVisitor visitor,
    void* visitorContext,
    const File* keysFile)
{
  if (keysFile != nullptr)
  {
    m_drawVisitorFile = keysFile;
  }
#ifdef RIVE_CANVAS
  // A cached bitmap has no drawables left to visit.
  if (visitor == nullptr && m_BitmapCache != nullptr &&
      drawCachedAsBitmap(renderer))
  {
    return;
  }
#endif
  drawContent(renderer, visitor, visitorContext);
}

void Artboard::drawContent(
    Renderer* renderer,
    DrawVisitor visitor,
    void* visitorContext)
{
  RIVE_PROF_SCOPE_L(1)
  m_didChange = false;
  if (childOpacity() == 0)
  {
    return;
  }
  // Hosted artboards read these while this draw runs. A draw started from
  // inside a visit hands them back, and none outlives its context.
  struct VisitorScope
  {
    Artboard* artboard;
    DrawVisitor visitor;
    void* context;
    ~VisitorScope()
    {
      artboard->m_drawVisitor = visitor;
      artboard->m_drawVisitorContext = context;
    }
  } visitorScope{this, m_drawVisitor, m_drawVisitorContext};
  m_drawVisitor = visitor;
  m_drawVisitorContext = visitorContext;
  bool hasSelf = hasSelfTransform() && !m_skipSelfTransform;
  bool save = clip() || m_FrameOrigin || hasSelf;
  if (save)
  {
    renderer->save();
  }

  if (m_FrameOrigin)
  {
    Mat2D artboardTransform;
    artboardTransform[4] = layoutWidth() * originX();
    artboardTransform[5] = layoutHeight() * originY();
    renderer->transform(artboardTransform);
  }

  // Apply the artboard's own rotation/scale, pivoted around its origin.
  // Content-local (0,0) is the origin anchor, so this is simply rotation *
  // scale with no extra pivot translation. Applied after the frame-origin
  // translation so the anchor stays put, and it covers both top-level and
  // nested (mounted) rendering since both funnel through drawInternal.
  // Hit-testing mirrors this via selfTransform() so interaction matches.
  if (hasSelf)
  {
    renderer->transform(selfTransform());
  }

  // Clip after the frame-origin and self transforms so the clip region tracks
  // the (possibly rotated/scaled) artboard. The local path is the
  // content-local bounds, so it is transformed along with the content.
  if (clip())
  {
    renderer->clipPath(mutableRenderPaths().local.renderPath(this));
  }

  // Content in several passes draws them in order here, unless a host is
  // drawing one pass of the scene at a time.
  const uint32_t passes = m_activeDrawingPass == drawing_pass::none &&
                                  drawing_pass::used()
                              ? contentDrawingPasses()
                              : 0;
  if (drawing_pass::multiple(passes))
  {
    for (uint32_t remaining = passes; remaining != 0;
         remaining &= remaining - 1)
    {
      m_activeDrawingPass = drawing_pass::lowest(remaining);
      drawBackground(renderer);
      drawDrawablesInPass<true>(renderer, m_FirstDrawable, nullptr);
    }
    m_activeDrawingPass = drawing_pass::none;
  }
  else
  {
    drawBackground(renderer);
    drawDrawableRange(renderer, m_FirstDrawable, nullptr);
  }
  if (save)
  {
    renderer->restore();
  }
}

void Artboard::drawBackground(Renderer* renderer)
{
  if (m_activeDrawingPass != drawing_pass::none &&
      m_activeDrawingPass != resolvedDrawingPass())
  {
    return;
  }
  // A fill over a box with no area covers nothing. Strokes still draw it.
  const bool noArea = backgroundHasNoArea();
  for (auto shapePaint : m_ShapePaints)
  {
    if (!shapePaint->shouldDraw() || (noArea && shapePaint->fillsOutline()))
    {
      continue;
    }
    auto shapePaintPath = shapePaint->pickPath(this);
    if (shapePaintPath == nullptr)
    {
      continue;
    }
    shapePaint->draw(renderer, shapePaintPath, worldTransform());
  }
}

Mat2D Artboard::compositeSelfTransform() const
{
  // The self transform pivots on the frame origin, which a raster drawn
  // without it has inside, so conjugate by it.
  if (!m_FrameOrigin)
  {
    return selfTransform();
  }
  const Mat2D toOrigin = Mat2D::fromTranslate(
      layoutWidth() * originX(),
      layoutHeight() * originY());
  const Mat2D fromOrigin = Mat2D::fromTranslate(
      -layoutWidth() * originX(),
      -layoutHeight() * originY());
  return toOrigin * selfTransform() * fromOrigin;
}

void Artboard::drawContentUntransformed(Renderer* renderer)
{
  const bool previous = m_skipSelfTransform;
  m_skipSelfTransform = true;
  drawContent(renderer);
  m_skipSelfTransform = previous;
}

// The passes [first, stop) draws in.
static uint32_t rangeDrawingPasses(Drawable* first, Drawable* stop)
{
  uint32_t passes = 0;
  for (auto drawable = first; drawable != stop;
       drawable = drawable->prevDrawable())
  {
    passes |= drawable->drawingPasses();
  }
  return passes;
}

void Artboard::drawDrawableRange(
    Renderer* renderer,
    Drawable* first,
    Drawable* stop)
{
  if (m_activeDrawingPass != drawing_pass::none)
  {
    drawDrawablesInPass<true>(renderer, first, stop);
    return;
  }
  // A part of the list, a masked range or a mask's source, walks only the
  // passes it has.
  const uint32_t passes = !drawing_pass::used() ? 0
                          : first == m_FirstDrawable && stop == nullptr
                              ? contentDrawingPasses()
                              : rangeDrawingPasses(first, stop);
  if (!drawing_pass::multiple(passes))
  {
    drawDrawablesInPass<false>(renderer, first, stop);
    return;
  }
  for (uint32_t remaining = passes; remaining != 0; remaining &= remaining - 1)
  {
    m_activeDrawingPass = drawing_pass::lowest(remaining);
    drawDrawablesInPass<true>(renderer, first, stop);
  }
  m_activeDrawingPass = drawing_pass::none;
}

// Out of a layout's own pass its paints don't draw, but its clip still
// brackets what draws inside it: the proxy's save and clip wait like a clip
// start, and the layout's restore drops them like a clip end, so a pass with
// nothing inside issues neither. True when the walk skips `drawable`. Only
// the entries from `base` on are this walk's.
static bool skipsLayoutOutOfPass(
    Drawable* drawable,
    int8_t pass,
    std::vector<Drawable*>& pendingClipOperations,
    size_t base)
{
  if (drawable->isProxy())
  {
    auto* layout = static_cast<LayoutComponent*>(
        static_cast<DrawableProxy*>(drawable)->proxyDrawing());
    if (layout->resolvedDrawingPass() == pass)
    {
      return false;
    }
    if (layout->clip())
    {
      pendingClipOperations.push_back(drawable);
    }
    return true;
  }
  auto* layout = static_cast<LayoutComponent*>(drawable);
  if (layout->resolvedDrawingPass() == pass)
  {
    return false;
  }
  // Not necessarily the last one pending: the proxy has no clipping shapes
  // of its own, so a clip on the layout's ancestors opens after it.
  auto proxy = std::find(
      pendingClipOperations.begin() + base,
      pendingClipOperations.end(),
      static_cast<Drawable*>(layout->proxyIfAny()));
  if (proxy != pendingClipOperations.end())
  {
    pendingClipOperations.erase(proxy);
    return true;
  }
  return !layout->clipSaved();
}

template <bool Filtered>
void Artboard::drawDrawablesInPass(
    Renderer* renderer,
    Drawable* first,
    Drawable* stop)
{
  const int8_t pass = m_activeDrawingPass;
#ifndef NDEBUG
  // In debug builds we're going to do some validation to ensure that this
  // function on this artboard isn't being called from multiple threads, due to
  // the shared vector we're using.
  struct ThreadIDTracker
  {
    ThreadIDTracker(Artboard* ab)
        : m_thisArtboard{ab}
        , m_hadID{ab->m_drawDrawableRangeThreadID != std::thread::id{}}
    {
      if (m_hadID)
        assert(ab->m_drawDrawableRangeThreadID == std::this_thread::get_id());
      else
        ab->m_drawDrawableRangeThreadID = std::this_thread::get_id();
    }

    ~ThreadIDTracker()
    {
      if (!m_hadID)
        m_thisArtboard->m_drawDrawableRangeThreadID = std::thread::id{};
    }

    Artboard* m_thisArtboard;
    bool m_hadID = false;
  };

  ThreadIDTracker threadIDTracker{this};
#endif

  // Empty clips is a counter for clipping shapes that are empty, for
  // example because they are hidden in a solo. If emptyClips > 0, the
  // drawables should not be drawn. A layer mask's source bracket rides the
  // same counter to suppress the source in the normal pass.
  int emptyClips = 0;

  // Store the length of the pending clip vector, which is our base index.
  // (We could be recursed from another call to this function, which has put
  // things into the list, and we want to ignore those).
  size_t basePendingClipIndex = m_drawDrawableRangePendingClips.size();

  // We stack clip operations to avoid calling a save + clip + restore on
  // clipping that don't have any drawables in between. this is a common
  // case with drawables in solos where the drawables are not drawn.
  for (auto drawable = first; drawable != stop; drawable = drawable->prev)
  {
    // The passes of a masked range this walk reached.
    uint32_t maskPasses = 0;
    if (Filtered)
    {
      if (!drawable->visitsDrawingPass(pass))
      {
        continue;
      }
      if (drawable->runtimeFlag(Drawable::RuntimeFlags::drawingPassAny))
      {
        if (drawable->isMaskStart())
        {
          // The range draws in each pass it has, masked in each.
          auto* startMarker = static_cast<LayerMaskProxyDrawable*>(drawable);
          maskPasses = rangeDrawingPasses(
              startMarker->prevDrawable(),
              startMarker->pairedEnd());
#ifdef RIVE_CANVAS
          // Content in a single pass makes the same image drawn whole.
          startMarker->mask()->m_layers.keep(
              drawing_pass::multiple(maskPasses) ? maskPasses : 0);
#endif
          if ((maskPasses & drawing_pass::bit(pass)) == 0)
          {
            // Its brackets balance, so skipping it leaves emptyClips as it
            // was.
            drawable = startMarker->pairedEnd();
            continue;
          }
        }
        else if (
            drawable->bracketsDrawingPassAsLayout() &&
            skipsLayoutOutOfPass(
                drawable,
                pass,
                m_drawDrawableRangePendingClips,
                basePendingClipIndex))
        {
          continue;
        }
      }
    }
    auto prevClips = emptyClips;
    emptyClips += drawable->emptyClipCount();
    if (!drawable->willDraw() || emptyClips != prevClips || emptyClips > 0)
    {
      continue;
    }
    if (drawable->isClipStart())
    {
      m_drawDrawableRangePendingClips.push_back(drawable);
      continue;
    }
    else if (m_drawDrawableRangePendingClips.size() > basePendingClipIndex)
    {
      // If there are clip operations pending and the next drawable is
      // a clip end, the clipping operation does not clip anything and
      // both can be skipped.
      if (drawable->isClipEnd())
      {
        m_drawDrawableRangePendingClips.pop_back();
        continue;
      }
      else
      {
        // Iterate the clips in the range starting at the first one added by
        // this call of drawDrawableRange.
        for (auto& pendingClip : rive::Span{
                 m_drawDrawableRangePendingClips,
                 basePendingClipIndex,
                 ToEnd})
        {
          pendingClip->draw(renderer);
        }

        // Clear out all of the elements that were added during this run of the
        // function.
        m_drawDrawableRangePendingClips.resize(basePendingClipIndex);
      }
    }
    if (drawable->isMaskStart())
    {
      // Pending clips have already been flushed above, so the ancestor
      // clips are live on `renderer` and will constrain the composite.
      auto* startMarker = static_cast<LayerMaskProxyDrawable*>(drawable);
      Drawable* end = startMarker->pairedEnd();
      if (Filtered)
      {
        // This pass of the range, masked on its own.
        if (!drawMasked(
                renderer,
                startMarker,
                end,
                drawing_pass::multiple(maskPasses) ? pass : drawing_pass::none))
        {
          drawDrawableRange(renderer, startMarker->prev, end);
        }
        drawable = end;
        continue;
      }
      // Unfiltered, the range is in one pass at most.
      if (drawMasked(renderer, startMarker, end))
      {
        // Consumed: skip to the closing marker. `continue` runs the
        // for-increment, so the next iteration starts at end->prev.
        drawable = end;
      }
      // Otherwise fall through and let the range draw inline; the marker
      // itself draws nothing either way.
      continue;
    }
    if (drawable->isMaskEnd())
    {
      continue;
    }
    if (m_drawVisitor != nullptr && drawable->hasCustomProperties())
    {
      // Whatever the visitor sets on the renderer ends with the visit.
      renderer->save();
      m_drawVisitor(m_drawVisitorContext, drawable, renderer);
      renderer->restore();
    }
    else
    {
      drawable->draw(renderer);
    }
  }

  assert(m_drawDrawableRangePendingClips.size() == basePendingClipIndex);
}

#ifdef RIVE_CANVAS
namespace
{
// How much to pad a drawable that reported `approximate` bounds. Generous on
// purpose: the mask box is intersected with the artboard's own bounds, so the
// worst case of an over-wide margin is a raster no bigger than the one this
// whole change replaces -- while the worst case of an under-wide one is a hard
// crop through the middle of someone's artwork.
constexpr float kApproximateSlopDevicePx = 8.0f;
constexpr float kApproximateSlopFraction = 0.25f;

AABB padApproximate(const AABB& box, float rasterScale)
{
  const float relative = kApproximateSlopFraction *
                         std::max(box.width(), box.height());
  const float absolute = rasterScale > 0.0f
                             ? kApproximateSlopDevicePx / rasterScale
                             : kApproximateSlopDevicePx;
  const float slop = std::max(relative, absolute);
  if (!std::isfinite(slop) || slop <= 0.0f)
  {
    return box;
  }
  return box.outset(slop, slop);
}

// Float AABB has no intersect helper, and AABB::overlaps is wrong (it compares
// maxX against b.minY), so this is written out. False for an empty result.
bool intersectBoxes(const AABB& a, const AABB& b, AABB* out)
{
  const AABB r(
      std::max(a.left(), b.left()),
      std::max(a.top(), b.top()),
      std::min(a.right(), b.right()),
      std::min(a.bottom(), b.bottom()));
  if (r.isEmptyOrNaN())
  {
    return false;
  }
  *out = r;
  return true;
}
} // namespace

BoundsFidelity Artboard::rangeDrawBounds(
    Drawable* first,
    Drawable* stop,
    float rasterScale,
    AABB* out,
    bool* anyDrawn) const
{
  // The skip rules mirror drawDrawableRange deliberately, which is what buys
  // the awkward cases for free: a drawable inside a nested empty clip is
  // excluded, and so is a nested mask's source range -- its markers push the
  // same empty-clip counter -- while a nested mask's own members are
  // included, which is correct because a mask only ever attenuates what is
  // already there. Measuring coverage, source markers push nothing, the same
  // as when the coverage is drawn.
  int emptyClips = 0;
  AABB accumulated = AABB::forExpansion();
  BoundsFidelity worst = BoundsFidelity::exact;
  bool drew = false;

  for (auto* d = first; d != stop; d = d->prevDrawable())
  {
    const int prevClips = emptyClips;
    emptyClips += d->emptyClipCount();
    if (!d->willDraw() || emptyClips != prevClips || emptyClips > 0)
    {
      continue;
    }
    // Bracket markers paint nothing of their own: a clip only constrains
    // what follows it, and a mask marker is consumed by drawMasked.
    if (d->isClipStart() || d->isClipEnd() || d->isMaskStart() ||
        d->isMaskEnd())
    {
      continue;
    }
    drew = true;

    AABB painted;
    const BoundsFidelity fidelity = d->paintedWorldBounds(&painted);
    if (fidelity == BoundsFidelity::none)
    {
      // Not "pad it harder": there is no measurement to pad. Give up on a
      // tight box for this range rather than inventing one.
      *anyDrawn = true;
      return BoundsFidelity::none;
    }
    if (fidelity == BoundsFidelity::approximate)
    {
      worst = BoundsFidelity::approximate;
      painted = padApproximate(painted, rasterScale);
    }
    // A drawable can legitimately paint nothing -- a shape whose paths all
    // collapsed reports an empty box. Filtering here also keeps
    // AABB::forExpansion()'s +/-FLT_MAX sentinel out of the union.
    if (!painted.isEmptyOrNaN())
    {
      accumulated.expand(painted);
    }
  }

  *anyDrawn = drew;
  if (!drew)
  {
    return BoundsFidelity::exact;
  }
  if (accumulated.isEmptyOrNaN())
  {
    // Something drew but nothing measurable came of it. Rare, and not worth
    // reasoning about further: fall back.
    return BoundsFidelity::none;
  }
  *out = accumulated;
  return worst;
}

bool Artboard::drawMasked(
    Renderer* renderer,
    Drawable* startMarker,
    Drawable* endMarker,
    int8_t pass)
{
  LayerMask& mask = *static_cast<LayerMaskProxyDrawable*>(startMarker)->mask();
  if (!mask.isVisible())
  {
    return false;
  }
  // The range drawn whole, or one pass of it masked on its own.
  LayerMask::Layer& layer = mask.m_layers[pass];

  // Re-entry guard, and defence in depth rather than a fix for anything
  // reachable today.
  //
  // onAddedClean rejects a mask whose source sits under its own parent, which
  // only catches a mask pointing at itself. Two masks naming each other's
  // subtrees pass that test, and the coverage pass draws a RANGE that
  // drawDrawableRange dispatches from, so in principle A could rasterize B
  // which rasterizes A without bound.
  //
  // In practice spliceLayerMaskBracket grows every range outward until it is
  // balanced with the brackets already in the list, so brackets nest and
  // never interleave: if B's members sit inside A's source bracket, B's range
  // grows to enclose the whole of A, which puts A's source range INSIDE B
  // rather than the other way round, and walking it never reaches B's start
  // marker. A mutual pair therefore terminates today -- there is a
  // [layer-mask] test pinning exactly that -- and this costs a bool and a
  // branch against the day the nesting invariant is relaxed, or a longer
  // cycle is reached some other way.
  //
  // Per mask, so legitimate nesting -- a different LayerMask inside a masked
  // subtree -- is unaffected.
  if (mask.m_isDrawing)
  {
    return false;
  }
  // Cleared however this returns, and there are many exits below.
  struct DrawingGuard
  {
    LayerMask& mask;
    DrawingGuard(LayerMask& m) : mask(m) { mask.m_isDrawing = true; }
    ~DrawingGuard() { mask.m_isDrawing = false; }
  } drawingGuard(mask);
  // Restored rather than cleared: a mask nested in this one's range draws
  // inside this one's canvas.
  struct MaskedRangeGuard
  {
    Artboard& artboard;
    bool was;
    MaskedRangeGuard(Artboard& a) : artboard(a), was(a.m_drawsMaskedRange)
    {
      artboard.m_drawsMaskedRange = true;
    }
    ~MaskedRangeGuard() { artboard.m_drawsMaskedRange = was; }
  } maskedRangeGuard(*this);
  // Set while the source range is measured and while it is drawn as
  // coverage, so no source bracket suppresses inside it (see
  // LayerMaskProxyDrawable::emptyClipCount).
  //
  // Cleared for everything else this mask draws, including when it is itself
  // drawn inside another mask's coverage pass. That happens to a mask nested
  // in a source that also draws normally: it is drawn on screen too, in the
  // same frame. Its rasters have to be the same both times, because a frame
  // replays only the last raster each canvas recorded. So its content always
  // draws as it would on screen.
  struct CoverageGuard
  {
    Artboard& artboard;
    bool was;
    CoverageGuard(Artboard& a, bool value)
        : artboard(a)
        , was(a.m_drawsMaskCoverage)
    {
      artboard.m_drawsMaskCoverage = value;
    }
    ~CoverageGuard() { artboard.m_drawsMaskCoverage = was; }
  } contentGuard(*this, false);

  // canvasContentHost, not deferredCanvasHost: this only needs somewhere to
  // rasterize into. No host means nobody can give us an offscreen frame (a
  // plain non-GPU or test factory), so the content draws unmasked -- the
  // permanent fallback, and the reason a mask degrades rather than vanishing.
  Factory* f = factory();
  auto* host = f ? f->canvasContentHost() : nullptr;
  if (host == nullptr)
  {
    return false;
  }

  // A host that can rasterize but not compose falls back the same way.
  // Checked before any canvas is drawn.
  if (!host->supportsLayerMask())
  {
    return false;
  }

  // The raster scale before anything is measured: it depends only on the
  // renderer's transform, and it is the unit the slop margin for an
  // approximately-bounded drawable is expressed against.
  offscreen::RasterPlan plan;
  if (!offscreen::planRasterScale(renderer, mask.resolution(), &plan))
  {
    return false;
  }

  // layer.dirty alone. LayerMask sits on the dependency graph as a dependent
  // of everything in its own range and its own source, so its update() raises
  // this when -- and only when -- something it actually rasterizes changed.
  //
  // This used to also read the artboard-wide "something moved" flag, which
  // meant every mask re-rasterized both of its canvases whenever anything
  // anywhere in the artboard moved, however unrelated. That flag was captured
  // into a separate field just for this read, and both are now gone.
  const bool contentChanged = layer.contentCanvas == nullptr ||
                              layer.maskCanvas == nullptr || layer.dirty;

  AABB tight;
  if (contentChanged)
  {
    // Measuring both ranges also answers "would anything draw at all",
    // which is what the two cheap probes that used to live here did on
    // their own.
    bool contentDraws = false;
    AABB contentBox;
    const BoundsFidelity contentFidelity = rangeDrawBounds(
        startMarker->prevDrawable(),
        endMarker,
        plan.rasterScale,
        &contentBox,
        &contentDraws);
    if (!contentDraws)
    {
      // Nothing in the range would have drawn, so consume the bracket
      // rather than rasterizing two empty textures.
      return true;
    }

    bool coverageDraws = false;
    AABB sourceBox;
    BoundsFidelity sourceFidelity = BoundsFidelity::none;
    if (mask.sourceStart() == nullptr)
    {
      // No source bracket. Two very different situations arrive here and
      // the mode-switch below is only right for one of them.
      //
      // interleaveLayerMasks splices the masked range first and the
      // source second, and the second can fail on its own -- a draw rule
      // can scatter the source subtree so it is not contiguous. The
      // masked bracket is already in the list by then, so this mask is
      // live with no source bracket, and the source subtree is NOT
      // suppressed: it draws in its natural position. Treating coverage
      // as absent would erase the whole masked range in alpha/luminance
      // while the mask art itself stayed on screen -- the content gone
      // and the mask visible, which is the worst of both.
      //
      // So only take the empty-coverage path when the source genuinely
      // draws nothing. If anything in it would draw, the bracket is the
      // thing that is missing, and the mask goes inert: return false and
      // the range draws inline, unmasked.
      for (Drawable* d : mask.sourceDrawables())
      {
        if (d->willDraw())
        {
          return false;
        }
      }
    }
    else
    {
      // Over the source bracket rather than sourceDrawables(), matching
      // what the coverage pass below actually draws -- so a clipping
      // shape nested inside the source is accounted for the same way.
      CoverageGuard coverageGuard(*this, true);
      sourceFidelity = rangeDrawBounds(
          mask.sourceStart()->prevDrawable(),
          mask.sourceEnd(),
          plan.rasterScale,
          &sourceBox,
          &coverageDraws);
    }
    // Inline is only the same picture as the composite when the layer
    // composites as normal. With any other blend each drawable would blend
    // on its own rather than as one flattened layer, so removing nothing
    // still has to rasterize.
    const bool inlineMatchesLayer = mask.compositeBlendMode() ==
                                    BlendMode::srcOver;
    if (!coverageDraws)
    {
      // Coverage is zero everywhere -- the mask source is hidden, or sits
      // in an inactive solo. Which way that falls depends on the mode.
      switch (mask.maskMode())
      {
        case MaskMode::alpha:
        case MaskMode::luminance:
          return true; // content fully masked out
        case MaskMode::invertedAlpha:
        case MaskMode::invertedLuminance:
          if (inlineMatchesLayer)
          {
            return false; // content fully visible; draw it inline
          }
          break;
      }
    }

    // One box and one scale for both canvases, so a content texel and a
    // coverage texel at the same coordinate correspond with no resampling
    // and no second transform.
    bool authoredBox = false;
    const AABB authored = mask.customBounds();
    if (mask.useCustomBounds() && !authored.isEmptyOrNaN())
    {
      // The author drew this rectangle, in artboard space. Taken
      // verbatim: no slop margin, and deliberately no intersect with the
      // artboard box either, because cropping a mask to a region that
      // reaches outside the artboard is intent rather than an error.
      // kMaxDim still caps it.
      //
      // The ranges above were still walked, which is what keeps the
      // "nothing draws" and "no coverage" shortcuts working; only the box
      // comes from here. The mode-aware intersect is skipped on purpose
      // -- the author has already said which region matters.
      //
      // A degenerate rectangle -- zero or negative extent, which is what
      // a half-drawn one looks like -- falls through to measuring rather
      // than collapsing the raster and dropping the layer.
      tight = authored;
      authoredBox = true;
    }
    else if (contentFidelity == BoundsFidelity::none)
    {
      // Something in the range could not say where it paints. Fall back
      // to the box that is always big enough.
      tight = bounds();
    }
    else
    {
      tight = contentBox;
      // In the un-inverted modes the coverage texel is zero outside the
      // source, so content out there is erased anyway: intersecting costs
      // nothing and it is where the win lives, because a small mask over
      // a full-stage layer now rasterizes only the small mask. The
      // inverted modes are the opposite -- absent coverage means a factor
      // of 1, so the content box has to stand on its own.
      const bool intersectsSource = mask.maskMode() == MaskMode::alpha ||
                                    mask.maskMode() == MaskMode::luminance;
      if (sourceFidelity != BoundsFidelity::none)
      {
        // sourceBox is a superset of where coverage actually lands, so
        // "these do not overlap" is a claim that holds: no coverage
        // reaches the content at all.
        AABB overlap;
        const bool overlaps = intersectBoxes(tight, sourceBox, &overlap);
        if (intersectsSource)
        {
          if (!overlaps)
          {
            // Every content texel would be multiplied by zero
            // coverage. Consume the bracket and draw nothing at
            // all.
            return true;
          }
          tight = overlap;
        }
        else if (!overlaps && inlineMatchesLayer)
        {
          // Inverted, so absent coverage means a factor of one: the
          // layer is fully visible. Decline the bracket and let it
          // draw inline, exactly as a source that draws nothing at
          // all does.
          return false;
        }
      }
    }

    // Clamped to the artboard only when the artboard actually clips.
    //
    // When it does, content reaching past the edge is cropped at composite
    // time anyway, so rasterizing it would be wasted texels -- and the
    // clamp keeps the raster no larger than the artboard-sized one this
    // replaced, which is what makes the common case monotone: kMaxDim's
    // coarsening can only bite less than before, never more.
    //
    // When it does not clip, that content is genuinely visible, and
    // clamping would crop it inside the mask while it draws fine everywhere
    // else. The artboard-sized rasters had that bug too; this is where it
    // is fixed.
    //
    // The cost is that the monotone guarantee does not hold for an
    // unclipped artboard whose content sprawls far past it: a bigger box
    // can hit kMaxDim and coarsen. Blurrier beats cropped.
    //
    // Skipped entirely for an authored box, where reaching outside the
    // artboard is a decision rather than an accident.
    if (!authoredBox && clip() && !intersectBoxes(tight, bounds(), &tight))
    {
      return false;
    }
  }
  else
  {
    // Nothing changed, so re-measuring would land in the same place. Re-fit
    // the box that was measured, never the box that was fitted -- feeding a
    // fitted box back through the guard band would grow the raster a few
    // texels on every frame.
    tight = layer.tightBox;
  }

  // A guard band of transparent texels on every side. Without it the content
  // reaches the raster edge, and the composite's LinearClamp then replicates
  // that edge texel outward under rotation: a one-texel smear along the seam.
  // It is added after the artboard clamp above, so the band can sit a couple
  // of texels outside the artboard -- where the composite is itself clipped
  // when the artboard clips, and where showing those texels is the more
  // correct answer when it does not.
  constexpr uint32_t kGuardTexels = 2;
  if (!offscreen::fitRasterToBox(
          tight,
          kGuardTexels,
          offscreen::RasterFit::stableGrid,
          &plan))
  {
    return false;
  }

  // Growth is immediate, shrinking waits. Anything rotating or scaling
  // changes the size of its own bounding box every frame, and re-allocating
  // three GPU textures that often costs far more than carrying one bucket of
  // slack.
  const offscreen::RasterResize resize = offscreen::decideRasterResize(
      plan.widthPx,
      plan.heightPx,
      layer.widthPx,
      layer.heightPx,
      &layer.shrinkStreak);
  // Hold whatever allocation was settled on, growing the box right and bottom
  // to span it so the composite's inverse still maps exactly onto the pixels.
  offscreen::holdRasterAllocation(resize.widthPx, resize.heightPx, &plan);

  // New textures hold nothing, and the cap inside fitRasterToBox can lower
  // the scale out from under a cached raster, so either forces a rebuild even
  // on a frame that had decided it could reuse what it had.
  const bool mustRaster = contentChanged || resize.reallocate ||
                          plan.rasterScale != layer.rasterScale;

  if (mustRaster)
  {
    if (resize.reallocate || layer.contentCanvas == nullptr ||
        layer.maskCanvas == nullptr || layer.resultCanvas == nullptr)
    {
#ifdef TESTING
      mask.testAllocations++;
#endif
      if (!offscreen::makeLayerMaskCanvases(
              host,
              plan.widthPx,
              plan.heightPx,
              &layer.contentCanvas,
              &layer.maskCanvas,
              &layer.resultCanvas))
      {
        layer.release();
        return false;
      }
    }

    // Sequentially, never nested: DeferredSession::endCanvasContent routes
    // back to the screen rather than to an enclosing canvas, so an inner
    // bracket closing inside an outer one would misroute the rest of the
    // outer content. Finishing the coverage canvas before opening the
    // content one keeps the recorded stream two independent segments.
    bool opened = true;
    {
      offscreen::CanvasContentScope scope(
          host,
          layer.maskCanvas.get(),
          plan,
          0);
      if (Renderer* r = scope.renderer())
      {
        // Over the source bracket, not sourceDrawables() directly, so a
        // clipping shape nested inside the source still brackets its
        // own drawables. Starting past the opening marker keeps its
        // own +1 suppression from hiding the very range we want. No bracket
        // means the source draws nothing, so the canvas stays empty.
        if (mask.sourceStart() != nullptr)
        {
          CoverageGuard coverageGuard(*this, true);
          // Every pass of the range is masked by all of the source.
          const int8_t outer = m_activeDrawingPass;
          m_activeDrawingPass = drawing_pass::none;
          drawDrawableRange(
              r,
              mask.sourceStart()->prevDrawable(),
              mask.sourceEnd());
          m_activeDrawingPass = outer;
        }
      }
      else
      {
        opened = false;
      }
    }
    if (opened)
    {
      offscreen::CanvasContentScope scope(
          host,
          layer.contentCanvas.get(),
          plan,
          0);
      if (Renderer* r = scope.renderer())
      {
        const int8_t outer = m_activeDrawingPass;
        m_activeDrawingPass = pass;
        drawDrawableRange(r, startMarker->prevDrawable(), endMarker);
        m_activeDrawingPass = outer;
      }
      else
      {
        opened = false;
      }
    }
    if (opened && !host->composeLayerMask(
                      layer.contentCanvas.get(),
                      layer.maskCanvas.get(),
                      layer.resultCanvas.get(),
                      static_cast<LayerMaskMode>(mask.maskMode())))
    {
      // The content draws inline, unmasked, rather than as a hole.
      layer.release();
      return false;
    }
    if (!opened)
    {
      // The host could not open an offscreen frame. Nothing was drawn, so
      // drop the canvases and stay dirty: a later frame retries, and in
      // the meantime the content draws unmasked rather than as a hole.
      layer.release();
      layer.dirty = true;
      return false;
    }

    // Commit what the pixels now are. m_tightBox is what a later frame
    // re-fits from; m_box is where these pixels live, which is what the
    // composite has to place them at even after the plan moves on.
    layer.tightBox = tight;
    layer.box = plan.box;
    layer.widthPx = plan.widthPx;
    layer.heightPx = plan.heightPx;
    layer.rasterScale = plan.rasterScale;
    layer.dirty = false;
  }

  rcp<RenderImage> resultImage = host->contentCanvasImage(
      layer.resultCanvas.get());
  if (resultImage == nullptr)
  {
    return false;
  }

  // layer.box, not plan.box: on a frame that reused the cached rasters the
  // plan was re-fitted from scratch, and the pixels being composited belong
  // to whatever box they were rasterized for.
  auto placement = offscreen::beginComposite(
      renderer,
      host,
      plan,
      layer.rasterScale,
      layer.box);
  placement.renderer->drawImage(
      resultImage.get(),
      ImageSampler::LinearClamp(),
      mask.compositeBlendMode(),
      placement.opacity);
  offscreen::endComposite(placement);
  return true;
}
#else
bool Artboard::drawMasked(Renderer*, Drawable*, Drawable*, int8_t)
{
  return false;
}
#endif

#ifdef RIVE_CANVAS
bool Artboard::drawCachedAsBitmap(Renderer* renderer)
{
  // Only reached when m_BitmapCache != nullptr (guarded in drawInternal).
  BitmapCache& cache = *m_BitmapCache;

  if (!cache.cacheEnabled())
  {
    // Authored off (or animated/bound off): behave as though the artboard
    // had no BitmapCache at all. The texture is released by
    // BitmapCache::cacheFlagsChanged when the bit clears.
    return false;
  }

  if (consumeInvisibleChange())
  {
    return true;
  }

  // The raster is untransformed; the self transform applies at composite, so
  // rotated or scaled art keeps its footprint. Set before planning: the pixel
  // snap reads the CTM.
  const bool hasSelf = hasSelfTransform();
  if (hasSelf)
  {
    renderer->save();
    renderer->transform(compositeSelfTransform());
  }
  struct SelfScope
  {
    Renderer* renderer;
    bool active;
    ~SelfScope()
    {
      if (active)
      {
        renderer->restore();
      }
    }
  } selfScope{renderer, hasSelf};

  // One pass of content in several needs a raster of its own. Content in a
  // single pass makes the same image either way.
  offscreen::CachedRaster& raster = cache.raster(
      m_activeDrawingPass != drawing_pass::none &&
              drawing_pass::multiple(contentDrawingPasses())
          ? m_activeDrawingPass
          : drawing_pass::none);
  offscreen::RasterPlan plan;
  cmd::DeferredCanvasHost* host = nullptr;
  rcp<RenderImage> image = rasterImage(
      renderer,
      raster,
      cache.resolution(),
      /*fixedSize=*/false,
      &plan,
      &host,
      m_activeDrawingPass);
  if (image == nullptr)
  {
    return false;
  }

  // Composite the cached texture in place of the vector content. The
  // artboard's own opacity is already baked into the raster (host/render
  // opacity propagate to children and invalidate the cache via
  // onComponentDirty), so the only opacity left to apply is an enclosing
  // modulateOpacity() scope -- and only on the fresh-renderer path, which
  // does not inherit it. m_raster's scale, not plan.rasterScale: the raster
  // being composited may have been built on an earlier frame, and the mapping
  // has to invert the scale it was actually drawn at.
  auto placement = offscreen::beginComposite(
      renderer,
      host,
      plan,
      raster.rasterScale,
      raster.box);
  placement.renderer->drawImage(
      image.get(),
      ImageSampler::LinearClamp(),
      BlendMode::srcOver,
      placement.opacity);
  offscreen::endComposite(placement);
  return true;
}

bool Artboard::consumeInvisibleChange()
{
  if (childOpacity() != 0.0f)
  {
    return false;
  }
  // Fully transparent: consume the change as drawContent() would, or a host
  // gating on didChange() (Unity) resubmits forever. Fold it into the raster
  // so moved content re-rasterizes once visible.
  m_didChange = false;
  return true;
}

rcp<RenderImage> Artboard::rasterImage(
    Renderer* renderer,
    offscreen::CachedRaster& raster,
    float resolution,
    bool fixedSize,
    offscreen::RasterPlan* planOut,
    cmd::DeferredCanvasHost** hostOut,
    int8_t pass)
{
  Factory* f = factory();
  // canvasContentHost, not deferredCanvasHost: this only needs somewhere to
  // rasterize into, and an immediate renderer can provide that without
  // claiming its content is being recorded. No host means nobody can give
  // us an offscreen frame (a plain non-GPU or test factory).
  auto* host = f ? f->canvasContentHost() : nullptr;
  if (host == nullptr)
  {
    return nullptr;
  }

  // The artboard's own box, which is not [0,0,width,height] in general: with
  // frameOrigin off, bounds() is offset by the origin -- and every host turns
  // frameOrigin off on the artboards it nests. bounds() also tracks the
  // resolved layout size rather than the authored width/height.
  offscreen::RasterPlan plan;
  const bool planned = fixedSize ? offscreen::planFixedRaster(
                                       renderer,
                                       bounds(),
                                       resolution,
                                       displayScale(),
                                       &plan)
                                 : offscreen::planRaster(
                                       renderer,
                                       bounds(),
                                       resolution,
                                       &plan);
  if (!planned)
  {
    return nullptr;
  }

  const bool geomChanged = plan.widthPx != raster.widthPx ||
                           plan.heightPx != raster.heightPx ||
                           plan.rasterScale != raster.rasterScale;
  // Consumes a self-transform-only change. Cleared before the draw so a
  // change raised while drawing stays pending.
  m_didChange = false;
  if (raster.canvas == nullptr || raster.dirty || geomChanged ||
      raster.contentRevision != m_contentRevision)
  {
    const int8_t outer = m_activeDrawingPass;
    m_activeDrawingPass = pass;
    renderIntoCanvas(host, plan, raster);
    m_activeDrawingPass = outer;
  }
  if (raster.canvas == nullptr)
  {
    return nullptr; // allocation failed
  }
  // Not necessarily the canvas's own image: some backends cannot sample
  // their canvas textures directly and stand in a companion for it.
  rcp<RenderImage> image = host->contentCanvasImage(raster.canvas.get());
  if (image == nullptr)
  {
    return nullptr;
  }
  *planOut = plan;
  *hostOut = host;
  return image;
}

void Artboard::renderIntoCanvas(
    cmd::DeferredCanvasHost* deferredHost,
    const offscreen::RasterPlan& plan,
    offscreen::CachedRaster& raster)
{
  // Reuse the texture whenever it is already the right size. This runs on
  // every frame the artboard changes, and on an immediate host each of these
  // is a real GPU allocation -- re-minting one per frame both defeats the
  // point of a cache and thrashes the driver.
  if (raster.canvas == nullptr || raster.widthPx != plan.widthPx ||
      raster.heightPx != plan.heightPx)
  {
    // The host decides whether this needs real pixels now or can defer
    // them to whoever replays.
    raster.canvas = deferredHost->makeContentCanvas(
        plan.widthPx,
        plan.heightPx);
  }
  if (raster.canvas == nullptr)
  {
    return;
  }

  // The scope opens the content bracket and applies the raster transform;
  // drawContent (not drawInternal) so we never re-enter the cache hook.
  // clearColor is transparent black.
  bool opened = false;
  uint64_t revision = 0;
  {
    offscreen::CanvasContentScope scope(
        deferredHost,
        raster.canvas.get(),
        plan,
        0);
    if (Renderer* r = scope.renderer())
    {
      opened = true;
      revision = m_contentRevision;
      drawContentUntransformed(r);
    }
  }
  if (!opened)
  {
    // The host could not open an offscreen frame (an unbacked canvas, or a
    // host that cannot nest one). Nothing was drawn, so the canvas holds
    // whatever it held before -- uninitialized on the first attempt. Drop
    // it rather than end a bracket that never began: the caller's null
    // check then takes the vector path, and leaving the raster dirty means
    // a later frame retries instead of compositing this hole forever.
    raster.release();
    return;
  }

  raster.widthPx = plan.widthPx;
  raster.heightPx = plan.heightPx;
  raster.rasterScale = plan.rasterScale;
  raster.box = plan.box;
  raster.contentRevision = revision;
  raster.dirty = false;
}
#endif

void Artboard::addToRenderPath(RenderPath* path, const Mat2D& transform)
{
  for (auto drawable = m_FirstDrawable; drawable != nullptr;
       drawable = drawable->prev)
  {
    if (drawable->isHidden() || !drawable->is<Shape>())
    {
      continue;
    }
    Shape* shape = drawable->as<Shape>();
    shape->addToRenderPath(path, transform);
  }
}

void Artboard::addToRawPath(RawPath& path, const Mat2D* transform)
{
  for (auto drawable = m_FirstDrawable; drawable != nullptr;
       drawable = drawable->prev)
  {
    if (drawable->isHidden() || !drawable->is<Shape>())
    {
      continue;
    }
    Shape* shape = drawable->as<Shape>();
    shape->addToRawPath(path, transform);
  }
}

Vec2D Artboard::origin() const
{
  return m_FrameOrigin
             ? Vec2D(0.0f, 0.0f)
             : Vec2D(-layoutWidth() * originX(), -layoutHeight() * originY());
}

void Artboard::xChanged()
{
  Super::xChanged();
  markHostTransformDirty();
}

void Artboard::yChanged()
{
  Super::yChanged();
  markHostTransformDirty();
}

// Origin has no dedicated animation/change plumbing, so a live change (e.g. a
// nested artboard origin override, or a keyframed artboard origin) would leave
// the cached render path and layout stale. Invalidate the background/clip path
// (updateRenderPath reads origin) and force the update pass to re-run so the
// content is repositioned. Components dirt is what a hosting NestedArtboard
// keys off (see NestedArtboard::advanceComponent) to re-run our updatePass;
// markHostTransformDirty notifies the host that our transform moved.
void Artboard::originXChanged()
{
  // Base originXChanged is a no-op; go straight to invalidation.
  addDirt(ComponentDirt::Path | ComponentDirt::Components);
  markHostTransformDirty();
}

void Artboard::originYChanged()
{
  addDirt(ComponentDirt::Path | ComponentDirt::Components);
  markHostTransformDirty();
}

AABB Artboard::bounds() const
{
  return m_FrameOrigin ? AABB(0.0f, 0.0f, layoutWidth(), layoutHeight())
                       : AABB::fromLTWH(
                             -layoutWidth() * originX(),
                             -layoutHeight() * originY(),
                             layoutWidth(),
                             layoutHeight());
}

AABB Artboard::worldBounds() const
{
  return AABB::fromLTWH(
      NodeBase::x(),
      NodeBase::y(),
      m_layout.width(),
      m_layout.height());
}

bool Artboard::isTranslucent() const
{
  for (const auto sp : m_ShapePaints)
  {
    if (!sp->isTranslucent())
    {
      return false; // one opaque fill is sufficient to be opaque
    }
  }
  return true;
}

bool Artboard::hasAudio() const
{
  for (auto object : m_Objects)
  {
    if (object != nullptr && object->coreType() == AudioEventBase::typeKey)
    {
      return true;
    }
  }
  for (auto artboardHost : m_ArtboardHosts)
  {
    for (int i = 0; i < artboardHost->artboardCount(); i++)
    {
      auto artboard = artboardHost->artboardInstance(i);
      if (artboard != nullptr && artboard->hasAudio())
      {
        return true;
      }
    }
  }
  return false;
}

bool Artboard::isTranslucent(const LinearAnimation* anim) const
{
  // Reads the keyed objects directly, so decode a deferred body first.
  anim->ensureDecoded();
  // For now we're conservative/lazy -- if we see that any of our paints are
  // animated we assume that might make it non-opaque, so we early out
  for (const auto& obj : anim->m_KeyedObjects)
  {
    const auto ptr = this->resolve(obj->objectId());
    for (const auto sp : m_ShapePaints)
    {
      if (ptr == sp)
      {
        return true;
      }
    }
  }

  // If we get here, we have no animations, so just check our paints for
  // opacity
  return this->isTranslucent();
}

bool Artboard::isTranslucent(const LinearAnimationInstance* inst) const
{
  return this->isTranslucent(inst->animation());
}

std::string Artboard::animationNameAt(size_t index) const
{
  auto la = this->animation(index);
  return la ? la->name() : "";
}

// Helper: check if a FocusData has a parent FocusData within the artboard
// by walking up the component hierarchy
static bool hasParentFocusData(const FocusData* focusData)
{
  // FocusData's parent is a ContainerComponent (likely a Node)
  // Walk up to find if any ancestor Node has a FocusData child
  auto* current = focusData->parent();
  while (current != nullptr)
  {
    if (current->is<Node>())
    {
      auto* node = current->as<Node>();
      for (auto child : node->children())
      {
        if (child->is<FocusData>() && child != focusData)
        {
          return true;
        }
      }
    }
    current = current->parent();
  }
  return false;
}

size_t Artboard::rootFocusDataCount() const
{
  size_t count = 0;
  for (auto* object : m_Objects)
  {
    if (object != nullptr && object->is<FocusData>())
    {
      if (!hasParentFocusData(object->as<FocusData>()))
      {
        count++;
      }
    }
  }
  return count;
}

FocusData* Artboard::rootFocusDataAt(size_t index) const
{
  size_t count = 0;
  for (auto* object : m_Objects)
  {
    if (object != nullptr && object->is<FocusData>())
    {
      if (!hasParentFocusData(object->as<FocusData>()))
      {
        if (count == index)
        {
          return object->as<FocusData>();
        }
        count++;
      }
    }
  }
  return nullptr;
}

namespace
{
// Depth-first in scene (Container child) order so FocusManager child order
// (tab) matches the hierarchy, not the flat m_Objects / grouped passes.
// At most one FocusData is allowed as a direct child of a container; it is
// registered in a first pass, then child traversal skips that FocusData.
void buildFocusTreeVisit(
    FocusManager* focusManager,
    Component* component,
    rcp<FocusNode> focusNode)
{
  if (component == nullptr)
  {
    return;
  }
  if (component->is<NestedArtboard>())
  {
    auto* nestedHost = component->as<NestedArtboard>();
    // Wire the nested state machines to this manager without building: the
    // sync below builds the nested tree where it belongs. Building it at the
    // manager root here too walked every nested subtree twice, and the
    // sync's teardown unwired the grandchildren, so the next level doubled
    // again (2^k builds for an artboard under k hosts). Track whether any
    // was actually re-wired — a re-wire leaves the tree unbuilt and requires
    // the build under the scope (forceRebuild); an already-wired tree is
    // left in place.
    bool rewired = false;
    for (auto* animation : nestedHost->nestedAnimations())
    {
      if (animation->is<NestedStateMachine>())
      {
        auto* nsm = animation->as<NestedStateMachine>();
        auto* smi = nsm->stateMachineInstance();
        if (smi != nullptr && smi->focusManager() != focusManager)
        {
          smi->setExternalFocusManager(focusManager, /*buildTree=*/false);
          rewired = true;
        }
      }
    }
    // For data-bound hosts this parents the nested focus tree under the
    // host's persistent structural scope; static hosts build directly under
    // focusNode. placeScope=true: the build pass is the ordering authority —
    // the scope is re-appended at the walk's position.
    nestedHost->syncNestedFocusTree(
        focusNode,
        /*placeScope=*/true,
        /*forceRebuild=*/rewired);
  }
  else if (component->is<ArtboardComponentList>())
  {
    auto* list = component->as<ArtboardComponentList>();
    list->ensureListScopeFocusNode(focusManager, focusNode);
  }
  if (component->is<ContainerComponent>())
  {
    auto* cc = component->as<ContainerComponent>();
    FocusData* directFd = nullptr;
    for (Component* ch : cc->children())
    {
      if (ch != nullptr && ch->is<FocusData>())
      {
        directFd = ch->as<FocusData>();
        break;
      }
    }
    rcp<FocusNode> recurseWith;
    if (directFd != nullptr)
    {
      focusManager->addChild(focusNode, directFd->focusNode());
      recurseWith = directFd->focusNode();
    }
    else
    {
      recurseWith = focusNode;
    }
    for (Component* ch : cc->children())
    {
      if (ch == nullptr || ch->is<FocusData>())
      {
        continue;
      }
      buildFocusTreeVisit(focusManager, ch, recurseWith);
    }
  }
}
} // namespace

FocusManager* Artboard::ensureFocusManager()
{
  if (m_activeFocusManager != nullptr)
  {
    return m_activeFocusManager;
  }
  if (m_ownedFocusManager == nullptr)
  {
    m_ownedFocusManager = std::make_unique<FocusManager>();
  }
  m_activeFocusManager = m_ownedFocusManager.get();
  return m_activeFocusManager;
}

void Artboard::adoptFocusManager(FocusManager* manager, bool buildTree)
{
  // A null manager means "stop borrowing", which falls back to our own if we
  // have one — the same shape as clearing the old external-manager override.
  if (manager == nullptr)
  {
    manager = m_ownedFocusManager.get();
  }
  if (m_activeFocusManager == manager)
  {
    return;
  }

  if (m_activeFocusManager != nullptr)
  {
    cleanupFocusTree();
  }

  m_activeFocusManager = manager;
  m_focusTreeDeferred = manager != nullptr && !buildTree;

  if (manager != nullptr && buildTree)
  {
    buildFocusTree(manager, nullptr);
  }
}

void Artboard::buildFocusTree(
    FocusManager* focusManager,
    rcp<FocusNode> parentFocusNode)
{
  if (focusManager == nullptr)
  {
    return;
  }
#ifdef TESTING
  sm_focusTreeBuilds++;
#endif
  m_focusTreeDeferred = false;

  // Store reference to the active focus manager
  setActiveFocusManager(focusManager);

#ifdef WITH_RIVE_TOOLS
  // Store the parent focus node if provided (for later retrieval by tools)
  if (parentFocusNode != nullptr)
  {
    m_externalParentFocusNode = parentFocusNode;
  }
  // Use explicit parent if provided, otherwise fall back to external parent
  rcp<FocusNode> effectiveParent = parentFocusNode != nullptr
                                       ? parentFocusNode
                                       : m_externalParentFocusNode;
#else
  rcp<FocusNode> effectiveParent = parentFocusNode;
#endif

  if (as<ContainerComponent>() != nullptr)
  {
    buildFocusTreeVisit(focusManager, this, std::move(effectiveParent));
  }
}

void Artboard::buildFocusTree(rcp<FocusNode> parentFocusNode)
{
  if (parentFocusNode == nullptr)
  {
    return;
  }
  auto* manager = parentFocusNode->manager();
  if (manager == nullptr)
  {
    return;
  }
  buildFocusTree(manager, parentFocusNode);
}

void Artboard::cleanupFocusTree()
{
  if (m_activeFocusManager == nullptr)
  {
    return;
  }

  // Remove all FocusData's FocusNodes from the FocusManager
  for (auto* obj : m_Objects)
  {
    if (obj != nullptr && obj->is<FocusData>())
    {
      auto* fd = obj->as<FocusData>();
      auto node = fd->focusNode();
      if (node == nullptr)
      {
        // FocusNode never lazily created — nothing to remove.
        continue;
      }
      // Remove the node when it belongs to this manager. Nodes owned by
      // a DIFFERENT live manager are left untouched.
      if (node->manager() == m_activeFocusManager)
      {
        m_activeFocusManager->removeChild(node);
      }
      else if (node->manager() == nullptr && node->parent() != nullptr)
      {
        // The node's manager was nulled while it is still attached —
        // either by an ancestor removal (removeChild clears m_manager
        // across a removed subtree) or by ~FocusManager, which nulls
        // m_manager tree-wide as it dies. Detach node-side only: in the
        // second case m_activeFocusManager is already dangling (it is
        // an unowned back-pointer, see setActiveFocusManager) and
        // touching it is a use-after-free. Nothing is lost by skipping
        // markFocusableContentDirty here — if the manager is alive, the
        // ancestor removal that nulled m_manager already marked it.
        node->removeFromParent();
      }
    }
  }

  // Propagate cleanup to nested artboards that share our FocusManager
  for (auto* nestedArtboardHost : m_NestedArtboards)
  {
    auto* nestedArtboard = nestedArtboardHost->artboardInstance(0);
    if (nestedArtboard != nullptr &&
        nestedArtboard->focusManager() == m_activeFocusManager)
    {
      nestedArtboard->cleanupFocusTree();
    }
  }

  // Propagate cleanup to ArtboardComponentList items
  for (auto* componentList : m_ComponentLists)
  {
    for (size_t i = 0; i < componentList->artboardCount(); i++)
    {
      auto* nestedArtboard = componentList->artboardInstance(
          static_cast<int>(i));
      if (nestedArtboard != nullptr &&
          nestedArtboard->focusManager() == m_activeFocusManager)
      {
        nestedArtboard->cleanupFocusTree();
      }
    }
  }

  for (auto* componentList : m_ComponentLists)
  {
    componentList->removeListScopeFocusNode();
  }

  // Fall back to our own manager rather than to "no manager"
  m_activeFocusManager = m_ownedFocusManager.get();
}

#ifdef WITH_RIVE_TOOLS
void Artboard::setExternalParentFocusNode(rcp<FocusNode> node)
{
  m_externalParentFocusNode = std::move(node);
}

rcp<FocusNode> Artboard::externalParentFocusNode() const
{
  return m_externalParentFocusNode;
}

void Artboard::collapseSingle(bool value) { Component::collapse(value); }
#endif

// Builds the semantic tree for this artboard. Iterates all objects,
// registers each SemanticData's SemanticNode with the manager, then
// propagates to nested artboards. Each nested boundary hangs under the
// closest SemanticData at or above its host in this artboard, or under this
// artboard's own boundary, so a host's subtree contains everything below it.
//
// For nested artboards (those with a host), a boundary SemanticNode is
// created and inserted as the parent of all semantic nodes within this
// artboard. Boundary nodes are structural-only — skipped during
// flattening — but enable better subtree collapse/uncollapse and
// targeted bounds dirtying when the host transform changes.
void Artboard::buildSemanticTree(
    SemanticManager* semanticManager,
    rcp<SemanticNode> parentSemanticNode)
{
  if (semanticManager == nullptr)
  {
    return;
  }

  // Store reference to the active semantic manager
  setActiveSemanticManager(semanticManager);

  // For nested artboards, create a boundary node that acts as the
  // structural root of this artboard's semantic subtree.
  rcp<SemanticNode> effectiveParent = parentSemanticNode;
  if (host() != nullptr)
  {
    if (m_semanticBoundaryNode == nullptr)
    {
      // Id is assigned by the SemanticManager on addChild() below.
      m_semanticBoundaryNode = rcp<SemanticNode>(new SemanticNode());
      m_semanticBoundaryNode->isBoundaryNode(true);
      m_semanticBoundaryNode->boundaryArtboard(this);
    }
    semanticManager->addChild(parentSemanticNode, m_semanticBoundaryNode);
    // Seed the boundary as dirty so the first drainDiff() resolves its
    // bounds from the artboard rect even when semantics are enabled on
    // an already-settled scene (no subsequent WorldTransform dirt to
    // trigger this via the normal update cycle).
    markSemanticBoundaryTransformDirty();
    effectiveParent = m_semanticBoundaryNode;
  }

  // Register all SemanticData in this artboard
  for (auto* obj : m_Objects)
  {
    if (obj != nullptr && obj->is<SemanticData>())
    {
      auto* sd = obj->as<SemanticData>();
      auto* localParent = sd->findParentSemanticData();

      rcp<SemanticNode> parentNode = localParent != nullptr
                                         ? localParent->semanticNode()
                                         : effectiveParent;

      semanticManager->addChild(parentNode, sd->semanticNode());
    }
  }

  // Propagate semantic registration to nested artboards that might have been
  // created before this artboard's semanticManager was available.
  //
  // We check if the nested artboard's semanticManager is DIFFERENT from ours.
  // If it is, that means it created its own internal semanticManager when it
  // should be sharing the parent's. We rebuild its semantic tree with the
  // correct shared semanticManager.

  // Handle NestedArtboard instances
  for (auto* nestedArtboardHost : m_NestedArtboards)
  {
    auto hostParentNode = SemanticData::findClosestSemanticNode(
        nestedArtboardHost);
    if (hostParentNode == nullptr)
    {
      hostParentNode = effectiveParent;
    }

    auto* nestedArtboard = nestedArtboardHost->artboardInstance(0);
    if (nestedArtboard != nullptr &&
        nestedArtboard->semanticManager() != semanticManager)
    {
      // Clean up old semantic tree if it exists (with wrong
      // semanticManager)
      nestedArtboard->cleanupSemanticTree();
      nestedArtboard->buildSemanticTree(semanticManager, hostParentNode);
    }
  }

  // Handle ArtboardComponentList instances
  for (auto* componentList : m_ComponentLists)
  {
    auto hostParentNode = SemanticData::findClosestSemanticNode(componentList);
    if (hostParentNode == nullptr)
    {
      hostParentNode = effectiveParent;
    }

    for (size_t i = 0; i < componentList->artboardCount(); i++)
    {
      auto* nestedArtboard = componentList->artboardInstance(
          static_cast<int>(i));
      if (nestedArtboard != nullptr &&
          nestedArtboard->semanticManager() != semanticManager)
      {
        // Clean up old semantic tree if it exists (with wrong
        // semanticManager)
        nestedArtboard->cleanupSemanticTree();
        nestedArtboard->buildSemanticTree(semanticManager, hostParentNode);
      }
    }
  }
}

void Artboard::cleanupSemanticTree()
{
  if (m_activeSemanticManager == nullptr)
  {
    return;
  }

  // Propagate cleanup to nested artboards that share our SemanticManager.
  // Done FIRST so their boundary nodes are removed before we remove ours.
  for (auto* nestedArtboardHost : m_NestedArtboards)
  {
    auto* nestedArtboard = nestedArtboardHost->artboardInstance(0);
    if (nestedArtboard != nullptr &&
        nestedArtboard->semanticManager() == m_activeSemanticManager)
    {
      nestedArtboard->cleanupSemanticTree();
    }
  }

  // Propagate cleanup to ArtboardComponentList items
  for (auto* componentList : m_ComponentLists)
  {
    for (size_t i = 0; i < componentList->artboardCount(); i++)
    {
      auto* nestedArtboard = componentList->artboardInstance(
          static_cast<int>(i));
      if (nestedArtboard != nullptr &&
          nestedArtboard->semanticManager() == m_activeSemanticManager)
      {
        nestedArtboard->cleanupSemanticTree();
      }
    }
  }

  // Remove all SemanticData's SemanticNodes from the SemanticManager.
  // Use hasSemanticNode() to avoid lazy-creating a node during cleanup.
  for (auto* obj : m_Objects)
  {
    if (obj != nullptr && obj->is<SemanticData>())
    {
      auto* sd = obj->as<SemanticData>();
      if (!sd->hasSemanticNode())
      {
        continue;
      }
      auto node = sd->semanticNode();
      if (node != nullptr && node->manager() == m_activeSemanticManager)
      {
        m_activeSemanticManager->removeChild(node);
      }
    }
  }

  // Remove the boundary node for this artboard (if any).
  if (m_semanticBoundaryNode != nullptr &&
      m_semanticBoundaryNode->manager() == m_activeSemanticManager)
  {
    m_activeSemanticManager->removeChild(m_semanticBoundaryNode);
  }
  m_semanticBoundaryNode = nullptr;

  // Clear the active semantic manager reference
  m_activeSemanticManager = nullptr;
}

bool Artboard::isHostCollapsed() const
{
  auto* artboardHost = host();
  auto* component = artboardHost != nullptr ? artboardHost->hostComponent()
                                            : nullptr;
  return component != nullptr && component->isCollapsed();
}

// Called when the host collapses or uncollapses. Whether this artboard's
// semantics are shown is read when the tree is flattened (a boundary whose
// host is collapsed hides everything below it, including artboards nested
// further down), so a change only needs a re-flatten. Coming back, bounds
// are refreshed: a collapsed host does not advance this artboard.
void Artboard::syncSemanticBoundary()
{
  if (m_activeSemanticManager == nullptr || m_semanticBoundaryNode == nullptr)
  {
    return;
  }
  // An empty boundary shows nothing either way, so its host can toggle
  // without a re-flatten.
  if (!m_semanticBoundaryNode->children().empty())
  {
    m_activeSemanticManager->markDirty(SemanticDirt::Structure);
  }
  if (!isHostCollapsed())
  {
    markSemanticBoundaryTransformDirty();
  }
}

// Recursively mark all semantic nodes under the boundary as bounds-dirty.
// Called when the host transform changes so bounds are recalculated in
// root artboard space.
void Artboard::markSemanticBoundaryTransformDirty()
{
  if (m_semanticBoundaryNode == nullptr || m_activeSemanticManager == nullptr)
  {
    return;
  }
  m_activeSemanticManager->markBoundaryDirty(m_semanticBoundaryNode->id());
}

std::string Artboard::stateMachineNameAt(size_t index) const
{
  auto sm = this->stateMachine(index);
  return sm ? sm->name() : "";
}

LinearAnimation* Artboard::animation(const std::string& name) const
{
  for (auto animation : animationSource()->ownAnimations())
  {
    if (animation->name() == name)
    {
      return animation;
    }
  }
  return nullptr;
}

LinearAnimation* Artboard::animation(size_t index) const
{
  const Artboard* source = animationSource();
  const std::vector<LinearAnimation*>& animations = source->ownAnimations();
  if (index >= animations.size())
  {
    return nullptr;
  }
  return animations[index];
}

StateMachine* Artboard::stateMachine(const std::string& name) const
{
  for (auto machine : animationSource()->ownStateMachines())
  {
    if (machine->name() == name)
    {
      return machine;
    }
  }
  return nullptr;
}

StateMachine* Artboard::stateMachine(size_t index) const
{
  const Artboard* source = animationSource();
  const std::vector<StateMachine*>& stateMachines = source->ownStateMachines();
  if (index >= stateMachines.size())
  {
    return nullptr;
  }
  return stateMachines[index];
}

int Artboard::defaultStateMachineIndex() const
{
  int index = defaultStateMachineId();
  if ((size_t)index >= animationSource()->ownStateMachines().size())
  {
    index = -1;
  }
  return index;
}

NestedArtboard* Artboard::nestedArtboard(const std::string& name) const
{
  for (auto nested : m_NestedArtboards)
  {
    if (nested->name() == name)
    {
      // Asked for by name, so the caller reaches into what it mounts: a
      // deferred host mounts now, collapsed or not.
      nested->mountDeferred();
      return nested;
    }
  }
  return nullptr;
}

NestedArtboard* Artboard::nestedArtboardAtPath(const std::string& path) const
{
  // name parameter can be a name or a path to recursively find a nested
  // artboard
  std::string delimiter = "/";
  size_t firstDelim = path.find(delimiter);
  std::string artboardName = firstDelim == std::string::npos
                                 ? path
                                 : path.substr(0, firstDelim);
  std::string restOfPath = firstDelim == std::string::npos
                               ? ""
                               : path.substr(firstDelim + 1, path.size());

  // Find the nested artboard at this level
  if (!artboardName.empty())
  {
    auto nested = nestedArtboard(artboardName);
    if (nested != nullptr)
    {
      if (restOfPath.empty())
      {
        return nested;
      }
      else
      {
        auto artboard = nested->artboardInstance();
        return artboard->nestedArtboardAtPath(restOfPath);
      }
    }
  }
  return nullptr;
}

// std::unique_ptr<ArtboardInstance> Artboard::instance() const
// {
//     std::unique_ptr<ArtboardInstance> artboardClone(new ArtboardInstance);
//     artboardClone->copy(*this);

//     artboardClone->m_Factory = m_Factory;
//     artboardClone->m_FrameOrigin = m_FrameOrigin;
//     artboardClone->m_IsInstance = true;

//     std::vector<Core*>& cloneObjects = artboardClone->m_Objects;
//     cloneObjects.push_back(artboardClone.get());

//     if (!m_Objects.empty())
//     {
//         // Skip first object (artboard).
//         auto itr = m_Objects.begin();
//         while (++itr != m_Objects.end())
//         {
//             auto object = *itr;
//             cloneObjects.push_back(object == nullptr ? nullptr :
//             object->clone());
//         }
//     }

//     for (auto animation : m_Animations)
//     {
//         artboardClone->m_Animations.push_back(animation);
//     }
//     for (auto stateMachine : m_StateMachines)
//     {
//         artboardClone->m_StateMachines.push_back(stateMachine);
//     }

//     if (artboardClone->initialize() != StatusCode::Ok)
//     {
//         artboardClone = nullptr;
//     }

//     assert(artboardClone->isInstance());
//     return artboardClone;
// }

void Artboard::frameOrigin(bool value)
{
  if (value == m_FrameOrigin)
  {
    return;
  }
  m_FrameOrigin = value;
  addDirt(ComponentDirt::Path);
}

StatusCode Artboard::import(ImportStack& importStack)
{
  auto backboardImporter = importStack.latest<BackboardImporter>(
      Backboard::typeKey);
  if (backboardImporter == nullptr)
  {
    return StatusCode::MissingObject;
  }

  StatusCode result = Super::import(importStack);
  if (result == StatusCode::Ok)
  {
    backboardImporter->addArtboard(this);
  }
  else
  {
    backboardImporter->addMissingArtboard();
  }
  return result;
}

void Artboard::buildDataContext(rcp<DataContext> value) {}

void Artboard::internalDataContext(rcp<DataContext> value)
{
  // Set the context before recursing into the artboard hosts; they read it
  // back off this artboard while they bind. The binds are walked after.
  dataBindContext(value);
  syncInstanceValueBinds();
  for (auto artboardHost : m_ArtboardHosts)
  {
    auto hostValue = value->getViewModelInstance(artboardHost->dataBindPath());
    if (hostValue != nullptr && hostValue->is<ViewModelInstance>())
    {
      artboardHost->bindViewModelInstance(hostValue, value);
    }
    else
    {
      artboardHost->internalDataContext(value);
    }
  }
  bindDataBindsFromContext();
  sortDataBinds();
  for (auto consumer : m_hostDataContextConsumers)
  {
    consumer->hostDataContext(value);
  }
  for (auto* scriptedObject : m_ScriptedObjects)
  {
    scriptedObject->dataContext(value);
  }
  initScriptedObjects();
  if (m_scriptedInterpolators != nullptr)
  {
    for (auto& pair : m_scriptedInterpolators->bySource)
    {
      pair.second->dataContext(value);
    }
  }
}

void Artboard::rebind() { internalDataContext(dataBindContext()); }

void Artboard::relinkDataContext()
{
  wakeIfQuietRow();
  if (dataBindContext() == nullptr)
  {
    return;
  }
  for (auto artboardHost : m_ArtboardHosts)
  {
    rcp<ViewModelInstance> value = dataBindContext()->getViewModelInstance(
        artboardHost->dataBindPath());
    if (value == nullptr)
    {
      value = dataBindContext()->mainViewModelInstance();
    }
    artboardHost->relinkDataContext(value);
  }
  for (auto consumer : m_hostDataContextConsumers)
  {
    consumer->relinkHostDataContext();
  }
}

void Artboard::rebuildDataBind(DataBind* dataBind)
{
  if (dataBind->is<DataBindContext>())
  {
    dataBind->as<DataBindContext>()->bindFromContext(dataBindContext().get());
  }
};

void Artboard::unbind()
{
  clearDataContext();
  unbindDataBinds();
  for (auto artboardHost : m_ArtboardHosts)
  {
    artboardHost->unbind();
  }
}

void Artboard::clearDataContext()
{
  if (dataBindContext() != nullptr)
  {
    dataBindContext()->removeDependentContainer(this);
    dataBindContext(nullptr);
    syncInstanceValueBinds();
  }
  for (auto artboardHost : m_ArtboardHosts)
  {
    artboardHost->clearDataContext();
  }
  for (auto consumer : m_hostDataContextConsumers)
  {
    consumer->hostDataContext(nullptr);
  }
  for (auto* scriptedObject : m_ScriptedObjects)
  {
    scriptedObject->resetLuaInit();
  }
  if (m_scriptedInterpolators != nullptr)
  {
    for (auto& pair : m_scriptedInterpolators->bySource)
    {
      if (auto* clone = pair.second->get())
      {
        clone->resetLuaInit();
      }
    }
  }
}

float Artboard::volume() const { return m_volume; }
void Artboard::volume(float value)
{
  m_volume = value;
  for (auto artboardHost : m_ArtboardHosts)
  {
    for (int i = 0; i < artboardHost->artboardCount(); i++)
    {
      auto artboard = artboardHost->artboardInstance(i);
      if (artboard != nullptr)
      {
        artboard->volume(value);
      }
    }
  }
}

float Artboard::displayScale() const
{
  const Artboard* parent = parentArtboard();
  return parent != nullptr ? parent->displayScale() : m_displayScale;
}

void Artboard::displayScale(float value)
{
  if (value == m_displayScale)
  {
    return;
  }
  m_displayScale = value;
  // A hosted artboard shows at its host's.
  if (parentArtboard() == nullptr)
  {
    // Fixed rasters are sized by it.
    m_didChange = true;
    displayScaleChanged();
  }
}

void Artboard::displayScaleChanged()
{
  // A raster of this may hold a fixed raster, which the scale sizes.
  ++m_contentRevision;
  for (auto* scriptedObject : m_ScriptedObjects)
  {
    scriptedObject->displayScaleChanged();
  }
  for (auto artboardHost : m_ArtboardHosts)
  {
    // A resize callback can change what the host shows.
    for (size_t i = 0; i < artboardHost->artboardCount(); i++)
    {
      auto artboard = artboardHost->artboardInstance((int)i);
      if (artboard != nullptr)
      {
        artboard->displayScaleChanged();
      }
    }
  }
}

void Artboard::hostOpacity(float value)
{
  if (m_hostOpacity == value)
  {
    return;
  }
  m_hostOpacity = value;
  // Re-propagate opacity to our contents. The property itself is untouched,
  // so we dirty render opacity directly rather than through opacity(...).
  addDirt(ComponentDirt::RenderOpacity, true);
}

void Artboard::hostDrawingPass(int8_t value)
{
  if (m_hostDrawingPass == value)
  {
    return;
  }
  m_hostDrawingPass = value;
  if (value != 0)
  {
    drawing_pass::markUsed();
  }
  // Re-resolves our contents, which inherit it.
  addDirt(ComponentDirt::DrawingPass, true);
}

void Artboard::scopesDrawingPassesChanged()
{
  // The host re-forwards the pass this inherits.
  Component* host = m_host != nullptr ? m_host->hostComponent() : nullptr;
  if (host != nullptr)
  {
    host->addDirt(ComponentDirt::DrawingPass);
  }
  markDrawingPassesDirty();
}

void Artboard::markDrawingPassesDirty()
{
  // Until a pass is used nothing has read a set, and every set starts dirty.
  if (!drawing_pass::used())
  {
    return;
  }
  // All the way up rather than stopping at a dirty one: an artboard moved to
  // a new host can be dirty under a host that is not. Past a scope too: what
  // it draws in still changes when it gains or loses what it hosts.
  for (Artboard* artboard = this; artboard != nullptr;)
  {
    artboard->m_drawingPassesDirty = true;
    ArtboardHost* host = artboard->m_host;
    Component* component = host != nullptr ? host->hostComponent() : nullptr;
    artboard = component != nullptr ? component->artboard() : nullptr;
  }
}

uint32_t Artboard::contentDrawingPasses()
{
  // Everything resolves to pass 0 until something doesn't. Left uncached:
  // nothing marks a set dirty before then.
  if (!drawing_pass::used())
  {
    return drawing_pass::bit(0);
  }
  if (!m_drawingPassesDirty)
  {
    return m_drawingPasses;
  }
  m_drawingPassesDirty = false;
  uint32_t passes = m_ShapePaints.empty()
                        ? 0
                        : drawing_pass::bit(resolvedDrawingPass());
  passes |= rangeDrawingPasses(m_FirstDrawable, nullptr);
  m_drawingPasses = passes;
#ifdef RIVE_CANVAS
  if (m_BitmapCache != nullptr)
  {
    m_BitmapCache->keepPassRasters(passes);
  }
#endif
  return passes;
}

void Artboard::dataContext(rcp<DataContext> value)
{
  internalDataContext(value);
}

rcp<const File> Artboard::artboardFile() const { return nullptr; }

void Artboard::bindViewModelInstance(rcp<ViewModelInstance> viewModelInstance)
{
  bindViewModelInstance(viewModelInstance, nullptr);
}

void Artboard::bindViewModelInstance(
    rcp<ViewModelInstance> viewModelInstance,
    rcp<DataContext> parent)
{
  if (viewModelInstance == nullptr)
  {
    unbind();
    return;
  }
  setViewModelInstance(std::move(viewModelInstance));
  if (parent != nullptr && dataBindContext() != nullptr)
  {
    dataBindContext()->parent(parent);
  }
  bind();
}

void Artboard::setViewModelInstance(rcp<ViewModelInstance> viewModelInstance)
{
  if (viewModelInstance == nullptr)
  {
    return;
  }
  if (dataBindContext() == nullptr)
  {
    dataBindContext(make_rcp<DataContext>(viewModelInstance));
    dataBindContext()->addDependentContainer(this);
    return;
  }
  // The data context re-points every attached container (this artboard and
  // any state machines sharing the context) off the old main and onto the new
  // one.
  dataBindContext()->setMainViewModelInstance(viewModelInstance);
}

void Artboard::bindViewModelInstances(
    std::vector<rcp<ViewModelInstance>> viewModelInstances,
    rcp<DataContext> parent)
{
  if (viewModelInstances.empty())
  {
    unbind();
    return;
  }
  clearDataContext();
  auto dataContext = make_rcp<DataContext>(std::move(viewModelInstances));
  dataContext->addDependentContainer(this);
  dataContext->parent(parent);
  internalDataContext(dataContext);
}

void Artboard::bind()
{
  if (dataBindContext() != nullptr)
  {
    internalDataContext(dataBindContext());
  }
}

rcp<ViewModelInstance> Artboard::globalViewModelInstance(
    const std::string& name)
{
  // Pure read: returns the instance in the named slot only if one has been
  // set/bound; never creates.
  if (dataBindContext() == nullptr)
  {
    return nullptr;
  }
  auto f = artboardFile();
  if (f == nullptr)
  {
    return nullptr;
  }
  return dataBindContext()->instanceForSlot(f->viewModelId(name));
}

bool Artboard::setGlobalViewModelInstance(
    const std::string& name,
    rcp<ViewModelInstance> viewModelInstance)
{
  // A null instance is allowed: it empties the named slot below.
  auto f = artboardFile();
  if (f == nullptr)
  {
    return false;
  }
  // The slot is addressed by the named view model (its file index), not by
  // the instance's own view model — so an override instance of a different
  // view model can be placed on the slot.
  uint32_t slotKey = f->viewModelId(name);
  if (slotKey >= f->viewModelCount())
  {
    return false;
  }
  // Only global view models get a slot; a non-global name is not a valid
  // global slot and must not be slotted.
  auto slotViewModel = f->viewModel(slotKey);
  if (slotViewModel == nullptr ||
      static_cast<ViewModelType>(slotViewModel->viewModelType()) !=
          ViewModelType::global)
  {
    return false;
  }
  if (dataBindContext() == nullptr)
  {
    // Nothing to clear when there is no context yet; only create one when
    // actually placing an instance.
    if (viewModelInstance == nullptr)
    {
      return true;
    }
    dataBindContext(make_rcp<DataContext>(rcp<ViewModelInstance>(nullptr)));
    dataBindContext()->addDependentContainer(this);
  }
  // The data context re-points every attached container off any previous
  // instance occupying this slot and onto the new one (or empties the slot
  // when the instance is null).
  dataBindContext()->setViewModelInstanceForSlot(slotKey, viewModelInstance);
  return true;
}

bool Artboard::isAncestor(const Artboard* artboard)
{
  if (artboard != nullptr && m_artboardSource == artboard->artboardSource())
  {
    return true;
  }
  if (parentArtboard() != nullptr)
  {
    return parentArtboard()->isAncestor(artboard);
  }
#ifdef WITH_RIVE_TOOLS
  // Editor artboards don't have a host, so we expose a function that calls
  // the host in dart.
  if (m_isAncestorCallback != nullptr)
  {
    // Dart can't return booleans to cpp, so we use a uint_8 instead
    auto isAncestor = m_isAncestorCallback(
        callbackUserData,
        artboard->artboardId());
    if (isAncestor == 1)
    {
      return true;
    }
  }
#endif
  return false;
}

void Artboard::changed()
{
  ++m_contentRevision;
  // Counted on every call: a change can land after m_didChange is already
  // set and still has to reach state machines holding a pose. Those may sit
  // on a quiet list row, which has to advance to hear it: changed() raises
  // no component dirt (SolidColor uses it for exactly that), so wake the row
  // here as onComponentDirty does.
  m_changeSerial++;
  wakeIfQuietRow();
  if (!m_didChange)
  {
    m_didChange = true;
    if (parentArtboard())
    {
      parentArtboard()->changed();
    }
  }
}

////////// ArtboardInstance

#include "rive/animation/linear_animation_instance.hpp"
#include "rive/animation/state_machine_instance.hpp"

ArtboardInstance::ArtboardInstance() {}

ArtboardInstance::~ArtboardInstance() {}

void ArtboardInstance::file(rcp<const File> file)
{
  m_vendingFile = std::move(file);
}

rcp<const File> ArtboardInstance::file() const { return m_vendingFile; }

rcp<const File> ArtboardInstance::artboardFile() const { return m_vendingFile; }

std::unique_ptr<LinearAnimationInstance> ArtboardInstance::animationAt(
    size_t index)
{
  auto la = this->animation(index);
  return la ? std::make_unique<LinearAnimationInstance>(la, this) : nullptr;
}

std::unique_ptr<LinearAnimationInstance> ArtboardInstance::animationNamed(
    const std::string& name)
{
  auto la = this->animation(name);
  return la ? std::make_unique<LinearAnimationInstance>(la, this) : nullptr;
}

std::unique_ptr<StateMachineInstance> ArtboardInstance::stateMachineAt(
    size_t index)
{
  auto sm = this->stateMachine(index);
  if (sm == nullptr)
  {
    return nullptr;
  }
  auto smInstance = std::make_unique<StateMachineInstance>(sm, this);
  if (auto dc = dataContext())
  {
    smInstance->inheritDataContext(dc);
  }
  return smInstance;
}

std::unique_ptr<StateMachineInstance> ArtboardInstance::stateMachineNamed(
    const std::string& name)
{
  auto sm = this->stateMachine(name);
  if (sm == nullptr)
  {
    return nullptr;
  }
  auto smInstance = std::make_unique<StateMachineInstance>(sm, this);
  if (auto dc = dataContext())
  {
    smInstance->inheritDataContext(dc);
  }
  return smInstance;
}

std::unique_ptr<StateMachineInstance> ArtboardInstance::defaultStateMachine()
{
  const int index = this->defaultStateMachineIndex();
  return index >= 0 ? this->stateMachineAt(index) : nullptr;
}

std::unique_ptr<Scene> ArtboardInstance::defaultScene()
{
  std::unique_ptr<Scene> scene = this->defaultStateMachine();
  if (!scene)
  {
    scene = this->stateMachineAt(0);
  }
  if (!scene)
  {
    scene = this->animationAt(0);
  }
  return scene;
}

SMIInput* ArtboardInstance::input(
    const std::string& name,
    const std::string& path)
{
  return getNamedInput<SMIInput>(name, path);
}

template <typename InstType>
InstType* ArtboardInstance::getNamedInput(
    const std::string& name,
    const std::string& path)
{
  if (!path.empty())
  {
    auto nestedArtboard = nestedArtboardAtPath(path);
    if (nestedArtboard != nullptr)
    {
      auto input = nestedArtboard->input(name);
      if (input != nullptr && input->input() != nullptr)
      {
        return static_cast<InstType*>(input->input());
      }
    }
  }
  return nullptr;
}

SMIBool* ArtboardInstance::getBool(
    const std::string& name,
    const std::string& path)
{
  return getNamedInput<SMIBool>(name, path);
}

SMINumber* ArtboardInstance::getNumber(
    const std::string& name,
    const std::string& path)
{
  return getNamedInput<SMINumber>(name, path);
}
SMITrigger* ArtboardInstance::getTrigger(
    const std::string& name,
    const std::string& path)
{
  return getNamedInput<SMITrigger>(name, path);
}

TextValueRun* ArtboardInstance::getTextRun(
    const std::string& name,
    const std::string& path)
{
  if (path.empty())
  {
    return nullptr;
  }

  auto nestedArtboard = nestedArtboardAtPath(path);
  if (nestedArtboard == nullptr)
  {
    return nullptr;
  }

  auto artboardInstance = nestedArtboard->artboardInstance();
  if (artboardInstance == nullptr)
  {
    return nullptr;
  }

  return artboardInstance->find<TextValueRun>(name);
}

#ifdef EXTERNAL_RIVE_AUDIO_ENGINE
rcp<AudioEngine> Artboard::audioEngine() const { return m_audioEngine; }
void Artboard::audioEngine(rcp<AudioEngine> audioEngine)
{
  m_audioEngine = audioEngine;
  for (auto artboardHost : m_ArtboardHosts)
  {
    for (int i = 0; i < artboardHost->artboardCount(); i++)
    {
      auto artboard = artboardHost->artboardInstance(i);
      if (artboard != nullptr)
      {
        artboard->audioEngine(audioEngine);
      }
    }
  }
}
#endif

#ifdef WITH_RIVE_EDITOR
void Artboard::editorPrepareForDestruction()
{
  if (m_ownedFocusManager != nullptr &&
      m_activeFocusManager == m_ownedFocusManager.get())
  {
#ifdef WITH_RIVE_TOOLS
    m_ownedFocusManager->setFocusChangedCallback(nullptr);
    m_ownedFocusManager->setScrollIntoViewCallback(nullptr);
#endif
  }
  cleanupFocusTree();
  cleanupSemanticTree();
  m_scriptedInterpolators.reset();
  unbind();
  clearEditorDataBinds();
  m_ArtboardHosts.clear();
  const std::vector<ScriptedObject*> scripted(
      m_ScriptedObjects.begin(),
      m_ScriptedObjects.end());
  for (auto* object : scripted)
  {
    if (Component* component = object->component())
    {
      component->setArtboardForEditor(nullptr);
    }
  }
  m_ScriptedObjects.clear();
  m_NestedArtboards.clear();
  m_ComponentLists.clear();
  // These lists borrow arena objects, unlike importer-populated lists.
  auto discardArenaEntries = [](auto& entries) {
    entries.erase(
        std::remove_if(
            entries.begin(),
            entries.end(),
            [](auto* c) {
              return c != nullptr && c->editorArena() != nullptr;
            }),
        entries.end());
  };
  discardArenaEntries(m_Objects);
  if (ArtboardSourceState* state = m_sourceState.get())
  {
    discardArenaEntries(state->animations);
    discardArenaEntries(state->stateMachines);
    discardArenaEntries(state->invalidObjects);
  }
  clearDrawables();
  m_FirstDrawable = nullptr;
  m_clippingShapes.clear();
  m_layerMasks.clear();
  m_DrawTargets.clear();
  m_Joysticks.clear();
  m_advancingComponents.clear();
  leaveDirtyLayouts();
  m_host = nullptr;
  m_DependencyOrder.clear();
  m_editorResolver = nullptr;
  Component::editorPrepareForDestruction();
}

#endif
