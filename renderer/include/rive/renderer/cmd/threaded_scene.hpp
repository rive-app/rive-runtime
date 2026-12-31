/*
 * Copyright 2026 Rive
 */
#pragma once

#include "rive/animation/linear_animation_instance.hpp"
#include "rive/async/job_pool.hpp"
#include "rive/input/scene_keys.hpp"
#include "rive/renderer/cmd/scene_wire.hpp"
#include "rive/renderer/cmd/stream_splice.hpp"
#include "rive/scripted/artboard_lane.hpp"
#include "rive/scripted/decoded_file.hpp"
#include "rive/viewmodel/viewmodel.hpp"
#include "rive/viewmodel/viewmodel_instance.hpp"
#include "rive/xr/xr_host.hpp"
#include <array>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#ifdef RIVE_SPLICED_SCENES
// A page's thread starts no thread a file's scripts could begin on at once,
// and could not end one: there a scene gets a Worker (see ProcessScene).
#ifndef __EMSCRIPTEN__
#define RIVE_THREADED_SCENE 1
#endif

namespace rive::cmd
{
// A scene's answer to one turn, as it reaches its host: a frame when the
// host asked for one, else only what the turn's input came to.
struct SceneFrame
{
  // An instance the frame drew, with its ArtboardLane::Answers.
  struct Instance
  {
    uint32_t id;
    uint8_t keepGoing;
    uint8_t pointer;
    uint8_t scroll;
    uint8_t key;
    uint8_t text;
    uint8_t bounded;
    uint8_t expectsKeyboard;
    uint8_t pointerLockWanted;
    uint8_t pointerLockUnadjusted;
  };
  struct Change
  {
    uint32_t instance = 0;
    LaneData::Change change;
  };

  // What a lane granted the headset asked of it, and which views it drew.
  struct XR
  {
    uint8_t granted = 0;
    // 1 for a new preference, 2 for one taken back, 0 for no change.
    uint8_t prefersBlend = 0;
    uint8_t prefersSpace = 0;
    uint8_t clipped = 0;
    uint8_t panelChanged = 0;
    uint8_t unused[3] = {0, 0, 0};
    uint32_t blend = 0;
    uint32_t space = 0;
    float nearZ = 0;
    float farZ = 0;
    uint32_t viewsDrawn = 0;
    XRPanelState panel;
  };
  static_assert(sizeof(XR) == 28 + sizeof(XRPanelState), "no padding");

  uint64_t turn = 0;
  bool stopped = false;
  bool drew = false;
  // Passes recorded after the last frame wait for the next.
  bool holdsPasses = false;
  XR xr;
  // How long the turn took the scene.
  uint32_t micros = 0;
  // Every open instance, in the order drawn.
  std::vector<Instance> instances;
  std::vector<Change> changes;
  SplicedFrame frame;
};

// A scene's own side, on the lane that owns it: the file, the artboards
// instanced from it and the session they record into, which needs no device.
class SceneBody
{
public:
  using State = ArtboardLane::State;
  using Target = ore::Context::TargetDesc;
  // What of the scene's offscreen work its host's device draws.
  struct Offscreen
  {
    uint8_t canvases;
    uint8_t layerMasks;
  };

  // Imports bytes. options outlives the body. caps are those of the device
  // its host replays on, and target what the host draws to, zero wide while
  // hidden: its scripts decide how to draw their GPU work by it. log is what
  // options.import logs through. sizesFollow: its images wait for their sizes.
  SceneBody(
      const std::vector<uint8_t>& bytes,
      const ArtboardLaneOptions& options,
      std::shared_ptr<ScriptCallControl> control,
      const ore::ReplayCaps& caps,
      const Target& target,
      bool sizesFollow,
      LaneLog log);

  State state() const { return m_state; }
  ImportResult importResult() const { return m_importResult; }
  bool stoppable() const;
  std::vector<ArtboardLane::Artboard> artboards() const;
  const LaneSchema& schema() const { return m_schema; }

  // One message from the host, applied at once. A tick ends a turn, which
  // an answer is then due. False for one that holds less than it says.
  bool take(const uint8_t* message);
  // Ends the turn the messages since the last answer made, its instances
  // advanced and drawn as its tick asked (see scene_wire::Want).
  SceneFrame answer();
  // Collects the file's script heaps after a turn that advanced or drew,
  // once its answer is on its way: the host does not wait for it.
  void collect();

private:
  struct Root
  {
    explicit Root(DecodedRoot&& decoded) : root(std::move(decoded)) {}
    DecodedRoot root;
    // What plays it as its host's scene, where it was opened as one.
    std::unique_ptr<LinearAnimationInstance> animation;
    std::optional<SceneKeys> keys;
    // Its view model's index in the schema.
    size_t viewModel = 0;
    float seconds = 0;
    bool advanced = false;
    bool keepGoing = true;
    // What its host reported for it alone, 0 while it has the lane's.
    float displayScale = 0;
    // The transform its host last drew it under.
    Mat2D placement;
    ArtboardLane::Answers answers;
    // Set once the host mirrors it.
    std::unique_ptr<LaneData> data;
    bool unsent = false;
  };
  void open(uint32_t instance, size_t artboard, bool scene);

  const ArtboardLaneOptions& m_options;
  // Before the file, whose scripts log through it.
  LaneLog m_log;
  DeferredSession m_recorder;
  // The host's headset as its last turn said, once the lane is granted it,
  // and what of it was the host's own word, to tell what a script changed.
  XRHostSnapshot m_xr;
  bool m_xrGranted = false;
  XRPanelState m_xrPanelGiven;
  float m_xrNearGiven = 0;
  float m_xrFarGiven = 0;
  // The preferences last sent, so each change is sent once.
  std::optional<XRHost::BlendMode> m_xrBlendSent;
  std::optional<XRHost::Space> m_xrSpaceSent;
  uint32_t m_xrOutputs = 0;
  uint32_t m_xrWidth = 0;
  uint32_t m_xrHeight = 0;
  bool m_xrTold = false;
  XRHost::SessionState m_xrToldState = XRHost::SessionState::none;
  void readXR(scene_wire::Reader& reader);
  ImportResult m_importResult = ImportResult::malformed;
  rcp<File> m_file;
  LaneSchema m_schema;
  // In the order opened, which is the order drawn.
  std::map<uint32_t, std::unique_ptr<Root>> m_roots;
  std::unique_ptr<DeferredRenderer> m_renderer;
  void take(scene_wire::Reader& reader);
  void advance(Root& root);
  void frame(SceneFrame& finished);

  State m_state = State::failed;
  uint64_t m_turn = 0;
  scene_wire::Want m_want = scene_wire::Want::answer;
  bool m_uncollected = false;
  // When the turn's first message came.
  bool m_inTurn = false;
  std::chrono::steady_clock::time_point m_began;
  Target m_target{0, 0};
  // What a root is told until its host reports one for it alone.
  float m_displayScale;
};

// The host's side of a scene whose frames are spliced into the host's
// stream where the host draws each instance. What carries bytes to the lane
// and frames back is its subclass's.
class SplicedScene : public ArtboardLane
{
public:
  // What the host's replay device can do, for the scene to record against.
  static ore::ReplayCaps capsOf(DeferredFactory& host);
  // What of a scene's offscreen work the host's device draws now.
  static SceneBody::Offscreen offscreenOf(DeferredFactory& host);

  State state() const override;
  ImportResult importResult() const override;
  bool stoppable() const override;
  std::chrono::milliseconds busyFor() const override;
  uint64_t frames() const override { return m_frameCount; }
  std::chrono::milliseconds stopAfter() const override { return m_limit; }
  void stopAfter(std::chrono::milliseconds limit) override;
  const std::vector<Artboard>& artboards() const override;

  Instance open(size_t artboard, bool scene = false) override;
  void close(Instance instance) override;
  rcp<ViewModelInstance> data(Instance instance) override;
  Vec2D size(Instance instance) const override;
  void resize(Instance instance, float width, float height) override;
  bool frameOrigin(Instance instance) const override;
  void frameOrigin(Instance instance, bool on) override;
  Answers answers(Instance instance) const override;
  void pointer(
      Instance instance,
      Pointer kind,
      Vec2D position,
      int id = 0,
      PointerButton button = PointerButton::primary) override;
  void canLockPointer(Instance instance, bool value) override;
  void pointerLockChanged(Instance instance, bool locked) override;
  void deviceScale(Instance instance, Vec2D scale) override;
  void scroll(
      Instance instance,
      Vec2D position,
      const ScrollEvent& event,
      float timeStamp,
      int id = 0) override;
  void key(
      Instance instance,
      Key key,
      KeyModifiers modifiers,
      bool pressed,
      bool repeat) override;
  void text(Instance instance, const std::string& text) override;
  void gamepad(Instance instance, Span<const uint8_t> payload) override;
  void gamepads(Instance instance, Span<const uint8_t> batch) override;
  void playing(bool on) override;
  void displayScale(float scale) override;
  void displayScale(Instance instance, float scale) override;
  bool advance(Instance instance, float seconds) override;
  void flush() override;
  void settle() override;
  void awaitAnswers(std::chrono::microseconds patience) override;
  bool awaitSettled(std::chrono::microseconds patience) override;
  void draw(
      Instance instance,
      Renderer& renderer,
      std::chrono::microseconds patience) override;
  using ArtboardLane::draw;
  bool current() const override { return m_takenFrame >= m_frameTurn; }
  bool holdsPasses() const override { return m_holdsPasses; }
  void grantXR(bool configures = true) override;

protected:
  SplicedScene(DeferredFactory& host, const Options& options)
      : m_host(host)
      , m_stream(host)
      , m_limit(options.stopAfter)
      , m_log(options.log)
  {}
  // Last in a pump. The host's log may pump again, which reads and tells
  // nothing more while m_telling.
  void tellLogged()
  {
    if (m_telling)
    {
      return;
    }
    m_telling = true;
    auto lines = std::move(m_logged);
    m_logged.clear();
    for (const auto& [error, text] : lines)
    {
      if (m_log)
      {
        m_log(error, text);
      }
    }
    m_telling = false;
  }
  // What the host draws to now.
  static SceneBody::Target targetOf(DeferredFactory& host);
  SceneBody::Target target() const { return targetOf(m_host); }

  // A turn's whole messages for the lane, the last of them its tick.
  virtual void send(std::vector<uint8_t>&& messages) = 0;
  // Takes what the lane said, in order but for what draws nothing, which
  // passes a frame that waits: frames is false, or the host's frame drew one.
  virtual void pump(bool frames) = 0;
  // Waits up to patience for the frame last asked for.
  virtual void await(std::chrono::microseconds patience) = 0;
  // Waits up to patience for the lane to answer the last turn sent.
  virtual void awaitTurn(std::chrono::microseconds patience) = 0;
  // How long the lane has owed an answer, zero when it owes none.
  virtual std::chrono::microseconds owedFor() const = 0;
  // Stops a lane that has owed one for longer than it may. Each pump ends
  // with it.
  void heedLimit();

  // A message for the lane's next frame.
  scene_wire::Writer say(scene_wire::Kind kind);
  // Tells the lane the sizes of its images the host has now decoded.
  void tellSizes();

  // False once the host's frame holds the scene's draws: its next frame
  // then waits for the host's next (see SplicedStream::drawn).
  bool mayTake() const { return !m_stream.drawn(); }
  void loaded(
      State state,
      ImportResult importResult,
      bool stoppable,
      std::vector<Artboard> artboards,
      LaneSchema schema);
  // Whether the host ever opened an instance of the id: a lane names no
  // other.
  bool opened(Instance instance) const
  {
    return instance != 0 && instance < m_nextInstance;
  }
  // Whether the host mirrors the instance's slot: a change to any other is
  // never shown.
  bool mirrors(Instance instance, uint32_t slot) const;
  // The scene's next answer, or one that draws nothing from behind a frame
  // that waits. None may be skipped. What it changed is kept for settle().
  void take(
      const SceneFrame& answer,
      Span<const SceneFrame::Instance> instances,
      std::vector<SceneFrame::Change>& changes,
      const SplicedFrame::View& frame);

  DeferredFactory& m_host;
  // Whether the lane is sent the host's headset each turn, whether it has
  // ever drawn a view, and whether a frame of its came since the last draw.
  bool m_xrGranted = false;
  bool m_xrConfigures = false;
  bool m_xrDrewViews = false;
  bool m_tookSinceDraw = false;
  void writeXR();
  SplicedStream m_stream;
  State m_state = State::loading;
  ImportResult m_importResult = ImportResult::success;
  std::chrono::milliseconds m_limit;
  LaneLog m_log;
  std::vector<std::pair<bool, std::string>> m_logged;
  bool m_telling = false;
  // When the limit was last set, which is when it began to count again.
  std::chrono::steady_clock::time_point m_limitFrom;
  // When the host last looked, and how much of what the lane owes passed
  // with the host away.
  std::chrono::steady_clock::time_point
      m_heeded = std::chrono::steady_clock::now();
  std::chrono::microseconds m_unseen{0};
  // What waits for the next flush.
  std::vector<uint8_t> m_outbox;
  // The last turn sent, the last that asked for a frame, and the turn of
  // the newest frame taken.
  uint64_t m_turn = 0;
  uint64_t m_frameTurn = 0;
  uint64_t m_takenFrame = 0;
  // The turn that carries what the lane was last told.
  uint64_t m_said = 0;
  // The newest turn of the answers taken.
  uint64_t m_heard = 0;

private:
  struct Hosted
  {
    size_t artboard = 0;
    Vec2D size;
    bool frameOrigin = false;
    float displayScale = 0;
    Vec2D deviceScale = Vec2D(0.0f, 0.0f);
    // The turn that tells it the lock was lost: answers before it still wish.
    uint64_t lockLost = 0;
    // The transform of its first draw in the host frame it was last drawn in.
    Mat2D placement;
    uint32_t placedFrame = UINT32_MAX;
    float seconds = 0;
    bool advanced = false;
    bool keepGoing = true;
    // The turn of its last advance while it kept going or was told more.
    uint64_t moved = 0;
    Answers answers;
    // Shared, so a listener that closes the instance does not free it under
    // the change being shown.
    std::shared_ptr<LaneData> data;
    rcp<ViewModelInstance> mirror;
    // By slot, the turn of its value, the host's last write or the lane's
    // newest change shown: what the lane said of it before then is stale.
    std::vector<uint64_t> held;
  };
  Hosted* hosted(Instance instance);
  const Hosted* hosted(Instance instance) const;
  scene_wire::Writer say(scene_wire::Kind kind, Instance instance);
  // Queues what the host wrote to its mirrors, to go with the next turn.
  void sendWrites();
  // Sends what is queued as a turn, with a frame asked for when one is due.
  void post();
  // What the lane's frames have lately taken it, zero until one has come.
  uint32_t usualFrameMicros() const;

  bool m_stoppable = false;
  std::vector<Artboard> m_artboards;
  LaneSchema m_schema;
  std::vector<rcp<ViewModel>> m_definitions;
  std::unordered_map<Instance, Hosted> m_instances;
  Instance m_nextInstance = 1;
  // What the lane changed, by the turn of the answer that said so, until
  // settle() shows it.
  struct Pending
  {
    uint64_t turn;
    SceneFrame::Change change;
  };
  std::vector<Pending> m_changes;
  // The next turn asks for a frame: an instance was opened or advanced, or
  // a draw found steps or a placement it has no picture of (see advance()
  // and draw()).
  bool m_frameDue = false;
  // The next turn asks for a step: an instance was advanced that its host
  // is not drawing (see advance()).
  bool m_stepDue = false;
  // A step was asked for, or an instance placed anew, since a frame last was.
  bool m_undrawn = false;
  // settle() ran since the last turn was sent.
  bool m_synced = false;
  // The last few frames' times, a spike among which the wait ignores.
  std::array<uint32_t, 5> m_frameTimes{};
  size_t m_frameCount = 0;
  // The newest frame taken drew into a canvas, which holds the host's frame
  // from when it is taken.
  bool m_takenHolds = false;
  bool m_holdsPasses = false;
  // A frame was asked for since a draw last looked.
  bool m_asked = false;
  // One turn whose advances ask for no frame (see draw()): due, then begun
  // by an advance, then sent.
  enum class Skip : uint8_t
  {
    none,
    due,
    begun,
  };
  Skip m_skip = Skip::none;
  // Draws that asked for a frame since a turn was last skipped, counted up
  // to how many there must be between two.
  static constexpr uint8_t kSkipEvery = 8;
  uint8_t m_sinceSkip = kSkipEvery;
};

#ifdef RIVE_THREADED_SCENE
// A scene on a thread of the host's process.
class ThreadedScene : public SplicedScene
{
public:
  // Starts the thread, which imports bytes. host outlives the scene.
  ThreadedScene(
      DeferredFactory& host,
      std::vector<uint8_t> bytes,
      Options options = Options());
  ~ThreadedScene() override;

  bool inProcess() const override { return false; }
  void stop() override;

protected:
  void send(std::vector<uint8_t>&& messages) override;
  void pump(bool frames) override;
  void await(std::chrono::microseconds patience) override;
  void awaitTurn(std::chrono::microseconds patience) override;
  std::chrono::microseconds owedFor() const override;

private:
  // What the host and the scene's thread share. The thread holds it too,
  // since a host does not wait for a scene inside a long frame.
  struct Shared
  {
    Options options;
    ore::ReplayCaps caps;
    SceneBody::Target target{0, 0};
    std::shared_ptr<ScriptCallControl>
        control = std::make_shared<ScriptCallControl>();
    std::mutex mutex;
    std::condition_variable wake; // the scene: a tick or a stop
    std::condition_variable done; // the host: a frame, a state or the end
    State state = State::loading;
    ImportResult importResult = ImportResult::success;
    bool stoppable = false;
    std::vector<Artboard> artboards;
    LaneSchema schema;
    // Whole messages, the last a tick.
    std::vector<uint8_t> inbox;
    // Whether the scene is inside a turn, and since when.
    bool busy = false;
    std::chrono::steady_clock::time_point began;
    bool stop = false;
    bool ended = false;
    // Every answer in order: each frame is a delta on the one before.
    std::vector<SceneFrame> finished;
    std::vector<std::pair<bool, std::string>> logged;
    // The turn of the newest of them, and of the newest that is a frame.
    uint64_t finishedTurn = 0;
    uint64_t finishedFrame = 0;
  };

  static std::shared_ptr<Shared> share(
      DeferredFactory& host,
      Options options,
      SceneBody::Target target);
  static void run(Shared& shared, std::vector<uint8_t> bytes);

  std::shared_ptr<Shared> m_shared;
  bool m_loaded = false;
  // With a main thread's stack, which compiled scripts recurse on.
  LaneThread m_thread;
};
#endif
} // namespace rive::cmd
#endif
