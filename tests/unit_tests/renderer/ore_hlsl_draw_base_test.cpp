/*
 * Copyright 2026 Rive
 *
 * The rewrite that makes HLSL count vertex_index and instance_index from a
 * draw's first vertex and instance, as every other target does.
 */

#include "ore/ore_hlsl_draw_base.hpp"
#include "rive/renderer/ore/ore_shader_asset_modules.hpp"
#include "ore_compute_shaders.rstb.hpp"

#include <catch.hpp>
#include <string>

using namespace rive;
using namespace rive::ore;

namespace
{
// A vertex entry as SPIRV-Cross writes its last function.
std::string vertexEntry(bool vertex, bool instance)
{
  std::string hlsl = "cbuffer Params : register(b0)\n{\n    float4 tint;\n};\n"
                     "SPIRV_Cross_Output main(SPIRV_Cross_Input stage_input)\n"
                     "{\n";
  if (vertex)
    hlsl += "    gl_VertexIndex = int(stage_input.gl_VertexIndex);\n";
  if (instance)
    hlsl += "    gl_InstanceIndex = int(stage_input.gl_InstanceIndex);\n";
  return hlsl + "    vert_main();\n}\n";
}

// A file's bindings: one uniform buffer, on `slot` of the fragment stage.
BindingMap uniformOn(uint16_t slot)
{
  BindingMap::Entry entry{};
  entry.kind = ResourceKind::UniformBuffer;
  entry.stageMask = BindingMap::kStageFragment;
  entry.backendSlot[1] = slot;
  BindingMap map;
  map.push(entry);
  map.finalize();
  return map;
}

size_t count(const std::string& text, const char* part)
{
  size_t found = 0;
  for (size_t at = text.find(part); at != std::string::npos;
       at = text.find(part, at + 1))
  {
    found++;
  }
  return found;
}
} // namespace

TEST_CASE("hlsl counts its indices from the draw's base", "[ore]")
{
  const BindingMap map = uniformOn(0);
  std::string both = vertexEntry(true, true);
  REQUIRE(addHlslDrawBase(both, map));
  CHECK(
      count(
          both,
          "gl_VertexIndex = int(stage_input.gl_VertexIndex) + "
          "SPIRV_Cross_BaseVertex;") == 1);
  CHECK(
      count(
          both,
          "gl_InstanceIndex = int(stage_input.gl_InstanceIndex) + "
          "SPIRV_Cross_BaseInstance;") == 1);
  CHECK(both.rfind("cbuffer SPIRV_Cross_VertexInfo : register(b12)\n", 0) == 0);
  // The block's last two words, where an indirect draw's arguments end.
  CHECK(
      count(
          both,
          "{\n    int2 SPIRV_Cross_BeforeBase;\n"
          "    int SPIRV_Cross_BaseVertex;\n"
          "    int SPIRV_Cross_BaseInstance;\n};") == 1);
  // The shader's own uniform keeps its register.
  CHECK(count(both, "cbuffer Params : register(b0)") == 1);

  std::string instanceOnly = vertexEntry(false, true);
  REQUIRE(addHlslDrawBase(instanceOnly, map));
  CHECK(count(instanceOnly, " + SPIRV_Cross_BaseInstance;") == 1);
  CHECK(count(instanceOnly, " + SPIRV_Cross_BaseVertex;") == 0);
}

TEST_CASE("hlsl that reads no index is left as it was", "[ore]")
{
  const std::string neither = vertexEntry(false, false);
  std::string hlsl = neither;
  CHECK(!addHlslDrawBase(hlsl, uniformOn(0)));
  CHECK(hlsl == neither);

  // A uniform buffer of the file already on the register keeps it, in
  // whichever stage, and the indices their old count.
  const std::string reads = vertexEntry(true, true);
  hlsl = reads;
  CHECK(!addHlslDrawBase(hlsl, uniformOn(kHlslDrawBaseRegister)));
  CHECK(hlsl == reads);
}

// Guards the words the rewrite looks for against a change in what the bake
// writes.
TEST_CASE("the baked hlsl of a vertex entry is one the rewrite reads", "[ore]")
{
  const uint32_t* offsets = ore_compute_shaders::kShaderOffsets;
  constexpr size_t kBased = 9;
  ShaderAsset asset;
  REQUIRE(decodeBareRstb(
      asset,
      ore_compute_shaders::kShaderData + offsets[kBased],
      offsets[kBased + 1] - offsets[kBased]));
  uint32_t rewritten = 0;
  const bool visited = visitShaderAssetModules(
      ShaderTarget::hlsl,
      asset,
      [&](const ShaderModuleDesc& desc,
          uint32_t,
          uint32_t,
          const std::vector<RstbEntryView>&) {
        if (desc.stage != ShaderStage::vertex)
          return true;
        BindingMap map;
        REQUIRE(BindingMap::fromBlob(
            desc.hlslRegisterBytes,
            desc.hlslRegisterSize,
            &map));
        std::string hlsl(desc.hlslSource, desc.hlslSourceSize);
        REQUIRE(addHlslDrawBase(hlsl, map));
        CHECK(count(hlsl, " + SPIRV_Cross_BaseVertex;") == 1);
        CHECK(count(hlsl, " + SPIRV_Cross_BaseInstance;") == 1);
        rewritten++;
        return true;
      });
  REQUIRE(visited);
  CHECK(rewritten == 1);
}

// The file's thirteenth uniform buffer is on our register by the file's
// count, which once left every vertex entry of the file as it was.
TEST_CASE("a vertex entry is rewritten whatever else its file binds", "[ore]")
{
  const uint32_t* offsets = ore_compute_shaders::kShaderOffsets;
  constexpr size_t kThirteenth = 28;
  ShaderAsset asset;
  REQUIRE(decodeBareRstb(
      asset,
      ore_compute_shaders::kShaderData + offsets[kThirteenth],
      offsets[kThirteenth + 1] - offsets[kThirteenth]));
  uint32_t vertexEntries = 0;
  const bool visited = visitShaderAssetModules(
      ShaderTarget::hlsl,
      asset,
      [&](const ShaderModuleDesc& desc,
          uint32_t,
          uint32_t,
          const std::vector<RstbEntryView>&) {
        if (desc.stage != ShaderStage::vertex)
          return true;
        BindingMap file;
        REQUIRE(BindingMap::fromBlob(
            desc.bindingMapBytes,
            desc.bindingMapSize,
            &file));
        BindingMap own;
        REQUIRE(BindingMap::fromBlob(
            desc.hlslRegisterBytes,
            desc.hlslRegisterSize,
            &own));
        const std::string baked(desc.hlslSource, desc.hlslSourceSize);
        std::string hlsl = baked;
        CHECK(!addHlslDrawBase(hlsl, file));
        CHECK(hlsl == baked);
        CHECK(addHlslDrawBase(hlsl, own));
        vertexEntries++;
        return true;
      });
  REQUIRE(visited);
  CHECK(vertexEntries == 1);
}
