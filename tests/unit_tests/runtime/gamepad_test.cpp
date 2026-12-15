#include "rive/animation/nested_state_machine.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/artboard.hpp"
#include "rive/backboard.hpp"
#include "rive/file.hpp"
#include "rive/animation/listener_invocation.hpp"
#include "rive/input/focus_manager.hpp"
#include "rive/input/focus_node.hpp"
#include "rive/input/focusable.hpp"
#include "rive/input/gamepad_batch.hpp"
#include "rive/input/gamepad_snapshot.hpp"
#include "rive/input/standard_gamepad.hpp"
#include "rive/nested_artboard.hpp"
#include "rive_file_reader.hpp"
#include "rive_testing.hpp"
#include "utils/serializing_factory.hpp"
#include "rive/viewmodel/viewmodel_instance_string.hpp"
#include <cstdint>
#include <cstring>
#include <vector>

using namespace rive;

namespace
{
// Builds a little-endian gamepad batch matching the wire format documented in
// `gamepad_batch.cpp`. Multi-byte fields are fixed-width LE; counts must stay
// within `kGamepadBatchMax{Buttons,Axes}`.
struct WireBuilder
{
  std::vector<uint8_t> buf;

  void u8(uint8_t v) { buf.push_back(v); }
  void u32(uint32_t v)
  {
    buf.push_back(static_cast<uint8_t>(v));
    buf.push_back(static_cast<uint8_t>(v >> 8));
    buf.push_back(static_cast<uint8_t>(v >> 16));
    buf.push_back(static_cast<uint8_t>(v >> 24));
  }
  void i32(int32_t v) { u32(static_cast<uint32_t>(v)); }
  void f32(float v)
  {
    uint32_t bits;
    std::memcpy(&bits, &v, sizeof(bits));
    u32(bits);
  }

  void header() { u32(kGamepadBatchWireVersion); }

  void connected(
      int32_t deviceId,
      uint8_t nButtons = 17,
      uint8_t nAxes = 4,
      uint8_t mapping = 0)
  {
    u8(static_cast<uint8_t>(GamepadRecordType::connected));
    i32(deviceId);
    u8(mapping);
    u8(nButtons);
    u8(nAxes);
    u8(0); // padding to align the float arrays
    for (uint8_t b = 0; b < nButtons; b++)
    {
      f32(0.f);
    }
    for (uint8_t a = 0; a < nAxes; a++)
    {
      f32(0.f);
    }
  }

  void updateOne(
      int32_t deviceId,
      GamepadInputChangeKind kind,
      uint8_t index,
      float value)
  {
    u8(static_cast<uint8_t>(GamepadRecordType::update));
    i32(deviceId);
    u8(1); // nChanges
    u8(static_cast<uint8_t>(kind));
    u8(index);
    f32(value);
  }

  void disconnected(int32_t deviceId)
  {
    u8(static_cast<uint8_t>(GamepadRecordType::disconnected));
    i32(deviceId);
  }
};

// Open the shared gamepad fixture and advance once so the focus manager and
// scripted drawable list are initialized before any events are dispatched.
std::unique_ptr<StateMachineInstance> openReadyStateMachine(
    rcp<File>& fileOut,
    std::unique_ptr<ArtboardInstance>& artboardOut,
    SerializingFactory& silver)
{
  fileOut = ReadRiveFile("assets/gamepad_test.riv", &silver);
  artboardOut = fileOut->artboardDefault();
  REQUIRE(artboardOut != nullptr);

  auto sm = artboardOut->stateMachineAt(0);
  REQUIRE(sm != nullptr);

  auto vmi = fileOut->createDefaultViewModelInstance(artboardOut.get());
  sm->bindViewModelInstance(vmi);
  sm->advanceAndApply(0);
  return sm;
}
} // namespace

TEST_CASE("gamepad batch accepts a single connected record", "[gamepad]")
{
  SerializingFactory silver;
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openReadyStateMachine(file, artboard, silver);

  constexpr int32_t kDeviceId = 0;
  constexpr uint8_t kNButtons = 17;
  constexpr uint8_t kNAxes = 4;
  static_assert(kNButtons <= kGamepadBatchMaxButtons, "button cap");
  static_assert(kNAxes <= kGamepadBatchMaxAxes, "axis cap");

  WireBuilder wb;
  wb.header();
  wb.connected(kDeviceId, kNButtons, kNAxes);

  // Version (4) + record type (1) + deviceId (4) + 4 header bytes
  // + 17 button floats + 4 axis floats.
  REQUIRE(
      wb.buf.size() ==
      4u + 1u + 4u + 4u + size_t(kNButtons) * 4u + size_t(kNAxes) * 4u);

  CHECK(stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
}

TEST_CASE("gamepad batch tracks multiple device ids independently", "[gamepad]")
{
  SerializingFactory silver;
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openReadyStateMachine(file, artboard, silver);

  // Connect three devices with distinct ids (including a high id to make
  // sure the int32 path round-trips).
  WireBuilder connect;
  connect.header();
  connect.connected(/*deviceId*/ 1);
  connect.connected(/*deviceId*/ 7);
  connect.connected(/*deviceId*/ 42);
  CHECK(stateMachine->submitGamepadsFromBuffer(
      connect.buf.data(),
      connect.buf.size()));

  // Send a separate batch per device, mixing button + axis updates.
  WireBuilder updates;
  updates.header();
  updates.updateOne(1, GamepadInputChangeKind::button, /*index*/ 0, 1.f);
  updates.updateOne(7, GamepadInputChangeKind::axis, /*index*/ 2, -0.5f);
  updates.updateOne(42, GamepadInputChangeKind::button, /*index*/ 4, 1.f);
  updates.updateOne(42, GamepadInputChangeKind::axis, /*index*/ 0, 0.75f);
  CHECK(stateMachine->submitGamepadsFromBuffer(
      updates.buf.data(),
      updates.buf.size()));
}

TEST_CASE(
    "gamepad batch rejects an update for an unknown device id",
    "[gamepad]")
{
  SerializingFactory silver;
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openReadyStateMachine(file, artboard, silver);

  WireBuilder wb;
  wb.header();
  wb.connected(/*deviceId*/ 3);
  // Update targets a deviceId we never connected — must bail out.
  wb.updateOne(
      /*deviceId*/ 99,
      GamepadInputChangeKind::button,
      /*index*/ 0,
      1.f);

  CHECK_FALSE(
      stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
}

TEST_CASE(
    "gamepad batch handles disconnect of one of several devices",
    "[gamepad]")
{
  SerializingFactory silver;
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openReadyStateMachine(file, artboard, silver);

  WireBuilder wb;
  wb.header();
  wb.connected(/*deviceId*/ 10);
  wb.connected(/*deviceId*/ 20);
  wb.connected(/*deviceId*/ 30);
  // Drive an update on each, disconnect the middle one, then drive the
  // surviving devices again to confirm they are still tracked.
  wb.updateOne(10, GamepadInputChangeKind::button, 0, 1.f);
  wb.updateOne(20, GamepadInputChangeKind::axis, 1, 0.25f);
  wb.updateOne(30, GamepadInputChangeKind::button, 2, 1.f);
  wb.disconnected(/*deviceId*/ 20);
  wb.updateOne(10, GamepadInputChangeKind::axis, 0, -1.f);
  wb.updateOne(30, GamepadInputChangeKind::button, 3, 0.f);

  CHECK(stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));

  // Anything addressed to the now-disconnected device must be rejected.
  WireBuilder afterDisconnect;
  afterDisconnect.header();
  afterDisconnect
      .updateOne(/*deviceId*/ 20, GamepadInputChangeKind::button, 0, 1.f);
  CHECK_FALSE(stateMachine->submitGamepadsFromBuffer(
      afterDisconnect.buf.data(),
      afterDisconnect.buf.size()));
}

TEST_CASE("gamepad batch allows reconnecting the same device id", "[gamepad]")
{
  SerializingFactory silver;
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openReadyStateMachine(file, artboard, silver);

  constexpr int32_t kDeviceId = 5;

  WireBuilder first;
  first.header();
  first.connected(kDeviceId);
  first.updateOne(kDeviceId, GamepadInputChangeKind::button, 0, 1.f);
  first.disconnected(kDeviceId);
  CHECK(stateMachine->submitGamepadsFromBuffer(
      first.buf.data(),
      first.buf.size()));

  // After disconnect the device must be unknown again — any update before a
  // fresh connect is rejected.
  WireBuilder strayUpdate;
  strayUpdate.header();
  strayUpdate.updateOne(kDeviceId, GamepadInputChangeKind::button, 0, 1.f);
  CHECK_FALSE(stateMachine->submitGamepadsFromBuffer(
      strayUpdate.buf.data(),
      strayUpdate.buf.size()));

  // Reconnect with the same id and confirm updates flow again.
  WireBuilder reconnect;
  reconnect.header();
  reconnect.connected(kDeviceId);
  reconnect.updateOne(kDeviceId, GamepadInputChangeKind::axis, 0, 0.5f);
  CHECK(stateMachine->submitGamepadsFromBuffer(
      reconnect.buf.data(),
      reconnect.buf.size()));
}

TEST_CASE(
    "gamepad batch tolerates disconnect of an unknown device id",
    "[gamepad]")
{
  SerializingFactory silver;
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openReadyStateMachine(file, artboard, silver);

  // Disconnect for a device we never connected is a no-op `erase` per the
  // wire-format contract — the batch must still parse successfully.
  WireBuilder wb;
  wb.header();
  wb.disconnected(/*deviceId*/ 1234);

  CHECK(stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
}

namespace
{
// Opens `path`, binds its default view model instance if it has one, and
// advances once so entry states run. In listener_input_values.riv that
// focuses the node its gamepad listeners are on.
std::unique_ptr<StateMachineInstance> openStateMachine(
    const char* path,
    rcp<File>& fileOut,
    std::unique_ptr<ArtboardInstance>& artboardOut,
    const char* artboardName = nullptr)
{
  fileOut = ReadRiveFile(path);
  artboardOut = artboardName == nullptr ? fileOut->artboardDefault()
                                        : fileOut->artboardNamed(artboardName);
  REQUIRE(artboardOut != nullptr);
  auto stateMachine = artboardOut->stateMachineAt(0);
  REQUIRE(stateMachine != nullptr);
  if (auto vmi = fileOut->createDefaultViewModelInstance(artboardOut.get()))
  {
    stateMachine->bindViewModelInstance(vmi);
  }
  stateMachine->advanceAndApply(0.016f);
  return stateMachine;
}

// A standard-layout snapshot with every button and axis at rest.
GamepadSnapshot restingSnapshot(int32_t deviceId)
{
  GamepadSnapshot snapshot;
  snapshot.deviceId = deviceId;
  snapshot.buttonValues.assign(17, 0.f);
  snapshot.axes.assign(4, 0.f);
  return snapshot;
}
} // namespace

TEST_CASE(
    "gamepad input changed reports a press or release that reached a listener",
    "[gamepad]")
{
  // A state machine listener on the focused node receives every gamepad
  // change.
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openStateMachine(
      "assets/listener_input_values.riv",
      file,
      artboard);

  constexpr int32_t kDeviceId = 1;
  REQUIRE(
      stateMachine->gamepadConnected(restingSnapshot(kDeviceId)) ==
      GamepadInputResult::success);

  // Sends `changes` to `deviceId` and returns whether a press or release
  // reached a listener. The flag starts true so a call that leaves it
  // untouched fails the checks that expect false. Advancing afterwards, as
  // the server does, keeps one call's listener changes from counting for
  // the next.
  auto pressOrReleaseNeedsAdvance =
      [&](int32_t deviceId,
          std::vector<GamepadInputChange> changes,
          GamepadInputResult expectedResult = GamepadInputResult::success) {
        bool needsAdvance = true;
        CHECK(
            stateMachine->gamepadInputChanged(
                deviceId,
                changes,
                &needsAdvance) == expectedResult);
        stateMachine->advanceAndApply(0.0f);
        return needsAdvance;
      };

  const auto south = static_cast<uint8_t>(StandardGamepadButton::south);
  const auto button = GamepadInputChangeKind::button;
  const auto axis = GamepadInputChangeKind::axis;

  // A button counts as pressed from 0.5, so moving below that is not a press.
  CHECK_FALSE(pressOrReleaseNeedsAdvance(kDeviceId, {{button, south, 0.3f}}));
  CHECK(pressOrReleaseNeedsAdvance(kDeviceId, {{button, south, 1.f}}));
  // Still pressed, only the analog value changed.
  CHECK_FALSE(pressOrReleaseNeedsAdvance(kDeviceId, {{button, south, 0.8f}}));
  CHECK_FALSE(pressOrReleaseNeedsAdvance(kDeviceId, {{axis, 0, 0.5f}}));
  CHECK(pressOrReleaseNeedsAdvance(kDeviceId, {{button, south, 0.f}}));

  // Rejected calls change nothing, so they press nothing.
  CHECK_FALSE(pressOrReleaseNeedsAdvance(
      /*deviceId=*/2,
      {{button, south, 1.f}},
      GamepadInputResult::unknownDevice));
  CHECK_FALSE(pressOrReleaseNeedsAdvance(
      kDeviceId,
      {{button, south, 1.f}, {button, kGamepadBatchMaxButtons, 1.f}},
      GamepadInputResult::indexOutOfRange));
  CHECK(stateMachine->testing_getGamepadSnapshot(kDeviceId)->buttonMask == 0);
}

TEST_CASE("a gamepad change past the connected counts is rejected", "[gamepad]")
{
  SerializingFactory silver;
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openReadyStateMachine(file, artboard, silver);

  const int32_t kDeviceId = 1;
  const GamepadSnapshot connected = restingSnapshot(kDeviceId);
  const auto buttonCount = static_cast<uint8_t>(connected.buttonValues.size());
  const auto axisCount = static_cast<uint8_t>(connected.axes.size());
  REQUIRE(
      stateMachine->gamepadConnected(connected) == GamepadInputResult::success);

  const auto button = GamepadInputChangeKind::button;
  const auto axis = GamepadInputChangeKind::axis;
  auto change = [&](std::vector<GamepadInputChange> changes) {
    return stateMachine->gamepadInputChanged(kDeviceId, changes);
  };

  // The last connected index is accepted.
  CHECK(
      change(
          {{button, static_cast<uint8_t>(buttonCount - 1), 1.f},
           {axis, static_cast<uint8_t>(axisCount - 1), 1.f}}) ==
      GamepadInputResult::success);
  // The next is not, and rejects the whole call.
  CHECK(
      change({{button, 0, 1.f}, {button, buttonCount, 1.f}}) ==
      GamepadInputResult::indexOutOfRange);
  CHECK(
      change({{axis, 0, 1.f}, {axis, axisCount, 1.f}}) ==
      GamepadInputResult::indexOutOfRange);

  // The wire format follows the same rule.
  WireBuilder wb;
  wb.header();
  wb.updateOne(kDeviceId, button, buttonCount, 1.f);
  CHECK_FALSE(
      stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));

  const GamepadSnapshot* stored = stateMachine->testing_getGamepadSnapshot(
      kDeviceId);
  REQUIRE(stored != nullptr);
  CHECK(stored->buttonValues.size() == buttonCount);
  CHECK(stored->axes.size() == axisCount);
  CHECK(stored->buttonValues[0] == 0.f);
  CHECK(stored->axes[0] == 0.f);
}

namespace
{
// A focused recipient that keeps the state each gamepad event carries.
class RecordingGamepadFocusable : public Focusable
{
public:
  bool keyInput(Key, KeyModifiers, bool, bool) override { return false; }
  bool textInput(const std::string&) override { return false; }
  void focused() override {}
  void blurred() override {}
  bool gamepadDispatch(const ListenerInvocation& invocation, ScriptedDrawable**)
      override
  {
    if (auto event = invocation.asGamepadEvent())
    {
      states.push_back(event->fullState);
    }
    return false;
  }

  std::vector<GamepadSnapshot> states;
};
} // namespace

TEST_CASE(
    "every event of a gamepad change carries all of the call's changes",
    "[gamepad]")
{
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openStateMachine("assets/entry.riv", file, artboard);
  RecordingGamepadFocusable recipient;
  FocusManager* manager = artboard->ensureFocusManager();
  auto node = make_rcp<FocusNode>(&recipient);
  manager->addChild(nullptr, node);
  manager->setFocus(std::move(node));
  constexpr int32_t kDeviceId = 1;
  REQUIRE(
      stateMachine->gamepadConnected(restingSnapshot(kDeviceId)) ==
      GamepadInputResult::success);

  const std::vector<GamepadInputChange> changes = {
      {GamepadInputChangeKind::button, 0, 1.f},
      {GamepadInputChangeKind::axis, 2, 0.5f},
  };
  REQUIRE(
      stateMachine->gamepadInputChanged(kDeviceId, changes) ==
      GamepadInputResult::success);

  // The first event already holds the axis change that follows it.
  REQUIRE(recipient.states.size() == 2);
  for (const GamepadSnapshot& state : recipient.states)
  {
    CHECK(state.buttonValues[0] == 1.f);
    CHECK(state.axes[2] == 0.5f);
  }
}

TEST_CASE(
    "gamepad events that nothing receives don't report needing an advance",
    "[gamepad]")
{
  // No listener or script in this file takes gamepad input.
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openStateMachine("assets/entry.riv", file, artboard);

  constexpr int32_t kDeviceId = 1;
  bool needsAdvance = true;
  CHECK(
      stateMachine->gamepadConnected(
          restingSnapshot(kDeviceId),
          &needsAdvance) == GamepadInputResult::success);
  CHECK_FALSE(needsAdvance);

  // The press is stored but reaches nothing.
  const std::vector<GamepadInputChange> press = {
      {GamepadInputChangeKind::button,
       static_cast<uint8_t>(StandardGamepadButton::south),
       1.f}};
  needsAdvance = true;
  CHECK(
      stateMachine->gamepadInputChanged(kDeviceId, press, &needsAdvance) ==
      GamepadInputResult::success);
  CHECK_FALSE(needsAdvance);
  CHECK(stateMachine->testing_getGamepadSnapshot(kDeviceId)->buttonMask != 0);

  needsAdvance = true;
  CHECK(
      stateMachine->gamepadDisconnected(kDeviceId, &needsAdvance) ==
      GamepadInputResult::success);
  CHECK_FALSE(needsAdvance);
}

TEST_CASE(
    "gamepad events a nested listener receives report needing an advance",
    "[gamepad]")
{
  // `Parent` nests an artboard with a listener on the right shoulder's
  // release.
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openStateMachine(
      "assets/gamepad_inputs_test.riv",
      file,
      artboard,
      "Parent");

  constexpr int32_t kDeviceId = 1;
  REQUIRE(
      stateMachine->gamepadConnected(restingSnapshot(kDeviceId)) ==
      GamepadInputResult::success);
  stateMachine->advanceAndApply(0.0f);

  auto pressOrReleaseNeedsAdvance = [&](StandardGamepadButton button,
                                        float value) {
    const std::vector<GamepadInputChange> changes = {
        {GamepadInputChangeKind::button, static_cast<uint8_t>(button), value}};
    bool needsAdvance = false;
    CHECK(
        stateMachine->gamepadInputChanged(kDeviceId, changes, &needsAdvance) ==
        GamepadInputResult::success);
    stateMachine->advanceAndApply(0.0f);
    return needsAdvance;
  };

  // Nothing in either artboard listens to this button.
  CHECK_FALSE(pressOrReleaseNeedsAdvance(StandardGamepadButton::south, 1.f));
  CHECK_FALSE(pressOrReleaseNeedsAdvance(StandardGamepadButton::south, 0.f));

  CHECK_FALSE(
      pressOrReleaseNeedsAdvance(StandardGamepadButton::rightShoulder, 1.f));
  CHECK(pressOrReleaseNeedsAdvance(StandardGamepadButton::rightShoulder, 0.f));
}

TEST_CASE(
    "gamepad events a list row's listener receives report needing an advance",
    "[gamepad]")
{
  // `ListHost` lists one `Row`, which focuses itself and listens for the
  // south button's press.
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openStateMachine(
      "assets/gamepad_button_press_release.riv",
      file,
      artboard,
      "ListHost");

  constexpr int32_t kDeviceId = 1;
  REQUIRE(
      stateMachine->gamepadConnected(restingSnapshot(kDeviceId)) ==
      GamepadInputResult::success);
  stateMachine->advanceAndApply(0.0f);

  auto pressOrReleaseNeedsAdvance = [&](StandardGamepadButton button,
                                        float value) {
    const std::vector<GamepadInputChange> changes = {
        {GamepadInputChangeKind::button, static_cast<uint8_t>(button), value}};
    bool needsAdvance = false;
    CHECK(
        stateMachine->gamepadInputChanged(kDeviceId, changes, &needsAdvance) ==
        GamepadInputResult::success);
    stateMachine->advanceAndApply(0.0f);
    return needsAdvance;
  };

  // Nothing listens to this button.
  CHECK_FALSE(pressOrReleaseNeedsAdvance(StandardGamepadButton::east, 1.f));
  CHECK_FALSE(pressOrReleaseNeedsAdvance(StandardGamepadButton::east, 0.f));

  CHECK(pressOrReleaseNeedsAdvance(StandardGamepadButton::south, 1.f));
  CHECK_FALSE(pressOrReleaseNeedsAdvance(StandardGamepadButton::south, 0.f));
}

TEST_CASE(
    "gamepad disconnected rejects a device that is not connected",
    "[gamepad]")
{
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openStateMachine(
      "assets/listener_input_values.riv",
      file,
      artboard);

  bool needsAdvance = true;
  CHECK(
      stateMachine->gamepadDisconnected(/*deviceId=*/1, &needsAdvance) ==
      GamepadInputResult::unknownDevice);
  CHECK_FALSE(needsAdvance);

  REQUIRE(
      stateMachine->gamepadConnected(restingSnapshot(/*deviceId=*/1)) ==
      GamepadInputResult::success);
  CHECK(
      stateMachine->gamepadDisconnected(/*deviceId=*/1) ==
      GamepadInputResult::success);
  CHECK(stateMachine->testing_getGamepadSnapshot(1) == nullptr);

  // Disconnecting it a second time finds nothing to disconnect.
  needsAdvance = true;
  CHECK(
      stateMachine->gamepadDisconnected(/*deviceId=*/1, &needsAdvance) ==
      GamepadInputResult::unknownDevice);
  CHECK_FALSE(needsAdvance);
}

// The test asset carries Luau bytecode scripts, which only the Luau
// backend runs.
// assets/pointer_events_nested_artboards_in_solos.riv: a Solo whose timeline
// swaps "Nested-Artboard-Active" and "Nested-Artboard-Inactive". Imported
// deferring, the inactive one has no instance, and so no state machine
// instance, until the timeline first shows it.
TEST_CASE(
    "a gamepad event passes over a nested artboard not instanced yet",
    "[gamepad][deferredNested]")
{
  std::vector<uint8_t> bytes = ReadFile(
      "assets/pointer_events_nested_artboards_in_solos.riv");
  FileImportOptions options;
  options.testing_runtimeFlags = static_cast<uint8_t>(
      BackboardRuntimeFlags::deferCollapsedNestedArtboards);
  ImportResult result;
  auto file = File::import(
      bytes,
      &gNoOpFactory,
      &result,
      nullptr,
      nullptr,
      false,
      options);
  REQUIRE(result == ImportResult::success);
  // Instanced through the file, which gives the artboard the focus manager
  // a gamepad batch is submitted through.
  auto artboard = file->artboardDefault();
  auto inactive = artboard->find<NestedArtboard>("Nested-Artboard-Inactive");
  REQUIRE(inactive != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);
  REQUIRE(stateMachine != nullptr);
  stateMachine->advanceAndApply(0.0f);
  REQUIRE(inactive->artboardInstance() == nullptr);
  REQUIRE(inactive->nestedAnimations().size() == 1);
  auto nested = inactive->nestedAnimations()[0]->as<NestedStateMachine>();
  REQUIRE(nested->stateMachineInstance() == nullptr);

  WireBuilder press;
  press.header();
  press.connected(0);
  press.updateOne(0, GamepadInputChangeKind::button, 0, 1.f);
  CHECK(stateMachine->submitGamepadsFromBuffer(
      press.buf.data(),
      press.buf.size()));
  // The event neither reached into it nor instanced it.
  CHECK(inactive->artboardInstance() == nullptr);
  CHECK(nested->stateMachineInstance() == nullptr);

  // Shown, it has a state machine instance for the next event to reach.
  stateMachine->advanceAndApply(0.1f);
  REQUIRE(inactive->artboardInstance() != nullptr);
  REQUIRE(nested->stateMachineInstance() != nullptr);
  WireBuilder release;
  release.header();
  release.updateOne(0, GamepadInputChangeKind::button, 0, 0.f);
  release.updateOne(0, GamepadInputChangeKind::button, 0, 1.f);
  CHECK(stateMachine->submitGamepadsFromBuffer(
      release.buf.data(),
      release.buf.size()));
}

#ifdef WITH_RIVE_SCRIPTING_LUAU
TEST_CASE(
    "File loads and processes multiple types of gamepad inputs",
    "[gamepad]")
{
  SerializingFactory silver;
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  auto stateMachine = openReadyStateMachine(file, artboard, silver);

  REQUIRE(artboard != nullptr);

  silver.frameSize(artboard->width(), artboard->height());

  stateMachine->advanceAndApply(0.1f);
  auto renderer = silver.makeRenderer();
  artboard->draw(renderer.get());
  silver.addFrame();

  constexpr int32_t kDeviceId1 = 3;
  constexpr int32_t kDeviceId2 = 5;
  constexpr int32_t kDeviceId3 = 1;

  // connect device 1
  {
    WireBuilder wb;
    wb.header();
    wb.connected(kDeviceId1);
    CHECK(stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
    stateMachine->advanceAndApply(0.016f);
    artboard->draw(renderer.get());
  }

  // press button at index 0 on device 1
  {

    silver.addFrame();
    WireBuilder wb;
    wb.header();
    wb.updateOne(kDeviceId1, GamepadInputChangeKind::button, 0, 1.f);
    CHECK(stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
    stateMachine->advanceAndApply(0.016f);
    artboard->draw(renderer.get());
  }
  // connect device 2 and 3
  {
    silver.addFrame();
    WireBuilder wb;
    wb.header();
    wb.connected(kDeviceId2);
    wb.connected(kDeviceId3, 17, 4,
                 1); // Device 3 is not a standard mapping
    CHECK(stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
    stateMachine->advanceAndApply(0.016f);
    artboard->draw(renderer.get());
  }
  // submit button press on device 2 and 3
  {
    silver.addFrame();
    WireBuilder wb;
    wb.header();
    wb.updateOne(kDeviceId2, GamepadInputChangeKind::button, 2, 1.f);
    wb.updateOne(kDeviceId3, GamepadInputChangeKind::button, 2, 1.f);
    CHECK(stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
    stateMachine->advanceAndApply(0.016f);
    artboard->draw(renderer.get());
  }
  // submit axis change on device 1 and 2
  {

    for (auto i = 1; i < 10; i++)
    {
      silver.addFrame();
      WireBuilder wb;
      wb.header();
      wb.updateOne(kDeviceId1, GamepadInputChangeKind::axis, 0, i * 0.1f);
      wb.updateOne(kDeviceId2, GamepadInputChangeKind::axis, 1, i * -0.1f);
      CHECK(
          stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
      stateMachine->advanceAndApply(0.016f);
      artboard->draw(renderer.get());
    }
  }
  // disconnect device 3
  {
    silver.addFrame();
    WireBuilder wb;
    wb.header();
    wb.disconnected(kDeviceId3);
    CHECK(stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
    stateMachine->advanceAndApply(0.016f);
    artboard->draw(renderer.get());
  }
  // release button 0 of device 1
  {
    stateMachine->focusManager()->focusNext();
    silver.addFrame();
    WireBuilder wb;
    wb.header();
    wb.updateOne(kDeviceId1, GamepadInputChangeKind::button, 0, 0.f);
    CHECK(stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
    stateMachine->advanceAndApply(0.016f);
    artboard->draw(renderer.get());
  }
  // press button 0 of device 1
  {
    silver.addFrame();
    WireBuilder wb;
    wb.header();
    wb.updateOne(kDeviceId1, GamepadInputChangeKind::button, 0, 1.f);
    CHECK(stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
    stateMachine->advanceAndApply(0.016f);
    artboard->draw(renderer.get());
  }
  // Release button 0
  {
    silver.addFrame();
    WireBuilder wb;
    wb.header();
    wb.updateOne(kDeviceId1, GamepadInputChangeKind::button, 0, 0.f);
    CHECK(stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
    stateMachine->advanceAndApply(0.016f);
    artboard->draw(renderer.get());
  }
  {
    silver.addFrame();
    WireBuilder wb;
    wb.header();
    wb.updateOne(kDeviceId1, GamepadInputChangeKind::button, 1, 1.f);
    CHECK(stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
    stateMachine->advanceAndApply(0.016f);
    artboard->draw(renderer.get());
  }
  // Move left joystick x and y axis
  {
    silver.addFrame();
    WireBuilder wb;
    wb.header();
    wb.updateOne(kDeviceId1, GamepadInputChangeKind::axis, 0, 0.5f);
    wb.updateOne(kDeviceId1, GamepadInputChangeKind::axis, 1, 0.5f);
    CHECK(stateMachine->submitGamepadsFromBuffer(wb.buf.data(), wb.buf.size()));
    stateMachine->advanceAndApply(0.016f);
    artboard->draw(renderer.get());
  }

  CHECK(silver.matches("gamepad_test"));
}
#endif
