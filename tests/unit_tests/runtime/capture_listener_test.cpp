#ifdef WITH_RIVE_TEXT
#include <functional>
#include "rive/animation/listener_fire_event.hpp"
#include "rive/animation/listener_types/listener_input_type_keyboard.hpp"
#include "rive/animation/listener_types/listener_input_type_text.hpp"
#include "rive/animation/nested_state_machine.hpp"
#include "rive/animation/state_machine.hpp"
#include "rive/animation/state_machine_input_instance.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/animation/state_machine_listener.hpp"
#include "rive/artboard_component_list.hpp"
#include "rive/drawable_flag.hpp"
#include "rive/drawing_pass.hpp"
#include "rive/focus_data.hpp"
#include "rive/input/focus_manager.hpp"
#include "rive/layout/layout_component_style.hpp"
#include "rive/layout_component.hpp"
#include "rive/listener_phase.hpp"
#include "rive/nested_artboard.hpp"
#include "rive/text/cursor.hpp"
#include "rive/text/text_input.hpp"
#include "rive/viewmodel/viewmodel_instance_list.hpp"
#include "rive/viewmodel/viewmodel_instance_list_item.hpp"
#include "rive_file_reader.hpp"
#include "rive_testing.hpp"

using namespace rive;

// assets/capture_listeners.riv, source assets/rml/capture_listeners.rml. Every
// listener in it is in the normal phase; a test flips the ones it needs before
// instancing, since a state machine instance reads the phase once, when it
// registers its listeners. A capture press only claims with stopPropagation,
// so a test that needs a claim sets that too.
//
// In Host's space: Slot A spans x 20..240, y 20..68, holding Field A; Slot B
// spans x 20..240, y 88..136, holding Field B; the opaque Overlay covers
// x 130..240 of Slot B. A field's text input takes presses over x 30..55; the
// input is opaque, so a field's Viewport listeners only hear the pointer in
// the rest of the field.
//
// In List Host's space: List Slot spans x 20..240, y 20..68, holding a list of
// one Row; the opaque List Overlay covers x 130..240 of it. A second row, once
// added, sits under the first, at y 68..116.
//
// In Claims' space: Outer spans x 20..240, y 20..80, Inner x 20..220, y 20..60,
// and Leaf x 20..120, y 20..40.
namespace
{
const Vec2D kOnFieldAText(40.0f, 44.0f);
const Vec2D kOnFieldAViewport(100.0f, 44.0f);
const Vec2D kOnFieldBText(40.0f, 112.0f);
const Vec2D kOnFieldBViewport(100.0f, 112.0f);
const Vec2D kUnderOverlay(200.0f, 112.0f);
const Vec2D kOutsideSlots(270.0f, 112.0f);
const Vec2D kOnListRow(100.0f, 44.0f);
const Vec2D kUnderListOverlay(200.0f, 44.0f);
const Vec2D kOnSecondListRow(100.0f, 80.0f);
const Vec2D kOnLeaf(40.0f, 30.0f);

StateMachineListener* listenerNamed(
    File* file,
    const char* artboardName,
    const char* listenerName)
{
  auto artboard = file->artboard(artboardName);
  REQUIRE(artboard != nullptr);
  for (size_t m = 0; m < artboard->stateMachineCount(); m++)
  {
    auto machine = artboard->stateMachine(m);
    for (size_t i = 0; i < machine->listenerCount(); i++)
    {
      auto listener = machine->listener(i);
      if (listener->name() == listenerName)
      {
        return const_cast<StateMachineListener*>(listener);
      }
    }
  }
  FAIL("no listener named " << listenerName);
  return nullptr;
}

void capture(File* file, const char* artboardName, const char* listenerName)
{
  listenerNamed(file, artboardName, listenerName)
      ->phaseValue((uint32_t)ListenerPhase::capture);
}

// Lets a capture listener with a press type claim the press.
void stopPropagation(
    File* file,
    const char* artboardName,
    const char* listenerName)
{
  listenerNamed(file, artboardName, listenerName)
      ->listenerFlags((uint8_t)ListenerFlags::stopPropagation);
}

// Reports an opaque hit for its listener, as a scripted action calling hit()
// on its pointer event does.
class HitOpaqueAction : public ListenerFireEvent
{
public:
  void perform(StateMachineInstance*, const ListenerInvocation& invocation)
      const override
  {
    invocation.reportHit(HitResult::hitOpaque);
  }
};

// Reports `result` for a text event carrying anything past ASCII, as a
// scripted action filtering emoji with hit() does, and counts the text it
// sees.
class HitNonAsciiTextAction : public ListenerFireEvent
{
public:
  explicit HitNonAsciiTextAction(HitResult result = HitResult::hitOpaque)
      : m_result(result)
  {}
  void perform(StateMachineInstance*, const ListenerInvocation& invocation)
      const override
  {
    auto text = invocation.asTextInput();
    if (text == nullptr)
    {
      return;
    }
    seen++;
    for (unsigned char c : text->text)
    {
      if (c >= 0x80)
      {
        invocation.reportHit(m_result);
        return;
      }
    }
  }
  mutable int seen = 0;

private:
  HitResult m_result;
};

// Reports an opaque hit for presses of one key while enabled, as a script
// that hit()s a key's press, and only its press, does, and counts every
// event of that key it sees.
class HitKeyPressAction : public ListenerFireEvent
{
public:
  explicit HitKeyPressAction(Key key) : m_key(key) {}
  void perform(StateMachineInstance*, const ListenerInvocation& invocation)
      const override
  {
    auto key = invocation.asKeyboard();
    if (key == nullptr || key->key != m_key)
    {
      return;
    }
    seen++;
    if (enabled && key->isPressed && !key->isRepeat)
    {
      invocation.reportHit(HitResult::hitOpaque);
    }
  }
  bool enabled = true;
  mutable int seen = 0;

private:
  Key m_key;
};

template <typename T>
T* addAction(
    File* file,
    const char* artboardName,
    const char* listenerName,
    std::unique_ptr<T> action)
{
  T* raw = action.get();
  listenerNamed(file, artboardName, listenerName)
      ->addActionForTesting(std::move(action));
  return raw;
}

// Turns a listener into a text listener, keeping its actions, so the bool
// one sets still shows it ran, and adds `action` to it.
template <typename T>
T* textListener(
    File* file,
    const char* artboardName,
    const char* listenerName,
    std::unique_ptr<T> action)
{
  auto text = std::make_unique<ListenerInputTypeText>();
  text->listenerTypeValue((uint32_t)ListenerType::textInput);
  listenerNamed(file, artboardName, listenerName)
      ->replaceListenerInputTypeForTesting(0, std::move(text));
  return addAction(file, artboardName, listenerName, std::move(action));
}

// Turns a listener into one that takes any key, keeping its actions, and
// adds `action` to it.
template <typename T>
T* anyKeyListener(
    File* file,
    const char* artboardName,
    const char* listenerName,
    std::unique_ptr<T> action)
{
  auto keyboard = std::make_unique<ListenerInputTypeKeyboard>();
  keyboard->listenerTypeValue((uint32_t)ListenerType::keyboard);
  listenerNamed(file, artboardName, listenerName)
      ->replaceListenerInputTypeForTesting(0, std::move(keyboard));
  return addAction(file, artboardName, listenerName, std::move(action));
}

const char* const kEmoji = "\xF0\x9F\x98\x80";

struct Field
{
  StateMachineInstance* machine = nullptr;
  TextInput* input = nullptr;
  FocusData* focusData = nullptr;

  bool flag(const char* name) { return machine->getBool(name)->value(); }
  void flag(const char* name, bool value)
  {
    machine->getBool(name)->value(value);
  }
  uint32_t caret()
  {
    return input->rawTextInput()->cursor().end().codePointIndex();
  }
  void caret(uint32_t index)
  {
    input->rawTextInput()->cursor(Cursor::collapsed(CursorPosition(index)));
  }
};

struct HostScene
{
  std::unique_ptr<ArtboardInstance> artboard;
  std::unique_ptr<StateMachineInstance> machine;
  Field a;
  Field b;

  explicit HostScene(File* file)
  {
    artboard = file->artboardNamed("Host");
    REQUIRE(artboard != nullptr);
    machine = artboard->stateMachineAt(0);
    REQUIRE(machine != nullptr);
    a = field("Field A");
    b = field("Field B");
    // The first update builds the draw order; the next advance sorts the
    // hit components by it.
    machine->advanceAndApply(0.0f);
    machine->advanceAndApply(0.0f);
  }

  Field field(const char* name)
  {
    Field result;
    auto nested = artboard->find<NestedArtboard>(name);
    REQUIRE(nested != nullptr);
    REQUIRE(nested->nestedAnimations().size() == 1);
    result.machine = nested->nestedAnimations()[0]
                         ->as<NestedStateMachine>()
                         ->stateMachineInstance();
    REQUIRE(result.machine != nullptr);
    result.input = nested->artboardInstance()->objects<TextInput>().first();
    REQUIRE(result.input != nullptr);
    for (auto child : result.input->children())
    {
      if (child->is<FocusData>())
      {
        result.focusData = child->as<FocusData>();
      }
    }
    REQUIRE(result.focusData != nullptr);
    return result;
  }

  bool flag(const char* name) { return machine->getBool(name)->value(); }
  void flag(const char* name, bool value)
  {
    machine->getBool(name)->value(value);
  }

  void focus(Field& field)
  {
    machine->focusManager()->setFocus(field.focusData->focusNode());
    REQUIRE(field.input->isFocused());
  }

  bool press(Key key, KeyModifiers modifiers = KeyModifiers::none)
  {
    bool claimed = machine->keyInput(key, modifiers, true, false);
    machine->advanceAndApply(0.0f);
    return claimed;
  }

  bool release(Key key, KeyModifiers modifiers = KeyModifiers::none)
  {
    bool claimed = machine->keyInput(key, modifiers, false, false);
    machine->advanceAndApply(0.0f);
    return claimed;
  }

  bool repeat(Key key, KeyModifiers modifiers = KeyModifiers::none)
  {
    bool claimed = machine->keyInput(key, modifiers, true, true);
    machine->advanceAndApply(0.0f);
    return claimed;
  }

  bool type(const std::string& text)
  {
    bool claimed = machine->textInput(text);
    machine->advanceAndApply(0.0f);
    return claimed;
  }

  void click(Vec2D position, int pointerId = 0)
  {
    machine->pointerDown(position, pointerId);
    machine->pointerUp(position, pointerId);
    machine->advanceAndApply(0.0f);
  }
};
struct ListScene
{
  std::unique_ptr<ArtboardInstance> artboard;
  std::unique_ptr<StateMachineInstance> machine;
  rcp<ViewModelInstance> viewModel;
  ArtboardComponentList* list = nullptr;

  explicit ListScene(File* file)
  {
    artboard = file->artboardNamed("List Host");
    REQUIRE(artboard != nullptr);
    machine = artboard->stateMachineAt(0);
    REQUIRE(machine != nullptr);
    viewModel = file->createDefaultViewModelInstance(artboard.get());
    machine->bindViewModelInstance(viewModel);
    settle();
    list = artboard->find<ArtboardComponentList>("Rows");
    REQUIRE(list != nullptr);
    REQUIRE(list->itemCount() == 1);
  }

  void settle()
  {
    machine->advanceAndApply(0.0f);
    machine->advanceAndApply(0.0f);
  }

  void addRow(File* file)
  {
    auto item = make_rcp<ViewModelInstanceListItem>();
    item->viewModelInstance(file->createViewModelInstance("Row"));
    viewModel->propertyValue("rows")->as<ViewModelInstanceList>()->addItem(
        item);
    settle();
    REQUIRE(list->itemCount() == 2);
  }

  bool rowHovered(int index = 0)
  {
    auto row = list->stateMachineInstance(index);
    REQUIRE(row != nullptr);
    return row->getBool("rowHovered")->value();
  }
};
} // namespace

TEST_CASE(
    "the fixture's fields take keys and presses without capture",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  HostScene scene(file.get());
  CHECK(StateMachineInstance::liveCaptureMachines() == 0);

  // A press on a field's text focuses it. The input is opaque, so the slot
  // around it never hears the press: the case capture is for.
  scene.click(kOnFieldBText);
  CHECK(scene.b.input->isFocused());
  CHECK_FALSE(scene.flag("slotBPressed"));

  // Up reaches the input first: a single line moves its caret to the start
  // and claims the key, so the slot's traversal never runs.
  scene.b.caret(2);
  CHECK(scene.press(Key::up));
  CHECK(scene.b.input->isFocused());
  CHECK(scene.b.caret() == 0);
}

TEST_CASE(
    "a host capture key listener runs ahead of a nested input",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Host", "Slot B Up");
  HostScene scene(file.get());
  scene.focus(scene.b);
  scene.b.caret(2);

  // The slot's capture listener claims Up: focus moves to the previous
  // field, and the input keeps its caret and its text.
  CHECK(scene.press(Key::up));
  CHECK(scene.a.input->isFocused());
  CHECK_FALSE(scene.b.input->isFocused());
  CHECK(scene.b.caret() == 2);
  CHECK(scene.b.input->text() == "AB");
  // The input's own Up listener never saw it.
  CHECK_FALSE(scene.b.flag("fieldUp"));

  // Down has no capture listener and still goes to the input, whose single
  // line moves the caret to the end.
  scene.focus(scene.b);
  scene.b.caret(0);
  CHECK(scene.press(Key::down));
  CHECK(scene.b.input->isFocused());
  CHECK(scene.b.caret() == 2);
}

TEST_CASE("an outer capture key listener beats a nested one", "[capture]")
{
  SECTION("host and field both capture Up")
  {
    auto file = ReadRiveFile("assets/capture_listeners.riv");
    capture(file.get(), "Host", "Slot B Up");
    capture(file.get(), "Field", "Field Up");
    HostScene scene(file.get());
    scene.focus(scene.b);
    CHECK(scene.press(Key::up));
    CHECK(scene.a.input->isFocused());
    CHECK_FALSE(scene.b.flag("fieldUp"));
  }
  SECTION("only the field captures Up")
  {
    auto file = ReadRiveFile("assets/capture_listeners.riv");
    capture(file.get(), "Field", "Field Up");
    HostScene scene(file.get());
    scene.focus(scene.b);
    scene.b.caret(2);
    CHECK(scene.press(Key::up));
    // The field's listener ran and claimed the key, ahead of the input's
    // editing and of the slot's normal traversal.
    CHECK(scene.b.flag("fieldUp"));
    CHECK(scene.b.input->isFocused());
    CHECK(scene.b.caret() == 2);
  }
}

TEST_CASE(
    "a capture key listener on the release phase claims the press too",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Host", "Slot B Enter Release");
  HostScene scene(file.get());
  scene.focus(scene.b);

  // The press is claimed without firing: the field's own Enter listener
  // never hears it.
  CHECK(scene.press(Key::enter));
  CHECK_FALSE(scene.flag("slotBEnterReleased"));
  CHECK_FALSE(scene.b.flag("fieldEnter"));
  // The release fires it.
  CHECK(scene.release(Key::enter));
  CHECK(scene.flag("slotBEnterReleased"));
}

TEST_CASE("a text input's own editing runs once per key", "[capture]")
{
  // The fixture's font shapes some letter pairs as one cluster, so a
  // Backspace can take two letters. What one edit does is read off the
  // input itself, and two edits must do more.
  auto backspaced = [](int times) {
    auto file = ReadRiveFile("assets/capture_listeners.riv");
    HostScene scene(file.get());
    scene.b.input->text("ABCDEF");
    scene.machine->advanceAndApply(0.0f);
    scene.b.caret(6);
    for (int i = 0; i < times; i++)
    {
      scene.b.input->keyInput(Key::backspace, KeyModifiers::none, true, false);
    }
    return scene.b.input->text();
  };
  const std::string once = backspaced(1);
  REQUIRE(once != backspaced(2));

  auto file = ReadRiveFile("assets/capture_listeners.riv");
  HostScene scene(file.get());
  scene.b.input->text("ABCDEF");
  scene.machine->advanceAndApply(0.0f);
  scene.focus(scene.b);
  scene.b.caret(6);
  // Two match-any listeners opt the input in; it still edits once.
  CHECK(scene.press(Key::backspace));
  CHECK(scene.b.input->text() == once);
}

TEST_CASE(
    "a filtered key listener on a text input runs its actions",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  HostScene scene(file.get());
  scene.focus(scene.b);

  // A single line leaves Enter alone; the listener asked for it by name, so
  // it fires and claims it.
  CHECK(scene.press(Key::enter));
  CHECK(scene.b.flag("fieldEnter"));
  // Its release isn't the listener's phase and the input ignores releases,
  // so it bubbles on to the slot's Enter release listener.
  CHECK(scene.release(Key::enter));
  CHECK(scene.flag("slotBEnterReleased"));
}

TEST_CASE(
    "keys a text input leaves alone keep bubbling past match-any "
    "listeners",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  HostScene scene(file.get());
  scene.focus(scene.b);
  CHECK_FALSE(scene.press(Key::tab));
  CHECK_FALSE(scene.press(Key::escape));
  CHECK(scene.b.input->isFocused());
}

TEST_CASE(
    "a host capture press on a field's slot keeps it from the field",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Host", "Slot B Press");
  stopPropagation(file.get(), "Host", "Slot B Press");
  HostScene scene(file.get());
  CHECK(StateMachineInstance::liveCaptureMachines() == 1);
  scene.b.caret(2);

  // Hovering the field still reaches it.
  scene.machine->pointerMove(kOnFieldBViewport);
  CHECK(scene.b.flag("fieldHovered"));

  // The press fires the slot's listener and never reaches the field: no
  // focus, no caret.
  CHECK(scene.machine->pointerDown(kOnFieldBText) != HitResult::none);
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.flag("slotBPressed"));
  CHECK_FALSE(scene.b.input->isFocused());
  CHECK(scene.b.caret() == 2);

  // The rest of the gesture is the slot's too: dragging across the text
  // selects nothing, and leaving the field doesn't reach its exit listener.
  scene.machine->pointerMove(kOnFieldBViewport);
  scene.machine->pointerMove(kOutsideSlots);
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.b.caret() == 2);
  CHECK(scene.b.flag("fieldHovered"));

  // The release hands the field back, and its hover catches up with where
  // the pointer is.
  scene.machine->pointerUp(kOutsideSlots);
  scene.machine->advanceAndApply(0.0f);
  CHECK_FALSE(scene.b.flag("fieldHovered"));
  CHECK_FALSE(scene.b.input->isFocused());

  // A press outside the claiming slot reaches its field as usual: the
  // Viewport's listener focuses the input, and the slot's listener under it
  // fires too.
  scene.click(kOnFieldAViewport);
  CHECK(scene.a.input->isFocused());
  CHECK(scene.flag("slotAPressed"));
}

TEST_CASE("a capture press without stopPropagation only observes", "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Host", "Slot B Press");
  // An opaque target doesn't claim either: opacity keeps the press from what
  // is drawn below a hit, not from what is inside its target.
  if (GENERATE(false, true))
  {
    auto slot = file->artboard("Host")->find<LayoutComponent>("Slot B");
    REQUIRE(slot != nullptr);
    slot->drawableFlags(slot->drawableFlags() | (uint16_t)DrawableFlag::Opaque);
  }
  HostScene scene(file.get());

  // The slot's listener runs first and claims nothing, so the press goes on
  // to the field: its text input takes focus.
  CHECK(scene.machine->pointerDown(kOnFieldBText) != HitResult::none);
  scene.machine->pointerUp(kOnFieldBText);
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.flag("slotBPressed"));
  CHECK(scene.b.input->isFocused());
}

TEST_CASE(
    "a nested machine's capture listener runs under a host without one",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Field", "Viewport Down");
  stopPropagation(file.get(), "Field", "Viewport Down");
  HostScene scene(file.get());
  // The user left the caret at the start, where focus coming back keeps it.
  scene.focus(scene.b);
  CHECK(scene.press(Key::up));
  REQUIRE(scene.b.caret() == 0);
  scene.machine->clearFocus();

  // The field's Viewport claims the press on its text: its own action
  // focuses the input, and the input's built-in press handling never runs,
  // so the caret stays put.
  scene.click(kOnFieldBText);
  CHECK(scene.b.input->isFocused());
  CHECK(scene.b.caret() == 0);
}

TEST_CASE("a capture press that moves focus keeps it", "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Field", "Viewport Down");
  HostScene scene(file.get());
  // Field B's whitespace, outside its input: the capture listener focuses
  // the input, and the press that did it doesn't blur it.
  scene.click(kOnFieldBViewport);
  CHECK(scene.b.input->isFocused());
  // A later press outside the input still does.
  scene.click(kOutsideSlots);
  CHECK_FALSE(scene.b.input->isFocused());
}

TEST_CASE("a capture move listener leaves nested hover alone", "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Host", "Slot B Move");
  HostScene scene(file.get());

  scene.machine->pointerMove(kOnFieldBViewport);
  CHECK(scene.flag("slotBMoved"));
  CHECK(scene.b.flag("fieldHovered"));
  scene.machine->pointerMove(kOutsideSlots);
  CHECK_FALSE(scene.b.flag("fieldHovered"));

  // Without a press type it claims nothing.
  scene.click(kOnFieldBText);
  CHECK(scene.b.input->isFocused());
}

TEST_CASE("an opaque overlay above a capture target shields it", "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Host", "Slot B Press");
  HostScene scene(file.get());

  scene.click(kUnderOverlay);
  CHECK(scene.flag("overlayPressed"));
  CHECK_FALSE(scene.flag("slotBPressed"));

  scene.click(kOnFieldBViewport);
  CHECK(scene.flag("slotBPressed"));
}

// Overlay's own opacity is cleared, so only the hit() its capture press
// reports can shield what is drawn under it: capture listeners that run after
// it, on the host and in the nested machines.
TEST_CASE("a capture listener's hit() shields what is drawn below", "[capture]")
{
  const bool reportsHit = GENERATE(false, true);
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  auto overlay = file->artboard("Host")->find<LayoutComponent>("Overlay");
  REQUIRE(overlay != nullptr);
  overlay->drawableFlags(
      overlay->drawableFlags() & ~(uint16_t)DrawableFlag::Opaque);
  capture(file.get(), "Host", "Overlay Press");
  if (reportsHit)
  {
    listenerNamed(file.get(), "Host", "Overlay Press")
        ->addActionForTesting(std::make_unique<HitOpaqueAction>());
  }

  SECTION("a sibling's capture listener")
  {
    capture(file.get(), "Host", "Slot B Press");
    HostScene scene(file.get());
    HitResult result = scene.machine->pointerDown(kUnderOverlay);
    scene.machine->pointerUp(kUnderOverlay);
    scene.machine->advanceAndApply(0.0f);
    CHECK(scene.flag("overlayPressed"));
    CHECK(scene.flag("slotBPressed") == !reportsHit);
    if (reportsHit)
    {
      CHECK(result == HitResult::hitOpaque);
    }
  }
  SECTION("a nested machine's capture listener")
  {
    capture(file.get(), "Field", "Viewport Down");
    HostScene scene(file.get());
    scene.click(kUnderOverlay);
    CHECK(scene.flag("overlayPressed"));
    CHECK(scene.b.input->isFocused() == !reportsHit);
  }
}

// Slot B moved onto Slot A, so Field B lies under Field A: a hit() reported in
// Field A's capture phase shields Field B's capture listeners and the host's
// targets below, as one reported on the host does.
TEST_CASE(
    "a nested capture listener's hit() shields the hosts drawn below it",
    "[capture]")
{
  const bool reportsHit = GENERATE(false, true);
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  auto slotB = file->artboard("Host")->find<LayoutComponentStyle>(
      "Slot B Style");
  REQUIRE(slotB != nullptr);
  slotB->positionTypeValue(2); // absolute
  slotB->positionLeft(20.0f);
  slotB->positionTop(20.0f);
  slotB->positionLeftUnitsValue(1); // points
  slotB->positionTopUnitsValue(1);
  capture(file.get(), "Field", "Viewport Down");
  if (reportsHit)
  {
    listenerNamed(file.get(), "Field", "Viewport Down")
        ->addActionForTesting(std::make_unique<HitOpaqueAction>());
  }
  HostScene scene(file.get());
  HitResult result = scene.machine->pointerDown(kOnFieldAViewport);
  scene.machine->pointerUp(kOnFieldAViewport);
  scene.machine->advanceAndApply(0.0f);
  // Field A draws on top, so its capture listener runs first and focuses its
  // input. Without the hit(), Field B's runs after it and takes the focus.
  CHECK(scene.a.input->isFocused() == reportsHit);
  CHECK(scene.b.input->isFocused() == !reportsHit);
  if (reportsHit)
  {
    CHECK(result == HitResult::hitOpaque);
    // The normal phase is shielded too: the slots under Field A miss it.
    CHECK_FALSE(scene.flag("slotAPressed"));
    CHECK_FALSE(scene.flag("slotBPressed"));
  }
}

TEST_CASE(
    "an overlay in a lower drawing pass doesn't shield a capture target",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Host", "Slot B Press");
  HostScene scene(file.get());
  auto overlay = scene.artboard->find<Drawable>("Overlay");
  REQUIRE(overlay != nullptr);

  // Drawn after Slot B but in a lower pass, the overlay is under it.
  overlay->drawingPass(-1);
  scene.machine->advanceAndApply(0.0f);
  scene.click(kUnderOverlay);
  CHECK(scene.flag("slotBPressed"));
}

TEST_CASE("cancelling a capture claim does not synthesize hover", "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Host", "Slot B Press");
  stopPropagation(file.get(), "Host", "Slot B Press");
  HostScene scene(file.get());
  scene.machine->pointerDown(kOnFieldBText, 1);
  scene.machine->advanceAndApply(0.0f);
  REQUIRE(scene.flag("slotBPressed"));
  scene.b.flag("fieldHovered", false);
  scene.machine->pointerCancel(kOnFieldBViewport, 1);
  CHECK_FALSE(scene.b.flag("fieldHovered"));
  scene.machine->pointerMove(kOnFieldBViewport, 0, 1);
  CHECK(scene.b.flag("fieldHovered"));
}

TEST_CASE("a capture claim holds one pointer only", "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Host", "Slot B Press");
  stopPropagation(file.get(), "Host", "Slot B Press");
  HostScene scene(file.get());
  scene.b.caret(2);

  // Pointer 1 presses Field B and is claimed.
  scene.machine->pointerDown(kOnFieldBText, 1);
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.flag("slotBPressed"));
  CHECK_FALSE(scene.b.input->isFocused());

  // Pointer 2 still reaches Field B: hovering it runs the field's enter.
  scene.b.flag("fieldHovered", false);
  scene.machine->pointerMove(kOnFieldBViewport, 0, 2);
  CHECK(scene.b.flag("fieldHovered"));
  // ... and pressing Field A focuses it.
  scene.click(kOnFieldAText, 2);
  CHECK(scene.a.input->isFocused());

  // Pointer 2's events didn't hand pointer 1's gesture back to Field B.
  scene.machine->pointerMove(kOnFieldBViewport, 0, 1);
  scene.machine->pointerUp(kOnFieldBViewport, 1);
  scene.machine->advanceAndApply(0.0f);
  CHECK_FALSE(scene.b.input->isFocused());
  CHECK(scene.b.caret() == 2);
}

TEST_CASE(
    "a press with another button keeps the first button's claim",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Host", "Slot B Press");
  stopPropagation(file.get(), "Host", "Slot B Press");
  HostScene scene(file.get());

  // Primary presses Field B and is claimed. Secondary joins it, and lets go
  // first: neither says the primary press lost its release.
  scene.machine->pointerDown(kOnFieldBText, 0, PointerButton::primary);
  scene.machine->pointerDown(kOnFieldBText, 0, PointerButton::secondary);
  scene.machine->pointerUp(kOnFieldBText, 0, PointerButton::secondary);
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.flag("slotBPressed"));
  scene.machine->pointerMove(kOnFieldBViewport);
  scene.machine->advanceAndApply(0.0f);
  CHECK_FALSE(scene.b.flag("fieldHovered"));
  CHECK_FALSE(scene.b.input->isFocused());

  // The primary release hands the field back.
  scene.machine->pointerUp(kOnFieldBViewport, 0, PointerButton::primary);
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.b.flag("fieldHovered"));
}

TEST_CASE("a capture drag's release stays off the claimed field", "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  {
    // In the normal phase, a release on the field reaches its up listener.
    HostScene scene(file.get());
    scene.click(kOnFieldAViewport);
    REQUIRE(scene.a.flag("fieldReleased"));
  }
  capture(file.get(), "Host", "Slot A Drag");
  stopPropagation(file.get(), "Host", "Slot A Drag");
  HostScene scene(file.get());
  const Vec2D dragged = kOnFieldAViewport + Vec2D(5.0f, 0.0f);
  scene.machine->pointerDown(kOnFieldAViewport);
  scene.machine->pointerMove(dragged);
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.flag("slotADragged"));

  // The release ends the drag, which turns the slot's machine back on, but
  // the claim holds through the release itself.
  scene.machine->pointerUp(dragged);
  scene.machine->advanceAndApply(0.0f);
  CHECK_FALSE(scene.a.flag("fieldReleased"));
  // Then the field's hover catches up with the pointer.
  CHECK(scene.a.flag("fieldHovered"));
}

TEST_CASE(
    "a capture drag released under an outside host's pass leaves its event "
    "alive",
    "[capture][drawing_pass]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Host", "Slot A Drag");
  stopPropagation(file.get(), "Host", "Slot A Drag");
  HostScene scene(file.get());
  // As the editor's Dart root walks it, a pass named for each event. The
  // release ends the drag while the event is still beginning, and the move
  // that follows used to end that event under it.
  auto hosted = [&](const std::function<void()>& send) {
    auto dispatch = StateMachineInstance::beginHostHitDispatch();
    StateMachineInstance::hostHitPass(0, dispatch);
    send();
    StateMachineInstance::hostHitPass(drawing_pass::none, 0);
  };
  const Vec2D dragged = kOnFieldAViewport + Vec2D(5.0f, 0.0f);
  hosted([&] { scene.machine->pointerDown(kOnFieldAViewport); });
  hosted([&] { scene.machine->pointerMove(dragged); });
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.flag("slotADragged"));
  hosted([&] { scene.machine->pointerUp(dragged); });
  scene.machine->advanceAndApply(0.0f);
  // Later events still arrive.
  hosted([&] { scene.machine->pointerMove(kOnFieldAViewport); });
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.a.flag("fieldHovered"));
}

TEST_CASE(
    "a host claim holds while something drawn above covers the field",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Host", "Slot B Press");
  stopPropagation(file.get(), "Host", "Slot B Press");
  SECTION("the field's own listeners") {}
  SECTION("a capture listener in the field")
  {
    capture(file.get(), "Field", "Viewport Enter");
  }
  HostScene scene(file.get());

  scene.machine->pointerDown(kOnFieldBViewport);
  scene.machine->advanceAndApply(0.0f);
  REQUIRE(scene.flag("slotBPressed"));
  // Under the opaque Overlay, which covers Field B and so sends it an exit,
  // and back. The press is still held, so the claim still is.
  scene.machine->pointerMove(kUnderOverlay);
  scene.machine->pointerMove(kOnFieldBViewport);
  scene.machine->advanceAndApply(0.0f);
  CHECK_FALSE(scene.b.flag("fieldHovered"));
  CHECK_FALSE(scene.b.input->isFocused());

  scene.machine->pointerUp(kOnFieldBViewport);
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.b.flag("fieldHovered"));
}

TEST_CASE(
    "a host claim holds while something drawn above covers a list row",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  {
    // Without a claim, the overlay covering the row is the row's exit.
    ListScene scene(file.get());
    scene.machine->pointerMove(kOnListRow);
    REQUIRE(scene.rowHovered());
    scene.machine->pointerMove(kUnderListOverlay);
    REQUIRE_FALSE(scene.rowHovered());
  }
  capture(file.get(), "List Host", "List Slot Press");
  stopPropagation(file.get(), "List Host", "List Slot Press");
  ListScene scene(file.get());
  scene.machine->pointerDown(kOnListRow);
  scene.machine->advanceAndApply(0.0f);
  REQUIRE(scene.machine->getBool("listSlotPressed")->value());
  scene.machine->pointerMove(kUnderListOverlay);
  scene.machine->pointerMove(kOnListRow);
  scene.machine->advanceAndApply(0.0f);
  CHECK_FALSE(scene.rowHovered());

  scene.machine->pointerUp(kOnListRow);
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.rowHovered());
}

TEST_CASE(
    "an outer claim for another button keeps what an inner one held",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  capture(file.get(), "Claims", "Outer Secondary Press");
  capture(file.get(), "Claims", "Inner Press");
  capture(file.get(), "Claims", "Leaf Move");
  stopPropagation(file.get(), "Claims", "Outer Secondary Press");
  stopPropagation(file.get(), "Claims", "Inner Press");
  auto artboard = file->artboardNamed("Claims");
  REQUIRE(artboard != nullptr);
  auto machine = artboard->stateMachineAt(0);
  machine->advanceAndApply(0.0f);
  machine->advanceAndApply(0.0f);
  auto flag = [&](const char* name) { return machine->getBool(name)->value(); };

  // Primary claims Inner, which turns Leaf's capture listener off; then
  // secondary claims Outer, which covers Leaf too.
  machine->pointerDown(kOnLeaf, 0, PointerButton::primary);
  machine->pointerDown(kOnLeaf, 0, PointerButton::secondary);
  machine->advanceAndApply(0.0f);
  REQUIRE(flag("innerPressed"));
  REQUIRE(flag("outerPressed"));

  // Letting go of primary ends Inner's claim, but Outer's still holds Leaf.
  machine->pointerUp(kOnLeaf, 0, PointerButton::primary);
  machine->pointerMove(kOnLeaf + Vec2D(5.0f, 0.0f));
  machine->advanceAndApply(0.0f);
  CHECK_FALSE(flag("leafMoved"));

  machine->pointerUp(kOnLeaf, 0, PointerButton::secondary);
  machine->pointerMove(kOnLeaf);
  machine->advanceAndApply(0.0f);
  CHECK(flag("leafMoved"));
}

TEST_CASE(
    "a nested machine's own release leaves its host's claim in place",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  // Primary is claimed inside Field B by its Viewport, then secondary by
  // the host's Slot B, which turns the whole field off.
  capture(file.get(), "Field", "Viewport Down");
  capture(file.get(), "Host", "Slot B Secondary Press");
  stopPropagation(file.get(), "Field", "Viewport Down");
  stopPropagation(file.get(), "Host", "Slot B Secondary Press");
  HostScene scene(file.get());
  scene.machine->pointerDown(kOnFieldBViewport, 0, PointerButton::primary);
  scene.machine->pointerDown(kOnFieldBViewport, 0, PointerButton::secondary);
  scene.machine->advanceAndApply(0.0f);
  REQUIRE(scene.flag("slotBSecondaryPressed"));

  // The field's primary release ends its own claim, not the host's.
  scene.machine->pointerUp(kOnFieldBViewport, 0, PointerButton::primary);
  scene.machine->pointerMove(kOnFieldBViewport + Vec2D(5.0f, 0.0f));
  scene.machine->advanceAndApply(0.0f);
  CHECK_FALSE(scene.b.flag("fieldHovered"));

  scene.machine->pointerUp(kOnFieldBViewport, 0, PointerButton::secondary);
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.b.flag("fieldHovered"));
}

TEST_CASE("a list row added during a claim is under it too", "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  {
    // Without a claim, the new row hears the pointer.
    ListScene scene(file.get());
    scene.addRow(file.get());
    scene.machine->pointerMove(kOnSecondListRow);
    REQUIRE(scene.rowHovered(1));
  }
  capture(file.get(), "List Host", "List Slot Press");
  stopPropagation(file.get(), "List Host", "List Slot Press");
  ListScene scene(file.get());
  scene.machine->pointerDown(kOnListRow);
  scene.machine->advanceAndApply(0.0f);
  REQUIRE(scene.machine->getBool("listSlotPressed")->value());

  scene.addRow(file.get());
  scene.machine->pointerMove(kOnSecondListRow);
  scene.machine->advanceAndApply(0.0f);
  CHECK_FALSE(scene.rowHovered(1));

  scene.machine->pointerUp(kOnSecondListRow);
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.rowHovered(1));
}

TEST_CASE(
    "pointer dispatch skips the capture phase while nothing captures",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  HostScene scene(file.get());
  REQUIRE(StateMachineInstance::liveCaptureMachines() == 0);

  auto visits = StateMachineInstance::sm_capturePassVisits;
  scene.machine->pointerMove(kOnFieldBViewport);
  scene.click(kOnFieldBText);
  scene.machine->pointerExit(kOutsideSlots);
  CHECK(StateMachineInstance::sm_capturePassVisits == visits);

  // Another file's machine with a capture listener doesn't turn it on for
  // a tree without one.
  auto captureFile = ReadRiveFile("assets/capture_listeners.riv");
  capture(captureFile.get(), "Host", "Slot B Move");
  HostScene captureScene(captureFile.get());
  REQUIRE(StateMachineInstance::liveCaptureMachines() == 1);
  visits = StateMachineInstance::sm_capturePassVisits;
  scene.machine->pointerMove(kOnFieldBViewport);
  scene.click(kOnFieldBText);
  CHECK(StateMachineInstance::sm_capturePassVisits == visits);

  // In the tree that has one, the pass runs, and only reaches the machines
  // that capture: the nested fields have no capture listener.
  visits = StateMachineInstance::sm_capturePassVisits;
  captureScene.machine->pointerMove(kOnFieldBViewport);
  CHECK(StateMachineInstance::sm_capturePassVisits == visits + 1);
}
TEST_CASE(
    "a host capture text listener's hit() keeps emoji from a nested input",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  auto action = textListener(
      file.get(),
      "Host",
      "Slot B Enter Release",
      std::make_unique<HitNonAsciiTextAction>());
  capture(file.get(), "Host", "Slot B Enter Release");
  HostScene scene(file.get());
  scene.focus(scene.b);
  scene.b.caret(2);

  // Text the action lets through is only watched: the input inserts it.
  CHECK(scene.type("c"));
  CHECK(scene.b.input->text() == "ABc");
  CHECK(scene.flag("slotBEnterReleased"));

  // An emoji is claimed in the capture phase, so the input never sees it.
  scene.flag("slotBEnterReleased", false);
  CHECK(scene.type(kEmoji));
  CHECK(scene.b.input->text() == "ABc");
  CHECK(scene.flag("slotBEnterReleased"));

  // A paste is one string: one emoji keeps all of it out.
  CHECK(scene.type(std::string("d") + kEmoji + "e"));
  CHECK(scene.b.input->text() == "ABc");
  CHECK(action->seen == 3);
}

TEST_CASE("a capture text listener's hit(true) only watches", "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  textListener(
      file.get(),
      "Host",
      "Slot B Enter Release",
      std::make_unique<HitNonAsciiTextAction>(HitResult::hit));
  capture(file.get(), "Host", "Slot B Enter Release");
  HostScene scene(file.get());
  scene.focus(scene.b);
  scene.b.caret(2);
  CHECK(scene.type(kEmoji));
  CHECK(scene.b.input->text() == std::string("AB") + kEmoji);
  CHECK(scene.flag("slotBEnterReleased"));
}

TEST_CASE(
    "a host text listener in the normal phase never sees what the input "
    "took",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  auto action = textListener(
      file.get(),
      "Host",
      "Slot B Enter Release",
      std::make_unique<HitNonAsciiTextAction>());
  HostScene scene(file.get());
  scene.focus(scene.b);
  scene.b.caret(2);
  // The input inserts first and claims the text, so the bubble stops there:
  // why stopping text before an input takes a capture listener.
  CHECK(scene.type(kEmoji));
  CHECK(scene.b.input->text() == std::string("AB") + kEmoji);
  CHECK_FALSE(scene.flag("slotBEnterReleased"));
  CHECK(action->seen == 0);
}

TEST_CASE(
    "a capture text listener on the input itself runs before its insert",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  addAction(
      file.get(),
      "Field",
      "Focus Listener",
      std::make_unique<HitNonAsciiTextAction>());
  capture(file.get(), "Field", "Focus Listener");
  HostScene scene(file.get());
  scene.focus(scene.b);
  scene.b.caret(2);
  CHECK(scene.type(kEmoji));
  CHECK(scene.b.input->text() == "AB");
  CHECK(scene.type("c"));
  CHECK(scene.b.input->text() == "ABc");
}

TEST_CASE(
    "text listeners on a text input run their actions and it inserts once",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  auto first = addAction(
      file.get(),
      "Field",
      "Focus Listener",
      std::make_unique<HitNonAsciiTextAction>(HitResult::none));
  auto second = addAction(
      file.get(),
      "Field",
      "Second Focus Listener",
      std::make_unique<HitNonAsciiTextAction>(HitResult::none));
  HostScene scene(file.get());
  scene.focus(scene.b);
  scene.b.caret(2);
  CHECK(scene.type("c"));
  CHECK(scene.b.input->text() == "ABc");
  CHECK(first->seen == 1);
  CHECK(second->seen == 1);
}

TEST_CASE(
    "a match-any capture key listener claims whole keystrokes it hit()s",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  auto action = addAction(
      file.get(),
      "Field",
      "Focus Listener",
      std::make_unique<HitKeyPressAction>(Key::backspace));
  capture(file.get(), "Field", "Focus Listener");
  HostScene scene(file.get());
  scene.focus(scene.b);
  scene.b.caret(2);

  // The press is hit, and its repeat and release, which the action leaves
  // alone, stay away from the input too.
  CHECK(scene.press(Key::backspace));
  CHECK(scene.b.input->text() == "AB");
  CHECK(scene.repeat(Key::backspace));
  CHECK(scene.b.input->text() == "AB");
  CHECK(scene.release(Key::backspace));

  // A key the action doesn't hit is only watched: the input moves its caret.
  CHECK(scene.press(Key::left));
  CHECK(scene.b.caret() == 1);
  CHECK(scene.release(Key::left) == false);

  // The next press of the key is decided afresh.
  action->enabled = false;
  scene.b.caret(2);
  CHECK(scene.press(Key::backspace));
  CHECK(scene.b.input->text() != "AB");
}

TEST_CASE(
    "a keystroke a host hit()s stays away from capture listeners inside it",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  auto host = anyKeyListener(
      file.get(),
      "Host",
      "Slot B Enter Release",
      std::make_unique<HitKeyPressAction>(Key::backspace));
  capture(file.get(), "Host", "Slot B Enter Release");
  auto inner = addAction(
      file.get(),
      "Field",
      "Focus Listener",
      std::make_unique<HitKeyPressAction>(Key::backspace));
  inner->enabled = false;
  capture(file.get(), "Field", "Focus Listener");
  HostScene scene(file.get());
  scene.focus(scene.b);
  scene.b.caret(2);

  // The host hit()s the press, so the field's capture listener never sees
  // it, nor the repeat and release the host's action leaves alone. The
  // host's own listener still watches them.
  CHECK(scene.press(Key::backspace));
  CHECK(scene.repeat(Key::backspace));
  CHECK(scene.release(Key::backspace));
  CHECK(host->seen == 3);
  CHECK(inner->seen == 0);
  CHECK(scene.b.input->text() == "AB");

  // Once the host lets a press through, the field sees the whole keystroke.
  host->enabled = false;
  CHECK(scene.press(Key::backspace));
  CHECK(scene.release(Key::backspace) == false);
  CHECK(host->seen == 5);
  CHECK(inner->seen == 2);
  CHECK(scene.b.input->text() == "A");
}

// An instance can hold its file's last reference: an editor swapping in a
// rebuilt file lets the old one go while a view still holds an artboard of
// it. The instance used to release the file before ~Artboard deleted its
// nested artboards, whose state machines' KeyboardListenerGroups then read
// the freed StateMachineListeners (a SIGSEGV in the Rive editor; ASan here).
TEST_CASE(
    "an instance keeps its file until its nested machines are gone",
    "[capture]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  auto host = file->artboardNamed("Host");
  REQUIRE(host != nullptr);
  auto nested = host->find<NestedArtboard>("Field A");
  REQUIRE(nested != nullptr);
  REQUIRE(nested->nestedAnimations().size() == 1);
  REQUIRE(
      nested->nestedAnimations()[0]
          ->as<NestedStateMachine>()
          ->stateMachineInstance() != nullptr);
  host->advance(0.0f);

  const File* raw = file.get();
  file = nullptr;
  CHECK(host->file().get() == raw);
  host = nullptr;
}

namespace
{
// Field B with its viewport, where its hover listeners are, raised to pass 1
// above the overlay, and its text left in pass 0: the field's machine takes
// each pointer event in both passes.
NestedArtboard* raiseFieldB(HostScene& scene)
{
  auto nested = scene.artboard->find<NestedArtboard>("Field B");
  REQUIRE(nested != nullptr);
  auto instance = nested->artboardInstance();
  auto viewport = instance->find<Drawable>("Viewport");
  auto text = instance->find<Drawable>("Text Container");
  REQUIRE(viewport != nullptr);
  REQUIRE(text != nullptr);
  viewport->drawingPass(1);
  text->drawingPass(0);
  scene.machine->advanceAndApply(0.0f);
  REQUIRE(
      instance->contentDrawingPasses() ==
      (drawing_pass::bit(0) | drawing_pass::bit(1)));
  return nested;
}
} // namespace

TEST_CASE(
    "a field raised above the overlay keeps its hover in a lower pass",
    "[hittest][drawing_pass]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  HostScene scene(file.get());
  scene.machine->pointerMove(kUnderOverlay);
  REQUIRE_FALSE(scene.b.flag("fieldHovered"));

  // Each move reaches the viewport in pass 1, then finds the field covered
  // by the overlay in pass 0: what it hovered in pass 1 stays hovered.
  raiseFieldB(scene);
  for (float x : {190.0f, 200.0f, 210.0f})
  {
    INFO("x " << x);
    scene.machine->pointerMove(Vec2D(x, 112.0f));
    CHECK(scene.b.flag("fieldHovered"));
  }
  scene.machine->pointerMove(kOutsideSlots);
  CHECK_FALSE(scene.b.flag("fieldHovered"));
}

TEST_CASE(
    "a field that scopes its passes stays under the overlay",
    "[hittest][drawing_pass]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  HostScene scene(file.get());
  auto nested = raiseFieldB(scene);
  nested->scopesDrawingPasses(true);
  // Slot A, away from the pointer, in a pass of its own: the host walks a
  // pass at a time, and names pass 0 as it reaches the field.
  auto slotA = scene.artboard->find<Drawable>("Slot A");
  REQUIRE(slotA != nullptr);
  slotA->drawingPass(2);
  scene.machine->advanceAndApply(0.0f);
  // The field is hit whole in its own pass, 0, under the overlay. Its
  // viewport's pass orders it within the field only.
  CHECK(nested->drawingPasses() == drawing_pass::bit(0));

  // Beside the overlay its own walk still reaches the viewport.
  scene.machine->pointerMove(kOnFieldBViewport);
  CHECK(scene.b.flag("fieldHovered"));
  scene.machine->pointerMove(kUnderOverlay);
  CHECK_FALSE(scene.b.flag("fieldHovered"));

  // Unscoped, the raised viewport takes the pointer under the overlay.
  nested->scopesDrawingPasses(false);
  scene.machine->advanceAndApply(0.0f);
  scene.machine->pointerMove(kUnderOverlay);
  CHECK(scene.b.flag("fieldHovered"));
}

TEST_CASE(
    "an outside host keeps a raised field's hover in a lower pass",
    "[hittest][drawing_pass]")
{
  // As the editor's Dart root walks it: each pass named, and a hover exit for
  // the pass the overlay covers the field in.
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  HostScene scene(file.get());
  auto nested = raiseFieldB(scene);
  Vec2D local;
  bool offMesh = false;
  REQUIRE(nested->worldToLocal(kUnderOverlay, &local, &offMesh));

  for (int i = 0; i < 3; i++)
  {
    INFO("move " << i);
    auto dispatch = StateMachineInstance::beginHostHitDispatch();
    StateMachineInstance::hostHitPass(1, dispatch);
    scene.b.machine->pointerMove(local);
    StateMachineInstance::hostHitPass(0, dispatch);
    scene.b.machine->hoverExit(local);
    StateMachineInstance::hostHitPass(drawing_pass::none, 0);
    CHECK(scene.b.flag("fieldHovered"));
  }

  // Covered in both of its passes, the field loses it.
  auto dispatch = StateMachineInstance::beginHostHitDispatch();
  StateMachineInstance::hostHitPass(1, dispatch);
  scene.b.machine->hoverExit(local);
  StateMachineInstance::hostHitPass(0, dispatch);
  scene.b.machine->hoverExit(local);
  StateMachineInstance::hostHitPass(drawing_pass::none, 0);
  CHECK_FALSE(scene.b.flag("fieldHovered"));
}

TEST_CASE(
    "list rows raised above the overlay hear the pointer under it",
    "[hittest][drawing_pass]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  ListScene scene(file.get());
  scene.machine->pointerMove(kUnderListOverlay);
  REQUIRE_FALSE(scene.rowHovered());

  scene.list->drawingPass(1);
  scene.settle();
  scene.machine->pointerMove(kOnListRow);
  CHECK(scene.rowHovered());
  scene.machine->pointerMove(kUnderListOverlay);
  CHECK(scene.rowHovered());
  // Not opaque, the row lets the press through to the overlay.
  scene.machine->pointerDown(kUnderListOverlay);
  CHECK(scene.machine->getBool("listOverlayPressed")->value());

  // Back under the overlay, the row is covered.
  scene.list->drawingPass(drawing_pass::autoValue);
  scene.settle();
  scene.machine->pointerMove(kUnderListOverlay);
  CHECK_FALSE(scene.rowHovered());
}

TEST_CASE(
    "a row whose artboard scopes its passes stays under the overlay",
    "[hittest][drawing_pass]")
{
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  ListScene scene(file.get());
  scene.addRow(file.get());
  // Both rows' content raised above the overlay. The second row, away from
  // the pointer, keeps the host walking a pass at a time.
  for (int i = 0; i < 2; i++)
  {
    auto row = scene.list->artboardInstance(i);
    REQUIRE(row != nullptr);
    for (auto drawable : row->find<Drawable>())
    {
      if (drawable != row)
      {
        drawable->drawingPass(1);
      }
    }
  }
  scene.settle();
  scene.machine->pointerMove(kUnderListOverlay);
  CHECK(scene.rowHovered());

  // The first row's artboard scopes its passes: it's hit whole in the list's
  // pass, 0, under the overlay. Beside the overlay its own walk still
  // reaches its raised content.
  scene.list->artboardInstance(0)->scopesDrawingPasses(true);
  scene.settle();
  scene.machine->pointerMove(kOutsideSlots);
  REQUIRE_FALSE(scene.rowHovered());
  scene.machine->pointerMove(kOnListRow);
  CHECK(scene.rowHovered());
  scene.machine->pointerMove(kUnderListOverlay);
  CHECK_FALSE(scene.rowHovered());
}

TEST_CASE("a button query follows drawing passes", "[hittest][drawing_pass]")
{
  // Slot B listens to the secondary button; the opaque overlay over it
  // doesn't.
  auto file = ReadRiveFile("assets/capture_listeners.riv");
  HostScene scene(file.get());
  const auto secondary = PointerButton::secondary;
  CHECK(scene.machine->listensToButtonAt(kOnFieldBViewport, secondary));
  CHECK_FALSE(scene.machine->listensToButtonAt(kUnderOverlay, secondary));

  // In a lower pass, the overlay is under the slot.
  auto overlay = scene.artboard->find<Drawable>("Overlay");
  REQUIRE(overlay != nullptr);
  overlay->drawingPass(-1);
  scene.machine->advanceAndApply(0.0f);
  CHECK(scene.machine->listensToButtonAt(kUnderOverlay, secondary));
}
#endif
