/*
 * Copyright 2026 Rive
 *
 * The viewport rule for WebGPU devices that reject one reaching past its
 * target.
 */

#include "rive/renderer/ore/ore_viewport_fit.hpp"
#include <catch.hpp>
#include <cmath>
#include <limits>

using rive::ore::fitViewportAxis;

namespace
{
// What fit() returns for a refused viewport: no size the tests pass in.
constexpr float kRefused = -1000.0f;

// The fitted size, or kRefused where the viewport is refused.
float fit(float origin, float size, uint32_t target)
{
  float fitted = size;
  if (!fitViewportAxis(origin, &fitted, target))
  {
    // A refused size is left alone.
    if (!std::isnan(size))
      CHECK(fitted == size);
    return kRefused;
  }
  return fitted;
}
} // namespace

TEST_CASE("a viewport inside its target is left alone", "[ore]")
{
  CHECK(fit(0.0f, 195.0f, 195) == 195.0f);
  CHECK(fit(0.0f, 194.5f, 195) == 194.5f);
  CHECK(fit(0.5f, 194.5f, 195) == 194.5f);
  CHECK(fit(0.0f, 195.5f, 196) == 195.5f);
  CHECK(fit(10.0f, 20.0f, 195) == 20.0f);
  CHECK(fit(195.0f, 0.0f, 195) == 0.0f);
}

TEST_CASE("an overhang under a pixel is trimmed", "[ore]")
{
  // Half and quarter sizes of a 390 pixel target, divided without rounding.
  CHECK(fit(0.0f, 195.5f, 195) == 195.0f);
  CHECK(fit(0.0f, 98.25f, 98) == 98.0f);
  CHECK(fit(0.5f, 195.0f, 195) == 194.5f);
  CHECK(fit(0.0f, 195.99f, 195) == 195.0f);
  CHECK(fit(195.0f, 0.5f, 195) == 0.0f);
}

TEST_CASE("a trimmed viewport never reaches past its target", "[ore]")
{
  for (uint32_t target : {1u, 98u, 195u, 1109u, 8192u, 16384u})
  {
    for (int i = 0; i < 2000; ++i)
    {
      const float origin = static_cast<float>(target * (i / 2000.0));
      float size = static_cast<float>(target - double(origin) + 0.5);
      REQUIRE(fitViewportAxis(origin, &size, target));
      REQUIRE(size >= 0.0f);
      REQUIRE(double(origin) + size <= double(target));
      // A device may add them as floats.
      REQUIRE(origin + size <= static_cast<float>(target));
    }
  }
}

TEST_CASE("a viewport that can't be trimmed unnoticed is refused", "[ore]")
{
  CHECK(fit(0.0f, 196.0f, 195) == kRefused);
  CHECK(fit(0.0f, 390.0f, 195) == kRefused);
  CHECK(fit(1.0f, 195.0f, 195) == kRefused);
  CHECK(fit(-0.5f, 100.0f, 195) == kRefused);
  CHECK(fit(195.25f, 0.5f, 195) == kRefused);
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  CHECK(fit(nan, 10.0f, 195) == kRefused);
  CHECK(fit(0.0f, nan, 195) == kRefused);
  CHECK(fit(0.0f, inf, 195) == kRefused);
}

TEST_CASE("a negative viewport size is refused", "[ore]")
{
  const float inf = std::numeric_limits<float>::infinity();
  CHECK(fit(0.0f, -1.0f, 195) == kRefused);
  CHECK(fit(0.0f, -0.5f, 195) == kRefused);
  CHECK(fit(10.0f, -0.0001f, 195) == kRefused);
  CHECK(fit(0.0f, -inf, 195) == kRefused);
  // Negative zero is zero, which WebGPU accepts.
  CHECK(fit(0.0f, -0.0f, 195) == 0.0f);
}
