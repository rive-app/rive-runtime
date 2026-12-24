#include "rive/animation/state_machine_instance.hpp"
#include "rive/artboard.hpp"
#include "rive/constraints/scrolling/scroll_bar_constraint.hpp"
#include "rive/constraints/scrolling/scroll_constraint.hpp"
#include "rive/file.hpp"
#include "rive/layout_component.hpp"
#include "deterministic_clock.hpp"
#include "rive_file_reader.hpp"
#include "rive_testing.hpp"
#include <catch.hpp>
#include <cmath>

using namespace rive;

// Unless noted, the scroll bar's track spans x 180..200 and y 0..300.
//
// assets/scroll_fingers.riv, Bar: 1000 of content in a 300 tall view, so the
// list scrolls 0 to -700 and the auto-sized thumb is 90 tall, travelling 210.
//
// assets/scroll_bar_thumb.riv (source assets/rml/scroll_bar_thumb.rml):
// - Long: 30000 of content with elastic physics, so the list scrolls 0 to
//   -29700. The auto-sized thumb would be 3 tall; minThumbSize keeps it 40,
//   travelling 260.
// - Fixed: Auto Size off, so the thumb keeps its own 60 and the minThumbSize
//   of 200 is ignored. The list scrolls 0 to -700.
// - Overlay: the track is drawn over the right edge of a 200 wide view. The
//   list scrolls 0 to -700, and the thumb is 90 tall, travelling 210.
// - Scaled: the track is 20 by 300 at scaleY 2, over a 600 tall view. The list
//   scrolls 0 to -600; in the track's space the thumb is 150 tall, travelling
//   150.
namespace
{
const int kPointer = 7;
const int kOtherPointer = 8;
const int kThirdPointer = 9;
const float kFrame = 1.0f / 60.0f;

class ScrollBarView
{
public:
  ScrollBarView(const char* path, const char* name)
      : m_file(ReadRiveFile(path))
      , m_artboard(m_file->artboardNamed(name))
      , m_machine(m_artboard->stateMachineAt(0))
  {
    m_scroll = m_artboard->find<ScrollConstraint>()[0];
    m_bar = m_artboard->find<ScrollBarConstraint>()[0];
    m_thumb = m_artboard->find<LayoutComponent>("Thumb");
    m_track = m_artboard->find<LayoutComponent>("Track");
    frames(2);
  }

  void down(Vec2D position, int pointer = kPointer)
  {
    m_machine->pointerDown(position, pointer, PointerButton::primary);
    frames(1);
  }
  void move(Vec2D position, int pointer = kPointer)
  {
    m_machine->pointerMove(position, m_clock.next(), pointer);
    frames(1);
  }
  void up(Vec2D position, int pointer = kPointer)
  {
    m_machine->pointerUp(position, pointer, PointerButton::primary);
    frames(1);
  }
  void cancel(Vec2D position, int pointer = kPointer)
  {
    m_machine->pointerCancel(position, pointer);
    frames(1);
  }
  void frames(int count)
  {
    for (int i = 0; i < count; i++)
    {
      m_machine->advanceAndApply(kFrame);
    }
  }
  void scrollTo(float offset)
  {
    m_scroll->scrollOffsetY(offset);
    frames(2);
  }

  float offset() { return m_scroll->scrollOffsetY(); }
  bool dragging() { return m_scroll->isScrollBarDragging(); }
  bool active() { return m_scroll->scrollActive(); }
  float thumbTop() { return m_thumb->worldTransform()[5]; }
  float thumbHeight() { return m_thumb->layoutHeight(); }
  // Where a point in the track's own space is in the artboard.
  Vec2D onTrack(float x, float y)
  {
    return m_track->worldTransform() * Vec2D(x, y);
  }
  float trackScaleY() { return m_track->worldTransform()[3]; }
  ScrollBarConstraint* bar() { return m_bar; }

private:
  DeterministicClock m_clock;
  rcp<File> m_file;
  std::unique_ptr<ArtboardInstance> m_artboard;
  std::unique_ptr<StateMachineInstance> m_machine;
  ScrollConstraint* m_scroll = nullptr;
  ScrollBarConstraint* m_bar = nullptr;
  LayoutComponent* m_thumb = nullptr;
  LayoutComponent* m_track = nullptr;
};
} // namespace

TEST_CASE("a track press centres the thumb on the pointer", "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_fingers.riv", "Bar");
  REQUIRE(view.thumbHeight() == Approx(90.0f));
  view.down(Vec2D(190.0f, 150.0f));
  // The thumb's centre lands on the pointer: its top at 105 of 210.
  CHECK(view.offset() == Approx(-350.0f));
  CHECK(view.thumbTop() == Approx(105.0f));
}

TEST_CASE(
    "hitTrack puts the thumb's leading edge on the point, centerThumbAt its "
    "middle",
    "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_fingers.riv", "Bar");
  // Hosts that drag the thumb themselves, like the CLI's agent transcript,
  // pass the pointer less where it grabbed the thumb, and expect the thumb's
  // top there.
  view.bar()->hitTrack(Vec2D(190.0f, 150.0f));
  view.frames(2);
  // Its top at 150 of 210.
  CHECK(view.offset() == Approx(-500.0f));
  CHECK(view.thumbTop() == Approx(150.0f));
  view.bar()->centerThumbAt(Vec2D(190.0f, 150.0f));
  view.frames(2);
  CHECK(view.offset() == Approx(-350.0f));
  CHECK(view.thumbTop() == Approx(105.0f));
}

TEST_CASE("a track press clamps the thumb at the track's ends", "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_fingers.riv", "Bar");
  view.down(Vec2D(190.0f, 290.0f));
  CHECK(view.offset() == Approx(-700.0f));
  CHECK(view.thumbTop() == Approx(210.0f));
  view.up(Vec2D(190.0f, 290.0f));
  view.down(Vec2D(190.0f, 10.0f));
  CHECK(view.offset() == Approx(0.0f));
  CHECK(view.thumbTop() == Approx(0.0f));
}

TEST_CASE(
    "a track press keeps the drag until the pointer lifts",
    "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_fingers.riv", "Bar");
  view.down(Vec2D(190.0f, 150.0f));
  REQUIRE(view.offset() == Approx(-350.0f));
  CHECK(view.dragging());

  // Each point the pointer travels moves the thumb a point: 700 / 210 of list.
  view.move(Vec2D(190.0f, 171.0f));
  CHECK(view.offset() == Approx(-420.0f));
  CHECK(view.thumbTop() == Approx(126.0f));
  view.move(Vec2D(190.0f, 108.0f));
  CHECK(view.offset() == Approx(-210.0f));

  // The thumb is under the pointer now, and off the track the drag goes on.
  view.move(Vec2D(120.0f, 129.0f));
  CHECK(view.offset() == Approx(-280.0f));

  view.up(Vec2D(120.0f, 129.0f));
  CHECK_FALSE(view.dragging());
  // No fling: the list stays where the drag left it.
  view.frames(60);
  CHECK(view.offset() == Approx(-280.0f));

  // Moving with nothing pressed does not drag.
  view.move(Vec2D(190.0f, 200.0f));
  CHECK(view.offset() == Approx(-280.0f));
}

TEST_CASE("a drag from the track stops at the list's ends", "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_fingers.riv", "Bar");
  view.down(Vec2D(190.0f, 150.0f));
  view.move(Vec2D(190.0f, 600.0f));
  CHECK(view.offset() == Approx(-700.0f));
  CHECK(view.thumbTop() + view.thumbHeight() == Approx(300.0f));
  view.move(Vec2D(190.0f, -600.0f));
  CHECK(view.offset() == Approx(0.0f));
  CHECK(view.thumbTop() == Approx(0.0f));
  view.up(Vec2D(190.0f, -600.0f));
}

TEST_CASE("an auto-sized thumb keeps its minimum size", "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_bar_thumb.riv", "Long");
  REQUIRE(view.bar()->minThumbSize() == Approx(40.0f));
  CHECK(view.thumbHeight() == Approx(40.0f));
  CHECK(view.thumbTop() == Approx(0.0f));

  view.scrollTo(-14850.0f);
  CHECK(view.thumbHeight() == Approx(40.0f));
  CHECK(view.thumbTop() == Approx(130.0f));

  // At the end the thumb's bottom meets the track's.
  view.scrollTo(-29700.0f);
  CHECK(view.thumbHeight() == Approx(40.0f));
  CHECK(view.thumbTop() == Approx(260.0f));
}

TEST_CASE(
    "a thumb at its minimum size stays in the track past the ends",
    "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_bar_thumb.riv", "Long");
  // The elastic physics let the list past either end.
  view.scrollTo(-35000.0f);
  CHECK(view.thumbHeight() == Approx(40.0f));
  CHECK(view.thumbTop() == Approx(260.0f));

  view.scrollTo(5000.0f);
  CHECK(view.thumbHeight() == Approx(40.0f));
  CHECK(view.thumbTop() == Approx(0.0f));
}

TEST_CASE("a track press and drag use the thumb's minimum size", "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_bar_thumb.riv", "Long");
  // The 40 tall thumb centres on 150: its top at 130 of 260.
  view.down(Vec2D(190.0f, 150.0f));
  CHECK(view.offset() == Approx(-14850.0f));
  CHECK(view.thumbTop() == Approx(130.0f));
  view.move(Vec2D(190.0f, 176.0f));
  CHECK(view.offset() == Approx(-17820.0f));
  CHECK(view.thumbTop() == Approx(156.0f));
  view.up(Vec2D(190.0f, 176.0f));
}

TEST_CASE("the minimum size is ignored without Auto Size", "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_bar_thumb.riv", "Fixed");
  REQUIRE(view.bar()->minThumbSize() == Approx(200.0f));
  CHECK(view.thumbHeight() == Approx(60.0f));
  view.scrollTo(-700.0f);
  CHECK(view.thumbHeight() == Approx(60.0f));
  CHECK(view.thumbTop() == Approx(240.0f));
}

TEST_CASE(
    "a minimum larger than the track fills it and presses move nothing",
    "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_fingers.riv", "Bar");
  view.bar()->minThumbSize(1000.0f);
  view.scrollTo(-350.0f);
  CHECK(view.thumbHeight() == Approx(300.0f));
  CHECK(view.thumbTop() == Approx(0.0f));
  // The thumb covers the whole track, so this drags the thumb, which has no
  // room to travel.
  view.down(Vec2D(190.0f, 150.0f));
  view.move(Vec2D(190.0f, 200.0f));
  CHECK(std::isfinite(view.offset()));
  CHECK(view.offset() == Approx(-350.0f));
  view.up(Vec2D(190.0f, 200.0f));
}

TEST_CASE(
    "a press on a track drawn over the view drags only the thumb",
    "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_bar_thumb.riv", "Overlay");
  REQUIRE(view.thumbHeight() == Approx(90.0f));
  view.down(Vec2D(190.0f, 150.0f));
  CHECK(view.offset() == Approx(-350.0f));
  // The view under the track doesn't drag as well: each point moves the list
  // 700 / 210, the thumb's way.
  view.move(Vec2D(190.0f, 192.0f));
  CHECK(view.offset() == Approx(-490.0f));
  view.move(Vec2D(190.0f, 213.0f));
  CHECK(view.offset() == Approx(-560.0f));
  view.up(Vec2D(190.0f, 213.0f));
  CHECK_FALSE(view.dragging());
  view.frames(60);
  CHECK(view.offset() == Approx(-560.0f));
}

TEST_CASE("a scaled scroll bar drags in the track's own space", "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_bar_thumb.riv", "Scaled");
  REQUIRE(view.trackScaleY() == Approx(2.0f));
  REQUIRE(view.thumbHeight() == Approx(150.0f));

  // From the track: the thumb centres on 180 of the track's 300, its top at
  // 105 of 150. Then 20 of the track's points, 40 in the artboard, move the
  // list 20 * 600 / 150.
  view.down(view.onTrack(10.0f, 180.0f));
  CHECK(view.offset() == Approx(-420.0f));
  view.move(view.onTrack(10.0f, 200.0f));
  CHECK(view.offset() == Approx(-500.0f));
  view.up(view.onTrack(10.0f, 200.0f));

  // From the thumb, now at 125 to 275 of the track.
  view.down(view.onTrack(10.0f, 200.0f));
  CHECK(view.offset() == Approx(-500.0f));
  view.move(view.onTrack(10.0f, 170.0f));
  CHECK(view.offset() == Approx(-380.0f));
  view.up(view.onTrack(10.0f, 170.0f));
}

TEST_CASE("a press on the thumb takes a track drag over", "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_bar_thumb.riv", "Long");
  view.down(Vec2D(190.0f, 150.0f));
  REQUIRE(view.offset() == Approx(-14850.0f));
  // A second finger on the thumb, now at 130 to 170, takes the drag.
  view.down(Vec2D(190.0f, 160.0f), kOtherPointer);
  CHECK(view.offset() == Approx(-14850.0f));
  // The track's finger no longer moves the thumb; the thumb's does.
  view.move(Vec2D(190.0f, 200.0f));
  CHECK(view.offset() == Approx(-14850.0f));
  view.move(Vec2D(190.0f, 186.0f), kOtherPointer);
  CHECK(view.offset() == Approx(-17820.0f));

  // The track's finger lifting leaves the thumb's drag going.
  view.up(Vec2D(190.0f, 200.0f));
  CHECK(view.dragging());
  view.move(Vec2D(190.0f, 212.0f), kOtherPointer);
  CHECK(view.offset() == Approx(-20790.0f));
  view.up(Vec2D(190.0f, 212.0f), kOtherPointer);
  CHECK_FALSE(view.dragging());
}

TEST_CASE(
    "a track drag carries on once the thumb's finger lifts",
    "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_bar_thumb.riv", "Long");
  view.down(Vec2D(190.0f, 150.0f));
  view.down(Vec2D(190.0f, 160.0f), kOtherPointer);
  view.up(Vec2D(190.0f, 160.0f), kOtherPointer);
  // The track's finger is still down, so the drag is too.
  CHECK(view.dragging());
  CHECK(view.offset() == Approx(-14850.0f));
  // It moves the thumb on from where it is.
  view.move(Vec2D(190.0f, 176.0f));
  CHECK(view.offset() == Approx(-17820.0f));
  view.up(Vec2D(190.0f, 176.0f));
  CHECK_FALSE(view.dragging());
}

TEST_CASE(
    "a track press while the thumb is held takes the drag without a jump",
    "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_bar_thumb.riv", "Long");
  // The thumb is at 0 to 40.
  view.down(Vec2D(190.0f, 20.0f));
  view.move(Vec2D(190.0f, 46.0f));
  REQUIRE(view.offset() == Approx(-2970.0f));
  // A second finger on the track, well below the thumb, doesn't move it.
  view.down(Vec2D(190.0f, 200.0f), kOtherPointer);
  CHECK(view.offset() == Approx(-2970.0f));
  // It drags the thumb on from where it is; the thumb's finger is ignored.
  view.move(Vec2D(190.0f, 226.0f), kOtherPointer);
  CHECK(view.offset() == Approx(-5940.0f));
  view.move(Vec2D(190.0f, 80.0f));
  CHECK(view.offset() == Approx(-5940.0f));
  // Once the track's finger lifts, the thumb's carries the drag on.
  view.up(Vec2D(190.0f, 226.0f), kOtherPointer);
  CHECK(view.dragging());
  view.move(Vec2D(190.0f, 106.0f));
  CHECK(view.offset() == Approx(-8910.0f));
  view.up(Vec2D(190.0f, 106.0f));
  CHECK_FALSE(view.dragging());
}

TEST_CASE("a thumb stays held while any of its fingers is down", "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_bar_thumb.riv", "Long");
  // Two fingers on the thumb, at 0 to 40; the newer one drags.
  view.down(Vec2D(190.0f, 10.0f));
  view.down(Vec2D(190.0f, 30.0f), kOtherPointer);
  view.up(Vec2D(190.0f, 30.0f), kOtherPointer);
  // The older finger still holds the thumb, so a track press takes the drag
  // over without moving the thumb to it.
  view.down(Vec2D(190.0f, 200.0f), kThirdPointer);
  CHECK(view.offset() == Approx(0.0f));
  view.move(Vec2D(190.0f, 226.0f), kThirdPointer);
  CHECK(view.offset() == Approx(-2970.0f));
  view.up(Vec2D(190.0f, 226.0f), kThirdPointer);
  // The thumb's finger carries the drag on from there. Its first move only
  // anchors it, as when the thumb's own drag passes between its fingers.
  CHECK(view.dragging());
  view.move(Vec2D(190.0f, 36.0f));
  CHECK(view.offset() == Approx(-2970.0f));
  view.move(Vec2D(190.0f, 62.0f));
  CHECK(view.offset() == Approx(-5940.0f));
  view.up(Vec2D(190.0f, 62.0f));
  CHECK_FALSE(view.dragging());
}

TEST_CASE(
    "a held finger that moves doesn't take the drag back from a press",
    "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_bar_thumb.riv", "Long");
  view.down(Vec2D(190.0f, 10.0f));
  view.down(Vec2D(190.0f, 30.0f), kOtherPointer);
  view.up(Vec2D(190.0f, 30.0f), kOtherPointer);
  view.down(Vec2D(190.0f, 200.0f), kThirdPointer);
  // The thumb's remaining finger moves first: the thumb group hands it its
  // drag, but the track's press keeps the bar's.
  view.move(Vec2D(190.0f, 60.0f));
  CHECK(view.offset() == Approx(0.0f));
  view.move(Vec2D(190.0f, 226.0f), kThirdPointer);
  CHECK(view.offset() == Approx(-2970.0f));
  view.up(Vec2D(190.0f, 226.0f), kThirdPointer);
  CHECK(view.dragging());
  view.move(Vec2D(190.0f, 86.0f));
  CHECK(view.offset() == Approx(-5940.0f));
  view.up(Vec2D(190.0f, 86.0f));
  CHECK_FALSE(view.dragging());
}

TEST_CASE(
    "the bar's drag ends when its last finger lifts without moving",
    "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_bar_thumb.riv", "Long");
  view.down(Vec2D(190.0f, 10.0f));
  view.down(Vec2D(190.0f, 30.0f), kOtherPointer);
  view.up(Vec2D(190.0f, 30.0f), kOtherPointer);
  view.down(Vec2D(190.0f, 200.0f), kThirdPointer);
  view.up(Vec2D(190.0f, 200.0f), kThirdPointer);
  // The thumb's remaining finger never drove the drag, and lifts unmoved.
  CHECK(view.dragging());
  view.up(Vec2D(190.0f, 10.0f));
  CHECK_FALSE(view.dragging());
  view.frames(2);
  CHECK_FALSE(view.active());
}

TEST_CASE(
    "the bar's drag ends when its last finger is cancelled without moving",
    "[scroll_bar]")
{
  ScrollBarView view("assets/scroll_bar_thumb.riv", "Long");
  view.down(Vec2D(190.0f, 10.0f));
  view.down(Vec2D(190.0f, 30.0f), kOtherPointer);
  view.up(Vec2D(190.0f, 30.0f), kOtherPointer);
  view.down(Vec2D(190.0f, 200.0f), kThirdPointer);
  view.up(Vec2D(190.0f, 200.0f), kThirdPointer);
  CHECK(view.dragging());
  view.cancel(Vec2D(190.0f, 10.0f));
  CHECK_FALSE(view.dragging());
  view.frames(2);
  CHECK_FALSE(view.active());
}
