#ifndef _RIVE_ARTBOARD_LANE_HPP_
#define _RIVE_ARTBOARD_LANE_HPP_

#include "rive/file.hpp"
#include "rive/input/focusable.hpp"
#include "rive/math/vec2d.hpp"
#include "rive/pointer_button.hpp"
#include "rive/refcnt.hpp"
#include "rive/span.hpp"
#include "rive/viewmodel/viewmodel_instance_value.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rive
{
class NestedEventNotifier;
class Renderer;
class ViewModel;
class ViewModelInstance;
struct ScrollEvent;

/// What an artboard lane's host says of the script calls its thread makes,
/// read from that thread.
struct ScriptCallControl
{
  /// How long one call may run, in milliseconds, for script VMs made on the
  /// thread from then on.
  std::atomic<uint32_t> budgetMs{0};
  /// The host let go of the lane: a call it is inside ends at its next fuel
  /// check, so what it holds is freed without waiting out the call.
  std::atomic<bool> cut{false};
};

/// Takes a line a lane logged, an error or not.
using LaneLog = std::function<void(bool error, const std::string& text)>;

/// What a host's own import of a lane's file is given with the bytes. Copy
/// log to keep it, for as long as the file lives.
struct LaneImport
{
  /// The host's note, as it gave it.
  const std::string& note;
  /// Reaches the host's log, from any thread.
  const LaneLog& log;
  /// Whether the file may run only Rive-signed scripts and shaders, as
  /// ArtboardLaneOptions says.
  bool requireSignedScripts;
};

struct ArtboardLaneOptions
{
  /// A process of its own, where the build and the platform have one; a
  /// thread otherwise.
  bool process = false;
  /// With process, nothing rather than a thread where the process cannot
  /// start, for a file its host must not run in its own process.
  bool processOnly = false;
  /// How long the lane may stay inside one frame before its host stops it.
  /// Zero for never. Loading is not timed: a host that gives up on it lets
  /// go of the lane.
  std::chrono::milliseconds stopAfter{10000};
  /// Device pixels per layout point where the host shows it, as the file's
  /// scripts are told.
  float displayScale = 1;
  /// Runs only Rive-signed Luau scripts and shaders in the file, whatever
  /// the build allows otherwise (see File::import). A file a script decodes
  /// takes the decoding file's value.
  bool requireSignedScripts = true;
  /// Runs on the lane before each of its frames, for tests.
  std::function<void(File&)> beforeFrame;
  /// Imports the file on the lane, for a host that shows content of its own.
  /// A child process uses the one its executable gives runSceneChild.
  std::function<rcp<
      File>(Span<const uint8_t>, Factory*, ImportResult*, const LaneImport&)>
      import;
  /// Runs on the lane as a root opens as its host's scene, with what reports
  /// its events and the host's log. A child process uses its executable's.
  std::function<void(NestedEventNotifier&, const LaneLog&)> opened;
  /// Handed to import as it is, in a child process too.
  std::string note;
  /// Takes what import's log is given, on the host's thread. It may ask how
  /// the lane is but not drive or end it.
  LaneLog log;
  /// What a child process is started with after the executable's path, the
  /// default when empty. It must make the child call runSceneChild.
  std::vector<std::string> childArguments;
};

/// The view models of a lane's file as far as they cross to its host:
/// numbers, booleans, colors, triggers, strings, enums and nested view
/// models. Other properties are left out.
struct LaneSchema
{
  enum class Kind : uint8_t
  {
    number,
    boolean,
    color,
    trigger,
    string,
    enumeration,
    viewModel,
  };
  struct Property
  {
    std::string name;
    Kind kind = Kind::number;
    /// Its index among its view model's properties in the file.
    uint32_t id = 0;
    /// An enumeration's index in enums, a view model's in viewModels.
    uint32_t reference = 0;
  };
  struct ViewModel
  {
    std::string name;
    std::vector<Property> properties;
  };
  std::vector<ViewModel> viewModels;
  /// Each enum's keys.
  std::vector<std::vector<std::string>> enums;

  static LaneSchema of(const File& file);
  /// The same definitions as view models of the host's own, for instances
  /// that mirror the lane's.
  std::vector<rcp<rive::ViewModel>> define() const;
};

/// One side of a view model instance that lives on a lane and is mirrored in
/// its host: the values behind the schema's slots, in an order both sides
/// work out alike, and what changed on this side since last asked.
class LaneData
{
public:
  struct Change
  {
    uint32_t slot = 0;
    /// A number, a boolean as 0 or 1, a color's ARGB, an enum's index, or
    /// how many times a trigger fired.
    double number = 0;
    std::string text;
  };
  /// The most fires of a trigger one change carries to the other side: any
  /// past it are dropped.
  static constexpr uint32_t kFires = 1024;
  /// The most fires every trigger of a scene together carries in one settle.
  static constexpr uint32_t kSettleFires = 65536;

  LaneData();
  ~LaneData();
  LaneData(const LaneData&) = delete;
  LaneData& operator=(const LaneData&) = delete;

  /// Over the lane's own instance of schema.viewModels[viewModel], both of
  /// which outlive this. A slot the instance lacks stays empty, and a nested
  /// instance that is replaced is followed.
  void bind(
      const LaneSchema& schema,
      size_t viewModel,
      ViewModelInstance* instance);
  /// Over a new instance made from definitions, which define() gave.
  rcp<ViewModelInstance> mirror(
      const LaneSchema& schema,
      size_t viewModel,
      const std::vector<rcp<ViewModel>>& definitions);

  size_t slotCount() const;
  /// Whether the slot is a trigger, whose changes are fires.
  bool trigger(uint32_t slot) const;
  /// What changed since the last take other than through apply, or with
  /// everything every value there is, as a new mirror needs.
  std::vector<Change> take(bool everything = false);
  /// The other side's change. echo has a value it changes count as changed
  /// here too, so the two sides settle on the lane's value.
  void apply(const Change& change, bool echo);

private:
  struct Slot;
  struct Nested;
  void walk(
      const LaneSchema& schema,
      size_t viewModel,
      ViewModelInstance* instance,
      const std::vector<rcp<ViewModel>>* definitions,
      std::vector<size_t>& path);
  void add(LaneSchema::Kind kind, ViewModelInstanceValue* value);
  void rebind();

  std::vector<std::unique_ptr<Slot>> m_slots;
  // What bind() was given, and the nested instances found under it.
  const LaneSchema* m_schema = nullptr;
  size_t m_viewModel = 0;
  ViewModelInstance* m_instance = nullptr;
  std::vector<std::unique_ptr<Nested>> m_nested;
  // How many properties the walk has visited, slots or not.
  size_t m_walked = 0;
  // A nested instance was replaced, so the slots are over the old one's
  // values, and once they are not every value is said again.
  bool m_stale = false;
  bool m_resend = false;
  bool m_changed = false;
  // The slot apply is writing, whose change is not this side's.
  const Slot* m_applying = nullptr;
};

/// A decoded file that lives apart from its host, on a thread or in a
/// process of its own, with any number of its artboards instanced there and
/// drawn into the host's frame (see Factory::makeArtboardLane). The file's
/// import, its state machines and its scripts all run on the lane.
///
/// The host's frame clocks it. advance() gives an instance a frame's time,
/// flush() sends the lane everything said since the last one, and draw()
/// draws the newest frame the lane has finished, after waiting a little for
/// this one's. A lane that falls behind is drawn from its last frame again,
/// and then advances by all the time it missed, so it never builds a
/// backlog. Input is applied on the lane as it arrives, whether or not a
/// frame goes with it.
///
/// Nothing of the file's is the host's to touch: input goes to it as
/// values, and an instance's view model reaches the host as a mirror. Every
/// call is the host thread's.
class ArtboardLane
{
public:
  enum class State : uint8_t
  {
    loading,
    ready,
    /// It ran past its limit or was stopped. What it last drew stays.
    stopped,
    failed,
  };
  enum class Pointer : uint8_t
  {
    down,
    move,
    up,
    exit,
    /// A locked pointer's move, whose position is how far it went.
    moveRelative,
  };
  /// One of the file's artboards, in file order; the first is its default.
  struct Artboard
  {
    std::string name;
    Vec2D size;
    /// Its view model's index in the schema, negative when it has none.
    int32_t viewModel = -1;
  };
  /// What the instance made of the last pointer, scroll, key and text it
  /// handled: a HitResult for the first two, whether it used the others.
  /// Those say it did before the first.
  struct Answers
  {
    uint8_t pointer = 1;
    uint8_t scroll = 1;
    bool key = true;
    bool text = true;
    /// Whether its last pointer was over something that takes it within
    /// its own bounds (StateMachineInstance::hitTestBounded).
    bool bounded = false;
    /// Whether what holds its focus expects the keyboard.
    bool expectsKeyboard = false;
    /// Whether it wants the pointer locked, for pointerLockChanged to answer.
    bool pointerLockWanted = false;
    /// As StateMachineInstance::PointerLockState::unadjusted.
    bool pointerLockUnadjusted = false;
  };
  using Instance = uint32_t;
  using Options = ArtboardLaneOptions;

  /// Ends the lane and frees in the host what it made there. One inside a
  /// long frame is not waited for.
  virtual ~ArtboardLane() = default;

  virtual bool inProcess() const = 0;
  virtual State state() const = 0;
  /// Why a failed one has no file.
  virtual ImportResult importResult() const = 0;
  /// Whether a stop ends the script call it is inside. A thread's does only
  /// where its scripts carry fuel: otherwise the lane is stopped all the
  /// same, and its thread goes once that call returns.
  virtual bool stoppable() const = 0;
  /// How long the lane has been inside the frame it is on, zero between
  /// frames. One that looks stuck is one where this keeps growing.
  virtual std::chrono::milliseconds busyFor() const = 0;
  /// How many of the lane's frames the host has taken. What a frame made
  /// reaches the host only when it is taken.
  virtual uint64_t frames() const = 0;
  virtual std::chrono::milliseconds stopAfter() const = 0;
  /// Counts from now for what the lane is inside.
  virtual void stopAfter(std::chrono::milliseconds limit) = 0;
  virtual void stop() = 0;
  /// Lets the lane's file see the headset its host sees, from the next
  /// flush on. Call it before opening an artboard, whose scripts look as
  /// they start.
  /// `configures` is false for a lane a script granted: its file may look
  /// and draw, and the session stays its host file's to set up.
  virtual void grantXR(bool /*configures*/ = true) {}

  /// Empty until ready.
  virtual const std::vector<Artboard>& artboards() const = 0;

  /// A new instance of artboards()[artboard], set up as RiveFile.artboard()
  /// sets up a root or, with scene, as a host sets up the scene it plays.
  virtual Instance open(size_t artboard, bool scene = false) = 0;
  virtual void close(Instance instance) = 0;
  /// The instance's main view model instance as a mirror the host reads,
  /// writes and listens to; null when its artboard has no view model. What
  /// the lane changed shows once a frame of its is taken, and what the host
  /// changed reaches the lane with its next frame.
  virtual rcp<ViewModelInstance> data(Instance instance) = 0;
  virtual Vec2D size(Instance instance) const = 0;
  virtual void resize(Instance instance, float width, float height) = 0;
  virtual bool frameOrigin(Instance instance) const = 0;
  virtual void frameOrigin(Instance instance, bool on) = 0;
  virtual Answers answers(Instance instance) const = 0;

  /// Input, which the instance hears once the next flush sends it. `button`
  /// is the one a down or an up is for.
  virtual void pointer(
      Instance instance,
      Pointer kind,
      Vec2D position,
      int id = 0,
      PointerButton button = PointerButton::primary) = 0;
  /// As StateMachineInstance's: the host opts in, answers what
  /// Answers::pointerLockWanted asks, and gives device pixels per artboard
  /// unit.
  virtual void canLockPointer(Instance instance, bool value) = 0;
  virtual void pointerLockChanged(Instance instance, bool locked) = 0;
  virtual void deviceScale(Instance instance, Vec2D scale) = 0;
  virtual void scroll(
      Instance instance,
      Vec2D position,
      const ScrollEvent& event,
      float timeStamp,
      int id = 0) = 0;
  virtual void key(
      Instance instance,
      Key key,
      KeyModifiers modifiers,
      bool pressed,
      bool repeat) = 0;
  virtual void text(Instance instance, const std::string& text) = 0;
  /// A gamepad event as rive_artboard_v1 carries one.
  virtual void gamepad(Instance instance, Span<const uint8_t> payload) = 0;
  /// Gamepads as a host's window reports them, in the batch
  /// StateMachineInstance::submitGamepadsFromBuffer takes.
  virtual void gamepads(Instance instance, Span<const uint8_t> batch) = 0;
  /// Whether the file's scripts see their host as playing.
  virtual void playing(bool on) = 0;
  /// The host's display scale changed.
  virtual void displayScale(float scale) = 0;
  /// Where its host shows one instance, which it then has over the lane's.
  virtual void displayScale(Instance instance, float scale) = 0;

  /// A host frame's time for the instance. False once it has caught up and
  /// asked for no more frames, and its host has a frame of where it rests.
  virtual bool advance(Instance instance, float seconds) = 0;
  /// Sends the lane what was said since the last flush, as one turn for it
  /// to answer: with a frame when an instance was opened, or advanced and
  /// due one, else with only what the input came to. A host calls it once
  /// every instance it advances has its time, and after input; draw() does
  /// otherwise.
  virtual void flush() = 0;
  /// Takes what the lane has answered and shows the mirrors what it changed,
  /// which runs their listeners. The first advance() after a flush does it,
  /// and a host does it again wherever it wants the news sooner.
  virtual void settle() = 0;
  /// Sends the input said and waits up to patience for the lane's answer, not
  /// after an advance or an open. What the lane changed shows at a settle.
  virtual void awaitAnswers(std::chrono::microseconds patience) = 0;
  /// Sends what was said and waits up to patience for the lane to answer, then
  /// settles; a due frame stays due. Between host frames; false until answered.
  virtual bool awaitSettled(std::chrono::microseconds patience) = 0;
  /// Draws the instance from the lane's newest finished frame at the
  /// renderer's place, after waiting up to patience for the frame the last
  /// flush asked for. It does not wait for a lane still loading, for one
  /// whose frames usually take longer than patience, nor for one that has
  /// already owed this frame that long.
  virtual void draw(
      Instance instance,
      Renderer& renderer,
      std::chrono::microseconds patience = std::chrono::microseconds(0)) = 0;
  /// The frame last taken is the one the last flush asked for.
  virtual bool current() const = 0;
  /// Steps since the lane's last frame recorded GPU passes, which its next
  /// frame brings.
  virtual bool holdsPasses() const { return false; }

  /// Marks the calling thread as an artboard lane's own, for good. Script
  /// VMs made on it take control's budget and heed it.
  static void ownThread(std::shared_ptr<ScriptCallControl> control);
  /// The calling thread's control, null on any other thread.
  static const std::shared_ptr<ScriptCallControl>& threadCallControl();
};
} // namespace rive

#endif
