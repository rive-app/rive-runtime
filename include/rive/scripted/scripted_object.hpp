#ifndef _RIVE_SCRIPTED_OBJECT_HPP_
#define _RIVE_SCRIPTED_OBJECT_HPP_
#include "rive/assets/file_asset_referencer.hpp"
#include "rive/assets/script_asset.hpp"
#include "rive/custom_property.hpp"
#include "rive/custom_property_container.hpp"
#include "rive/pointer_lock.hpp"
#include "rive/refcnt.hpp"
#include "rive/generated/assets/script_asset_base.hpp"
#ifdef WITH_RIVE_SCRIPTING
#include "rive/scripted/script_backend.hpp"
#include "rive/scripted/scripted_read_tracker.hpp"
#endif
#include <algorithm>
#include <vector>

namespace rive
{
class Artboard;
class Component;
class DataContext;
class ViewModelInstanceValue;
class DataBindContainer;
class ScriptedProperty;
class ScriptedContext;
class TransformComponent;
#ifdef WITH_RIVE_TOOLS
class WasmNodeSource;
#endif

class ScriptedObject : public FileAssetReferencer,
                       public CustomPropertyContainer,
                       public OptionalScriptedMethods
{
protected:
  int m_self = 0;
  int m_context = 0;
  ScriptedContext* m_contextPtr = nullptr;
  virtual void disposeScriptInputs();

public:
  /// The display scale its artboard or backend shows at changed; layouts
  /// re-run their resize callback so scripts see the new scale.
  virtual void displayScaleChanged() {}
  /// The display scale reported where its artboard shows, 0 with none.
  float artboardDisplayScale() const;
  /// A promise this object's backend made settled from async work (see
  /// ScriptBackend::asyncWorkDelivered). Its continuation may have changed
  /// script state without raising any dirt, so an object that only runs on
  /// change (an idle advance, a cached conversion) runs again. Objects the
  /// runtime calls whenever their owner runs need nothing.
  virtual void asyncWorkDelivered() {}

protected:
#ifdef WITH_RIVE_SCRIPTING
  // Non-owning. The backend tracks every ScriptedObject that points at it
  // (via registerScriptedObject in ensureScriptInitialized) and nulls these
  // out at teardown. Holding it owned would create a cycle:
  // ScriptingVM → lua_State → ScriptedArtboard userdata →
  // ScriptReffedArtboard → inner ArtboardInstance → ScriptedObject →
  // rcp<ScriptingVM>.
  ScriptBackend* m_vm = nullptr;
  friend class ScriptBackend;
  friend class ScriptingVM;
  friend class WasmScriptingVM;
#endif
  bool inUpdatePhase() const { return m_inUpdatePhase; }
  void setInUpdatePhase(bool value) { m_inUpdatePhase = value; }

private:
  rcp<DataContext> m_dataContext = nullptr;
  std::vector<ScriptedProperty*> m_trackedScriptedProperties;
  bool m_inUpdatePhase = false;
#ifdef WITH_RIVE_SCRIPTING
  bool m_userLuaInitDone = false;
  // Whether the running update or advance wrote something after reading it;
  // see wroteAfterRead.
  bool m_readsWentStale = false;
  // Every input has been pushed into this instance once; a later hydrate
  // (a new data context) pushes only what reads from one.
  bool m_inputsHydrated = false;
  // A Vector input changed since flushPendingInputs last ran.
  bool m_vectorsPending = false;
  bool tryUserInit();
  // The object whose update or advance is running on this thread and
  // noting what it reads, null when none is; see trackRead.
  static thread_local ScriptedObject* s_reader;
  // What the running update or advance read, kept between runs for the
  // capacity.
  std::vector<ScriptedRead> m_reads;
  // The artboard tracking them.
  Artboard* m_readsArtboard = nullptr;
  // The artboard whose components its reads are tracked on, null when it
  // tracks none.
  Artboard* readsArtboard();
  void trackReads(Artboard* artboard, ScriptedReadPhase phase, uint64_t serial);
  void untrackReads();
#endif
  void disposeScriptedContext();
  void disposeTrackedProperties();

public:
  virtual ~ScriptedObject() { scriptDispose(); }
  ScriptAsset* scriptAsset() const;
  void setArtboardInput(std::string name, Artboard* artboard);
  /// The file that vended [artboard], an instance, when it is not this
  /// object's script's file. A script's copy of an Artboard input shares
  /// that file's state machines and listeners, so the copy holds it: the
  /// host may let go of the file while the script still holds the copy.
  /// Null for the script's own file, which owns the script's VM and so
  /// outlives the copy already; holding it from there would keep both
  /// alive for good.
  rcp<const File> foreignArtboardFile(const Artboard* artboard) const;
  void setBooleanInput(std::string name, bool value);
  void setIntegerInput(std::string name, int value);
  void setNumberInput(std::string name, float value);
  void setStringInput(std::string name, std::string value);
  void setBytesInput(std::string name, Span<const uint8_t> bytes);
  void setVectorInput(std::string name, float x, float y, float z);
  /// A Vector input's component changed: the input pushes once, before the
  /// script next runs, rather than once per component.
  void vectorInputChanged();
  /// Pushes the Vector inputs that changed since they last did. The backend
  /// calls it as any call into the script for this object starts.
  void flushPendingInputs();
  void setViewModelInput(std::string name, ViewModelInstanceValue* value);
  /// id is a ScriptInputComponent's NodeRef id: its target's index in this
  /// object's artboard plus one, 0 for none.
  void setNodeRefInput(std::string name, uint32_t id);
  /// The node a NodeRef id names in this object's artboard, null when the
  /// object is no component, the id names nothing, or the target is no
  /// transform.
  TransformComponent* nodeRefTarget(uint32_t id) const;
  void trigger(std::string name);
  /// Runs the script's advance and update. On an object that tracksReads(),
  /// what they read from its own artboard, through trackRead, runs them
  /// again when that changes (see ScriptedReadTracker).
  bool scriptAdvance(float elapsedSeconds);
  void scriptUpdate();
  /// Whether its update and advance are run again when what they read
  /// changes; the objects whose update and advance are the script's own.
  virtual bool tracksReads() { return false; }
  /// What its last advance read changed. It runs again on the next frame,
  /// and draws after it whatever it returns, as the script cannot tell that
  /// advance from one it asked for.
  virtual void readsWokeAdvance() {}
#ifdef WITH_RIVE_SCRIPTING
  /// Notes that the update or advance running now read `component`, which
  /// goes stale with `dirt`. It counts for the object running, whichever
  /// object's node it read through, as a script can keep a node another
  /// one handed it. Reads in draw are not tracked: it runs every frame the
  /// artboard draws, after the update pass, so it reads current values.
  static void trackRead(Component* component, ComponentDirt dirt);
  /// Notes that a script wrote `component` in a way that raises no dirt,
  /// as a world transform write does. Returns whether the update or advance
  /// running had already read it, going stale with `dirt`: the write left
  /// that read stale, so it stays due once it finishes rather than taking
  /// the write as seen.
  static bool wroteAfterRead(Component* component, ComponentDirt dirt);
#endif
  void reinit();
#ifdef WITH_RIVE_SCRIPTING
  bool userLuaInitDone() { return m_userLuaInitDone; }
  void resetLuaInit()
  {
    m_userLuaInitDone = false;
    m_inputsHydrated = false;
  }
  /// Lets go of the script's instance, keeping its inputs: the next init
  /// makes a new one, as it would for a new object. A list row handed to
  /// another item starts its scripts over this way.
  void restartScript();
#else
  bool userLuaInitDone() { return true; }
  void resetLuaInit() {}
  void restartScript() {}
#endif
  virtual void markNeedsUpdate();
  virtual rcp<DataContext> dataContext() { return m_dataContext; }
  void dataContext(rcp<DataContext> value) { m_dataContext = value; }
#ifdef WITH_RIVE_SCRIPTING
  /// Run the generator into m_self once per backend; does not push inputs
  /// or call init(); use hydrateScriptInputs() after data bind.
  bool ensureScriptInitialized(ScriptBackend* vm, int generatorRef);
  /// Resolve inputs from DataContext and push into the script; runs init()
  /// once after first successful hydration when implemented.
  bool hydrateScriptInputs();
  ScriptBackend* backend() const { return m_vm; }
#else
  bool hydrateScriptInputs() { return true; }
#endif
  void scriptDispose();
  /// Shares the pointer lock it asked for with its backend. False when the
  /// backend keeps another.
  bool holdPointerLock(rcp<PointerLock> lock);
  /// The host answered its pointer lock ask, or took the lock back.
  void pointerLockChanged(bool locked);
  /// See Artboard::xrDraw and Artboard::xrSessionChanged.
  void xrDraw();
  void xrSessionChanged();
  virtual bool addScriptedDirt(ComponentDirt value, bool recurse = false) = 0;
  void setAsset(rcp<FileAsset> asset) override;
  static ScriptedObject* from(Core* object);
  virtual ScriptProtocol scriptProtocol() = 0;
  int self() { return m_self; }
  virtual Component* component() = 0;
#ifdef WITH_RIVE_TOOLS
  /// The nodes of an object whose artboard is not a runtime one, like the
  /// editor's Dart stage, where component() is null: a source, and its ids
  /// for the object's artboard and for the object, 0 when it is not a node.
  struct StageNodes
  {
    WasmNodeSource* source = nullptr;
    uint32_t artboard = 0;
    uint32_t self = 0;
  };
  virtual StageNodes stageNodes() { return {}; }
#endif
  virtual ScriptedObject* cloneScriptedObject(DataBindContainer*) const
  {
    return nullptr;
  }
  void cloneProperties(CustomPropertyContainer*, DataBindContainer*) const;
  // Defined with ScriptedProperty (Luau backend only).
  void addTrackedScriptedProperty(ScriptedProperty* property);
  void removeTrackedScriptedProperty(ScriptedProperty* property);
  const std::vector<ScriptedProperty*>& trackedScriptedProperties() const
  {
    return m_trackedScriptedProperties;
  }
  virtual bool addDataBindFromScriptedObject(DataBind*) { return false; }
#ifdef WITH_RIVE_SCRIPTING
  /// Called after hydrateScriptInputs() succeeds;
  virtual void didHydrateScriptInputs() {}
  // A reinit replaced script state, like a VM swap on editor pause; hosts
  // re-record content the old state produced.
  virtual void didReinit() {}
#endif
};

#ifdef WITH_RIVE_SCRIPTING
/// Whether what a script was lent is still there. The script cannot own the
/// artboard a scripted object lives in, nor the artboards of a transition's
/// children, so the nodes and views it is lent of them hold one of these
/// instead, and whoever lent them ends it as they go away.
class ScriptedObjectLease : public RefCnt<ScriptedObjectLease>
{
public:
  /// owner, when there is one, is the scripted object the lease is for.
  explicit ScriptedObjectLease(ScriptedObject* owner = nullptr) : m_owner(owner)
  {}
  bool alive() const { return m_alive; }
  void end()
  {
    m_owner = nullptr;
    m_alive = false;
  }
  /// The scripted object, null once the lease has ended or when it has
  /// none.
  ScriptedObject* owner() const { return m_owner; }
  /// Notes a read for the update or advance running, while the lease is
  /// alive (see ScriptedObject::trackRead).
  void trackRead(Component* component, ComponentDirt dirt)
  {
    // The lease only vouches that the component is still there; the read
    // counts for whichever script is running.
    if (m_alive)
    {
      ScriptedObject::trackRead(component, dirt);
    }
  }

private:
  ScriptedObject* m_owner;
  bool m_alive = true;
};
#endif
} // namespace rive

#endif