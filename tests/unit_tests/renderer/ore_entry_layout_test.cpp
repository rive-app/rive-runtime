/*
 * Copyright 2026 Rive
 */
// Derived layouts hold only what a pipeline's entry points bind, as WebGPU's
// layout 'auto' does. The deferred context validates without a GPU.
#include "rive/renderer/ore/cmd/ore_deferred_context.hpp"
#include "rive/renderer/ore/ore_bind_group_layout.hpp"
#include "rive/renderer/ore/ore_draw_bindings.hpp"
#include "rive/renderer/ore/ore_rstb_entry_bindings.hpp"
#include "rive/renderer/ore/ore_shader_asset_modules.hpp"
#include "ore_compute_shaders.rstb.hpp"
#include "rive_file_reader.hpp"
#include <algorithm>
#include <catch.hpp>
#include <map>
#include <string>
#include <vector>

using namespace rive;
using namespace rive::ore;
using namespace rive::ore::cmd;

namespace
{
// What an older bake marks every row but a storage one with.
constexpr uint8_t kAll = BindingMap::kStageVertex | BindingMap::kStageFragment |
                         BindingMap::kStageCompute;

BindingMap::Entry row(
    uint8_t group,
    uint8_t binding,
    ResourceKind kind,
    uint8_t stageMask = kAll)
{
  BindingMap::Entry e{};
  e.group = group;
  e.binding = binding;
  e.kind = kind;
  e.stageMask = stageMask;
  e.backendSlot[0] = binding;
  e.backendSlot[1] = binding;
  if (kind == ResourceKind::SampledTexture)
  {
    e.textureViewDim = TextureViewDim::D2;
    e.textureSampleType = TextureSampleType::Float;
  }
  if (kind == ResourceKind::UniformBuffer)
    e.minBindingSize = 16;
  return e;
}

RstbEntryBindings uses(
    uint8_t stage,
    const char* name,
    std::vector<uint16_t> bindings)
{
  RstbEntryBindings e;
  e.stage = stage;
  e.name = name;
  e.bindings = std::move(bindings);
  return e;
}

// The repro shader: a uniform at @binding(0) and a texture at @binding(1),
// one fragment entry point per use, and one using neither.
struct Shader : ShaderModule
{
  Shader(
      bool withUse = true,
      TextureSampleType sampled = TextureSampleType::Float,
      bool multisampled = false)
  {
    BindingMap::Entry texture = row(0, 1, ResourceKind::SampledTexture);
    texture.textureSampleType = sampled;
    texture.textureMultisampled = multisampled;
    m_bindingMap.push(row(0, 0, ResourceKind::UniformBuffer));
    m_bindingMap.push(texture);
    m_bindingMap.finalize();
    m_bindingMap.computeLayoutIds();
    if (withUse)
    {
      m_entryBindings = {
          uses(0, "vs_tri", {}),
          uses(1, "fs_flat", {}),
          uses(1, "fs_picture", {0x0001}),
          uses(1, "fs_tint", {0x0000}),
          uses(1, "fs_both", {0x0000, 0x0001})};
    }
  }
};

rcp<TextureView> textureView(Context& ctx)
{
  TextureDesc td;
  td.width = 4;
  td.height = 4;
  td.format = TextureFormat::rgba8unorm;
  rcp<Texture> tex = ctx.makeTexture(td);
  TextureViewDesc vd;
  vd.texture = tex.get();
  return ctx.makeTextureView(vd);
}

bool contains(const std::string& s, const char* part)
{
  return s.find(part) != std::string::npos;
}
} // namespace

TEST_CASE("entry bindings encode and decode", "[ore][entry_layout]")
{
  std::vector<RstbEntryBindings> sent = {
      uses(0, "vs_main", {}),
      uses(1, "fs_main", {0x0001, 0x0102})};
  std::vector<uint8_t> bytes = encodeEntryBindings(sent);
  std::vector<RstbEntryBindings> got;
  REQUIRE(decodeEntryBindings(bytes.data(), bytes.size(), got));
  REQUIRE(got.size() == 2);
  CHECK(got[0].name == "vs_main");
  CHECK(got[0].bindings.empty());
  CHECK(got[1].stage == 1);
  CHECK(got[1].uses(1, 2, 0));
  CHECK(!got[1].uses(0, 0, 0));

  // A truncated section reads as no per entry use, never as a partial one.
  CHECK(!decodeEntryBindings(bytes.data(), bytes.size() - 1, got));
  CHECK(got.empty());
  CHECK(!decodeEntryBindings(nullptr, 0, got));
}

TEST_CASE(
    "each entry's sampling pairs follow its bindings",
    "[ore][entry_layout]")
{
  std::vector<RstbEntryBindings> sent = {
      uses(0, "vs_main", {}),
      uses(1, "fs_main", {0x0001, 0x0002})};
  const std::vector<uint8_t> bindingsOnly = encodeEntryBindings(sent);
  sent[1].pairs = {{0, 1, 0, 2}};
  for (RstbEntryBindings& e : sent)
    e.pairsKnown = true;
  std::vector<uint8_t> bytes = encodeEntryBindings(sent);
  std::vector<RstbEntryBindings> got;
  REQUIRE(decodeEntryBindings(bytes.data(), bytes.size(), got));
  CHECK(got[0].pairsKnown);
  CHECK(got[0].pairs.empty());
  REQUIRE(got[1].pairs.size() == 1);
  CHECK(got[1].pairs[0] == TextureSamplerPair{0, 1, 0, 2});

  // Older readers stop where a bake without pairs ends.
  REQUIRE(bytes.size() > bindingsOnly.size());
  CHECK(std::equal(bindingsOnly.begin(), bindingsOnly.end(), bytes.begin()));
  REQUIRE(decodeEntryBindings(bindingsOnly.data(), bindingsOnly.size(), got));
  CHECK(!got[1].pairsKnown);

  // A cut pair block keeps the bindings and leaves every entry's pairs
  // unknown.
  REQUIRE(decodeEntryBindings(bytes.data(), bytes.size() - 1, got));
  CHECK(got[1].uses(0, 2, 0));
  CHECK(!got[0].pairsKnown);
  CHECK(!got[1].pairsKnown);

  // Pairs go out for every entry or none.
  sent[0].pairsKnown = false;
  CHECK(encodeEntryBindings(sent) == bindingsOnly);

  // Pairs that would overflow the section's u16 length are left out.
  std::vector<RstbEntryBindings> wide(128, uses(1, "e", {}));
  for (RstbEntryBindings& e : wide)
  {
    e.bindings.assign(250, 0x0001);
    e.pairs.assign(2, {0, 1, 0, 2});
    e.pairsKnown = true;
  }
  std::vector<uint8_t> wideBytes = encodeEntryBindings(wide);
  REQUIRE(wideBytes.size() <= 0xFFFF);
  REQUIRE(decodeEntryBindings(wideBytes.data(), wideBytes.size(), got));
  CHECK(got.size() == 128);
  CHECK(!got[0].pairsKnown);
}

TEST_CASE("each entry's rows follow its pairs", "[ore][entry_layout]")
{
  std::vector<RstbEntryBindings> sent = {
      uses(1, "fs_flat", {0x0001, 0x0002}),
      uses(1, "fs_sky", {0x0001})};
  for (RstbEntryBindings& e : sent)
    e.pairsKnown = true;
  const std::vector<uint8_t> pairsOnly = encodeEntryBindings(sent);
  sent[0].rows = {0, 0};
  sent[1].rows = {1};
  for (RstbEntryBindings& e : sent)
    e.rowsKnown = true;
  std::vector<uint8_t> bytes = encodeEntryBindings(sent);
  std::vector<RstbEntryBindings> got;
  REQUIRE(decodeEntryBindings(bytes.data(), bytes.size(), got));
  CHECK(got[0].uses(0, 1, 0));
  CHECK(!got[0].uses(0, 1, 1));
  CHECK(got[1].uses(0, 1, 1));
  CHECK(!got[1].uses(0, 1, 0));

  // A bake without rows is a prefix of this one, and matches any row.
  REQUIRE(bytes.size() > pairsOnly.size());
  CHECK(std::equal(pairsOnly.begin(), pairsOnly.end(), bytes.begin()));
  REQUIRE(decodeEntryBindings(pairsOnly.data(), pairsOnly.size(), got));
  CHECK(!got[1].rowsKnown);
  CHECK(got[1].uses(0, 1, 0));
  CHECK(got[1].uses(0, 1, 1));

  // A truncated rows block is dropped; the pairs still decode.
  REQUIRE(decodeEntryBindings(bytes.data(), bytes.size() - 1, got));
  CHECK(got[0].pairsKnown);
  CHECK(!got[0].rowsKnown);

  // Rows are written only when every entry has them, and only after pairs.
  sent[0].rowsKnown = false;
  CHECK(encodeEntryBindings(sent) == pairsOnly);
  sent[0].rowsKnown = true;
  sent[0].pairsKnown = false;
  CHECK(encodeEntryBindings(sent).size() < pairsOnly.size());
}

struct TestPipeline : Pipeline
{
  explicit TestPipeline(const PipelineDesc& desc) : Pipeline(desc) {}
};

namespace
{
// @binding(0) is a 16 or 64 byte block and @binding(1) a 2d or cube texture,
// by entry point.
struct SharedBindings : ShaderModule
{
  SharedBindings(bool rowsKnown = true)
  {
    BindingMap::Entry large = row(0, 0, ResourceKind::UniformBuffer);
    large.minBindingSize = 64;
    BindingMap::Entry cube = row(0, 1, ResourceKind::SampledTexture);
    cube.textureViewDim = TextureViewDim::Cube;
    m_bindingMap.push(row(0, 0, ResourceKind::UniformBuffer));
    m_bindingMap.push(large);
    m_bindingMap.push(row(0, 1, ResourceKind::SampledTexture));
    m_bindingMap.push(cube);
    m_bindingMap.finalize();
    m_bindingMap.computeLayoutIds();
    m_entryBindings = {
        uses(0, "vs_tri", {}),
        uses(1, "fs_flat", {0x0000, 0x0001}),
        uses(1, "fs_flat2", {0x0000, 0x0001}),
        uses(1, "fs_sky", {0x0000, 0x0001}),
        uses(0, "vs_small", {0x0000})};
    m_entryBindings[1].rows = {0, 0};
    m_entryBindings[2].rows = {0, 0};
    m_entryBindings[3].rows = {1, 1};
    m_entryBindings[4].rows = {0};
    for (RstbEntryBindings& e : m_entryBindings)
      e.rowsKnown = rowsKnown;
  }
};
} // namespace

TEST_CASE(
    "a shared binding narrows to the row each entry point uses",
    "[ore][entry_layout]")
{
  SharedBindings shader;
  BindingMap flat = bindingMapForEntries(&shader, "vs_tri", &shader, "fs_flat");
  REQUIRE(flat.size() == 2);
  CHECK(flat.at(0).minBindingSize == 16);
  CHECK(flat.at(1).textureViewDim == TextureViewDim::D2);

  BindingMap sky = bindingMapForEntries(&shader, "vs_tri", &shader, "fs_sky");
  REQUIRE(sky.size() == 2);
  CHECK(sky.at(0).minBindingSize == 64);
  CHECK(sky.at(1).textureViewDim == TextureViewDim::Cube);

  // Same bindings, different rows: a different layout id.
  CHECK(flat.layoutIdForGroup(0) != sky.layoutIdForGroup(0));
  CHECK(
      bindingMapForEntries(&shader, "vs_tri", &shader, "fs_flat2")
          .layoutIdForGroup(0) == flat.layoutIdForGroup(0));

  DeferredOreContext ctx(nullptr);
  auto skyLayout = makeBindGroupLayoutFromBindingMap(ctx, sky, 0);
  REQUIRE(skyLayout != nullptr);
  REQUIRE(skyLayout->entries().size() == 2);
  CHECK(skyLayout->findEntry(0)->minBindingSize == 64);
  CHECK(skyLayout->findEntry(1)->textureViewDim == TextureViewDimension::cube);

  // Vertex on the 16 byte block, fragment on the 64: one entry of 64.
  BindingMap stages = bindingMapForEntries(
      &shader,
      "vs_small",
      &shader,
      "fs_sky");
  REQUIRE(stages.size() == 2);
  CHECK(stages.at(0).minBindingSize == 64);
  CHECK(stages.at(1).textureViewDim == TextureViewDim::Cube);

  // Without rows every entry is kept.
  SharedBindings old(false);
  CHECK(bindingMapForEntries(&old, "vs_tri", &old, "fs_sky").size() == 4);
}

TEST_CASE(
    "a whole file layout holds a shared binding once",
    "[ore][entry_layout]")
{
  DeferredOreContext ctx(nullptr);

  // Two block sizes merge to the larger, as WebGPU requires of one layout.
  SharedBindings shader;
  shader.m_bindingMap.narrow(
      [](const BindingMap::Entry& e, uint32_t) { return e.binding == 0; });
  auto layout = makeBindGroupLayoutFromShader(ctx, &shader, 0);
  REQUIRE(layout != nullptr);
  REQUIRE(layout->entries().size() == 1);
  CHECK(layout->findEntry(0)->minBindingSize == 64);

  // A 2d texture and a cube cannot be one entry.
  SharedBindings mixed;
  ctx.clearLastError();
  CHECK(makeBindGroupLayoutFromShader(ctx, &mixed, 0) == nullptr);
  CHECK(contains(ctx.lastError(), "@group(0) @binding(1)"));
  CHECK(contains(ctx.lastError(), "getBindGroupLayout"));
  ctx.clearLastError();

  // Still an error when that file is only the fragment stage.
  Shader vertexFile;
  CHECK(
      makeBindGroupLayoutFromShader(ctx, &vertexFile, 0, nullptr, 0, &mixed) ==
      nullptr);
  CHECK(contains(ctx.lastError(), "@group(0) @binding(1)"));
  ctx.clearLastError();
  auto split = makeBindGroupLayoutFromShader(
      ctx,
      &vertexFile,
      0,
      nullptr,
      0,
      &shader);
  REQUIRE(split != nullptr);
  CHECK(split->findEntry(0)->minBindingSize == 64);

  // As the vertex stage's file, its two blocks still merge.
  auto vertexSide = makeBindGroupLayoutFromShader(
      ctx,
      &shader,
      0,
      nullptr,
      0,
      &vertexFile);
  REQUIRE(vertexSide != nullptr);
  CHECK(vertexSide->entries().size() == 2);
  CHECK(vertexSide->findEntry(0)->minBindingSize == 64);

  // A bake without rows keeps every entry, also under a newer file.
  SharedBindings old(false);
  auto oldLayout = makeBindGroupLayoutFromShader(ctx, &old, 0);
  REQUIRE(oldLayout != nullptr);
  CHECK(oldLayout->entries().size() == 4);
  auto mixedAge = makeBindGroupLayoutFromShader(
      ctx,
      &old,
      0,
      nullptr,
      0,
      &shader);
  REQUIRE(mixedAge != nullptr);
  CHECK(mixedAge->entries().size() == 4);
}

// WebGPU's own layout for a draw gives its compute stage nothing, so a
// storage row a compute entry point of the file also uses leaves it out.
TEST_CASE(
    "a draw's storage rows leave the compute stage out",
    "[ore][entry_layout]")
{
  constexpr uint8_t kFragment = BindingMap::kStageFragment;
  constexpr uint8_t kCompute = BindingMap::kStageCompute;
  // A uniform, a storage buffer the fragment stage reads and one only a
  // compute entry point reads. `shared` has that entry point read both.
  struct File : ShaderModule
  {
    File(bool shared)
    {
      BindingMap::Entry stored = row(
          0,
          1,
          ResourceKind::StorageBufferRW,
          shared ? kFragment | kCompute : kFragment);
      stored.backendSlot[0] = BindingMap::kAbsent;
      if (shared)
        stored.backendSlot[2] = 1;
      BindingMap::Entry computed = row(
          0,
          2,
          ResourceKind::StorageBufferRO,
          kCompute);
      computed.backendSlot[0] = BindingMap::kAbsent;
      computed.backendSlot[1] = BindingMap::kAbsent;
      computed.backendSlot[2] = 2;
      m_bindingMap.push(row(0, 0, ResourceKind::UniformBuffer));
      m_bindingMap.push(stored);
      m_bindingMap.push(computed);
      m_bindingMap.finalize();
      m_bindingMap.computeLayoutIds();
      std::vector<uint16_t> computeUse = {0x0002};
      if (shared)
        computeUse.insert(computeUse.begin(), 0x0001);
      m_entryBindings = {
          uses(0, "vs", {}),
          uses(1, "fs", {0x0000, 0x0001}),
          uses(2, "cs", computeUse)};
    }
  };
  File shared(true);
  File apart(false);

  BindingMap draw = bindingMapForEntries(&shared, "vs", &shared, "fs");
  REQUIRE(draw.size() == 2);
  CHECK(draw.at(0).stageMask == kAll);
  CHECK(draw.at(1).stageMask == kFragment);
  CHECK(draw.at(1).backendSlot[2] == BindingMap::kAbsent);

  // So it is the layout of a file whose compute entry point leaves it alone.
  DeferredOreContext ctx(nullptr);
  auto withCompute = makeBindGroupLayoutFromBindingMap(ctx, draw, 0);
  auto without = makeBindGroupLayoutFromBindingMap(
      ctx,
      bindingMapForEntries(&apart, "vs", &apart, "fs"),
      0);
  REQUIRE(withCompute != nullptr);
  REQUIRE(without != nullptr);
  CHECK(bindGroupLayoutsMatch(*withCompute, *without));

  // Under a layout id of its own, where a draw that drops nothing keeps one.
  CHECK(draw.layoutIdForGroup(0) != BindingMap::kNoLayoutId);
  CHECK(
      draw.layoutIdForGroup(0) !=
      bindingMapForEntries(&apart, "vs", &apart, "fs").layoutIdForGroup(0));

  // The whole file's layout keeps the stage, so one layout given to the
  // file's draw and its dispatch still serves both.
  auto whole = makeBindGroupLayoutFromShader(ctx, &shared, 0);
  REQUIRE(whole != nullptr);
  REQUIRE(whole->findEntry(1) != nullptr);
  CHECK(
      whole->findEntry(1)->visibility.mask ==
      (StageVisibility::kFragment | StageVisibility::kCompute));
  CHECK(!bindGroupLayoutsMatch(*whole, *withCompute));

  // A compute pipeline still takes its own stage alone.
  BindingMap dispatch = bindingMapForComputeEntry(&shared, "cs");
  REQUIRE(dispatch.size() == 2);
  CHECK(dispatch.at(0).stageMask == kCompute);
  CHECK(dispatch.at(1).stageMask == kCompute);
}

TEST_CASE(
    "narrowing keeps the rows the entry points use",
    "[ore][entry_layout]")
{
  Shader shader;
  BindingMap narrowed = bindingMapForEntries(
      &shader,
      "vs_tri",
      &shader,
      "fs_picture");
  REQUIRE(narrowed.size() == 1);
  CHECK(narrowed.at(0).binding == 1);
  CHECK(narrowed.at(0).stageMask == kAll);
  // Its own identity: it must not intern as the whole module's layout.
  CHECK(narrowed.layoutIdForGroup(0) != BindingMap::kNoLayoutId);
  CHECK(
      narrowed.layoutIdForGroup(0) != shader.m_bindingMap.layoutIdForGroup(0));

  // Another pipeline binding the same agrees on it.
  Shader other;
  CHECK(
      bindingMapForEntries(&other, "vs_tri", &other, "fs_picture")
          .layoutIdForGroup(0) == narrowed.layoutIdForGroup(0));

  // Nothing bound leaves no group at all.
  BindingMap flat = bindingMapForEntries(&shader, "vs_tri", &shader, "fs_flat");
  CHECK(flat.empty());
  CHECK(flat.groupLayoutCount() == 0);
}

TEST_CASE(
    "a narrowing that keeps every row keeps the module's layout",
    "[ore][entry_layout]")
{
  Shader shader;
  BindingMap both = bindingMapForEntries(&shader, "vs_tri", &shader, "fs_both");
  CHECK(both.size() == 2);
  CHECK(both.layoutIdForGroup(0) == shader.m_bindingMap.layoutIdForGroup(0));

  // So it shares one layout with the whole shader's.
  DeferredOreContext ctx(nullptr);
  CHECK(
      makeBindGroupLayoutFromBindingMap(ctx, both, 0, nullptr, 0, &shader)
          .get() == makeBindGroupLayoutFromShader(ctx, &shader, 0).get());
}

TEST_CASE("narrowing follows each stage's own module", "[ore][entry_layout]")
{
  // The vertex stage's file binds a uniform; the fragment's file a texture.
  struct Vertex : ShaderModule
  {
    Vertex()
    {
      m_bindingMap.push(
          row(0, 0, ResourceKind::UniformBuffer, BindingMap::kStageVertex));
      m_bindingMap.finalize();
      m_entryBindings = {uses(0, "vs_main", {0x0000})};
    }
  } vertex;
  struct Fragment : ShaderModule
  {
    Fragment()
    {
      m_bindingMap.push(
          row(0, 1, ResourceKind::SampledTexture, BindingMap::kStageFragment));
      m_bindingMap.finalize();
      m_entryBindings = {uses(1, "fs_flat", {}), uses(1, "fs_main", {0x0001})};
    }
  } fragment;

  BindingMap used = bindingMapForEntries(
      &vertex,
      "vs_main",
      &fragment,
      "fs_main");
  REQUIRE(used.size() == 2);
  BindingMap flat = bindingMapForEntries(
      &vertex,
      "vs_main",
      &fragment,
      "fs_flat");
  REQUIRE(flat.size() == 1);
  CHECK(flat.at(0).binding == 0);

  // A uniform the vertex file declares but never uses gives way to the
  // texture the fragment file binds there.
  struct Unused : ShaderModule
  {
    Unused()
    {
      m_bindingMap.push(
          row(0, 1, ResourceKind::UniformBuffer, BindingMap::kStageVertex));
      m_bindingMap.finalize();
      m_entryBindings = {uses(0, "vs_main", {})};
    }
  } unused;
  BindingMap texture = bindingMapForEntries(
      &unused,
      "vs_main",
      &fragment,
      "fs_main");
  REQUIRE(texture.size() == 1);
  CHECK(texture.at(0).kind == ResourceKind::SampledTexture);

  DeferredOreContext ctx(nullptr);
  auto layout = makeBindGroupLayoutFromBindingMap(ctx, texture, 0);
  BindGroupLayout* layouts[] = {layout.get()};
  PipelineDesc desc;
  desc.vertexModule = &unused;
  desc.vertexEntryPoint = "vs_main";
  desc.fragmentModule = &fragment;
  desc.fragmentEntryPoint = "fs_main";
  desc.bindGroupLayouts = layouts;
  desc.bindGroupLayoutCount = 1;
  std::string error;
  CHECK(validatePipelineDesc(
      desc,
      texture,
      NativeSlotScope::perStage,
      LayoutSlots::bound,
      &error));
  CHECK(error.empty());
}

TEST_CASE(
    "a sampler narrowed to its depth texture is non-filtering",
    "[ore][entry_layout]")
{
  // One sampler reads a depth texture in fs_depth and a float one in
  // fs_color, so only the whole module must keep it filtering.
  struct Pairs : ShaderModule
  {
    Pairs()
    {
      BindingMap::Entry depth = row(0, 0, ResourceKind::SampledTexture);
      depth.textureSampleType = TextureSampleType::Depth;
      m_bindingMap.push(depth);
      m_bindingMap.push(row(0, 1, ResourceKind::SampledTexture));
      m_bindingMap.push(row(0, 2, ResourceKind::Sampler));
      m_bindingMap.finalize();
      m_bindingMap.computeLayoutIds();
      m_textureSamplerPairs = {{0, 0, 0, 2}, {0, 1, 0, 2}};
      m_entryBindings = {
          uses(0, "vs_main", {}),
          uses(1, "fs_depth", {0x0000, 0x0002}),
          uses(1, "fs_color", {0x0001, 0x0002})};
    }
  } shader;
  DeferredOreContext ctx(nullptr);
  auto samplerOf = [&](const BindingMap& map) {
    auto layout = makeBindGroupLayoutFromBindingMap(
        ctx,
        map,
        0,
        nullptr,
        0,
        &shader);
    return layout->findEntry(2)->samplerNonFiltering;
  };
  CHECK(
      samplerOf(bindingMapForEntries(&shader, "vs_main", &shader, "fs_depth")));
  CHECK(!samplerOf(
      bindingMapForEntries(&shader, "vs_main", &shader, "fs_color")));
  CHECK(!samplerOf(shader.m_bindingMap));
}

TEST_CASE(
    "narrowing leaves older bakes and unknown entries whole",
    "[ore][entry_layout]")
{
  Shader old(false);
  CHECK(bindingMapForEntries(&old, "vs_tri", &old, "fs_flat").size() == 2);

  Shader shader;
  BindingMap unknown = bindingMapForEntries(
      &shader,
      "vs_tri",
      &shader,
      "fs_missing");
  CHECK(unknown.size() == 2);
  CHECK(unknown.layoutIdForGroup(0) == shader.m_bindingMap.layoutIdForGroup(0));

  // A module compiled for one entry point answers for it by any name, as
  // GL compiles every entry point as main.
  Shader single;
  single.m_entryBindings = {uses(1, "fs_picture", {0x0001})};
  CHECK(single.entryBindings("main") == &single.m_entryBindings[0]);
}

TEST_CASE(
    "only a stage whose bake records its entry's use is narrowed to it",
    "[ore][entry_layout]")
{
  const uint8_t kVertex = BindingMap::kStageVertex;
  const uint8_t kFragment = BindingMap::kStageFragment;
  Shader shader;
  Shader old(false);
  // Another file, as its texture is of another sample type.
  Shader other(true, TextureSampleType::Uint);
  Shader otherOld(false, TextureSampleType::Uint);
  const auto stages = [](Shader& vertex, Shader& fragment) {
    return stagesNarrowedToEntries(&vertex, "vs_tri", &fragment, "fs_tint");
  };
  CHECK(stages(shader, shader) == (kVertex | kFragment));
  CHECK(stages(shader, other) == (kVertex | kFragment));
  CHECK(stages(old, old) == 0);
  CHECK(stages(old, otherOld) == 0);
  CHECK(stages(shader, otherOld) == kVertex);
  CHECK(stages(old, other) == kFragment);
  // One file's map is narrowed for both stages or for neither.
  CHECK(stages(shader, old) == 0);

  // The older vertex file keeps its unused texture, the fragment stage does
  // not gain it.
  const BindingMap map = bindingMapForEntries(
      &old,
      "vs_tri",
      &other,
      "fs_tint");
  const BindingMap::Entry* texture = map.lookupEntry(0, 1);
  REQUIRE(texture != nullptr);
  CHECK(texture->backendSlot[0] != BindingMap::kAbsent);
  CHECK(texture->backendSlot[1] == BindingMap::kAbsent);
}

TEST_CASE(
    "a derived layout binds only what the entry points bind",
    "[ore][entry_layout]")
{
  Shader shader;
  DeferredOreContext ctx(nullptr);
  auto layout = makeBindGroupLayoutFromBindingMap(
      ctx,
      bindingMapForEntries(&shader, "vs_tri", &shader, "fs_picture"),
      0);
  REQUIRE(layout != nullptr);
  CHECK(layout->findEntry(0) == nullptr);
  REQUIRE(layout->findEntry(1) != nullptr);

  // The repro's group, only the texture fs_picture reads, is accepted.
  auto view = textureView(ctx);
  BindGroupDesc::TexEntry tex{1, view.get()};
  BindGroupDesc desc;
  desc.layout = layout.get();
  desc.textures = &tex;
  desc.textureCount = 1;
  CHECK(ctx.makeBindGroup(desc) != nullptr);

  // Against the whole module it is still refused, as WebGPU would.
  auto whole = makeBindGroupLayoutFromShader(ctx, &shader, 0);
  desc.layout = whole.get();
  ctx.clearLastError();
  CHECK(ctx.makeBindGroup(desc) == nullptr);
  CHECK(contains(ctx.lastError(), "leaves this uniform buffer empty"));

  // Equal narrowings share one interned layout.
  auto again = makeBindGroupLayoutFromBindingMap(
      ctx,
      bindingMapForEntries(&shader, "vs_tri", &shader, "fs_picture"),
      0);
  CHECK(again.get() == layout.get());
}

TEST_CASE(
    "a pipeline needs layouts only for what its entry points bind",
    "[ore][entry_layout]")
{
  Shader shader;
  DeferredOreContext ctx(nullptr);
  auto validate = [&](const char* fragmentEntry,
                      BindGroupLayout* layout) -> std::string {
    BindGroupLayout* layouts[] = {layout};
    PipelineDesc desc;
    desc.vertexModule = &shader;
    desc.vertexEntryPoint = "vs_tri";
    desc.fragmentModule = &shader;
    desc.fragmentEntryPoint = fragmentEntry;
    desc.bindGroupLayouts = layout != nullptr ? layouts : nullptr;
    desc.bindGroupLayoutCount = layout != nullptr ? 1 : 0;
    std::string error;
    validatePipelineDesc(
        desc,
        bindingMapForEntries(&shader, "vs_tri", &shader, fragmentEntry),
        NativeSlotScope::perStage,
        LayoutSlots::bound,
        &error);
    return error;
  };
  auto picture = makeBindGroupLayoutFromBindingMap(
      ctx,
      bindingMapForEntries(&shader, "vs_tri", &shader, "fs_picture"),
      0);
  auto whole = makeBindGroupLayoutFromShader(ctx, &shader, 0);

  CHECK(validate("fs_flat", nullptr).empty());
  CHECK(validate("fs_picture", picture.get()).empty());
  // A layout covering more than the entry points bind is fine.
  CHECK(validate("fs_picture", whole.get()).empty());
  // One missing what an entry point binds is not.
  CHECK(contains(
      validate("fs_tint", picture.get()),
      "layout has no entry for this binding"));
  CHECK(!validate("fs_picture", nullptr).empty());
}

TEST_CASE(
    "a layout shows a binding to the stages the pipeline's entry points read "
    "it from",
    "[ore][entry_layout]")
{
  // A uniform the fragment stage reads, and the vertex stage in `vs_lit`.
  struct Staged : ShaderModule
  {
    Staged(bool withUse)
    {
      m_bindingMap.push(
          row(0,
              0,
              ResourceKind::UniformBuffer,
              BindingMap::kStageVertex | BindingMap::kStageFragment));
      m_bindingMap.finalize();
      m_bindingMap.computeLayoutIds();
      if (withUse)
      {
        m_entryBindings = {
            uses(0, "vs_tri", {}),
            uses(0, "vs_lit", {0x0000}),
            uses(1, "fs_tint", {0x0000})};
      }
    }
  };
  Staged shader(true);
  Staged old(false);
  DeferredOreContext ctx(nullptr);
  BindingMap fragmentOnly;
  fragmentOnly.push(
      row(0, 0, ResourceKind::UniformBuffer, BindingMap::kStageFragment));
  fragmentOnly.finalize();
  auto layout = makeBindGroupLayoutFromBindingMap(ctx, fragmentOnly, 0);
  // What a pipeline of `module` with the layout is refused for; a null
  // fragment entry point leaves the stage out.
  auto refusal = [&](Staged& module,
                     const char* vertexEntry,
                     const char* fragmentEntry = "fs_tint") {
    Staged* fragment = fragmentEntry != nullptr ? &module : nullptr;
    BindGroupLayout* layouts[] = {layout.get()};
    PipelineDesc desc;
    desc.vertexModule = &module;
    desc.vertexEntryPoint = vertexEntry;
    desc.fragmentModule = fragment;
    desc.fragmentEntryPoint = fragmentEntry;
    desc.bindGroupLayouts = layouts;
    desc.bindGroupLayoutCount = 1;
    std::string error;
    validatePipelineLayouts(
        desc,
        bindingMapForEntries(&module, vertexEntry, fragment, fragmentEntry),
        &error);
    return error;
  };
  const char* hidden = "hides this binding from the vertex stage";

  // Another vertex entry point of the file reads it, which this draw leaves
  // out.
  CHECK(refusal(shader, "vs_tri").empty());
  CHECK(contains(refusal(shader, "vs_lit"), hidden));
  CHECK(refusal(shader, "vs_tri", nullptr).empty());
  CHECK(contains(refusal(shader, "vs_lit", nullptr), hidden));
  // An older bake does not say which entry point reads it.
  CHECK(contains(refusal(old, "vs_tri"), hidden));
}

TEST_CASE(
    "a layout declares an integer or a multisampled texture only where the "
    "shader does",
    "[ore][entry_layout]")
{
  Shader floats;
  Shader depths(true, TextureSampleType::Depth);
  Shader integers(true, TextureSampleType::Uint);
  Shader signedIntegers(true, TextureSampleType::Sint);
  Shader multisampled(true, TextureSampleType::Float, true);
  DeferredOreContext ctx(nullptr);
  auto layoutOf = [&](Shader& shader) {
    return makeBindGroupLayoutFromBindingMap(
        ctx,
        bindingMapForEntries(&shader, "vs_tri", &shader, "fs_picture"),
        0);
  };
  // What a pipeline of `shader` with `layout` is refused for, when it
  // replays and when it is recorded.
  auto refusal = [&](Shader& shader, const rcp<BindGroupLayout>& layout) {
    BindGroupLayout* layouts[] = {layout.get()};
    PipelineDesc desc;
    desc.vertexModule = &shader;
    desc.vertexEntryPoint = "vs_tri";
    desc.fragmentModule = &shader;
    desc.fragmentEntryPoint = "fs_picture";
    desc.bindGroupLayouts = layouts;
    desc.bindGroupLayoutCount = 1;
    std::string error;
    validatePipelineDesc(
        desc,
        bindingMapForEntries(&shader, "vs_tri", &shader, "fs_picture"),
        NativeSlotScope::perStage,
        LayoutSlots::bound,
        &error);
    std::string recorded;
    CHECK(validateTextureLayouts(desc, &recorded) == error.empty());
    CHECK(recorded == error);
    return error;
  };
  CHECK(refusal(floats, layoutOf(floats)).empty());
  CHECK(refusal(integers, layoutOf(integers)).empty());
  CHECK(
      refusal(floats, layoutOf(integers)) ==
      "@group(0) @binding(1): layout declares a uint texture but shader "
      "declares a float one");
  CHECK(
      refusal(integers, layoutOf(floats)) ==
      "@group(0) @binding(1): layout declares a float texture but shader "
      "declares a uint one");
  CHECK(
      refusal(integers, layoutOf(signedIntegers)) ==
      "@group(0) @binding(1): layout declares a sint texture but shader "
      "declares a uint one");
  CHECK(refusal(multisampled, layoutOf(multisampled)).empty());
  CHECK(
      refusal(floats, layoutOf(multisampled)) ==
      "@group(0) @binding(1): layout declares a multisampled texture but "
      "shader declares a single sampled one");
  CHECK(
      refusal(multisampled, layoutOf(floats)) ==
      "@group(0) @binding(1): shader declares a multisampled texture but "
      "layout declares a single sampled one");
  // A depth texture read as floats is defined on a device, and scripts in
  // the field share such layouts.
  CHECK(refusal(floats, layoutOf(depths)).empty());
  CHECK(refusal(depths, layoutOf(floats)).empty());
  // An entry point that leaves the texture alone takes either layout.
  PipelineDesc flat;
  const rcp<BindGroupLayout> integerLayout = layoutOf(integers);
  BindGroupLayout* integerLayouts[] = {integerLayout.get()};
  flat.vertexModule = &floats;
  flat.vertexEntryPoint = "vs_tri";
  flat.fragmentModule = &floats;
  flat.fragmentEntryPoint = "fs_tint";
  flat.bindGroupLayouts = integerLayouts;
  flat.bindGroupLayoutCount = 1;
  std::string error;
  CHECK(validateTextureLayouts(flat, &error));
}

namespace
{
// What a backend hands back for a canvas or an image where it keeps no
// texture of its own for one.
struct WrappedView : TextureView
{
  WrappedView() : TextureView(rcp<Texture>(), TextureViewDesc{}) {}
};
} // namespace

TEST_CASE("a wrapped view binds to no integer texture", "[ore][entry_layout]")
{
  Shader floats;
  Shader integers(true, TextureSampleType::Uint);
  DeferredOreContext ctx(nullptr);
  rcp<TextureView> wrapped = make_rcp<WrappedView>();
  auto refusal = [&](Shader& shader) {
    rcp<BindGroupLayout> layout = makeBindGroupLayoutFromBindingMap(
        ctx,
        bindingMapForEntries(&shader, "vs_tri", &shader, "fs_picture"),
        0);
    const BindGroupDesc::TexEntry texture = {1, wrapped.get()};
    BindGroupDesc desc;
    desc.layout = layout.get();
    desc.textures = &texture;
    desc.textureCount = 1;
    std::string error;
    validateBindGroupDesc(desc, &error);
    return error;
  };
  CHECK(refusal(floats).empty());
  CHECK(
      refusal(integers) ==
      "@group(0) @binding(1): WebGPU cannot read an image's or a canvas's "
      "view as a uint texture");
}

TEST_CASE(
    "each module carries its entries under their physical names",
    "[ore][entry_layout]")
{
  std::vector<RstbEntryBindings> asset = {
      uses(0, "vertex", {0x0000}),
      uses(1, "fs_main", {0x0001, 0x0002})};
  asset[1].pairs = {{0, 1, 0, 2}};
  asset[0].rows = {0};
  asset[1].rows = {1, 0};
  for (RstbEntryBindings& e : asset)
    e.pairsKnown = e.rowsKnown = true;
  std::vector<RstbEntryView> entries(2);
  entries[0].stage = 0;
  entries[0].logical = "vertex";
  entries[0].physical = "vertex0";
  entries[1].stage = 1;
  entries[1].logical = "fs_main";
  entries[1].physical = "fs_main";

  std::vector<uint8_t> bytes = moduleEntryBindingBytes(asset, entries, 0, 2);
  std::vector<RstbEntryBindings> got;
  REQUIRE(decodeEntryBindings(bytes.data(), bytes.size(), got));
  REQUIRE(got.size() == 2);
  CHECK(got[0].name == "vertex0");
  CHECK(got[0].uses(0, 0, 0));

  // A per entry module carries only its own, pairs and rows included.
  bytes = moduleEntryBindingBytes(asset, entries, 1, 1);
  REQUIRE(decodeEntryBindings(bytes.data(), bytes.size(), got));
  REQUIRE(got.size() == 1);
  CHECK(got[0].name == "fs_main");
  CHECK(got[0].pairsKnown);
  CHECK(got[0].pairs == asset[1].pairs);
  CHECK(got[0].rowsKnown);
  CHECK(got[0].rows == asset[1].rows);

  // An entry the section does not name leaves the module whole.
  entries[1].logical = "fs_other";
  CHECK(moduleEntryBindingBytes(asset, entries, 0, 2).empty());
}

TEST_CASE(
    "a draw needs bound groups matching the pipeline's layouts",
    "[ore][entry_layout]")
{
  Shader shader;
  DeferredOreContext ctx(nullptr);
  auto picture = makeBindGroupLayoutFromBindingMap(
      ctx,
      bindingMapForEntries(&shader, "vs_tri", &shader, "fs_picture"),
      0);
  BindGroupLayout* layouts[] = {picture.get()};
  PipelineDesc desc;
  desc.vertexModule = &shader;
  desc.vertexEntryPoint = "vs_tri";
  desc.fragmentModule = &shader;
  desc.fragmentEntryPoint = "fs_picture";
  desc.bindGroupLayouts = layouts;
  desc.bindGroupLayoutCount = 1;
  auto pipeline = make_rcp<TestPipeline>(desc);

  auto view = textureView(ctx);
  BindGroupDesc::TexEntry tex{1, view.get()};
  BufferDesc bufferDesc{BufferUsage::uniform, 16};
  auto buffer = ctx.makeBuffer(bufferDesc);
  BindGroupDesc::UBOEntry ubo{0, buffer.get(), 0, 16};
  auto groupOf = [&](BindGroupLayout* layout) {
    BindGroupDesc group;
    group.layout = layout;
    group.textures = &tex;
    group.textureCount = 1;
    if (layout->findEntry(0) != nullptr)
    {
      group.ubos = &ubo;
      group.uboCount = 1;
    }
    return ctx.makeBindGroup(group);
  };

  DrawBindings bindings;
  bindings.setPipeline(pipeline.get());
  std::string error;
  CHECK(!bindings.validate(&error));
  CHECK(contains(error, "@group(0): the pipeline binds this group"));

  // A group built for the whole module's layout is refused, as in WebGPU.
  auto whole = makeBindGroupLayoutFromShader(ctx, &shader, 0);
  bindings.setBindGroup(0, groupOf(whole.get()).get());
  CHECK(!bindings.validate(&error));
  CHECK(contains(error, "does not match the pipeline's"));

  bindings.setBindGroup(0, groupOf(picture.get()).get());
  CHECK(bindings.validate(&error));

  // A layout built apart with equal entries matches.
  BindGroupLayoutDesc copy;
  copy.groupIndex = 0;
  copy.entries = picture->entries().data();
  copy.entryCount = static_cast<uint32_t>(picture->entries().size());
  auto twin = ctx.makeBindGroupLayout(copy);
  REQUIRE(twin.get() != picture.get());
  bindings.setBindGroup(0, groupOf(twin.get()).get());
  CHECK(bindings.validate(&error));

  // A pipeline taking no layout for the group needs none bound.
  PipelineDesc flat = desc;
  flat.bindGroupLayouts = nullptr;
  flat.bindGroupLayoutCount = 0;
  DrawBindings none;
  none.setPipeline(make_rcp<TestPipeline>(flat).get());
  CHECK(none.validate(&error));

  // An older bake's whole file layout may list a group its entry points
  // never read, so leaving it unset still draws.
  Shader old(false);
  auto oldWhole = makeBindGroupLayoutFromShader(ctx, &old, 0);
  BindGroupLayout* oldLayouts[] = {oldWhole.get()};
  PipelineDesc oldDesc = desc;
  oldDesc.vertexModule = &old;
  oldDesc.fragmentModule = &old;
  oldDesc.fragmentEntryPoint = "fs_flat";
  oldDesc.bindGroupLayouts = oldLayouts;
  DrawBindings older;
  older.setPipeline(make_rcp<TestPipeline>(oldDesc).get());
  CHECK(older.validate(&error));
  older.setBindGroup(0, groupOf(picture.get()).get());
  CHECK(!older.validate(&error));
}

// A file whose `stageMask` stage samples the texture at binding 0 through the
// sampler at `samplerBinding`.
static rcp<ShaderModule> samplingFile(
    uint8_t stageMask,
    uint8_t samplerBinding,
    ResourceKind samplerKind = ResourceKind::Sampler)
{
  struct File : ShaderModule
  {};
  auto* module = new File();
  module->m_bindingMap.push(row(0, 0, ResourceKind::SampledTexture, stageMask));
  module->m_bindingMap.push(row(0, samplerBinding, samplerKind, stageMask));
  module->m_bindingMap.finalize();
  RstbEntryBindings entry = uses(
      stageMask == BindingMap::kStageVertex ? 0 : 1,
      "main",
      {0x0000, samplerBinding});
  entry.pairsKnown = true;
  entry.pairs = {{0, 0, 0, samplerBinding}};
  module->m_entryBindings = {entry};
  return rcp<ShaderModule>(module);
}

static std::string splitSamplerError(
    ShaderModule* vertex,
    ShaderModule* fragment,
    NativeSlotScope scope)
{
  DeferredOreContext ctx(nullptr);
  const BindingMap map = bindingMapForEntries(vertex, "main", fragment, "main");
  auto layout = makeBindGroupLayoutFromBindingMap(
      ctx,
      map,
      0,
      nullptr,
      0,
      vertex,
      fragment,
      "main",
      "main");
  BindGroupLayout* layouts[] = {layout.get()};
  PipelineDesc desc;
  desc.vertexModule = vertex;
  desc.vertexEntryPoint = "main";
  desc.fragmentModule = fragment;
  desc.fragmentEntryPoint = "main";
  desc.bindGroupLayouts = layouts;
  desc.bindGroupLayoutCount = 1;
  std::string error;
  validatePipelineDesc(desc, map, scope, LayoutSlots::ignored, &error);
  return error;
}

TEST_CASE(
    "split files sample a texture through one sampler of a kind on gl",
    "[ore][entry_layout]")
{
  auto vertex = samplingFile(BindingMap::kStageVertex, 1);
  auto same = samplingFile(BindingMap::kStageFragment, 1);
  auto other = samplingFile(BindingMap::kStageFragment, 2);
  auto compared = samplingFile(
      BindingMap::kStageFragment,
      2,
      ResourceKind::ComparisonSampler);

  const NativeSlotScope gl = NativeSlotScope::perKind;
  CHECK(splitSamplerError(vertex.get(), same.get(), gl).empty());
  CHECK(contains(
      splitSamplerError(vertex.get(), other.get(), gl),
      "the vertex module samples it through @group(0) @binding(1)"));
  // A comparison reads the texture from a unit of its own.
  CHECK(splitSamplerError(vertex.get(), compared.get(), gl).empty());
  CHECK(splitSamplerError(vertex.get(), other.get(), NativeSlotScope::perStage)
            .empty());
}

TEST_CASE(
    "split files are checked for slot clashes over what gets bound",
    "[ore][entry_layout]")
{
  // Each file numbers its slots from zero, so the vertex file's unused u
  // and the fragment file's v both sit on slot 1.
  auto file =
      [](uint8_t stageMask, uint8_t secondBinding, std::vector<uint16_t> used) {
        struct File : ShaderModule
        {};
        auto* module = new File();
        const size_t stage = stageMask == BindingMap::kStageVertex ? 0 : 1;
        for (uint8_t binding : {uint8_t(0), secondBinding})
        {
          BindingMap::Entry e = row(
              0,
              binding,
              ResourceKind::UniformBuffer,
              stageMask);
          e.backendSlot[0] = e.backendSlot[1] = BindingMap::kAbsent;
          e.backendSlot[stage] = binding == 0 ? 0 : 1;
          module->m_bindingMap.push(e);
        }
        module->m_bindingMap.finalize();
        module->m_entryBindings = {
            uses(static_cast<uint8_t>(stage), "main", std::move(used))};
        return rcp<ShaderModule>(module);
      };
  auto vertex = file(BindingMap::kStageVertex, 1, {0x0000});
  auto fragment = file(BindingMap::kStageFragment, 2, {0x0000, 0x0002});

  DeferredOreContext ctx(nullptr);
  auto validate = [&](const BindingMap& map) {
    auto layout = makeBindGroupLayoutFromBindingMap(ctx, map, 0);
    BindGroupLayout* layouts[] = {layout.get()};
    PipelineDesc desc;
    desc.vertexModule = vertex.get();
    desc.vertexEntryPoint = "main";
    desc.fragmentModule = fragment.get();
    desc.fragmentEntryPoint = "main";
    desc.bindGroupLayouts = layouts;
    desc.bindGroupLayoutCount = 1;
    std::string error;
    validatePipelineDesc(
        desc,
        bindingMapForEntries(vertex.get(), "main", fragment.get(), "main"),
        NativeSlotScope::perGroup,
        LayoutSlots::bound,
        &error);
    return error;
  };
  CHECK(validate(
            bindingMapForEntries(vertex.get(), "main", fragment.get(), "main"))
            .empty());
  // A wider explicit layout binds u too, so it clashes with v.
  CHECK(contains(
      validate(bindingMapForStages(vertex.get(), fragment.get())),
      "both land on native slot 1"));
}

TEST_CASE(
    "a texture is judged sampled by the pipeline's own entry points",
    "[ore][entry_layout]")
{
  // fs_sample samples t with s. fs_load only loads t, and samples u with s.
  struct Sampling : ShaderModule
  {
    Sampling(bool pairsKnown)
    {
      m_bindingMap.push(row(0, 0, ResourceKind::SampledTexture));
      m_bindingMap.push(row(0, 1, ResourceKind::SampledTexture));
      m_bindingMap.push(row(0, 2, ResourceKind::Sampler));
      m_bindingMap.finalize();
      m_bindingMap.computeLayoutIds();
      m_textureSamplerPairs = {{0, 0, 0, 2}, {0, 1, 0, 2}};
      m_entryBindings = {
          uses(0, "vs", {}),
          uses(1, "fs_sample", {0x0000, 0x0002}),
          uses(1, "fs_load", {0x0000, 0x0001, 0x0002})};
      m_entryBindings[1].pairs = {{0, 0, 0, 2}};
      m_entryBindings[2].pairs = {{0, 1, 0, 2}};
      for (RstbEntryBindings& e : m_entryBindings)
        e.pairsKnown = pairsKnown;
    }
  };
  using SampleType = BindGroupLayoutEntry::SampleType;
  DeferredOreContext ctx(nullptr);
  auto textureType = [&](const Sampling& shader, const char* fragment) {
    auto layout = makeBindGroupLayoutFromBindingMap(
        ctx,
        bindingMapForEntries(&shader, "vs", &shader, fragment),
        0,
        nullptr,
        0,
        &shader,
        &shader,
        "vs",
        fragment);
    return layout->findEntry(0)->textureSampleType;
  };
  Sampling shader(true);
  CHECK(textureType(shader, "fs_sample") == SampleType::floatFilterable);
  CHECK(textureType(shader, "fs_load") == SampleType::floatUnfilterable);
  // Older bakes only know the file's pairs.
  CHECK(textureType(Sampling(false), "fs_load") == SampleType::floatFilterable);

  // GL binds s only to the texture the entry point samples with it.
  PipelineDesc desc;
  desc.vertexModule = &shader;
  desc.vertexEntryPoint = "vs";
  desc.fragmentModule = &shader;
  desc.fragmentEntryPoint = "fs_load";
  auto pipeline = make_rcp<TestPipeline>(desc);
  REQUIRE(pipeline->m_textureSamplerPairs.size() == 1);
  CHECK(pipeline->m_textureSamplerPairs[0] == TextureSamplerPair{0, 1, 0, 2});

  // A layout declaring t unfilterable only refuses the entry that samples t.
  BindGroupLayoutEntry entries[3]{};
  populateBindGroupLayoutEntries(entries, 3, shader.m_bindingMap, 0);
  entries[0].textureSampleType = SampleType::floatUnfilterable;
  BindGroupLayoutDesc layoutDesc;
  layoutDesc.entries = entries;
  layoutDesc.entryCount = 3;
  auto layout = ctx.makeBindGroupLayout(layoutDesc);
  BindGroupLayout* layouts[] = {layout.get()};
  desc.bindGroupLayouts = layouts;
  desc.bindGroupLayoutCount = 1;
  auto validate = [&](const char* fragment) {
    desc.fragmentEntryPoint = fragment;
    std::string error;
    validatePipelineDesc(
        desc,
        BindingMap(),
        NativeSlotScope::perStage,
        LayoutSlots::bound,
        &error);
    return error;
  };
  CHECK(validate("fs_load").empty());
  CHECK(contains(
      validate("fs_sample"),
      "the layout declares this texture unfilterable"));
}

namespace
{
void putU32(std::vector<uint8_t>& out, uint32_t v)
{
  for (int shift = 0; shift < 32; shift += 8)
    out.push_back(static_cast<uint8_t>(v >> shift));
}

// A bare RSTB holding one MSL variant and one tagged section.
std::vector<uint8_t> rstbWithSection(
    const std::vector<RstbEntry>& entries,
    uint8_t tag,
    const std::vector<uint8_t>& section)
{
  const uint8_t source[] = {'m', 's', 'l'};
  const std::vector<uint8_t> blob = buildWholeModuleContainer(
      entries,
      source,
      sizeof(source));

  std::vector<uint8_t> rstb;
  putU32(rstb, 0x52535442u);
  rstb.insert(rstb.end(), {4, 0, 1, 1});
  rstb.push_back(static_cast<uint8_t>(ShaderTarget::msl));
  putU32(rstb, 0);
  putU32(rstb, static_cast<uint32_t>(blob.size()));
  rstb.push_back(tag);
  rstb.push_back(static_cast<uint8_t>(section.size()));
  rstb.push_back(static_cast<uint8_t>(section.size() >> 8));
  rstb.insert(rstb.end(), section.begin(), section.end());
  rstb.insert(rstb.end(), blob.begin(), blob.end());
  return rstb;
}
} // namespace

// A backend looks an entry point up by the name its source gave it, which is
// not always the one the script wrote.
TEST_CASE(
    "a compute entry point's workgroup reaches its module",
    "[ore][entry_layout]")
{
  RstbEntry vertex;
  vertex.logical = vertex.physical = "vs_main";
  RstbEntry compute;
  compute.stage = 2;
  compute.logical = "main";
  compute.physical = "main_";
  RstbWorkgroup main;
  main.name = "main";
  main.size[0] = 8;
  main.size[1] = 4;
  main.size[2] = 2;
  main.memory = {256, 4};
  RstbWorkgroup elsewhere;
  elsewhere.name = "elsewhere";

  const std::vector<uint8_t> rstb = rstbWithSection(
      {vertex, compute},
      kRstbWorkgroupsTag,
      encodeWorkgroups({elsewhere, main}));
  ShaderAsset asset;
  REQUIRE(decodeBareRstb(asset, rstb.data(), (uint32_t)rstb.size()));

  struct Module : ShaderModule
  {
    using ShaderModule::m_workgroups;
  } module;
  bool visited = visitShaderAssetModules(
      ShaderTarget::msl,
      asset,
      [&](const ShaderModuleDesc& desc,
          uint32_t,
          uint32_t,
          const std::vector<RstbEntryView>&) {
        decodeWorkgroups(
            desc.workgroupBytes,
            desc.workgroupBytesSize,
            module.m_workgroups);
        return true;
      });
  REQUIRE(visited);

  REQUIRE(module.m_workgroups.size() == 1);
  const RstbWorkgroup* found = module.workgroup("main_");
  REQUIRE(found != nullptr);
  CHECK(found->size[0] == 8);
  CHECK(found->size[1] == 4);
  CHECK(found->size[2] == 2);
  CHECK(found->memory == std::vector<uint32_t>{256, 4});
  CHECK(module.workgroup("main") == nullptr);
  CHECK(module.workgroup("vs_main_") == nullptr);
}

namespace
{
struct WritingModule : ShaderModule
{
  using ShaderModule::m_fragmentOutputs;
};

// Kind in the low four bits and component count in the high four.
constexpr uint8_t kFloat4 = 0x41;
constexpr uint8_t kUint1 = 0x13;
constexpr uint8_t kUint2 = 0x23;
constexpr uint8_t kUint4 = 0x43;
constexpr uint8_t kSint4 = 0x42;
} // namespace

TEST_CASE(
    "what a fragment entry point writes reaches its module",
    "[ore][entry_layout]")
{
  RstbEntry vertex;
  vertex.logical = vertex.physical = "vs_main";
  RstbEntry ids;
  ids.stage = 1;
  ids.logical = "ids";
  ids.physical = "ids_";
  RstbEntry lit;
  lit.stage = 1;
  lit.logical = lit.physical = "lit";

  const std::vector<uint8_t> rstb = rstbWithSection(
      {vertex, ids, lit},
      kRstbFragmentOutputsTag,
      encodeFragmentOutputs(
          {{"lit", {kFloat4}}, {"ids", {kFloat4, 0, kUint2}}}));
  ShaderAsset asset;
  REQUIRE(decodeBareRstb(asset, rstb.data(), (uint32_t)rstb.size()));

  WritingModule module;
  bool visited = visitShaderAssetModules(
      ShaderTarget::msl,
      asset,
      [&](const ShaderModuleDesc& desc,
          uint32_t,
          uint32_t,
          const std::vector<RstbEntryView>&) {
        decodeFragmentOutputs(
            desc.fragmentOutputBytes,
            desc.fragmentOutputBytesSize,
            module.m_fragmentOutputs);
        return true;
      });
  REQUIRE(visited);

  REQUIRE(module.m_fragmentOutputs.size() == 2);
  const RstbFragmentOutputs* found = module.fragmentOutputs("ids_");
  REQUIRE(found != nullptr);
  CHECK(found->kind(0) == FragmentOutputKind::floating);
  CHECK(found->components(0) == 4);
  CHECK(found->kind(1) == FragmentOutputKind::none);
  CHECK(found->kind(2) == FragmentOutputKind::uint);
  CHECK(found->components(2) == 2);
  CHECK(found->kind(3) == FragmentOutputKind::none);
  CHECK(module.fragmentOutputs("ids") == nullptr);
  CHECK(module.fragmentOutputs("vs_main") == nullptr);
}

TEST_CASE(
    "an integer color target takes a u32 output and nothing else",
    "[ore][entry_layout]")
{
  WritingModule module;
  module.m_fragmentOutputs = {
      {"mixed", {kFloat4, kUint1, kUint2, kUint4}},
      {"narrow", {kUint1}},
      {"signed", {kSint4}}};
  PipelineDesc desc{};
  desc.fragmentModule = &module;
  desc.fragmentEntryPoint = "mixed";
  desc.colorCount = 4;
  desc.colorTargets[0].format = TextureFormat::rgba8unorm;
  desc.colorTargets[1].format = TextureFormat::r32uint;
  desc.colorTargets[2].format = TextureFormat::rg32uint;
  desc.colorTargets[3].format = TextureFormat::rgba8uint;
  std::string error;
  auto refusal = [&](const PipelineDesc& d) {
    error.clear();
    CHECK_FALSE(validateColorTargets(d, &error));
    return error;
  };
  CHECK(validateColorTargets(desc, &error));
  // A wider output than the format has channels is fine.
  desc.colorTargets[2].format = TextureFormat::r32uint;
  CHECK(validateColorTargets(desc, &error));

  PipelineDesc blended = desc;
  blended.colorTargets[0].blendEnabled = true;
  CHECK(validateColorTargets(blended, &error));
  blended.colorTargets[3].blendEnabled = true;
  CHECK(
      refusal(blended) ==
      "color target 3: an integer format takes no blending");

  PipelineDesc multisampled = desc;
  multisampled.sampleCount = 4;
  CHECK(
      refusal(multisampled) ==
      "color target 1: an integer format takes no multisampling");

  PipelineDesc floatToInteger = desc;
  floatToInteger.colorTargets[0].format = TextureFormat::rgba8uint;
  CHECK(
      refusal(floatToInteger) ==
      "color target 0: an unsigned integer format takes a u32 output from "
      "the fragment entry point");

  PipelineDesc integerToFloat = desc;
  integerToFloat.colorTargets[1].format = TextureFormat::rgba16float;
  CHECK(
      refusal(integerToFloat) ==
      "color target 1: the fragment entry point writes an integer to a "
      "format that is not one");

  PipelineDesc narrow = desc;
  narrow.fragmentEntryPoint = "narrow";
  narrow.colorCount = 1;
  narrow.colorTargets[0].format = TextureFormat::rg32uint;
  CHECK(
      refusal(narrow) ==
      "color target 0: the fragment output has fewer components than the "
      "format");

  PipelineDesc signedOutput = narrow;
  signedOutput.fragmentEntryPoint = "signed";
  signedOutput.colorTargets[0].format = TextureFormat::rgba8uint;
  CHECK(
      refusal(signedOutput) ==
      "color target 0: an unsigned integer format takes a u32 output from "
      "the fragment entry point");

  // An entry point that writes nothing there, and a bake with no record,
  // whose outputs are floats.
  PipelineDesc unwritten = narrow;
  unwritten.colorCount = 2;
  unwritten.colorTargets[0].format = TextureFormat::r32uint;
  unwritten.colorTargets[1].format = TextureFormat::r32uint;
  CHECK(
      refusal(unwritten).rfind("color target 1: an unsigned integer", 0) == 0);
  WritingModule unrecorded;
  PipelineDesc older = narrow;
  older.fragmentModule = &unrecorded;
  CHECK(refusal(older).rfind("color target 0: an unsigned integer", 0) == 0);
  older.colorTargets[0].format = TextureFormat::rgba8unorm;
  CHECK(validateColorTargets(older, &error));

  // A target the entry point is known to leave alone takes no write mask,
  // though still no blending. With no record it may be written as floats.
  unwritten.colorTargets[1].writeMask = ColorWriteMask::none;
  CHECK(validateColorTargets(unwritten, &error));
  unwritten.colorTargets[1].blendEnabled = true;
  CHECK(
      refusal(unwritten) ==
      "color target 1: an integer format takes no blending");
  older.colorTargets[0].format = TextureFormat::r32uint;
  older.colorTargets[0].writeMask = ColorWriteMask::none;
  CHECK(refusal(older).rfind("color target 0: an unsigned integer", 0) == 0);
}

// Dawn asserts on a module that does not say so.
TEST_CASE("a WGSL module built from an asset says it is WGSL", "[ore]")
{
  const uint32_t* offsets = ore_compute_shaders::kShaderOffsets;
  ShaderAsset asset;
  REQUIRE(decodeBareRstb(
      asset,
      ore_compute_shaders::kShaderData + offsets[0],
      offsets[1] - offsets[0]));
  for (ShaderTarget target : {ShaderTarget::wgsl, ShaderTarget::msl})
  {
    ShaderLanguage language = ShaderLanguage::glsl;
    REQUIRE(visitShaderAssetModules(
        target,
        asset,
        [&](const ShaderModuleDesc& desc,
            uint32_t,
            uint32_t,
            const std::vector<RstbEntryView>&) {
          language = desc.language;
          return true;
        }));
    CHECK((language == ShaderLanguage::wgsl) == (target == ShaderTarget::wgsl));
  }
}

// Unreal and Direct3D 12 read HLSL too, and cannot build a compute module.
TEST_CASE("a context without compute gets no compute modules", "[ore]")
{
  const uint32_t* offsets = ore_compute_shaders::kShaderOffsets;
  ShaderAsset asset;
  REQUIRE(decodeBareRstb(
      asset,
      ore_compute_shaders::kShaderData + offsets[0],
      offsets[1] - offsets[0]));
  for (bool compute : {true, false})
  {
    int computeModules = 0;
    int drawModules = 0;
    REQUIRE(visitShaderAssetModules(
        ShaderTarget::hlsl,
        asset,
        [&](const ShaderModuleDesc& desc,
            uint32_t,
            uint32_t,
            const std::vector<RstbEntryView>&) {
          (desc.stage == ShaderStage::compute ? computeModules : drawModules)++;
          return true;
        },
        compute));
    CHECK(computeModules == (compute ? 1 : 0));
    CHECK(drawModules == 2);
  }
}

namespace
{
struct BakedModule : ShaderModule
{
  explicit BakedModule(const ShaderModuleDesc& desc)
  {
    applyBindingMapFromDesc(desc);
  }
};

constexpr size_t kDispatched = 7;
constexpr size_t kThirteenth = 28;
constexpr size_t kSeventeenth = 35;

std::vector<uint8_t> bakedFixture(size_t index)
{
  const uint32_t* offsets = ore_compute_shaders::kShaderOffsets;
  const uint8_t* data = ore_compute_shaders::kShaderData;
  return {data + offsets[index], data + offsets[index + 1]};
}

// `rstb` with its variant for target `from` filed under `to`.
std::vector<uint8_t> retargeted(
    std::vector<uint8_t> rstb,
    uint8_t from,
    uint8_t to)
{
  constexpr size_t kVariantCount = 6;
  constexpr size_t kVariants = 8;
  constexpr size_t kVariantSize = 9;
  for (size_t i = 0; i < rstb[kVariantCount]; ++i)
  {
    uint8_t& target = rstb[kVariants + i * kVariantSize];
    if (target == from)
      target = to;
  }
  return rstb;
}

struct BakedEntry
{
  std::string name;
  ShaderStage stage;
  rcp<ShaderModule> module;
};

// The `target` module of each entry point of `rstb`, by the name it was
// written with. Empty when the asset has none a runtime can read.
std::vector<BakedEntry> entryModules(
    ShaderTarget target,
    const std::vector<uint8_t>& rstb)
{
  ShaderAsset asset;
  REQUIRE(decodeBareRstb(asset, rstb.data(), (uint32_t)rstb.size()));
  std::vector<BakedEntry> modules;
  const bool visited = visitShaderAssetModules(
      target,
      asset,
      [&](const ShaderModuleDesc& desc,
          uint32_t first,
          uint32_t,
          const std::vector<RstbEntryView>& entries) {
        modules.push_back(
            {entries[first].logical,
             desc.stage,
             rcp<ShaderModule>(new BakedModule(desc))});
        return true;
      });
  if (!visited)
    modules.clear();
  return modules;
}

std::vector<BakedEntry> hlslModules(const std::vector<uint8_t>& rstb)
{
  return entryModules(ShaderTarget::hlsl, rstb);
}

std::vector<BakedEntry> glslModules(const std::vector<uint8_t>& rstb)
{
  return entryModules(ShaderTarget::glsl, rstb);
}

ShaderModule* named(const std::vector<BakedEntry>& modules, const char* entry)
{
  for (const BakedEntry& baked : modules)
  {
    if (baked.name == entry)
      return baked.module.get();
  }
  FAIL("no entry point " << entry);
  return nullptr;
}

// The MSL module of `rstb` and what its entries were written as, by their
// WGSL names. No module when the asset has no MSL a runtime can read.
struct BakedMsl
{
  rcp<ShaderModule> module;
  std::map<std::string, std::string> written;
};

BakedMsl mslModule(const std::vector<uint8_t>& rstb)
{
  ShaderAsset asset;
  REQUIRE(decodeBareRstb(asset, rstb.data(), (uint32_t)rstb.size()));
  BakedMsl baked;
  visitShaderAssetModules(
      ShaderTarget::msl,
      asset,
      [&](const ShaderModuleDesc& desc,
          uint32_t,
          uint32_t,
          const std::vector<RstbEntryView>& entries) {
        baked.module = rcp<ShaderModule>(new BakedModule(desc));
        for (const RstbEntryView& entry : entries)
          baked.written[entry.logical] = entry.physical;
        return true;
      });
  return baked;
}

constexpr ShaderTarget kEveryTarget[] = {
    ShaderTarget::wgsl,
    ShaderTarget::glsl,
    ShaderTarget::msl,
    ShaderTarget::hlsl,
    ShaderTarget::spirv};

bool loads(const std::vector<uint8_t>& rstb, ShaderTarget target)
{
  ShaderAsset asset;
  REQUIRE(decodeBareRstb(asset, rstb.data(), (uint32_t)rstb.size()));
  size_t modules = 0;
  return visitShaderAssetModules(
             target,
             asset,
             [&](const ShaderModuleDesc&,
                 uint32_t,
                 uint32_t,
                 const std::vector<RstbEntryView>&) {
               ++modules;
               return true;
             }) &&
         modules > 0;
}

// Where `rstb`'s `target` variant starts.
size_t variantOf(const std::vector<uint8_t>& rstb, uint8_t target)
{
  ShaderAsset asset;
  REQUIRE(decodeBareRstb(asset, rstb.data(), (uint32_t)rstb.size()));
  const auto variant = asset.findShader(target);
  REQUIRE(!variant.empty());
  return variant.data() - asset.rstb().data();
}

// Where the first of the binding maps in `rstb`'s `target` variant that lists
// a binding starts.
size_t firstMapOf(const std::vector<uint8_t>& rstb, uint8_t target)
{
  const size_t at = variantOf(rstb, target);
  std::vector<RstbEntryView> maps;
  REQUIRE(parsePerEntryContainer(
      rstb.data() + at,
      static_cast<uint32_t>(rstb.size() - at),
      maps));
  for (const RstbEntryView& entry : maps)
  {
    BindingMap map;
    REQUIRE(BindingMap::fromBlob(entry.source, entry.sourceSize, &map));
    REQUIRE(!entry.physical.empty());
    if (map.size() != 0)
      return entry.source - rstb.data();
  }
  FAIL("no entry binds anything");
  return 0;
}

// A map's first byte is its blob version.
std::vector<uint8_t> withUnreadableMap(
    std::vector<uint8_t> rstb,
    uint8_t target)
{
  rstb[firstMapOf(rstb, target)] ^= 0xff;
  return rstb;
}

// The entry's written name ends where its map's four byte size starts.
std::vector<uint8_t> withAnotherWrittenName(
    std::vector<uint8_t> rstb,
    uint8_t target)
{
  rstb[firstMapOf(rstb, target) - 5] ^= 0x01;
  return rstb;
}

struct HandModule : ShaderModule
{};

// `e` at `slot` in each stage of its mask.
BindingMap::Entry slotted(BindingMap::Entry e, uint16_t slot)
{
  for (size_t stage = 0; stage < 3; ++stage)
  {
    e.backendSlot[stage] = (e.stageMask & (1u << stage)) != 0
                               ? slot
                               : BindingMap::kAbsent;
  }
  return e;
}

BindingMap registersOf(const BindingMap::Entry& e)
{
  BindingMap map;
  map.push(e);
  map.finalize();
  return map;
}

bool sameLayoutRow(const BindingMap::Entry& a, const BindingMap::Entry& b)
{
  return a.group == b.group && a.binding == b.binding && a.kind == b.kind &&
         a.textureViewDim == b.textureViewDim &&
         a.textureSampleType == b.textureSampleType &&
         a.textureMultisampled == b.textureMultisampled &&
         a.minBindingSize == b.minBindingSize;
}

// `file` at its entries' registers, which must keep each of its rows.
void checkRowsKept(
    const BindingMap& file,
    const ShaderModule* vertex,
    const ShaderModule* fragment,
    const ShaderModule* compute)
{
  BindingMap map = file;
  applyEntryRegisters(map, vertex, "main", fragment, "main", compute, "main");
  REQUIRE(map.size() == file.size());
  for (size_t i = 0; i < map.size(); ++i)
    CHECK(sameLayoutRow(map.at(i), file.at(i)));
}
} // namespace

// The file's count puts its thirteenth uniform buffer on the register our
// draw base cbuffer takes, in every stage.
TEST_CASE(
    "a pipeline reads each stage at its entry's hlsl registers",
    "[ore][entry_layout]")
{
  const auto modules = hlslModules(bakedFixture(kThirteenth));
  ShaderModule* vertex = named(modules, "vs_cover");
  ShaderModule* fragment = named(modules, "fs_thirteenth");
  using Stage = BindingMap::Stage;
  const ResourceKind kUniform = ResourceKind::UniformBuffer;

  const BindingMap file = bindingMapForEntries(
      vertex,
      "main",
      fragment,
      "main");
  CHECK(file.lookup(1, 11, kUniform, Stage::FS) == 12);
  std::string error;
  CHECK(!validateRegisterLimits(file, hlslRegisterLimit, "Direct3D", &error));

  BindingMap map = file;
  applyEntryRegisters(map, vertex, "main", fragment, "main", nullptr, nullptr);
  CHECK(map.size() == 2);
  CHECK(map.lookup(0, 0, kUniform, Stage::FS) == 0);
  CHECK(map.lookup(1, 11, kUniform, Stage::FS) == 1);
  for (Stage unread : {Stage::VS, Stage::CS})
  {
    CHECK(map.lookup(0, 0, kUniform, unread) == BindingMap::kAbsent);
    CHECK(map.lookup(1, 11, kUniform, unread) == BindingMap::kAbsent);
  }
  error.clear();
  INFO(error);
  CHECK(validateRegisterLimits(map, hlslRegisterLimit, "Direct3D", &error));

  // Layouts keep the file's numbers, which the pipeline does not bind at.
  DeferredOreContext ctx(nullptr);
  rcp<BindGroupLayout> owned[2];
  BindGroupLayout* layouts[2];
  for (uint32_t g = 0; g < 2; ++g)
  {
    owned[g] = makeBindGroupLayoutFromBindingMap(ctx, file, g);
    REQUIRE(owned[g] != nullptr);
    layouts[g] = owned[g].get();
  }
  CHECK(layouts[1]->findEntry(11)->nativeSlotFS == 12);
  PipelineDesc desc;
  desc.vertexModule = vertex;
  desc.vertexEntryPoint = "main";
  desc.fragmentModule = fragment;
  desc.fragmentEntryPoint = "main";
  desc.colorTargets[0].format = TextureFormat::rgba8unorm;
  desc.colorCount = 1;
  desc.bindGroupLayouts = layouts;
  desc.bindGroupLayoutCount = 2;
  CHECK(validatePipelineDesc(
      desc,
      map,
      NativeSlotScope::perStage,
      LayoutSlots::ignored,
      &error));
  CHECK(error.empty());
}

TEST_CASE(
    "an asset from before per entry hlsl registers reads at its file's",
    "[ore][entry_layout]")
{
  const std::vector<uint8_t> baked = bakedFixture(kThirteenth);
  const uint8_t kUnread = 200;
  // The registers are missing, so the HLSL beside them cannot be bound.
  CHECK(hlslModules(retargeted(baked, kHlslEntryRegistersTarget, kUnread))
            .empty());

  const auto older = hlslModules(retargeted(
      retargeted(baked, kHlslEntryRegistersTarget, kUnread),
      kHlslEntriesTarget,
      static_cast<uint8_t>(ShaderTarget::hlsl)));
  REQUIRE(older.size() == 3);
  ShaderModule* vertex = named(older, "vs_cover");
  ShaderModule* fragment = named(older, "fs_thirteenth");
  CHECK(!vertex->m_entryRegisters);
  const BindingMap file = bindingMapForEntries(
      vertex,
      "main",
      fragment,
      "main");
  BindingMap map = file;
  applyEntryRegisters(map, vertex, "main", fragment, "main", nullptr, nullptr);
  CHECK(map.toBlob() == file.toBlob());
}

TEST_CASE(
    "an asset whose entry registers do not parse has no hlsl to bind",
    "[ore][entry_layout]")
{
  const std::vector<uint8_t> baked = bakedFixture(kThirteenth);
  REQUIRE(!hlslModules(baked).empty());
  CHECK(
      hlslModules(withUnreadableMap(baked, kHlslEntryRegistersTarget)).empty());
  CHECK(hlslModules(withAnotherWrittenName(baked, kHlslEntryRegistersTarget))
            .empty());
}

// The file's count puts `ran` on the second storage buffer binding point.
TEST_CASE(
    "a gl compute pipeline reads at its entry's own numbers",
    "[ore][entry_layout]")
{
  const auto modules = glslModules(bakedFixture(kDispatched));
  ShaderModule* compute = named(modules, "cs_ran");
  REQUIRE(compute != nullptr);
  using Stage = BindingMap::Stage;
  const ResourceKind kStorage = ResourceKind::StorageBufferRW;
  BindingMap map = bindingMapForComputeEntry(compute, "main");
  CHECK(map.lookup(0, 1, kStorage, Stage::CS) == 1);
  applyEntryRegisters(map, nullptr, nullptr, nullptr, nullptr, compute, "main");
  CHECK(map.size() == 1);
  CHECK(map.lookup(0, 1, kStorage, Stage::CS) == 0);

  // A draw's storage stays at the file's, which both of its stages read.
  ShaderModule* fragment = named(modules, "fs_ran");
  REQUIRE(fragment != nullptr);
  CHECK(!fragment->m_entryRegisters);
  CHECK(
      fragment->m_bindingMap
          .lookup(0, 2, ResourceKind::StorageBufferRO, Stage::FS) == 2);
}

TEST_CASE(
    "an asset from before per entry gl numbers reads at its file's",
    "[ore][entry_layout]")
{
  const auto older = glslModules(
      retargeted(bakedFixture(kDispatched), kGlslEntryNumbersTarget, 200));
  ShaderModule* compute = named(older, "cs_ran");
  REQUIRE(compute != nullptr);
  CHECK(!compute->m_entryRegisters);
}

TEST_CASE(
    "an asset whose gl entry numbers do not parse has no glsl to bind",
    "[ore][entry_layout]")
{
  const std::vector<uint8_t> baked = bakedFixture(kDispatched);
  REQUIRE(!glslModules(baked).empty());
  CHECK(glslModules(withUnreadableMap(baked, kGlslEntryNumbersTarget)).empty());
  CHECK(glslModules(withAnotherWrittenName(baked, kGlslEntryNumbersTarget))
            .empty());
}

TEST_CASE("an asset whose binding map does not parse is refused", "[ore]")
{
  for (ShaderTarget target : kEveryTarget)
  {
    INFO("target " << static_cast<int>(target));
    std::vector<uint8_t> rstb = bakedFixture(0);
    CHECK(loads(rstb, target));
    // A map's first two bytes are its blob and allocator versions.
    const size_t map = variantOf(rstb, bindingMapTargetFor(target));
    for (size_t version : {map, map + 1})
    {
      rstb[version]++;
      CHECK(!loads(rstb, target));
      rstb[version]--;
    }
  }
}

// Signed in production, so a failure here is a published file that no longer
// loads.
TEST_CASE("a published file's shaders load for every backend", "[ore]")
{
  const std::vector<uint8_t> file = ReadFile("assets/luau_shader_signed.riv");
  const std::vector<uint8_t> baked = bakedFixture(0);
  const auto magic = baked.begin();
  size_t shaders = 0;
  for (auto at = file.begin();
       (at = std::search(at, file.end(), magic, magic + 4)) != file.end();
       ++at)
  {
    ++shaders;
    const std::vector<uint8_t> rstb(at, file.end());
    for (ShaderTarget target : kEveryTarget)
    {
      INFO("target " << static_cast<int>(target));
      CHECK(loads(rstb, target));
    }
  }
  CHECK(shaders == 2);
}

// The file's count puts its seventeenth sampler past Metal's table.
TEST_CASE(
    "a pipeline reads each stage at its entry's metal slots",
    "[ore][entry_layout]")
{
  const BakedMsl baked = mslModule(bakedFixture(kSeventeenth));
  REQUIRE(baked.module != nullptr);
  const ShaderModule* module = baked.module.get();
  const char* vertex = baked.written.at("vs_cover").c_str();
  using Stage = BindingMap::Stage;
  const ResourceKind kSampler = ResourceKind::Sampler;

  const char* last = baked.written.at("fs_seventeenth").c_str();
  const BindingMap file = bindingMapForEntries(module, vertex, module, last);
  CHECK(file.lookup(2, 0, kSampler, Stage::FS) == 16);
  BindingMap map = file;
  applyEntryRegisters(map, module, vertex, module, last, nullptr, nullptr);
  CHECK(map.size() == file.size());
  CHECK(map.lookup(0, 0, kSampler, Stage::FS) == 0);
  CHECK(map.lookup(1, 0, kSampler, Stage::FS) == 1);
  CHECK(map.lookup(2, 0, kSampler, Stage::FS) == 2);
  for (Stage unread : {Stage::VS, Stage::CS})
    CHECK(map.lookup(2, 0, kSampler, unread) == BindingMap::kAbsent);

  const char* sixteen = baked.written.at("fs_sixteen").c_str();
  map = bindingMapForEntries(module, vertex, module, sixteen);
  applyEntryRegisters(map, module, vertex, module, sixteen, nullptr, nullptr);
  CHECK(map.lookup(1, 7, kSampler, Stage::FS) == 15);
}

TEST_CASE(
    "an asset within metal's tables reads at its file's slots",
    "[ore][entry_layout]")
{
  const BakedMsl baked = mslModule(bakedFixture(kThirteenth));
  REQUIRE(baked.module != nullptr);
  const ShaderModule* module = baked.module.get();
  CHECK(module->m_entrySlots.empty());
  const char* vertex = baked.written.at("vs_cover").c_str();
  const char* fragment = baked.written.at("fs_thirteenth").c_str();
  const BindingMap file = bindingMapForEntries(
      module,
      vertex,
      module,
      fragment);
  BindingMap map = file;
  applyEntryRegisters(map, module, vertex, module, fragment, nullptr, nullptr);
  CHECK(map.toBlob() == file.toBlob());
}

TEST_CASE(
    "an asset whose entry slots are missing or do not parse has no msl to "
    "bind",
    "[ore][entry_layout]")
{
  const std::vector<uint8_t> baked = bakedFixture(kSeventeenth);
  REQUIRE(mslModule(baked).module != nullptr);
  const uint8_t kUnread = 200;
  CHECK(
      mslModule(retargeted(baked, kMslEntrySlotsTarget, kUnread)).module ==
      nullptr);
  CHECK(
      mslModule(withUnreadableMap(baked, kMslEntrySlotsTarget)).module ==
      nullptr);
  // The pipeline finds an entry's slots by the name its MSL was written with.
  CHECK(
      mslModule(withAnotherWrittenName(baked, kMslEntrySlotsTarget)).module ==
      nullptr);
}

// Two variables on one binding, each stage reading its own, stay two rows of
// the file's map.
TEST_CASE(
    "entry registers leave no row for a stage the pipeline does not run",
    "[ore][entry_layout]")
{
  HandModule vertex;
  vertex.m_entryRegisters = registersOf(
      slotted(row(0, 0, ResourceKind::Sampler, BindingMap::kStageVertex), 0));
  HandModule fragment;
  fragment.m_entryRegisters = registersOf(slotted(
      row(0, 0, ResourceKind::ComparisonSampler, BindingMap::kStageFragment),
      0));

  BindingMap map;
  map.push(slotted(row(0, 0, ResourceKind::Sampler), 0));
  map.push(slotted(row(0, 0, ResourceKind::ComparisonSampler), 1));
  map.finalize();
  applyEntryRegisters(
      map,
      &vertex,
      "main",
      &fragment,
      "main",
      nullptr,
      nullptr);
  REQUIRE(map.size() == 1);
  CHECK(
      map.at(0).stageMask ==
      (BindingMap::kStageVertex | BindingMap::kStageFragment));
  CHECK(map.at(0).backendSlot[0] == 0);
  CHECK(map.at(0).backendSlot[1] == 0);
  CHECK(map.at(0).backendSlot[2] == BindingMap::kAbsent);
}

// Direct3D 11 binds a binding from one row, so two rows may only be left
// where the layout check refuses the pipeline, as it does at the file's
// numbers.
TEST_CASE(
    "entry registers keep stages apart only where one layout entry cannot "
    "take both",
    "[ore][entry_layout]")
{
  const auto texture = [](TextureViewDim dim, TextureSampleType type) {
    BindingMap::Entry e = row(0, 0, ResourceKind::SampledTexture);
    e.textureViewDim = dim;
    e.textureSampleType = type;
    return e;
  };
  const auto sized = [](ResourceKind kind, uint32_t size) {
    BindingMap::Entry e = row(0, 0, kind);
    e.minBindingSize = size;
    return e;
  };
  const auto stored = [&](TextureFormat format) {
    BindingMap::Entry e = sized(
        ResourceKind::StorageTexture,
        static_cast<uint32_t>(format) | (2u << 8));
    e.textureViewDim = TextureViewDim::D2;
    return e;
  };
  const BindingMap::Entry flat = row(0, 0, ResourceKind::SampledTexture);
  BindingMap::Entry multisampled = flat;
  multisampled.textureMultisampled = true;
  struct Pair
  {
    BindingMap::Entry rows[2];
    bool apart;
  };
  const Pair kPairs[] = {
      {{row(0, 0, ResourceKind::UniformBuffer), flat}, true},
      {{row(0, 0, ResourceKind::UniformBuffer),
        row(0, 0, ResourceKind::Sampler)},
       true},
      {{row(0, 0, ResourceKind::UniformBuffer),
        sized(ResourceKind::StorageBufferRO, 16)},
       true},
      {{flat, row(0, 0, ResourceKind::Sampler)}, true},
      {{flat, texture(TextureViewDim::Cube, TextureSampleType::Float)}, true},
      {{flat, texture(TextureViewDim::D2, TextureSampleType::Sint)}, true},
      {{texture(TextureViewDim::D2, TextureSampleType::Uint),
        texture(TextureViewDim::D2, TextureSampleType::Sint)},
       true},
      {{sized(ResourceKind::StorageBufferRW, 16),
        sized(ResourceKind::StorageBufferRO, 16)},
       true},
      {{stored(TextureFormat::rgba8unorm), stored(TextureFormat::r32float)},
       true},
      {{stored(TextureFormat::r32float), stored(TextureFormat::r32float)},
       false},
      {{flat, texture(TextureViewDim::Undefined, TextureSampleType::Float)},
       false},
      {{flat, texture(TextureViewDim::D2, TextureSampleType::Undefined)},
       false},
      {{sized(ResourceKind::StorageBufferRO, 16),
        sized(ResourceKind::StorageBufferRO, 32)},
       false},
      {{flat, texture(TextureViewDim::D2, TextureSampleType::Depth)}, false},
      {{flat, multisampled}, true},
      {{row(0, 0, ResourceKind::Sampler),
        row(0, 0, ResourceKind::ComparisonSampler)},
       false},
      {{sized(ResourceKind::UniformBuffer, 16),
        sized(ResourceKind::UniformBuffer, 32)},
       false},
  };
  DeferredOreContext ctx(nullptr);
  size_t index = 0;
  for (const Pair& pair : kPairs)
  {
    for (size_t first : {0, 1})
    {
      INFO("pair " << index << ", the vertex stage reads row " << first);
      // The file numbers its two variables apart; each entry counts one.
      BindingMap file;
      file.push(slotted(pair.rows[0], 0));
      file.push(slotted(pair.rows[1], 1));
      file.finalize();
      BindingMap::Entry read[2] = {pair.rows[first], pair.rows[1 - first]};
      read[0].stageMask = BindingMap::kStageVertex;
      read[1].stageMask = BindingMap::kStageFragment;
      HandModule vertex;
      vertex.m_entryRegisters = registersOf(slotted(read[0], 0));
      HandModule fragment;
      fragment.m_entryRegisters = registersOf(slotted(read[1], 0));

      BindingMap map = file;
      applyEntryRegisters(
          map,
          &vertex,
          "main",
          &fragment,
          "main",
          nullptr,
          nullptr);
      REQUIRE(map.size() == (pair.apart ? 2 : 1));
      uint8_t stages = 0;
      for (size_t i = 0; i < map.size(); ++i)
      {
        const BindingMap::Entry& e = map.at(i);
        if (pair.apart)
        {
          const size_t reader = sameLayoutRow(e, read[0]) ? 0 : 1;
          CHECK(sameLayoutRow(e, read[reader]));
          CHECK(e.stageMask == read[reader].stageMask);
        }
        for (size_t stage = 0; stage < 3; ++stage)
        {
          const bool reads = (e.stageMask & (1u << stage)) != 0;
          CHECK(e.backendSlot[stage] == (reads ? 0 : BindingMap::kAbsent));
        }
        stages |= e.stageMask;
      }
      CHECK(stages == (BindingMap::kStageVertex | BindingMap::kStageFragment));
      if (!pair.apart)
      {
        CHECK(
            map.at(0).minBindingSize ==
            std::max(pair.rows[0].minBindingSize, pair.rows[1].minBindingSize));
      }

      // Rows left apart are rows no one layout entry passes the check with.
      bool taken = false;
      for (const BindingMap::Entry& e : pair.rows)
      {
        rcp<BindGroupLayout> layout = makeBindGroupLayoutFromBindingMap(
            ctx,
            registersOf(e),
            0);
        REQUIRE(layout != nullptr);
        BindGroupLayout* layouts[] = {layout.get()};
        taken = taken ||
                validateLayoutsAgainstBindingMap(file, layouts, 1, nullptr);
      }
      CHECK(taken != pair.apart);
    }
    ++index;
  }
}

// A row the registers describe differently from the file would leave the
// pipeline with a row no stage binds.
TEST_CASE(
    "entry registers keep every row of a baked file's pipelines",
    "[ore][entry_layout]")
{
  size_t pipelines = 0;
  for (size_t i = 0; i < ore_compute_shaders::kShaderCount; ++i)
  {
    const auto modules = hlslModules(bakedFixture(i));
    for (const BakedEntry& a : modules)
    {
      INFO(ore_compute_shaders::kShaderNames[i] << " " << a.name);
      if (a.stage == ShaderStage::compute)
      {
        checkRowsKept(
            bindingMapForComputeEntry(a.module.get(), "main"),
            nullptr,
            nullptr,
            a.module.get());
        ++pipelines;
      }
      if (a.stage != ShaderStage::vertex)
        continue;
      for (const BakedEntry& b : modules)
      {
        if (b.stage != ShaderStage::fragment)
          continue;
        INFO(b.name);
        checkRowsKept(
            bindingMapForEntries(
                a.module.get(),
                "main",
                b.module.get(),
                "main"),
            a.module.get(),
            b.module.get(),
            nullptr);
        ++pipelines;
      }
    }
  }
  CHECK(pipelines > 20);
}
