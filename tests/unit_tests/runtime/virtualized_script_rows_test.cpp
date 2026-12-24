#include <rive/file.hpp>
#include <rive/artboard.hpp>
#include <rive/artboard_component_list.hpp>
#include <rive/animation/state_machine_instance.hpp>
#include <rive/constraints/scrolling/scroll_constraint.hpp>
#include <rive/viewmodel/viewmodel_instance.hpp>
#include <rive/viewmodel/viewmodel_instance_list.hpp>
#include <rive/viewmodel/viewmodel_instance_list_item.hpp>
#include <rive/viewmodel/viewmodel_instance_number.hpp>
#include "rive_file_reader.hpp"
#include <catch.hpp>
#include <string>

// A virtualized list hands a row that scrolls out of its window to an item
// scrolling in. A row that runs scripts starts them over for its new item, as
// a new row's would: a new instance, whose init sees the new item, its input
// values included, and which updates. Kept, a script would hold what its init
// took from the item the row first showed, such as that item's view model
// properties. The row's machine enters its Entry state, which runs Entry's
// actions, only after that.

using namespace rive;

// virtualized_script_rows.riv carries Luau bytecode; without the Luau backend
// its scripts cannot run.
#ifdef WITH_RIVE_SCRIPTING_LUAU
namespace
{
float number(const rcp<ViewModelInstance>& instance, const std::string& name)
{
  auto value = instance->propertyValue(name);
  REQUIRE(value != nullptr);
  return value->as<ViewModelInstanceNumber>()->propertyValue();
}
} // namespace

TEST_CASE(
    "A reused virtualized row starts its scripts over",
    "[list_row_reuse]")
{
  // Main: 30 items in 60 tall rows, 300 tall. Each row's Probe writes, at
  // init, the item's id into its seen, its label input (bound to the id) into
  // its cached, and its instance's init count into its inits; its Painter
  // writes the id it took at init into painted, from its update. Its
  // machine's Entry action writes the id its init took into entered, and its
  // label input (bound to the id) into enteredLabel.
  auto file = ReadRiveFile("assets/virtualized_script_rows.riv");
  auto artboard = file->artboardNamed("Main");
  REQUIRE(artboard != nullptr);
  auto viewModelInstance = file->createDefaultViewModelInstance(artboard.get());
  auto machine = artboard->stateMachineAt(0);
  machine->bindViewModelInstance(viewModelInstance);
  auto advance = [&](int frames) {
    for (int i = 0; i < frames; i++)
    {
      machine->advanceAndApply(1.0f / 60.0f);
    }
  };
  advance(2);
  auto scroll = artboard->find<ScrollConstraint>("Scroll");
  REQUIRE(scroll != nullptr);
  auto items = viewModelInstance->propertyValue("items")
                   ->as<ViewModelInstanceList>()
                   ->listItems();
  REQUIRE(items.size() == 30);

  // A row at a time, so each row leaving the window is handed to the item
  // coming in.
  for (int row = 1; row <= 20; row++)
  {
    scroll->scrollOffsetY(-60.0f * row);
    advance(2);
  }

  // Every item shown so far, rows 0 to 24, was shown by a row whose scripts
  // started over for it: init saw the item, and the script without inputs
  // updated again.
  for (int i = 0; i < 25; i++)
  {
    auto item = items[i]->viewModelInstance();
    INFO("item " << i);
    CHECK(number(item, "seen") == number(item, "id"));
    CHECK(number(item, "inits") == 1);
    CHECK(number(item, "painted") == number(item, "id"));
    // Never another item's: a new row's init sees the input's default, 0, as
    // it runs before the row's binds apply. A reused row's runs after.
    auto cached = number(item, "cached");
    CHECK((cached == number(item, "id") || cached == 0.0f));
    // A new row's machine enters Entry as it is made, before it has an item
    // or its scripts an instance, so its Entry action does nothing.
    auto entered = number(item, "entered");
    CHECK((entered == number(item, "id") || entered == 0.0f));
    if (i >= 10)
    {
      // Only reused rows show these: the window holds 5.
      CHECK(cached == number(item, "id"));
      CHECK(entered == number(item, "id"));
      CHECK(number(item, "enteredLabel") == number(item, "id"));
    }
  }
}
#endif
