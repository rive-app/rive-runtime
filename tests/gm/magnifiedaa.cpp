/*
 * Copyright 2026 Rive
 */

#include "gm.hpp"
#include "gmutils.hpp"
#include "common/testing_window.hpp"
#include "rive/math/math_types.hpp"
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/rive_renderer.hpp"

using namespace rivegm;
using namespace rive;
using namespace rive::gpu;

// Draws fill corners with the frame magnified, so each AA ramp is Magnification
// pixels wide and we can see which way every spoke outsets.
//
// The cases are joins whose edges are exactly (or nearly) axis-aligned, where
// AA outsets straight along an axis instead of into a 45 degree corner:
//
//   Row 0: A vertical line that arrives at a tip, and a curve that departs
//          back down it with a vertical tangent (a 180 degree cusp), rotated
//          in 90 degree steps. A fill's tip comes to a point; a stroke's
//          stays square.
//          (The far end of the curve is a second cusp, not axis-aligned.)
//          The last column is a rect whose top and bottom edges each bend by
//          ~0.1 degrees, from just inside the tolerance for outsetting
//          straight along an axis to just outside it. Their insets are too
//          parallel to intersect, so each edge insets on its own.
//   Row 1: The same, mirrored. (A left-handed matrix emits the contours
//          backwards.)
//          The last column is row 2's circle under a left-handed matrix:
//          smooth joins on a backwards contour.
//          (The "_stroke" variant instead winds it counterclockwise, since
//          strokes can wind either way, and draws an open line inside it for
//          its square caps.)
//   Row 2: Convex corners:
//            - An axis-aligned rect. (Two axis outsets at a right angle need
//              a bisector spoke to keep the corner square.)
//            - A right triangle. (An axis outset meeting a diagonal one.)
//            - A diamond. (No axis-aligned edges, but axis-aligned
//              bisectors.)
//            - A sliver thinner than 2px. (Opposite edges' ramps and insets
//              overlap.)
//            - A circle. (Smooth joins with axis-aligned tangents.)
//   Row 3: Reflex corners, which inset along their own bisector instead of
//          welding: an axis-aligned "L", a 90 degree notch, a 20 degree
//          (acute) notch, a cusp between a vertical line and a curve that
//          leaves it with a vertical tangent, and the same cusp rotated 10
//          degrees.
//          (Shrinkbleed can't tell a reflex cusp from a tip, so it welds
//          these two as tips and their notches end short.)
//   Row 4: Row 2 again, rotated .3 degrees: nearly axis-aligned edges and
//          right angles. (Inside the shader's axis tolerance, so the CPU has
//          to request the same bisector spokes as row 2.)
//
// The "_stroke" variant draws the same shapes as miter-join strokes with
// square caps.
// The "_inkbleed" variant draws the fills with full inkbleed.
constexpr static int Magnification = 24;
constexpr static int Cols = 5;
constexpr static int Rows = 5;
constexpr static int Cell = 14; // In magnified pixels.

class MagnifiedAAGM : public GM
{
public:
  MagnifiedAAGM(bool stroke, uint8_t inkbleed = 0)
      : GM(Cols * Cell * Magnification, Rows * Cell * Magnification)
      , m_stroke(stroke)
      , m_inkbleed(inkbleed)
  {}

  ColorInt clearColor() const override { return 0xff000000; }

  void onDraw(rive::Renderer* originalRenderer) override
  {
#ifdef WITH_RIVE_TOOLS
    if (auto renderContext = TestingWindow::Get()->renderContext())
    {
      // Intercept the current frameDescriptor and restart the frame magnified.
      auto frameDescriptor = renderContext->frameDescriptor();
      TestingWindow::Get()->flushPLSContext();
      frameDescriptor.testingOnly_magnification = Magnification;
      renderContext->beginFrame(std::move(frameDescriptor));
      RiveRenderer renderer(renderContext);
      drawCells(&renderer);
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
  // Exact 90 degree rotations, so axis-aligned edges stay exactly axis-aligned.
  constexpr static float Rotations[4][4] = {
      {1, 0, 0, 1},
      {0, 1, -1, 0},
      {-1, 0, 0, -1},
      {0, -1, 1, 0},
  };

  void drawCells(Renderer* renderer) const
  {
    Paint paint(0xffffffff);
    paint->inkbleed(m_inkbleed);
    if (m_stroke)
    {
      paint->style(RenderPaintStyle::stroke);
      // Wide enough that shrinkbleed never collapses a spoke onto the
      // centerline and fades it. (The 1/2px inset is up to sqrt(2)/2 px along
      // a diagonal normal.)
      paint->thickness(1.5f);
      paint->join(StrokeJoin::miter);
      paint->cap(StrokeCap::square);
    }
    for (int row = 0; row < Rows; ++row)
    {
      for (int col = 0; col < Cols; ++col)
      {
        // Shapes are centered on the origin.
        float cx = (col + .5f) * Cell, cy = (row + .5f) * Cell;
        renderer->save();
        if (row < 2 && col < Cols - 1)
        {
          const float* r = Rotations[col];
          float mirror = row == 1 ? -1 : 1;
          renderer->transform(
              Mat2D(r[0] * mirror, r[1], r[2] * mirror, r[3], cx, cy));
          renderer->drawPath(makeTip(), paint);
        }
        else
        {
          renderer->translate(cx, cy);
          if (row == 1 && !m_stroke)
            renderer->scale(-1, 1); // Left-handed. Emits the circle backwards.
          if (row == 3 && col == Cols - 1)
            renderer->rotate(math::degrees_to_radians(10)); // Off-axis cusp.
          if (row == 4)
            renderer->rotate(math::degrees_to_radians(.3f));
          renderer->drawPath(
              row == 0               ? makeAxisToleranceStraddleShape()
              : row == 1 && m_stroke ? makeCounterclockwiseStroke()
              : row == 3             ? makeReflexShape(col)
                                     : makeAxisAlignedShape(col),
              paint);
        }
        renderer->restore();
      }
    }
  }

  // A vertical line up to the tip at (-4, -4), then a curve that leaves the tip
  // heading straight back down. The curve's control point is the start of the
  // path, so it also arrives at its far end as a cusp.
  static Path makeTip()
  {
    PathBuilder builder;
    builder.fillRule(FillRule::clockwise);
    builder.moveTo(-4, 4);
    builder.lineTo(-4, -4);
    builder.quadTo(-4, 4, 4, 3);
    builder.close();
    return builder.detach();
  }

  // A rect with an extra point in the middle of its top and bottom edges.
  // Each half-edge pair straddles the shader's AA_AXIS_TOLERANCE (.01): one
  // slopes by .009 and outsets straight along the axis, the other slopes by
  // .011 and outsets into a corner. (Axis first on the top, corner first on
  // the bottom.)
  static Path makeAxisToleranceStraddleShape()
  {
    PathBuilder builder;
    builder.fillRule(FillRule::clockwise);
    builder.moveTo(-4, -3);
    builder.lineTo(0, -2.964f);
    builder.lineTo(4, -2.92f);
    builder.lineTo(4, 3);
    builder.lineTo(0, 3.044f);
    builder.lineTo(-4, 3.08f);
    builder.close();
    return builder.detach();
  }

  // The circle from makeAxisAlignedShape(), wound the other way, with an open
  // line inside it. (Strokes only. A clockwise fill wouldn't draw it.)
  static Path makeCounterclockwiseStroke()
  {
    PathBuilder builder;
    builder.fillRule(FillRule::clockwise);
    constexpr float r = 4, k = r * .5522848f;
    builder.moveTo(0, -r);
    builder.cubicTo(-k, -r, -r, -k, -r, 0);
    builder.cubicTo(-r, k, -k, r, 0, r);
    builder.cubicTo(k, r, r, k, r, 0);
    builder.cubicTo(r, -k, k, -r, 0, -r);
    builder.close();
    builder.moveTo(-1.5f, 0);
    builder.lineTo(1.5f, 0);
    return builder.detach();
  }

  static Path makeAxisAlignedShape(int index)
  {
    PathBuilder builder;
    builder.fillRule(FillRule::clockwise);
    switch (index)
    {
      case 0: // Rect.
        builder.moveTo(-4, -3);
        builder.lineTo(4, -3);
        builder.lineTo(4, 3);
        builder.lineTo(-4, 3);
        break;
      case 1: // Right triangle.
        builder.moveTo(-4, -4);
        builder.lineTo(4, 4);
        builder.lineTo(-4, 4);
        break;
      case 2: // Diamond.
        builder.moveTo(0, -4);
        builder.lineTo(4, 0);
        builder.lineTo(0, 4);
        builder.lineTo(-4, 0);
        break;
      case 3: // Sliver.
        builder.moveTo(-.75f, -4);
        builder.lineTo(.75f, -4);
        builder.lineTo(.75f, 4);
        builder.lineTo(-.75f, 4);
        break;
      default: // Circle. Each quadrant's control points keep the tangents at
               // its ends exactly axis-aligned.
      {
        constexpr float r = 4, k = r * .5522848f;
        builder.moveTo(0, -r);
        builder.cubicTo(k, -r, r, -k, r, 0);
        builder.cubicTo(r, k, k, r, 0, r);
        builder.cubicTo(-k, r, -r, k, -r, 0);
        builder.cubicTo(-r, -k, -k, -r, 0, -r);
        break;
      }
    }
    builder.close();
    return builder.detach();
  }

  // Squares with a reflex corner at the origin.
  static Path makeReflexShape(int index)
  {
    PathBuilder builder;
    builder.fillRule(FillRule::clockwise);
    switch (index)
    {
      case 0: // Axis-aligned "L".
        builder.moveTo(-4, -4);
        builder.lineTo(4, -4);
        builder.lineTo(4, 0);
        builder.lineTo(0, 0);
        builder.lineTo(0, 4);
        builder.lineTo(-4, 4);
        break;
      case 1: // 90 degree notch.
        builder.moveTo(-4, -4);
        builder.lineTo(0, 0);
        builder.lineTo(4, -4);
        builder.lineTo(4, 4);
        builder.lineTo(-4, 4);
        break;
      case 2: // 20 degree notch.
        builder.moveTo(-4, -4);
        builder.lineTo(-.7f, -4);
        builder.lineTo(0, 0);
        builder.lineTo(.7f, -4);
        builder.lineTo(4, -4);
        builder.lineTo(4, 4);
        builder.lineTo(-4, 4);
        break;
      default: // Cusp: down a vertical line, then straight back up a curve.
        builder.moveTo(-4, -4);
        builder.lineTo(0, -4);
        builder.lineTo(0, 0);
        builder.quadTo(0, -4, 4, -3);
        builder.lineTo(4, 4);
        builder.lineTo(-4, 4);
        break;
    }
    builder.close();
    return builder.detach();
  }

  const bool m_stroke;
  const uint8_t m_inkbleed;
};

GMREGISTER(magnifiedaa, return new MagnifiedAAGM(false))
GMREGISTER(magnifiedaa_stroke, return new MagnifiedAAGM(true))
GMREGISTER(magnifiedaa_inkbleed, return new MagnifiedAAGM(false, 0xff))
