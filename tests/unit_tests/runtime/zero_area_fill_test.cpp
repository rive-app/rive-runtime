/*
 * Copyright 2026 Rive
 *
 * A fill whose outline has no area covers nothing, but an inkbleed renderer
 * still draws the folded outline as a hairline. So a shape whose paths are all
 * parametric paths with no width or no height, and a layout or artboard with
 * a zero-sized box, don't hand their fills to the renderer. Strokes still
 * draw, as does a fill with a path effect, which may build area out of the
 * line. A shape with any other kind of path fills as it always has.
 */

#include <rive/artboard.hpp>
#include <rive/core/binary_reader.hpp>
#include <rive/core/vector_binary_writer.hpp>
#include <rive/foreground_layout_drawable.hpp>
#include <rive/layout/layout_component_style.hpp>
#include <rive/layout/n_sliced_node.hpp>
#include <rive/layout_component.hpp>
#include <rive/shapes/ellipse.hpp>
#include <rive/shapes/parametric_path.hpp>
#include <rive/shapes/points_path.hpp>
#include <rive/shapes/rectangle.hpp>
#include <rive/shapes/shape.hpp>
#include <rive/shapes/triangle.hpp>
#include <rive/shapes/paint/fill.hpp>
#include <rive/shapes/paint/solid_color.hpp>
#include <rive/shapes/paint/stroke.hpp>
#include <rive/shapes/paint/trim_path.hpp>
#include <utils/no_op_factory.hpp>
#include <utils/no_op_renderer.hpp>

#include <catch.hpp>
#include <algorithm>
#include <vector>

using namespace rive;

namespace
{
// Remembers the paint of every path it's asked to draw.
class PaintRecorder : public NoOpRenderer
{
public:
  std::vector<RenderPaint*> paints;

  void drawPath(RenderPath*, RenderPaint* paint) override
  {
    paints.push_back(paint);
  }

  bool drew(ShapePaint* shapePaint) const
  {
    return std::find(paints.begin(), paints.end(), shapePaint->renderPaint()) !=
           paints.end();
  }
};

template <typename T> T* addPaint(Artboard& artboard, Core* parent)
{
  auto* paint = new T();
  artboard.addObject(paint);
  paint->parentId(artboard.idOf(parent));
  auto* color = new SolidColor();
  color->colorValue(0xFF336699);
  artboard.addObject(color);
  color->parentId(artboard.idOf(paint));
  return paint;
}

// A shape holding a 10x10 parametric path (a rectangle unless given one),
// with a fill and a stroke.
struct ShapeScene
{
  NoOpFactory factory;
  Artboard artboard{&factory};
  Shape* shape = new Shape();
  ParametricPath* path = nullptr;
  Fill* fill = nullptr;
  Stroke* stroke = nullptr;

  // [build] adds more objects before the artboard initializes.
  template <typename Build>
  ShapeScene(ParametricPath* parametric, Build build) : path(parametric)
  {
    artboard.addObject(&artboard);
    artboard.addObject(shape);
    path->width(10.0f);
    path->height(10.0f);
    artboard.addObject(path);
    path->parentId(artboard.idOf(shape));
    fill = addPaint<Fill>(artboard, shape);
    stroke = addPaint<Stroke>(artboard, shape);
    stroke->thickness(2.0f);
    build(*this);
    REQUIRE(artboard.initialize() == StatusCode::Ok);
    artboard.advance(0.0f);
  }

  explicit ShapeScene(ParametricPath* parametric = new Rectangle())
      : ShapeScene(parametric, [](ShapeScene&) {})
  {}

  PaintRecorder draw()
  {
    artboard.advance(0.0f);
    PaintRecorder recorder;
    artboard.draw(&recorder);
    return recorder;
  }
};

// Assigns the authored style the way a file import does, without the live
// edit handlers an unlinked graph can't take.
void authoredStyleId(LayoutComponent* layout, uint32_t id)
{
  std::vector<uint8_t> bytes;
  VectorBinaryWriter writer(&bytes);
  writer.writeVarUint((uint64_t)id);
  BinaryReader reader(bytes);
  REQUIRE(layout->deserialize(LayoutComponent::styleIdPropertyKey, reader));
}

// A 100x100 artboard with a fill and a stroke, holding a 40x40 layout with a
// fill and a stroke behind its content and a fill and a stroke in front.
struct LayoutScene
{
  NoOpFactory factory;
  Artboard artboard{&factory};
  LayoutComponent* layout = new LayoutComponent();
  Fill* artboardFill = nullptr;
  Stroke* artboardStroke = nullptr;
  Fill* fill = nullptr;
  Stroke* stroke = nullptr;
  Fill* foregroundFill = nullptr;
  Stroke* foregroundStroke = nullptr;

  LayoutScene()
  {
    artboard.addObject(&artboard);
    auto* rootStyle = new LayoutComponentStyle();
    artboard.addObject(rootStyle);
    rootStyle->parentId(0);
    authoredStyleId(&artboard, artboard.idOf(rootStyle));
    artboardFill = addPaint<Fill>(artboard, &artboard);
    artboardStroke = addPaint<Stroke>(artboard, &artboard);

    artboard.addObject(layout);
    layout->parentId(0);
    auto* style = new LayoutComponentStyle();
    artboard.addObject(style);
    style->parentId(artboard.idOf(layout));
    authoredStyleId(layout, artboard.idOf(style));
    fill = addPaint<Fill>(artboard, layout);
    stroke = addPaint<Stroke>(artboard, layout);

    auto* foreground = new ForegroundLayoutDrawable();
    artboard.addObject(foreground);
    foreground->parentId(artboard.idOf(layout));
    foregroundFill = addPaint<Fill>(artboard, foreground);
    foregroundStroke = addPaint<Stroke>(artboard, foreground);

    REQUIRE(artboard.initialize() == StatusCode::Ok);
    artboard.width(100.0f);
    artboard.height(100.0f);
    layout->width(40.0f);
    layout->height(40.0f);
    artboard.advance(0.0f);
  }

  PaintRecorder draw()
  {
    artboard.advance(0.0f);
    PaintRecorder recorder;
    artboard.draw(&recorder);
    return recorder;
  }
};
} // namespace

TEST_CASE("a parametric path with area fills", "[zero-area-fill]")
{
  ShapeScene scene;
  PaintRecorder drawn = scene.draw();
  CHECK(drawn.drew(scene.fill));
  CHECK(drawn.drew(scene.stroke));
}

TEST_CASE(
    "a parametric path with no width or height only strokes",
    "[zero-area-fill]")
{
  ShapeScene scene;
  SECTION("no width") { scene.path->width(0.0f); }
  SECTION("no height") { scene.path->height(0.0f); }
  PaintRecorder drawn = scene.draw();
  CHECK_FALSE(drawn.drew(scene.fill));
  CHECK(drawn.drew(scene.stroke));

  // Given its size back, it fills again.
  scene.path->width(10.0f);
  scene.path->height(10.0f);
  drawn = scene.draw();
  CHECK(drawn.drew(scene.fill));
  CHECK(drawn.drew(scene.stroke));
}

// The shape remembers whether its fills cover anything, but a path raises
// Shape::pathChanged() only once until it updates, so a second size change in
// that time must still reach it.
TEST_CASE(
    "a size set again before its path updates still decides the fill",
    "[zero-area-fill]")
{
  ShapeScene scene;
  scene.path->width(0.0f);
  // Drawn before the path updates, so the shape answers for no width now.
  PaintRecorder early;
  scene.artboard.draw(&early);
  CHECK_FALSE(early.drew(scene.fill));

  scene.path->width(10.0f);
  PaintRecorder drawn = scene.draw();
  CHECK(drawn.drew(scene.fill));
  CHECK(drawn.drew(scene.stroke));
}

TEST_CASE("an ellipse with no height doesn't fill", "[zero-area-fill]")
{
  ShapeScene scene(new Ellipse());
  CHECK(scene.draw().drew(scene.fill));
  scene.path->height(0.0f);
  PaintRecorder drawn = scene.draw();
  CHECK_FALSE(drawn.drew(scene.fill));
  CHECK(drawn.drew(scene.stroke));
}

TEST_CASE(
    "several parametric paths only skip the fill when none has a size",
    "[zero-area-fill]")
{
  Ellipse* other = nullptr;
  ShapeScene scene(new Rectangle(), [&](ShapeScene& s) {
    other = new Ellipse();
    other->width(10.0f);
    other->height(10.0f);
    s.artboard.addObject(other);
    other->parentId(s.artboard.idOf(s.shape));
  });
  scene.path->width(0.0f);
  CHECK(scene.draw().drew(scene.fill));

  // One with no width, the other with no height.
  other->height(0.0f);
  PaintRecorder drawn = scene.draw();
  CHECK_FALSE(drawn.drew(scene.fill));
  CHECK(drawn.drew(scene.stroke));
}

// An n-slicer moves each vertex on its own, so the three collinear points of
// a zero-height triangle can come out of it as a triangle with area.
TEST_CASE("a deformed shape keeps the fill", "[zero-area-fill]")
{
  ShapeScene scene(new Triangle(), [](ShapeScene& s) {
    auto* slicer = new NSlicedNode();
    slicer->width(100.0f);
    slicer->height(100.0f);
    s.artboard.addObject(slicer);
    s.shape->parentId(s.artboard.idOf(slicer));
  });
  REQUIRE(scene.shape->deformer() != nullptr);
  scene.path->height(0.0f);
  PaintRecorder drawn = scene.draw();
  CHECK(drawn.drew(scene.fill));
  CHECK(drawn.drew(scene.stroke));
}

TEST_CASE("any other kind of path keeps the fill", "[zero-area-fill]")
{
  ShapeScene scene(new Rectangle(), [](ShapeScene& s) {
    auto* points = new PointsPath();
    s.artboard.addObject(points);
    points->parentId(s.artboard.idOf(s.shape));
  });
  scene.path->width(0.0f);
  CHECK(scene.draw().drew(scene.fill));
}

TEST_CASE(
    "a fill with a path effect still draws a zero-area outline",
    "[zero-area-fill]")
{
  ShapeScene scene(new Rectangle(), [](ShapeScene& s) {
    auto* trim = new TrimPath();
    trim->modeValue((uint32_t)TrimPathMode::sequential);
    trim->end(1.0f);
    s.artboard.addObject(trim);
    trim->parentId(s.artboard.idOf(s.fill));
  });
  scene.path->width(0.0f);
  CHECK(scene.draw().drew(scene.fill));
}

TEST_CASE("a layout with area fills", "[zero-area-fill]")
{
  LayoutScene scene;
  REQUIRE(scene.layout->layoutWidth() == 40.0f);
  PaintRecorder drawn = scene.draw();
  CHECK(drawn.drew(scene.artboardFill));
  CHECK(drawn.drew(scene.artboardStroke));
  CHECK(drawn.drew(scene.fill));
  CHECK(drawn.drew(scene.stroke));
  CHECK(drawn.drew(scene.foregroundFill));
  CHECK(drawn.drew(scene.foregroundStroke));
}

TEST_CASE("a layout with no width or height only strokes", "[zero-area-fill]")
{
  LayoutScene scene;
  SECTION("no width") { scene.layout->width(0.0f); }
  SECTION("no height") { scene.layout->height(0.0f); }
  PaintRecorder drawn = scene.draw();
  CHECK_FALSE(drawn.drew(scene.fill));
  CHECK(drawn.drew(scene.stroke));
  CHECK_FALSE(drawn.drew(scene.foregroundFill));
  CHECK(drawn.drew(scene.foregroundStroke));
  // The artboard around it keeps its size.
  CHECK(drawn.drew(scene.artboardFill));

  scene.layout->width(40.0f);
  scene.layout->height(40.0f);
  drawn = scene.draw();
  CHECK(drawn.drew(scene.fill));
  CHECK(drawn.drew(scene.foregroundFill));
}

TEST_CASE(
    "an artboard with no width only strokes its background",
    "[zero-area-fill]")
{
  LayoutScene scene;
  scene.artboard.width(0.0f);
  PaintRecorder drawn = scene.draw();
  REQUIRE(scene.artboard.layoutWidth() == 0.0f);
  CHECK_FALSE(drawn.drew(scene.artboardFill));
  CHECK(drawn.drew(scene.artboardStroke));
}
