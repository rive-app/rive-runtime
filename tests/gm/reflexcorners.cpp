/*
 * Copyright 2026 Rive
 */

#include "gm.hpp"
#include "gmutils.hpp"
#include "rive/math/math_types.hpp"
#include <cmath>

using namespace rivegm;

// Discs with a wedge notched out, whose tip is a single reflex corner. Rows
// sweep the notch from 90 down to 10 degrees (interior angles 270..350), and
// columns rotate it in 22.5 degree steps, with a different subpixel offset per
// cell. The bottom block is mirrored in x, which emits the contours reversed.
constexpr static int Cols = 16;
constexpr static int Rows = 4;
constexpr static float Cell = 26;
constexpr static float Gap = 8;
constexpr static float NotchDegrees[Rows] = {90, 60, 30, 10};

class ReflexCornersGM : public GM
{
public:
  ReflexCornersGM()
      : GM(static_cast<int>(Cols * Cell),
           static_cast<int>(Rows * Cell * 2 + Gap))
  {}

  void onDraw(rive::Renderer* renderer) override
  {
    Paint paint(0xff000000);
    for (int block = 0; block < 2; ++block)
    {
      renderer->save();
      renderer->translate(0, block * (Rows * Cell + Gap));
      if (block == 1)
      {
        renderer->translate(Cols * Cell, 0);
        renderer->scale(-1, 1);
      }
      for (int row = 0; row < Rows; ++row)
      {
        for (int col = 0; col < Cols; ++col)
        {
          float fx = fmodf(col * .3125f + row * .25f, 1);
          float fy = fmodf(row * .4375f + col * .1875f, 1);
          rive::Vec2D tip = {(col + .5f) * Cell + fx, (row + .5f) * Cell + fy};
          renderer->drawPath(
              makeNotchedDisc(tip, col * 22.5f, NotchDegrees[row]),
              paint);
        }
      }
      renderer->restore();
    }
  }

private:
  static Path makeNotchedDisc(
      rive::Vec2D tip,
      float bisectorDegrees,
      float notchDegrees)
  {
    constexpr static float R = 10;
    constexpr static float StepDegrees = 15;
    std::vector<rive::Vec2D> pts = {tip};
    float start = bisectorDegrees + notchDegrees / 2;
    float sweep = 360 - notchDegrees;
    int n = static_cast<int>(ceilf(sweep / StepDegrees));
    for (int i = 0; i <= n; ++i)
    {
      float theta = (start + sweep * i / n) * rive::math::PI / 180;
      pts.push_back(tip + rive::Vec2D{cosf(theta), sinf(theta)} * R);
    }
    return PathBuilder::Polygon(pts, true, rive::FillRule::clockwise);
  }
};

GMREGISTER(reflexcorners, return new ReflexCornersGM)
