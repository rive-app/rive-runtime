#ifndef _RIVE_WASM_SCRIPTING_VM_HPP_
#define _RIVE_WASM_SCRIPTING_VM_HPP_

#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/async/threading.hpp"
#include "rive/refcnt.hpp"
#include "rive/scripted/script_backend.hpp"
#include "rive/scripted/artboard_lane.hpp"
#include "rive/span.hpp"
#include "rive/viewmodel/write_attribution.hpp"
#include "rive/wasm/wasm_lane_layout_gen.hpp"
#include "rive/wasm/wasm_lane_policy.hpp"
#include "rive/wasm/wasm_signal_wait.hpp"

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rive
{
namespace ore
{
class DeviceLoss;
}
class WasmJobs;
class WasmParallel;
class WasmWorkers;
class WasmProcessors;
class WasmLane;
class WasmAudioDecode;
struct HostAudioStream;
class AudioSource;
struct VMPollList;
struct FfiVmBridge;
struct FfiGrantSnapshot;
class SharedRegion;

/// Executes a .riv's self contained wasm script module (runtime + bindings +
/// compiled scripts) under WAMR. One instance per file instance. Implements
/// the ScriptBackend seam over the module's host_obj_* exports, whose bodies
/// mirror the Luau backend.
class ArtboardInstance;
class Factory;
class File;
class RenderPaint;
class RenderPath;
class Renderer;
class TransformComponent;
class ViewModel;
class WorkTask;
class WasmScriptingVM;
struct PathEffectPaintWire;
namespace scriptnet
{
struct HttpResponse;
struct NetError;
class Socket;
class Datagram;
enum class DatagramSent : uint8_t;
} // namespace scriptnet

/// A debugger's view of a module baked with rasc's line probes. Everything
/// arrives on the module's thread: the probes from inside the module, the
/// call brackets around each host call into it, and a stopped probe may
/// block until the debugger resumes.
class WasmDebugHooks
{
public:
  virtual ~WasmDebugHooks() = default;
  virtual void onEnter(
      WasmScriptingVM& vm,
      uint32_t function,
      uint32_t line) = 0;
  /// True when execution stopped here, so the module re-arms its budget.
  virtual bool onLine(WasmScriptingVM& vm, uint32_t line) = 0;
  virtual void onLeave(WasmScriptingVM& vm) = 0;
  virtual void onCallBegin(WasmScriptingVM& vm) = 0;
  /// trap names the exception of a call that died, null for a normal
  /// return; frames the probes left open are the debugger's to drop.
  virtual void onCallEnd(WasmScriptingVM& vm, const char* trap) = 0;
  /// The VM is going away.
  virtual void onDetach(WasmScriptingVM& vm) = 0;
};

#ifdef WITH_RIVE_TOOLS
/// The objects behind node handles for a host whose shapes are not runtime
/// TransformComponents, like the editor's Dart stage. Ids are the source's
/// own, 0 is none. A path effect's source holds for the one update that lent
/// the shape; a scripted object's (ScriptedObject::stageNodes) for as long as
/// the object.
class WasmNodeSource
{
public:
  virtual ~WasmNodeSource() = default;
  /// x, y, rotation, scaleX, scaleY.
  virtual void transform(uint32_t node, float out[5]) = 0;
  /// An ArtboardWire node field.
  virtual void set(uint32_t node, uint32_t field, float v0, float v1) = 0;
  virtual void worldTransform(uint32_t node, float out[6]) = 0;
  virtual void setWorldTransform(uint32_t node, const float values[6]) = 0;
  /// Sets the local transform that puts the node at world.
  virtual void decompose(uint32_t node, const float world[6]) = 0;
  /// False when the node is not a path.
  virtual bool path(uint32_t node, RawPath& out) = 0;
  /// 0 when the parent is not a node.
  virtual uint32_t parent(uint32_t node) = 0;
  /// The children that are nodes, in order.
  virtual void children(uint32_t node, std::vector<uint32_t>& out) = 0;
  /// The node a NodeRef id names right now, 0 for none: its target can be
  /// deleted or stop being one it accepts after the id was handed out.
  virtual uint32_t resolveRef(uint32_t ref) { return ref; }
  /// The name a runtime would read, empty when it was not exported.
  virtual void name(uint32_t node, std::string& out) = 0;
  /// The node of that exported name in the node's artboard, 0 when none.
  virtual uint32_t find(uint32_t node, const std::string& name) = 0;
  /// width, height, minX, minY, maxX, maxY of the node's artboard.
  virtual void artboardMetrics(uint32_t node, float out[6]) = 0;
  /// minX, minY, maxX, maxY of the node's own box in its local space (a
  /// runtime's localBounds), zero for a node with no size of its own. A
  /// source that can't measure its nodes answers zero for all of them.
  virtual void bounds(uint32_t node, float out[4])
  {
    out[0] = out[1] = out[2] = out[3] = 0.0f;
  }
};

/// Where an editor's plugin module reads a scripted object's buffer inputs
/// (rive_editor_v1 input_bytes), as the plugin asks for them rather than
/// with every snapshot of the objects. Called during the module call that
/// asks, on the thread running it.
class WasmInputBytesSource
{
public:
  virtual ~WasmInputBytesSource() = default;
  /// The full byte count of the buffer input at path of the object the
  /// editor names by objectId, copying from offset as many as out holds;
  /// 0 when there is none.
  virtual uint32_t inputBytes(
      const std::string& objectId,
      const std::string& path,
      uint32_t offset,
      uint8_t* out,
      uint32_t outCount) = 0;
};

/// The core objects of the file an editor has open, as its plugin modules
/// read them (rive_core_v1). Called during the module call that asks, on
/// the thread running it. Every answer is 0 or empty for what the file has
/// not.
class WasmCoreSource
{
public:
  /// An object's id. Both halves 0 is none.
  struct Id
  {
    uint32_t client = 0;
    uint32_t object = 0;
  };
  /// One object added, removed or one of its properties changed, as
  /// WasmScriptingVM::coreChanged reports it.
  struct Change
  {
    enum class Kind : uint8_t
    {
      added = 0,
      removed = 1,
      property = 2,
    };
    Id id;
    /// 0 for an add or a remove.
    uint16_t propertyKey = 0;
    Kind kind = Kind::property;
  };
  /// Where a batch of changes came from (rive/core's CoreOrigin).
  enum class Origin : uint32_t
  {
    local = 0,
    undo = 1,
    redo = 2,
    remote = 3,
    reloaded = 4,
  };

  virtual ~WasmCoreSource() = default;
  virtual uint32_t typeOf(Id object) = 0;
  virtual bool typeExtends(uint32_t typeKey, uint32_t base) = 0;
  virtual std::string typeName(uint32_t typeKey) = 0;
  virtual uint32_t typeKey(const std::string& name) = 0;
  virtual std::string propertyName(uint32_t key) = 0;
  virtual uint32_t propertyKey(uint32_t typeKey, const std::string& name) = 0;
  /// A rive/core CoreKind, and CoreFlag bits.
  virtual uint32_t propertyKind(uint32_t key) = 0;
  virtual uint32_t propertyFlags(uint32_t key) = 0;
  /// A type's properties, inherited ones included.
  virtual uint32_t propertyCount(uint32_t typeKey) = 0;
  virtual uint32_t propertyAt(uint32_t typeKey, uint32_t index) = 0;
  virtual bool has(Id object, uint32_t key) = 0;
  /// A double, integer, bool or color property.
  virtual double number(Id object, uint32_t key) = 0;
  virtual std::string text(Id object, uint32_t key) = 0;
  virtual Id id(Id object, uint32_t key) = 0;
  /// The objects of typeKey, or a type derived from it, whose id property
  /// `link` names the owner, in the editor's order.
  virtual uint32_t ownedCount(Id owner, uint32_t link, uint32_t typeKey) = 0;
  virtual Id ownedAt(
      Id owner,
      uint32_t link,
      uint32_t typeKey,
      uint32_t index) = 0;
  /// Every object of typeKey or a type derived from it.
  virtual uint32_t allCount(uint32_t typeKey) = 0;
  virtual Id allAt(uint32_t typeKey, uint32_t index) = 0;
  /// xx, xy, yx, yy, tx, ty of a transform component in its artboard, as
  /// the editor shows it. False for an object with none.
  virtual bool worldTransform(Id object, float out[6]) = 0;
  /// minX, minY, maxX, maxY in the object's own space or, with `world`,
  /// its artboard's.
  virtual bool bounds(Id object, bool world, float out[4]) = 0;
  /// Draws an artboard as the file has it, its origin at the renderer's.
  /// False with nothing drawn for one the editor cannot show.
  virtual bool draw(Id artboard, Renderer* renderer) = 0;
};
#endif

class WasmScriptingVM : public ScriptBackend
{
public:
  /// factory makes the real render objects the module's handles resolve to;
  /// it must outlive the VM. print is installed before instantiation, the
  /// only way to see output from module start: rasc runs every script's top
  /// level there, riveRegister included. A module that fails to start sets
  /// outError, unless the boot hook gave it an error sink, which hears the
  /// start failure line instead.
#ifndef __EMSCRIPTEN__
  static std::unique_ptr<WasmScriptingVM> make(
      Span<const uint8_t> module,
      Factory* factory,
      std::string& outError,
      std::function<void(const char*, size_t)> print = {},
      uint32_t ffiGrants = 0);
  /// Resolves the VM owning execEnv (falling back to the booting VM if
  /// allowBoot is true).
  static WasmScriptingVM* fromExecEnv(void* execEnv, bool allowBoot = true);
#endif
  ~WasmScriptingVM();

  /// One live host object per module handle: 24-bit slot, 7-bit generation,
  /// type tag checked on resolve. Stale or foreign handles resolve null.
  struct HandleTable
  {
    enum class Tag : uint8_t
    {
      empty,
      path,
      measure,
      paint,
      renderer,
      shader,
      object,
      viewModelInstance,
      instanceValue,
      image,
      font,
      buffer,
      meshInstances,
      canvas,
      gpuCanvas,
      gpuPass,
      gpuBuffer,
      gpuTexture,
      gpuSampler,
      gpuTextureView,
      gpuShaderModule,
      gpuBindGroupLayout,
      gpuBindGroup,
      gpuPipeline,
      dataContext,
      artboard,
      animation,
      node,
      audioSource,
      audioSound,
      audioStream,
      drawable,
      text,
      transitionChild,
      // context:decodeFile's files and their bindable artboards.
      riveFile,
      bindableArtboard,
      // A script's handle on the lane a decoded file's artboards run on.
      artboardLane,
      // rive_lanes_v1's jobs, workers and audio processors.
      lane,
      // Host FFI extension resources (rive_ffi_v1).
      ffiResource,
      count,
    };
    struct Slot
    {
      Tag tag = Tag::empty;
      uint8_t generation = 0;
      uint32_t ffiTypeId = 0;
      void* object = nullptr;
    };
    std::vector<Slot> slots;
    std::vector<uint32_t> freeSlots;
    /// Slots whose generation wrapped, oldest first. Each sits out until
    /// retiredLimit more wrap, so its old handles stay stale that long.
    std::deque<uint32_t> retiredSlots;
    size_t retiredLimit = (size_t)1 << 16;
    /// Lower half of the 24 slot bits (bit 23 is reserved for web JS FFI
    /// resource handles so rive_ffi_v1.release tells them apart).
    size_t slotLimit = 0x7fffff;

    uint32_t mint(Tag tag, void* object);
    uint32_t mintFfi(void* object, uint32_t typeId);
    void* resolve(uint32_t handle, Tag tag) const;
    void* resolveFfi(uint32_t handle, uint32_t typeId) const;
    /// Bumps the generation so outstanding copies of the handle go stale.
    void release(uint32_t handle, Tag tag);
    size_t live() const
    {
      return slots.size() - freeSlots.size() - retiredSlots.size();
    }
  };
  HandleTable& handles() { return m_handles; }
  /// Borrowed node handles, released when the path effect update that
  /// minted them returns.
  std::vector<uint32_t>& scopedNodes() { return m_scopedNodes; }
  Factory* factory() const { return m_factory; }
  /// Whether this VM's scripts may see a headset: those of a file the host
  /// loaded, or of one a script decoded and granted it.
  bool seesXR() const { return !m_decoded || m_xrGranted; }
  bool decoded() const { return m_decoded; }
  // True once, so the refusal to set a session up is said once.
  bool firstXRConfigRefusal() { return !std::exchange(m_xrConfigWarned, true); }
  // The host's ids for the anchors this file made, by the id its scripts
  // know each by less one. Zero once released.
  std::vector<uint32_t>& xrAnchors() { return m_xrAnchors; }
  void grantXR() { m_xrGranted = true; }
  // The real room's layout is the wearer's own, so a file a script decoded
  // sees it only by a grant apart from the headset's.
  bool seesRoom() const { return !m_decoded || m_roomGranted; }
  void grantRoom() { m_roomGranted = true; }
#ifdef WITH_RIVE_TOOLS
  /// Where a host whose scripted objects are no artboard components (the
  /// editor's stage) reads the nodes NodeRef inputs name; the ids it pushes
  /// are this source's, and it checks their types before it pushes them.
  void nodeRefSource(WasmNodeSource* source) { m_nodeRefSource = source; }
  WasmNodeSource* nodeRefSource() const { return m_nodeRefSource; }
  /// Where the module's input_bytes reads, for a VM running an editor's
  /// plugins; none answers 0 for every input.
  void inputBytesSource(WasmInputBytesSource* source)
  {
    m_inputBytesSource = source;
  }
  WasmInputBytesSource* inputBytesSource() const { return m_inputBytesSource; }
  /// Where the module's rive_core_v1 reads, for a VM running an editor's
  /// plugins; none answers nothing.
  void coreSource(WasmCoreSource* source) { m_coreSource = source; }
  WasmCoreSource* coreSource() const { return m_coreSource; }
  /// Tells the module of a batch of changes to those objects, for what it
  /// has listening (rive/core's CoreFile.listen).
  void coreChanged(
      WasmCoreSource::Origin origin,
      const std::vector<WasmCoreSource::Change>& changes);
  /// Tells the module its source holds other objects now, under ids that
  /// may be the same: what it held of the ones before stands for nothing.
  void coreReloaded();
  /// How many times a Vector input pushed into the module, for a test that
  /// checks an animation's components arrive as one push.
  uint32_t vectorInputPushes() const { return m_vectorInputPushes; }
#endif

  /// Brackets one call into the module. Calls nest, so the exit reclaims
  /// only the render passes and canvas frames this call left open. The
  /// outermost budgeted scope gives the call's waits their deadline.
  class ScriptCallScope
  {
  public:
    explicit ScriptCallScope(WasmScriptingVM* vm, bool budgeted = true);
    ~ScriptCallScope();
    /// Told how the call ended: one that trapped popped no script frame.
    void ended([[maybe_unused]] bool ok)
    {
#ifdef WITH_RIVE_TOOLS
      if (!ok)
      {
        m_vm->unwindSites(m_siteBase);
      }
#endif
    }

  private:
    WasmScriptingVM* m_vm;
#ifdef WITH_RIVE_TOOLS
    WriteAttributionScope m_writeSource{WriteSource::Kind::wasm, m_vm};
#endif
    uint64_t m_passToken = 0;
    uint64_t m_frameToken = 0;
    bool m_deadlineArmed = false;
    uint32_t m_outerRegionId = 0;
    SharedRegion* m_outerRegion = nullptr;
#ifdef WITH_RIVE_TOOLS
    uint32_t m_siteBase = 0;
#endif
    // The borrowed nodes the host minted before the outermost call, which
    // the host releases itself.
    size_t m_scopedNodesBefore = 0;
  };

  /// Brackets a wait the host makes for a main lane call. Time past
  /// usable() moves the call's deadlines on, unless the wait began with
  /// none usable.
  class WaitScope
  {
  public:
    explicit WaitScope(WasmScriptingVM* vm);
    ~WaitScope();
    /// The seconds of the call's budget the wait may spend, infinity
    /// when the call has none.
    double usable() const { return m_usable; }
#if defined(WITH_RIVE_TOOLS) || defined(TESTING)
    /// For tests a loaded machine could time out: every wait of any call
    /// keeps this much more of the budget for the script.
    static void reserveMore(uint32_t ms);
#endif

  private:
    WasmScriptingVM* m_vm;
    double m_usable;
    std::chrono::steady_clock::time_point m_start;
  };

  /// Brackets work the host does for a call that is not the script's own
  /// running time, a shader compile. All of it moves the call's deadlines
  /// on, up to kHostWorkSeconds a call.
  class HostWorkScope
  {
  public:
    static constexpr double kHostWorkSeconds = 10;
    explicit HostWorkScope(WasmScriptingVM* vm);
    ~HostWorkScope();

  private:
    WasmScriptingVM* m_vm;
    std::chrono::steady_clock::time_point m_start;
  };

  /// Tokens start at 1, so 0 takes every open frame.
  uint64_t nextCanvasFrameToken() const { return m_nextCanvasFrameToken; }
  void registerOpenCanvasFrame(uint32_t canvas)
  {
    m_openCanvasFrames.push_back({m_nextCanvasFrameToken++, canvas});
  }
  void unregisterOpenCanvasFrame(uint32_t canvas);
  /// Removes and returns the frames begun at or after `token`.
  std::vector<uint32_t> takeOpenCanvasFramesFrom(uint64_t token);

  /// The file's view models, backing the module's Data constructors; the
  /// file outlives the VM.
  void viewModels(std::vector<ViewModel*>* value) { m_viewModels = value; }
  std::vector<ViewModel*>* viewModels() const { return m_viewModels; }

  /// The owning file, for id-bound asset property resolution through its
  /// registry; the file outlives the VM.
  void file(File* value) { m_file = value; }
  File* file() const { return m_file; }
  /// A second file a script run outside any file object (an editor's
  /// document view) looks assets up in after `file`: the file being
  /// edited, when the view's own file is a plugin's. The file outlives the
  /// VM.
  void hostFile(File* value) { m_hostFile = value; }
  File* hostFile() const { return m_hostFile; }
  // The host's design system, whose assets answer to "core:<name>".
  void designFile(File* value) { m_designFile = value; }
  File* designFile() const { return m_designFile; }
  /// Hands the module an artboard instance the host made (of `file`),
  /// bound to its default view model: the handle a script wraps in an
  /// `Artboard`, which owns it from then on. 0 when the VM is not valid.
  /// The handle keeps `file` alive: the host may move the module to a new
  /// file while the script still holds the artboard. With `authored`, it
  /// and the instances a script makes of it are bound to a copy of the
  /// view model instance the artboard was authored with, not an empty one.
  uint32_t adoptArtboard(
      File* file,
      std::unique_ptr<ArtboardInstance> artboard,
      bool authored = false);

  /// A private playback root for an editor view, with the file's default
  /// bindings and first animation when there is no state machine.
  uint32_t previewArtboard(File* file);

  /// FFI grant set id attached before module start (0 grants nothing).
  uint32_t ffiGrants() const { return m_ffiGrants; }
  void setFfiGrants(uint32_t grants) { m_ffiGrants = grants; }
  /// The grants resolved when the module started; null grants nothing.
  const FfiGrantSnapshot* ffiGrantSnapshot() const
  {
    return m_ffiSnapshot.get();
  }
  void setFfiGrantSnapshot(std::shared_ptr<const FfiGrantSnapshot> snapshot)
  {
    m_ffiSnapshot = std::move(snapshot);
  }
  bool hasFfiGrant(uint32_t extId) const;
  /// This VM's nextWasmFfiOwnerId (wasm_lane.hpp), for its FFI overflow
  /// results.
  uint64_t ffiOwnerId() const { return m_ffiOwnerId; }

  /// Per-VM in-call FFI guard: refuses module re-entry and collection while
  /// an extension function holds views into linear memory.
  void enterFfiCall() { ++m_ffiCallDepth; }
  void leaveFfiCall()
  {
    if (m_ffiCallDepth > 0)
    {
      --m_ffiCallDepth;
    }
  }
  bool inFfiCall() const { return m_ffiCallDepth != 0; }

  /// Thread-safe bridge for off-thread FFI completions and worker async calls.
  const std::shared_ptr<FfiVmBridge>& ffiBridge();
  uint32_t ffiRegisterMainAsync(uint64_t completion);
  void ffiDeliverMainSettled(
      uint32_t token,
      double status,
      std::vector<uint8_t> bytes);
  uint32_t ffiTakeMainSettled(uint32_t token, uint8_t* out, uint32_t outCap);
#ifdef __EMSCRIPTEN__
  uint32_t ffiMintWebWait();
  void ffiSettleWebWait(uint32_t token, double status);
#endif

  /// Loads and runs a module registered in the embedded registry; returns
  /// false with the error in lastError(). outResultRef, when set, receives
  /// a ref to the module's result (the generator for protocol scripts).
  virtual bool requireModule(
      const std::string& name,
      int* outResultRef = nullptr);

  /// The scripted object whose hook is running, null outside one and in a
  /// value listener. A sound the script starts belongs to its artboard.
  ScriptedObject* caller() const { return m_caller; }

  /// Delivers a watched value change to the module's listener registry.
  void notifyDataValueChanged(uint32_t token);

  /// Hands one drawable to the module's draw visitor. False when the
  /// module has none or it trapped.
  bool notifyDrawVisit(uint32_t drawable);

  /// context:decodeImage plumbing. The module issues the token; the decode
  /// runs as a WorkTask on the global WorkPool, so completion lands through
  /// the same per-advance rive_pollAsyncWork poll as the Luau backend and
  /// resolves the module's promise via its host_image_decoded /
  /// host_image_decode_failed exports. Returns false when this build has
  /// no decoders.
  bool startImageDecode(
      const uint8_t* bytes,
      uint32_t byteCount,
      uint32_t token);
  /// Flags the in-flight decode cancelled so the poll skips its callbacks;
  /// fired by the module promise's onCancel hook.
  void cancelImageDecode(uint32_t token);
  /// WorkTask completion callbacks, delivered from rive_pollAsyncWork.
  void resolveImageDecode(
      uint32_t token,
      uint32_t width,
      uint32_t height,
      const uint8_t* pixels,
      uint32_t byteCount);
  void rejectImageDecode(uint32_t token, const char* message);

  /// fetch() plumbing. The module issues the token and passes a NetWire
  /// request; scriptnet runs the policy, this VM's limits and the host's
  /// transport, and the outcome reaches the module on a later
  /// rive_pollAsyncWork, on the thread that started it, through its
  /// host_fetch_resolved / host_fetch_failed exports. Returns false on
  /// hosts built without fetch() support, where nothing would settle, and
  /// for a token already in flight.
  bool startFetch(Span<const uint8_t> request, uint32_t token);
  /// The script cancelled: aborted at the transport, never delivered.
  void cancelFetch(uint32_t token);
  /// Whether this VM's fetch() reaches the network; on by default. Turned
  /// off, a fetch() rejects with "disabled", and one the module's top level
  /// started as it booted is aborted and rejected the same way. An editor
  /// turns it off for the VMs that run its plugins and scripts' edit time
  /// hooks.
  void allowFetch(bool allowed);
  /// scriptnet listener callbacks: the response, or the NetErrorCode and
  /// its "<code>: <message>" rejection.
  void resolveFetch(uint32_t token, scriptnet::HttpResponse&& response);
  void rejectFetch(uint32_t token, uint32_t code, const std::string& message);
  /// A streamed response body, named by its fetch's token: rive_net_v1's
  /// body ops, which bindings.py describes.
  uint32_t readFetchBody(uint32_t token);
  uint32_t takeFetchBody(uint32_t token, uint8_t* out, uint32_t capacity);
  uint32_t blobFetchBody(uint32_t token);
  void unwaitFetchBody(uint32_t token);
  void cancelFetchBody(uint32_t token);
  /// rive_socket_v1: 0 when this VM may not open `url`.
  uint32_t openSocket(const std::string& url);
  /// Null unless it is one of this VM's.
  scriptnet::Socket* socket(uint32_t id) const;
  /// Closes and forgets it.
  void closeSocket(uint32_t id, uint32_t code);
  /// Whether the VM counts as holding a socket when it has none.
  void holdSockets(bool on);
  /// Runs the objects of each of this thread's VMs that holds a socket, as
  /// only their advance reads it. Once per poll.
  static void wakeSocketHolders();
#if defined(WITH_RIVE_SCRIPTNET) && defined(WITH_RIVE_DATAGRAM)
  /// rive_datagram_v1: 0 unless this VM holds an open socket to its Cloud
  /// endpoint and the host opens `transport`.
  uint32_t openDatagram(
      const std::string& transport,
      const uint8_t* setup,
      size_t setupSize);
  /// Null unless it is one of this VM's and a socket is still open; polled
  /// first.
  scriptnet::Datagram* datagram(uint32_t id);
  void closeDatagram(uint32_t id);
  // Whether a socket is open, which datagrams need: they open beside one and
  // close when none is left.
  bool hasOpenSocket() const;
  // Whether a node sent these bytes on an open socket of this VM.
  bool socketSentDatagram(
      scriptnet::DatagramSent kind,
      const uint8_t* bytes,
      size_t size) const;
  void closeDatagrams();
#endif
  /// scriptnet listener callback: more of a streamed body arrived, or it
  /// ended or failed.
  void fetchBodyChanged(uint32_t token);
  /// Delivers the decode and fetch outcomes that landed while a module
  /// call was running; a no-op while one still is.
  void deliverHeldOutcomes();
  /// deliverHeldOutcomes() for every VM on this thread holding some.
  static void deliverAllHeldOutcomes();
  /// True while work this VM started still needs a poll to reach the module:
  /// a decode or fetch out, held outcomes, a main lane wait, an unfinished
  /// job, a worker due a step, a processor starting, an audio stream to
  /// top up, or a socket.
  virtual bool hasPendingAsyncWork() const;
  /// hasPendingAsyncWork() for the VMs this thread's polls reach: those
  /// holding outcomes, and those whose lanes, main waits, streams or sockets
  /// started here. For a host that polls the thread as a whole, like the
  /// editor, rather than through artboards. Fetches and native decodes are
  /// rive_hasPendingAsyncWork()'s.
  static bool hasPendingAsyncWorkOnThread();

  /// The module's jobs section, null when it carries none.
  WasmJobs* jobs() const { return m_jobs.get(); }
  /// The parts a parallel call runs at once: 1 in safe mode, without
  /// threads, or while a debugger is attached.
  uint32_t parallelSize() const;
  /// Runs the parallel call whose control block lies at control, raising
  /// the first failure of any part as this call's trap. Answers the threads
  /// that ran parts.
  uint32_t runParallel(uint32_t control);
  /// The module's workers section, null when it carries none.
  WasmWorkers* workers() const { return m_workers.get(); }
  /// The module's audio section, null when it carries none.
  WasmProcessors* processors() const { return m_processors.get(); }
  /// The module carries a section of any kind of lane.
  bool hasLanes() const
  {
    return m_jobs != nullptr || m_workers != nullptr || m_processors != nullptr;
  }
  /// Hands each lane's console lines, and a worker's or processor's
  /// failure, to its VM, on the thread those VMs run on.
  static void deliverAllLaneOutput();
  /// A module call is live on this thread, where a lane run inline could
  /// share its held region.
  static bool inModuleCallOnThread();
  /// Every lane's, once per poll, and settles the main lane's waits.
  void deliverLaneOutput();
  /// One lane's, where its output must land ahead of what the caller
  /// prints next.
  void deliverLaneOutput(WasmLane* lane);
  /// Why a kind's lane module failed to load, empty when it loaded or the
  /// module carries none.
  const std::string& laneLoadError(LaneKind kind) const
  {
    return m_laneLoadErrors[(int)kind];
  }
  /// Registers the VM for lane output on this thread, the only one its
  /// lanes may be started from.
  void watchLanes();
  /// The kind lanes_start last refused with kStartFailed for its load
  /// error, which lanes_failed answers for that code.
  LaneKind refusedStart = LaneKind::job;
  /// The main lane's awaits, settled at a poll through host_lane_wake with
  /// the token they answer.
  uint32_t watchLane(uint32_t lane);
  /// Settled with the stream's handle once its first records are queued.
  uint32_t watchStream(uint32_t stream);
  /// The same for a file loading on a lane of its own, settled with a
  /// FileDecodeWire status.
  uint32_t watchApartFile(uint32_t file);
  /// Settled once `settled` answers true, with the value it leaves.
  uint32_t watchSettling(std::function<bool(double&)> settled);
  /// Held by the VM so a poll asks it and not a session that may be gone.
  void holdGpuLoss(std::shared_ptr<ore::DeviceLoss> loss)
  {
    m_gpuLoss = std::move(loss);
  }
  const std::shared_ptr<ore::DeviceLoss>& gpuLoss() const { return m_gpuLoss; }
  /// Settled with the reason once the GPU device is lost. No host keeps
  /// ticking for it while the device lives.
  uint32_t watchGpuLost();
  /// Whether a poll has seen the loss, which is when the script hears of it.
  bool gpuLostSeen() const { return m_gpuLostSeen; }
  /// The artboard lanes the module holds, each flushed when the module's
  /// outermost call returns: by then every artboard it advanced has its
  /// time, so one frame of the lane covers them all.
  void artboardLaneOpened(ArtboardLane* lane)
  {
    m_artboardLanes.push_back(lane);
  }
  void artboardLaneClosed(ArtboardLane* lane);
  /// How many of them are loading or running.
  size_t runningArtboardLanes() const;
  /// Whether these scripts are themselves a file on an artboard lane.
  bool onArtboardLane() const { return m_callControl != nullptr; }
  uint32_t waitOnMain(uint32_t signal, double after, double timeoutSeconds);
  /// Drops the await token answers, whose promise was cancelled.
  void cancelMainWait(uint32_t token);
  /// Decodes source on a job, settled at a poll through host_lane_wake with
  /// the blob's id, a Create code, or -1 when it did not decode.
  uint32_t startAudioDecode(
      rcp<AudioSource> source,
      uint32_t sampleRate,
      uint32_t channels);
  /// Owns the shared objects this VM creates, released with it.
  uint64_t sharedOwner();
  /// The audio streams each poll tops up, released ones a reader still holds
  /// included.
  std::vector<HostAudioStream*>& audioStreams() { return m_audioStreams; }
  /// The holds a ring or snapshot read carried, kept until the std has
  /// decoded the value or, when decoding threw, until the frame ends.
  void keepReadHolds(Span<const uint32_t> ids);
  void releaseReadHolds();

  // ScriptBackend.
  bool valid() const override;
  /// Also sets it on the VMs of files this VM's scripts decoded.
  void displayScale(float scale) override;
  using ScriptBackend::displayScale;
  bool utf16Strings() const { return m_utf16Strings; }
  bool utf16HostStrings() const { return m_utf16HostStrings; }
  /// A call of the module can be ended from outside it, at a fuel check.
  bool interruptible() const { return m_fuelBudget; }
  // An init that read data the host had not bound yet fails so it reruns,
  // as the Luau context's missingRequestedData does.
  void noteMissingRequestedData() { m_missingRequestedData = true; }
  void releaseRef(int ref) override;
  int instantiate(
      int generatorRef,
      ScriptedObject* object,
      int* outContextRef,
      ScriptedContext** outContextPtr) override;
  InitResult callUserInit(ScriptedObject* object, int selfRef, int contextRef)
      override;
  bool callAdvance(ScriptedObject* object, int selfRef, float elapsedSeconds)
      override;
  /// rive/cloud's rooms run from the advance.
  bool advancesEveryObject() const override { return m_socketsHeld; }
  void callUpdate(ScriptedObject* object, int selfRef) override;
  void callTrigger(ScriptedObject* object, int selfRef, const char* name)
      override;
  bool callNumberMethod(
      ScriptedObject* object,
      int selfRef,
      const char* name,
      const float* args,
      size_t argCount,
      float* outResult) override;
  bool callBooleanMethod(ScriptedObject* object, int selfRef, const char* name)
      override;
  /// The node argument exposes the Luau lane's PaintData snapshot of the
  /// ShapePaint (paint / asPaint()); its live transform surface stays host
  /// side.
  bool callPathEffectUpdate(
      ScriptedObject* object,
      int selfRef,
      const RawPath& sourcePath,
      const ShapePaint* shapePaint,
      RawPath* outPath) override;
  /// The same call with the paint already snapshotted, for hosts whose
  /// paint is not a runtime ShapePaint; shape may be null.
  bool callPathEffectUpdate(
      ScriptedObject* object,
      int selfRef,
      const RawPath& sourcePath,
      const PathEffectPaintWire& paint,
      TransformComponent* shape,
      RawPath* outPath);
#ifdef WITH_RIVE_TOOLS
  /// The same call with the shape behind source, under its id shape.
  bool callPathEffectUpdate(
      ScriptedObject* object,
      int selfRef,
      const RawPath& sourcePath,
      const PathEffectPaintWire& paint,
      WasmNodeSource* source,
      uint32_t shape,
      RawPath* outPath);
#endif
  bool callDataConvert(
      ScriptedObject* object,
      int selfRef,
      const char* method,
      DataValue* input,
      ScriptDataResult* outResult) override;
  /// Every invocation kind crosses; the host-entangled pointers (focus
  /// group, reported Event, view model source, semantic group) are dropped
  /// because no script surface reads them.
  HitResult callListenerPerform(
      ScriptedObject* object,
      int selfRef,
      const ListenerInvocation& invocation) override;
  void callDraw(ScriptedObject* object, int selfRef, Renderer* renderer)
      override;
  bool callGamepadEvent(
      ScriptedObject* object,
      int selfRef,
      const char* method,
      const ListenerInvocation& invocation) override;
  bool callPointerEvent(
      ScriptedObject* object,
      int selfRef,
      const char* method,
      int pointerId,
      Vec2D localPosition,
      ListenerType hitType,
      float timeStamp,
      HitResult* outResult) override;
  bool callPointerEvent(
      ScriptedObject* object,
      int selfRef,
      const char* method,
      int pointerId,
      Vec2D localPosition,
      ListenerType hitType,
      float timeStamp,
      int button,
      uint32_t modifiers,
      HitResult* outResult) override;
  bool callScrollEvent(
      ScriptedObject* object,
      int selfRef,
      int pointerId,
      Vec2D localPosition,
      const ScrollEvent& event,
      float timeStamp,
      HitResult* outResult) override;
  void callPointerLockChange(ScriptedObject* object, int selfRef, bool locked)
      override;
  void hostedPointerLockChanged() override;
  /// The artboard on a lane whose pointer lock a script here holds for it:
  /// a HostArtboard, which only the bindings know.
  void lockedArtboard(void* host) { m_lockedArtboard = host; }
  void callXRDraw(ScriptedObject* object, int selfRef) override;
  void callXRSessionChanged(ScriptedObject* object, int selfRef) override;
  bool xrSessionRunning() const override;
  bool callKeyboardEvent(
      ScriptedObject* object,
      int selfRef,
      Key key,
      KeyModifiers modifiers,
      bool isPressed,
      bool isRepeat) override;
  bool callTextEvent(
      ScriptedObject* object,
      int selfRef,
      const std::string& text) override;
  /// The transition protocol is not ported to the module lane yet; there is
  /// no TransitionChild wire type, so these keep the host defaults.
  bool transitionManagesTo(int selfRef) override;
  void callTransitionChanged(
      ScriptedObject* object,
      int selfRef,
      const TransitionChildRef& from,
      const TransitionChildRef& to,
      int direction) override;
  void callTransitionDraw(
      ScriptedObject* object,
      int selfRef,
      Renderer* renderer,
      const TransitionChildRef& from,
      const TransitionChildRef& to) override;
  void callLayoutResize(ScriptedObject* object, int selfRef, Vec2D size)
      override;
  bool callLayoutMeasure(ScriptedObject* object, int selfRef, Vec2D* outSize)
      override;
  void setInputBoolean(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      bool value) override;
  void setInputNumber(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      float value) override;
  void setInputUnsigned(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      uint32_t value) override;
  void setInputString(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      const char* value) override;
  void setInputBytes(int selfRef, const char* name, Span<const uint8_t> bytes)
      override;
  void setInputVector(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      float x,
      float y,
      float z) override;
  /// self[name] becomes a module Artboard userdata over a host-owned
  /// instance handle, mirroring the Luau lane's ScriptedArtboard.
  void setInputArtboard(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      Artboard* artboard) override;
  void setInputViewModel(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      ViewModelInstanceValue* value) override;
  /// The module's NodeRef gets the object's handle with the id, to ask for
  /// the node by on each read.
  void setInputNodeRef(
      int selfRef,
      const char* name,
      ScriptedObject* object,
      uint32_t id) override;

  /// Result sinks the module's rive_path_v1.effect_result and
  /// rive_data_v1.convert_result imports write through; non-null only
  /// while the corresponding seam call runs.
  RawPath* pathEffectOut() const { return m_pathEffectOut; }
  ScriptDataResult* convertResultOut() const { return m_convertResultOut; }

  /// Modules baked into the embedded registry, from host_register_embedded.
  int embeddedModuleCount() const { return m_embeddedModules; }

#ifdef WITH_RIVE_TOOLS
  /// Runs a script's export() in an edit time module (host_script_export):
  /// `request` names the script class and carries the object's inputs.
  /// False when the module has no such class or the call traps; `out`
  /// holds what export() wrote.
  bool runExport(Span<const uint8_t> request, std::vector<uint8_t>& out);
  /// What runScriptHook answers when the hook trapped (or ran out of its
  /// call budget), and when the module has no such hook.
  static constexpr int32_t kHookTrapped = -3;
  static constexpr int32_t kHookMissing = -4;
  /// Runs an edit time hook export of the module, host_script_export,
  /// host_script_problems or host_script_pick, on `request` (editor.as
  /// gives each one's layout). Returns what the hook returned, the byte
  /// count of `out` when not negative, or kHookTrapped or kHookMissing.
  int32_t runScriptHook(
      const char* hook,
      Span<const uint8_t> request,
      std::vector<uint8_t>& out);
  /// Edit-time shader side-band, the wasm twin of ScriptingContext's RSTB
  /// registry: hosts register freshly compiled WGSL here and the module's
  /// shader natives consult it before file assets.
  void registerShaderRstb(std::string name, std::vector<uint8_t> bytes);
  const std::vector<uint8_t>* findShaderRstb(const std::string& name) const;
  /// How many times a shader of that name was registered (0 for none): an
  /// editor registering each new compile of a shader moves the version
  /// scripts read through Context.shaderVersion, as replacing a file's
  /// ShaderAsset does.
  uint32_t shaderRstbRegistrations(const std::string& name) const;
  /// The wasm twin of ScriptingContext::isPlaying: hosts pause and resume
  /// it with playback, and audio refuses to play while it is off.
  void isPlaying(bool value) { m_isPlaying = value; }
  bool isPlaying() const
  {
    // A file decoded by a playing scene has no host of its own to set this.
    return m_decodedBy != nullptr ? m_decodedBy->isPlaying() : m_isPlaying;
  }
#endif

  const std::string& lastError() const { return m_lastError; }

  /// The representation the module booted on; it runs there for life.
  enum class ExecutionTier : uint8_t
  {
    interp = 0,
    aotO0 = 1,
    aotO3 = 2,
  };
  ExecutionTier executionTier() const { return m_tier; }
  /// Whether the module runs code that leaves its bounds to guard pages.
#ifndef __EMSCRIPTEN__
  bool hardwareBounds() const;
#else
  bool hardwareBounds() const { return false; }
#endif
  /// How a host's log names a tier, with why it is the interpreter.
  static std::string tierName(
      ExecutionTier tier,
      const std::string& interpReason);
  /// Adds a line per lane module it loaded, as "jobs module tier: aot -O3".
  void laneTierLines(std::vector<std::string>& lines) const;
#ifndef __EMSCRIPTEN__
  /// Loads bytes once for their holders, from compiled code where an artifact
  /// exists. The lease keeps the WAMR module loaded, null with the error.
  static std::shared_ptr<void> loadSharedModule(
      Span<const uint8_t> bytes,
      ExecutionTier& tier,
      std::string& interpReason,
      std::string& error,
      bool checkedBounds = false);
  /// For an instance that found no address space to reserve for its
  /// hardware bounds memory: the module on code that checks its bounds.
  static std::shared_ptr<void> loadFallbackModule(
      Span<const uint8_t> bytes,
      const char* what,
      ExecutionTier& tier,
      std::string& interpReason);
  /// The wasm behind a module whose code skips bounds checks, kept once per
  /// loaded module for loadFallbackModule; empty for any other.
  static Span<const uint8_t> hardwareBoundsWasm(
      const std::shared_ptr<void>& lease);
  /// How many modules nothing leases stay loaded for a later load of the
  /// same bytes; a load past it unloads the least recently leased.
  static constexpr size_t kIdleModules = 8;
#endif
  /// Why the module runs on the interpreter, for a host's log; empty when
  /// it runs compiled code.
  const std::string& interpReason() const { return m_interpReason; }

  /// The per-frame collection point: frame collector modules scavenge
  /// here (call once during load after init so init promotion lands in
  /// load time). All rasc modules also get the leak watch: once the heap
  /// grows well past its post-first-advance baseline the call returns a
  /// warning for the host's log channel, re-armed per 8MB of further
  /// growth and carrying a time-to-trap estimate (RIVE_WASM_LEAK_WARN=0
  /// silences it, e.g. for benches).
  ///
  /// Call once per host frame with no wasm frames live; returns null when
  /// there is nothing to report.
  virtual const char* frameBoundary();
  /// What frameBoundary returns once a frame collector first collects, a
  /// notice rather than a warning.
  static constexpr char
      kFrameGcNotice[] = "script frame gc: scavenging per frame";
  /// frameBoundary without its notices, for hosts that print it as
  /// warnings.
  virtual const char* frameBoundaryWarnings();
  /// Adds a boundary report to joined, a line each.
  static void joinFrameReport(std::string& joined, std::string_view report);
  const char* handleLeakWarning();
  const char* heapGrowthWarning();

  /// Current size of the module's linear memory in 64KB wasm pages.
  uint32_t memoryPages() const;
  /// Majors the leak watch has asked the module for, for tests.
  uint32_t leakMajorsAsked() const { return m_leakMajorsAsked; }
  /// Gives the system back the whole pages in [start, start + length) of
  /// the module's memory, which read as zero when touched again.
  void releasePages(uint32_t start, uint32_t length);

  /// Backend seams: host code reaches module memory and module functions
  /// only through these, so a browser backend can substitute staged
  /// copies and JS dispatch for WAMR's direct access.

  /// Resolves size bytes of module memory to a host pointer, null when
  /// out of range. The pointer and writes through it stay coherent until
  /// the next callModule, when a copying backend flushes staged ranges;
  /// WAMR returns the linear memory address directly.
  virtual void* resolveModulePtr(uint32_t appAddr, uint32_t size);
  /// resolveModulePtr for a range the host overwrites whole, such as a
  /// fresh allocation, so a copying backend need not read it first.
  virtual void* resolveModuleWritePtr(uint32_t appAddr, uint32_t size)
  {
    return resolveModulePtr(appAddr, size);
  }

  /// Writes size bytes into module memory, false when out of range. A
  /// copying backend need not stage a range the host never reads.
  virtual bool copyToModule(uint32_t appAddr, const void* src, uint32_t size);

  /// The zero terminated string at appAddr, under the same contract.
  virtual const char* resolveModuleString(uint32_t appAddr);

#if defined(WITH_RIVE_TOOLS) && !defined(__EMSCRIPTEN__)
  /// A debugger's read of a global the module exports, running none of it.
  /// False when the module exports no such global, or imports any global.
  bool readModuleGlobal(
      const char* name,
      uint8_t* type,
      uint8_t bytes[8],
      bool* isMutable);
  /// A debugger's write of one, between two of the module's instructions.
  /// False too for a global of another type, and for one that is not mutable.
  bool writeModuleGlobal(
      const char* name,
      uint8_t type,
      const uint8_t bytes[8]);
#endif

  /// Calls a module export with i32 args; returns the first result, or 0
  /// when the export is missing or the call traps.
  uint32_t callModule(const char* name, uint32_t argc, uint32_t* argv);

  /// The honest variant: distinguishes a missing export from a trap from
  /// a real zero result, for callers where the difference is a failure.
  enum class CallOutcome
  {
    ok,
    missing,
    trapped,
  };
  virtual CallOutcome callModuleChecked(
      const char* name,
      uint32_t argc,
      uint32_t* argv,
      uint32_t* result);
  /// As callModuleChecked for an export of the host's own: natively it arms
  /// the module's fuel first, as the std's entries do, or traps if it cannot.
  CallOutcome callArmed(
      const char* name,
      uint32_t argc,
      uint32_t* argv,
      uint32_t* result);

  virtual bool hasExport(const char* name);

  /// The module memory's size and declared ceiling in 64KB pages; false
  /// when the module has no memory. A ceiling of 0 means unknown.
  virtual bool memoryLimits(uint32_t* pages, uint32_t* maxPages) const;

  /// Ends module execution like a trap once the current native returns.
  virtual void raiseModuleError(const char* message);

  /// raiseModuleError for a spent execution budget, which lastTrap marks.
  void raiseBudgetExceeded();

  /// raiseModuleError for a message the script threw, which lastTrap marks.
  void raiseThrown(const char* message);

  /// What ended the last call that trapped: the message the script threw,
  /// else the runtime's own trap text. A test takes only a thrown trap for
  /// the error it expected.
  struct Trap
  {
    std::string message;
    bool budget = false;
    bool thrown = false;
#ifdef WITH_RIVE_TOOLS
    /// A script function the call was in and the line it had reached.
    struct Frame
    {
      std::string function;
      std::string file;
      uint32_t line = 0;
    };
    /// Innermost first, through any host call between them. Empty unless
    /// the module carries rasc's site marks.
    std::vector<Frame> frames;
    /// The calls inside the first frame that a recursion too deep to keep
    /// left out.
    uint32_t deeper = 0;
#endif
  };
  const Trap& lastTrap() const { return m_lastTrap; }
#ifdef WITH_RIVE_TOOLS
  /// The last trap's frames as its report ends: " at f (main:3), called
  /// from g (main:9)", or " 40 calls inside f (main:3)" past the frames a
  /// module keeps. Empty with no frames.
  std::string trapFrames() const;
  /// The frame a console places the last trap at: the innermost one kept
  /// in a script the host names, past any frame of the std. Null with no
  /// frames.
  const Trap::Frame* trapSite() const;
  /// Names a frame's file as the host's console does, for every VM.
  /// Without one, or for a file it gives no name, the path the module was
  /// baked with shows.
  using SourceName = std::string (*)(const std::string&);
  static void setSourceName(SourceName name);
#endif

  /// Traps still land in lastTrap but print nothing, for callers that
  /// expect them.
  void setQuietTraps(bool quiet) { m_quietTraps = quiet; }

  /// The trap text without the runtime's "Exception: " prefix: the full
  /// raiseModuleError text when `exception` is its truncation (the
  /// runtime's exception buffer is small), otherwise `exception`.
  const char* fullTrapMessage(const char* exception) const;

  /// Function imports the module declares that no host native resolves.
  /// They trap only when first called, so surface them at load instead.
  const std::vector<std::string>& unresolvedImports() const
  {
    return m_unresolvedImports;
  }

  /// Script execution budget, matching the Luau backend: 0 disables the
  /// metering, which is the host's trust decision for validated content
  /// (armed metering costs about 5 percent on loop heavy scripts). Starts
  /// at the limits' main call budget.
  void setTimeoutMs(int ms);
  /// Ends the call under way when the VM is an artboard lane's and the
  /// lane's host let go of it. A fuel check asks as it reads the clock.
  bool endCallLetGo();
  int timeoutMs() const { return m_timeoutMs; }
  /// What a lane's run may take while it holds the page's thread, as a call
  /// may: the call budget where it bounds calls, else 0.
  uint32_t pageThreadBudgetMs() const;
  /// The host's limits when the VM was made.
  const ScriptingLimits& limits() const { return m_limits; }

  /// Backs a Tests suite's blob(name); empty when the blob is missing,
  /// which every blob is outside test runs.
  using TestBlobLookup = std::function<Span<const uint8_t>(const std::string&)>;
  void setTestBlobs(TestBlobLookup lookup) { m_testBlobs = std::move(lookup); }
  Span<const uint8_t> testBlob(const std::string& name) const
  {
    return m_testBlobs ? m_testBlobs(name) : Span<const uint8_t>();
  }

  /// Receives script print output; defaults to stdout.
  void onPrint(std::function<void(const char*, size_t)> handler)
  {
    m_print = std::move(handler);
  }
  /// Says the print sink takes calls from any thread, though never two at
  /// once, so a main lane stuck waiting on a lane still shows what the lane
  /// logs: a thread of its own hands its lines over once the VM goes
  /// lane_timing::kLaneLogStallMs without a poll. Call it after onPrint.
  /// Native only.
  void printFromAnyThread();

  /// Values scripts read with Context.arg, as rive-cli's --arg sets them.
  void setArgs(std::unordered_map<std::string, std::string> args)
  {
    m_args = std::move(args);
  }
  /// The value given for name, or null.
  const std::string* arg(const std::string& name) const
  {
    auto found = m_args.find(name);
    return found != m_args.end() ? &found->second : nullptr;
  }

  /// Receives each script error line, such as a trapped call, a failed
  /// lane or a module that failed to start. Without it they go to stderr,
  /// and a lane's failure to the print sink.
  void onError(std::function<void(const std::string&)> handler)
  {
    m_error = std::move(handler);
  }
  void reportError(const std::string& line);
  static constexpr char
      kModuleStartFailed[] = "wasm script module failed to start: ";

  /// A debugger over this module's line probes, or null. The hooks must
  /// outlive the VM or clear themselves first.
  void setDebugHooks(WasmDebugHooks* hooks) { m_debugHooks = hooks; }
  WasmDebugHooks* debugHooks() const { return m_debugHooks; }

  /// The file and line the std's console named as the caller of the line
  /// this thread is writing, false for a line that names none.
  static bool consoleCaller(std::string& file, uint32_t& line);

  /// Runs for every VM made on the calling thread, after its print sink
  /// is set and before its module starts, with the module as baked: the
  /// place to install debug hooks and a print sink that see module
  /// start, where rasc runs every script's top level.
  using BootHook = std::function<
      void(WasmScriptingVM& vm, Span<const uint8_t> module)>;
  static void setBootHook(BootHook hook);
  /// While off, modules made on the calling thread do not start and a file's
  /// Luau scripts do not register, for a host that imports a file only to
  /// check it and plays it elsewhere.
  static void startModules(bool on);
  static bool startsModules();

  /// Modules started after the call must carry fuel, the one bound a host
  /// can count on, as an editor needs.
  static void requireBounds(bool on);
  static void requireAot(bool on);
  /// While on, a file a script asks a process for loads in one or not at
  /// all, for a host whose files must stay out of its own process.
  static void requireProcess(bool on);
#ifdef __ANDROID__
  // Compiled code for a module, from an app, for a process that can read
  // none itself, as a sandboxed one. A load takes it as it takes a library
  // the app ships.
  static void provideAotArtifact(
      uint64_t moduleKey,
      bool hardwareBounds,
      std::vector<uint8_t> artifact);
#endif
  /// While a module's optimized artifact isn't in the tier ladder's cache,
  /// boot its quick -O0 artifact if that is, rather than compiling the
  /// optimized one on the spot. The host compiles the optimized one itself,
  /// and modules started after it lands use it.
  static void bootQuickTier(bool on);

  /// Hosts that retire an entire module on its first trap can forbid
  /// further guest calls, including disposal hooks during teardown. A
  /// thrown error or a spent budget still ends only its call.
  void setStopOnTrap(bool stop) { m_stopOnTrap = stop; }

  /// The module can never run again.
  bool poisoned() const { return m_poisoned; }

protected:
  /// Loads the lane modules the main module carries, and their policy.
  void attachLanes(Span<const uint8_t> module);
#ifdef WITH_RIVE_TOOLS
  /// Finds the call stack the module keeps, where it carries one.
  void readSites(Span<const uint8_t> module);
  /// Reads the stack into the trapped frames, unless a throw already did.
  void keepSiteFrames();
  /// Moves the trapped frames into lastTrap.
  void nameTrapFrames();
#endif
  /// Never runs the module again, nor any lane it started.
  void poison();

  // The browser backend subclasses over the seams and boots without the
  // WAMR init, so it shares construction, error, factory, and lua state.
  // Out of line so subclass TUs need no complete member types.
  WasmScriptingVM();
  std::string m_lastError;
  // Full text of the last raiseModuleError; see fullTrapMessage().
  std::string m_moduleErrorDetail;
  Factory* m_factory = nullptr;
  uint32_t m_L = 0;
  uint32_t m_callDepth = 0;
  // Method names the module keeps past the frame, one copy per instance.
  std::unordered_map<std::string, uint32_t> m_guestNames;
  // console.time starts by label, in steady nanoseconds.
  std::unordered_map<std::string, int64_t> m_consoleTimers;
  bool m_advancedOnce = false;
  bool m_missingRequestedData = false;
  /// Module exports __riveUtf16Strings: its string arguments arrive as
  /// UTF-16. Modules baked before that pass UTF-8.
  bool m_utf16Strings = false;
  /// Exports modules built before them lack, probed once at boot.
  bool m_rawAllocExport = false;
  bool m_inputSlotExport = false;
  bool m_pathEffectV2 = false;
  bool m_pointerEventV2 = false;
  bool m_pointerEventV3 = false;
  bool m_pointerEventV4 = false;
  bool m_layoutResizeV2 = false;
  bool m_transitionManagesToExport = false;
  std::function<void(const char*, size_t)> m_print;
  std::function<void(const std::string&)> m_error;
  // Held over each line to the print sink, which the stall flusher may
  // reach; recursive for a sink that prints back into the VM.
  std::recursive_mutex m_printMutex;
  bool m_printFromAnyThread = false;
  bool m_stallWatched = false;
  std::atomic<std::chrono::steady_clock::time_point> m_lastPoll{};
  void watchStalls();
  void flushLaneLogs();
  // Hands each watched VM's lane lines over once it stalls, forever.
  static void flushStalledLaneLogs();
  std::unordered_map<std::string, std::string> m_args;

  /// Reads a flag export. Backends call it off the module before start,
  /// which runs every script's top level and already passes strings.
  void noteModuleExport(const char* name);
  /// What follows instantiation on every backend: the optional export
  /// probes, then the module side boot. False with m_lastError set.
  bool bootModule();
  /// Fills lastTrap from a backend's trap text and logs it unless quiet.
  void recordTrap(const char* where, const char* exception);
  /// Calls an export with args converted to its parameter types, for
  /// exports that take floats. name must be a string literal: a backend
  /// may cache the export by the pointer.
  virtual CallOutcome callF64(
      const char* name,
      const double* args,
      uint32_t argc,
      double* result);
  uint32_t guestString(const char* text, const char* allocator = "malloc");
  void guestFree(uint32_t ptr);
  // A call scoped handle over a transition child, 0 for an empty one.
  uint32_t mintTransitionChild(const TransitionChildRef& ref);
  void releaseTransitionChild(uint32_t handle);
  void releaseScopedNodes(size_t from);
  // Runs update with node, a handle the caller scoped to this call or 0.
  bool callPathEffectWithNode(
      ScriptedObject* object,
      int selfRef,
      const RawPath& sourcePath,
      const PathEffectPaintWire& paint,
      uint32_t node,
      RawPath* outPath);
  // A method name in guest memory: made once per instance when the module
  // can keep it past the frame, else copied for this call alone.
  class GuestName
  {
  public:
    GuestName(WasmScriptingVM* vm, const char* name);
    ~GuestName();
    uint32_t ptr = 0;

  private:
    WasmScriptingVM* m_vm;
    bool m_owned = false;
  };
  // The input argument of a set or trigger call: the slot, or the name
  // itself for modules baked before the slot ABI, which owned then holds
  // for the caller to free. False when the instance lacks the input.
  bool inputArg(int selfRef, const char* name, uint32_t& arg, uint32_t& owned);

private:
#ifndef __EMSCRIPTEN__
  bool init(Span<const uint8_t> module);
#endif
  // The module's slot for an input name, resolved once per instance; -1
  // when the instance declares no such input.
  int32_t inputSlot(int selfRef, const char* name);
  bool legacyInputs();
  std::unordered_map<int, std::unordered_map<std::string, int32_t>>
      m_inputSlots;

#ifndef __EMSCRIPTEN__
  struct WamrState;
  std::unique_ptr<WamrState> m_state;
#endif
  ExecutionTier m_tier = ExecutionTier::interp;
  std::string m_interpReason;
  WasmDebugHooks* m_debugHooks = nullptr;
#ifdef WITH_RIVE_TOOLS
  /// The call stack a module keeps in its own memory, as rasc's rive.sites
  /// names it: where its depth and its frames are, how many it holds, and
  /// what a frame's ids name, each file and each function with its file.
  struct Sites
  {
    uint32_t top = 0;
    uint32_t frames = 0;
    uint32_t capacity = 0;
    std::vector<std::string> files;
    std::vector<std::pair<std::string, uint64_t>> functions;
  };
  Sites m_sites;
  /// The frames a call trapped through, until its trap is recorded.
  std::vector<Trap::Frame> m_trappedFrames;
  uint32_t m_trappedDeeper = 0;
  /// The stack's depth in bytes, 0 for a module without one.
  uint32_t siteDepth();
  /// Keeps the frames of a call that trapped and puts the stack back to
  /// the depth the call began at, as nothing popped them.
  void unwindSites(uint32_t base);
#endif
  std::vector<std::string> m_unresolvedImports;
  ScriptingLimits m_limits = ScriptingLimits::get();
  /// Set on an artboard lane's thread, whose host it answers to.
  std::shared_ptr<ScriptCallControl>
      m_callControl = ArtboardLane::threadCallControl();
  /// Its host let go of it, so a call ending now is nothing to report.
  bool letGo() const
  {
    return m_callControl != nullptr && m_callControl->cut.load();
  }
  int m_timeoutMs = (int)(m_callControl != nullptr
                              ? m_callControl->budgetMs.load()
                              : m_limits.mainCallBudgetMs);
  TestBlobLookup m_testBlobs;
  // Before the handles, which hold the lanes and say when one goes.
  std::vector<ArtboardLane*> m_artboardLanes;
  void* m_lockedArtboard = nullptr;
  HandleTable m_handles;
  std::vector<uint32_t> m_scopedNodes;
#ifdef WITH_RIVE_TOOLS
  WasmNodeSource* m_nodeRefSource = nullptr;
  WasmInputBytesSource* m_inputBytesSource = nullptr;
  WasmCoreSource* m_coreSource = nullptr;
  uint32_t m_vectorInputPushes = 0;
#endif
  /// Canvas frames begun and not ended, as handles with a monotonic token
  /// so a script call's exit reclaims only the frames it began.
  struct OpenCanvasFrame
  {
    uint64_t token;
    uint32_t canvas;
  };
  std::vector<OpenCanvasFrame> m_openCanvasFrames;
  uint64_t m_nextCanvasFrameToken = 1;
#ifdef WITH_RIVE_TOOLS
  bool m_warnedSampledOpenCanvas = false;
  bool m_warnedSlowTextureCopy = false;
#endif
  /// Object handles minted for the init scoped context, released once init
  /// completes or the context ref is released.
  std::unordered_map<int, uint32_t> m_contextObjects;
  ScriptedObject* m_caller = nullptr;
  /// Makes object the caller for one hook, then restores the one before it,
  /// so a hook that runs another script's hook gets its own caller back.
  class CallerScope
  {
  public:
    // The object's Vector inputs that changed push first, so the call
    // sees them whole.
    CallerScope(WasmScriptingVM* vm, ScriptedObject* object);
    ~CallerScope() { m_vm->m_caller = m_previous; }
    CallerScope(const CallerScope&) = delete;
    CallerScope& operator=(const CallerScope&) = delete;

  private:
    WasmScriptingVM* m_vm;
    ScriptedObject* m_previous;
  };
  /// In-flight decodes by module token, for cancellation; completed or
  /// cancelled entries erase themselves.
#ifdef __EMSCRIPTEN__
  /// The browser decodes, so each token keeps its browser request id.
  std::unordered_map<uint32_t, uint32_t> m_pendingDecodes;
#else
  std::unordered_map<uint32_t, rcp<WorkTask>> m_pendingDecodes;
  uint64_t m_decodeOwnerId = 0;
#endif
  // Delivery is synchronous, so the pixels borrow the decoder's buffer.
  struct DecodeResult
  {
    bool ok = false;
    uint32_t token = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    Span<const uint8_t> pixels;
    std::string error;
  };
  void deliverDecodeResult(const DecodeResult& result);
  // Logs the pending trap and clears it so later calls can run.
  void reportTrap(const char* where);
  /// Calls a pointer or scroll export, whose 0 means unhandled and anything
  /// else is 1 + the HitResult the handler reported.
  bool callHitExport(
      const char* name,
      const double* args,
      uint32_t argc,
      HitResult* outResult);
  /// In-flight fetches: module token to scriptnet request id, for
  /// cancellation. The owner id scopes this VM's limits and lets teardown
  /// cancel everything it started.
  std::unordered_map<uint32_t, uint32_t> m_pendingFetches;
  uint64_t m_netOwnerId = 0;
  /// The sockets the module has yet to close.
  std::unordered_map<uint32_t, std::shared_ptr<scriptnet::Socket>> m_sockets;
  uint32_t m_lastSocket = 0;
  bool m_socketsHeld = false;
  bool hasLiveSocket() const;
  /// All of them, and the datagrams, as the script leaves.
  void closeSockets();
#if defined(WITH_RIVE_SCRIPTNET) && defined(WITH_RIVE_DATAGRAM)
  /// The datagrams the module has yet to close.
  std::unordered_map<uint32_t, std::shared_ptr<scriptnet::Datagram>>
      m_datagrams;
  uint32_t m_lastDatagram = 0;
#endif
  /// A streamed body the module has yet to read to its end.
  struct FetchBody
  {
    /// Its scriptnet request id.
    uint32_t request = 0;
    /// Bytes body_read announced, held for body_take.
    std::vector<uint8_t> chunk;
    /// body_blob asked for the whole body: what has arrived of it.
    bool gathers = false;
    std::vector<std::vector<uint8_t>> gathered;
    size_t gatheredBytes = 0;
    /// The module waits to hear of it through host_fetch_body.
    bool awaited = false;
    /// Why it failed, kept until a wait hears it.
    std::string failure;
  };
  std::unordered_map<uint32_t, FetchBody> m_fetchBodies;
  /// The gathered body as a blob id once whole, else 0, having told the
  /// module why when it failed.
  uint32_t gatherFetchBody(uint32_t token);
  void failFetchBody(uint32_t token, const scriptnet::NetError& error);
  void failFetchBody(uint32_t token, std::string message);
  /// Calls host_fetch_body with a NetWire::BodyEvent.
  void deliverFetchBody(
      uint32_t token,
      uint32_t event,
      uint32_t value,
      const std::string& message);
  bool m_fetchAllowed = true;
  void deliverFetchFailure(
      uint32_t token,
      uint32_t code,
      const std::string& message);
  /// A nested advance polls async work while the module is mid call;
  /// settling its promises there would run script under that call.
  bool inModuleCall() const;
  void holdOutcome(std::function<void()> deliver);
  std::vector<std::function<void()>> m_heldOutcomes;
  struct MainWait
  {
    SignalWait wait;
    // The watched lane's handle, 0 for a signal wait.
    uint32_t lane;
    rcp<WasmAudioDecode> decode;
    // The handle of a stream that is not ready yet, released on a cancel.
    uint32_t stream = 0;
    // The handle of a file still loading on a lane of its own.
    uint32_t apartFile = 0;
    // Asked at each poll in place of the others when set.
    std::function<bool(double&)> settled;
    // Active C++ FFI completion id (rive_ffi_completion) for cancellation
    // and teardown, 0 for none.
    uint64_t ffiCompletion = 0;
    // Web JS FFI async wait state.
    bool webFfi = false;
    bool webFfiReady = false;
    double webFfiStatus = 0;
  };
  void flushArtboardLanes();
  /// Stops what a wait no one will settle still runs or holds.
  void abandonWait(const MainWait& wait);
  std::vector<MainWait> m_mainWaits;
  std::vector<HostAudioStream*> m_audioStreams;
  bool streaming() const;
  uint32_t m_nextMainWait = 1;
  std::shared_ptr<ore::DeviceLoss> m_gpuLoss;
  uint32_t m_gpuLostToken = 0;
  bool m_gpuLostSeen = false;
  /// False without Ore. `outReason` is its DeviceLostReason once lost.
  bool gpuDeviceLost(uint32_t* outReason = nullptr) const;
  void settleMainWaits();
  void wakeMain(uint32_t token, double value);
  std::unique_ptr<WasmJobs> m_jobs;
#ifndef __EMSCRIPTEN__
  std::unique_ptr<WasmParallel> m_parallel;
#endif
  std::unique_ptr<WasmWorkers> m_workers;
  std::unique_ptr<WasmProcessors> m_processors;
  std::string m_laneLoadErrors[3];
  // The polls that reach its lanes and its held outcomes, null until it
  // has some.
#if RIVE_ONE_THREAD()
  VMPollList* m_laneList = nullptr;
  VMPollList* m_holdingList = nullptr;
  VMPollList* m_socketList = nullptr;
#else
  std::shared_ptr<VMPollList> m_laneList;
  std::shared_ptr<VMPollList> m_holdingList;
  std::shared_ptr<VMPollList> m_socketList;
#endif
  uint64_t m_sharedOwner = 0;
  uint64_t m_ffiOwnerId = 0;
  uint32_t m_ffiGrants = 0;
  std::shared_ptr<const FfiGrantSnapshot> m_ffiSnapshot;
  uint32_t m_ffiCallDepth = 0;
  std::shared_ptr<FfiVmBridge> m_ffiBridge;
  std::unordered_map<uint32_t, std::vector<uint8_t>> m_ffiSettledPayloads;
  std::vector<uint32_t> m_readHolds;
  /// Fuel bounds the module's calls and its top level.
  bool boundsCalls() const;
  /// Set for the call callArmed makes.
  bool m_armCall = false;
  /// Set while a bounded call holds the deadline this VM's waits read,
  /// which calls nested in it share.
  bool m_deadlineArmed = false;
  std::chrono::steady_clock::time_point m_outerDeadline;
  /// Gives a bounded call's waits their deadline; false when a call it
  /// nests in already did, or the module has no budget or no lanes.
  bool armDeadline();
  void disarmDeadline();
#ifdef __EMSCRIPTEN__
  /// What a web start set aside until it ends, as a call's scope does: the
  /// VM booting when it began and the region the thread held.
  WasmScriptingVM* m_outerBooting = nullptr;
  uint32_t m_outerRegionId = 0;
  SharedRegion* m_outerRegion = nullptr;
#endif
  /// This VM's own boundary work, without the files it decoded.
  const char* collectFrame();
  /// The VM whose script decoded this VM's file, and the VMs of files
  /// this one's scripts decoded, which collect at its boundaries.
  WasmScriptingVM* m_decodedBy = nullptr;
  // A script decoded its file. Kept apart from m_decodedBy, which is null
  // for a Luau decoder and once the decoder is gone.
  bool m_decoded = false;
  bool m_xrGranted = false;
  bool m_roomGranted = false;
  bool m_xrConfigWarned = false;
  std::vector<uint32_t> m_xrAnchors;
  std::vector<WasmScriptingVM*> m_decodedVMs;
  /// What frameBoundary returns once those VMs report too, one per line.
  std::string m_frameReport;
  /// Module exports __riveUtf16HostStrings: strings the host hands it are
  /// written as UTF-16 too.
  bool m_utf16HostStrings = false;
  /// Module exports __riveFuelCheck: it traps itself once a call overruns.
  /// The rest are trusted to run unbounded.
  bool m_fuelBudget = false;
  bool m_fuelShift = false;
  // What HostWorkScope has given the running call.
  double m_hostWorkSeconds = 0;
  void moveCallEnd(double seconds);
  /// Module exports __riveFetchStreamBody: it reads a fetched body as it
  /// arrives.
  bool m_fetchStreamBody = false;
  /// Module exports __riveFetchBlobBody: a fetched body crosses as a blob.
  bool m_fetchBlobBody = false;
  /// A collector trap is always fatal. Hosts can also opt into stopping
  /// on traps the script did not raise itself.
  bool m_poisoned = false;
  bool m_stopOnTrap = false;
  bool m_budgetRaised = false;
  bool m_thrownRaised = false;
  bool m_quietTraps = false;
  Trap m_lastTrap;
  bool m_frameMinor = false;
  bool m_frameMinorAnnounced = false;
  /// Module exports __riveFrameRelease: its reap queues the handles it
  /// finds dead and the host releases them right after each collection.
  bool m_frameRelease = false;
  /// Module exports __riveFrameTrim, which hands idle free chunks to
  /// releasePages.
  bool m_frameTrim = false;
  uint32_t m_boundariesSinceTrim = 0;
  /// Module exports __riveHeapUsed; the leak watch reads bump bytes
  /// instead of page counts.
  bool m_heapUsedProbe = false;
  /// Collected runtimes warn only on a second consecutive growth window.
  bool m_leakArmedCollected = false;
  bool m_leakWatch = false;
  std::string m_leakWarning;
  uint32_t m_leakBaselinePages = 0;
  uint32_t m_leakFirstBaselinePages = 0;
  uint32_t m_leakFrames = 0;
  uint32_t m_leakTotalFrames = 0;
  uint32_t m_leakWarningCount = 0;
  /// Module exports __riveFrameLive: growth in pages is a leak only if what
  /// the majors asked for then find kept grew too.
  bool m_frameLiveProbe = false;
  uint32_t frameLivePages();
  uint32_t m_leakBaselineLivePages = 0;
  /// Majors asked for since the pages last grew past the warn count, the
  /// majors count at the last ask, and the least and most kept those found.
  uint8_t m_leakAsks = 0;
  uint32_t m_leakAskMajors = 0;
  uint32_t m_leakLeastPages = UINT32_MAX;
  uint32_t m_leakMostPages = 0;
  uint32_t m_leakMajorsAsked = 0;
  bool m_leakTrapContextPrinted = false;
  bool m_collectedRuntime = false;
  bool m_handleWatch = false;
  uint32_t m_handleBaselineLive = 0;
  uint32_t m_handleFrames = 0;
  uint32_t frameMajors();
  uint8_t m_handleCollects = 0;
  uint32_t m_handleCollectMajors = 0;
  uint32_t m_handleFirstLive = 0;
  /// The count a rise past the warn count started its window at; 0 when
  /// none is being watched.
  uint32_t m_handleWindowLive = 0;
  uint32_t m_handleWindowFrames = 0;
  uint8_t m_handleRisingWindows = 0;
  bool m_handleWindowCollected = false;
  uint32_t m_handleBaselineKinds[(size_t)HandleTable::Tag::count] = {};
  bool m_frameMajorsProbe = false;
  RawPath* m_pathEffectOut = nullptr;
  ScriptDataResult* m_convertResultOut = nullptr;
  std::vector<ViewModel*>* m_viewModels = nullptr;
  File* m_file = nullptr;
  File* m_hostFile = nullptr;
  File* m_designFile = nullptr;
  int m_embeddedModules = 0;
#ifdef WITH_RIVE_TOOLS
  std::unordered_map<std::string, std::vector<uint8_t>> m_shaderRstbs;
  std::unordered_map<std::string, uint32_t> m_shaderRstbRegistrations;
  bool m_isPlaying = false;
#endif

  friend struct WasmScriptingVMNatives;
};

} // namespace rive

#endif
#endif
