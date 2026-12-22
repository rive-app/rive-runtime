/*
 * Copyright 2026 Rive
 */

// Drawing passes order the whole scene: every pass draws after all lower ones,
// across nested artboards, and within a pass the usual order holds. So a draw
// with passes must be today's draw sequence stably partitioned by pass, each
// paint under the same transform and clips it had without them.

#include <rive/artboard.hpp>
#include <rive/artboard_component_list.hpp>
#include <rive/artboard_host.hpp>
#include <rive/drawable.hpp>
#include <rive/drawing_pass.hpp>
#include <rive/file.hpp>
#include <rive/layer_mask.hpp>
#include <rive/node.hpp>
#include <rive/nested_artboard.hpp>
#include <rive/shapes/paint/fill.hpp>
#include <rive/shapes/paint/gradient_stop.hpp>
#include <rive/shapes/paint/linear_gradient.hpp>
#include <rive/shapes/paint/shape_paint.hpp>
#include <rive/shapes/paint/solid_color.hpp>
#include <rive/shapes/rectangle.hpp>
#include <rive/shapes/shape.hpp>
#include <rive/transform_component.hpp>
#include <utils/no_op_factory.hpp>
#include <utils/no_op_renderer.hpp>
#include "rive_file_reader.hpp"
#include <catch.hpp>
#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <vector>

using namespace rive;

namespace
{
struct DrawCall
{
  RenderPaint* paint;
  Mat2D transform;
  std::vector<RenderPath*> clips;

  bool operator==(const DrawCall& other) const
  {
    return paint == other.paint && transform == other.transform &&
           clips == other.clips;
  }
};

// Records every drawPath with the transform and clips live at the time, and
// checks saves and restores pair up.
class DrawRecorder : public NoOpRenderer
{
public:
  std::vector<DrawCall> calls;
  int unbalancedRestores = 0;

  size_t depth() const { return m_stack.size() - 1; }

  void save() override { m_stack.push_back(m_stack.back()); }
  void restore() override
  {
    if (m_stack.size() == 1)
    {
      unbalancedRestores++;
      return;
    }
    m_stack.pop_back();
  }
  void transform(const Mat2D& m) override
  {
    m_stack.back().transform = m_stack.back().transform * m;
  }
  void clipPath(RenderPath* path) override
  {
    m_stack.back().clips.push_back(path);
  }
  void drawPath(RenderPath*, RenderPaint* paint) override
  {
    calls.push_back({paint, m_stack.back().transform, m_stack.back().clips});
  }

private:
  struct State
  {
    Mat2D transform;
    std::vector<RenderPath*> clips;
  };
  std::vector<State> m_stack = {State()};
};

// The root artboard and every artboard hosted under it.
void collectArtboards(Artboard* artboard, std::vector<Artboard*>& out)
{
  out.push_back(artboard);
  for (auto object : artboard->objects())
  {
    ArtboardHost* host = nullptr;
    if (object != nullptr && object->is<NestedArtboard>())
    {
      host = object->as<NestedArtboard>();
    }
    else if (object != nullptr && object->is<ArtboardComponentList>())
    {
      host = object->as<ArtboardComponentList>();
    }
    if (host == nullptr)
    {
      continue;
    }
    for (size_t i = 0; i < host->artboardCount(); i++)
    {
      if (auto hosted = host->artboardInstance((int)i))
      {
        collectArtboards(hosted, out);
      }
    }
  }
}

// The drawable each paint is drawn for.
std::map<RenderPaint*, Drawable*> paintOwners(
    const std::vector<Artboard*>& artboards)
{
  std::map<RenderPaint*, Drawable*> owners;
  for (auto artboard : artboards)
  {
    for (auto object : artboard->objects())
    {
      if (object == nullptr || !object->is<ShapePaint>())
      {
        continue;
      }
      auto paint = object->as<ShapePaint>();
      Component* owner = paint->parent();
      while (owner != nullptr && !owner->is<Drawable>())
      {
        owner = owner->parent();
      }
      if (owner != nullptr && paint->renderPaint() != nullptr)
      {
        owners[paint->renderPaint()] = owner->as<Drawable>();
      }
    }
  }
  return owners;
}

std::vector<DrawCall> drawCalls(Artboard* artboard, int* unbalanced = nullptr)
{
  DrawRecorder recorder;
  artboard->draw(&recorder);
  REQUIRE(recorder.depth() == 0);
  if (unbalanced != nullptr)
  {
    *unbalanced = recorder.unbalancedRestores;
  }
  return recorder.calls;
}

// Today's sequence, stably partitioned by the pass each paint's drawable
// resolved to.
std::vector<DrawCall> partitioned(
    std::vector<DrawCall> calls,
    const std::map<RenderPaint*, Drawable*>& owners)
{
  auto pass = [&](const DrawCall& call) {
    auto owner = owners.find(call.paint);
    return owner == owners.end() ? 0 : owner->second->resolvedDrawingPass();
  };
  std::stable_sort(
      calls.begin(),
      calls.end(),
      [&](const DrawCall& a, const DrawCall& b) { return pass(a) < pass(b); });
  return calls;
}

// Every drawable the scene draws, hosts included, in m_Drawables order.
std::vector<Drawable*> drawables(const std::vector<Artboard*>& artboards)
{
  std::vector<Drawable*> out;
  for (auto artboard : artboards)
  {
    for (auto object : artboard->objects())
    {
      if (object != nullptr && object != artboard && object->is<Drawable>())
      {
        out.push_back(object->as<Drawable>());
      }
    }
  }
  return out;
}

void settle(Artboard* artboard)
{
  for (int i = 0; i < 4; i++)
  {
    artboard->advance(0.0f);
  }
}

struct PartitionStats
{
  int reordered = 0;
  int reorderedNested = 0;
};

// Spreads passes over an artboard's drawables, its hosted ones included, and
// checks the draw against the partition of the draw without them.
void checkPartition(
    File* file,
    size_t index,
    int stride,
    int8_t pass,
    PartitionStats& stats)
{
  auto artboard = file->artboardAt(index);
  REQUIRE(artboard != nullptr);
  settle(artboard.get());

  std::vector<Artboard*> artboards;
  collectArtboards(artboard.get(), artboards);
  auto baseline = drawCalls(artboard.get());
  if (baseline.empty())
  {
    return;
  }

  auto all = drawables(artboards);
  for (size_t i = 0; i < all.size(); i += stride)
  {
    all[i]->drawingPass(i % (2 * stride) == 0 ? pass : (int8_t)-pass);
  }
  settle(artboard.get());

  int unbalanced = 0;
  auto actual = drawCalls(artboard.get(), &unbalanced);
  REQUIRE(unbalanced == 0);
  auto expected = partitioned(baseline, paintOwners(artboards));
  REQUIRE(actual.size() == expected.size());
  for (size_t i = 0; i < expected.size(); i++)
  {
    INFO("draw " << i);
    REQUIRE(actual[i] == expected[i]);
  }
  if (actual != baseline)
  {
    stats.reordered++;
    if (artboards.size() > 1)
    {
      stats.reorderedNested++;
    }
  }
}

// The first artboard in these files hosting one with shapes.
NestedArtboard* hostWithShapes(
    const std::vector<rcp<File>>& files,
    std::unique_ptr<ArtboardInstance>& out)
{
  for (auto& file : files)
  {
    for (size_t i = 0; i < file->artboardCount(); i++)
    {
      auto artboard = file->artboardAt(i);
      settle(artboard.get());
      for (auto host : artboard->find<NestedArtboard>())
      {
        auto hosted = host->artboardInstance();
        if (hosted != nullptr && !hosted->find<Shape>().empty())
        {
          out = std::move(artboard);
          return host;
        }
      }
    }
  }
  return nullptr;
}

// A filled 10x10 square under parent, for artboards built in code.
Shape* addSquare(Artboard& artboard, Component* parent)
{
  auto shape = new Shape();
  artboard.addObject(shape);
  shape->parentId(artboard.idOf(parent));
  auto rectangle = new Rectangle();
  rectangle->width(10.0f);
  rectangle->height(10.0f);
  artboard.addObject(rectangle);
  rectangle->parentId(artboard.idOf(shape));
  auto fill = new Fill();
  artboard.addObject(fill);
  fill->parentId(artboard.idOf(shape));
  auto color = new SolidColor();
  artboard.addObject(color);
  color->parentId(artboard.idOf(fill));
  return shape;
}

RenderPaint* paintOf(Shape* shape)
{
  return shape->shapePaints().front()->renderPaint();
}

// Counts the linear gradient shaders made: one per gradient rebuild.
class GradientCounter : public NoOpFactory
{
public:
  int linearGradients = 0;

  rcp<RenderShader> makeLinearGradient(
      float,
      float,
      float,
      float,
      const ColorInt[],
      const float[],
      size_t) override
  {
    linearGradients++;
    return nullptr;
  }
};

// The paints a draw of the artboard draws, in order.
std::vector<RenderPaint*> paintOrder(Artboard* artboard)
{
  std::vector<RenderPaint*> paints;
  for (auto& call : drawCalls(artboard))
  {
    paints.push_back(call.paint);
  }
  return paints;
}

// Runs a change while the draw is under way, at its first paint.
class ChangeOnFirstDraw : public DrawRecorder
{
public:
  explicit ChangeOnFirstDraw(std::function<void()> change)
      : m_change(std::move(change))
  {}

  void drawPath(RenderPath* path, RenderPaint* paint) override
  {
    if (calls.empty())
    {
      m_change();
    }
    DrawRecorder::drawPath(path, paint);
  }

private:
  std::function<void()> m_change;
};

#ifndef WITH_RIVE_EDITOR
// The classes that hold a drawable's passes, as they were before passes. The
// serialized pass and the resolved one both ride in padding. Public, as
// clang-cl errors on private fields nothing reads.
struct DrawableBaseBeforePasses : public Node
{
  uint8_t m_BlendModeValue = 3;
  uint8_t m_AdditiveAmount = 255;
  uint16_t m_DrawableFlags = 0;
};

struct TransformComponentBeforePasses : public TransformComponentBase,
                                        public IntrinsicallySizeable
{
  Mat2D m_Transform;
  float m_RenderOpacity = 0.0f;
  WorldTransformComponent* m_ParentTransformComponent = nullptr;
  LazyVector<Constraint*> m_Constraints;
};
#endif
} // namespace

TEST_CASE("drawing pass values clamp and default to auto", "[drawing_pass]")
{
  Shape shape;
  REQUIRE(shape.drawingPass() == drawing_pass::autoValue);
  REQUIRE(drawing_pass::clamp(40) == drawing_pass::max);
  REQUIRE(drawing_pass::clamp(-40) == drawing_pass::min);
  REQUIRE(drawing_pass::bit(drawing_pass::min) == 1u);
  REQUIRE(drawing_pass::bit(drawing_pass::max) == 1u << 31);
  REQUIRE(
      drawing_pass::lowest(drawing_pass::bit(3) | drawing_pass::bit(9)) == 3);
  REQUIRE(!drawing_pass::multiple(drawing_pass::bit(4)));
  REQUIRE(drawing_pass::multiple(drawing_pass::bit(4) | drawing_pass::bit(0)));
}

TEST_CASE(
    "a raised drawable draws after the rest of its artboard",
    "[drawing_pass]")
{
  NoOpFactory factory;
  Artboard artboard(&factory);
  artboard.addObject(&artboard);
  uint32_t nextId = 1;
  auto add = [&](Component* component, uint32_t parentId) {
    component->parentId(parentId);
    artboard.addObject(component);
    return nextId++;
  };
  std::vector<Shape*> shapes;
  for (int i = 0; i < 3; i++)
  {
    auto shape = new Shape();
    uint32_t shapeId = add(shape, 0);
    auto rectangle = new Rectangle();
    rectangle->width(10.0f);
    rectangle->height(10.0f);
    add(rectangle, shapeId);
    uint32_t fillId = add(new Fill(), shapeId);
    add(new SolidColor(), fillId);
    shapes.push_back(shape);
  }
  REQUIRE(artboard.initialize() == StatusCode::Ok);
  artboard.advance(0.0f);

  auto paintOf = [](Shape* shape) {
    return shape->shapePaints().front()->renderPaint();
  };
  auto order = [&]() {
    std::vector<RenderPaint*> paints;
    for (auto& call : drawCalls(&artboard))
    {
      paints.push_back(call.paint);
    }
    return paints;
  };
  // The last in the hierarchy draws first.
  auto natural = order();
  REQUIRE(
      natural == std::vector<RenderPaint*>{
                     paintOf(shapes[2]),
                     paintOf(shapes[1]),
                     paintOf(shapes[0])});

  shapes[2]->drawingPass(1);
  artboard.advance(0.0f);
  REQUIRE(shapes[2]->resolvedDrawingPass() == 1);
  REQUIRE(
      order() == std::vector<RenderPaint*>{
                     paintOf(shapes[1]),
                     paintOf(shapes[0]),
                     paintOf(shapes[2])});

  shapes[0]->drawingPass(-1);
  artboard.advance(0.0f);
  REQUIRE(
      order() == std::vector<RenderPaint*>{
                     paintOf(shapes[0]),
                     paintOf(shapes[1]),
                     paintOf(shapes[2])});

  // Animating a pass back to auto restores the natural order, no re-sort.
  shapes[2]->drawingPass(drawing_pass::autoValue);
  shapes[0]->drawingPass(drawing_pass::autoValue);
  artboard.advance(0.0f);
  REQUIRE(order() == natural);
}

TEST_CASE(
    "auto inherits a nested artboard's pass, an explicit pass escapes it",
    "[drawing_pass]")
{
  std::vector<rcp<File>> files;
  for (const char* path : {
           "assets/hit_test_nested.riv",
           "assets/nested_hug.riv",
           "assets/nested_artboard_opacity.riv",
           "assets/nested_events.riv",
           "assets/nested_event_test.riv",
           "assets/joystick_nested_remap.riv",
           "assets/nested_artboard_origin_override_test.riv",
           "assets/nested_artboard_quantize_and_speed.riv",
           "assets/cache_as_bitmap_test.riv",
       })
  {
    files.push_back(ReadRiveFile(path));
  }
  std::unique_ptr<ArtboardInstance> artboard;
  auto host = hostWithShapes(files, artboard);
  REQUIRE(host != nullptr);
  auto hosted = host->artboardInstance();
  auto innerShapes = hosted->find<Shape>();

  host->drawingPass(2);
  settle(artboard.get());
  REQUIRE(hosted->resolvedDrawingPass() == 2);
  for (auto shape : innerShapes)
  {
    REQUIRE(shape->resolvedDrawingPass() == 2);
  }

  innerShapes.front()->drawingPass(-3);
  settle(artboard.get());
  REQUIRE(innerShapes.front()->resolvedDrawingPass() == -3);
  REQUIRE(artboard->contentDrawingPasses() & drawing_pass::bit(-3));
  REQUIRE(artboard->contentDrawingPasses() & drawing_pass::bit(2));
}

TEST_CASE(
    "a list's items take its new pass in the same advance",
    "[drawing_pass]")
{
  auto file = ReadRiveFile("assets/component_list_1.riv");
  auto artboard = file->artboard("Main")->instance();
  REQUIRE(artboard != nullptr);
  auto list = artboard->find<ArtboardComponentList>("List");
  REQUIRE(list != nullptr);
  auto viewModelInstance = file->createDefaultViewModelInstance(artboard.get());
  REQUIRE(viewModelInstance != nullptr);
  artboard->bindViewModelInstance(viewModelInstance);
  settle(artboard.get());
  REQUIRE(list->artboardCount() > 0);

  // One advance, as a host gives it before each draw: the items draw with
  // what the list resolved to in it, not what it had the frame before.
  list->drawingPass(3);
  artboard->advance(0.0f);
  REQUIRE(list->resolvedDrawingPass() == 3);
  for (int i = 0; i < (int)list->artboardCount(); i++)
  {
    INFO("item " << i);
    auto item = list->artboardInstance(i);
    REQUIRE(item != nullptr);
    CHECK(item->resolvedDrawingPass() == 3);
    for (auto shape : item->find<Shape>())
    {
      CHECK(shape->resolvedDrawingPass() == 3);
    }
  }
  CHECK((artboard->contentDrawingPasses() & drawing_pass::bit(3)) != 0);
}

TEST_CASE(
    "a draw with passes is the plain draw partitioned by pass",
    "[drawing_pass]")
{
  PartitionStats stats;
  for (const char* path : {
           "assets/nested_artboard_opacity.riv",
           "assets/hit_test_nested.riv",
           "assets/clipping_and_draw_order.riv",
           "assets/clip_tests.riv",
           "assets/circle_clips.riv",
           "assets/animated_clipping.riv",
           "assets/artboardclipping.riv",
           "assets/hittest_collapsed_layouts.riv",
           "assets/layout_order_pointer_test.riv",
           "assets/nested_hug.riv",
           "assets/nested_events.riv",
           "assets/nested_event_test.riv",
           "assets/joystick_nested_remap.riv",
           "assets/nested_artboard_origin_override_test.riv",
           "assets/nested_artboard_quantize_and_speed.riv",
           "assets/component_list_1.riv",
           "assets/component_list_grouped.riv",
           "assets/layout_grid_stack.riv",
           "assets/layout_text_match.riv",
           "assets/layoutstest_8-planets-grid.riv",
       })
  {
    INFO(path);
    auto file = ReadRiveFile(path);
    for (size_t i = 0; i < file->artboardCount(); i++)
    {
      INFO("artboard " << i);
      checkPartition(file.get(), i, 2, 1, stats);
      checkPartition(file.get(), i, 3, 4, stats);
    }
  }
  // Not vacuous: passes moved draws, nested ones among them.
  REQUIRE(stats.reordered > 10);
  REQUIRE(stats.reorderedNested > 0);
}

TEST_CASE(
    "a masked range draws each of its passes in its own",
    "[drawing_pass]")
{
  NoOpFactory factory;
  Artboard artboard(&factory);
  artboard.addObject(&artboard);
  auto masked = new Node();
  artboard.addObject(masked);
  masked->parentId(artboard.idOf(&artboard));
  auto a = addSquare(artboard, masked);
  auto b = addSquare(artboard, masked);
  auto source = new Node();
  artboard.addObject(source);
  source->parentId(artboard.idOf(&artboard));
  addSquare(artboard, source);
  auto mask = new LayerMask();
  artboard.addObject(mask);
  mask->parentId(artboard.idOf(masked));
  mask->sourceId(artboard.idOf(source));
  auto c = addSquare(artboard, &artboard);
  REQUIRE(artboard.initialize() == StatusCode::Ok);
  artboard.advance(0.0f);

  auto order = [&]() { return paintOrder(&artboard); };
  // The last in the hierarchy draws first; the source is suppressed.
  REQUIRE(
      order() == std::vector<RenderPaint*>{paintOf(c), paintOf(b), paintOf(a)});

  // B is raised past C inside the mask, and draws there, in its own pass.
  // The source stays suppressed in every pass.
  b->drawingPass(2);
  c->drawingPass(1);
  artboard.advance(0.0f);
  CHECK(
      artboard.contentDrawingPasses() ==
      (drawing_pass::bit(0) | drawing_pass::bit(1) | drawing_pass::bit(2)));
  REQUIRE(
      order() == std::vector<RenderPaint*>{paintOf(a), paintOf(c), paintOf(b)});

  // With the range back in one pass it draws in its usual order, all before
  // C's pass.
  a->drawingPass(drawing_pass::autoValue);
  b->drawingPass(drawing_pass::autoValue);
  c->drawingPass(1);
  artboard.advance(0.0f);
  REQUIRE(
      order() == std::vector<RenderPaint*>{paintOf(b), paintOf(a), paintOf(c)});
}

TEST_CASE("a pass change leaves the paints under it alone", "[drawing_pass]")
{
  GradientCounter factory;
  Artboard artboard(&factory);
  artboard.addObject(&artboard);
  auto shape = new Shape();
  artboard.addObject(shape);
  shape->parentId(artboard.idOf(&artboard));
  auto rectangle = new Rectangle();
  rectangle->width(10.0f);
  rectangle->height(10.0f);
  artboard.addObject(rectangle);
  rectangle->parentId(artboard.idOf(shape));
  auto fill = new Fill();
  artboard.addObject(fill);
  fill->parentId(artboard.idOf(shape));
  auto gradient = new LinearGradient();
  gradient->endX(10.0f);
  artboard.addObject(gradient);
  gradient->parentId(artboard.idOf(fill));
  for (float position : {0.0f, 1.0f})
  {
    auto stop = new GradientStop();
    stop->colorValue(0xFFFF0000);
    stop->position(position);
    artboard.addObject(stop);
    stop->parentId(artboard.idOf(gradient));
  }
  REQUIRE(artboard.initialize() == StatusCode::Ok);
  artboard.advance(0.0f);
  const int built = factory.linearGradients;
  REQUIRE(built > 0);

  // The gradient depends on the shape, so the pass's dirt reaches it, but
  // nothing it paints changed.
  shape->drawingPass(2);
  artboard.advance(0.0f);
  CHECK(shape->resolvedDrawingPass() == 2);
  CHECK(factory.linearGradients == built);

  // Opacity, which it does paint, still rebuilds it.
  shape->opacity(0.5f);
  artboard.advance(0.0f);
  CHECK(factory.linearGradients > built);
}

TEST_CASE(
    "an artboard's passes are read again once its draw list is sorted",
    "[drawing_pass]")
{
  drawing_pass::markUsed();
  NoOpFactory factory;
  Artboard artboard(&factory);
  artboard.addObject(&artboard);
  auto a = addSquare(artboard, &artboard);
  addSquare(artboard, &artboard);
  REQUIRE(artboard.initialize() == StatusCode::Ok);
  // Read before the first advance sorts the list, as a script reading a new
  // instance's passes would. The drawables join the list in pass 0, the pass
  // they started in, so no pass change marks the set either. The editor's
  // drawable rebuild adds a drawable the same way.
  artboard.contentDrawingPasses();
  artboard.advance(0.0f);
  REQUIRE(a->resolvedDrawingPass() == 0);
  CHECK(artboard.contentDrawingPasses() == drawing_pass::bit(0));

  DrawRecorder recorder;
  artboard.drawDrawingPass(&recorder, 0);
  CHECK(recorder.calls.size() == 2);
}

TEST_CASE(
    "a change made during a draw with passes still reads as one after it",
    "[drawing_pass]")
{
  NoOpFactory factory;
  Artboard artboard(&factory);
  artboard.addObject(&artboard);
  auto low = addSquare(artboard, &artboard);
  auto high = addSquare(artboard, &artboard);
  REQUIRE(artboard.initialize() == StatusCode::Ok);
  high->drawingPass(1);
  artboard.advance(0.0f);
  REQUIRE(drawing_pass::multiple(artboard.contentDrawingPasses()));

  // A draw consumes the change that led to it...
  REQUIRE(artboard.didChange());
  DrawRecorder quiet;
  artboard.draw(&quiet);
  CHECK(!artboard.didChange());

  // ...but not one made while it runs, in a lower pass, as a cache its own
  // draw invalidates makes. A host waiting on didChange() must draw again.
  ChangeOnFirstDraw changing([&]() { low->opacity(0.5f); });
  artboard.draw(&changing);
  REQUIRE(changing.calls.size() == 2);
  REQUIRE(changing.calls[0].paint == paintOf(low));
  REQUIRE(changing.calls[1].paint == paintOf(high));
  CHECK(artboard.didChange());
}

#ifndef WITH_RIVE_EDITOR
TEST_CASE("drawing passes cost a drawable no memory", "[drawing_pass]")
{
  // On 32-bit targets the resolved pass has no padding to sit in.
  if (sizeof(void*) != 8)
  {
    return;
  }
  CHECK(sizeof(TransformComponent) == sizeof(TransformComponentBeforePasses));
  CHECK(sizeof(DrawableBase) == sizeof(DrawableBaseBeforePasses));
}
#endif

TEST_CASE(
    "a scoped list draws its rows whole, in its own pass",
    "[drawing_pass]")
{
  auto file = ReadRiveFile("assets/component_list_1.riv");
  auto artboard = file->artboard("Main")->instance();
  REQUIRE(artboard != nullptr);
  auto list = artboard->find<ArtboardComponentList>("List");
  REQUIRE(list != nullptr);
  auto viewModelInstance = file->createDefaultViewModelInstance(artboard.get());
  REQUIRE(viewModelInstance != nullptr);
  artboard->bindViewModelInstance(viewModelInstance);
  settle(artboard.get());
  REQUIRE(list->artboardCount() > 0);
  std::vector<Artboard*> artboards;
  collectArtboards(artboard.get(), artboards);
  auto baseline = drawCalls(artboard.get());
  auto owners = paintOwners(artboards);

  // The rows' content raised to 2, the list scoped in -1: the rows draw in
  // the list's pass, under everything else, each in its usual order.
  std::set<Drawable*> rowContent;
  for (int i = 0; i < (int)list->artboardCount(); i++)
  {
    auto item = list->artboardInstance(i);
    REQUIRE(item != nullptr);
    rowContent.insert(item);
    for (auto drawable : item->find<Drawable>())
    {
      if (drawable != item)
      {
        drawable->drawingPass(2);
        rowContent.insert(drawable);
      }
    }
  }
  list->scopesDrawingPasses(true);
  list->drawingPass(-1);
  settle(artboard.get());
  CHECK(list->drawingPasses() == drawing_pass::bit(-1));
  auto expected = baseline;
  auto inRow = [&](const DrawCall& call) {
    auto owner = owners.find(call.paint);
    return owner != owners.end() && rowContent.count(owner->second) != 0;
  };
  std::stable_sort(
      expected.begin(),
      expected.end(),
      [&](const DrawCall& a, const DrawCall& b) {
        return inRow(a) && !inRow(b);
      });
  REQUIRE(expected != baseline);
  CHECK(drawCalls(artboard.get()) == expected);
  // The rows inherit 0 inside it, not the list's pass.
  for (int i = 0; i < (int)list->artboardCount(); i++)
  {
    CHECK(list->artboardInstance(i)->resolvedDrawingPass() == 0);
  }

  // Unscoped again, the rows draw in 2 among the rest of the scene.
  list->scopesDrawingPasses(false);
  settle(artboard.get());
  CHECK((list->drawingPasses() & drawing_pass::bit(2)) != 0);
  CHECK(list->artboardInstance(0)->resolvedDrawingPass() == -1);

  // A row whose own artboard scopes draws whole in the list's pass; the
  // others keep drawing in 2.
  auto scopedRow = list->artboardInstance(0);
  scopedRow->scopesDrawingPasses(true);
  settle(artboard.get());
  CHECK(scopedRow->resolvedDrawingPass() == 0);
  auto rowPass = [&](const DrawCall& call) {
    auto owner = owners.find(call.paint);
    if (owner == owners.end() || rowContent.count(owner->second) == 0)
    {
      return 0;
    }
    return owner->second->artboard() == scopedRow ? -1 : 2;
  };
  auto mixed = baseline;
  std::stable_sort(
      mixed.begin(),
      mixed.end(),
      [&](const DrawCall& a, const DrawCall& b) {
        return rowPass(a) < rowPass(b);
      });
  CHECK(drawCalls(artboard.get()) == mixed);
}

TEST_CASE(
    "a scoped list's first rows reach the passes of the artboard drawing it",
    "[drawing_pass]")
{
  auto file = ReadRiveFile("assets/component_list_1.riv");
  auto plain = file->artboard("Main")->instance();
  plain->bindViewModelInstance(
      file->createDefaultViewModelInstance(plain.get()));
  settle(plain.get());
  const size_t rowsAndRest = drawCalls(plain.get()).size();

  auto artboard = file->artboard("Main")->instance();
  auto list = artboard->find<ArtboardComponentList>("List");
  REQUIRE(list != nullptr);
  list->scopesDrawingPasses(true);
  list->drawingPass(1);
  // Read with no rows yet: the list adds nothing, the rest is in pass 0.
  settle(artboard.get());
  CHECK((artboard->contentDrawingPasses() & drawing_pass::bit(1)) == 0);
  const size_t rest = drawCalls(artboard.get()).size();

  // The rows arrive under the scope, which now draws in 1.
  artboard->bindViewModelInstance(
      file->createDefaultViewModelInstance(artboard.get()));
  settle(artboard.get());
  REQUIRE(list->artboardCount() > 0);
  CHECK((artboard->contentDrawingPasses() & drawing_pass::bit(1)) != 0);
  CHECK(rest < rowsAndRest);
  CHECK(drawCalls(artboard.get()).size() == rowsAndRest);
}

TEST_CASE(
    "an event a listener sends its own machine leaves the pass's event alive",
    "[drawing_pass]")
{
  // A fuzzed file: nested artboards that scroll, hosted where a shape sets a
  // drawing pass. A drag ending in one sends its machine a move while the
  // host still walks the up through its passes, which used to free the
  // event that walk was using.
  // One of its later artboards is damaged, so it only imports deferred.
  auto bytes = ReadFile("assets/pass_event_reentry.riv");
  FileImportOptions options;
  options.deferDecoding = true;
  auto file = File::import(
      bytes,
      &gNoOpFactory,
      nullptr,
      nullptr,
      nullptr,
      false,
      options);
  REQUIRE(file != nullptr);
  auto artboard = file->artboardAt(0);
  REQUIRE(artboard != nullptr);
  NoOpRenderer renderer;
  const float frame = 1.0f / 60.0f;
  artboard->advance(frame);
  artboard->draw(&renderer);
  auto machine = artboard->stateMachineAt(0);
  REQUIRE(machine != nullptr);
  machine->advanceAndApply(0.0f);
  machine->advanceAndApply(frame);
  artboard->draw(&renderer);
  machine->advanceAndApply(frame);
  const float width = artboard->width();
  const float height = artboard->height();
  for (auto point :
       {Vec2D(width * 0.5f, height * 0.5f),
        Vec2D(width * 0.25f, height * 0.25f),
        Vec2D(1.0f, 1.0f),
        Vec2D(width * 0.75f, height * 0.6f)})
  {
    Vec2D dragged(point.x + 13.0f, point.y + 7.0f);
    machine->pointerMove(point);
    machine->pointerDown(point);
    machine->advanceAndApply(frame);
    machine->pointerMove(dragged);
    machine->pointerUp(dragged);
    machine->advanceAndApply(frame);
  }
}
