/*
 * Copyright 2026 Rive
 */

#include "gm.hpp"
#include "gmutils.hpp"
#include "common/testing_window.hpp"
#include "common/offscreen_render_target.hpp"
#include "rive/math/math_types.hpp"
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/rive_renderer.hpp"

using namespace rivegm;
using namespace rive;
using namespace rive::gpu;

// Draws overlapping AA ramps with the frame magnified, so each ramp is
// Magnification pixels wide.
//
// Every fragment of an AA ramp competes for the depth buffer, and exactly one
// per pixel is supposed to draw. Where ramps overlap, a pixel that draws twice
// shows up as a light fringe and a pixel that never draws shows up as a dark
// one.
//
// The shapes are translucent and blend with overlay over a translucent
// background, with colors picked to make an extra or missing hit as large as
// possible. A translucent background also makes the portable advanced blend
// modes render more passes, where a stroke draws one depth pass followed by
// color passes, each at a greater depth.
//
// The magnification is a power of two, so many pixel centers land on simple
// fractions of a ramp's width, where an interpolated depth is most likely to
// land exactly halfway between two depth values.
//
//   Row 0: Edges of one path that nearly coincide:
//            - A rect whose top and bottom edges each bend by ~0.1 degrees.
//            - Two rects offset by 1/4px.
//            - Three rects offset by 1/8px each.
//            - Four concentric rects, 1/2px apart.
//   Row 1: Slivers, where opposite edges' ramps overlap: 1/4px, 1/2px, 1px
//          and 1.5px wide.
//   Row 2: Many edges meeting at a point: pinwheels of 4, 8, 16 and 32 thin
//          triangles.
//   Row 3: Rotated 7 degrees so no edge is axis-aligned: the two offset rects,
//          the concentric rects, the 1/2px sliver and the 16 triangle
//          pinwheel.
//   Row 4: Contours that overlap themselves:
//            - A loop cubic, which crosses itself.
//            - A serpentine cubic, which bends one way then the other through
//              an inflection.
//            - A cusp cubic, which comes to a point midway and turns back.
//            - Two lines that turn back on each other, ~7 degrees short of
//              180.
//
// The "_stroke" variant draws the same shapes as thin strokes, which also
// fade: 1px wide in row 0, then 1/2px, 1/4px, 1px and 1px.
//
// The "_inkbleed" variants draw the shapes with full inkbleed.
constexpr static int Magnification = 32;
constexpr static int Cols = 4;
constexpr static int Rows = 5;
constexpr static int Cell = 12; // In magnified pixels.
constexpr static int HighZStackCount = 20000;

class MagnifiedAAOverlapGM : public GM
{
public:
  MagnifiedAAOverlapGM(bool stroke, bool highZ = false, uint8_t inkbleed = 0)
      : GM(Cols * Cell * Magnification, Rows * Cell * Magnification)
      , m_stroke(stroke)
      , m_highZ(highZ)
      , m_inkbleed(inkbleed)
  {}

  // The translucent image composites onto black, which shows the differences
  // better than an image viewer's white or checkerboard.
  ColorInt clearColor() const override { return 0xff000000; }

  void onDraw(rive::Renderer* originalRenderer) override
  {
#ifdef WITH_RIVE_TOOLS
    if (auto renderContext = TestingWindow::Get()->renderContext())
    {
      // Intercept the current frameDescriptor and end the frame.
      const auto originalFrameDescriptor = renderContext->frameDescriptor();
      TestingWindow::Get()->flushPLSContext();
      auto frameDescriptor = originalFrameDescriptor;
      frameDescriptor.loadAction = gpu::LoadAction::clear;
      frameDescriptor.clearColor = 0x00000000;
      frameDescriptor.testingOnly_magnification = Magnification;
      if (rcp<rive_tests::OffscreenRenderTarget>
              offscreen = TestingWindow::Get()->makeOffscreenRenderTarget(
                  width(),
                  height(),
                  true))
      {
        // Draw magnified to a transparent texture, so the shapes blend onto
        // a translucent background...
        frameDescriptor.renderTargetWidth = width();
        frameDescriptor.renderTargetHeight = height();
        renderContext->beginFrame(std::move(frameDescriptor));
        RiveRenderer renderer(renderContext);
        drawCells(&renderer);
        TestingWindow::Get()->flushPLSContext(offscreen->asRenderTarget());

        // ...then composite it onto the window.
        auto copyFrameDescriptor = originalFrameDescriptor;
        copyFrameDescriptor.loadAction = gpu::LoadAction::preserveRenderTarget;
        renderContext->beginFrame(std::move(copyFrameDescriptor));
        renderer.save();
        if (renderContext->platformFeatures().framebufferBottomUp)
        {
          renderer.translate(0, height());
          renderer.scale(1, -1);
        }
        renderer.drawImage(
            offscreen->asRenderImage(),
            {.filter = ImageFilter::nearest},
            BlendMode::srcOver,
            1);
        renderer.restore();
      }
      else
      {
        // No offscreen targets. Draw magnified straight to the window, still
        // over a transparent clear.
        renderContext->beginFrame(std::move(frameDescriptor));
        RiveRenderer renderer(renderContext);
        drawCells(&renderer);
      }
      return;
    }
#endif
    // No way to magnify the AA here. Just scale the geometry up.
    originalRenderer->save();
    originalRenderer->scale(Magnification, Magnification);
    drawCells(originalRenderer);
    originalRenderer->restore();
  }

private:
  void drawCells(Renderer* renderer) const
  {
    constexpr static float StrokeWidths[Rows] = {1, .5f, .25f, 1, 1};
    constexpr static float SliverWidths[Cols] = {.25f, .5f, 1, 1.5f};
    // Each stroke overlaps the last, so each takes a new zIndex. (Strokes,
    // because they draw in one pass and a flush can only reorder 32k passes.)
    // They stay above the gap between columns 0 and 1, where no shape reaches.
    Paint stackPaint(0xff000000);
    stackPaint->style(RenderPaintStyle::stroke);
    stackPaint->thickness(1);
    PathBuilder stack;
    stack.moveTo(Cell - .5f, 0);
    stack.lineTo(Cell + .5f, 0);
    Path stackPath = stack.detach();
    const int stackCount = m_highZ ? HighZStackCount : 1;
    for (int i = 0; i < stackCount; ++i)
      renderer->drawPath(stackPath, stackPaint);
    // An opaque rect over the stack and its AA, so it looks the same at any
    // size.
    PathBuilder stackCover;
    stackCover.fillRule(FillRule::clockwise);
    // Its top AA is off the canvas.
    stackCover.addRect({Cell - 1.5f, -2, Cell + 1.5f, 1.5f});
    renderer->drawPath(stackCover.detach(), Paint(0xff000000));
    // The translucent background. Drawn over the stack, it carries the stack's
    // zIndex to everything drawn after it.
    PathBuilder background;
    background.fillRule(FillRule::clockwise);
    background.addRect({0, 0, Cols * Cell, Rows * Cell});
    renderer->drawPath(background.detach(), Paint(0xa0204080));
    for (int row = 0; row < Rows; ++row)
    {
      Paint paint(0xe0ffd000);
      paint->blendMode(BlendMode::overlay);
      paint->inkbleed(m_inkbleed);
      if (m_stroke)
      {
        paint->style(RenderPaintStyle::stroke);
        paint->thickness(StrokeWidths[row]);
        paint->join(StrokeJoin::miter);
        paint->cap(StrokeCap::butt);
      }
      for (int col = 0; col < Cols; ++col)
      {
        // Shapes are centered on the origin.
        float cx = (col + .5f) * Cell, cy = (row + .5f) * Cell;
        renderer->save();
        renderer->translate(cx, cy);
        if (row == 3)
          renderer->rotate(math::degrees_to_radians(7));
        renderer->drawPath(
            row == 0   ? makeNearlyCoincidentShape(col)
            : row == 1 ? makeSliver(SliverWidths[col])
            : row == 2 ? makePinwheel(4 << col)
            : row == 4 ? makeSelfOverlap(col)
            : col == 0 ? makeNearlyCoincidentShape(1)
            : col == 1 ? makeNearlyCoincidentShape(3)
            : col == 2 ? makeSliver(.5f)
                       : makePinwheel(16),
            paint);
        renderer->restore();
      }
    }
  }

  static void addRect(PathBuilder& builder, float l, float t, float r, float b)
  {
    builder.moveTo(l, t);
    builder.lineTo(r, t);
    builder.lineTo(r, b);
    builder.lineTo(l, b);
    builder.close();
  }

  static Path makeNearlyCoincidentShape(int index)
  {
    PathBuilder builder;
    builder.fillRule(FillRule::clockwise);
    switch (index)
    {
      case 0: // Top and bottom edges that each bend by ~0.1 degrees.
        builder.moveTo(-4, -3);
        builder.lineTo(0, -2.964f);
        builder.lineTo(4, -2.92f);
        builder.lineTo(4, 3);
        builder.lineTo(0, 3.044f);
        builder.lineTo(-4, 3.08f);
        builder.close();
        break;
      case 1: // Two rects offset by 1/4px.
        addRect(builder, -4, -3, 4, 3);
        addRect(builder, -3.75f, -2.75f, 4.25f, 3.25f);
        break;
      case 2: // Three rects offset by 1/8px each.
        addRect(builder, -4, -3, 4, 3);
        addRect(builder, -3.875f, -2.875f, 4.125f, 3.125f);
        addRect(builder, -3.75f, -2.75f, 4.25f, 3.25f);
        break;
      default: // Four concentric rects, 1/2px apart.
        for (int i = 0; i < 4; ++i)
        {
          float inset = i * .5f;
          addRect(builder, -4 + inset, -3 + inset, 4 - inset, 3 - inset);
        }
        break;
    }
    return builder.detach();
  }

  static Path makeSliver(float width)
  {
    PathBuilder builder;
    builder.fillRule(FillRule::clockwise);
    addRect(builder, -width * .5f, -4, width * .5f, 4);
    return builder.detach();
  }

  static Path makeSelfOverlap(int index)
  {
    PathBuilder builder;
    builder.fillRule(FillRule::clockwise);
    switch (index)
    {
      case 0: // Loop: the inner controls cross past each other.
        builder.moveTo(-4, 3.5f);
        builder.cubicTo(6, -5, -6, -5, 4, 3.5f);
        break;
      case 1: // Serpentine: an inflection at t=1/2.
        builder.moveTo(-4.5f, 1.5f);
        builder.cubicTo(-1, -6.5f, 1, 6.5f, 4.5f, -1.5f);
        break;
      case 2: // Cusp: P0 + P1 == P2 + P3, so the derivative vanishes at t=1/2.
        builder.moveTo(-4, 3.5f);
        builder.cubicTo(4, -5, -4, -5, 4, 3.5f);
        break;
      default: // Turns back on itself.
        builder.moveTo(-4, -.5f);
        builder.lineTo(4, -.5f);
        builder.lineTo(-4, .5f);
        break;
    }
    builder.close();
    return builder.detach();
  }

  // 'n' thin triangles that all share a tip at the origin.
  static Path makePinwheel(int n)
  {
    PathBuilder builder;
    builder.fillRule(FillRule::clockwise);
    constexpr float r = 4.5f;
    for (int i = 0; i < n; ++i)
    {
      float a0 = math::PI * 2 * static_cast<float>(i) / static_cast<float>(n);
      float a1 = a0 + math::PI / static_cast<float>(n);
      builder.moveTo(0, 0);
      builder.lineTo(cosf(a0) * r, sinf(a0) * r);
      builder.lineTo(cosf(a1) * r, sinf(a1) * r);
      builder.close();
    }
    return builder.detach();
  }

  const bool m_stroke;
  const bool m_highZ;
  const uint8_t m_inkbleed;
};

GMREGISTER(magnifiedaa_overlap, return new MagnifiedAAOverlapGM(false))
GMREGISTER(magnifiedaa_overlap_stroke, return new MagnifiedAAOverlapGM(true))
// The same images, drawn after enough other zIndices that a float depth buffer
// has fewer depth values to give each zIndex's coverage. (See
// DEPTH_FLOAT32_MAX_COVERAGE_BIT_COUNT.)
GMREGISTER(
    magnifiedaa_overlap_highz,
    return new MagnifiedAAOverlapGM(false, true))
GMREGISTER(
    magnifiedaa_overlap_stroke_highz,
    return new MagnifiedAAOverlapGM(true, true))
GMREGISTER(
    magnifiedaa_overlap_inkbleed_highz,
    return new MagnifiedAAOverlapGM(false, true, 0xff))
GMREGISTER(
    magnifiedaa_overlap_stroke_inkbleed_highz,
    return new MagnifiedAAOverlapGM(true, true, 0xff))
