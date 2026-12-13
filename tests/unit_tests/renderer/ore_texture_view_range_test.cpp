/*
 * Copyright 2026 Rive
 */

// View ranges are checked once on the base context so every backend, the
// recorder and the script bindings agree on what a bad view is. GPU free.

#include "rive/renderer/ore/cmd/ore_deferred_context.hpp"
#include "rive/renderer/ore/ore_script_guards.hpp"

#include <catch.hpp>

using namespace rive;
using namespace rive::ore;
using namespace rive::ore::cmd;

static rcp<Texture> makeTex(
    Context& ctx,
    TextureType type,
    uint32_t layers,
    uint32_t sampleCount = 1)
{
  TextureDesc td{};
  td.width = 16;
  td.height = 16;
  td.depthOrArrayLayers = layers;
  td.type = type;
  td.numMipmaps = sampleCount > 1 ? 1 : 4;
  td.sampleCount = sampleCount;
  return ctx.makeTexture(td);
}

// Null when the context refuses the view, having said why.
static rcp<TextureView> viewOf(
    Context& ctx,
    Texture* texture,
    TextureViewDimension dimension,
    uint32_t baseLayer = 0,
    uint32_t layerCount = 0)
{
  TextureViewDesc vd{};
  vd.texture = texture;
  vd.dimension = dimension;
  vd.baseLayer = baseLayer;
  vd.layerCount = layerCount;
  ctx.clearLastError();
  rcp<TextureView> view = ctx.makeTextureView(vd);
  INFO("makeTextureView: " << ctx.lastError());
  CHECK(ctx.lastError().empty() == (view != nullptr));
  return view;
}

TEST_CASE("zero view counts span the rest of the texture", "[ore]")
{
  DeferredOreContext ctx(nullptr);
  auto tex = makeTex(ctx, TextureType::array2D, 3);

  TextureViewDesc vd{};
  vd.texture = tex.get();
  vd.dimension = TextureViewDimension::array2D;
  vd.baseMipLevel = 1;
  vd.mipCount = 0;
  vd.baseLayer = 1;
  vd.layerCount = 0;
  auto view = ctx.makeTextureView(vd);
  REQUIRE(view != nullptr);
  CHECK(view->mipCount() == 3);
  CHECK(view->layerCount() == 2);
}

TEST_CASE("view ranges past the texture are rejected with a message", "[ore]")
{
  DeferredOreContext ctx(nullptr);
  auto tex = makeTex(ctx, TextureType::array2D, 3);

  TextureViewDesc vd{};
  vd.texture = tex.get();
  vd.dimension = TextureViewDimension::array2D;

  SECTION("base level") { vd.baseMipLevel = 4; }
  SECTION("mip count")
  {
    vd.baseMipLevel = 2;
    vd.mipCount = 3;
  }
  SECTION("base layer") { vd.baseLayer = 3; }
  SECTION("layer count")
  {
    vd.baseLayer = 1;
    vd.layerCount = 3;
  }
  ctx.clearLastError();
  CHECK(ctx.makeTextureView(vd) == nullptr);
  CHECK_FALSE(ctx.lastError().empty());
}

TEST_CASE("view layers follow the texture type", "[ore]")
{
  DeferredOreContext ctx(nullptr);

  SECTION("a cube spans six faces whatever the desc depth says")
  {
    auto tex = makeTex(ctx, TextureType::cube, 1);
    TextureViewDesc vd{};
    vd.texture = tex.get();
    vd.dimension = TextureViewDimension::cube;
    vd.layerCount = 6;
    CHECK(ctx.makeTextureView(vd) != nullptr);
    vd.layerCount = 0;
    auto whole = ctx.makeTextureView(vd);
    REQUIRE(whole != nullptr);
    CHECK(whole->layerCount() == 6);
  }
  SECTION("a 3D texture spans one layer, not its depth")
  {
    auto tex = makeTex(ctx, TextureType::texture3D, 8);
    TextureViewDesc vd{};
    vd.texture = tex.get();
    vd.dimension = TextureViewDimension::texture3D;
    vd.layerCount = 0;
    auto whole = ctx.makeTextureView(vd);
    REQUIRE(whole != nullptr);
    CHECK(whole->layerCount() == 1);
    vd.layerCount = 8;
    CHECK(ctx.makeTextureView(vd) == nullptr);
  }
}

TEST_CASE("a view's dimension has to suit its texture", "[ore]")
{
  using Dimension = TextureViewDimension;
  DeferredOreContext ctx(nullptr);
  auto plain = makeTex(ctx, TextureType::texture2D, 1);
  auto array = makeTex(ctx, TextureType::array2D, 6);
  auto cube = makeTex(ctx, TextureType::cube, 1);
  auto volume = makeTex(ctx, TextureType::texture3D, 8);
  auto multisampled = makeTex(ctx, TextureType::texture2D, 1, 4);
  REQUIRE(multisampled != nullptr);

  // A 3D texture takes a 3d view, and nothing else does.
  CHECK(viewOf(ctx, volume.get(), Dimension::texture3D) != nullptr);
  CHECK(viewOf(ctx, volume.get(), Dimension::texture2D) == nullptr);
  CHECK(viewOf(ctx, volume.get(), Dimension::array2D) == nullptr);
  CHECK(viewOf(ctx, plain.get(), Dimension::texture3D) == nullptr);
  CHECK(viewOf(ctx, array.get(), Dimension::texture3D) == nullptr);
  CHECK(viewOf(ctx, cube.get(), Dimension::texture3D) == nullptr);

  // One layer of anything flat is a 2d view, and all of it a 2d array one.
  CHECK(viewOf(ctx, plain.get(), Dimension::texture2D) != nullptr);
  CHECK(viewOf(ctx, plain.get(), Dimension::array2D) != nullptr);
  CHECK(viewOf(ctx, array.get(), Dimension::texture2D, 5) != nullptr);
  CHECK(viewOf(ctx, cube.get(), Dimension::texture2D, 5) != nullptr);
  CHECK(viewOf(ctx, cube.get(), Dimension::array2D) != nullptr);

  // Only a cube is made so its faces can be viewed as one, and nothing is
  // viewed as an array of cubes.
  CHECK(viewOf(ctx, cube.get(), Dimension::cube) != nullptr);
  CHECK(viewOf(ctx, array.get(), Dimension::cube) == nullptr);
  CHECK(viewOf(ctx, plain.get(), Dimension::cube) == nullptr);
  CHECK(viewOf(ctx, cube.get(), Dimension::cubeArray) == nullptr);
  CHECK(viewOf(ctx, array.get(), Dimension::cubeArray) == nullptr);

  CHECK(viewOf(ctx, multisampled.get(), Dimension::texture2D) != nullptr);
  CHECK(viewOf(ctx, multisampled.get(), Dimension::array2D) == nullptr);
}

TEST_CASE("a zero layer count follows the view's dimension", "[ore]")
{
  using Dimension = TextureViewDimension;
  DeferredOreContext ctx(nullptr);
  auto array = makeTex(ctx, TextureType::array2D, 3);
  auto cube = makeTex(ctx, TextureType::cube, 1);

  auto one = viewOf(ctx, array.get(), Dimension::texture2D, 1);
  REQUIRE(one != nullptr);
  CHECK(one->baseLayer() == 1);
  CHECK(one->layerCount() == 1);
  auto rest = viewOf(ctx, array.get(), Dimension::array2D, 1);
  REQUIRE(rest != nullptr);
  CHECK(rest->layerCount() == 2);
  auto faces = viewOf(ctx, cube.get(), Dimension::cube);
  REQUIRE(faces != nullptr);
  CHECK(faces->layerCount() == 6);
  // Six faces from the second on run past the cube.
  CHECK(viewOf(ctx, cube.get(), Dimension::cube, 1) == nullptr);
}

TEST_CASE("a view spans only the layers its dimension allows", "[ore]")
{
  using Dimension = TextureViewDimension;
  DeferredOreContext ctx(nullptr);
  auto array = makeTex(ctx, TextureType::array2D, 3);
  auto cube = makeTex(ctx, TextureType::cube, 1);

  CHECK(viewOf(ctx, array.get(), Dimension::texture2D, 0, 2) == nullptr);
  CHECK(
      ctx.lastError().find("a 2d view cannot span 2 layers") !=
      std::string::npos);
  CHECK(viewOf(ctx, array.get(), Dimension::array2D, 0, 2) != nullptr);
  CHECK(viewOf(ctx, cube.get(), Dimension::cube, 0, 3) == nullptr);
  CHECK(viewOf(ctx, cube.get(), Dimension::cube, 0, 6) != nullptr);
}

TEST_CASE("a view takes an aspect its texture's format has", "[ore]")
{
  DeferredOreContext ctx(nullptr);
  auto aspectOf = [&](TextureFormat format, TextureAspect aspect) {
    TextureDesc td{};
    td.width = 16;
    td.height = 16;
    td.format = format;
    rcp<Texture> texture = ctx.makeTexture(td);
    TextureViewDesc vd{};
    vd.texture = texture.get();
    vd.aspect = aspect;
    ctx.clearLastError();
    const bool made = ctx.makeTextureView(vd) != nullptr;
    INFO("makeTextureView: " << ctx.lastError());
    CHECK(ctx.lastError().empty() == made);
    return made;
  };
  using Aspect = TextureAspect;
  CHECK(aspectOf(TextureFormat::rgba8unorm, Aspect::all));
  CHECK_FALSE(aspectOf(TextureFormat::rgba8unorm, Aspect::depthOnly));
  CHECK_FALSE(aspectOf(TextureFormat::rgba8unorm, Aspect::stencilOnly));
  CHECK(aspectOf(TextureFormat::depth32float, Aspect::all));
  CHECK(aspectOf(TextureFormat::depth32float, Aspect::depthOnly));
  CHECK_FALSE(aspectOf(TextureFormat::depth32float, Aspect::stencilOnly));
  CHECK(aspectOf(TextureFormat::depth24plusStencil8, Aspect::depthOnly));
  CHECK(aspectOf(TextureFormat::depth24plusStencil8, Aspect::stencilOnly));
}

TEST_CASE("a texture's shape follows WebGPU's rules", "[ore]")
{
  TextureDesc td{};
  td.width = 8;
  td.height = 4;
  std::string error;
  CHECK(validateTextureDesc(td, &error));
  td.type = TextureType::cube;
  CHECK_FALSE(validateTextureDesc(td, &error));
  CHECK(error.find("square") != std::string::npos);
  td.height = 8;
  CHECK(validateTextureDesc(td, &error));
  td.numMipmaps = 0;
  CHECK_FALSE(validateTextureDesc(td, &error));
  CHECK(error.find("at least one mip level") != std::string::npos);
  // Eight texels halve to one in four levels.
  td.numMipmaps = 4;
  CHECK(validateTextureDesc(td, &error));
  td.numMipmaps = 5;
  CHECK_FALSE(validateTextureDesc(td, &error));
  CHECK(
      error.find("5 mip levels are more than the 4 its size has") !=
      std::string::npos);
  // No side is zero, and an array holds WebGPU's default count at most.
  TextureDesc sized{};
  sized.width = 0;
  sized.height = 4;
  CHECK_FALSE(validateTextureDesc(sized, &error));
  CHECK(error.find("at least one texel") != std::string::npos);
  sized.width = 4;
  sized.depthOrArrayLayers = 0;
  CHECK(validateTextureDesc(sized, &error));
  for (TextureType layered : {TextureType::array2D, TextureType::texture3D})
  {
    sized.type = layered;
    CHECK_FALSE(validateTextureDesc(sized, &error));
    CHECK(error.find("at least one layer or slice") != std::string::npos);
  }
  sized.type = TextureType::array2D;
  sized.depthOrArrayLayers = 256;
  CHECK(validateTextureDesc(sized, &error));
  sized.depthOrArrayLayers = 257;
  CHECK_FALSE(validateTextureDesc(sized, &error));
  CHECK(error.find("257 layers are more than the 256") != std::string::npos);
  // A 3D texture's depth counts, an array's layers do not.
  td.depthOrArrayLayers = 16;
  td.type = TextureType::array2D;
  CHECK_FALSE(validateTextureDesc(td, &error));
  td.type = TextureType::texture3D;
  CHECK(validateTextureDesc(td, &error));
  for (TextureFormat flat :
       {TextureFormat::bc1unorm,
        TextureFormat::etc2rgb8,
        TextureFormat::astc4x4,
        TextureFormat::depth32float,
        TextureFormat::depth24plusStencil8})
  {
    td.format = flat;
    CHECK_FALSE(validateTextureDesc(td, &error));
    CHECK(error.find("neither a compressed nor a depth") != std::string::npos);
  }
  // A compressed texture is whole blocks at its first mip.
  TextureDesc blocks{};
  blocks.width = 12;
  blocks.height = 6;
  blocks.format = TextureFormat::bc1unorm;
  CHECK_FALSE(validateTextureDesc(blocks, &error));
  CHECK(error.find("whole blocks") != std::string::npos);
  blocks.height = 8;
  CHECK(validateTextureDesc(blocks, &error));
  blocks.format = TextureFormat::astc6x6;
  CHECK_FALSE(validateTextureDesc(blocks, &error));
  td.format = TextureFormat::rgba8unorm;
  td.type = TextureType::cube;
  td.depthOrArrayLayers = 1;
  td.numMipmaps = 1;

  // A multisampled texture is 2D, a render target and of one mip level.
  td.sampleCount = 4;
  td.renderTarget = true;
  CHECK_FALSE(validateTextureDesc(td, &error));
  td.type = TextureType::array2D;
  CHECK_FALSE(validateTextureDesc(td, &error));
  td.type = TextureType::texture2D;
  CHECK(validateTextureDesc(td, &error));
  td.renderTarget = false;
  CHECK_FALSE(validateTextureDesc(td, &error));
  CHECK(error.find("renderTarget") != std::string::npos);
  td.renderTarget = true;
  td.numMipmaps = 2;
  CHECK_FALSE(validateTextureDesc(td, &error));
  CHECK(error.find("one mip level") != std::string::npos);
  td.numMipmaps = 1;

  // And of a format WebGPU multisamples.
  for (TextureFormat format :
       {TextureFormat::rgba32float, TextureFormat::rg32float})
  {
    td.format = format;
    CHECK_FALSE(validateTextureDesc(td, &error));
    CHECK(error.find("WebGPU multisamples") != std::string::npos);
    td.sampleCount = 1;
    CHECK(validateTextureDesc(td, &error));
    td.sampleCount = 4;
  }
  td.format = TextureFormat::r32float;
  CHECK(validateTextureDesc(td, &error));

  // A render target has a format WebGPU renders to. 24 texels are whole
  // blocks of every compressed format.
  td.sampleCount = 1;
  td.width = 24;
  td.height = 24;
  for (TextureFormat format :
       {TextureFormat::rgba8snorm,
        TextureFormat::bc1unorm,
        TextureFormat::bc3unorm,
        TextureFormat::bc7unorm,
        TextureFormat::etc2rgb8,
        TextureFormat::etc2rgba8,
        TextureFormat::astc4x4,
        TextureFormat::astc6x6,
        TextureFormat::astc8x8})
  {
    td.format = format;
    td.renderTarget = true;
    CHECK_FALSE(validateTextureDesc(td, &error));
    CHECK(error.find("WebGPU renders to") != std::string::npos);
    td.renderTarget = false;
    CHECK(validateTextureDesc(td, &error));
  }
}
