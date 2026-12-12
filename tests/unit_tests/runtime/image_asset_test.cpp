#include <rive/file.hpp>
#include <rive/node.hpp>
#include <rive/shapes/clipping_shape.hpp>
#include <rive/shapes/rectangle.hpp>
#include <rive/shapes/image.hpp>
#include <rive/assets/image_asset.hpp>
#include <rive/relative_local_asset_loader.hpp>
#include <utils/no_op_factory.hpp>
#include <utils/no_op_renderer.hpp>
#include "rive_file_reader.hpp"
#include <catch.hpp>
#include <cstdio>

namespace
{
class PendingImage : public rive::RenderImage
{
public:
  void finishDecode()
  {
    m_Width = 64;
    m_Height = 64;
    decodedAsync();
  }
};

class ImageUpdates : public rive::FileAssetReferencer
{
public:
  uint32_t assetId() override { return 0; }
  void assetUpdated() override { ++updates; }
  int updates = 0;
};
} // namespace

TEST_CASE("shared image decode updates each bound asset", "[image-decode]")
{
  auto image = rive::make_rcp<PendingImage>();
  auto a = rive::make_rcp<rive::ImageAsset>();
  auto b = rive::make_rcp<rive::ImageAsset>();
  ImageUpdates first, second;
  first.setAsset(a);
  second.setAsset(b);

  SECTION("forward")
  {
    a->renderImage(image);
    b->renderImage(image);
  }
  SECTION("reverse")
  {
    b->renderImage(image);
    a->renderImage(image);
  }
  REQUIRE(first.updates == 1);
  REQUIRE(second.updates == 1);
  image->finishDecode();
  CHECK(first.updates == 2);
  CHECK(second.updates == 2);
}

TEST_CASE("shared image decode skips detached assets", "[image-decode]")
{
  auto image = rive::make_rcp<PendingImage>();
  auto a = rive::make_rcp<rive::ImageAsset>();
  auto b = rive::make_rcp<rive::ImageAsset>();
  ImageUpdates first, second;
  first.setAsset(a);
  second.setAsset(b);
  a->renderImage(image);
  b->renderImage(image);

  SECTION("destroyed before decode")
  {
    second.setAsset(nullptr);
    b = nullptr;
    image->finishDecode();
    CHECK(second.updates == 1);
  }
  SECTION("rebound before decode")
  {
    auto replacement = rive::make_rcp<PendingImage>();
    b->renderImage(replacement);
    image->finishDecode();
    CHECK(second.updates == 2);
    replacement->finishDecode();
    CHECK(second.updates == 3);
  }
  CHECK(first.updates == 2);
}

TEST_CASE("image assets loads correctly", "[assets]")
{
  auto file = ReadRiveFile("assets/walle.riv");

  auto node = file->artboard()->find("walle");
  REQUIRE(node != nullptr);
  REQUIRE(node->is<rive::Image>());
  auto walle = node->as<rive::Image>();
  REQUIRE(walle->imageAsset() != nullptr);
  REQUIRE(walle->imageAsset()->decodedByteSize == 218873);

  auto eve_left = file->artboard()->find("eve_left");
  REQUIRE(eve_left != nullptr);
  REQUIRE(eve_left->is<rive::Image>());
  REQUIRE(eve_left->as<rive::Image>()->imageAsset() != nullptr);
  REQUIRE(eve_left->as<rive::Image>()->imageAsset()->decodedByteSize == 246825);

  auto eve_right = file->artboard()->find("eve_right");
  REQUIRE(eve_right != nullptr);
  REQUIRE(eve_right->is<rive::Image>());
  REQUIRE(eve_right->as<rive::Image>()->imageAsset() != nullptr);
  REQUIRE(eve_right->as<rive::Image>()->imageAsset() != walle->imageAsset());
  REQUIRE(
      eve_right->as<rive::Image>()->imageAsset() ==
      eve_left->as<rive::Image>()->imageAsset());

  file->artboard()->updateComponents();

  rive::NoOpRenderer renderer;
  file->artboard()->draw(&renderer);
}

TEST_CASE("out of band image assets loads correctly", "[assets]")
{
  rive::NoOpFactory gEmptyFactory;

  std::string filename = "assets/out_of_band/walle.riv";
  rive::RelativeLocalAssetLoader loader(filename);

  auto file = ReadRiveFile(filename.c_str(), &gEmptyFactory, &loader);

  auto node = file->artboard()->find("walle");
  REQUIRE(node != nullptr);
  REQUIRE(node->is<rive::Image>());
  auto walle = node->as<rive::Image>();
  REQUIRE(walle->imageAsset() != nullptr);
  REQUIRE(walle->imageAsset()->decodedByteSize == 218873);

  auto eve_left = file->artboard()->find("eve_left");
  REQUIRE(eve_left != nullptr);
  REQUIRE(eve_left->is<rive::Image>());
  REQUIRE(eve_left->as<rive::Image>()->imageAsset() != nullptr);
  REQUIRE(eve_left->as<rive::Image>()->imageAsset()->decodedByteSize == 246825);

  auto eve_right = file->artboard()->find("eve_right");
  REQUIRE(eve_right != nullptr);
  REQUIRE(eve_right->is<rive::Image>());
  REQUIRE(eve_right->as<rive::Image>()->imageAsset() != nullptr);
  REQUIRE(eve_right->as<rive::Image>()->imageAsset() != walle->imageAsset());
  REQUIRE(
      eve_right->as<rive::Image>()->imageAsset() ==
      eve_left->as<rive::Image>()->imageAsset());

  file->artboard()->updateComponents();

  rive::NoOpRenderer renderer;
  file->artboard()->draw(&renderer);
}
