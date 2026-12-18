// A script's Artboard input can be an artboard of another file. The editor
// hands a rebuilt file's scripts an artboard of the file it replaces, and an
// app can bind another file's BindableArtboard to the view model property an
// input is bound to. The script's copy of that artboard shares its file's
// state machines and listeners by pointer, so it has to keep that file alive:
// otherwise releasing the file and then the copy has the copy's
// KeyboardListenerGroup read a freed StateMachineListener (RIVE_NATIVE-1DR,
// RIVE_NATIVE-1D5, RIVE_NATIVE-1D4).
#include "rive/artboard.hpp"
#include "rive/file.hpp"
#include "rive/script_input_artboard.hpp"
#include "rive/scripted/scripted_object.hpp"
#include "rive_file_reader.hpp"
#include <catch.hpp>

#if defined(WITH_RIVE_SCRIPTING_LUAU)
#include "lua.h"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/lua/scripting_vm.hpp"
#include "rive/scripted/scripted_drawable.hpp"
#include "utils/serializing_factory.hpp"
#endif

#if defined(WITH_RIVE_SCRIPTING_WASM)
#include "rive/scripted/scripted_layout.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"
#endif

using namespace rive;

#ifndef __has_feature
#define __has_feature(x) 0
#endif

namespace
{
template <typename T> T* firstOfType(Artboard* artboard)
{
  for (auto* object : artboard->objects())
  {
    if (object != nullptr && object->is<T>())
    {
      return object->as<T>();
    }
  }
  return nullptr;
}
} // namespace

// animascript_input_keyboard.riv (source:
// assets/rml/animascript_input_keyboard/, unsigned, so WITH_RIVE_TOOLS): Main's
// ScriptedLayout runs an AnimaScript Layout with an `@input deck: Artboard?`,
// and Deck's state machine has a keyboard listener on a shape carrying
// FocusData. ASan's larger frames overflow WAMR's native stack check at
// instantiate (as in script_signature_test), so there the module never runs.
#if defined(WITH_RIVE_SCRIPTING_WASM) && defined(WITH_RIVE_TOOLS) &&           \
    !defined(__SANITIZE_ADDRESS__) && !__has_feature(address_sanitizer)
TEST_CASE(
    "an AnimaScript copy of another file's artboard keeps that file alive",
    "[scripting][wasm]")
{
  auto host = ReadRiveFile("assets/animascript_input_keyboard.riv");
  auto other = ReadRiveFile("assets/animascript_input_keyboard.riv");
  REQUIRE(host->wasmScriptingVM() != nullptr);
  auto main = host->artboardNamed("Main");
  REQUIRE(main != nullptr);
  auto* layout = firstOfType<ScriptedLayout>(main.get());
  REQUIRE(layout != nullptr);
  auto* engine = ScriptedObject::from(layout);
  REQUIRE(engine != nullptr);
  for (int frame = 0; frame < 3; frame++)
  {
    main->advance(1.0f / 60.0f);
    host->frameBoundary();
  }
  // What the file's own hydration hands the input: the source artboard.
  Artboard* ownDeck = host->artboard("Deck");
  REQUIRE(ownDeck != nullptr);

  // Swaps the input back to the file's own Deck, so the script lets go of
  // its copy of the other one, and collects it.
  auto releaseForeignCopy = [&]() {
    engine->setArtboardInput("deck", ownDeck);
    for (int frame = 0; frame < 3; frame++)
    {
      main->advance(1.0f / 60.0f);
      host->frameBoundary();
    }
  };

  SECTION("held while the script holds its copy, and let go with it")
  {
    // An instance a file vends holds that file, as the editor's
    // WrappedArtboard and a BindableArtboard's instance do.
    auto deck = other->artboardNamed("Deck");
    REQUIRE(deck != nullptr);
    const int32_t vended = other->debugging_refcnt();
    engine->setArtboardInput("deck", deck.get());
    CHECK(other->debugging_refcnt() == vended + 1);

    releaseForeignCopy();
    CHECK(other->debugging_refcnt() == vended);
  }

  SECTION("an artboard of the script's own file is not held")
  {
    // The file holds the script's VM, so the VM's copies holding the file
    // would keep both alive for good.
    auto deck = host->artboardNamed("Deck");
    REQUIRE(deck != nullptr);
    const int32_t vended = host->debugging_refcnt();
    engine->setArtboardInput("deck", deck.get());
    CHECK(host->debugging_refcnt() == vended);
  }

  SECTION("the other file released before the script lets go of its copy")
  {
    // The editor's full rebuild (RIVE_NATIVE-1DR): the input still names an
    // artboard of the file being replaced when the new file's scripts start,
    // and the remount then disposes that artboard, the old file's last ref.
    auto deck = other->artboardNamed("Deck");
    REQUIRE(deck != nullptr);
    engine->setArtboardInput("deck", deck.get());
    deck = nullptr;
    other = nullptr;
    // The copy's state machine reads the other file's listeners and
    // FocusData on its way out.
    releaseForeignCopy();
  }
}
#endif

// script_artboard_test.riv carries a Luau script on a ScriptedDrawable that
// takes an Artboard input, instances it into a grid and advances each copy.
#ifdef WITH_RIVE_SCRIPTING_LUAU
TEST_CASE(
    "a Luau copy of another file's artboard keeps that file alive",
    "[scripting]")
{
  SerializingFactory factory;
  auto host = ReadRiveFile("assets/script_artboard_test.riv", &factory);
  auto other = ReadRiveFile("assets/script_artboard_test.riv", &factory);
  REQUIRE(host->scriptingVM() != nullptr);

  int inputIndex = -1;
  std::string inputName;
  for (size_t i = 0; i < host->artboardCount() && inputIndex < 0; i++)
  {
    if (auto* input = firstOfType<ScriptInputArtboard>(host->artboard(i)))
    {
      inputIndex = input->referencedArtboardId();
      inputName = input->name();
    }
  }
  REQUIRE(inputIndex >= 0);
  // The script's copy plays the input's default state machine.
  REQUIRE(other->artboard((size_t)inputIndex)->defaultStateMachineIndex() >= 0);

  auto artboard = host->artboardNamed("Artboard");
  REQUIRE(artboard != nullptr);
  auto machine = artboard->stateMachineAt(0);
  REQUIRE(machine != nullptr);
  auto* drawable = firstOfType<ScriptedDrawable>(artboard.get());
  REQUIRE(drawable != nullptr);
  auto* scripted = ScriptedObject::from(drawable);
  REQUIRE(scripted != nullptr);
  auto renderer = factory.makeRenderer();
  // A settled script stops advancing; wake it as a looping state would.
  auto frames = [&](int count) {
    for (int i = 0; i < count; i++)
    {
      drawable->wakeAdvance();
      machine->advanceAndApply(0.016f);
      artboard->draw(renderer.get());
    }
  };
  frames(10);

  // Swaps the input back to the file's own artboard, so the script lets go
  // of its copies of the other one, and collects them.
  auto releaseForeignCopies = [&]() {
    scripted->setArtboardInput(inputName, host->artboard((size_t)inputIndex));
    frames(3);
    lua_gc(host->scriptingVM()->state(), LUA_GCCOLLECT, 0);
    frames(3);
  };

  SECTION("held while the script holds its copies, and let go with them")
  {
    auto foreign = other->artboardAt((size_t)inputIndex);
    REQUIRE(foreign != nullptr);
    const int32_t vended = other->debugging_refcnt();
    scripted->setArtboardInput(inputName, foreign.get());
    frames(3);
    CHECK(other->debugging_refcnt() > vended);

    releaseForeignCopies();
    CHECK(other->debugging_refcnt() == vended);
  }

  SECTION("an artboard of the script's own file is not held")
  {
    auto own = host->artboardAt((size_t)inputIndex);
    REQUIRE(own != nullptr);
    const int32_t vended = host->debugging_refcnt();
    scripted->setArtboardInput(inputName, own.get());
    frames(3);
    CHECK(host->debugging_refcnt() == vended);
  }

  SECTION("the other file released while the script holds its copies")
  {
    auto foreign = other->artboardAt((size_t)inputIndex);
    REQUIRE(foreign != nullptr);
    scripted->setArtboardInput(inputName, foreign.get());
    frames(3);
    foreign = nullptr;
    other = nullptr;
    // The script keeps advancing its copies through the other file's state
    // machines, then destroys them.
    frames(3);
    releaseForeignCopies();
  }
}
#endif
