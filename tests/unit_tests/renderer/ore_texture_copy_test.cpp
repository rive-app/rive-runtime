/*
 * Copyright 2026 Rive
 */

// A texture copy is checked once, to WebGPU's rules, so every backend, the
// recorder and the script lane agree on what a bad copy is. GPU free.

#include "rive/renderer/ore/cmd/ore_command_silver.hpp"
#include "rive/renderer/ore/cmd/ore_deferred_context.hpp"
#include "rive/renderer/ore/cmd/ore_replay.hpp"
#include "rive/renderer/ore/ore_bind_group_layout.hpp"

#include <catch.hpp>

#include <algorithm>
#include <cstring>
#include <vector>

using namespace rive;
using namespace rive::ore;
using namespace rive::ore::cmd;

namespace
{
rcp<Texture> textureOf(
    Context& ctx,
    TextureType type,
    TextureFormat format,
    uint32_t size,
    uint32_t depthOrLayers = 1,
    uint32_t mips = 1,
    uint32_t samples = 1)
{
  TextureDesc td{};
  td.width = size;
  td.height = size;
  td.depthOrArrayLayers = depthOrLayers;
  td.type = type;
  td.format = format;
  td.numMipmaps = mips;
  td.sampleCount = samples;
  td.renderTarget = samples > 1;
  return ctx.makeTexture(td);
}

// Why the copy is refused, empty when it is not.
std::string refusal(
    const TextureCopySide& source,
    const TextureCopySide& destination,
    const TextureCopySize& size)
{
  std::string error;
  const bool valid = validateTextureCopy(source, destination, size, &error);
  CHECK(valid == error.empty());
  return error;
}

bool refusedFor(const std::string& error, const char* reason)
{
  INFO("refusal: " << error);
  return error.find(reason) != std::string::npos;
}
} // namespace

TEST_CASE("a texture copy stays inside both mip levels", "[ore]")
{
  DeferredOreContext ctx(nullptr);
  auto from = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      16,
      1,
      3);
  auto to = textureOf(
      ctx,
      TextureType::array2D,
      TextureFormat::rgba8unorm,
      8,
      4);

  // Mip 1 of the first is the size of the second.
  CHECK(refusal({from.get(), 1}, {to.get(), 0, 0, 0, 3}, {8, 8}).empty());
  CHECK(refusal({from.get(), 0, 8, 8}, {to.get()}, {8, 8}).empty());
  CHECK(refusal({from.get()}, {to.get()}, {0, 0}).empty());

  CHECK(refusedFor(
      refusal({nullptr}, {to.get()}, {1, 1}),
      "the source texture is null"));
  CHECK(refusedFor(
      refusal({from.get(), 3}, {to.get()}, {1, 1}),
      "source mip level 3 exceeds 3 levels"));
  CHECK(refusedFor(
      refusal({from.get(), 2}, {to.get()}, {8, 8}),
      "the source box of 8x8x1 at (0, 0, 0) reaches outside mip level 2"));
  CHECK(refusedFor(
      refusal({from.get()}, {to.get(), 0, 1}, {8, 8}),
      "the destination box"));
  // Four layers hold a box of two from the third on, not from the fourth.
  CHECK(refusal({to.get(), 0, 0, 0, 0}, {to.get(), 0, 0, 0, 2}, {8, 8, 2})
            .empty());
  CHECK(refusedFor(
      refusal({to.get(), 0, 0, 0, 0}, {to.get(), 0, 0, 0, 3}, {8, 8, 2}),
      "the destination box of 8x8x2 at (0, 0, 3) reaches outside"));
  // No sum of an origin and a size wraps around.
  CHECK(refusedFor(
      refusal({from.get(), 0, 1}, {to.get()}, {0xFFFFFFFFu, 1}),
      "reaches outside"));
}

TEST_CASE("a texture copy is between like textures", "[ore]")
{
  DeferredOreContext ctx(nullptr);
  auto color = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8);
  auto other = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::bgra8unorm,
      8);
  auto multisampled = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8,
      1,
      1,
      4);
  auto resolved = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8);

  CHECK(refusedFor(
      refusal({color.get()}, {other.get()}, {8, 8}),
      "differ in format"));
  CHECK(refusedFor(
      refusal({multisampled.get()}, {resolved.get()}, {8, 8}),
      "differ in sample count"));
}

TEST_CASE(
    "depth and multisampled textures are copied a whole level at a time",
    "[ore]")
{
  DeferredOreContext ctx(nullptr);
  auto depth = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::depth32float,
      8,
      1,
      2);
  auto depthTo = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::depth32float,
      8,
      1,
      2);
  auto multisampled = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8,
      1,
      1,
      4);
  auto multisampledTo = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8,
      1,
      1,
      4);

  CHECK(refusal({depth.get()}, {depthTo.get()}, {8, 8}).empty());
  CHECK(refusal({depth.get(), 1}, {depthTo.get(), 1}, {4, 4}).empty());
  CHECK(refusedFor(
      refusal({depth.get()}, {depthTo.get()}, {4, 4}),
      "a whole mip level at a time"));
  CHECK(refusedFor(
      refusal({depth.get(), 0, 4, 4}, {depthTo.get(), 1}, {4, 4}),
      "a whole mip level at a time"));
  CHECK(refusal({multisampled.get()}, {multisampledTo.get()}, {8, 8}).empty());
  CHECK(refusedFor(
      refusal({multisampled.get()}, {multisampledTo.get()}, {4, 8}),
      "a whole mip level at a time"));
}

TEST_CASE("a compressed texture is copied in whole blocks", "[ore]")
{
  DeferredOreContext ctx(nullptr);
  // A level of 6 texels still holds two blocks of four.
  auto from = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::bc1unorm,
      12,
      1,
      2);
  auto to = textureOf(ctx, TextureType::texture2D, TextureFormat::bc1unorm, 16);
  auto wide = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::astc6x6,
      12);
  auto wideTo = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::astc6x6,
      12);

  CHECK(refusal({from.get(), 1}, {to.get(), 0, 4, 8}, {8, 8}).empty());
  CHECK(refusedFor(
      refusal({from.get(), 1}, {to.get()}, {5, 5}),
      "whole 4x4 blocks"));
  CHECK(refusedFor(
      refusal({from.get()}, {to.get(), 0, 2}, {4, 4}),
      "whole 4x4 blocks"));
  CHECK(refusal({wide.get()}, {wideTo.get(), 0, 6}, {6, 12}).empty());
  CHECK(refusedFor(
      refusal({wide.get(), 0, 4}, {wideTo.get()}, {6, 6}),
      "whole 6x6 blocks"));
}

TEST_CASE(
    "blocks past one level's edge meet whole ones only where allowed",
    "[ore]")
{
  ReplayCaps caps;
  caps.featuresKnown = true;
  caps.features.textureCopy = true;
  caps.features.bc = true;
  for (bool allowed : {false, true})
  {
    INFO("textureCopyPastLevelEdge " << allowed);
    caps.features.textureCopyPastLevelEdge = allowed;
    DeferredOreContext ctx(caps);
    // Mip 1 has 6 texels, so its second block reaches past them.
    auto narrow = textureOf(
        ctx,
        TextureType::texture2D,
        TextureFormat::bc1unorm,
        12,
        1,
        2);
    auto alike = textureOf(
        ctx,
        TextureType::texture2D,
        TextureFormat::bc1unorm,
        12,
        1,
        2);
    auto whole = textureOf(
        ctx,
        TextureType::texture2D,
        TextureFormat::bc1unorm,
        16);
    REQUIRE(narrow != nullptr);
    REQUIRE(alike != nullptr);
    REQUIRE(whole != nullptr);
    auto copies = [&](const TextureCopySide& from,
                      const TextureCopySide& to,
                      const TextureCopySize& size) {
      std::string error;
      const bool copied = ctx.copyTextureToTexture(from, to, size, &error);
      CHECK(copied == error.empty());
      CHECK(copied != refusedFor(error, "past a mip level's edge"));
      return copied;
    };

    // Both levels end alike, or neither block reaches an edge.
    CHECK(copies({narrow.get(), 1}, {alike.get(), 1}, {8, 8}));
    CHECK(copies({whole.get()}, {narrow.get(), 1}, {4, 4}));
    // Out of the overhanging blocks, into them, and into the last alone.
    CHECK(copies({narrow.get(), 1}, {whole.get(), 0, 4, 8}, {8, 8}) == allowed);
    CHECK(copies({whole.get()}, {narrow.get(), 1}, {8, 8}) == allowed);
    CHECK(copies({whole.get()}, {narrow.get(), 1, 4, 4}, {4, 4}) == allowed);
    // No texels, whatever the other side of the box says.
    CHECK(copies({whole.get()}, {narrow.get(), 1, 8, 8}, {0, 0}));
    CHECK(copies({whole.get(), 0, 16, 0}, {narrow.get(), 1}, {0, 8}));
  }
}

TEST_CASE("a copy within one texture keeps its two boxes apart", "[ore]")
{
  DeferredOreContext ctx(nullptr);
  auto array = textureOf(
      ctx,
      TextureType::array2D,
      TextureFormat::rgba8unorm,
      8,
      4,
      2);
  auto cube = textureOf(ctx, TextureType::cube, TextureFormat::rgba8unorm, 8);
  auto volume = textureOf(
      ctx,
      TextureType::texture3D,
      TextureFormat::rgba8unorm,
      8,
      8,
      2);

  // Another level, or layers that do not meet.
  CHECK(refusal({array.get(), 0}, {array.get(), 1}, {4, 4, 4}).empty());
  CHECK(refusal({array.get(), 0, 0, 0, 0}, {array.get(), 0, 0, 0, 2}, {8, 8, 2})
            .empty());
  CHECK(refusal({cube.get(), 0, 0, 0, 5}, {cube.get(), 0, 0, 0, 0}, {8, 8})
            .empty());
  CHECK(refusedFor(
      refusal({array.get(), 0, 0, 0, 0}, {array.get(), 0, 0, 0, 1}, {4, 4, 2}),
      "overlap in mip level 0 of one texture"));
  // Apart in x and y is not apart: WebGPU looks at layers alone.
  CHECK(refusedFor(
      refusal({array.get()}, {array.get(), 0, 4, 4}, {4, 4}),
      "overlap in mip level 0"));

  // A 3D texture's slices are one subresource, so only another level is.
  CHECK(refusal({volume.get(), 0}, {volume.get(), 1}, {4, 4, 4}).empty());
  CHECK(refusedFor(
      refusal(
          {volume.get(), 0, 0, 0, 0},
          {volume.get(), 0, 0, 0, 4},
          {8, 8, 4}),
      "overlap in mip level 0"));
  // Its depth halves with the level, where an array's layers do not.
  CHECK(refusedFor(
      refusal({volume.get(), 1}, {volume.get(), 0}, {4, 4, 8}),
      "the source box"));
}

TEST_CASE("a zero in a copy's size is the rest of the source level", "[ore]")
{
  DeferredOreContext ctx(nullptr);
  auto array = textureOf(
      ctx,
      TextureType::array2D,
      TextureFormat::rgba8unorm,
      8,
      4,
      2);
  auto volume = textureOf(
      ctx,
      TextureType::texture3D,
      TextureFormat::rgba8unorm,
      8,
      8,
      2);
  auto blocks = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::bc1unorm,
      12,
      1,
      2);

  // From (1, 2) in layer 1 of a 4 by 4 level of four layers.
  TextureCopySize size{};
  size.depthOrArrayLayers = 0;
  fillTextureCopySize({array.get(), 1, 1, 2, 1}, &size);
  CHECK(size.width == 3);
  CHECK(size.height == 2);
  CHECK(size.depthOrArrayLayers == 3);
  // A volume's depth halves with the level.
  size = {0, 0, 0};
  fillTextureCopySize({volume.get(), 1, 0, 0, 1}, &size);
  CHECK(size.depthOrArrayLayers == 3);
  // A compressed level's last block counts whole.
  size = {0, 0, 0};
  fillTextureCopySize({blocks.get(), 1}, &size);
  CHECK(size.width == 8);
  // What is given stays, and an origin past the level leaves the zero.
  size = {2, 0, 1};
  fillTextureCopySize({array.get(), 0, 9}, &size);
  CHECK(size.width == 2);
  CHECK(size.height == 8);
  CHECK(size.depthOrArrayLayers == 1);
  size = {0, 0, 0};
  fillTextureCopySize({array.get(), 0, 9}, &size);
  CHECK(size.width == 0);
}

// The opcodes a recorder holds, in stream order.
static std::vector<CommandType> commandsOf(const OreCommandBuffer& stream)
{
  std::vector<CommandType> commands;
  const auto& bytes = stream.commandBytes();
  for (size_t at = 0; at < bytes.size();)
  {
    CommandType type;
    memcpy(&type, bytes.data() + at, sizeof(type));
    commands.push_back(type);
    at += sizeof(type) + orePayloadSizeOf(type);
  }
  return commands;
}

TEST_CASE(
    "a copy is recorded ahead of an open pass that uses neither texture",
    "[ore]")
{
  DeferredOreContext ctx(nullptr);
  TextureDesc targetDesc{};
  targetDesc.width = 8;
  targetDesc.height = 8;
  targetDesc.renderTarget = true;
  rcp<Texture> target = ctx.makeTexture(targetDesc);
  TextureViewDesc viewDesc{};
  viewDesc.texture = target.get();
  rcp<TextureView> view = ctx.makeTextureView(viewDesc);
  REQUIRE(view != nullptr);
  auto from = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8);
  auto to = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8);

  auto other = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8);
  BufferDesc uniformDesc{};
  uniformDesc.usage = BufferUsage::uniform;
  uniformDesc.size = 16;
  rcp<Buffer> uniform = ctx.makeBuffer(uniformDesc);
  REQUIRE(uniform != nullptr);

  // Another script's pass, as far as the copy below goes.
  RenderPassDesc passDesc{};
  passDesc.colorAttachments[0].view = view.get();
  passDesc.colorCount = 1;
  auto pass = ctx.beginRenderPass(passDesc);
  REQUIRE(pass != nullptr);

  const uint8_t texels[4 * 4] = {};
  TextureDataDesc data{};
  data.data = texels;
  data.dataSize = sizeof(texels);
  data.width = 2;
  data.height = 2;
  // What the pass's own draws depend on stays where it was written.
  uniform->update(texels, sizeof(texels), 0);
  REQUIRE(from->upload(data));
  std::string error;
  CHECK(ctx.copyTextureToTexture({from.get()}, {to.get()}, {8, 8}, &error));
  CHECK(error.empty());
  // An upload leaves the pass too, in call order, whatever its texture.
  REQUIRE(from->upload(data));
  REQUIRE(other->upload(data));
  // One of what the pass draws to would run ahead of the pass.
  CHECK_FALSE(
      ctx.copyTextureToTexture({target.get()}, {to.get()}, {8, 8}, &error));
  CHECK(error.find("while a pass that uses it is open") != std::string::npos);
  CHECK_FALSE(
      ctx.copyTextureToTexture({from.get()}, {target.get()}, {8, 8}, &error));
  pass->finish();

  const std::vector<CommandType> commands = commandsOf(ctx.stream());
  std::vector<size_t> uploads;
  size_t copy = 0, begin = 0, update = 0;
  for (size_t at = 0; at < commands.size(); ++at)
  {
    if (commands[at] == CommandType::textureUpload)
      uploads.push_back(at);
    else if (commands[at] == CommandType::copyTexture)
      copy = at;
    else if (commands[at] == CommandType::beginRenderPass)
      begin = at;
    else if (commands[at] == CommandType::bufferUpdate)
      update = at;
  }
  REQUIRE(uploads.size() == 3);
  CHECK(uploads[0] < copy);
  CHECK(copy < uploads[1]);
  CHECK(uploads[1] < uploads[2]);
  CHECK(uploads[2] < begin);
  CHECK(begin < update);
  CHECK(
      std::count(commands.begin(), commands.end(), CommandType::copyTexture) ==
      1);
}

// What a recorder made, in stream order: replay takes a fresh id only next
// after the last.
static std::vector<ResourceHandle> mintedBy(const OreCommandBuffer& stream)
{
  std::vector<ResourceHandle> ids;
  const auto& bytes = stream.commandBytes();
  for (size_t at = 0; at < bytes.size();)
  {
    CommandType type;
    memcpy(&type, bytes.data() + at, sizeof(type));
    if (mintsResource(type))
    {
      ResourceHandle id;
      memcpy(&id, bytes.data() + at + sizeof(type), sizeof(id));
      ids.push_back(id);
    }
    at += sizeof(type) + orePayloadSizeOf(type);
  }
  return ids;
}

TEST_CASE(
    "a copy of textures made inside an open pass keeps makes in mint order",
    "[ore]")
{
  DeferredOreContext ctx(nullptr);
  TextureDesc targetDesc{};
  targetDesc.width = 8;
  targetDesc.height = 8;
  targetDesc.renderTarget = true;
  rcp<Texture> target = ctx.makeTexture(targetDesc);
  TextureViewDesc viewDesc{};
  viewDesc.texture = target.get();
  rcp<TextureView> view = ctx.makeTextureView(viewDesc);
  RenderPassDesc passDesc{};
  passDesc.colorAttachments[0].view = view.get();
  passDesc.colorCount = 1;
  auto pass = ctx.beginRenderPass(passDesc);
  REQUIRE(pass != nullptr);

  // A script's first draw inside its host's pass: a buffer, a texture, a
  // sampler, then the texture it copies into.
  BufferDesc uniformDesc{};
  uniformDesc.usage = BufferUsage::uniform;
  uniformDesc.size = 16;
  rcp<Buffer> uniform = ctx.makeBuffer(uniformDesc);
  auto from = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8);
  rcp<Sampler> sampler = ctx.makeSampler(SamplerDesc{});
  auto to = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8);
  // Made after both: it has no need to leave the pass.
  rcp<Sampler> later = ctx.makeSampler(SamplerDesc{});
  const uint8_t bytes[16] = {};
  uniform->update(bytes, sizeof(bytes), 0);
  // An upload leaves the pass with the make of its texture.
  TextureDataDesc data{};
  data.data = bytes;
  data.dataSize = sizeof(bytes);
  data.width = 2;
  data.height = 2;
  REQUIRE(from->upload(data));
  const std::vector<ResourceHandle> uploaded = mintedBy(ctx.stream());
  CHECK(std::is_sorted(uploaded.begin(), uploaded.end()));
  std::string error;
  CHECK(ctx.copyTextureToTexture({from.get()}, {to.get()}, {8, 8}, &error));
  CHECK(error.empty());
  pass->finish();

  const std::vector<ResourceHandle> ids = mintedBy(ctx.stream());
  REQUIRE(ids.size() == 7);
  CHECK(std::is_sorted(ids.begin(), ids.end()));

  const std::vector<CommandType> commands = commandsOf(ctx.stream());
  auto indexOf = [&](CommandType type) {
    return std::find(commands.begin(), commands.end(), type) - commands.begin();
  };
  const auto begin = indexOf(CommandType::beginRenderPass);
  // The copy and the makes it needed went ahead; the update and the make
  // after them stayed.
  CHECK(
      indexOf(CommandType::textureUpload) < indexOf(CommandType::copyTexture));
  CHECK(indexOf(CommandType::copyTexture) < begin);
  CHECK(indexOf(CommandType::makeBuffer) < begin);
  CHECK(indexOf(CommandType::bufferUpdate) > begin);
  CHECK(
      std::find(
          commands.begin() + begin,
          commands.end(),
          CommandType::makeSampler) != commands.end());
}

TEST_CASE("an upload is refused where WebGPU writes no texels", "[ore]")
{
  DeferredOreContext ctx(nullptr);
  const std::vector<uint8_t> texels(8 * 8 * 8);
  TextureDataDesc data{};
  data.data = texels.data();
  data.dataSize = uint32_t(texels.size());

  std::string error;
  auto multisampled = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8,
      1,
      1,
      4);
  REQUIRE(multisampled != nullptr);
  CHECK_FALSE(multisampled->upload(data, &error));
  CHECK(error == "upload: a multisampled texture takes no upload");

  for (TextureFormat format :
       {TextureFormat::depth24plusStencil8,
        TextureFormat::depth32float,
        TextureFormat::depth32floatStencil8})
  {
    auto depth = textureOf(ctx, TextureType::texture2D, format, 8);
    REQUIRE(depth != nullptr);
    CHECK_FALSE(depth->upload(data, &error));
    CHECK(
        error == "upload: of the depth and stencil formats only depth16unorm "
                 "takes an upload");
  }
  auto depth16 = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::depth16unorm,
      8);
  REQUIRE(depth16 != nullptr);
  TextureDataDesc depthData = data;
  depthData.bytesPerRow = 16;
  depthData.rowsPerImage = 8;
  error.clear();
  CHECK(depth16->upload(depthData, &error));
  CHECK(error.empty());
  depthData.width = 4;
  CHECK_FALSE(depth16->upload(depthData, &error));
  CHECK(error == "upload: a depth texture takes a whole mip");
  depthData.width = 8;
  depthData.height = 4;
  CHECK_FALSE(depth16->upload(depthData, &error));
  CHECK(error == "upload: a depth texture takes a whole mip");

  auto color = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8);
  CHECK(color->upload(data, &error));
}

TEST_CASE("a compressed upload is laid out in rows of blocks", "[ore]")
{
  DeferredOreContext ctx(nullptr);
  // Mip 1 is 6 texels, which still holds two blocks of four.
  auto blocks = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::bc1unorm,
      12,
      1,
      2);
  auto wide = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::astc6x6,
      12);
  REQUIRE(blocks != nullptr);
  REQUIRE(wide != nullptr);
  const std::vector<uint8_t> bytes(256);
  struct Upload
  {
    uint32_t dataSize, mip, x, y, width, height, bytesPerRow, rowsPerImage;
    const char* refusal;
  };
  auto refusedOrMade = [&](ore::Texture* texture, const Upload& upload) {
    TextureDataDesc data{};
    data.data = bytes.data();
    data.dataSize = upload.dataSize;
    data.mipLevel = upload.mip;
    data.x = upload.x;
    data.y = upload.y;
    data.width = upload.width;
    data.height = upload.height;
    data.bytesPerRow = upload.bytesPerRow;
    data.rowsPerImage = upload.rowsPerImage;
    std::string error;
    const bool made = texture->upload(data, &error);
    INFO("upload: " << error);
    CHECK(made == error.empty());
    return made ? upload.refusal == nullptr
                : upload.refusal != nullptr &&
                      error.find(upload.refusal) != std::string::npos;
  };
  const Upload kBc1[] = {
      // One block, its row eight bytes and its image one row.
      {8, 0, 4, 8, 4, 4, 8, 1, nullptr},
      // Nine blocks, packed where nothing says otherwise.
      {72, 0, 0, 0, 0, 0, 0, 0, nullptr},
      {71, 0, 0, 0, 0, 0, 0, 0, "the region needs 72"},
      // The level of 6 texels is two blocks a side.
      {32, 1, 0, 0, 0, 0, 0, 0, nullptr},
      {32, 1, 0, 0, 8, 8, 0, 0, nullptr},
      {8, 1, 4, 4, 4, 4, 0, 0, nullptr},
      {32, 1, 0, 0, 6, 6, 0, 0, "whole 4x4 blocks"},
      {8, 0, 2, 0, 4, 4, 0, 0, "whole 4x4 blocks"},
      {8, 1, 8, 0, 4, 4, 0, 0, "outside mip 1"},
      // Two rows of two blocks, a third block's bytes after each.
      {48, 0, 0, 0, 8, 8, 24, 0, nullptr},
      {96, 0, 0, 0, 8, 8, 24, 4, nullptr},
      {47, 0, 0, 0, 8, 8, 24, 0, "the region needs 48"},
      {48, 0, 0, 0, 8, 8, 12, 0, "multiple of 8 bytes that covers 2 blocks"},
      {48, 0, 0, 0, 8, 8, 20, 0, "multiple of 8 bytes that covers 2 blocks"},
      {48, 0, 0, 0, 8, 8, 16, 1, "less than the region's 2 rows of blocks"},
  };
  for (const Upload& upload : kBc1)
  {
    INFO(
        "bc1 " << upload.width << "x" << upload.height << " at " << upload.x
               << "," << upload.y << " of mip " << upload.mip << ", "
               << upload.dataSize << " bytes, rows " << upload.bytesPerRow
               << " apart, images of " << upload.rowsPerImage);
    CHECK(refusedOrMade(blocks.get(), upload));
  }
  CHECK(refusedOrMade(wide.get(), {32, 0, 6, 0, 6, 12, 0, 0, nullptr}));
  CHECK(refusedOrMade(wide.get(), {32, 0, 6, 0, 6, 12, 16, 2, nullptr}));
  CHECK(
      refusedOrMade(wide.get(), {32, 0, 0, 0, 4, 4, 0, 0, "whole 6x6 blocks"}));
  CHECK(refusedOrMade(
      wide.get(),
      {32,
       0,
       0,
       0,
       12,
       6,
       16,
       0,
       "multiple of 16 bytes that covers 2 blocks"}));
}

TEST_CASE("a frame held for a build holds its copies with its passes", "[ore]")
{
  DeferredOreContext rec(nullptr);
  TextureDesc targetDesc{};
  targetDesc.width = 8;
  targetDesc.height = 8;
  targetDesc.renderTarget = true;
  rcp<Texture> from = rec.makeTexture(targetDesc);
  TextureViewDesc viewDesc{};
  viewDesc.texture = from.get();
  rcp<TextureView> view = rec.makeTextureView(viewDesc);
  auto to = textureOf(
      rec,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8);
  RenderPassDesc passDesc{};
  passDesc.colorAttachments[0].view = view.get();
  passDesc.colorCount = 1;
  rec.beginRenderPass(passDesc)->finish();
  REQUIRE(rec.copyTextureToTexture({from.get()}, {to.get()}, {8, 8}));

  auto replayed = [&](bool holdPasses) {
    DeferredOreContext into(nullptr);
    OreResident table;
    replayOreStream(into, rec.stream(), table, nullptr, {}, {}, holdPasses);
    return commandsOf(into.stream());
  };
  const std::vector<CommandType> held = replayed(true);
  auto count = [](const std::vector<CommandType>& commands, CommandType type) {
    return std::count(commands.begin(), commands.end(), type);
  };
  CHECK(count(held, CommandType::beginRenderPass) == 0);
  CHECK(count(held, CommandType::copyTexture) == 0);
  CHECK(count(held, CommandType::makeTexture) == 2);

  const std::vector<CommandType> drawn = replayed(false);
  auto indexOf = [&](CommandType type) {
    return std::find(drawn.begin(), drawn.end(), type) - drawn.begin();
  };
  REQUIRE(count(drawn, CommandType::copyTexture) == 1);
  CHECK(
      indexOf(CommandType::beginRenderPass) <
      indexOf(CommandType::copyTexture));
}

TEST_CASE("the makes and the wrap are the commands that claim an id", "[ore]")
{
  for (CommandType type :
       {CommandType::makeBuffer,
        CommandType::makeTexture,
        CommandType::makeSampler,
        CommandType::makeShaderModule,
        CommandType::makeBindGroupLayout,
        CommandType::makeTextureView,
        CommandType::makePipeline,
        CommandType::makeBindGroup,
        CommandType::makeComputePipeline,
        CommandType::wrapCanvasView})
  {
    CHECK(mintsResource(type));
  }
  for (CommandType type :
       {CommandType::bufferUpdate,
        CommandType::textureUpload,
        CommandType::destroyResource,
        CommandType::copyTexture,
        CommandType::copyTextureToBuffer,
        CommandType::beginRenderPass,
        CommandType::beginComputePass,
        CommandType::draw,
        CommandType::finish})
  {
    CHECK_FALSE(mintsResource(type));
  }
}

TEST_CASE("a recorded copy compares in its portable form", "[ore][cmd]")
{
  auto silverOf = [](uint32_t destinationLayer) {
    OreCommandBuffer stream;
    CopyTextureCmd copy{};
    copy.source = 1;
    copy.destination = 2;
    copy.sourceMip = 1;
    copy.destinationOrigin[2] = destinationLayer;
    copy.size[0] = 4;
    copy.size[1] = 4;
    copy.size[2] = 1;
    stream.append(CommandType::copyTexture, copy);
    std::vector<uint8_t> silver;
    serializeSilver(stream, silver);
    return silver;
  };
  CHECK(silverMatch(silverOf(3), silverOf(3)));
  CHECK(!silverMatch(silverOf(3), silverOf(4)));
}

namespace
{
// A recorder for a device that reads buffers and textures back.
struct ReadingBack
{
  DeferredOreContext ctx{nullptr};

  ReadingBack(bool textures = true)
  {
    ReplayCaps caps = ctx.caps();
    caps.featuresKnown = true;
    caps.features.storageBuffers = true;
    caps.features.bufferReadback = true;
    caps.features.textureReadback = textures;
    ctx.bindCaps(caps);
  }

  rcp<Buffer> buffer(uint32_t size, BufferUsage usage = BufferUsage::readback)
  {
    BufferDesc desc{};
    desc.usage = usage;
    desc.size = size;
    rcp<Buffer> made = ctx.makeBuffer(desc);
    INFO("makeBuffer: " << ctx.lastError());
    REQUIRE(made != nullptr);
    return made;
  }

  // Why the copy is refused, empty when it is recorded.
  std::string copy(
      const TextureCopySide& source,
      const TextureCopySize& size,
      Buffer* destination,
      const TextureBufferLayout& layout = {})
  {
    std::string error;
    const bool copied = ctx.copyTextureToBuffer(
        source,
        size,
        destination,
        layout,
        &error);
    CHECK(copied == error.empty());
    return error;
  }
};
} // namespace

TEST_CASE("a texture's texels land in a buffer as WebGPU lays them", "[ore]")
{
  ReadingBack scene;
  Context& ctx = scene.ctx;
  auto stack = textureOf(
      ctx,
      TextureType::array2D,
      TextureFormat::rgba8unorm,
      16,
      2);
  auto wide = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      128);
  // Two layers of 16 rows, the last one ending at its texels.
  const uint32_t kTight = 256 * 16 + 256 * 15 + 64;
  rcp<Buffer> tight = scene.buffer(kTight);
  rcp<Buffer> roomy = scene.buffer(kTight + 8);
  rcp<Buffer> row = scene.buffer(64);

  CHECK(scene.copy({stack.get()}, {16, 1, 1}, row.get()).empty());
  CHECK(scene.copy({stack.get()}, {16, 16, 1}, tight.get(), {0, 256}).empty());
  CHECK(scene.copy({stack.get()}, {16, 16, 2}, tight.get(), {0, 256, 16})
            .empty());
  CHECK(scene.copy({stack.get()}, {16, 16, 2}, roomy.get(), {8, 256, 16})
            .empty());
  CHECK(refusedFor(
      scene.copy({stack.get()}, {16, 16, 2}, tight.get(), {4, 256, 16}),
      "past the buffer's"));
  CHECK(refusedFor(
      scene.copy({stack.get()}, {16, 16, 2}, tight.get(), {0, 256, 17}),
      "past the buffer's"));
  CHECK(refusedFor(
      scene.copy({stack.get()}, {16, 1, 1}, row.get(), {68}),
      "past the buffer's"));

  CHECK(refusedFor(
      scene.copy({stack.get()}, {16, 2, 1}, tight.get()),
      "bytesPerRow must be given"));
  CHECK(refusedFor(
      scene.copy({stack.get()}, {16, 1, 2}, tight.get(), {0, 0, 1}),
      "bytesPerRow must be given"));
  // A sum that wraps 64 bits fits no buffer.
  auto deep = textureOf(
      ctx,
      TextureType::array2D,
      TextureFormat::rgba8unorm,
      16,
      5);
  CHECK(refusedFor(
      scene.copy(
          {deep.get()},
          {4, 1, 5},
          row.get(),
          {0, 0x80000000u, 0x80000000u}),
      "too many bytes for 5 layers"));
  CHECK(refusedFor(
      scene.copy(
          {deep.get()},
          {4, 1, 3},
          tight.get(),
          {0, 0x80008000u, 0xFFFF0001u}),
      "too many bytes for 3 layers"));
  // WebGPU counts the rows of a box no texel wide.
  CHECK(refusedFor(
      scene.copy({stack.get(), 0, 16}, {0, 8, 1}, row.get(), {0, 256}),
      "past the buffer's"));
  CHECK(refusedFor(
      scene.copy({stack.get()}, {16, 16, 1}, tight.get(), {0, 64}),
      "multiple of 256"));
  CHECK(refusedFor(
      scene.copy({stack.get()}, {16, 16, 2}, tight.get(), {0, 256}),
      "rowsPerImage must be given"));
  CHECK(refusedFor(
      scene.copy({stack.get()}, {16, 16, 2}, tight.get(), {0, 256, 8}),
      "more than the rowsPerImage"));
  CHECK(refusedFor(
      scene.copy({wide.get()}, {128, 2, 1}, tight.get(), {0, 256}),
      "more than the bytesPerRow"));
  CHECK(refusedFor(
      scene.copy({stack.get()}, {4, 1, 1}, row.get(), {2}),
      "not a multiple of the format's 4 bytes"));
  CHECK(refusedFor(
      scene.copy({stack.get(), 0, 8}, {16, 1, 1}, row.get()),
      "reaches outside mip level"));
  CHECK(refusedFor(
      scene.copy({stack.get()}, {16, 1, 1}, nullptr),
      "the buffer is null"));
  rcp<Buffer> storage = scene.buffer(64, BufferUsage::storage);
  CHECK(refusedFor(
      scene.copy({stack.get()}, {16, 1, 1}, storage.get()),
      "only a readback buffer"));

  auto blocks = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::bc7unorm,
      16);
  CHECK(refusedFor(
      scene.copy({blocks.get()}, {4, 4, 1}, row.get()),
      "a compressed texture is not copied to a buffer"));
  auto depth = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::depth32float,
      16);
  CHECK(refusedFor(
      scene.copy({depth.get()}, {16, 1, 1}, row.get()),
      "a depth or stencil texture is not copied to a buffer"));
  auto samples = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      16,
      1,
      1,
      4);
  CHECK(refusedFor(
      scene.copy({samples.get()}, {16, 1, 1}, row.get()),
      "a multisampled texture is not copied to a buffer"));

  // An empty box is recorded as nothing.
  const auto copies = [&] {
    const std::vector<CommandType> commands = commandsOf(scene.ctx.stream());
    return std::count(
        commands.begin(),
        commands.end(),
        CommandType::copyTextureToBuffer);
  };
  const auto before = copies();
  CHECK(before == 4);
  CHECK(scene.copy({stack.get()}, {0, 1, 1}, row.get()).empty());
  CHECK(copies() == before);

  // What a read asked for is what arrives.
  std::string error;
  REQUIRE(ctx.readBuffer(row.get(), 0, 64, make_rcp<BufferRead>(), &error));
  CHECK(refusedFor(
      scene.copy({stack.get()}, {16, 1, 1}, row.get()),
      "the destination's read has not settled"));
}

TEST_CASE(
    "no texture is copied to a buffer where the device reads none back",
    "[ore]")
{
  // A device not yet known records the copy, for replay to decide.
  DeferredOreContext unknown(nullptr);
  auto early = textureOf(
      unknown,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8);
  BufferDesc backDesc{};
  backDesc.usage = BufferUsage::readback;
  backDesc.size = 32;
  rcp<Buffer> back = unknown.makeBuffer(backDesc);
  REQUIRE(back != nullptr);
  std::string error;
  CHECK(unknown.copyTextureToBuffer(
      {early.get()},
      {8, 1, 1},
      back.get(),
      {},
      &error));
  CHECK(error.empty());

  ReadingBack scene(false);
  auto from = textureOf(
      scene.ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8);
  rcp<Buffer> row = scene.buffer(32);
  CHECK(refusedFor(
      scene.copy({from.get()}, {8, 1, 1}, row.get()),
      "does not copy textures to buffers"));
}

TEST_CASE(
    "a copy to a buffer is recorded ahead of an open pass that leaves its "
    "texture be",
    "[ore]")
{
  ReadingBack scene;
  Context& ctx = scene.ctx;
  TextureDesc targetDesc{};
  targetDesc.width = 8;
  targetDesc.height = 8;
  targetDesc.renderTarget = true;
  rcp<Texture> target = ctx.makeTexture(targetDesc);
  TextureViewDesc viewDesc{};
  viewDesc.texture = target.get();
  rcp<TextureView> view = ctx.makeTextureView(viewDesc);
  REQUIRE(view != nullptr);
  auto from = textureOf(
      ctx,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8);
  rcp<Buffer> row = scene.buffer(32);

  RenderPassDesc passDesc{};
  passDesc.colorAttachments[0].view = view.get();
  passDesc.colorCount = 1;
  auto pass = ctx.beginRenderPass(passDesc);
  REQUIRE(pass != nullptr);

  const uint8_t texels[4 * 4] = {};
  TextureDataDesc data{};
  data.data = texels;
  data.dataSize = sizeof(texels);
  data.width = 2;
  data.height = 2;
  REQUIRE(from->upload(data));
  CHECK(scene.copy({from.get()}, {8, 1, 1}, row.get()).empty());
  // An upload after the copy follows it out of the pass.
  REQUIRE(from->upload(data));
  // One of what the pass draws to would run ahead of the pass.
  CHECK(refusedFor(
      scene.copy({target.get()}, {8, 1, 1}, row.get()),
      "while a pass that uses it is open"));
  // A buffer made inside the pass is copied into after its make.
  rcp<Buffer> late = scene.buffer(32);
  CHECK(scene.copy({from.get()}, {8, 1, 1}, late.get()).empty());
  pass->finish();

  const std::vector<CommandType> commands = commandsOf(scene.ctx.stream());
  std::vector<size_t> uploads, copies, makes;
  size_t begin = 0;
  for (size_t at = 0; at < commands.size(); ++at)
  {
    if (commands[at] == CommandType::textureUpload)
      uploads.push_back(at);
    else if (commands[at] == CommandType::copyTextureToBuffer)
      copies.push_back(at);
    else if (commands[at] == CommandType::makeBuffer)
      makes.push_back(at);
    else if (commands[at] == CommandType::beginRenderPass)
      begin = at;
  }
  REQUIRE(uploads.size() == 2);
  REQUIRE(copies.size() == 2);
  REQUIRE(makes.size() == 2);
  CHECK(uploads[0] < copies[0]);
  CHECK(copies[0] < uploads[1]);
  CHECK(makes[1] < copies[1]);
  CHECK(copies[1] < begin);
  CHECK(uploads[1] < begin);
}

TEST_CASE(
    "a recorded copy to a buffer compares in its portable form",
    "[ore][cmd]")
{
  auto silverOf = [](uint32_t rowsPerImage) {
    OreCommandBuffer stream;
    CopyTextureToBufferCmd copy{};
    copy.source = 1;
    copy.destination = 2;
    copy.size[0] = 4;
    copy.size[1] = 4;
    copy.size[2] = 2;
    copy.bytesPerRow = 256;
    copy.rowsPerImage = rowsPerImage;
    stream.append(CommandType::copyTextureToBuffer, copy);
    std::vector<uint8_t> silver;
    serializeSilver(stream, silver);
    return silver;
  };
  CHECK(silverMatch(silverOf(4), silverOf(4)));
  CHECK(!silverMatch(silverOf(4), silverOf(5)));
}

TEST_CASE(
    "a frame held for a build holds its readback with its passes",
    "[ore]")
{
  ReadingBack scene;
  Context& rec = scene.ctx;
  auto from = textureOf(
      rec,
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      8);
  rcp<Buffer> computed = scene.buffer(64, BufferUsage::storage);
  rcp<Buffer> back = scene.buffer(256);
  CHECK(scene.copy({from.get()}, {8, 1, 1}, back.get()).empty());
  std::string error;
  CHECK(rec.copyBufferToBuffer(computed.get(), 0, back.get(), 32, 64, &error));
  CHECK(error.empty());

  for (bool held : {true, false})
  {
    ReadingBack into;
    OreResident table;
    replayOreStream(into.ctx, scene.ctx.stream(), table, nullptr, {}, {}, held);
    const std::vector<CommandType> commands = commandsOf(into.ctx.stream());
    for (CommandType copy :
         {CommandType::copyTextureToBuffer, CommandType::copyBuffer})
    {
      CHECK(
          std::count(commands.begin(), commands.end(), copy) == (held ? 0 : 1));
    }
  }
  // An unclaimed read fails when its recording lets it go.
  CHECK(carriesPassOutput(CommandType::readBuffer));
}
