#include "rive/animation/state_machine_instance.hpp"
#include "rive/artboard.hpp"
#include "rive/draw_rules.hpp"
#include "rive/draw_target.hpp"
#include "rive/drawable.hpp"
#include "rive/file.hpp"
#include "rive/viewmodel/viewmodel_instance.hpp"
#include "rive/viewmodel/viewmodel_instance_enum.hpp"
#include "rive/viewmodel/viewmodel_instance_number.hpp"
#include "rive/viewmodel/viewmodel_instance_string.hpp"
#include "rive_file_reader.hpp"
#include <catch.hpp>
#include <cmath>
#include <limits>

// Data binding selects a DrawRules' active rule the way it selects a Solo's
// active child: a number by position (0 is Normal, 1..n the rules), a string or
// an enum by the rule's name (no match is Normal). The fixture comes from
// packages/rive_core/test/generate_draw_rules_bind_riv_test.dart: five owners
// with rules Front (after Top) and Back (before Bottom).

using namespace rive;

namespace
{
struct RulesScene
{
  rcp<File> file;
  std::unique_ptr<ArtboardInstance> artboard;
  std::unique_ptr<StateMachineInstance> stateMachine;
  rcp<ViewModelInstance> vmi;

  RulesScene()
  {
    file = ReadRiveFile("assets/draw_rules_bind.riv");
    artboard = file->artboardNamed("Main");
    REQUIRE(artboard != nullptr);
    stateMachine = artboard->stateMachineAt(0);
    REQUIRE(stateMachine != nullptr);
    vmi = file->createViewModelInstance(artboard->viewModelId(), 0);
    REQUIRE(vmi != nullptr);
    stateMachine->bindViewModelInstance(vmi);
    advance();
  }

  void advance() { stateMachine->advanceAndApply(0.0f); }

  Drawable* drawable(const char* name)
  {
    auto found = artboard->find<Drawable>(name);
    REQUIRE(found != nullptr);
    return found;
  }

  DrawRules* rules(const char* owner)
  {
    for (auto object : artboard->objects())
    {
      if (object != nullptr && object->is<DrawRules>())
      {
        auto rules = object->as<DrawRules>();
        if (rules->parent()->name() == owner)
        {
          return rules;
        }
      }
    }
    FAIL("no rules on " << owner);
    return nullptr;
  }

  // Position in the draw order, counting from the artboard's first drawable.
  int drawPosition(Drawable* target)
  {
    int position = 0;
    for (auto d = artboard->firstDrawable(); d != nullptr;
         d = d->prevDrawable())
    {
      if (d == target)
      {
        return position;
      }
      position++;
    }
    FAIL("not in the draw order");
    return -1;
  }

  // Which side of the Bottom..Top run `owner` draws on: -1 beyond Bottom, 1
  // beyond Top, 0 in between (Normal). Independent of list direction.
  int side(const char* owner)
  {
    int o = drawPosition(drawable(owner));
    int b = drawPosition(drawable("Bottom"));
    int t = drawPosition(drawable("Top"));
    int towardTop = t > b ? 1 : -1;
    if ((o - b) * towardTop < 0)
    {
      return -1;
    }
    if ((o - t) * towardTop > 0)
    {
      return 1;
    }
    return 0;
  }

  void setNumber(const char* name, float value)
  {
    vmi->propertyValue(name)->as<ViewModelInstanceNumber>()->propertyValue(
        value);
    advance();
  }

  void setString(const char* name, const char* value)
  {
    vmi->propertyValue(name)->as<ViewModelInstanceString>()->propertyValue(
        value);
    advance();
  }

  float number(const char* name)
  {
    return vmi->propertyValue(name)
        ->as<ViewModelInstanceNumber>()
        ->propertyValue();
  }
};
} // namespace

TEST_CASE("A bound number selects draw rules by position", "[draw rules]")
{
  RulesScene scene;
  auto rules = scene.rules("ByNumber");

  // Default 2: the second rule that exists at runtime, Back (the editor's
  // drawable-less rule never exported).
  REQUIRE(rules->activeTarget() != nullptr);
  CHECK(rules->getActiveIndex() == 2);
  CHECK(rules->activeTarget()->placement() == DrawTargetPlacement::before);
  CHECK(scene.side("ByNumber") == -1);
  // Bound by number, so the rule names didn't export.
  CHECK(rules->activeTarget()->name().empty());

  scene.setNumber("index", 1);
  CHECK(rules->getActiveIndex() == 1);
  CHECK(scene.side("ByNumber") == 1);

  scene.setNumber("index", 0);
  CHECK(rules->activeTarget() == nullptr);
  CHECK(scene.side("ByNumber") == 0);

  // Values that round below 0 or past the last rule, NaN and infinity change
  // nothing, the same on every platform.
  const float inf = std::numeric_limits<float>::infinity();
  const float nan = std::numeric_limits<float>::quiet_NaN();
  scene.setNumber("index", 1);
  for (float ignored : {3.0f, -1.0f, -0.6f, 1e30f, inf, nan})
  {
    scene.setNumber("index", ignored);
    CHECK(rules->getActiveIndex() == 1);
  }
  // Rounds like Solo: 1.6 is the second rule, and a value just below 0 is
  // Normal.
  scene.setNumber("index", 1.6f);
  CHECK(rules->getActiveIndex() == 2);
  scene.setNumber("index", -0.4f);
  CHECK(rules->activeTarget() == nullptr);
}

TEST_CASE("A bound string selects draw rules by name", "[draw rules]")
{
  RulesScene scene;
  auto rules = scene.rules("ByName");

  REQUIRE(rules->activeTarget() != nullptr);
  CHECK(rules->getActiveName() == "Front");
  CHECK(scene.side("ByName") == 1);

  scene.setString("name", "Back");
  CHECK(rules->getActiveName() == "Back");
  CHECK(scene.side("ByName") == -1);

  // No rule has the name: Normal.
  scene.setString("name", "Nope");
  CHECK(rules->activeTarget() == nullptr);
  CHECK(scene.side("ByName") == 0);

  scene.setString("name", "Front");
  scene.setString("name", "");
  CHECK(rules->activeTarget() == nullptr);
}

TEST_CASE("A bound enum selects draw rules by value name", "[draw rules]")
{
  RulesScene scene;
  auto rules = scene.rules("ByEnum");
  auto choice = scene.vmi->propertyValue("choice")->as<ViewModelInstanceEnum>();

  // Stored as Front, but the bound "Normal" names no rule.
  CHECK(rules->activeTarget() == nullptr);
  CHECK(scene.side("ByEnum") == 0);

  choice->value("Back");
  scene.advance();
  CHECK(rules->getActiveName() == "Back");
  CHECK(scene.side("ByEnum") == -1);

  // Front's value is "front-value": the item's key selects, as in the editor.
  choice->value("Front");
  scene.advance();
  CHECK(rules->getActiveName() == "Front");

  choice->value("Normal");
  scene.advance();
  CHECK(rules->activeTarget() == nullptr);
}

TEST_CASE("Draw rules report the active rule to the view model", "[draw rules]")
{
  RulesScene scene;
  auto rules = scene.rules("Reports");

  // Stored as Back, the second rule.
  CHECK(scene.number("reported") == 2.0f);

  rules->updateByIndex(1.0f);
  scene.advance();
  CHECK(scene.number("reported") == 1.0f);

  rules->updateByIndex(0.0f);
  scene.advance();
  CHECK(scene.number("reported") == 0.0f);
}

TEST_CASE("Normal leaves an enum with no value for it alone", "[draw rules]")
{
  RulesScene scene;
  auto rules = scene.rules("ReportsEnum");
  auto picked = scene.vmi->propertyValue("picked")->as<ViewModelInstanceEnum>();

  // Stored as Normal, which no value of {Front, Back} stands for. The bind
  // publishes once even without a change, and that publish used to write its
  // default, Front, over Back.
  CHECK(rules->activeTarget() == nullptr);
  CHECK(picked->propertyValue() == 1);

  rules->updateByName("Front");
  scene.advance();
  CHECK(picked->propertyValue() == 0);

  rules->updateByIndex(0.0f);
  scene.advance();
  CHECK(picked->propertyValue() == 0);
}
