#include <rive/clip_result.hpp>
#include <rive/file.hpp>
#include <rive/node.hpp>
#include <rive/math/raw_path.hpp>
#include <rive/shapes/clipping_shape.hpp>
#include <rive/shapes/path.hpp>
#include <rive/shapes/rectangle.hpp>
#include <rive/shapes/shape.hpp>
#include <utils/no_op_renderer.hpp>
#include "rive_file_reader.hpp"
#include "utils/serializing_factory.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include <catch.hpp>

using namespace rive;

TEST_CASE("clipping loads correctly", "[clipping]")
{
  auto file = ReadRiveFile("assets/circle_clips.riv");

  auto node = file->artboard()->find("TopEllipse");
  REQUIRE(node != nullptr);
  REQUIRE(node->is<rive::Shape>());

  auto shape = node->as<rive::Shape>();
  REQUIRE(shape->clippingShapes().size() == 2);
  REQUIRE(shape->clippingShapes()[0]->source()->name() == "ClipRect2");
  REQUIRE(shape->clippingShapes()[1]->source()->name() == "BabyEllipse");

  file->artboard()->updateComponents();

  rive::NoOpRenderer renderer;
  file->artboard()->draw(&renderer);
}

class ClipTestRenderPath : public rive::RenderPath
{
public:
  rive::RawPath rawPath;
  ClipTestRenderPath(rive::RawPath& path) : rawPath(path) {}

  void rewind() override {}

  void fillRule(rive::FillRule value) override {}
  void addPath(rive::CommandPath* path, const rive::Mat2D& transform) override
  {}
  void addRenderPath(const rive::RenderPath* path, const rive::Mat2D& transform)
      override
  {}
  void addRawPath(const rive::RawPath& path) override
  {
    rawPath.addPath(path, nullptr);
  }

  void moveTo(float x, float y) override {}
  void lineTo(float x, float y) override {}
  void cubicTo(float ox, float oy, float ix, float iy, float x, float y)
      override
  {}
  void close() override {}
};

class ClippingFactory : public rive::NoOpFactory
{
  rive::rcp<rive::RenderPath> makeRenderPath(
      rive::RawPath& rawPath,
      rive::FillRule) override
  {
    return rive::make_rcp<ClipTestRenderPath>(rawPath);
  }
};

TEST_CASE("artboard is clipped correctly", "[clipping]")
{
  ClippingFactory factory;
  auto file = ReadRiveFile("assets/artboardclipping.riv", &factory);

  auto artboard = file->artboard("Center");
  REQUIRE(artboard != nullptr);
  artboard->advance(0.0f);
  REQUIRE(artboard->originX() == 0.5);
  REQUIRE(artboard->originY() == 0.5);
  {
    auto clipPath = artboard->worldPath()->rawPath();
    auto points = clipPath->points();
    REQUIRE(points.size() == 4);

    REQUIRE(points[0] == rive::Vec2D(0.0f, 0.0f));
    REQUIRE(points[1] == rive::Vec2D(500.0f, 0.0f));
    REQUIRE(points[2] == rive::Vec2D(500.0f, 500.0f));
    REQUIRE(points[3] == rive::Vec2D(0.0f, 500.0f));
  }
  // Now disable framing the origin so that the points are in origin space.
  artboard->frameOrigin(false);
  artboard->updateComponents();
  {
    // auto clipPath =
    // static_cast<ClipTestRenderPath*>(artboard->clipPath());
    auto clipPath = artboard->worldPath()->rawPath();
    auto points = clipPath->points();
    REQUIRE(points.size() == 4);

    REQUIRE(points[0] == rive::Vec2D(-250.0f, -250.0f));
    REQUIRE(points[1] == rive::Vec2D(250.0f, -250.0f));
    REQUIRE(points[2] == rive::Vec2D(250.0f, 250.0f));
    REQUIRE(points[3] == rive::Vec2D(-250.0f, 250.0f));
  }
}

TEST_CASE(
    "Apply clipping to elements that are moved outside their hierarchy",
    "[clipping]")
{
  SerializingFactory silver;
  auto file = ReadRiveFile("assets/clipping_and_draw_order.riv", &silver);

  auto artboard = file->artboardDefault();
  silver.frameSize(artboard->width(), artboard->height());

  auto stateMachine = artboard->stateMachineAt(0);
  int viewModelId = artboard.get()->viewModelId();

  auto vmi = viewModelId == -1 ? file->createViewModelInstance(artboard.get())
                               : file->createViewModelInstance(viewModelId, 0);

  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.0f);
  auto renderer = silver.makeRenderer();
  artboard->draw(renderer.get());

  int frames = (int)(1.0f / 0.16f);
  for (int i = 0; i < frames; i++)
  {
    silver.addFrame();
    stateMachine->advanceAndApply(0.16f);
    artboard->draw(renderer.get());
  }

  CHECK(silver.matches("clipping_and_draw_order"));
}

TEST_CASE("Animated node clippings work", "[silver]")
{
  SerializingFactory silver;
  auto file = ReadRiveFile("assets/animated_clipping.riv", &silver);

  auto artboard = file->artboardNamed("main-nodes");
  silver.frameSize(artboard->width(), artboard->height());

  auto stateMachine = artboard->stateMachineAt(0);
  int viewModelId = artboard.get()->viewModelId();

  auto vmi = viewModelId == -1 ? file->createViewModelInstance(artboard.get())
                               : file->createViewModelInstance(viewModelId, 0);

  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.0f);
  auto renderer = silver.makeRenderer();
  artboard->draw(renderer.get());

  int frames = (int)(1.0 / 0.048f);
  for (int i = 0; i < frames; i++)
  {
    silver.addFrame();
    stateMachine->advanceAndApply(0.048f);
    artboard->draw(renderer.get());
  }

  CHECK(silver.matches("animated_clipping-nodes"));
}

TEST_CASE("Animated layout clippings work", "[silver]")
{
  SerializingFactory silver;
  auto file = ReadRiveFile("assets/animated_clipping.riv", &silver);

  auto artboard = file->artboardNamed("main-layout");
  silver.frameSize(artboard->width(), artboard->height());

  auto stateMachine = artboard->stateMachineAt(0);
  int viewModelId = artboard.get()->viewModelId();

  auto vmi = viewModelId == -1 ? file->createViewModelInstance(artboard.get())
                               : file->createViewModelInstance(viewModelId, 0);

  stateMachine->bindViewModelInstance(vmi);
  stateMachine->advanceAndApply(0.0f);
  auto renderer = silver.makeRenderer();
  artboard->draw(renderer.get());

  int frames = (int)(1.0 / 0.048f);
  for (int i = 0; i < frames; i++)
  {
    silver.addFrame();
    stateMachine->advanceAndApply(0.048f);
    artboard->draw(renderer.get());
  }

  CHECK(silver.matches("animated_clipping-layout"));
}

// Which way each contour of [path] winds on screen (y down): 1 clockwise, -1
// counter-clockwise. Only reads end points, enough for straight edges.
static std::vector<int> contourWindings(const rive::RawPath& path)
{
  std::vector<int> windings;
  std::vector<rive::Vec2D> contour;
  auto finishContour = [&]() {
    if (contour.size() > 2)
    {
      float area = 0;
      for (size_t i = 0; i < contour.size(); i++)
      {
        rive::Vec2D a = contour[i];
        rive::Vec2D b = contour[(i + 1) % contour.size()];
        area += a.x * b.y - b.x * a.y;
      }
      windings.push_back(area > 0 ? 1 : -1);
    }
    contour.clear();
  };
  for (auto [verb, pts] : path)
  {
    switch (verb)
    {
      case rive::PathVerb::move:
        finishContour();
        contour.push_back(pts[0]);
        break;
      case rive::PathVerb::line:
        contour.push_back(pts[1]);
        break;
      case rive::PathVerb::quad:
        contour.push_back(pts[2]);
        break;
      case rive::PathVerb::cubic:
        contour.push_back(pts[3]);
        break;
      case rive::PathVerb::close:
        break;
    }
  }
  finishContour();
  return windings;
}

static rive::ClippingShape* onlyClipOf(
    rive::Artboard* artboard,
    const char* shapeName)
{
  auto shape = artboard->find<rive::Shape>(shapeName);
  REQUIRE(shape != nullptr);
  REQUIRE(shape->clippingShapes().size() == 1);
  auto clip = shape->clippingShapes()[0];
  REQUIRE(clip->path() != nullptr);
  return clip;
}

// cw_source holds, in order: an outer rectangle, a counter-clockwise square
// (ccw_solid), a clockwise square marked as a hole (cw_hole) and a
// counter-clockwise one marked as a hole (ccw_hole). mirrored_source has
// scaleX -1, an outer rectangle and a square marked as a hole, clockwise in its
// own space.
TEST_CASE(
    "a clockwise clip turns its source's paths as a clockwise fill does",
    "[clipping]")
{
  auto file = ReadRiveFile("assets/clip_clockwise_holes.riv");
  auto artboard = file->artboardDefault();
  artboard->advance(0.0f);

  auto clockwise = onlyClipOf(artboard.get(), "clipped_cw");
  CHECK(clockwise->path()->fillRule() == rive::FillRule::clockwise);
  // Solids clockwise and holes counter-clockwise, however they were drawn.
  CHECK(
      contourWindings(*clockwise->path()->rawPath()) ==
      std::vector<int>{1, 1, -1, -1});

  // An evenOdd clip of the same source keeps the paths as drawn.
  auto evenOdd = onlyClipOf(artboard.get(), "clipped_evenodd");
  CHECK(evenOdd->path()->fillRule() == rive::FillRule::evenOdd);
  CHECK(
      contourWindings(*evenOdd->path()->rawPath()) ==
      std::vector<int>{1, -1, 1, -1});

  // Mirroring the source turns every path around on screen; the clip turns
  // them back, as the renderer does for the source's own clockwise fill.
  auto mirrored = onlyClipOf(artboard.get(), "clipped_mirrored");
  CHECK(
      contourWindings(*mirrored->path()->rawPath()) == std::vector<int>{1, -1});
}

TEST_CASE(
    "a clockwise clip follows a path that stops being a hole",
    "[clipping]")
{
  auto file = ReadRiveFile("assets/clip_clockwise_holes.riv");
  auto artboard = file->artboardDefault();
  artboard->advance(0.0f);

  auto clip = onlyClipOf(artboard.get(), "clipped_cw");
  REQUIRE(
      contourWindings(*clip->path()->rawPath()) ==
      std::vector<int>{1, 1, -1, -1});

  auto cwHole = artboard->find<rive::Path>("cw_hole");
  REQUIRE(cwHole != nullptr);
  cwHole->isHole(false);
  artboard->advance(0.0f);

  CHECK(
      contourWindings(*clip->path()->rawPath()) ==
      std::vector<int>{1, 1, 1, -1});
}
