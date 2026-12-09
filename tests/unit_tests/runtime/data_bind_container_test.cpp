#include <catch.hpp>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include "rive/component_dirt.hpp"
#include "rive/custom_property_boolean.hpp"
#include "rive/custom_property_color.hpp"
#include "rive/custom_property_enum.hpp"
#include "rive/custom_property_number.hpp"
#include "rive/custom_property_string.hpp"
#include "rive/artboard.hpp"
#include "rive/bindable_artboard.hpp"
#include "rive/viewmodel/viewmodel_instance_artboard.hpp"
#include "rive/viewmodel/viewmodel_instance_boolean.hpp"
#include "rive/viewmodel/viewmodel_instance_color.hpp"
#include "rive/viewmodel/viewmodel_instance_string.hpp"
#include "rive/data_bind/data_bind.hpp"
#include "rive/data_bind/data_bind_container.hpp"
#include "rive/data_bind/converters/data_converter_formula.hpp"
#include "rive/data_bind/converters/data_converter_group.hpp"
#include "rive/data_bind/converters/data_converter_operation_viewmodel.hpp"
#include "rive/data_bind/data_context.hpp"
#include "rive/data_bind_flags.hpp"
#include "rive/viewmodel/viewmodel_instance.hpp"
#include "rive/viewmodel/viewmodel_instance_enum.hpp"
#include "rive/viewmodel/viewmodel_instance_number.hpp"

using namespace rive;

namespace
{

class TestContainer : public DataBindContainer
{
public:
  using DataBindContainer::bindDataBindsFromContext;
  using DataBindContainer::dataBindContext;
  using DataBindContainer::deleteDataBinds;
  using DataBindContainer::unbindDataBinds;
};

class TestDataBind : public DataBind
{
public:
  int updateCalls = 0;
  int updateSourceBindingCalls = 0;
  std::function<void()> onUpdate;

  void update(ComponentDirt value) override
  {
    updateCalls++;
    if (onUpdate)
    {
      onUpdate();
    }
  }
  void updateSourceBinding(bool invalidate = false) override
  {
    updateSourceBindingCalls++;
  }
};

// bindFromContext/unbind are protected on DataConverterFormula.
class TestFormula : public DataConverterFormula
{
public:
  using DataConverterFormula::bindFromContext;
  using DataConverterFormula::unbind;
};

class TestOperationViewModel : public DataConverterOperationViewModel
{
public:
  void sourcePath(std::vector<uint32_t> path)
  {
    *m_sourcePathIds.ensureAllocated() = path;
  }
};

bool isDependent(ViewModelInstanceValue* value, ViewModelValueDependent* d)
{
  auto& dependents = value->dependents();
  return std::find(dependents.begin(), dependents.end(), d) != dependents.end();
}

// A view model instance with a single number at path {1, 2}.
rcp<DataContext> makeNumberContext(ViewModelInstanceNumber** number)
{
  auto instance = make_rcp<ViewModelInstance>();
  instance->viewModelId(1);
  *number = new ViewModelInstanceNumber();
  (*number)->viewModelPropertyId(2);
  instance->addValue(*number);
  return make_rcp<DataContext>(instance);
}

TestDataBind* makeBind(DataBindFlags f = DataBindFlags::ToTarget)
{
  auto* b = new TestDataBind();
  b->flags(static_cast<uint32_t>(f));
  return b;
}

} // namespace

TEST_CASE(
    "addDataBind registers backpointer and persisting flag",
    "[data_bind_container]")
{
  TestContainer c;
  auto* toTarget = makeBind(DataBindFlags::ToTarget);
  auto* toSource = makeBind(DataBindFlags::ToSource);

  c.addDataBind(toTarget);
  c.addDataBind(toSource);

  REQUIRE(toTarget->m_container == &c);
  REQUIRE(toSource->m_container == &c);
  REQUIRE(toTarget->inPersistingList() == false);
  REQUIRE(toSource->inPersistingList() == true);

  c.deleteDataBinds();
}

TEST_CASE(
    "removeDataBind clears backpointer and membership flags",
    "[data_bind_container]")
{
  TestContainer c;
  auto* b = makeBind(DataBindFlags::ToSource);
  c.addDataBind(b);
  c.addDirtyDataBind(b); // no-op for toSource, but exercises the path

  REQUIRE(b->m_container == &c);
  REQUIRE(b->inPersistingList() == true);

  c.removeDataBind(b);

  REQUIRE(b->m_container == nullptr);
  REQUIRE(b->inPersistingList() == false);
  REQUIRE(b->inDirtyList() == false);

  delete b;
}

TEST_CASE(
    "addDirtyDataBind dedupes via inDirtyList flag",
    "[data_bind_container]")
{
  TestContainer c;
  auto* b = makeBind(DataBindFlags::ToTarget);
  c.addDataBind(b);
  b->dirt(ComponentDirt::Bindings);

  REQUIRE(b->inDirtyList() == false);
  c.addDirtyDataBind(b);
  REQUIRE(b->inDirtyList() == true);

  // Spam-add — should all early-return on the flag.
  for (int i = 0; i < 25; i++)
  {
    c.addDirtyDataBind(b);
  }

  c.updateDataBinds();

  // If dedupe were broken, update() would have been called once per entry.
  REQUIRE(b->updateCalls == 1);
  REQUIRE(b->inDirtyList() == false);

  c.deleteDataBinds();
}

TEST_CASE("recursive updateDataBinds is rejected", "[data_bind_container]")
{
  TestContainer c;
  auto* b = makeBind(DataBindFlags::ToSource);
  c.addDataBind(b);
  b->dirt(ComponentDirt::Bindings);

  // External flag — must NOT self-clear b->onUpdate inside the lambda;
  // doing so destroys the std::function storage holding the running
  // lambda and leaves `this` dangling for the rest of the call.
  bool fired = false;
  b->onUpdate = [&]() {
    if (fired)
    {
      return;
    }
    fired = true;
    c.updateDataBinds();
  };

  c.updateDataBinds();

  // Outer call ran update() once; the inner recursive call must have
  // early-returned without touching the loops.
  REQUIRE(b->updateCalls == 1);

  c.deleteDataBinds();
}

TEST_CASE(
    "addDataBind during update is deferred and flushed after",
    "[data_bind_container]")
{
  TestContainer c;
  auto* b = makeBind(DataBindFlags::ToSource);
  auto* added = makeBind(DataBindFlags::ToSource);
  c.addDataBind(b);
  b->dirt(ComponentDirt::Bindings);

  bool fired = false;
  b->onUpdate = [&]() {
    if (fired)
    {
      return;
    }
    fired = true;
    c.addDataBind(added);
    // Defer means the new bind is NOT live yet during outer iteration.
    REQUIRE(added->m_container == nullptr);
    REQUIRE(added->inPersistingList() == false);
  };

  c.updateDataBinds();

  // Flush completed after the loops ran — the deferred add lands now.
  REQUIRE(added->m_container == &c);
  REQUIRE(added->inPersistingList() == true);
  // It was added post-iteration, so its update() should not run this tick.
  REQUIRE(added->updateCalls == 0);
  REQUIRE(b->updateCalls == 1);

  c.deleteDataBinds();
}

TEST_CASE(
    "removeDataBind during update is deferred and flushed after",
    "[data_bind_container]")
{
  TestContainer c;
  auto* b = makeBind(DataBindFlags::ToSource);
  auto* toRemove = makeBind(DataBindFlags::ToSource);
  c.addDataBind(b);
  c.addDataBind(toRemove);
  b->dirt(ComponentDirt::Bindings);

  bool fired = false;
  b->onUpdate = [&]() {
    if (fired)
    {
      return;
    }
    fired = true;
    c.removeDataBind(toRemove);
    // Defer means toRemove stays in the lists until the flush; if the
    // removal happened inline, m_persistingDataBinds erase would
    // invalidate the active range-for iterator (crash) and the
    // backpointer would already be null here.
    REQUIRE(toRemove->m_container == &c);
    REQUIRE(toRemove->inPersistingList() == true);
  };

  c.updateDataBinds();

  REQUIRE(toRemove->m_container == nullptr);
  REQUIRE(toRemove->inPersistingList() == false);

  c.deleteDataBinds();
  delete toRemove;
}

TEST_CASE(
    "same-tick add then remove of the same bind resolves to removed",
    "[data_bind_container]")
{
  TestContainer c;
  auto* b = makeBind(DataBindFlags::ToSource);
  auto* transient = makeBind(DataBindFlags::ToSource);
  c.addDataBind(b);
  b->dirt(ComponentDirt::Bindings);

  bool fired = false;
  b->onUpdate = [&]() {
    if (fired)
    {
      return;
    }
    fired = true;
    c.addDataBind(transient);    // queued in pendingAdditions
    c.removeDataBind(transient); // queued in pendingRemovals
  };

  c.updateDataBinds();

  // Additions flush before removals, so the chronological add-then-remove
  // resolves to: bind ends up removed.
  REQUIRE(transient->m_container == nullptr);
  REQUIRE(transient->inPersistingList() == false);

  c.deleteDataBinds();
  delete transient;
}

TEST_CASE(
    "pending-dirty binds swap into dirty on next tick",
    "[data_bind_container]")
{
  TestContainer c;
  auto* driver = makeBind(DataBindFlags::ToSource);
  auto* dependent = makeBind(DataBindFlags::ToTarget);
  c.addDataBind(driver);
  c.addDataBind(dependent);
  driver->dirt(ComponentDirt::Bindings);

  bool fired = false;
  driver->onUpdate = [&]() {
    if (fired)
    {
      return;
    }
    fired = true;
    // Marking another bind dirty while processing — should land in
    // m_pendingDirtyDataBinds, not m_dirtyDataBinds.
    dependent->dirt(ComponentDirt::Bindings);
    c.addDirtyDataBind(dependent);
    REQUIRE(dependent->inDirtyList() == true);
  };

  c.updateDataBinds();

  // Dependent was queued mid-processing — should not have been updated yet.
  REQUIRE(dependent->updateCalls == 0);
  // But should still be flagged for next tick (lives in dirty list now).
  REQUIRE(dependent->inDirtyList() == true);

  c.updateDataBinds();

  // Second tick — dependent is in the dirty list, gets processed once,
  // flag cleared.
  REQUIRE(dependent->updateCalls == 1);
  REQUIRE(dependent->inDirtyList() == false);

  c.deleteDataBinds();
}

TEST_CASE(
    "source-originated dirt does not run target->source",
    "[data_bind_container]")
{
  // A non-persisting bind carrying only source-flavored dirt must NOT trigger
  // the target->source apply — otherwise (once a converter's Dependents dirt
  // invalidates the cached value) it clobbers the source's fresh value with
  // the stale target before update() propagates it.
  TestContainer c;
  auto* b = makeBind(DataBindFlags::ToTarget);
  c.addDataBind(b);
  REQUIRE(b->inPersistingList() == false);
  b->dirt(ComponentDirt::Bindings);
  c.addDirtyDataBind(b);

  c.updateDataBinds();

  CHECK(b->updateCalls == 1);
  CHECK(b->updateSourceBindingCalls == 0);

  // Same, but for the interpolator-driven frame shape that markConverterDirty
  // produces (Bindings | Dependents) — the Dependents bit must not re-open
  // the target->source path for a source-originated change.
  b->dirt(ComponentDirt::Bindings | ComponentDirt::Dependents);
  c.addDirtyDataBind(b);
  c.updateDataBinds();
  CHECK(b->updateSourceBindingCalls == 0);

  c.deleteDataBinds();
}

TEST_CASE("target-originated dirt runs target->source", "[data_bind_container]")
{
  TestContainer c;
  auto* b = makeBind(DataBindFlags::ToTarget);
  c.addDataBind(b);
  b->dirt(ComponentDirt::BindingsTarget);
  c.addDirtyDataBind(b);

  c.updateDataBinds();

  CHECK(b->updateSourceBindingCalls == 1);

  c.deleteDataBinds();
}

TEST_CASE(
    "persisting bind polls target->source regardless of origin",
    "[data_bind_container]")
{
  // Polled (non-push) toSource targets never receive BindingsTarget, so the
  // gate must still run target->source for them every frame.
  TestContainer c;
  auto* b = makeBind(DataBindFlags::ToSource);
  c.addDataBind(b);
  REQUIRE(b->inPersistingList() == true);
  b->dirt(ComponentDirt::Bindings);

  c.updateDataBinds();

  CHECK(b->updateSourceBindingCalls == 1);

  c.deleteDataBinds();
}

TEST_CASE("addDirt latches a single change origin", "[data_bind_container]")
{
  auto* b = makeBind(DataBindFlags::ToTarget);
  b->addDirt(ComponentDirt::Bindings, false);
  CHECK(b->targetOrigin() == false);
  b->addDirt(ComponentDirt::BindingsTarget, false);
  CHECK(b->targetOrigin() == true);
  // Suppressed self-notify must not flip the latched origin.
  b->suppressDirt(true);
  b->addDirt(ComponentDirt::Bindings, false);
  CHECK(b->targetOrigin() == true);
  b->suppressDirt(false);
  delete b;

  // Reconcile marks both bits — the favored direction wins the origin.
  auto* favorTarget = makeBind(DataBindFlags::TwoWay);
  favorTarget->addDirt(
      ComponentDirt::Bindings | ComponentDirt::BindingsTarget,
      false);
  CHECK(favorTarget->targetOrigin() == true);
  delete favorTarget;

  auto* favorSource = makeBind(
      DataBindFlags::TwoWay | DataBindFlags::SourceToTargetRunsFirst);
  favorSource->addDirt(
      ComponentDirt::Bindings | ComponentDirt::BindingsTarget,
      false);
  CHECK(favorSource->targetOrigin() == false);
  delete favorSource;
}

// The container's data context is a single owning member. Artboard and
// StateMachineInstance used to keep their own rcp<DataContext> alongside this
// one, and only the derived copy was cleared by clearDataContext() — leaving
// the pointer addDataBind() reads pointing at a context that could already be
// freed. There is one member now, so binding must take a reference and every
// clear must release it.
TEST_CASE(
    "container owns the data context it is bound to",
    "[data_bind_container]")
{
  auto context = make_rcp<DataContext>(rcp<ViewModelInstance>(nullptr));
  REQUIRE(context->debugging_refcnt() == 1);

  {
    TestContainer c;
    REQUIRE(c.dataBindContext() == nullptr);

    c.bindDataBindsFromContext(context);
    CHECK(c.dataBindContext() == context);
    // The container holds the context alive; it is not a bare observer.
    CHECK(context->debugging_refcnt() == 2);

    c.unbindDataBinds();
    CHECK(c.dataBindContext() == nullptr);
    CHECK(context->debugging_refcnt() == 1);

    // Rebind, then let the container fall out of scope still bound.
    c.bindDataBindsFromContext(context);
    CHECK(context->debugging_refcnt() == 2);
  }

  CHECK(context->debugging_refcnt() == 1);
}

TEST_CASE(
    "clearing the container context clears what addDataBind reads",
    "[data_bind_container]")
{
  TestContainer c;
  auto context = make_rcp<DataContext>(rcp<ViewModelInstance>(nullptr));
  c.bindDataBindsFromContext(context);
  CHECK(c.dataBindContext() == context);

  // Drop every other reference. Before the members were unified this is the
  // point where the container was left holding a dangling raw pointer.
  c.dataBindContext(nullptr);
  context = nullptr;

  CHECK(c.dataBindContext() == nullptr);
  // addDataBind() consults the context; with nothing bound it must simply
  // take ownership of the bind and not dereference anything.
  auto* bind = makeBind();
  c.addDataBind(bind);
  CHECK(bind->m_container == &c);
  c.deleteDataBinds();
}

// DataConverterGroup and DataConverterFormula both bind through
// DataConverter::bindFromContext, which takes an owning reference to the
// context. Their unbind() overrides do specialized cleanup of their own, so
// they must still delegate to the base — otherwise that reference, and the
// whole view-model graph hanging off it, outlives the unbind and is only
// released when the converter is destroyed.
TEST_CASE("converter unbind releases the data context", "[data_bind_container]")
{
  auto context = make_rcp<DataContext>(rcp<ViewModelInstance>(nullptr));
  REQUIRE(context->debugging_refcnt() == 1);

  {
    DataConverterGroup group;
    group.bindFromContext(context.get(), nullptr);
    CHECK(context->debugging_refcnt() == 2);
    group.unbind();
    CHECK(context->debugging_refcnt() == 1);
  }

  {
    TestFormula formula;
    formula.bindFromContext(context.get(), nullptr);
    CHECK(context->debugging_refcnt() == 2);
    formula.unbind();
    CHECK(context->debugging_refcnt() == 1);
  }

  CHECK(context->debugging_refcnt() == 1);
}

// A rebind that resolves the bind to another value rebinds its converter
// without unbinding it first. A formula left registered on the old value made
// that value's next change call into the formula after it was deleted
// (RIVE_NATIVE-16Y).
TEST_CASE("formula rebind leaves the previous source", "[data_bind_container]")
{
  auto context = make_rcp<DataContext>(rcp<ViewModelInstance>(nullptr));
  auto first = make_rcp<ViewModelInstanceEnum>();
  auto second = make_rcp<ViewModelInstanceEnum>();
  auto* bind = makeBind();
  TestFormula formula;

  bind->source(first);
  formula.bindFromContext(context.get(), bind);
  CHECK(isDependent(first.get(), &formula));

  bind->clearSource();
  bind->source(second);
  formula.bindFromContext(context.get(), bind);
  CHECK_FALSE(isDependent(first.get(), &formula));
  CHECK(isDependent(second.get(), &formula));

  formula.unbind();
  CHECK_FALSE(isDependent(second.get(), &formula));
  delete bind;
}

// The operation converter subscribes to the number it reads so its bind
// re-runs when that number changes. It must unsubscribe, or the number points
// at the converter after the converter is deleted.
TEST_CASE(
    "operation view model converter unsubscribes from its operand",
    "[data_bind_container]")
{
  ViewModelInstanceNumber* first = nullptr;
  ViewModelInstanceNumber* second = nullptr;
  auto firstContext = makeNumberContext(&first);
  auto secondContext = makeNumberContext(&second);
  auto* bind = makeBind();

  SECTION("unbind")
  {
    TestOperationViewModel converter;
    converter.sourcePath({1, 2});
    converter.bindFromContext(firstContext.get(), bind);
    converter.bindFromContext(firstContext.get(), bind);
    CHECK(first->dependents().size() == 1);
    CHECK(isDependent(first, &converter));

    converter.unbind();
    CHECK_FALSE(isDependent(first, &converter));
  }

  SECTION("rebind to another operand")
  {
    TestOperationViewModel converter;
    converter.sourcePath({1, 2});
    converter.bindFromContext(firstContext.get(), bind);
    converter.bindFromContext(secondContext.get(), bind);
    CHECK_FALSE(isDependent(first, &converter));
    CHECK(isDependent(second, &converter));
    converter.unbind();
  }

  SECTION("destroyed while bound")
  {
    ViewModelValueDependent* dependent = nullptr;
    {
      TestOperationViewModel converter;
      converter.sourcePath({1, 2});
      converter.bindFromContext(firstContext.get(), bind);
      dependent = &converter;
    }
    CHECK_FALSE(isDependent(first, dependent));
  }

  SECTION("operand changes re-run the bind")
  {
    TestOperationViewModel converter;
    converter.sourcePath({1, 2});
    converter.bindFromContext(firstContext.get(), bind);
    first->propertyValue(5.0f);
    CHECK(enums::is_flag_set(bind->dirt(), ComponentDirt::Bindings));
    converter.unbind();
  }

  // The operand can also be the bind's own source, or another converter's
  // operand. Leaving it must not drop their subscriptions.
  SECTION("rebind keeps subscriptions it shares")
  {
    bind->source(ref_rcp(first));
    TestOperationViewModel moved;
    TestOperationViewModel kept;
    moved.sourcePath({1, 2});
    kept.sourcePath({1, 2});
    moved.bindFromContext(firstContext.get(), bind);
    kept.bindFromContext(firstContext.get(), bind);

    moved.bindFromContext(secondContext.get(), bind);
    CHECK(isDependent(first, bind));
    CHECK(isDependent(first, &kept));
    CHECK_FALSE(isDependent(first, &moved));
    CHECK(isDependent(second, &moved));

    moved.unbind();
    kept.unbind();
    bind->clearSource();
  }

  delete bind;
}

TEST_CASE(
    "TwoWay string validation reaches the target after a source callback",
    "[data_bind_container]")
{
  struct HexFilter : ViewModelInstanceValueDelegate
  {
    ViewModelInstanceString* source;
    void valueChanged() override
    {
      auto text = source->propertyValue();
      text.erase(std::remove(text.begin(), text.end(), 'G'), text.end());
      source->propertyValue(text);
    }
  } filter;

  auto source = make_rcp<ViewModelInstanceString>();
  source->propertyValue("123456");
  filter.source = source.get();
  source->addDelegate(&filter);
  CustomPropertyString target;
  target.propertyValue("123456");
  TestContainer container;
  auto* bind = new DataBind();
  const bool sourceFirst = GENERATE(false, true);
  CAPTURE(sourceFirst);
  auto flags = DataBindFlags::TwoWay;
  if (sourceFirst)
  {
    flags = flags | DataBindFlags::SourceToTargetRunsFirst;
  }
  bind->flags(static_cast<uint32_t>(flags));
  bind->propertyKey(CustomPropertyString::propertyValuePropertyKey);
  bind->target(&target);
  bind->source(source);
  bind->bind();
  container.addDataBind(bind);
  // A newly constructed bind is already dirty before it has a container.
  container.addDirtyDataBind(bind);
  container.updateDataBinds();
  REQUIRE(target.propertyValue() == "123456");

  target.propertyValue("12G3456");
  container.updateDataBinds();
  // Reentrant writes are queued for the next data-bind pass, just as a
  // state machine advancing the text field drains them before drawing.
  container.updateDataBinds();
  CHECK(source->propertyValue() == "123456");
  CHECK(target.propertyValue() == "123456");

  // A later valid edit must still propagate; the correction cannot leave a
  // stale cached target or keep feeding back forever.
  target.propertyValue("ABCDEF");
  container.updateDataBinds();
  CHECK(source->propertyValue() == "ABCDEF");
  CHECK(target.propertyValue() == "ABCDEF");
  CHECK(bind->dirt() == ComponentDirt::None);
  source->removeDelegate(&filter);
  container.deleteDataBinds();
}

namespace
{
template <typename Source, typename Target, typename Value>
void checkScalarValidation(Value initial, Value rejected, Value corrected)
{
  struct Validator : ViewModelInstanceValueDelegate
  {
    Source* source;
    Value rejected;
    Value corrected;
    bool enabled = true;
    void valueChanged() override
    {
      if (enabled && source->propertyValue() == rejected)
      {
        source->propertyValue(corrected);
      }
    }
  } validator;

  auto source = make_rcp<Source>();
  source->propertyValue(initial);
  validator.source = source.get();
  validator.rejected = rejected;
  validator.corrected = corrected;
  source->addDelegate(&validator);
  Target target;
  target.propertyValue(initial);
  TestContainer container;
  auto* bind = new DataBind();
  const bool sourceFirst = GENERATE(false, true);
  CAPTURE(sourceFirst);
  auto flags = DataBindFlags::TwoWay;
  if (sourceFirst)
  {
    flags = flags | DataBindFlags::SourceToTargetRunsFirst;
  }
  bind->flags(static_cast<uint32_t>(flags));
  bind->propertyKey(Target::propertyValuePropertyKey);
  bind->target(&target);
  bind->source(source);
  bind->bind();
  container.addDataBind(bind);
  container.addDirtyDataBind(bind);
  container.updateDataBinds();
  REQUIRE(target.propertyValue() == initial);

  target.propertyValue(rejected);
  container.updateDataBinds();
  container.updateDataBinds();
  CHECK(source->propertyValue() == corrected);
  CHECK(target.propertyValue() == corrected);
  CHECK(bind->dirt() == ComponentDirt::None);

  // Accept that same value next time: the corrected target cache must not
  // mistake the next edit for the earlier rejected one.
  validator.enabled = false;
  target.propertyValue(rejected);
  container.updateDataBinds();
  CHECK(source->propertyValue() == rejected);
  CHECK(target.propertyValue() == rejected);
  CHECK(bind->dirt() == ComponentDirt::None);
  source->removeDelegate(&validator);
  container.deleteDataBinds();
}
} // namespace

TEST_CASE(
    "TwoWay number validation reaches the target",
    "[data_bind_container]")
{
  checkScalarValidation<ViewModelInstanceNumber, CustomPropertyNumber>(
      5.0f,
      150.0f,
      100.0f);
}

TEST_CASE(
    "TwoWay boolean validation reaches the target",
    "[data_bind_container]")
{
  checkScalarValidation<ViewModelInstanceBoolean, CustomPropertyBoolean>(
      false,
      true,
      false);
}

TEST_CASE("TwoWay color validation reaches the target", "[data_bind_container]")
{
  checkScalarValidation<ViewModelInstanceColor, CustomPropertyColor>(
      0x00112233,
      0x00445566,
      0x00778899);
}

TEST_CASE("TwoWay enum validation reaches the target", "[data_bind_container]")
{
  checkScalarValidation<ViewModelInstanceEnum, CustomPropertyEnum>(0u, 5u, 2u);
}

TEST_CASE(
    "An unchanged NaN does not queue a source correction",
    "[data_bind_container]")
{
  auto source = make_rcp<ViewModelInstanceNumber>();
  CustomPropertyNumber target;
  TestContainer container;
  auto* bind = new DataBind();
  const bool sourceFirst = GENERATE(false, true);
  CAPTURE(sourceFirst);
  auto flags = DataBindFlags::TwoWay;
  if (sourceFirst)
  {
    flags = flags | DataBindFlags::SourceToTargetRunsFirst;
  }
  bind->flags(static_cast<uint32_t>(flags));
  bind->propertyKey(CustomPropertyNumber::propertyValuePropertyKey);
  bind->target(&target);
  bind->source(source);
  bind->bind();
  container.addDataBind(bind);
  container.addDirtyDataBind(bind);
  container.updateDataBinds();

  target.propertyValue(std::numeric_limits<float>::quiet_NaN());
  container.updateDataBinds();
  CHECK(std::isnan(source->propertyValue()));
  CHECK(std::isnan(target.propertyValue()));
  CHECK(bind->dirt() == ComponentDirt::None);
  container.deleteDataBinds();
}

TEST_CASE(
    "An artboard property bound to another follows a script's artboard and "
    "its clearing",
    "[data_bind_container]")
{
  Artboard artboard;
  auto bindable = make_rcp<BindableArtboard>(&artboard);
  auto source = make_rcp<ViewModelInstanceArtboard>();
  ViewModelInstanceArtboard target;
  TestContainer container;
  auto* bind = new DataBind();
  bind->propertyKey(ViewModelInstanceArtboardBase::propertyValuePropertyKey);
  bind->target(&target);
  bind->source(source);
  bind->bind();
  container.addDataBind(bind);
  container.addDirtyDataBind(bind);

  source->asset(bindable);
  container.updateDataBinds();
  CHECK(target.asset() == bindable);

  // Both sit at the sentinel id now, so the clearing can't travel as an id.
  source->asset(nullptr);
  container.updateDataBinds();
  CHECK(target.asset() == nullptr);
  CHECK(target.isEmpty());
  container.deleteDataBinds();
}
