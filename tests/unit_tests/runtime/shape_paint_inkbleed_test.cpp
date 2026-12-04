#include <rive/animation/keyframe_uint.hpp>
#include <rive/file.hpp>
#include <rive/generated/core_registry.hpp>
#include <rive/shapes/paint/fill.hpp>
#include <rive/shapes/paint/shape_paint.hpp>
#include <rive/shapes/paint/stroke.hpp>
#include <utils/no_op_factory.hpp>
#include "rive_file_reader.hpp"
#include <catch.hpp>

namespace
{
// ReadRiveFile builds paints from a NoOpFactory, which discards everything.
// This records the inkbleed ShapePaint pushes onto its RenderPaint.
class InkbleedPaint : public rive::RenderPaint
{
public:
  uint8_t inkbleedValue = 0;
  int inkbleedWrites = 0;

  void style(rive::RenderPaintStyle) override {}
  void color(rive::ColorInt) override {}
  void thickness(float) override {}
  void join(rive::StrokeJoin) override {}
  void cap(rive::StrokeCap) override {}
  void inkbleed(uint8_t value) override
  {
    inkbleedValue = value;
    inkbleedWrites++;
  }
  void blendMode(rive::BlendMode) override {}
  void shader(rive::rcp<rive::RenderShader>) override {}
  void shaderTransform(const rive::Mat2D&) override {}
  void invalidateStroke() override {}
};

class InkbleedFactory : public rive::NoOpFactory
{
public:
  rive::rcp<rive::RenderPaint> makeRenderPaint() override
  {
    return rive::make_rcp<InkbleedPaint>();
  }
};

template <typename T> T* firstOfType(rive::ArtboardInstance* artboard)
{
  for (auto object : artboard->objects())
  {
    if (object != nullptr && object->is<T>())
    {
      return object->as<T>();
    }
  }
  return nullptr;
}

InkbleedPaint* inkbleedPaintOf(rive::ShapePaint* shapePaint)
{
  return static_cast<InkbleedPaint*>(shapePaint->renderPaint());
}
} // namespace

TEST_CASE("inkbleed defaults to 0 on fills and strokes", "[inkbleed]")
{
  InkbleedFactory factory;
  auto file = ReadRiveFile("assets/stroke_name_test.riv", &factory);
  auto artboard = file->artboard()->instance();
  auto fill = firstOfType<rive::Fill>(artboard.get());
  auto stroke = firstOfType<rive::Stroke>(artboard.get());
  REQUIRE(fill != nullptr);
  REQUIRE(stroke != nullptr);

  // Files written before the property existed never carry it.
  for (rive::ShapePaint* shapePaint :
       {(rive::ShapePaint*)fill, (rive::ShapePaint*)stroke})
  {
    CHECK(shapePaint->inkbleed() == 0);
    auto* paint = inkbleedPaintOf(shapePaint);
    REQUIRE(paint != nullptr);
    CHECK(paint->inkbleedWrites > 0);
    CHECK(paint->inkbleedValue == 0);
  }
}

TEST_CASE("changing inkbleed reaches the render paint", "[inkbleed]")
{
  InkbleedFactory factory;
  auto file = ReadRiveFile("assets/stroke_name_test.riv", &factory);
  auto artboard = file->artboard()->instance();
  auto fill = firstOfType<rive::Fill>(artboard.get());
  auto stroke = firstOfType<rive::Stroke>(artboard.get());
  REQUIRE(fill != nullptr);
  REQUIRE(stroke != nullptr);

  // A Fill without effects never joins the dependency graph, so the value
  // has to land on the paint without waiting for an update.
  fill->inkbleed(0x80);
  CHECK(inkbleedPaintOf(fill)->inkbleedValue == 0x80);
  stroke->inkbleed(0xff);
  CHECK(inkbleedPaintOf(stroke)->inkbleedValue == 0xff);

  artboard->advance(0.0f);
  CHECK(inkbleedPaintOf(fill)->inkbleedValue == 0x80);
  CHECK(inkbleedPaintOf(stroke)->inkbleedValue == 0xff);
}

TEST_CASE("an inkbleed change asks for a redraw", "[inkbleed]")
{
  // It raises no dirt, so without this a host that skips unchanged frames,
  // and a bitmap cache keyed on the content revision, would keep the old
  // pixels.
  InkbleedFactory factory;
  auto file = ReadRiveFile("assets/stroke_name_test.riv", &factory);
  auto artboard = file->artboard()->instance();
  auto fill = firstOfType<rive::Fill>(artboard.get());
  REQUIRE(fill != nullptr);

  artboard->advance(0.0f);
  artboard->skipDraw();
  REQUIRE_FALSE(artboard->didChange());
  fill->inkbleed(0x40);
  CHECK(artboard->didChange());

  artboard->skipDraw();
  fill->inkbleed(0x80);
  CHECK(artboard->didChange());
}

TEST_CASE("applyTo carries inkbleed onto external paints", "[inkbleed]")
{
  InkbleedFactory factory;
  auto file = ReadRiveFile("assets/stroke_name_test.riv", &factory);
  auto artboard = file->artboard()->instance();
  auto fill = firstOfType<rive::Fill>(artboard.get());
  auto stroke = firstOfType<rive::Stroke>(artboard.get());
  REQUIRE(fill != nullptr);
  REQUIRE(stroke != nullptr);

  // Text draws through pooled paints shared between shape paints, so each
  // applyTo has to set the value, including back to 0.
  InkbleedPaint target;
  fill->inkbleed(0x40);
  fill->applyTo(&target, 1.0f);
  CHECK(target.inkbleedValue == 0x40);
  stroke->applyTo(&target, 1.0f);
  CHECK(target.inkbleedValue == 0);
  stroke->inkbleed(0xc0);
  stroke->applyTo(&target, 1.0f);
  CHECK(target.inkbleedValue == 0xc0);
}

TEST_CASE("keyframes and binds drive inkbleed", "[inkbleed]")
{
  // KeyFrameUint and the number data bind context both land in
  // CoreRegistry::setUint, so both reach the paint through inkbleedChanged.
  InkbleedFactory factory;
  auto file = ReadRiveFile("assets/stroke_name_test.riv", &factory);
  auto artboard = file->artboard()->instance();
  auto fill = firstOfType<rive::Fill>(artboard.get());
  REQUIRE(fill != nullptr);
  auto* paint = inkbleedPaintOf(fill);
  REQUIRE(paint != nullptr);

  rive::KeyFrameUint keyframe;
  keyframe.value(0xff);
  keyframe.apply(fill, rive::ShapePaintBase::inkbleedPropertyKey, 1.0f);
  CHECK(paint->inkbleedValue == 0xff);

  // Inkbleed interpolates, so a half mix lands between the two values.
  rive::KeyFrameUint zero;
  zero.value(0);
  zero.apply(fill, rive::ShapePaintBase::inkbleedPropertyKey, 1.0f);
  keyframe.apply(fill, rive::ShapePaintBase::inkbleedPropertyKey, 0.5f);
  CHECK(paint->inkbleedValue > 0);
  CHECK(paint->inkbleedValue < 0xff);

  rive::CoreRegistry::setUint(
      fill,
      rive::ShapePaintBase::inkbleedPropertyKey,
      0x20);
  CHECK(paint->inkbleedValue == 0x20);
}
