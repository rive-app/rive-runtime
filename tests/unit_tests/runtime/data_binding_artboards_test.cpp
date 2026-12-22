#include <rive/file.hpp>
#include <rive/node.hpp>
#include <rive/assets/image_asset.hpp>
#include <rive/shapes/rectangle.hpp>
#include <rive/shapes/shape.hpp>
#include <utils/no_op_renderer.hpp>
#include <rive/shapes/paint/solid_color.hpp>
#include <rive/shapes/paint/color.hpp>
#include <rive/shapes/paint/fill.hpp>
#include <rive/shapes/image.hpp>
#include <rive/shapes/paint/solid_color.hpp>
#include <rive/text/text_value_run.hpp>
#include <rive/custom_property_number.hpp>
#include <rive/custom_property_string.hpp>
#include <rive/custom_property_boolean.hpp>
#include <rive/constraints/follow_path_constraint.hpp>
#include <rive/viewmodel/viewmodel_instance_artboard.hpp>
#include <rive/viewmodel/viewmodel_instance_number.hpp>
#include <rive/viewmodel/viewmodel_instance_viewmodel.hpp>
#include <rive/viewmodel/viewmodel_instance_trigger.hpp>
#include <rive/viewmodel/runtime/viewmodel_instance_runtime.hpp>
#include <rive/viewmodel/runtime/viewmodel_instance_artboard_runtime.hpp>
#include <rive/viewmodel/runtime/viewmodel_instance_string_runtime.hpp>
#include <rive/data_bind/data_bind_container.hpp>
#include <rive/data_bind/data_context.hpp>
#include "rive/animation/state_machine_instance.hpp"
#include "rive/viewmodel/runtime/viewmodel_runtime.hpp"
#include "rive/nested_artboard.hpp"
#include "rive/nested_artboard_layout.hpp"
#include "rive/nested_artboard_leaf.hpp"
#include "rive_file_reader.hpp"
#include "utils/serializing_factory.hpp"
#include <catch.hpp>
#include <algorithm>
#include <cstdio>
#include <cstring>

using namespace rive;

TEST_CASE(
    "Test data binding artboards from same and different sources",
    "[data binding]")
{
  // Note: the data_binding_artboards_source_test has a view model created
  // that matches the view model the original artboards have. This is a
  // temporary "hack" to validate that the artboard gets correctly bound
  SerializingFactory silver;
  auto file = ReadRiveFile("assets/data_binding_artboards_test.riv", &silver);
  auto sourceFile = ReadRiveFile(
      "assets/data_binding_artboards_source_test.riv",
      &silver);

  auto artboard = file->artboardDefault();
  silver.frameSize(artboard->width(), artboard->height());

  REQUIRE(artboard != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);
  int viewModelId = artboard.get()->viewModelId();

  auto vmi = viewModelId == -1 ? file->createViewModelInstance(artboard.get())
                               : file->createViewModelInstance(viewModelId, 0);

  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.1f);
  auto renderer = silver.makeRenderer();
  artboard->draw(renderer.get());

  auto vmiArtboard = vmi->propertyValue("ab")->as<ViewModelInstanceArtboard>();
  auto vmiChild = vmi->propertyValue("ch")
                      ->as<ViewModelInstanceViewModel>()
                      ->referenceViewModelInstance()
                      .get();
  auto vmTrigger = vmiChild->propertyValue("tr")
                       ->as<ViewModelInstanceTrigger>();
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Change source to local artboard at index 1

  auto ch1Source = file->bindableArtboardNamed("ch1");
  vmiArtboard->asset(ch1Source);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Change source to local artboard at index 2

  auto ch2Source = file->bindableArtboardNamed("ch2");
  vmiArtboard->asset(ch2Source);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Change source to external artboard "source_1"
  auto source1 = sourceFile->bindableArtboardNamed("source_1");
  vmiArtboard->asset(source1);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Fire trigger once to change text color
  vmTrigger->trigger();
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Fire trigger once to change text color again
  vmTrigger->trigger();
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Change source to external artboard "source_2"
  auto source2 = sourceFile->bindableArtboardNamed("source_2");
  vmiArtboard->asset(source2);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Change source to external artboard "source_1"
  vmiArtboard->asset(source1);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Change back to local artboard at index 1
  vmiArtboard->asset(ch2Source);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // reset the artboard to null
  vmiArtboard->asset(nullptr);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Change back to local artboard at index 1
  vmiArtboard->asset(ch2Source);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  CHECK(silver.matches("data_binding_artboards_test"));
}

TEST_CASE("Test recursive data binding artboards is skipped", "[data binding]")
{
  // Note: the data_binding_artboards_source_test has a view model created
  // that matches the view model the original artboards have. This is a
  // temporary "hack" to validate that the artboard gets correctly bound
  SerializingFactory silver;
  auto file = ReadRiveFile("assets/data_binding_artboards_test.riv", &silver);

  auto artboard = file->artboardNamed("recursive-grand-parent");
  silver.frameSize(artboard->width(), artboard->height());

  REQUIRE(artboard != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);
  int viewModelId = artboard.get()->viewModelId();

  auto vmi = viewModelId == -1 ? file->createViewModelInstance(artboard.get())
                               : file->createViewModelInstance(viewModelId, 0);

  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.1f);
  auto renderer = silver.makeRenderer();
  artboard->draw(renderer.get());

  auto vmiArtboard = vmi->propertyValue("ab")->as<ViewModelInstanceArtboard>();
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Change source to artboard "recursive-grand-child-1"
  auto child1Source = file->bindableArtboardNamed("recursive-grand-child-1");
  vmiArtboard->asset(child1Source);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Changing source to artboard "recursive-parent" does not change the
  // content because it's an ancestor of itself
  auto parentSource = file->bindableArtboardNamed("recursive-parent");
  vmiArtboard->asset(parentSource);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Changing source to artboard "recursive-grand-parent" does not change the
  // content because it's an ancestor of itself
  auto grandParentSource = file->bindableArtboardNamed(
      "recursive-grand-parent");
  vmiArtboard->asset(grandParentSource);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Change source to artboard "recursive-grand-child-2"
  auto child2Source = file->bindableArtboardNamed("recursive-grand-child-2");
  vmiArtboard->asset(child2Source);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  CHECK(silver.matches("data_binding_artboards_test_recursive"));
}

TEST_CASE(
    "Setting a bindable artboard clears stale bound instance",
    "[data binding]")
{
  auto file = ReadRiveFile("assets/data_binding_artboards_test.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);

  int viewModelId = artboard.get()->viewModelId();
  auto vmi = viewModelId == -1 ? file->createViewModelInstance(artboard.get())
                               : file->createViewModelInstance(viewModelId, 0);
  REQUIRE(vmi != nullptr);

  auto vmiArtboard = vmi->propertyValue("ab")->as<ViewModelInstanceArtboard>();
  REQUIRE(vmiArtboard != nullptr);
  auto runtimeVmi = make_rcp<ViewModelInstanceRuntime>(vmi);
  auto runtimeArtboard = runtimeVmi->propertyArtboard("ab");
  REQUIRE(runtimeArtboard != nullptr);

  auto sourceA = file->bindableArtboardNamed("ch1");
  auto sourceB = file->bindableArtboardNamed("ch2");
  REQUIRE(sourceA != nullptr);
  REQUIRE(sourceB != nullptr);

  runtimeArtboard->value(sourceA);
  runtimeArtboard->viewModelInstance(vmi);
  REQUIRE(vmiArtboard->boundViewModelInstance() != nullptr);

  // Runtime assignment should clear any previously bound VMI.
  runtimeArtboard->value(sourceB);
  CHECK(vmiArtboard->boundViewModelInstance() == nullptr);
}

TEST_CASE(
    "Runtime artboard property exposes the bound artboard name",
    "[data binding]")
{
  auto file = ReadRiveFile("assets/data_binding_artboards_test.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);

  int viewModelId = artboard.get()->viewModelId();
  auto vmi = viewModelId == -1 ? file->createViewModelInstance(artboard.get())
                               : file->createViewModelInstance(viewModelId, 0);
  REQUIRE(vmi != nullptr);

  auto runtimeVmi = make_rcp<ViewModelInstanceRuntime>(vmi);
  auto runtimeArtboard = runtimeVmi->propertyArtboard("ab");
  REQUIRE(runtimeArtboard != nullptr);

  auto sourceA = file->bindableArtboardNamed("ch1");
  auto sourceB = file->bindableArtboardNamed("ch2");
  REQUIRE(sourceA != nullptr);
  REQUIRE(sourceB != nullptr);

  // The name reflects the currently bound bindable artboard.
  runtimeArtboard->value(sourceA);
  CHECK(runtimeArtboard->artboardName() == "ch1");

  // Rebinding updates the reported name.
  runtimeArtboard->value(sourceB);
  CHECK(runtimeArtboard->artboardName() == "ch2");

  // Clearing the source reports an empty name rather than dangling.
  runtimeArtboard->value(nullptr);
  CHECK(runtimeArtboard->artboardName().empty());
}

TEST_CASE(
    "Test default data binding artboard from different source",
    "[data binding]")
{
  // Note: the data_binding_artboards_source_test has a view model created
  // that matches the view model the original artboards have. This is a
  // temporary "hack" to validate that the artboard gets correctly bound
  SerializingFactory silver;
  auto file = ReadRiveFile("assets/data_binding_artboards_test.riv", &silver);
  auto sourceFile = ReadRiveFile(
      "assets/data_binding_artboards_source_test.riv",
      &silver);

  auto artboard = file->artboardDefault();
  silver.frameSize(artboard->width(), artboard->height());

  REQUIRE(artboard != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);
  int viewModelId = artboard.get()->viewModelId();

  auto vmi = viewModelId == -1 ? file->createViewModelInstance(artboard.get())
                               : file->createViewModelInstance(viewModelId, 0);

  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.1f);
  auto renderer = silver.makeRenderer();
  artboard->draw(renderer.get());

  auto vmiArtboard = vmi->propertyValue("ab")->as<ViewModelInstanceArtboard>();
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());
  // Change source to local artboard at index 1

  auto ch1Source = file->bindableArtboardNamed("ch1");
  vmiArtboard->asset(ch1Source);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());
  // Change source to local artboard at index 2

  auto ch2Source = file->bindableArtboardNamed("ch2");
  vmiArtboard->asset(ch2Source);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());
  // Change source to default bindable artboard
  auto source1 = sourceFile->bindableArtboardDefault();
  vmiArtboard->asset(source1);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());
  CHECK(silver.matches("data_binding_artboards_default_test"));
}

// The test asset carries Luau bytecode scripts, which only the Luau
// backend runs.
#ifdef WITH_RIVE_SCRIPTING_LUAU
TEST_CASE(
    "Test Scripted Artboard Input data bound to internal and external artboards",
    "[data binding]")
{
  // Note: the data_binding_artboards_source_test has a view model created
  // that matches the view model the original artboards have. This is a
  // temporary "hack" to validate that the artboard gets correctly bound
  SerializingFactory silver;
  auto file = ReadRiveFile("assets/data_bind_artboard_input.riv", &silver);
  auto sourceFile = ReadRiveFile(
      "assets/data_binding_artboards_source_test.riv",
      &silver);

  auto artboard = file->artboardDefault();
  silver.frameSize(artboard->width(), artboard->height());

  REQUIRE(artboard != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);

  auto vmi = file->createViewModelInstance(artboard.get());

  stateMachine->bindViewModelInstance(vmi);
  auto renderer = silver.makeRenderer();
  artboard->draw(renderer.get());

  auto vmiArtboard = vmi->propertyValue("artboardProperty")
                         ->as<ViewModelInstanceArtboard>();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());
  // Change source to local artboard named "child2"

  auto ch1Source = file->bindableArtboardNamed("child2");
  vmiArtboard->asset(ch1Source);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());
  // Change source to local artboard named "child1"

  auto ch2Source = file->bindableArtboardNamed("child1");
  vmiArtboard->asset(ch2Source);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());
  // Change source to default external bindable artboard
  auto source1 = sourceFile->bindableArtboardDefault();
  vmiArtboard->asset(source1);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Change source to local artboard by index
  vmiArtboard->propertyValue(1);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());

  // Change source to invalid index
  vmiArtboard->propertyValue(10);
  silver.addFrame();
  stateMachine->advanceAndApply(0.1f);
  artboard->draw(renderer.get());
  CHECK(silver.matches("data_bind_artboard_input"));
}

TEST_CASE(
    "a script's artboard input outlives the artboard its view model gave it",
    "[data binding]")
{
  auto file = ReadRiveFile("assets/data_bind_artboard_input.riv");
  auto sourceFile = ReadRiveFile(
      "assets/data_binding_artboards_source_test.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);
  auto vmi = file->createViewModelInstance(artboard.get());
  stateMachine->bindViewModelInstance(vmi);
  auto vmiArtboard = vmi->propertyValue("artboardProperty")
                         ->as<ViewModelInstanceArtboard>();

  // An artboard of another file is held, with its file, while the input
  // refers to it.
  auto foreign = sourceFile->bindableArtboardDefault();
  vmiArtboard->asset(foreign);
  int unbound = foreign->debugging_refcnt();
  stateMachine->advanceAndApply(0.1f);
  CHECK(foreign->debugging_refcnt() == unbound + 1);

  // One that holds the input's own file isn't, or the file would never be
  // freed: the input refers to the file's definition of it.
  auto own = file->bindableArtboardNamed("child2");
  vmiArtboard->asset(own);
  unbound = own->debugging_refcnt();
  stateMachine->advanceAndApply(0.1f);
  CHECK(own->debugging_refcnt() == unbound);
  CHECK(foreign->debugging_refcnt() == 1);

  // The value is the artboard's only owner here, and replacing it used to
  // free what the input goes on to give its script again.
  own = nullptr;
  foreign = nullptr;
  vmiArtboard->asset(
      file->internalBindableArtboardFromArtboard(file->artboard("child1")));
  stateMachine->advanceAndApply(0.1f);
  vmiArtboard->asset(file->bindableArtboardNamed("child2"));
  auto second = artboard->stateMachineAt(0);
  second->bindViewModelInstance(vmi);
  second->advanceAndApply(0.1f);
  // A bindable holds its file, whose scripts hold the view model instance.
  vmiArtboard->asset(nullptr);
}
#endif

TEST_CASE(
    "Data bind external artboard with no initial source artboard",
    "[silver]")
{
  SerializingFactory silver;
  auto file = ReadRiveFile(
      "assets/databind_external_artboard_main.riv",
      &silver);
  auto file2 = ReadRiveFile(
      "assets/databind_external_artboard_child.riv",
      &silver);

  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);

  silver.frameSize(artboard->width(), artboard->height());

  auto stateMachine = artboard->stateMachineAt(0);
  auto renderer = silver.makeRenderer();
  stateMachine->advanceAndApply(0.0f);
  artboard->draw(renderer.get());
  silver.addFrame();

  auto vmi = file->createViewModelInstance(artboard.get());
  stateMachine->bindViewModelInstance(vmi);
  auto artboardProp = vmi->propertyValue("ab")->as<ViewModelInstanceArtboard>();
  auto insertedArtboard = file2->bindableArtboardNamed("ExternalChild");
  artboardProp->asset(insertedArtboard);

  auto mainVM = file2->viewModelByName("Child");
  auto mainVMI = mainVM->createInstanceFromName("Instance");
  auto newCircleProp = mainVMI->propertyString("label");
  vmi->replaceViewModelByName("child", mainVMI->instance());
  newCircleProp->value("updated label");

  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());

  CHECK(silver.matches("databind_external_artboard_main"));
}

TEST_CASE(
    "Data bound artboard with view model instance resets its properties",
    "[silver]")
{
  SerializingFactory silver;
  auto file = ReadRiveFile("assets/bindable_artboard_nesty.riv", &silver);
  auto file2 = ReadRiveFile("assets/bindable_artboard_child.riv", &silver);

  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);

  silver.frameSize(artboard->width(), artboard->height());
  auto renderer = silver.makeRenderer();

  auto stateMachine = artboard->stateMachineAt(0);

  auto vmi = file->createViewModelInstance(artboard.get());
  auto artboardProp = vmi->propertyValue("someArtboard")
                          ->as<ViewModelInstanceArtboard>();
  auto insertedArtboard = file2->bindableArtboardNamed("Artboard");
  auto viewModelRenamed = file2->viewModel("ViewModelRenamed");
  auto viewModelRenamedInstance = viewModelRenamed->createInstance();
  artboardProp->asset(insertedArtboard);
  artboardProp->boundViewModelInstance(viewModelRenamedInstance);

  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());
  silver.addFrame();
  stateMachine->pointerDown(rive::Vec2D(250, 250));
  stateMachine->pointerUp(rive::Vec2D(250, 250));
  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());

  int frames = (int)(0.5f / 0.1f);
  for (int i = 0; i < frames; i++)
  {
    silver.addFrame();
    stateMachine->advanceAndApply(0.1f);
    artboard->draw(renderer.get());
  }
  silver.addFrame();
  stateMachine->pointerDown(rive::Vec2D(250, 250));
  stateMachine->pointerUp(rive::Vec2D(250, 250));
  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());

  CHECK(silver.matches("bindable_artboard_nesty"));
}

TEST_CASE(
    "Data bound artboards with multiple targets bound to same property bidirectionally",
    "[silver]")
{
  SerializingFactory silver;
  auto file = ReadRiveFile("assets/bidirectional_binding_source.riv", &silver);
  auto file2 = ReadRiveFile(
      "assets/bidirectional_binding_target_1.riv",
      &silver);
  auto file3 = ReadRiveFile(
      "assets/bidirectional_binding_target_2.riv",
      &silver);

  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);

  silver.frameSize(artboard->width(), artboard->height());

  auto stateMachine = artboard->stateMachineAt(0);

  auto vmi = file->createDefaultViewModelInstance(artboard.get());
  auto renderer = silver.makeRenderer();

  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.0f);

  auto abProp = vmi->propertyValue("costume_db_artboard")
                    ->as<ViewModelInstanceArtboard>();

  auto costume1 = file2->bindableArtboardNamed("costume_artboard");
  auto costume2 = file3->bindableArtboardNamed("costume_artboard");

  auto newProp = vmi->propertyValue("costume_db_bool")
                     ->as<ViewModelInstanceBoolean>();
  newProp->propertyValue(true);
  artboard->draw(renderer.get());
  silver.addFrame();

  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());

  silver.addFrame();
  abProp->asset(costume1);
  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());
  silver.addFrame();
  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());

  silver.addFrame();
  abProp->asset(costume2);
  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());
  silver.addFrame();
  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());

  silver.addFrame();
  abProp->asset(costume1);
  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());
  silver.addFrame();
  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());

  silver.addFrame();
  abProp->asset(costume2);
  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());
  silver.addFrame();
  stateMachine->advanceAndApply(0.016f);
  artboard->draw(renderer.get());

  CHECK(silver.matches("bidirectional_binding_source"));
}

TEST_CASE(
    "Null-bound artboard swap survives pending layout sync",
    "[data binding]")
{
  // The swap host has a static artboard AND an artboardId bind whose
  // view-model artboard property is never set. The first advance applies
  // the bind as an explicit null, tearing down the statically nested
  // instance while it is still registered in the hosting artboard's dirty
  // layout set. Regression test for a use-after-free in syncStyleChanges
  // (run under ASAN for the strongest signal).
  auto file = ReadRiveFile("assets/databind_null_artboard_swap.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  auto vmi = file->createViewModelInstance(artboard.get());
  REQUIRE(vmi != nullptr);
  artboard->bindViewModelInstance(vmi);

  auto host = artboard->find<NestedArtboardLayout>("swap host");
  REQUIRE(host != nullptr);
  REQUIRE(host->artboardInstance() != nullptr);

  artboard->advance(0.0f);
  artboard->advance(0.0f);

  // The null bind cleared the nested instance without crashing.
  REQUIRE(host->artboardInstance() == nullptr);
}

namespace
{
class RelinkCounter : public DataBindContainer
{
public:
  int relinks = 0;
  void relinkDataContext() override { relinks++; }
};

bool dependsOn(
    const rcp<ViewModelInstance>& instance,
    DataBindContainer* container)
{
  auto dependents = instance->dependents();
  return std::find(dependents.begin(), dependents.end(), container) !=
         dependents.end();
}

std::string textOf(Artboard* artboard)
{
  auto runs = artboard->find<TextValueRun>();
  return runs.size() == 1 ? runs[0]->text() : "";
}
} // namespace

TEST_CASE(
    "A foreign artboard keeps its own view model when the host relinks",
    "[data binding]")
{
  auto file = ReadRiveFile("assets/databind_external_artboard_main.riv");
  auto foreignFile = ReadRiveFile(
      "assets/databind_external_artboard_child.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);
  RelinkCounter hostDependent;
  auto vmi = file->createViewModelInstance(artboard.get());
  REQUIRE(vmi != nullptr);
  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.016f);

  // Bound the way an app binds another file's artboard: with an instance
  // of that file's view model.
  auto bindable = foreignFile->bindableArtboardDefault();
  REQUIRE(bindable != nullptr);
  auto foreignVmi = foreignFile->createDefaultViewModelInstance(
      bindable->artboard());
  REQUIRE(foreignVmi != nullptr);
  auto host = make_rcp<ViewModelInstanceRuntime>(vmi);
  auto slot = host->propertyArtboard("ab");
  REQUIRE(slot != nullptr);
  slot->value(bindable);
  slot->viewModelInstance(foreignVmi);
  stateMachine->advanceAndApply(0.016f);

  REQUIRE(artboard->nestedArtboards().size() == 1);
  auto nested = artboard->nestedArtboards()[0];
  auto mounted = nested->artboardInstance();
  REQUIRE(mounted != nullptr);
  REQUIRE(mounted->dataContext()->mainViewModelInstance() == foreignVmi);
  REQUIRE(dependsOn(foreignVmi, mounted));

  // The slot's path reads "child", so replacing it relinks the slot.
  vmi->addDependent(&hostDependent);
  auto child = file->viewModelByName("Child")->createInstance();
  REQUIRE(vmi->replaceViewModelByName("child", child->instance()));
  stateMachine->advanceAndApply(0.016f);

  REQUIRE(nested->artboardInstance() == mounted);
  CHECK(mounted->dataContext()->mainViewModelInstance() == foreignVmi);
  CHECK(dependsOn(foreignVmi, mounted));
  CHECK_FALSE(dependsOn(child->instance(), mounted));
  CHECK(hostDependent.relinks == 1);

  auto foreign = make_rcp<ViewModelInstanceRuntime>(foreignVmi);
  foreign->propertyString("label")->value("foreign label");
  stateMachine->advanceAndApply(0.016f);
  auto runs = mounted->find<TextValueRun>();
  REQUIRE(runs.size() == 1);
  CHECK(runs[0]->text() == "foreign label");
  vmi->removeDependent(&hostDependent);
}

TEST_CASE(
    "A foreign artboard bound without a view model follows the host's",
    "[data binding]")
{
  auto file = ReadRiveFile("assets/databind_external_artboard_main.riv");
  auto foreignFile = ReadRiveFile(
      "assets/databind_external_artboard_child.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);
  auto vmi = file->createViewModelInstance(artboard.get());
  REQUIRE(vmi != nullptr);
  auto host = make_rcp<ViewModelInstanceRuntime>(vmi);
  host->propertyString("child/label")->value("host label");
  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.016f);

  host->propertyArtboard("ab")->value(
      foreignFile->bindableArtboardNamed("ExternalChild"));
  stateMachine->advanceAndApply(0.016f);
  auto nested = artboard->nestedArtboards()[0];
  auto mounted = nested->artboardInstance();
  REQUIRE(mounted != nullptr);
  REQUIRE(textOf(mounted) == "host label");
  CHECK(mounted->dataContext()->rootViewModelInstance() == vmi);

  auto child = foreignFile->viewModelByName("Child")->createInstance();
  child->propertyString("label")->value("updated label");
  REQUIRE(vmi->replaceViewModelByName("child", child->instance()));
  stateMachine->advanceAndApply(0.016f);

  REQUIRE(nested->artboardInstance() == mounted);
  CHECK(mounted->dataContext()->mainViewModelInstance() == child->instance());
  CHECK(textOf(mounted) == "updated label");
}

TEST_CASE(
    "A same-file artboard swapped in after a foreign one binds the host's "
    "view model",
    "[data binding]")
{
  auto file = ReadRiveFile("assets/data_binding_artboards_test.riv");
  auto foreignFile = ReadRiveFile(
      "assets/data_binding_artboards_source_test.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);
  auto vmi = file->createViewModelInstance(artboard->viewModelId(), 0);
  REQUIRE(vmi != nullptr);
  auto host = make_rcp<ViewModelInstanceRuntime>(vmi);
  host->propertyString("ch/str")->value("host 0");
  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.016f);

  auto bindable = foreignFile->bindableArtboardDefault();
  auto foreignVmi = foreignFile->createDefaultViewModelInstance(
      bindable->artboard());
  REQUIRE(foreignVmi != nullptr);
  make_rcp<ViewModelInstanceRuntime>(foreignVmi)
      ->propertyString("str")
      ->value("foreign");
  auto slot = host->propertyArtboard("ab");
  slot->value(bindable);
  slot->viewModelInstance(foreignVmi);
  stateMachine->advanceAndApply(0.016f);
  auto nested = artboard->nestedArtboards()[0];
  REQUIRE(
      nested->artboardInstance()->dataContext()->mainViewModelInstance() ==
      foreignVmi);

  auto expected = host->propertyViewModel("ch");
  SECTION("without a relink") {}
  SECTION("after a relink")
  {
    expected = file->viewModelByName("child")->createInstance();
    expected->propertyString("str")->value("host 1");
    REQUIRE(vmi->replaceViewModelByName("ch", expected->instance()));
    stateMachine->advanceAndApply(0.016f);
  }
  slot->value(file->bindableArtboardNamed("ch1"));
  stateMachine->advanceAndApply(0.016f);

  auto mounted = nested->artboardInstance();
  REQUIRE(mounted != nullptr);
  REQUIRE(mounted->name() == "ch1");
  CHECK(
      mounted->dataContext()->mainViewModelInstance() == expected->instance());
  CHECK(mounted->dataContext()->rootViewModelInstance() == vmi);
  CHECK(textOf(mounted) == expected->propertyString("str")->value());
}

TEST_CASE(
    "A same-file artboard keeps the view model it was mounted with when the "
    "host relinks",
    "[data binding]")
{
  auto file = ReadRiveFile("assets/data_binding_artboards_test.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);
  auto vmi = file->createViewModelInstance(artboard->viewModelId(), 0);
  REQUIRE(vmi != nullptr);
  auto host = make_rcp<ViewModelInstanceRuntime>(vmi);
  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.016f);

  auto own = file->viewModelByName("child")->createInstance();
  own->propertyString("str")->value("own");
  auto slot = host->propertyArtboard("ab");
  slot->value(file->bindableArtboardNamed("ch1"));
  slot->viewModelInstance(own->instance());
  stateMachine->advanceAndApply(0.016f);
  auto nested = artboard->nestedArtboards()[0];
  auto mounted = nested->artboardInstance();
  REQUIRE(mounted != nullptr);
  REQUIRE(mounted->dataContext()->mainViewModelInstance() == own->instance());

  auto child = file->viewModelByName("child")->createInstance();
  REQUIRE(vmi->replaceViewModelByName("ch", child->instance()));
  stateMachine->advanceAndApply(0.016f);

  REQUIRE(nested->artboardInstance() == mounted);
  CHECK(mounted->dataContext()->mainViewModelInstance() == own->instance());
  CHECK(mounted->dataContext()->rootViewModelInstance() == vmi);
  CHECK(textOf(mounted) == "own");
}

TEST_CASE("Rebinding the host keeps a slot's own view model", "[data binding]")
{
  auto file = ReadRiveFile("assets/databind_external_artboard_main.riv");
  auto foreignFile = ReadRiveFile(
      "assets/databind_external_artboard_child.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);
  auto vmi = file->createViewModelInstance(artboard.get());
  REQUIRE(vmi != nullptr);
  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.016f);

  auto bindable = foreignFile->bindableArtboardDefault();
  auto foreignVmi = foreignFile->createDefaultViewModelInstance(
      bindable->artboard());
  REQUIRE(foreignVmi != nullptr);
  auto host = make_rcp<ViewModelInstanceRuntime>(vmi);
  auto slot = host->propertyArtboard("ab");
  slot->value(bindable);
  slot->viewModelInstance(foreignVmi);
  stateMachine->advanceAndApply(0.016f);
  auto nested = artboard->nestedArtboards()[0];
  auto mounted = nested->artboardInstance();
  REQUIRE(mounted != nullptr);
  REQUIRE(mounted->dataContext()->mainViewModelInstance() == foreignVmi);

  SECTION("bind the state machine again")
  {
    stateMachine->bindViewModelInstance(vmi);
  }
  SECTION("rebind the artboard") { artboard->rebind(); }
  SECTION("rebind the state machine") { stateMachine->rebind(); }

  REQUIRE(nested->artboardInstance() == mounted);
  CHECK(mounted->dataContext()->mainViewModelInstance() == foreignVmi);
  CHECK(dependsOn(foreignVmi, mounted));
  CHECK_FALSE(dependsOn(host->propertyViewModel("child")->instance(), mounted));
}

TEST_CASE(
    "A clone of a mounted slot keeps the slot's own view model",
    "[data binding]")
{
  auto file = ReadRiveFile("assets/databind_external_artboard_main.riv");
  auto foreignFile = ReadRiveFile(
      "assets/databind_external_artboard_child.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);
  auto vmi = file->createViewModelInstance(artboard.get());
  REQUIRE(vmi != nullptr);
  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.016f);

  auto bindable = foreignFile->bindableArtboardDefault();
  auto foreignVmi = foreignFile->createDefaultViewModelInstance(
      bindable->artboard());
  REQUIRE(foreignVmi != nullptr);
  auto host = make_rcp<ViewModelInstanceRuntime>(vmi);
  auto slot = host->propertyArtboard("ab");
  slot->value(bindable);
  slot->viewModelInstance(foreignVmi);
  stateMachine->advanceAndApply(0.016f);
  REQUIRE(
      artboard->nestedArtboards()[0]
          ->artboardInstance()
          ->dataContext()
          ->mainViewModelInstance() == foreignVmi);

  auto clone = artboard->instance();
  REQUIRE(clone->nestedArtboards().size() == 1);
  auto nested = clone->nestedArtboards()[0];
  auto mounted = nested->artboardInstance();
  REQUIRE(mounted != nullptr);
  auto cloneStateMachine = clone->stateMachineAt(0);
  cloneStateMachine->bindViewModelInstance(vmi);

  // Before the clone's first advance mounts the property again.
  SECTION("once bound") {}
  SECTION("after a relink")
  {
    auto child = file->viewModelByName("Child")->createInstance();
    REQUIRE(vmi->replaceViewModelByName("child", child->instance()));
  }

  REQUIRE(nested->artboardInstance() == mounted);
  CHECK(mounted->dataContext()->mainViewModelInstance() == foreignVmi);
  CHECK(mounted->dataContext()->rootViewModelInstance() == foreignVmi);
}

TEST_CASE(
    "A slot with no data bind path keeps its own view model",
    "[data binding]")
{
  RelinkCounter others[15];
  auto file = ReadRiveFile("assets/bidirectional_binding_source.riv");
  auto foreignFile = ReadRiveFile(
      "assets/databind_external_artboard_child.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);
  auto vmi = file->createDefaultViewModelInstance(artboard.get());
  REQUIRE(vmi != nullptr);
  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.016f);

  auto bindable = foreignFile->bindableArtboardDefault();
  auto foreignVmi = foreignFile->createDefaultViewModelInstance(
      bindable->artboard());
  REQUIRE(foreignVmi != nullptr);
  auto host = make_rcp<ViewModelInstanceRuntime>(vmi);
  auto slot = host->propertyArtboard("costume_db_artboard");
  slot->value(bindable);
  slot->viewModelInstance(foreignVmi);
  stateMachine->advanceAndApply(0.016f);

  // The slot is in a nested artboard sharing the root's context, so it
  // binds to the root instance.
  auto inner = artboard->nestedArtboards()[0]->artboardInstance();
  REQUIRE(inner != nullptr);
  auto nested = inner->nestedArtboards()[0];
  auto mounted = nested->artboardInstance();
  REQUIRE(mounted != nullptr);
  REQUIRE(mounted->dataContext()->mainViewModelInstance() == foreignVmi);

  SECTION("relink the root")
  {
    // Enough dependents that one more reallocates the list mid-walk.
    for (auto& other : others)
    {
      vmi->addDependent(&other);
    }
    auto costume = file->viewModelByName("world_cup_vm")->createInstance();
    REQUIRE(
        vmi->replaceViewModelByName("nested_costume_vm", costume->instance()));
    for (auto& other : others)
    {
      CHECK(other.relinks == 1);
      vmi->removeDependent(&other);
    }
  }
  SECTION("rebind the host") { stateMachine->rebind(); }

  REQUIRE(nested->artboardInstance() == mounted);
  CHECK(mounted->dataContext()->mainViewModelInstance() == foreignVmi);
  CHECK(mounted->dataContext()->rootViewModelInstance() == foreignVmi);
  CHECK_FALSE(dependsOn(vmi, mounted));
}

// Another file numbers its view models from zero too, so its paths and its
// global slots can name the host's data.
TEST_CASE(
    "A foreign artboard mounted with its own view model resolves none of the "
    "host's data",
    "[data binding]")
{
  auto file = ReadRiveFile("assets/databind_external_artboard_main.riv");
  auto foreignFile = ReadRiveFile("assets/global_variables_test.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  auto stateMachine = artboard->stateMachineAt(0);
  auto vmi = file->createViewModelInstance(artboard.get());
  REQUIRE(vmi != nullptr);
  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.016f);

  auto bindable = foreignFile->bindableArtboardDefault();
  auto foreignVmi = foreignFile->createDefaultViewModelInstance(
      bindable->artboard());
  REQUIRE(foreignVmi != nullptr);
  auto host = make_rcp<ViewModelInstanceRuntime>(vmi);
  auto slot = host->propertyArtboard("ab");
  slot->value(bindable);
  slot->viewModelInstance(foreignVmi);
  stateMachine->advanceAndApply(0.016f);
  auto nested = artboard->nestedArtboards()[0];
  auto mounted = nested->artboardInstance();
  REQUIRE(mounted != nullptr);

  std::vector<uint32_t> hostPath = {
      vmi->viewModelId(),
      vmi->propertyValue("child")->viewModelPropertyId()};
  // Stands in for a host global at the index of the foreign file's.
  auto global = foreignFile->globalViewModelNames()[0];
  auto hostGlobal = file->viewModelByName("Child")->createInstance();
  artboard->dataContext()->setViewModelInstanceForSlot(
      foreignFile->viewModelId(global),
      hostGlobal->instance());

  SECTION("once mounted") {}
  SECTION("after a relink")
  {
    auto child = file->viewModelByName("Child")->createInstance();
    REQUIRE(vmi->replaceViewModelByName("child", child->instance()));
  }
  SECTION("after the host rebinds") { stateMachine->rebind(); }

  REQUIRE(nested->artboardInstance() == mounted);
  auto hostChild = artboard->dataContext()->getViewModelInstance(hostPath);
  REQUIRE(hostChild != nullptr);
  auto context = mounted->dataContext();
  CHECK(context->rootViewModelInstance() == foreignVmi);
  CHECK(context->parent() == nullptr);
  CHECK(context->getViewModelInstance(hostPath) != hostChild);
  CHECK(
      context->resolveGlobalViewModel(foreignFile.get(), global.c_str()) !=
      hostGlobal->instance());
}
namespace
{
// assets/hidden_slot_release.riv: each host's layout "Page" hides when `hidden`
// is 1; inside it "Slot" is bound to `piece`. Slot is a NestedArtboard in Main,
// a NestedArtboardLeaf in MainLeaf, a NestedArtboardLayout in MainLayout, and
// in MainNested it sits in nested artboard "Inner", bound through `seat`.
// Game and Other are mounted; Empty is the slot's default.
struct HiddenSlot
{
  const char* host;
  rcp<File> file = ReadRiveFile("assets/hidden_slot_release.riv");
  std::unique_ptr<ArtboardInstance> artboard = file->artboardNamed(host);
  std::unique_ptr<StateMachineInstance> stateMachine = artboard->stateMachineAt(
      0);
  rcp<ViewModelInstance> vmi = file->createDefaultViewModelInstance(
      artboard.get());
  NestedArtboard* slot = nullptr;
  // What the hidden layout collapses: the slot, or MainNested's "Inner".
  NestedArtboard* hidden = nullptr;
  ViewModelInstanceArtboard* piece = nullptr;
  rcp<BindableArtboard> game = file->bindableArtboardNamed("Game");
  rcp<BindableArtboard> other = file->bindableArtboardNamed("Other");

  HiddenSlot(const char* hostName) : host(hostName)
  {
    stateMachine->bindViewModelInstance(vmi);
    advance();
    auto* inner = artboard->find<NestedArtboard>("Inner");
    Artboard* scope = inner != nullptr ? inner->artboardInstance()
                                       : artboard.get();
    auto model = inner != nullptr ? vmi->propertyValue("seat")
                                        ->as<ViewModelInstanceViewModel>()
                                        ->referenceViewModelInstance()
                                  : vmi;
    slot = scope->find<NestedArtboard>("Slot");
    hidden = inner != nullptr ? inner : slot;
    piece = model->propertyValue("piece")->as<ViewModelInstanceArtboard>();
    REQUIRE(slot != nullptr);
    // The fixture is binary: pin each host to the kind of slot it stands for.
    uint16_t kind = strcmp(host, "MainLeaf") == 0
                        ? NestedArtboardLeafBase::typeKey
                    : strcmp(host, "MainLayout") == 0
                        ? NestedArtboardLayoutBase::typeKey
                        : NestedArtboardBase::typeKey;
    REQUIRE(slot->coreType() == kind);
    REQUIRE(game != nullptr);
    REQUIRE(other != nullptr);
  }

  void advance() { stateMachine->advanceAndApply(0.016f); }

  void hide(bool value)
  {
    vmi->propertyValue("hidden")->as<ViewModelInstanceNumber>()->propertyValue(
        value ? 1.0f : 0.0f);
    advance();
    REQUIRE(hidden->isCollapsed() == value);
  }

  std::string mounted()
  {
    auto instance = slot->artboardInstance();
    return instance == nullptr ? "" : instance->name();
  }
};
} // namespace

TEST_CASE(
    "An artboard slot emptied while hidden lets go of its artboard now",
    "[data binding]")
{
  HiddenSlot h(GENERATE("Main", "MainLeaf", "MainLayout"));
  CAPTURE(h.host);
  h.piece->asset(h.game);
  h.advance();
  REQUIRE(h.mounted() == "Game");

  h.hide(true);
  REQUIRE(h.mounted() == "Game");

  h.piece->asset(nullptr);
  h.advance();
  CHECK(h.mounted() == "");
  // Only this test still holds Game's bindable.
  CHECK(h.game->debugging_refcnt() == 1);

  // Showing again runs only the display bind; the slot's isn't re-applied.
  auto updates = DataBindContainer::sm_dataBindUpdates;
  h.hide(false);
  CHECK(DataBindContainer::sm_dataBindUpdates - updates == 1);
  CHECK(h.mounted() == "");
  CHECK(h.game->debugging_refcnt() == 1);
}

TEST_CASE(
    "An artboard slot set while hidden waits until it shows",
    "[data binding]")
{
  HiddenSlot h(GENERATE("Main", "MainLeaf", "MainLayout"));
  CAPTURE(h.host);
  h.hide(true);

  h.piece->asset(h.other);
  h.advance();
  CHECK(h.mounted() == "");

  h.hide(false);
  CHECK(h.mounted() == "Other");
}

TEST_CASE(
    "An artboard slot set before the update that hides it still mounts",
    "[data binding]")
{
  HiddenSlot h(GENERATE("Main", "MainLeaf", "MainLayout"));
  CAPTURE(h.host);
  // Written first, so the display bind hides the slot before the slot's bind
  // runs in the same update.
  h.vmi->propertyValue("hidden")->as<ViewModelInstanceNumber>()->propertyValue(
      1.0f);
  h.piece->asset(h.other);
  h.advance();
  REQUIRE(h.hidden->isCollapsed());
  CHECK(h.mounted() == "Other");
}

TEST_CASE(
    "An artboard slot swapped while hidden lets go of the old artboard now",
    "[data binding]")
{
  HiddenSlot h(GENERATE("Main", "MainLeaf", "MainLayout"));
  CAPTURE(h.host);
  h.piece->asset(h.game);
  h.advance();
  REQUIRE(h.mounted() == "Game");

  h.hide(true);
  h.piece->asset(h.other);
  h.advance();
  CHECK(h.mounted() == "");
  CHECK(h.game->debugging_refcnt() == 1);

  // Showing runs the display bind and the slot's, once each.
  auto updates = DataBindContainer::sm_dataBindUpdates;
  h.hide(false);
  CHECK(DataBindContainer::sm_dataBindUpdates - updates == 2);
  CHECK(h.mounted() == "Other");
}

TEST_CASE(
    "An artboard slot holding an id and given a bindable while hidden mounts "
    "it when shown",
    "[data binding]")
{
  // Moving off an id passes through an empty value before the bindable is
  // stored; that must not count as the slot's final value.
  HiddenSlot h(GENERATE("Main", "MainLeaf", "MainLayout"));
  CAPTURE(h.host);
  uint32_t gameId = 0;
  while (h.file->artboard(gameId)->name() != "Game")
  {
    gameId++;
  }
  h.piece->propertyValue(gameId);
  h.advance();
  REQUIRE(h.mounted() == "Game");

  h.hide(true);
  h.piece->asset(h.other);
  h.advance();
  CHECK(h.mounted() == "");

  h.hide(false);
  CHECK(h.mounted() == "Other");
}

TEST_CASE(
    "An artboard slot swapped then emptied while hidden stays empty when shown",
    "[data binding]")
{
  HiddenSlot h(GENERATE("Main", "MainLeaf", "MainLayout"));
  CAPTURE(h.host);
  h.piece->asset(h.game);
  h.advance();
  REQUIRE(h.mounted() == "Game");

  h.hide(true);
  h.piece->asset(h.other);
  h.advance();
  REQUIRE(h.mounted() == "");

  h.piece->asset(nullptr);
  h.advance();
  CHECK(h.game->debugging_refcnt() == 1);
  CHECK(h.other->debugging_refcnt() == 1);

  // Emptied, the slot has nothing left to mount: only the display bind runs.
  auto updates = DataBindContainer::sm_dataBindUpdates;
  h.hide(false);
  CHECK(DataBindContainer::sm_dataBindUpdates - updates == 1);
  CHECK(h.mounted() == "");
}

TEST_CASE(
    "An artboard slot given an unknown id while hidden keeps its artboard",
    "[data binding]")
{
  HiddenSlot h(GENERATE("Main", "MainLeaf", "MainLayout"));
  CAPTURE(h.host);
  h.piece->asset(h.game);
  h.advance();
  REQUIRE(h.mounted() == "Game");

  h.hide(true);
  h.piece->propertyValue(9999);
  h.advance();
  CHECK(h.mounted() == "Game");

  SECTION("when shown")
  {
    h.hide(false);
    CHECK(h.mounted() == "Game");
  }
  SECTION("until emptied")
  {
    h.piece->asset(nullptr);
    h.advance();
    CHECK(h.mounted() == "");
    CHECK(h.game->debugging_refcnt() == 1);
  }
}

TEST_CASE(
    "A stateful artboard slot swapped while hidden keeps its view model "
    "instance",
    "[data binding]")
{
  auto file = ReadRiveFile("assets/stateful_source_switch.riv");
  auto artboard = file->artboardNamed("ParentArtboard");
  auto stateMachine = artboard->stateMachineAt(0);
  auto vmi = file->createDefaultViewModelInstance(artboard.get());
  stateMachine->bindViewModelInstance(vmi);
  auto advance = [&]() {
    for (int i = 0; i < 3; i++)
    {
      stateMachine->advanceAndApply(0.016f);
    }
  };
  advance();
  auto* source = vmi->propertyValue("sourceArtboard")
                     ->as<ViewModelInstanceArtboard>();
  NestedArtboard* slot = nullptr;
  for (auto nested : artboard->nestedArtboards())
  {
    if (nested->isStateful())
    {
      slot = nested;
    }
  }
  REQUIRE(slot != nullptr);
  auto bound = [slot]() {
    return slot->artboardInstance()->dataContext()->mainViewModelInstance();
  };

  // Its view model isn't the slot's own, so the slot makes it an instance.
  source->asset(file->bindableArtboardNamed("DifferentArtboardB"));
  advance();
  REQUIRE(slot->artboardInstance() != nullptr);
  // Held, so a new instance can't land on the same address.
  rcp<ViewModelInstance> before = bound();
  REQUIRE(before != nullptr);

  slot->collapse(true);
  source->asset(file->bindableArtboardNamed("DifferentArtboardB"));
  advance();
  REQUIRE(slot->artboardInstance() == nullptr);

  slot->collapse(false);
  advance();
  REQUIRE(slot->artboardInstance() != nullptr);
  CHECK(bound() == before);
}

TEST_CASE(
    "An artboard slot emptied inside a hidden nested artboard waits until it "
    "shows",
    "[data binding]")
{
  // Known limit: a collapsed NestedArtboard doesn't run its artboard's binds.
  HiddenSlot h("MainNested");
  h.piece->asset(h.game);
  h.advance();
  REQUIRE(h.mounted() == "Game");

  h.hide(true);
  h.piece->asset(nullptr);
  h.advance();
  CHECK(h.mounted() == "Game");
  CHECK(h.game->debugging_refcnt() == 2);

  h.hide(false);
  CHECK(h.mounted() == "");
  CHECK(h.game->debugging_refcnt() == 1);
}
