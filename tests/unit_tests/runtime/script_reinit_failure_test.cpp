// A scripted object that fails to start again on another VM (an input not
// ready yet, or a generator that errors) has already let go of its script on
// the VM it ran on. It has to stop calling that VM: the script's self it
// would hand over is gone, and indexing it raises a Luau error outside any
// protected call, which aborts (RIVE_NATIVE-1DA, RIVE_NATIVE-1D2).
#include "rive/artboard.hpp"
#include "rive/file.hpp"
#include "rive/scripted/scripted_object.hpp"
#include "rive_file_reader.hpp"
#include <catch.hpp>

#ifdef WITH_RIVE_SCRIPTING_LUAU
#include "rive/animation/state_machine_instance.hpp"
#include "rive/lua/scripting_vm.hpp"
#include "rive/scripted/scripted_drawable.hpp"
#include "utils/serializing_factory.hpp"

using namespace rive;

// script_artboard_test.riv carries a Luau script on a ScriptedDrawable that
// advances and draws every frame.
TEST_CASE(
    "a script that fails to start on another VM leaves the one it ran on",
    "[scripting]")
{
  SerializingFactory factory;
  auto file = ReadRiveFile("assets/script_artboard_test.riv", &factory);
  auto other = ReadRiveFile("assets/script_artboard_test.riv", &factory);
  ScriptBackend* vm = file->scriptingVM();
  ScriptBackend* otherVm = other->scriptingVM();
  REQUIRE(vm != nullptr);
  REQUIRE(otherVm != nullptr);
  REQUIRE(vm != otherVm);

  auto artboard = file->artboardNamed("Artboard");
  REQUIRE(artboard != nullptr);
  auto machine = artboard->stateMachineAt(0);
  REQUIRE(machine != nullptr);
  ScriptedDrawable* drawable = nullptr;
  for (auto* object : artboard->objects())
  {
    if (object != nullptr && object->is<ScriptedDrawable>())
    {
      drawable = object->as<ScriptedDrawable>();
      break;
    }
  }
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
  frames(3);
  REQUIRE(scripted->backend() == vm);
  REQUIRE(scripted->self() != 0);

  // A generator the other VM doesn't have, so the script can't start there.
  const int missingGenerator = 1 << 20;
  CHECK_FALSE(scripted->ensureScriptInitialized(otherVm, missingGenerator));
  CHECK(scripted->self() == 0);
  CHECK(scripted->backend() == nullptr);

  // Its advance, draw and update stay quiet until it starts again.
  frames(3);
  CHECK_FALSE(scripted->scriptAdvance(0.016f));
}
#endif
