#include "rive/math/path_measure.hpp"
#include "rive/math/raw_path.hpp"
#include <catch.hpp>
#include <cmath>

TEST_CASE("a distance past the end lands on the end", "[path_measure]")
{
  rive::RawPath path;
  path.move({0.0f, 0.0f});
  path.line({10.0f, 0.0f});
  path.line({10.0f, 10.0f});
  rive::PathMeasure measure(&path);

  auto past = measure.atDistance(measure.length() * 1.001f);
  CHECK(past.pos.x == Approx(10.0f));
  CHECK(past.pos.y == Approx(10.0f));

  auto full = measure.atPercentage(1.0f);
  CHECK(full.pos.x == Approx(10.0f));
  CHECK(full.pos.y == Approx(10.0f));
}

TEST_CASE("an empty path measure positions at the origin", "[path_measure]")
{
  rive::PathMeasure measure;
  auto result = measure.atPercentage(0.5f);
  CHECK(result.pos.x == 0.0f);
  CHECK(result.pos.y == 0.0f);
  CHECK(result.tan.x == 0.0f);
  CHECK(result.tan.y == 0.0f);
}

TEST_CASE("a distance that is not a number lands on the path", "[path_measure]")
{
  rive::RawPath path;
  path.move({-3e38f, 0.0f});
  path.line({3e38f, 0.0f});
  path.move({5.0f, 0.0f});
  path.line({6.0f, 0.0f});
  rive::PathMeasure measure(&path);

  CHECK_FALSE(std::isnan(measure.atPercentage(0.0f).pos.x));
  CHECK_FALSE(std::isnan(measure.atPercentage(0.5f).pos.x));
  CHECK_FALSE(std::isnan(measure.atDistance(NAN).pos.x));
}

TEST_CASE("a line too long to measure has a place and a way", "[path_measure]")
{
  const float far = GENERATE(1e19f, 1e30f, 3e38f);
  rive::RawPath path;
  path.move({-far, 0.0f});
  path.line({far, 0.0f});
  rive::PathMeasure measure(&path);

  for (float at : {0.0f, 0.5f, 1.0f})
  {
    auto found = measure.atPercentage(at);
    CHECK(found.pos.x == -far);
    CHECK(found.pos.y == 0.0f);
    CHECK(found.tan.x == Approx(1.0f));
    CHECK(found.tan.y == 0.0f);
  }
}

TEST_CASE("a line far out keeps its way however short", "[path_measure]")
{
  float from = 1e30f;
  for (int i = 0; i < 64; i++)
  {
    const float to = std::nextafter(from, INFINITY);
    rive::RawPath path;
    path.move({from, 0.0f});
    path.line({to, 0.0f});
    rive::PathMeasure measure(&path);

    auto found = measure.atPercentage(0.5f);
    CHECK(found.tan.x == Approx(1.0f));
    CHECK(found.tan.y == 0.0f);
    from = to;
  }
}
