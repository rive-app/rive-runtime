#include <rive/viewmodel/viewmodel.hpp>
#include <rive/viewmodel/viewmodel_instance.hpp>
#include <rive/viewmodel/viewmodel_instance_viewmodel.hpp>
#include <rive/viewmodel/viewmodel_property_viewmodel.hpp>
#include <rive/viewmodel/viewmodel_instance_list.hpp>
#include <rive/viewmodel/viewmodel_instance_list_item.hpp>
#include <rive/viewmodel/viewmodel_instance_number.hpp>
#include <rive/viewmodel/viewmodel_property_number.hpp>
#include <rive/viewmodel/viewmodel_value_dependent.hpp>
#include <rive/data_bind/data_bind.hpp>
#include <rive/data_bind/data_bind_container.hpp>
#include <rive/data_bind_flags.hpp>
#include <rive/refcnt.hpp>
#include <catch.hpp>
#include <functional>

using namespace rive;

namespace
{
// Minimal value-dependent that records how many times it is asked to relink.
// This mirrors what a scripted property wrapper does: invalidate any cached
// reference to the previous instance.
class RecordingDependent : public ViewModelValueDependent
{
public:
  int relinkCount = 0;
  void relinkDataBind() override { relinkCount++; }
  void addDirt(ComponentDirt, bool) override {}
};

// Builds a parent instance with a single view-model property that references
// `initial`, mirroring how addValue is used in production (clone()).
rcp<ViewModelInstance> makeParentWithViewModelProperty(
    rcp<ViewModelInstance> initial,
    ViewModelInstanceViewModel** outProperty)
{
  auto parent = make_rcp<ViewModelInstance>();
  auto* property = new ViewModelInstanceViewModel();
  property->parentViewModelInstance(parent.get());
  property->referenceViewModelInstance(initial);
  parent->addValue(property);
  *outProperty = property;
  return parent;
}
} // namespace

// Regression: multiple dependents can share the same ViewModelInstanceViewModel
// property (e.g. several scripted property wrappers). Replacing the reference
// must invalidate *all* of them, not just the one that triggered the swap.
TEST_CASE(
    "replaceViewModelByProperty notifies every value dependent",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  auto instanceB = make_rcp<ViewModelInstance>();
  ViewModelInstanceViewModel* property = nullptr;
  auto parent = makeParentWithViewModelProperty(instanceA, &property);

  RecordingDependent depA;
  RecordingDependent depB;
  property->addDependent(&depA);
  property->addDependent(&depB);

  bool replaced = parent->replaceViewModelByProperty(property, instanceB);

  REQUIRE(replaced);
  CHECK(property->referenceViewModelInstance() == instanceB);
  CHECK(depA.relinkCount == 1);
  // The sibling dependent must also be invalidated; this is the bug that
  // left a stale cached instance behind.
  CHECK(depB.relinkCount == 1);
}

// The data-bind apply path (updateViewModel) routes through
// replaceViewModelByProperty, so its dependents must be notified too.
TEST_CASE("updateViewModel notifies value dependents", "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  auto instanceB = make_rcp<ViewModelInstance>();
  ViewModelInstanceViewModel* property = nullptr;
  auto parent = makeParentWithViewModelProperty(instanceA, &property);

  RecordingDependent dependent;
  property->addDependent(&dependent);

  property->updateViewModel(instanceB.get());

  CHECK(property->referenceViewModelInstance() == instanceB);
  CHECK(dependent.relinkCount == 1);
}

#ifdef WITH_RIVE_TOOLS
namespace
{
int g_changedCount = 0;
void countChanged(ViewModelInstanceViewModel*) { g_changedCount++; }
} // namespace
#endif

// The data-bind apply path calls updateViewModel on every advance without
// comparing first, so re-assigning the instance a property already holds must
// cost nothing: no dependent relink, no re-parent, and (in the editor) no
// changed callback. The editor answers that callback with a full artboard
// re-bind, which resets every data converter -- an interpolator loses its
// in-flight animation and the next value change snaps instead of easing.
TEST_CASE(
    "replaceViewModelByProperty is a no-op when the value is unchanged",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  ViewModelInstanceViewModel* property = nullptr;
  auto parent = makeParentWithViewModelProperty(instanceA, &property);

  RecordingDependent dependent;
  property->addDependent(&dependent);

  bool replaced = parent->replaceViewModelByProperty(property, instanceA);

  // Still reports success: the property was found and holds the value asked
  // for. Callers treat false as "no such property".
  REQUIRE(replaced);
  CHECK(property->referenceViewModelInstance() == instanceA);
  CHECK(dependent.relinkCount == 0);
}

#ifdef WITH_RIVE_TOOLS
TEST_CASE(
    "replaceViewModelByProperty only notifies tools on a real swap",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  auto instanceB = make_rcp<ViewModelInstance>();
  ViewModelInstanceViewModel* property = nullptr;
  auto parent = makeParentWithViewModelProperty(instanceA, &property);

  property->onChanged(countChanged);
  g_changedCount = 0;

  parent->replaceViewModelByProperty(property, instanceA);
  CHECK(g_changedCount == 0);

  parent->replaceViewModelByProperty(property, instanceB);
  CHECK(g_changedCount == 1);
}
#endif

namespace
{
// Parent instance whose view model exposes a named view-model property, so the
// by-name entry point can be exercised the way a runtime client reaches it.
struct NamedScene
{
  rcp<ViewModel> parentViewModel;
  rcp<ViewModel> childViewModel;
  rcp<ViewModelInstance> parent;
  ViewModelInstanceViewModel* property = nullptr;
};

NamedScene makeNamedScene(rcp<ViewModelInstance> initial)
{
  NamedScene scene;
  scene.childViewModel = make_rcp<ViewModel>();
  scene.parentViewModel = make_rcp<ViewModel>();

  auto* childProperty = new ViewModelPropertyViewModel();
  childProperty->name("child");
  childProperty->viewModelReferenceId(initial->viewModelId());
  scene.parentViewModel->addProperty(childProperty);

  scene.parent = make_rcp<ViewModelInstance>();
  scene.parent->viewModel(scene.parentViewModel.get());

  scene.property = new ViewModelInstanceViewModel();
  scene.property->viewModelProperty(childProperty);
  scene.property->parentViewModelInstance(scene.parent.get());
  scene.property->referenceViewModelInstance(initial);
  scene.parent->addValue(scene.property);
  return scene;
}
} // namespace

// Regression: the by-name API used to carry its own copy of the replace body,
// so it kept re-parenting and relinking when handed the instance already held.
// Identical operations must not behave differently depending on which entry
// point the caller used.
TEST_CASE(
    "replaceViewModelByName is a no-op when the value is unchanged",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  instanceA->viewModelId(7);
  auto scene = makeNamedScene(instanceA);

  RecordingDependent dependent;
  scene.property->addDependent(&dependent);

  bool replaced = scene.parent->replaceViewModelByName("child", instanceA);

  REQUIRE(replaced);
  CHECK(scene.property->referenceViewModelInstance() == instanceA);
  CHECK(dependent.relinkCount == 0);
}

TEST_CASE(
    "replaceViewModelByName still swaps a different instance",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  instanceA->viewModelId(7);
  auto instanceB = make_rcp<ViewModelInstance>();
  instanceB->viewModelId(7);
  auto scene = makeNamedScene(instanceA);

  RecordingDependent dependent;
  scene.property->addDependent(&dependent);

  bool replaced = scene.parent->replaceViewModelByName("child", instanceB);

  REQUIRE(replaced);
  CHECK(scene.property->referenceViewModelInstance() == instanceB);
  CHECK(dependent.relinkCount == 1);
}

// The by-name API no longer requires the instance to come from the
// property's declared view model.
TEST_CASE(
    "replaceViewModelByName accepts an instance of another view model",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  instanceA->viewModelId(7);
  auto other = make_rcp<ViewModelInstance>();
  other->viewModelId(9);
  auto scene = makeNamedScene(instanceA);

  RecordingDependent dependent;
  scene.property->addDependent(&dependent);

  bool replaced = scene.parent->replaceViewModelByName("child", other);

  REQUIRE(replaced);
  CHECK(scene.property->referenceViewModelInstance() == other);
  CHECK(dependent.relinkCount == 1);
}

// The removed view model id check used to be the only thing between a name
// that names a non view model property and treating its value as one.
TEST_CASE(
    "replaceViewModelByName refuses a property that is not a view model",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  auto scene = makeNamedScene(instanceA);

  auto* numberProperty = new ViewModelPropertyNumber();
  numberProperty->name("count");
  scene.parentViewModel->addProperty(numberProperty);
  auto* numberValue = new ViewModelInstanceNumber();
  numberValue->viewModelProperty(numberProperty);
  numberValue->propertyValue(3.0f);
  scene.parent->addValue(numberValue);

  auto other = make_rcp<ViewModelInstance>();
  CHECK_FALSE(scene.parent->replaceViewModelByName("count", other));
  CHECK(numberValue->propertyValue() == 3.0f);
  CHECK(other->debugging_refcnt() == 1);
}

TEST_CASE("replaceViewModelByName refuses a null instance", "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  auto scene = makeNamedScene(instanceA);

  CHECK_FALSE(scene.parent->replaceViewModelByName("child", nullptr));
  CHECK(scene.property->referenceViewModelInstance() == instanceA);
}

TEST_CASE(
    "replaceViewModelByName refuses a name the view model lacks",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  auto scene = makeNamedScene(instanceA);

  CHECK_FALSE(scene.parent->replaceViewModelByName(
      "missing",
      make_rcp<ViewModelInstance>()));
  CHECK(scene.property->referenceViewModelInstance() == instanceA);
}

namespace
{
class RelinkingContainer : public DataBindContainer
{
public:
  int relinks = 0;
  std::function<void()> onRelink;
  void relinkDataContext() override
  {
    relinks++;
    if (onRelink)
    {
      onRelink();
    }
  }
};
} // namespace

// A relink can drop a later dependent, as a nested artboard leaving this
// instance does.
TEST_CASE(
    "rebindDependents relinks each remaining dependent once when one is "
    "dropped mid-walk",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  auto instanceB = make_rcp<ViewModelInstance>();
  ViewModelInstanceViewModel* property = nullptr;
  auto parent = makeParentWithViewModelProperty(instanceA, &property);

  RelinkingContainer first;
  RelinkingContainer dropped;
  RelinkingContainer last;
  first.onRelink = [&]() { parent->removeDependent(&dropped); };
  parent->addDependent(&first);
  parent->addDependent(&dropped);
  parent->addDependent(&last);

  REQUIRE(parent->replaceViewModelByProperty(property, instanceB));
  CHECK(first.relinks == 1);
  CHECK(dropped.relinks == 0);
  CHECK(last.relinks == 1);
}

// Sixteen dependents fill the list, so the one added mid-walk reallocates it.
TEST_CASE(
    "rebindDependents relinks each dependent once when a relink adds one",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  auto instanceB = make_rcp<ViewModelInstance>();
  ViewModelInstanceViewModel* property = nullptr;
  auto parent = makeParentWithViewModelProperty(instanceA, &property);

  RelinkingContainer added;
  RelinkingContainer dependents[16];
  dependents[0].onRelink = [&]() { parent->addDependent(&added); };
  for (auto& dependent : dependents)
  {
    parent->addDependent(&dependent);
  }

  REQUIRE(parent->replaceViewModelByProperty(property, instanceB));
  for (auto& dependent : dependents)
  {
    CHECK(dependent.relinks == 1);
  }
  CHECK(added.relinks == 0);
}

// Holding itself would nest the instance under itself, and the rebind walks
// over parents and nested instances would recurse until the stack overflows.
TEST_CASE(
    "replaceViewModelByName refuses the instance that holds the property",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  auto scene = makeNamedScene(instanceA);

  CHECK_FALSE(scene.parent->replaceViewModelByName("child", scene.parent));
  CHECK(scene.property->referenceViewModelInstance() == instanceA);
}

TEST_CASE(
    "replaceViewModelByProperty refuses an instance that holds the parent",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  ViewModelInstanceViewModel* property = nullptr;
  auto parent = makeParentWithViewModelProperty(instanceA, &property);

  ViewModelInstanceViewModel* middleProperty = nullptr;
  auto middle = makeParentWithViewModelProperty(parent, &middleProperty);
  ViewModelInstanceViewModel* outerProperty = nullptr;
  auto outer = makeParentWithViewModelProperty(middle, &outerProperty);

  RecordingDependent dependent;
  property->addDependent(&dependent);

  CHECK_FALSE(parent->replaceViewModelByProperty(property, outer));
  CHECK(property->referenceViewModelInstance() == instanceA);
  CHECK(dependent.relinkCount == 0);
}

TEST_CASE(
    "replaceViewModelByProperty refuses an instance whose list holds the "
    "parent",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  ViewModelInstanceViewModel* property = nullptr;
  auto parent = makeParentWithViewModelProperty(instanceA, &property);

  auto holder = make_rcp<ViewModelInstance>();
  auto* list = new ViewModelInstanceList();
  list->parentViewModelInstance(holder.get());
  holder->addValue(list);
  auto item = make_rcp<ViewModelInstanceListItem>();
  item->viewModelInstance(parent);
  list->addItem(item);

  CHECK_FALSE(parent->replaceViewModelByProperty(property, holder));
  CHECK(property->referenceViewModelInstance() == instanceA);

  // Break the holder -> parent link so neither outlives the test.
  list->removeItem(item);
}

// An instance reached through several properties is shared, not a cycle.
TEST_CASE(
    "replaceViewModelByProperty accepts an instance that shares a child",
    "[viewmodel]")
{
  auto instanceA = make_rcp<ViewModelInstance>();
  ViewModelInstanceViewModel* property = nullptr;
  auto parent = makeParentWithViewModelProperty(instanceA, &property);

  auto shared = make_rcp<ViewModelInstance>();
  ViewModelInstanceViewModel* firstProperty = nullptr;
  auto holder = makeParentWithViewModelProperty(shared, &firstProperty);
  auto* secondProperty = new ViewModelInstanceViewModel();
  secondProperty->parentViewModelInstance(holder.get());
  secondProperty->referenceViewModelInstance(shared);
  holder->addValue(secondProperty);

  REQUIRE(parent->replaceViewModelByProperty(property, holder));
  CHECK(property->referenceViewModelInstance() == holder);
}

// A swap can point a two-way bind's path at another type: a number sitting
// where the bound view model property was. The bind on the view model
// property must then neither crash reading its target nor write into the
// number.
TEST_CASE(
    "a two-way bind on a view model property ignores a number source",
    "[viewmodel]")
{
  auto held = make_rcp<ViewModelInstance>();
  ViewModelInstanceViewModel* property = nullptr;
  auto parent = makeParentWithViewModelProperty(held, &property);
  auto number = make_rcp<ViewModelInstanceNumber>();
  number->propertyValue(3.0f);

  DataBind bind;
  bind.propertyKey(ViewModelInstanceViewModelBase::propertyValuePropertyKey);
  bind.flags(
      static_cast<uint32_t>(DataBindFlags::TwoWay) |
      static_cast<uint32_t>(DataBindFlags::ToSource));
  bind.target(property);
  bind.source(number);
  bind.bind();
  bind.updateSourceBinding();
  bind.updateSourceBinding();

  CHECK(property->referenceViewModelInstance() == held);
  CHECK(number->propertyValue() == 3.0f);
}
