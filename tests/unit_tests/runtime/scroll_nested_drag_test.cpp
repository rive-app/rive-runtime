#include "rive/animation/state_machine_instance.hpp"
#include "rive/artboard_component_list.hpp"
#include "rive/constraints/scrolling/scroll_constraint.hpp"
#include "rive/layout/layout_component_style.hpp"
#include "rive/layout/layout_enums.hpp"
#include "rive/layout_component.hpp"
#include "rive/nested_artboard.hpp"
#include "rive/scroll_event.hpp"
#include "rive_file_reader.hpp"
#include "rive_testing.hpp"
#include <algorithm>
#include <catch.hpp>
#include <cmath>
#include <memory>

// A pointer pressed on nested scroll views drags one of them until it lifts.
//
// assets/layout/scroll_nested.riv is a vertical list ("Scroll V") with a
// horizontal strip ("Scroll H") as its fourth row. The same-axis cases stand
// the strip's cards in a column and scroll it vertically instead. A "canvas"
// is the list widened and set to scroll both ways, and a "map" is the strip
// with its cards in a column, widened and set to scroll both ways.
//
// assets/virtualized_focus_rows.riv's Outer artboard is a 200x200 vertical
// scroll over [-400, 0] of six list items, each a 200x100 artboard with a
// vertical scroll of its own over [-200, 0]: the views arbitrate across the
// list's state machines.

using namespace rive;

namespace
{
const float kFrame = 1.0f / 60.0f;

// Times drags by their events rather than the real clock, which has a test's
// moves microseconds apart and every release a huge fling.
struct EventClock
{
  bool was = File::deterministicMode;
  EventClock() { File::deterministicMode = true; }
  ~EventClock() { File::deterministicMode = was; }
};

// One of several fingers down at once.
struct Finger
{
  int id;
  Vec2D at;
};

enum class Nest
{
  stripInList,
  listInList,
  stripInCanvas,
  mapInList,
  mapInCanvas,
};

class NestedDrag
{
public:
  explicit NestedDrag(bool sameAxis)
      : NestedDrag(sameAxis ? Nest::listInList : Nest::stripInList)
  {}

  explicit NestedDrag(Nest nest = Nest::stripInList)
      : m_file(ReadRiveFile("assets/layout/scroll_nested.riv"))
      , m_artboard(m_file->artboard()->instance())
  {
    m_machine = std::make_unique<StateMachineInstance>(
        m_file->artboard()->stateMachine("State Machine 1"),
        m_artboard.get());
    outer = m_artboard->find<ScrollConstraint>("Scroll V");
    inner = m_artboard->find<ScrollConstraint>("Scroll H");
    REQUIRE(outer != nullptr);
    REQUIRE(inner != nullptr);
    bool map = nest == Nest::mapInList || nest == Nest::mapInCanvas;
    bool canvas = nest == Nest::stripInCanvas || nest == Nest::mapInCanvas;
    bool sameAxis = nest == Nest::listInList || map;
    if (sameAxis)
    {
      const uint32_t column = 0;
      layout("Strip Viewport")->style()->flexDirectionValue(column);
      auto content = layout("Strip Content")->style();
      content->flexDirectionValue(column);
      content->layoutHeightScaleType((uint32_t)LayoutScaleType::hug);
      inner->directionValue((uint32_t)DraggableConstraintDirection::vertical);
    }
    if (map)
    {
      widen(inner);
      inner->directionValue((uint32_t)DraggableConstraintDirection::all);
    }
    if (canvas)
    {
      widen(outer);
      outer->directionValue((uint32_t)DraggableConstraintDirection::all);
    }
    m_machine->advanceAndApply(0.0f);
    m_machine->advanceAndApply(kFrame);
    if (map)
    {
      REQUIRE(inner->maxOffsetX() < -100.0f);
    }
    if (canvas)
    {
      REQUIRE(outer->maxOffsetX() < -100.0f);
    }
    else if (!sameAxis)
    {
      REQUIRE(inner->maxOffsetX() < -100.0f);
    }
    if (sameAxis)
    {
      // The reshaped strip has to overflow for any of this to mean much.
      REQUIRE(inner->maxOffsetY() < -100.0f);
    }
    REQUIRE(outer->maxOffsetY() < -100.0f);
  }

  LayoutComponent* layout(const char* name)
  {
    auto found = m_artboard->find<LayoutComponent>(name);
    REQUIRE(found != nullptr);
    return found;
  }

  // Gives a view's content room to scroll sideways as well.
  void widen(ScrollConstraint* scroll)
  {
    auto content = scroll->content();
    content->style()->layoutWidthScaleType((uint32_t)LayoutScaleType::fixed);
    content->width(scroll->viewport()->width() + 400.0f);
  }

  void settle()
  {
    m_machine->advanceAndApply(kFrame);
    m_machine->advanceAndApply(kFrame);
  }

  // Long enough for any spring or fling to finish.
  void rest()
  {
    for (int i = 0; i < 300; i++)
    {
      m_machine->advanceAndApply(kFrame);
    }
  }

  // The middle of the strip's viewport, wherever the list has carried it.
  Vec2D overStrip() { return layout("Strip Viewport")->worldBounds().center(); }
  // On the row above the strip: the outer view alone.
  Vec2D aboveStrip()
  {
    auto bounds = layout("Strip Viewport")->worldBounds();
    return Vec2D(bounds.center().x, bounds.minY - 20.0f);
  }

  void press(Vec2D at)
  {
    m_at = at;
    m_machine->pointerDown(m_at);
  }
  void drag(float dx, float dy)
  {
    m_at += Vec2D(dx, dy);
    m_time += kFrame;
    m_machine->pointerMove(m_at, m_time);
    m_machine->advanceAndApply(kFrame);
  }
  void release() { m_machine->pointerUp(m_at); }
  void press(Finger& finger, Vec2D at)
  {
    finger.at = at;
    m_machine->pointerDown(finger.at, finger.id);
  }
  void drag(Finger& finger, float dx, float dy)
  {
    finger.at += Vec2D(dx, dy);
    m_time += kFrame;
    m_machine->pointerMove(finger.at, m_time, finger.id);
    m_machine->advanceAndApply(kFrame);
  }
  void release(Finger& finger) { m_machine->pointerUp(finger.at, finger.id); }
  void cancel(Finger& finger)
  {
    m_machine->pointerCancel(finger.at, finger.id);
  }
  StateMachineInstance* machine() { return m_machine.get(); }
  // A wheel detent, which moves the view without leaving it a fling.
  void wheel(Vec2D at, float dy)
  {
    ScrollEvent event;
    event.delta = Vec2D(0.0f, dy);
    event.phase = ScrollPhase::update;
    event.precise = false;
    m_machine->pointerScroll(at, event);
    m_machine->advanceAndApply(0.3f);
  }

  ScrollConstraint* outer = nullptr;
  ScrollConstraint* inner = nullptr;

private:
  rcp<File> m_file;
  std::unique_ptr<ArtboardInstance> m_artboard;
  std::unique_ptr<StateMachineInstance> m_machine;
  Vec2D m_at;
  float m_time = 0.0f;
};
} // namespace

TEST_CASE(
    "a sideways drag on a strip in a list keeps the list still",
    "[scrollnested]")
{
  NestedDrag scene;
  scene.press(scene.overStrip());
  scene.drag(-30.0f, 3.0f);
  CHECK(scene.inner->offsetX() == -30.0f);
  CHECK(scene.outer->offsetY() == 0.0f);

  // The finger wanders well past the list's own threshold. It lost the drag
  // when the strip took it, and stays out until the finger lifts.
  scene.drag(-30.0f, -40.0f);
  CHECK(scene.inner->offsetX() == -60.0f);
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.drag(0.0f, -40.0f);
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.release();

  // The next press starts over.
  scene.press(scene.overStrip());
  scene.drag(0.0f, -30.0f);
  CHECK(scene.outer->offsetY() == -30.0f);
  scene.release();
}

TEST_CASE(
    "a vertical drag that starts on a strip keeps the strip still",
    "[scrollnested]")
{
  NestedDrag scene;
  scene.press(scene.overStrip());
  scene.drag(1.0f, -30.0f);
  CHECK(scene.outer->offsetY() == -30.0f);
  CHECK(scene.inner->offsetX() == 0.0f);

  scene.drag(-40.0f, -30.0f);
  CHECK(scene.outer->offsetY() == -60.0f);
  CHECK(scene.inner->offsetX() == 0.0f);
  scene.release();
}

TEST_CASE(
    "a diagonal drag goes to the view whose axis it travels most",
    "[scrollnested]")
{
  // Both views pass their threshold on the first move.
  {
    NestedDrag scene;
    scene.press(scene.overStrip());
    scene.drag(-10.0f, -30.0f);
    CHECK(scene.outer->offsetY() == -30.0f);
    CHECK(scene.inner->offsetX() == 0.0f);
    scene.release();
  }
  {
    NestedDrag scene;
    scene.press(scene.overStrip());
    scene.drag(-30.0f, -10.0f);
    CHECK(scene.inner->offsetX() == -30.0f);
    CHECK(scene.outer->offsetY() == 0.0f);
    scene.release();
  }
}

TEST_CASE(
    "an inner view keeps the drag past its end, and the next goes around it",
    "[scrollnested]")
{
  EventClock clock;
  NestedDrag scene(true);
  REQUIRE(scene.inner->physics() != nullptr);
  float innerEnd = scene.inner->maxOffsetY();

  scene.press(scene.overStrip());
  scene.drag(0.0f, -50.0f);
  CHECK(scene.inner->offsetY() == -50.0f);
  CHECK(scene.outer->offsetY() == 0.0f);

  // On past its end it stretches, and the list stays still.
  scene.drag(0.0f, innerEnd + 50.0f);
  CHECK(scene.inner->offsetY() == Approx(innerEnd));
  scene.drag(0.0f, -40.0f);
  CHECK(scene.inner->offsetY() < innerEnd - 1.0f);
  scene.drag(0.0f, -40.0f);
  CHECK(scene.outer->offsetY() == 0.0f);

  // Back the other way it is still the one dragged.
  float stretched = scene.inner->offsetY();
  scene.drag(0.0f, 30.0f);
  CHECK(scene.inner->offsetY() > stretched);
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.release();

  // Once it has settled at its end, the next drag that way is the list's.
  scene.rest();
  REQUIRE(scene.inner->offsetY() == Approx(innerEnd));
  scene.press(scene.overStrip());
  scene.drag(0.0f, -30.0f);
  CHECK(scene.outer->offsetY() == -30.0f);
  CHECK(scene.inner->offsetY() == Approx(innerEnd));
  scene.release();
}

TEST_CASE(
    "an inner view caught springing back from its end keeps the drag",
    "[scrollnested]")
{
  EventClock clock;
  NestedDrag scene(true);
  float innerEnd = scene.inner->maxOffsetY();
  scene.press(scene.overStrip());
  scene.drag(0.0f, innerEnd);
  scene.drag(0.0f, -80.0f);
  scene.release();
  scene.settle();
  REQUIRE(scene.inner->offsetY() < innerEnd - 1.0f);

  scene.press(scene.overStrip());
  scene.drag(0.0f, -30.0f);
  scene.drag(0.0f, -30.0f);
  CHECK(scene.outer->offsetY() == 0.0f);
  CHECK(scene.inner->offsetY() < innerEnd - 1.0f);
  scene.release();
}

TEST_CASE(
    "an inner view caught springing back settles while another is dragged",
    "[scrollnested]")
{
  EventClock clock;
  NestedDrag scene;
  float innerEnd = scene.inner->maxOffsetX();
  scene.press(scene.overStrip());
  scene.drag(innerEnd, 0.0f);
  scene.drag(-80.0f, 0.0f);
  scene.release();
  scene.settle();
  REQUIRE(scene.inner->offsetX() < innerEnd - 1.0f);

  // The press stops it part way, and the list takes the drag.
  scene.press(scene.overStrip());
  scene.drag(0.0f, -30.0f);
  REQUIRE(scene.outer->offsetY() == -30.0f);
  scene.rest();
  CHECK(scene.inner->offsetX() == Approx(innerEnd));
  scene.release();
}

TEST_CASE(
    "an inner view overscrolls when the view around it is at its end too",
    "[scrollnested]")
{
  NestedDrag scene(true);
  REQUIRE(scene.inner->physics() != nullptr);
  float innerEnd = scene.inner->maxOffsetY();
  scene.wheel(
      scene.layout("Row 1")->worldBounds().center(),
      scene.outer->maxOffsetY() - 500.0f);
  REQUIRE(scene.outer->offsetY() == Approx(scene.outer->maxOffsetY()));
  float outerEnd = scene.outer->offsetY();

  scene.press(scene.overStrip());
  scene.drag(0.0f, -50.0f);
  scene.drag(0.0f, innerEnd + 50.0f - 30.0f);
  CHECK(scene.inner->offsetY() < innerEnd - 1.0f);
  CHECK(scene.outer->offsetY() == Approx(outerEnd));
  scene.release();
}

TEST_CASE(
    "an inner view already at its end leaves the drag to the view around it",
    "[scrollnested]")
{
  NestedDrag scene(true);
  // Scroll the list by a row outside the strip first.
  scene.wheel(scene.layout("Row 1")->worldBounds().center(), -60.0f);
  REQUIRE(scene.outer->offsetY() == -60.0f);
  REQUIRE(scene.inner->offsetY() == 0.0f);

  // The strip is at its top, so pulling down on it moves the list.
  scene.press(scene.overStrip());
  scene.drag(0.0f, 30.0f);
  CHECK(scene.inner->offsetY() == 0.0f);
  CHECK(scene.outer->offsetY() == Approx(-30.0f));

  // It keeps the drag when the pointer turns, though the strip can go that
  // way.
  scene.drag(0.0f, -20.0f);
  CHECK(scene.inner->offsetY() == 0.0f);
  CHECK(scene.outer->offsetY() == Approx(-50.0f));
  scene.release();
}

TEST_CASE(
    "a pan that starts on a strip in a canvas keeps the strip still",
    "[scrollnested]")
{
  NestedDrag scene(Nest::stripInCanvas);
  scene.press(scene.overStrip());
  scene.drag(-1.0f, -30.0f);
  CHECK(scene.outer->offsetY() == Approx(-30.0f));
  CHECK(scene.inner->offsetX() == 0.0f);

  // A pan drifts and turns. None of that travel is the strip's: it is out
  // until the finger lifts.
  scene.drag(-10.0f, -30.0f);
  CHECK(scene.outer->offsetX() == Approx(-11.0f));
  CHECK(scene.outer->offsetY() == Approx(-60.0f));
  CHECK(scene.inner->offsetX() == 0.0f);
  scene.drag(-40.0f, -5.0f);
  scene.drag(-40.0f, 0.0f);
  CHECK(scene.outer->offsetX() == Approx(-91.0f));
  CHECK(scene.outer->offsetY() == Approx(-65.0f));
  CHECK(scene.inner->offsetX() == 0.0f);
  scene.release();
}

TEST_CASE(
    "a sideways drag on a strip in a canvas keeps the canvas still",
    "[scrollnested]")
{
  NestedDrag scene(Nest::stripInCanvas);
  float innerEnd = scene.inner->maxOffsetX();

  scene.press(scene.overStrip());
  scene.drag(-30.0f, 3.0f);
  CHECK(scene.inner->offsetX() == Approx(-30.0f));
  CHECK(scene.outer->offsetX() == 0.0f);
  CHECK(scene.outer->offsetY() == 0.0f);

  scene.drag(0.0f, -10.0f);
  scene.drag(-10.0f, -40.0f);
  CHECK(scene.inner->offsetX() == Approx(-40.0f));
  CHECK(scene.outer->offsetX() == 0.0f);
  CHECK(scene.outer->offsetY() == 0.0f);

  // Nor does reaching its end bring the canvas in.
  scene.drag(innerEnd + 40.0f, 0.0f);
  scene.drag(-20.0f, -5.0f);
  CHECK(scene.inner->offsetX() < innerEnd);
  CHECK(scene.outer->offsetX() == 0.0f);
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.release();
}

TEST_CASE(
    "a canvas waits for a strip with a higher threshold",
    "[scrollnested]")
{
  NestedDrag scene(Nest::stripInCanvas);
  scene.inner->threshold(20.0f);

  // Past the canvas's threshold and short of the strip's, travelling the
  // strip's way.
  scene.press(scene.overStrip());
  scene.drag(-10.0f, -2.0f);
  CHECK(scene.inner->offsetX() == 0.0f);
  CHECK(scene.outer->offsetX() == 0.0f);
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.drag(-15.0f, 0.0f);
  CHECK(scene.inner->offsetX() == Approx(-25.0f));
  CHECK(scene.outer->offsetX() == 0.0f);
  scene.release();

  // Travelling any other way, the canvas doesn't wait.
  scene.press(scene.overStrip());
  scene.drag(-2.0f, -10.0f);
  CHECK(scene.outer->offsetY() == Approx(-10.0f));
  scene.release();
}

TEST_CASE(
    "a map in a list pans both ways before the list moves",
    "[scrollnested]")
{
  NestedDrag scene(Nest::mapInList);
  scene.press(scene.overStrip());
  scene.drag(-20.0f, -25.0f);
  CHECK(scene.inner->offsetX() == Approx(-20.0f));
  CHECK(scene.inner->offsetY() == Approx(-25.0f));
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.release();
}

TEST_CASE(
    "a map at its bottom leaves a downward drag to the list, drift and all",
    "[scrollnested]")
{
  NestedDrag scene(Nest::mapInList);
  float innerEnd = scene.inner->maxOffsetY();
  scene.inner->offsetY(innerEnd);
  scene.settle();

  // The map could still go sideways, which the drift must not count as.
  scene.press(scene.overStrip());
  scene.drag(-3.0f, -30.0f);
  CHECK(scene.outer->offsetY() == Approx(-30.0f));
  CHECK(scene.inner->offsetX() == 0.0f);
  CHECK(scene.inner->offsetY() == Approx(innerEnd));

  // The list keeps the drag, sideways and back up, where the map could go.
  scene.drag(-30.0f, -2.0f);
  CHECK(scene.outer->offsetY() == Approx(-32.0f));
  scene.drag(0.0f, 10.0f);
  CHECK(scene.outer->offsetY() == Approx(-22.0f));
  CHECK(scene.inner->offsetX() == 0.0f);
  CHECK(scene.inner->offsetY() == Approx(innerEnd));
  scene.release();
}

TEST_CASE(
    "a map at its bottom in a canvas goes by the axis with most travel",
    "[scrollnested]")
{
  NestedDrag scene(Nest::mapInCanvas);
  float innerEnd = scene.inner->maxOffsetY();
  scene.inner->offsetY(innerEnd);
  scene.settle();

  // Mostly down, where the map can't go: the canvas pans.
  scene.press(scene.overStrip());
  scene.drag(-3.0f, -30.0f);
  CHECK(scene.outer->offsetX() == Approx(-3.0f));
  CHECK(scene.outer->offsetY() == Approx(-30.0f));
  CHECK(scene.inner->offsetX() == 0.0f);

  // And keeps panning when the drag turns sideways, where the map can go.
  scene.drag(-30.0f, -3.0f);
  CHECK(scene.outer->offsetX() == Approx(-33.0f));
  CHECK(scene.outer->offsetY() == Approx(-33.0f));
  CHECK(scene.inner->offsetX() == 0.0f);
  scene.release();

  // Mostly sideways from the start, the map is dragged.
  NestedDrag sideways(Nest::mapInCanvas);
  sideways.inner->offsetY(innerEnd);
  sideways.settle();
  sideways.press(sideways.overStrip());
  sideways.drag(-30.0f, -3.0f);
  CHECK(sideways.inner->offsetX() == Approx(-30.0f));
  CHECK(sideways.outer->offsetX() == 0.0f);
  sideways.release();
}

namespace
{
class ListDrag
{
public:
  ListDrag()
      : m_file(ReadRiveFile("assets/virtualized_focus_rows.riv"))
      , m_artboard(m_file->artboardNamed("Outer"))
      , m_machine(m_artboard->stateMachineAt(0))
  {
    m_machine->bindViewModelInstance(
        m_file->createDefaultViewModelInstance(m_artboard.get()));
    m_machine->advanceAndApply(0.0f);
    m_machine->advanceAndApply(kFrame);
    outer = m_artboard->find<ScrollConstraint>()[0];
    auto list = m_artboard->find<ArtboardComponentList>()[0];
    REQUIRE(list->artboardInstance(0) != nullptr);
    item = list->artboardInstance(0)->find<ScrollConstraint>()[0];
    REQUIRE(outer->maxOffsetY() == -400.0f);
    REQUIRE(item->maxOffsetY() == -200.0f);
    REQUIRE(list->artboardInstance(1) != nullptr);
    secondItem = list->artboardInstance(1)->find<ScrollConstraint>()[0];
  }

  void settle()
  {
    m_machine->advanceAndApply(kFrame);
    m_machine->advanceAndApply(kFrame);
  }
  void press(Vec2D at)
  {
    m_at = at;
    m_machine->pointerDown(m_at);
  }
  void drag(float dx, float dy)
  {
    m_at += Vec2D(dx, dy);
    m_time += kFrame;
    m_machine->pointerMove(m_at, m_time);
    m_machine->advanceAndApply(kFrame);
  }
  void release() { m_machine->pointerUp(m_at); }
  void press(Finger& finger, Vec2D at)
  {
    finger.at = at;
    m_machine->pointerDown(finger.at, finger.id);
  }
  void drag(Finger& finger, float dx, float dy)
  {
    finger.at += Vec2D(dx, dy);
    m_time += kFrame;
    m_machine->pointerMove(finger.at, m_time, finger.id);
    m_machine->advanceAndApply(kFrame);
  }
  void release(Finger& finger) { m_machine->pointerUp(finger.at, finger.id); }

  ScrollConstraint* outer = nullptr;
  // The first list item's own scroll.
  ScrollConstraint* item = nullptr;
  ScrollConstraint* secondItem = nullptr;

private:
  rcp<File> m_file;
  std::unique_ptr<ArtboardInstance> m_artboard;
  std::unique_ptr<StateMachineInstance> m_machine;
  Vec2D m_at;
  float m_time = 0.0f;
};
} // namespace

TEST_CASE(
    "a list item's view is dragged before the list around it",
    "[scrollnested]")
{
  ListDrag scene;
  scene.press(Vec2D(100.0f, 80.0f));
  scene.drag(0.0f, -30.0f);
  CHECK(scene.item->offsetY() == Approx(-30.0f));
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.drag(0.0f, -20.0f);
  CHECK(scene.item->offsetY() == Approx(-50.0f));
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.release();
}

TEST_CASE(
    "a list item's view at its end keeps the drag from the list",
    "[scrollnested]")
{
  ListDrag scene;
  scene.item->offsetY(-180.0f);
  scene.settle();

  scene.press(Vec2D(100.0f, 90.0f));
  scene.drag(0.0f, -20.0f);
  CHECK(scene.item->offsetY() == Approx(-200.0f));
  scene.drag(0.0f, -20.0f);
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.release();

  // A drag that starts with the item at its end is the list's, which keeps
  // it when the pointer turns.
  ListDrag next;
  next.item->offsetY(-200.0f);
  next.settle();
  next.press(Vec2D(100.0f, 90.0f));
  next.drag(0.0f, -30.0f);
  CHECK(next.outer->offsetY() == Approx(-30.0f));
  next.drag(0.0f, 10.0f);
  CHECK(next.outer->offsetY() == Approx(-20.0f));
  CHECK(next.item->offsetY() == Approx(-200.0f));
  next.release();
}

TEST_CASE(
    "a list item's view at its top leaves a pull down to the list",
    "[scrollnested]")
{
  ListDrag scene;
  scene.outer->offsetY(-60.0f);
  scene.settle();

  // The first item now shows its lower 40.
  scene.press(Vec2D(100.0f, 10.0f));
  scene.drag(0.0f, 20.0f);
  CHECK(scene.item->offsetY() == 0.0f);
  CHECK(scene.outer->offsetY() == Approx(-40.0f));
  scene.release();
}

TEST_CASE(
    "a sideways view in a list item and the list lock each other out",
    "[scrollnested]")
{
  {
    ListDrag scene;
    scene.item->directionValue(
        (uint32_t)DraggableConstraintDirection::horizontal);
    scene.press(Vec2D(100.0f, 80.0f));
    scene.drag(-30.0f, 2.0f);
    scene.drag(0.0f, -40.0f);
    CHECK(scene.outer->offsetY() == 0.0f);
    scene.release();
  }
  {
    ListDrag scene;
    scene.item->directionValue(
        (uint32_t)DraggableConstraintDirection::horizontal);
    scene.press(Vec2D(100.0f, 80.0f));
    scene.drag(1.0f, -30.0f);
    CHECK(scene.outer->offsetY() == Approx(-30.0f));
    scene.release();
  }
}

// A second finger never decides the drag again: the views keep their roles
// until every finger has lifted, and the newest finger drives whichever view
// the drag is with.

TEST_CASE(
    "a second finger on both views drives the view being dragged",
    "[scrollnested]")
{
  NestedDrag scene;
  Finger first{11}, second{22};
  scene.press(first, scene.overStrip());
  scene.drag(first, -30.0f, 3.0f);
  REQUIRE(scene.inner->offsetX() == -30.0f);

  // Travel that would have gone to the list had this been a new press.
  scene.press(second, scene.overStrip());
  scene.drag(second, 0.0f, -40.0f);
  scene.drag(second, 0.0f, -40.0f);
  CHECK(scene.outer->offsetY() == 0.0f);
  CHECK(scene.inner->offsetX() == -30.0f);
  scene.drag(second, -30.0f, 0.0f);
  CHECK(scene.inner->offsetX() == -60.0f);
  CHECK(scene.outer->offsetY() == 0.0f);

  // The first finger no longer drags anything.
  scene.drag(first, -30.0f, -40.0f);
  CHECK(scene.inner->offsetX() == -60.0f);
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.release(first);
  scene.release(second);
}

TEST_CASE(
    "a second finger on the outer view alone drives the inner view",
    "[scrollnested]")
{
  NestedDrag scene(true);
  Finger first{11}, second{22};
  scene.press(first, scene.overStrip());
  scene.drag(first, 0.0f, -30.0f);
  REQUIRE(scene.inner->offsetY() == -30.0f);
  REQUIRE(scene.outer->offsetY() == 0.0f);

  // Its first move only says where it is.
  scene.press(second, scene.aboveStrip());
  scene.drag(second, 0.0f, -5.0f);
  CHECK(scene.inner->offsetY() == -30.0f);
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.drag(second, 0.0f, -30.0f);
  CHECK(scene.inner->offsetY() == -60.0f);
  CHECK(scene.outer->offsetY() == 0.0f);

  // At the inner view's end too.
  for (int i = 0; i < 40; i++)
  {
    scene.drag(second, 0.0f, -30.0f);
  }
  CHECK(scene.inner->offsetY() <= scene.inner->maxOffsetY());
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.release(second);
  scene.release(first);
}

// A host taking one finger away (pointerCancel) is a lift with no fling: the
// views keep their roles while another finger is down.
TEST_CASE(
    "a cancelled finger leaves the drag with the view it was with",
    "[scrollnested]")
{
  bool sameAxis = GENERATE(false, true);
  NestedDrag scene(sameAxis);
  Finger first{11}, second{22};
  auto inner = [&]() {
    return sameAxis ? scene.inner->offsetY() : scene.inner->offsetX();
  };
  auto along = [&](Finger& finger, float travel) {
    scene.drag(finger, sameAxis ? 0.0f : travel, sameAxis ? travel : 0.0f);
  };
  scene.press(first, scene.overStrip());
  along(first, -30.0f);
  REQUIRE(inner() == -30.0f);

  scene.press(second, scene.aboveStrip());
  scene.drag(second, 0.0f, -5.0f);
  scene.cancel(second);
  CHECK(inner() == -30.0f);
  CHECK(scene.outer->offsetY() == 0.0f);

  // The first finger takes the drag back on its first move. Travel along
  // the list comes first: deciding again would give the list the drag.
  scene.drag(first, 0.0f, -2.0f);
  if (!sameAxis)
  {
    scene.drag(first, 0.0f, -40.0f);
    scene.drag(first, 0.0f, -40.0f);
    CHECK(scene.outer->offsetY() == 0.0f);
  }
  along(first, -30.0f);
  CHECK(inner() == Approx(-60.0f));
  CHECK(scene.outer->offsetY() == 0.0f);

  // Cancelling the last finger ends the drag for every view.
  scene.cancel(first);
  scene.settle();
  if (!sameAxis)
  {
    scene.press(first, scene.overStrip());
    scene.drag(first, 0.0f, -30.0f);
    CHECK(scene.outer->offsetY() == -30.0f);
    scene.release(first);
  }
}

TEST_CASE(
    "a second finger lifting leaves the drag with the view it was with",
    "[scrollnested]")
{
  bool sameAxis = GENERATE(false, true);
  NestedDrag scene(sameAxis);
  Finger first{11}, second{22};
  auto inner = [&]() {
    return sameAxis ? scene.inner->offsetY() : scene.inner->offsetX();
  };
  auto along = [&](Finger& finger, float travel) {
    scene.drag(finger, sameAxis ? 0.0f : travel, sameAxis ? travel : 0.0f);
  };
  scene.press(first, scene.overStrip());
  along(first, -30.0f);
  REQUIRE(inner() == -30.0f);

  scene.press(second, scene.aboveStrip());
  scene.drag(second, 0.0f, -5.0f);
  scene.release(second);
  CHECK(inner() == -30.0f);
  CHECK(scene.outer->offsetY() == 0.0f);

  // The first finger takes the drag back on its first move, and the list,
  // though it is the view that finger was handed back by, stays out.
  scene.drag(first, 0.0f, -2.0f);
  along(first, -30.0f);
  CHECK(inner() == Approx(-60.0f));
  CHECK(scene.outer->offsetY() == 0.0f);
  if (!sameAxis)
  {
    scene.drag(first, 0.0f, -40.0f);
    scene.drag(first, 0.0f, -40.0f);
    CHECK(scene.outer->offsetY() == 0.0f);
  }
  scene.release(first);

  // With every finger up, the next press starts over.
  scene.settle();
  if (!sameAxis)
  {
    scene.press(first, scene.overStrip());
    scene.drag(first, 0.0f, -30.0f);
    CHECK(scene.outer->offsetY() == -30.0f);
    scene.release(first);
  }
}

TEST_CASE(
    "a finger landing on an inner view joins the drag around it",
    "[scrollnested]")
{
  NestedDrag scene;
  Finger first{11}, second{22};
  scene.press(first, scene.aboveStrip());
  scene.drag(first, 0.0f, -30.0f);
  REQUIRE(scene.outer->offsetY() == -30.0f);

  // Sideways on the strip, which a new press would have scrolled.
  scene.press(second, scene.overStrip());
  scene.drag(second, -40.0f, 0.0f);
  scene.drag(second, -40.0f, 0.0f);
  CHECK(scene.inner->offsetX() == 0.0f);
  CHECK(scene.outer->offsetY() == -30.0f);
  scene.drag(second, 0.0f, -30.0f);
  CHECK(scene.outer->offsetY() == -60.0f);
  CHECK(scene.inner->offsetX() == 0.0f);

  // Still out once the first finger has gone.
  scene.release(first);
  scene.drag(second, -40.0f, 0.0f);
  CHECK(scene.inner->offsetX() == 0.0f);
  scene.release(second);
}

TEST_CASE(
    "a finger resting on the outer view decides nothing",
    "[scrollnested]")
{
  NestedDrag scene;
  Finger first{11}, second{22};
  scene.press(first, scene.aboveStrip());
  scene.press(second, scene.overStrip());
  scene.drag(second, -30.0f, 2.0f);
  CHECK(scene.inner->offsetX() == -30.0f);
  CHECK(scene.outer->offsetY() == 0.0f);

  // The strip's drag ends with the finger that made it. The list was locked
  // for that drag, and the finger still on it is free to scroll it.
  scene.release(second);
  scene.drag(first, 0.0f, -5.0f);
  scene.drag(first, 0.0f, -30.0f);
  CHECK(scene.outer->offsetY() == Approx(-30.0f));
  scene.release(first);
}

TEST_CASE(
    "a finger on another list item drives the item being dragged",
    "[scrollnested]")
{
  ListDrag scene;
  Finger first{11}, second{22};
  scene.press(first, Vec2D(100.0f, 80.0f));
  scene.drag(first, 0.0f, -30.0f);
  REQUIRE(scene.item->offsetY() == Approx(-30.0f));

  // On the second item, and so on the list the first is in: the drag
  // reaches the first item's view through the list, across the items' own
  // state machines.
  scene.press(second, Vec2D(100.0f, 150.0f));
  scene.drag(second, 0.0f, -5.0f);
  scene.drag(second, 0.0f, -30.0f);
  CHECK(scene.item->offsetY() == Approx(-60.0f));
  CHECK(scene.secondItem->offsetY() == 0.0f);
  CHECK(scene.outer->offsetY() == 0.0f);

  scene.release(second);
  scene.drag(first, 0.0f, -2.0f);
  scene.drag(first, 0.0f, -30.0f);
  CHECK(scene.item->offsetY() == Approx(-90.0f));
  CHECK(scene.secondItem->offsetY() == 0.0f);
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.release(first);
}

TEST_CASE(
    "a view past its threshold does not wait for one that isn't",
    "[scrollnested]")
{
  NestedDrag scene;
  scene.inner->threshold(2.0f);
  scene.outer->threshold(100.0f);
  // More travel down than across, but the list hasn't asked for the drag.
  scene.press(scene.overStrip());
  scene.drag(-5.0f, -10.0f);
  CHECK(scene.inner->offsetX() == -5.0f);
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.drag(0.0f, -200.0f);
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.release();
}

TEST_CASE(
    "a view that isn't interactive leaves the drag to the view around it",
    "[scrollnested]")
{
  NestedDrag scene;
  // Turned off after a press it took part in, so it measures travel from
  // that press like a live view would.
  scene.press(scene.overStrip());
  scene.release();
  scene.inner->interactive(false);
  scene.press(scene.overStrip());
  scene.drag(-30.0f, 0.0f);
  CHECK(scene.inner->offsetX() == 0.0f);
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.drag(0.0f, -40.0f);
  CHECK(scene.inner->offsetX() == 0.0f);
  CHECK(scene.outer->offsetY() == Approx(-40.0f));
  scene.release();
}

// The editor's own artboard runs in Dart and hosts native machines. Its
// scroll views take part through the machine it passes events to: it says
// which could take the drag before an event, and asks after it whether a view
// in here did.
namespace
{
const uint8_t kVertical = (uint8_t)DraggableConstraintDirection::vertical;
const uint8_t kAllWays = 15;

// The strip, or with sameAxis a second list, with the list around it played
// by a host that isn't a machine.
class HostedDrag : public NestedDrag
{
public:
  explicit HostedDrag(bool sameAxis = false) : NestedDrag(sameAxis)
  {
    outer->interactive(false);
  }
  void host(uint8_t direction = kVertical, uint8_t ways = kAllWays)
  {
    machine()->clearHostDragRivals();
    machine()->addHostDragRival(direction, ways, 2.0f);
  }
  bool claimed() { return machine()->takeHostDragClaim(); }
};
} // namespace

TEST_CASE(
    "a host's undecided view takes a drag that is mostly its way",
    "[scrollnested][scrollhost]")
{
  HostedDrag scene;
  scene.press(scene.overStrip());
  scene.host();
  scene.drag(-8.0f, -30.0f);
  CHECK(scene.inner->offsetX() == 0.0f);
  CHECK_FALSE(scene.claimed());

  // With no view around it the strip takes the same move.
  scene.machine()->clearHostDragRivals();
  scene.drag(-8.0f, -30.0f);
  CHECK(scene.inner->offsetX() < 0.0f);
}

TEST_CASE(
    "a view claiming the drag tells the host",
    "[scrollnested][scrollhost]")
{
  HostedDrag scene;
  scene.press(scene.overStrip());
  scene.host();
  scene.drag(-30.0f, 0.0f);
  CHECK(scene.inner->offsetX() == -30.0f);
  CHECK(scene.claimed());
  // Taken: it says so once.
  CHECK_FALSE(scene.claimed());
}

TEST_CASE(
    "a host's claim locks the views in here",
    "[scrollnested][scrollhost]")
{
  bool sameAxis = GENERATE(false, true);
  HostedDrag scene(sameAxis);
  auto inner = [&]() {
    return sameAxis ? scene.inner->offsetY() : scene.inner->offsetX();
  };
  auto along = [&](float travel) {
    scene.drag(sameAxis ? 0.0f : travel, sameAxis ? travel : 0.0f);
  };
  scene.press(scene.overStrip());
  scene.host();
  scene.machine()->hostDragClaimed(0);
  scene.machine()->clearHostDragRivals();
  along(-30.0f);
  along(-30.0f);
  CHECK(inner() == 0.0f);
  CHECK_FALSE(scene.claimed());
  scene.release();

  // The next press starts over.
  scene.press(scene.overStrip());
  along(-30.0f);
  CHECK(inner() == -30.0f);
  scene.release();
}

TEST_CASE(
    "a host's view that can't move either leaves the drag to the one in here",
    "[scrollnested][scrollhost]")
{
  HostedDrag scene(true);
  scene.press(scene.overStrip());
  // Down, at the top, with a host view that can only go up.
  scene.host(kVertical, 8);
  scene.drag(0.0f, 30.0f);
  CHECK(scene.claimed());
  scene.release();
}

TEST_CASE(
    "a view at its end from the start leaves the drag to the host's view",
    "[scrollnested][scrollhost]")
{
  HostedDrag scene(true);
  scene.press(scene.overStrip());
  scene.host();
  // Down, at the top: only the host's view can go that way.
  scene.drag(0.0f, 30.0f);
  CHECK_FALSE(scene.claimed());
}

TEST_CASE(
    "a host's view asks the views inside whether to wait for them",
    "[scrollnested][scrollhost]")
{
  HostedDrag scene;
  scene.press(scene.overStrip());
  // Mostly along the strip, and past its threshold.
  CHECK(scene.machine()->hostDragDefers(0, kVertical, Vec2D(-30.0f, 8.0f)));
  CHECK_FALSE(
      scene.machine()->hostDragDefers(0, kVertical, Vec2D(-8.0f, 30.0f)));
  // Nothing in here is pressed once the pointer lifts.
  scene.release();
  CHECK_FALSE(
      scene.machine()->hostDragDefers(0, kVertical, Vec2D(-30.0f, 8.0f)));
}

TEST_CASE(
    "a host's view waits for a view inside that can go the same way",
    "[scrollnested][scrollhost]")
{
  HostedDrag scene(true);
  scene.press(scene.overStrip());
  CHECK(scene.machine()->hostDragDefers(0, kVertical, Vec2D(0.0f, -30.0f)));
  // At its top the view in here can't go down: the host's takes that.
  CHECK_FALSE(
      scene.machine()->hostDragDefers(0, kVertical, Vec2D(0.0f, 30.0f)));
  // Nor is it past its threshold on a move this small.
  CHECK_FALSE(
      scene.machine()->hostDragDefers(0, kVertical, Vec2D(0.0f, -0.5f)));
}

TEST_CASE(
    "a host's view that pans both ways doesn't wait for a strip that left it "
    "the drag",
    "[scrollnested][scrollhost]")
{
  const uint8_t kAll = (uint8_t)DraggableConstraintDirection::all;
  HostedDrag scene;
  scene.press(scene.overStrip());
  scene.host(kAll);
  // Mostly across the strip: it leaves the drag to the host's view, which
  // mustn't be waiting for it.
  CHECK_FALSE(scene.machine()->hostDragDefers(0, kAll, Vec2D(-8.0f, -30.0f)));
  scene.drag(-8.0f, -30.0f);
  CHECK(scene.inner->offsetX() == 0.0f);
  CHECK_FALSE(scene.claimed());
}

TEST_CASE(
    "a host's view that pans both ways waits for a strip dragged along",
    "[scrollnested][scrollhost]")
{
  const uint8_t kAll = (uint8_t)DraggableConstraintDirection::all;
  HostedDrag scene;
  scene.press(scene.overStrip());
  scene.host(kAll);
  CHECK(scene.machine()->hostDragDefers(0, kAll, Vec2D(-30.0f, -8.0f)));
  scene.drag(-30.0f, -8.0f);
  CHECK(scene.inner->offsetX() < 0.0f);
  CHECK(scene.claimed());
}

// assets/layout/nested_scroll_scenarios.riv lays ten nested views out as
// panels, five to a row, as a designer would build them: nothing is reshaped
// here. Panel n's views are "Outer n Scroll" and "Inner n Scroll". Panel 8's
// inner list is a nested artboard, and panels 9 and 10 have elastic physics
// where the rest are clamped.
namespace
{
class Scenarios
{
public:
  Scenarios()
      : m_file(ReadRiveFile("assets/layout/nested_scroll_scenarios.riv"))
  {
    m_artboard = m_file->artboardNamed("Scenarios");
    REQUIRE(m_artboard != nullptr);
    m_machine = m_artboard->stateMachineAt(0);
    REQUIRE(m_machine != nullptr);
    m_machine->advanceAndApply(0.0f);
    m_machine->advanceAndApply(kFrame);
  }

  ScrollConstraint* view(const char* name)
  {
    auto found = m_artboard->find<ScrollConstraint>(name);
    REQUIRE(found != nullptr);
    return found;
  }

  // Panel 8's inner list, which is in an artboard of its own.
  ScrollConstraint* nestedView()
  {
    auto nested = m_artboard->find<NestedArtboard>("Nested");
    REQUIRE(nested != nullptr);
    REQUIRE(nested->artboardInstance() != nullptr);
    auto found = nested->artboardInstance()->find<ScrollConstraint>(
        "Nested Scroll");
    REQUIRE(found != nullptr);
    return found;
  }

  // A point in a panel (counted from 1), measured from the panel's corner.
  static Vec2D at(int panel, float x, float y)
  {
    int index = panel - 1;
    return Vec2D(
        16.0f + (index % 5) * 316.0f + x,
        16.0f + (index / 5) * 426.0f + y);
  }

  void press(Vec2D at)
  {
    m_at = at;
    m_machine->pointerDown(m_at);
  }
  // Drags in steps of ten, as a finger would.
  void drag(float dx, float dy)
  {
    int steps = (int)(std::max(std::abs(dx), std::abs(dy)) / 10.0f);
    for (int i = 0; i < steps; i++)
    {
      m_at += Vec2D(dx / steps, dy / steps);
      m_time += kFrame;
      m_machine->pointerMove(m_at, m_time);
      m_machine->advanceAndApply(kFrame);
    }
  }
  // Long enough for any spring or fling to finish.
  void rest()
  {
    for (int i = 0; i < 300; i++)
    {
      m_machine->advanceAndApply(kFrame);
    }
  }
  void release() { m_machine->pointerUp(m_at); }

private:
  rcp<File> m_file;
  std::unique_ptr<ArtboardInstance> m_artboard;
  std::unique_ptr<StateMachineInstance> m_machine;
  Vec2D m_at;
  float m_time = 0.0f;
};
} // namespace

TEST_CASE("a built list in a strip is dragged alone", "[scrollnested]")
{
  Scenarios scene;
  auto outer = scene.view("Outer 2 Scroll");
  auto inner = scene.view("Inner 2 Scroll");
  scene.press(Scenarios::at(2, 158.0f, 224.0f));
  scene.drag(0.0f, -80.0f);
  CHECK(inner->offsetY() < -40.0f);
  CHECK(outer->offsetX() == 0.0f);
  // Wandering sideways afterwards doesn't bring the strip in.
  scene.drag(-60.0f, 0.0f);
  CHECK(outer->offsetX() == 0.0f);
}

TEST_CASE("a built strip is dragged past the list it holds", "[scrollnested]")
{
  Scenarios scene;
  auto outer = scene.view("Outer 2 Scroll");
  auto inner = scene.view("Inner 2 Scroll");
  scene.press(Scenarios::at(2, 158.0f, 224.0f));
  scene.drag(-80.0f, 0.0f);
  CHECK(outer->offsetX() < -40.0f);
  CHECK(inner->offsetY() == 0.0f);
  scene.drag(0.0f, -60.0f);
  CHECK(inner->offsetY() == 0.0f);
}

TEST_CASE(
    "a built strip in a strip keeps the drag, and the next goes around it",
    "[scrollnested]")
{
  EventClock clock;
  Scenarios scene;
  auto outer = scene.view("Outer 4 Scroll");
  auto inner = scene.view("Inner 4 Scroll");
  REQUIRE(inner->maxOffsetX() < -100.0f);
  scene.press(Scenarios::at(4, 226.0f, 224.0f));
  scene.drag(-600.0f, 0.0f);
  CHECK(inner->clampedOffsetX() == inner->maxOffsetX());
  CHECK(outer->offsetX() == 0.0f);
  scene.release();
  scene.rest();
  CHECK(inner->offsetX() == inner->maxOffsetX());
  scene.press(Scenarios::at(4, 226.0f, 224.0f));
  scene.drag(-100.0f, 0.0f);
  CHECK(outer->offsetX() < -40.0f);
}

TEST_CASE(
    "a nested artboard's list is dragged before the list around it",
    "[scrollnested]")
{
  Scenarios scene;
  auto outer = scene.view("Outer 8 Scroll");
  auto inner = scene.nestedView();
  REQUIRE(inner->maxOffsetY() < -100.0f);
  scene.press(Scenarios::at(8, 150.0f, 308.0f));
  scene.drag(0.0f, -100.0f);
  CHECK(inner->offsetY() < -50.0f);
  CHECK(outer->offsetY() == 0.0f);
}

TEST_CASE(
    "a nested artboard's list keeps the drag, and the next goes around it",
    "[scrollnested]")
{
  EventClock clock;
  Scenarios scene;
  auto outer = scene.view("Outer 8 Scroll");
  auto inner = scene.nestedView();
  scene.press(Scenarios::at(8, 150.0f, 308.0f));
  scene.drag(0.0f, -400.0f);
  CHECK(inner->clampedOffsetY() == inner->maxOffsetY());
  CHECK(outer->offsetY() == 0.0f);
  scene.release();
  scene.rest();
  scene.press(Scenarios::at(8, 150.0f, 308.0f));
  scene.drag(0.0f, -100.0f);
  CHECK(outer->offsetY() < -40.0f);
}

TEST_CASE(
    "a built elastic list stretches at its end, and settles back",
    "[scrollnested]")
{
  EventClock clock;
  Scenarios scene;
  auto outer = scene.view("Outer 9 Scroll");
  auto inner = scene.view("Inner 9 Scroll");
  REQUIRE(inner->physics() != nullptr);
  scene.press(Scenarios::at(9, 150.0f, 300.0f));
  scene.drag(0.0f, -400.0f);
  CHECK(inner->offsetY() < inner->maxOffsetY() - 1.0f);
  CHECK(outer->offsetY() == 0.0f);
  scene.release();
  scene.rest();
  CHECK(inner->offsetY() == Approx(inner->maxOffsetY()));
  scene.press(Scenarios::at(9, 150.0f, 300.0f));
  scene.drag(0.0f, -100.0f);
  CHECK(outer->offsetY() < -40.0f);
}

TEST_CASE(
    "a built elastic strip stretches in a list that can't go its way",
    "[scrollnested]")
{
  Scenarios scene;
  auto outer = scene.view("Outer 10 Scroll");
  auto inner = scene.view("Inner 10 Scroll");
  scene.press(Scenarios::at(10, 150.0f, 226.0f));
  scene.drag(80.0f, 0.0f);
  CHECK(inner->offsetX() > 10.0f);
  CHECK(outer->offsetY() == 0.0f);
}

TEST_CASE(
    "fingers resting on two list items each drag their own",
    "[scrollnested]")
{
  ListDrag scene;
  Finger first{11}, second{22};
  // Both down before either moves: nothing is decided for the first item,
  // so it isn't handed to the second finger, which would drag it along with
  // the item that finger is on.
  scene.press(first, Vec2D(100.0f, 80.0f));
  scene.press(second, Vec2D(100.0f, 150.0f));
  scene.drag(second, 0.0f, -70.0f);
  scene.drag(second, 0.0f, -30.0f);
  CHECK(scene.secondItem->offsetY() < -50.0f);
  CHECK(scene.item->offsetY() == 0.0f);
  CHECK(scene.outer->offsetY() == 0.0f);

  float secondAt = scene.secondItem->offsetY();
  scene.drag(first, 0.0f, -10.0f);
  scene.drag(first, 0.0f, -30.0f);
  CHECK(scene.item->offsetY() < -20.0f);
  CHECK(scene.secondItem->offsetY() == secondAt);
  CHECK(scene.outer->offsetY() == 0.0f);
  scene.release(first);
  scene.release(second);
}
