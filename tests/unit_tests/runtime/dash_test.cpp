#include "rive/shapes/paint/dash_path.hpp"
#include "rive/shapes/paint/dash.hpp"
#include "utils/no_op_factory.hpp"
#include <catch.hpp>
#include <cstdio>
#include <limits>

class _TestDasher : public rive::PathDasher
{

public:
  rive::ShapePaintPath* dash(
      rive::ShapePaintPath* destination,
      const rive::RawPath* source,
      rive::PathMeasure* pathMeasure,
      rive::Dash* offset,
      rive::Span<rive::Dash*> dashes)
  {
    return rive::PathDasher::dash(
        destination,
        source,
        pathMeasure,
        offset,
        dashes);
  }
};

TEST_CASE("0 length dashes don't cause a crash", "[dashing]")
{
  rive::ShapePaintPath shapePaint;
  rive::PathMeasure pathMeasure;
  rive::RawPath path;
  path.addRect({1, 1, 5, 6});

  _TestDasher dasher;

  rive::Dash a(0.0f, false);
  rive::Dash b(0.0f, false);
  std::vector<rive::Dash*> dashes = {&a, &b};

  rive::Dash offset(0.0f, false);
  dasher.dash(&shapePaint, &path, &pathMeasure, &offset, dashes);
}

TEST_CASE("dashes too fine to walk draw nothing", "[dashing]")
{
  rive::RawPath path;
  path.addRect({1, 1, 5, 6});
  rive::PathMeasure pathMeasure(&path);
  _TestDasher dasher;
  rive::Dash offset(0.0f, false);

  // Used to never finish.
  rive::ShapePaintPath fine;
  rive::Dash speck(1e-13f, false);
  std::vector<rive::Dash*> specks = {&speck};
  dasher.dash(&fine, &path, &pathMeasure, &offset, specks);
  CHECK(fine.rawPath()->empty());

  // Goes back as far as it goes forward.
  rive::ShapePaintPath still;
  rive::Dash forward(2.0f, false);
  rive::Dash back(-2.0f, false);
  std::vector<rive::Dash*> standing = {&forward, &back};
  dasher.dash(&still, &path, &pathMeasure, &offset, standing);
  CHECK(still.rawPath()->empty());

  // As far back as the path is long, and forward no further once the walk
  // cuts it to the path.
  rive::ShapePaintPath cut;
  rive::Dash around(-18.0f, false);
  rive::Dash beyond(100.0f, false);
  std::vector<rive::Dash*> lapped = {&around, &beyond};
  dasher.dash(&cut, &path, &pathMeasure, &offset, lapped);
  CHECK(cut.rawPath()->empty());

  rive::ShapePaintPath dashed;
  rive::Dash dash(2.0f, false);
  std::vector<rive::Dash*> dashes = {&dash};
  dasher.dash(&dashed, &path, &pathMeasure, &offset, dashes);
  CHECK(!dashed.rawPath()->empty());
}

TEST_CASE("a path with no end to its length isn't dashed", "[dashing]")
{
  rive::RawPath path;
  path.moveTo(0, 0);
  path.lineTo(std::numeric_limits<float>::infinity(), 0);
  rive::PathMeasure pathMeasure(&path);
  _TestDasher dasher;
  rive::Dash offset(0.0f, false);
  rive::ShapePaintPath destination;
  rive::Dash dash(1.0f, false);
  std::vector<rive::Dash*> dashes = {&dash};
  dasher.dash(&destination, &path, &pathMeasure, &offset, dashes);
  CHECK(destination.rawPath()->empty());
}
