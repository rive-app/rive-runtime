#include <rive/assets/shader_asset.hpp>
#include <catch.hpp>
#include <vector>

using namespace rive;

// A bare RSTB v4 container with no variants and the given tagged sections.
static std::vector<uint8_t> rstbWithSections(
    const std::vector<std::pair<uint8_t, std::vector<uint8_t>>>& sections)
{
  std::vector<uint8_t> bytes = {'B', 'T', 'S', 'R', 4, 0, 0};
  bytes.push_back((uint8_t)sections.size());
  for (const auto& [tag, payload] : sections)
  {
    bytes.push_back(tag);
    bytes.push_back((uint8_t)(payload.size() & 0xff));
    bytes.push_back((uint8_t)(payload.size() >> 8));
    bytes.insert(bytes.end(), payload.begin(), payload.end());
  }
  return bytes;
}

TEST_CASE(
    "a replaced shader takes the new container's binding names",
    "[shader]")
{
  ShaderAsset asset;
  auto first = rstbWithSections({{2, {7, 7}}, {3, {1, 2, 3, 4, 5, 6}}});
  REQUIRE(asset.replace(Span<const uint8_t>(first.data(), first.size())));
  CHECK(asset.bindingNames().size() == 6);
  CHECK(asset.entryBindings().size() == 2);

  // A container without the sections leaves none behind from the first.
  auto bare = rstbWithSections({});
  REQUIRE(asset.replace(Span<const uint8_t>(bare.data(), bare.size())));
  CHECK(asset.bindingNames().empty());
  CHECK(asset.entryBindings().empty());

  auto second = rstbWithSections({{3, {9, 8}}});
  REQUIRE(asset.replace(Span<const uint8_t>(second.data(), second.size())));
  REQUIRE(asset.bindingNames().size() == 2);
  CHECK(asset.bindingNames()[0] == 9);
  CHECK(asset.bindingNames()[1] == 8);
  CHECK(asset.version() == 4);
}

TEST_CASE(
    "a replaced shader takes the new container's workgroups and outputs",
    "[shader]")
{
  ShaderAsset asset;
  auto first = rstbWithSections({{4, {1, 2, 3, 4, 5}}, {5, {6, 7, 8}}});
  REQUIRE(asset.replace(Span<const uint8_t>(first.data(), first.size())));
  CHECK(asset.workgroups().size() == 5);
  CHECK(asset.fragmentOutputs().size() == 3);

  // A container without the sections leaves none behind from the first,
  // whose ranges would run past the smaller buffer.
  auto bare = rstbWithSections({});
  REQUIRE(asset.replace(Span<const uint8_t>(bare.data(), bare.size())));
  CHECK(asset.workgroups().empty());
  CHECK(asset.fragmentOutputs().empty());

  // A new compute shader gets its workgroups.
  auto second = rstbWithSections({{4, {9, 8}}, {5, {6}}});
  REQUIRE(asset.replace(Span<const uint8_t>(second.data(), second.size())));
  REQUIRE(asset.workgroups().size() == 2);
  CHECK(asset.workgroups()[0] == 9);
  CHECK(asset.workgroups()[1] == 8);
  REQUIRE(asset.fragmentOutputs().size() == 1);
  CHECK(asset.fragmentOutputs()[0] == 6);
}
