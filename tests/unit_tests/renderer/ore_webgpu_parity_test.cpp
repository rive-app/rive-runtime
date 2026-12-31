/*
 * Copyright 2026 Rive
 */

// Dawn's bind group and layout checks run on every backend. The deferred
// context validates at record time, so no GPU is needed.

#include "rive/renderer/ore/cmd/ore_deferred_context.hpp"
#include "rive/renderer/ore/ore_bind_group_layout.hpp"
#include "rive/renderer/ore/ore_script_guards.hpp"

#include <catch.hpp>
#include <string>
#include <vector>

using namespace rive;
using namespace rive::ore;
using namespace rive::ore::cmd;

namespace
{
using SampleType = BindGroupLayoutEntry::SampleType;

BindGroupLayoutEntry entry(uint32_t binding, BindingKind kind)
{
  BindGroupLayoutEntry e{};
  e.binding = binding;
  e.kind = kind;
  return e;
}

BindGroupLayoutEntry texture(
    uint32_t binding,
    SampleType type = SampleType::floatFilterable,
    TextureViewDimension dimension = TextureViewDimension::texture2D)
{
  BindGroupLayoutEntry e = entry(binding, BindingKind::sampledTexture);
  e.textureSampleType = type;
  e.textureViewDim = dimension;
  return e;
}

rcp<BindGroupLayout> layoutOf(
    Context& ctx,
    const std::vector<BindGroupLayoutEntry>& entries)
{
  BindGroupLayoutDesc desc;
  desc.entries = entries.data();
  desc.entryCount = static_cast<uint32_t>(entries.size());
  return ctx.makeBindGroupLayout(desc);
}

rcp<TextureView> viewOf(
    Context& ctx,
    TextureFormat format,
    uint32_t sampleCount = 1,
    TextureAspect aspect = TextureAspect::all)
{
  TextureDesc td;
  td.width = 4;
  td.height = 4;
  td.format = format;
  td.sampleCount = sampleCount;
  rcp<Texture> tex = ctx.makeTexture(td);
  TextureViewDesc vd;
  vd.texture = tex.get();
  vd.aspect = aspect;
  return ctx.makeTextureView(vd);
}

std::string textureError(
    DeferredOreContext& ctx,
    const BindGroupLayoutEntry& layoutEntry,
    const rcp<TextureView>& view)
{
  auto layout = layoutOf(ctx, {layoutEntry});
  BindGroupDesc::TexEntry tex{layoutEntry.binding, view.get()};
  BindGroupDesc desc;
  desc.layout = layout.get();
  desc.textures = &tex;
  desc.textureCount = 1;
  ctx.clearLastError();
  return ctx.makeBindGroup(desc) != nullptr ? "" : ctx.lastError();
}

std::string samplerError(
    DeferredOreContext& ctx,
    const BindGroupLayoutEntry& layoutEntry,
    const SamplerDesc& samplerDesc)
{
  auto layout = layoutOf(ctx, {layoutEntry});
  auto sampler = ctx.makeSampler(samplerDesc);
  BindGroupDesc::SampEntry samp{layoutEntry.binding, sampler.get()};
  BindGroupDesc desc;
  desc.layout = layout.get();
  desc.samplers = &samp;
  desc.samplerCount = 1;
  ctx.clearLastError();
  return ctx.makeBindGroup(desc) != nullptr ? "" : ctx.lastError();
}

bool contains(const std::string& s, const char* part)
{
  return s.find(part) != std::string::npos;
}
} // namespace

TEST_CASE("a bind group fills every layout entry exactly once", "[ore][webgpu]")
{
  DeferredOreContext ctx(nullptr);
  auto layout = layoutOf(
      ctx,
      {entry(0, BindingKind::uniformBuffer),
       texture(1),
       entry(2, BindingKind::sampler)});
  BufferDesc bd{};
  bd.usage = BufferUsage::uniform;
  bd.size = 256;
  auto buffer = ctx.makeBuffer(bd);
  BindGroupDesc::UBOEntry ubo{0, buffer.get(), 0, 0};
  BindGroupDesc desc;
  desc.layout = layout.get();
  desc.ubos = &ubo;
  desc.uboCount = 1;

  CHECK(ctx.makeBindGroup(desc) == nullptr);
  CHECK(contains(ctx.lastError(), "@group(0) @binding(1)"));
  CHECK(contains(ctx.lastError(), "leaves this texture empty"));

  auto view = viewOf(ctx, TextureFormat::rgba8unorm);
  auto sampler = ctx.makeSampler({});
  BindGroupDesc::TexEntry tex{1, view.get()};
  BindGroupDesc::SampEntry samps[2] = {{2, sampler.get()}, {2, sampler.get()}};
  desc.textures = &tex;
  desc.textureCount = 1;
  desc.samplers = samps;
  desc.samplerCount = 2;
  CHECK(ctx.makeBindGroup(desc) == nullptr);
  CHECK(contains(ctx.lastError(), "more than once"));

  desc.samplerCount = 1;
  ctx.clearLastError();
  CHECK(ctx.makeBindGroup(desc) != nullptr);
}

TEST_CASE("an entry with no resource is refused", "[ore][webgpu]")
{
  DeferredOreContext ctx(nullptr);
  auto layout = layoutOf(ctx, {entry(0, BindingKind::sampler)});
  BindGroupDesc::SampEntry samp{0, nullptr};
  BindGroupDesc desc;
  desc.layout = layout.get();
  desc.samplers = &samp;
  desc.samplerCount = 1;
  CHECK(ctx.makeBindGroup(desc) == nullptr);
  CHECK(contains(ctx.lastError(), "@binding(0): binds no sampler"));
}

TEST_CASE("an entry the layout lacks is refused", "[ore][webgpu]")
{
  DeferredOreContext ctx(nullptr);
  auto layout = layoutOf(ctx, {entry(0, BindingKind::sampler)});
  auto sampler = ctx.makeSampler({});
  BindGroupDesc::SampEntry samps[2] = {{0, sampler.get()}, {1, sampler.get()}};
  BindGroupDesc desc;
  desc.layout = layout.get();
  desc.samplers = samps;
  desc.samplerCount = 2;
  CHECK(ctx.makeBindGroup(desc) == nullptr);
  CHECK(contains(ctx.lastError(), "@binding(1): the layout has no sampler"));
}

TEST_CASE(
    "uniform buffers need uniform usage and 256 byte offsets",
    "[ore][webgpu]")
{
  DeferredOreContext ctx(nullptr);
  auto layout = layoutOf(ctx, {entry(0, BindingKind::uniformBuffer)});
  auto bind = [&](BufferUsage usage, uint32_t offset) -> std::string {
    BufferDesc bd{};
    bd.usage = usage;
    bd.size = 1024;
    auto buffer = ctx.makeBuffer(bd);
    BindGroupDesc::UBOEntry ubo{0, buffer.get(), offset, 64};
    BindGroupDesc desc;
    desc.layout = layout.get();
    desc.ubos = &ubo;
    desc.uboCount = 1;
    ctx.clearLastError();
    return ctx.makeBindGroup(desc) != nullptr ? "" : ctx.lastError();
  };
  CHECK(bind(BufferUsage::uniform, 256).empty());
  CHECK(contains(bind(BufferUsage::uniform, 64), "not a multiple of 256"));
  CHECK(contains(bind(BufferUsage::vertex, 0), "without uniform usage"));
}

TEST_CASE("samplers fill only bindings of their own type", "[ore][webgpu]")
{
  DeferredOreContext ctx(nullptr);
  SamplerDesc linear;
  linear.minFilter = Filter::linear;
  linear.magFilter = Filter::linear;
  SamplerDesc compare;
  compare.compare = CompareFunction::less;
  SamplerDesc linearCompare = linear;
  linearCompare.compare = CompareFunction::less;

  BindGroupLayoutEntry nonFiltering = entry(0, BindingKind::sampler);
  nonFiltering.samplerNonFiltering = true;
  CHECK(contains(
      samplerError(ctx, nonFiltering, linear),
      "give it nearest filters"));
  CHECK(samplerError(ctx, nonFiltering, SamplerDesc{}).empty());

  BindGroupLayoutEntry filtering = entry(0, BindingKind::sampler);
  CHECK(samplerError(ctx, filtering, linear).empty());
  CHECK(contains(
      samplerError(ctx, filtering, compare),
      "binds a comparison sampler"));

  BindGroupLayoutEntry comparison = entry(0, BindingKind::comparisonSampler);
  CHECK(contains(
      samplerError(ctx, comparison, SamplerDesc{}),
      "has no compare function"));
  CHECK(samplerError(ctx, comparison, linearCompare).empty());
}

TEST_CASE(
    "a view fills only entries its format can be read as",
    "[ore][webgpu]")
{
  DeferredOreContext ctx(nullptr);
  auto r32 = viewOf(ctx, TextureFormat::r32float);
  // A device not yet known leaves the filtering to replay.
  CHECK(textureError(ctx, texture(0), r32).empty());
  ReplayCaps caps;
  caps.featuresKnown = true;
  DeferredOreContext device(caps);
  CHECK(contains(
      textureError(device, texture(0), viewOf(device, TextureFormat::r32float)),
      "filters only with the float32Filterable feature"));
  CHECK(textureError(ctx, texture(0, SampleType::floatUnfilterable), r32)
            .empty());

  auto depth = viewOf(ctx, TextureFormat::depth32float);
  CHECK(textureError(ctx, texture(0, SampleType::depth), depth).empty());
  CHECK(textureError(ctx, texture(0, SampleType::floatUnfilterable), depth)
            .empty());
  CHECK(contains(textureError(ctx, texture(0), depth), "as a float texture"));

  auto color = viewOf(ctx, TextureFormat::rgba8unorm);
  CHECK(contains(
      textureError(ctx, texture(0, SampleType::depth), color),
      "as a depth texture"));

  auto both = viewOf(ctx, TextureFormat::depth24plusStencil8);
  CHECK(contains(
      textureError(ctx, texture(0, SampleType::depth), both),
      "both depth and stencil"));
  auto depthOnly = viewOf(
      ctx,
      TextureFormat::depth24plusStencil8,
      1,
      TextureAspect::depthOnly);
  CHECK(textureError(ctx, texture(0, SampleType::depth), depthOnly).empty());
}

TEST_CASE(
    "a view matches the declared dimension and sample count",
    "[ore][webgpu]")
{
  DeferredOreContext ctx(nullptr);
  auto flat = viewOf(ctx, TextureFormat::rgba8unorm);
  CHECK(contains(
      textureError(
          ctx,
          texture(
              0,
              SampleType::floatFilterable,
              TextureViewDimension::array2D),
          flat),
      "binds a 2d view where the shader declares a 2d array"));

  auto msaa = viewOf(ctx, TextureFormat::rgba8unorm, 4);
  CHECK(contains(
      textureError(ctx, texture(0), msaa),
      "binds a multisampled view"));
}

namespace
{
// A layout entry for a storage texture of `format`; `access` bit 0 stores and
// bit 1 loads.
BindGroupLayoutEntry storageEntry(
    uint32_t binding,
    TextureFormat format,
    uint32_t access = 1)
{
  BindGroupLayoutEntry e = entry(binding, BindingKind::storageTexture);
  e.minBindingSize = access << 8 | static_cast<uint32_t>(format);
  e.visibility.mask = StageVisibility::kFragment | StageVisibility::kCompute;
  return e;
}

rcp<TextureView> storageView(
    Context& ctx,
    TextureFormat format,
    bool storageBinding = true,
    uint32_t mips = 1)
{
  TextureDesc td;
  td.width = 4;
  td.height = 4;
  td.format = format;
  td.storageBinding = storageBinding;
  td.numMipmaps = mips;
  rcp<Texture> tex = ctx.makeTexture(td);
  TextureViewDesc vd;
  vd.texture = tex.get();
  vd.mipCount = mips;
  return ctx.makeTextureView(vd);
}
} // namespace

TEST_CASE(
    "a vertex stage sees only a storage texture it loads from",
    "[ore][webgpu]")
{
  DeferredOreContext ctx(nullptr);
  BindGroupLayoutEntry stored = storageEntry(2, TextureFormat::rgba16float);
  auto drawn = layoutOf(ctx, {entry(0, BindingKind::sampledTexture), stored});
  BindGroupLayoutEntry loaded = storageEntry(3, TextureFormat::rgba16float, 2);
  loaded.visibility.mask |= StageVisibility::kVertex;
  auto read = layoutOf(ctx, {loaded});
  for (uint32_t access : {1u, 3u})
  {
    BindGroupLayoutEntry visible = storageEntry(
        2,
        TextureFormat::r32float,
        access);
    visible.visibility.mask |= StageVisibility::kVertex;
    auto seen = layoutOf(ctx, {visible});
    BindGroupLayout* layouts[] = {drawn.get(), read.get(), seen.get()};
    std::string error;
    CHECK(validateStageLimits(layouts, 2, &error));
    CHECK_FALSE(validateStageLimits(layouts, 3, &error));
    CHECK(contains(
        error,
        "@group(2) @binding(2): a storage texture that is stored to cannot "
        "be visible to the vertex stage"));
  }
}

TEST_CASE(
    "a pipeline's storage texture layout is one the device takes",
    "[ore][webgpu]")
{
  ReplayCaps caps;
  caps.featuresKnown = true;
  caps.features.storageTextures = true;
  caps.features.storageTextureRead = true;
  DeferredOreContext with(caps);
  caps.features.storageTextureRead = false;
  DeferredOreContext older(caps);
  caps.features.storageTextures = false;
  DeferredOreContext without(caps);
  DeferredOreContext unknown(nullptr);
  auto refusal = [](DeferredOreContext& ctx, const BindGroupLayoutEntry& e) {
    auto layout = layoutOf(ctx, {entry(0, BindingKind::sampledTexture), e});
    BindGroupLayout* layouts[] = {layout.get()};
    std::string error;
    validateStorageTextureLayouts(&ctx, layouts, 1, &error);
    return error;
  };
  const BindGroupLayoutEntry stored = storageEntry(2, TextureFormat::r32uint);
  CHECK(refusal(with, stored).empty());
  CHECK(refusal(unknown, stored).empty());
  CHECK(contains(
      refusal(without, stored),
      "@group(0) @binding(2): storage textures require the storageTextures "
      "feature"));
  const BindGroupLayoutEntry loaded = storageEntry(
      2,
      TextureFormat::rgba8unorm,
      2);
  CHECK(refusal(with, loaded).empty());
  CHECK(contains(
      refusal(older, loaded),
      "@group(0) @binding(2): a read or read_write storage texture requires "
      "the storageTextureRead feature"));
  CHECK(refusal(older, stored).empty());
  for (TextureFormat format : {TextureFormat::r32float, TextureFormat::r32uint})
  {
    const BindGroupLayoutEntry both = storageEntry(2, format, 3);
    CHECK(refusal(with, both).empty());
    CHECK(refusal(unknown, both).empty());
    CHECK(contains(
        refusal(older, both),
        "@group(0) @binding(2): a read or read_write storage texture "
        "requires the storageTextureRead feature"));
  }
  CHECK(contains(
      refusal(with, storageEntry(2, TextureFormat::rgba8unorm, 3)),
      "@group(0) @binding(2): a read_write storage texture is of format "
      "r32float or r32uint"));
  // A layout whose bytes are a script's own.
  BindGroupLayoutEntry unstorable = storageEntry(2, TextureFormat::r8unorm);
  BindGroupLayoutEntry past = stored;
  past.minBindingSize = 0x1FF;
  for (const BindGroupLayoutEntry& bad :
       {storageEntry(2, TextureFormat::r32uint, 0),
        storageEntry(2, TextureFormat::r32uint, 4),
        unstorable,
        past})
  {
    CHECK(contains(
        refusal(with, bad),
        "@group(0) @binding(2): the layout's storage texture is not of an "
        "access and a format every WebGPU device takes"));
  }
  BindGroupLayoutEntry boxed = stored;
  boxed.textureViewDim = TextureViewDimension::cube;
  CHECK(contains(
      refusal(with, boxed),
      "@group(0) @binding(2): WebGPU has no cube storage texture"));
  for (TextureViewDimension shaped :
       {TextureViewDimension::array2D, TextureViewDimension::texture3D})
  {
    boxed.textureViewDim = shaped;
    CHECK(refusal(with, boxed).empty());
  }
  // A group without one is never refused.
  CHECK(refusal(without, entry(2, BindingKind::sampler)).empty());
}

TEST_CASE(
    "a storage texture binds a view of the dimension declared",
    "[ore][webgpu]")
{
  DeferredOreContext ctx(nullptr);
  const BindGroupLayoutEntry stored = storageEntry(
      0,
      TextureFormat::rgba16float);
  TextureDesc td;
  td.width = 4;
  td.height = 4;
  td.depthOrArrayLayers = 4;
  td.format = TextureFormat::rgba16float;
  td.storageBinding = true;
  td.type = TextureType::array2D;
  rcp<Texture> layered = ctx.makeTexture(td);
  td.type = TextureType::texture3D;
  rcp<Texture> volume = ctx.makeTexture(td);
  const char* const
      kRefusal = "the view's dimension is not the storage texture's";

  TextureViewDesc vd;
  vd.texture = layered.get();
  vd.baseLayer = 1;
  rcp<TextureView> oneLayer = ctx.makeTextureView(vd);
  CHECK(textureError(ctx, stored, oneLayer).empty());
  // A script's default count is the one layer too.
  vd.layerCount = 0;
  CHECK(textureError(ctx, stored, ctx.makeTextureView(vd)).empty());

  BindGroupLayoutEntry layers = stored;
  layers.textureViewDim = TextureViewDimension::array2D;
  vd.dimension = TextureViewDimension::array2D;
  rcp<TextureView> restOfLayers = ctx.makeTextureView(vd);
  REQUIRE(restOfLayers->layerCount() == 3);
  CHECK(textureError(ctx, layers, restOfLayers).empty());
  CHECK(contains(textureError(ctx, stored, restOfLayers), kRefusal));
  CHECK(contains(textureError(ctx, layers, oneLayer), kRefusal));

  BindGroupLayoutEntry deep = stored;
  deep.textureViewDim = TextureViewDimension::texture3D;
  vd.texture = volume.get();
  vd.dimension = TextureViewDimension::texture3D;
  vd.baseLayer = 0;
  rcp<TextureView> slices = ctx.makeTextureView(vd);
  CHECK(textureError(ctx, deep, slices).empty());
  CHECK(contains(textureError(ctx, layers, slices), kRefusal));
  CHECK(contains(textureError(ctx, deep, restOfLayers), kRefusal));
}

TEST_CASE(
    "a storage texture binds one mip of a texture made for it",
    "[ore][webgpu]")
{
  DeferredOreContext ctx(nullptr);
  const BindGroupLayoutEntry stored = storageEntry(
      0,
      TextureFormat::rgba16float);
  CHECK(textureError(ctx, stored, storageView(ctx, TextureFormat::rgba16float))
            .empty());
  CHECK(contains(
      textureError(
          ctx,
          stored,
          storageView(ctx, TextureFormat::rgba16float, false)),
      "a storage texture binds a view of a texture made with storageBinding"));
  CHECK(contains(
      textureError(ctx, stored, storageView(ctx, TextureFormat::rgba8unorm)),
      "the view's format is not the one the shader declares"));
  CHECK(contains(
      textureError(
          ctx,
          stored,
          storageView(ctx, TextureFormat::rgba16float, true, 2)),
      "a storage texture binds a view of one mip"));

  // A device known to have none refuses the bind.
  ReplayCaps caps;
  caps.featuresKnown = true;
  DeferredOreContext without(caps);
  CHECK(contains(
      textureError(
          without,
          stored,
          storageView(without, TextureFormat::rgba16float)),
      "binding storage textures is not supported here"));
  caps.features.storageTextures = true;
  DeferredOreContext with(caps);
  CHECK(
      textureError(with, stored, storageView(with, TextureFormat::rgba16float))
          .empty());
}

TEST_CASE(
    "pipeline layouts stay within WebGPU's per stage limits",
    "[ore][webgpu]")
{
  std::vector<BindGroupLayoutEntry> samplers;
  for (uint32_t i = 0; i < 17; ++i)
    samplers.push_back(entry(i, BindingKind::sampler));
  DeferredOreContext ctx(nullptr);
  auto wide = layoutOf(ctx, samplers);
  BindGroupLayout* layouts[] = {wide.get()};
  std::string error;
  CHECK_FALSE(validateStageLimits(layouts, 1, &error));
  CHECK(contains(error, "vertex stage 17 samplers"));

  samplers.pop_back();
  auto full = layoutOf(ctx, samplers);
  layouts[0] = full.get();
  CHECK(validateStageLimits(layouts, 1, &error));

  std::vector<BindGroupLayoutEntry> dynamic;
  for (uint32_t i = 0; i < 9; ++i)
  {
    dynamic.push_back(entry(i, BindingKind::uniformBuffer));
    dynamic.back().hasDynamicOffset = true;
  }
  auto offsets = layoutOf(ctx, dynamic);
  layouts[0] = offsets.get();
  CHECK_FALSE(validateStageLimits(layouts, 1, &error));
  CHECK(contains(error, "9 dynamic uniform buffers"));

  std::vector<BindGroupLayoutEntry> written = {
      entry(3, BindingKind::storageBufferRW)};
  written[0].visibility.mask = StageVisibility::kFragment |
                               StageVisibility::kCompute;
  auto fragment = layoutOf(ctx, written);
  layouts[0] = fragment.get();
  CHECK(validateStageLimits(layouts, 1, &error));
  written[0].visibility.mask |= StageVisibility::kVertex;
  auto vertex = layoutOf(ctx, written);
  layouts[0] = vertex.get();
  CHECK_FALSE(validateStageLimits(layouts, 1, &error));
  CHECK(contains(
      error,
      "@group(0) @binding(3): a read_write storage buffer cannot be visible "
      "to the vertex stage"));

  std::vector<BindGroupLayoutEntry> computed;
  for (uint32_t i = 0; i < 9; ++i)
  {
    computed.push_back(entry(i, BindingKind::storageBufferRW));
    computed.back().visibility.mask = StageVisibility::kCompute;
  }
  auto crowded = layoutOf(ctx, computed);
  layouts[0] = crowded.get();
  CHECK_FALSE(validateStageLimits(layouts, 1, &error));
  CHECK(contains(error, "compute stage 9 storage buffers"));
}

TEST_CASE(
    "a draw's layouts stay within what the device binds in its stages",
    "[ore][webgpu]")
{
  ReplayCaps caps;
  caps.featuresKnown = true;
  caps.features.maxStorageBuffersInFragmentStage = 4;
  caps.features.maxStorageTexturesInFragmentStage = 4;
  // As GL on a Mali, whose vertex stage binds neither.
  DeferredOreContext mali(caps);
  DeferredOreContext unknown(nullptr);
  auto refusal = [](DeferredOreContext& ctx,
                    const std::vector<BindGroupLayoutEntry>& entries) {
    auto layout = layoutOf(ctx, entries);
    BindGroupLayout* layouts[] = {layout.get()};
    std::string error;
    validateDrawStageStorage(&ctx, layouts, 1, &error);
    return error;
  };

  std::vector<BindGroupLayoutEntry> buffers;
  for (uint32_t i = 0; i < 4; ++i)
  {
    buffers.push_back(entry(i, BindingKind::storageBufferRO));
    buffers.back().visibility.mask = StageVisibility::kFragment |
                                     StageVisibility::kCompute;
  }
  CHECK(refusal(mali, buffers).empty());
  buffers.push_back(entry(4, BindingKind::storageBufferRW));
  buffers.back().visibility.mask = StageVisibility::kFragment;
  CHECK(contains(
      refusal(mali, buffers),
      "the layouts give the fragment stage 5 storage buffers, and this "
      "device binds 4 in a fragment stage"));
  CHECK(refusal(unknown, buffers).empty());
  // A compute stage is counted against WebGPU's eight alone.
  buffers.back().visibility.mask = StageVisibility::kCompute;
  CHECK(refusal(mali, buffers).empty());

  std::vector<BindGroupLayoutEntry> read = {
      entry(0, BindingKind::storageBufferRO)};
  read[0].visibility.mask = StageVisibility::kVertex;
  CHECK(contains(
      refusal(mali, read),
      "the layouts give the vertex stage 1 storage buffers, and this device "
      "binds 0 in a vertex stage"));
  CHECK(refusal(unknown, read).empty());

  BindGroupLayoutEntry loaded = storageEntry(0, TextureFormat::r32float, 2);
  loaded.visibility.mask = StageVisibility::kVertex;
  CHECK(contains(
      refusal(mali, {loaded}),
      "the layouts give the vertex stage 1 storage textures, and this device "
      "binds 0 in a vertex stage"));
  loaded.visibility.mask = StageVisibility::kFragment;
  CHECK(refusal(mali, {loaded}).empty());
}

// Following WebGPU's auto layout, so a 32 bit float texture read only with
// textureLoad binds on the web.
TEST_CASE(
    "float textures no sampler reads become unfilterable",
    "[ore][webgpu]")
{
  BindingMap bm;
  auto push = [&](uint8_t binding, ResourceKind kind) {
    BindingMap::Entry e{};
    e.group = 0;
    e.binding = binding;
    e.kind = kind;
    e.stageMask = BindingMap::kStageFragment;
    e.backendSlot[static_cast<size_t>(BindingMap::Stage::FS)] = binding;
    if (kind == ResourceKind::SampledTexture)
    {
      e.textureViewDim = TextureViewDim::D2;
      e.textureSampleType = TextureSampleType::Float;
    }
    bm.push(e);
  };
  push(0, ResourceKind::SampledTexture);
  push(1, ResourceKind::SampledTexture);
  push(2, ResourceKind::Sampler);
  bm.finalize();
  bm.computeLayoutIds();

  struct PairSource : ShaderModule
  {};
  PairSource sampledFirst;
  sampledFirst.m_textureSamplerPairs = {{0, 0, 0, 2}};

  auto sampleTypeOf = [](const rcp<BindGroupLayout>& layout, uint32_t b) {
    return layout->findEntry(b)->textureSampleType;
  };
  DeferredOreContext ctx(nullptr);
  auto inferred = makeBindGroupLayoutFromBindingMap(
      ctx,
      bm,
      0,
      nullptr,
      0,
      nullptr,
      &sampledFirst);
  REQUIRE(inferred != nullptr);
  CHECK(sampleTypeOf(inferred, 0) == SampleType::floatFilterable);
  CHECK(sampleTypeOf(inferred, 1) == SampleType::floatUnfilterable);

  // Without a pair source the pairings are unknown, so nothing changes, and
  // the two layouts must not intern as one.
  auto unknown = makeBindGroupLayoutFromBindingMap(ctx, bm, 0);
  REQUIRE(unknown != nullptr);
  CHECK(sampleTypeOf(unknown, 1) == SampleType::floatFilterable);
  CHECK(unknown.get() != inferred.get());
}

// A layout built from a file that never samples a texture declares it
// unfilterable, so a pipeline whose shader samples it must be refused.
TEST_CASE(
    "a pipeline cannot sample an unfilterable texture with filtering",
    "[ore][webgpu]")
{
  struct PairSource : ShaderModule
  {};
  PairSource shader;
  shader.m_textureSamplerPairs = {{0, 1, 0, 2}};

  DeferredOreContext ctx(nullptr);
  auto validate = [&](SampleType type, bool nonFiltering) {
    BindGroupLayoutEntry samp = entry(2, BindingKind::sampler);
    samp.samplerNonFiltering = nonFiltering;
    auto layout = layoutOf(ctx, {texture(1, type), samp});
    BindGroupLayout* layouts[] = {layout.get()};
    PipelineDesc desc;
    desc.vertexModule = &shader;
    desc.fragmentModule = &shader;
    desc.bindGroupLayouts = layouts;
    desc.bindGroupLayoutCount = 1;
    std::string error;
    validatePipelineDesc(
        desc,
        BindingMap(),
        NativeSlotScope::perStage,
        LayoutSlots::bound,
        &error);
    return error;
  };
  CHECK(contains(
      validate(SampleType::floatUnfilterable, false),
      "@binding(1): the layout declares this texture "
      "unfilterable"));
  CHECK(validate(SampleType::floatUnfilterable, true).empty());
  CHECK(validate(SampleType::floatFilterable, false).empty());
}

static std::string attachmentError(
    const RenderPassDesc& pass,
    const Context* context = nullptr)
{
  std::string error;
  validateColorAttachments(context, pass, &error);
  return error;
}

TEST_CASE(
    "a color attachment names the slice of a 3D view it renders into",
    "[ore][webgpu]")
{
  DeferredOreContext ctx(nullptr);
  TextureDesc td;
  td.width = 4;
  td.height = 4;
  td.depthOrArrayLayers = 4;
  td.format = TextureFormat::rgba8unorm;
  td.renderTarget = true;
  td.numMipmaps = 2;
  td.type = TextureType::texture3D;
  rcp<Texture> volume = ctx.makeTexture(td);
  td.type = TextureType::array2D;
  rcp<Texture> layered = ctx.makeTexture(td);

  TextureViewDesc vd;
  vd.texture = volume.get();
  vd.dimension = TextureViewDimension::texture3D;
  vd.mipCount = 1;
  rcp<TextureView> slices = ctx.makeTextureView(vd);
  vd.baseMipLevel = 1;
  rcp<TextureView> smaller = ctx.makeTextureView(vd);
  TextureViewDesc layerDesc;
  layerDesc.texture = layered.get();
  layerDesc.baseLayer = 1;
  layerDesc.mipCount = 1;
  rcp<TextureView> layer = ctx.makeTextureView(layerDesc);
  REQUIRE(slices);
  REQUIRE(smaller);
  REQUIRE(layer);

  RenderPassDesc pass;
  ColorAttachment& first = pass.colorAttachments[0];
  ColorAttachment& second = pass.colorAttachments[1];
  first.view = slices.get();
  CHECK(contains(attachmentError(pass), "needs a depthSlice"));
  first.depthSlice = 3;
  CHECK(attachmentError(pass).empty());
  ReplayCaps caps;
  caps.featuresKnown = true;
  for (bool sliced : {false, true})
  {
    caps.features.depthSlice = sliced;
    DeferredOreContext device(caps);
    CHECK(
        contains(attachmentError(pass, &device), "this device cannot render") ==
        !sliced);
  }
  // A recording that has yet to meet its device leaves it to replay.
  CHECK(attachmentError(pass, &ctx).empty());
  first.depthSlice = 4;
  CHECK(contains(attachmentError(pass), "depthSlice 4 exceeds the 4 slices"));
  first.view = smaller.get();
  first.depthSlice = 2;
  CHECK(contains(attachmentError(pass), "depthSlice 2 exceeds the 2 slices"));
  first.depthSlice = 1;
  CHECK(attachmentError(pass).empty());

  pass.colorCount = 2;
  second.view = smaller.get();
  second.depthSlice = 0;
  CHECK(attachmentError(pass).empty());
  second.depthSlice = 1;
  CHECK(contains(attachmentError(pass), "the same slice of a texture"));
  // The same slice of another level is another place.
  second.view = slices.get();
  CHECK(attachmentError(pass).empty());

  // A multiview attachment writes a layer for each view from its own.
  TextureViewDesc pairDesc;
  pairDesc.texture = layered.get();
  pairDesc.dimension = TextureViewDimension::array2D;
  pairDesc.mipCount = 1;
  pairDesc.layerCount = 2;
  rcp<TextureView> pairs[3];
  for (uint32_t base = 0; base < 3; ++base)
  {
    pairDesc.baseLayer = base;
    pairs[base] = ctx.makeTextureView(pairDesc);
    REQUIRE(pairs[base]);
  }
  RenderPassDesc views;
  views.multiview = 2;
  views.colorCount = 2;
  views.colorAttachments[0].view = pairs[0].get();
  views.colorAttachments[1].view = pairs[2].get();
  CHECK(attachmentError(views).empty());
  views.colorAttachments[1].view = pairs[1].get();
  CHECK(contains(attachmentError(views), "the same layer of a texture"));

  first = {};
  first.view = layer.get();
  second.resolveTarget = slices.get();
  CHECK(contains(attachmentError(pass), "resolveTarget cannot be a view of a"));
  // A volume has one sample, so a slice has nothing to resolve.
  second.resolveTarget = layer.get();
  CHECK(contains(attachmentError(pass), "needs a multisampled view"));
  second = {};
  second.view = layer.get();
  CHECK(contains(attachmentError(pass), "the same layer of a texture"));
  pass.colorCount = 1;
  CHECK(attachmentError(pass).empty());
  first.depthSlice = 0;
  CHECK(contains(attachmentError(pass), "only for a view of a 3D texture"));

  // Two multisampled views that resolve into one layer write it twice.
  TextureDesc msaaDesc;
  msaaDesc.width = 4;
  msaaDesc.height = 4;
  msaaDesc.format = TextureFormat::rgba8unorm;
  msaaDesc.renderTarget = true;
  msaaDesc.sampleCount = 4;
  rcp<Texture> msaaTextures[] = {
      ctx.makeTexture(msaaDesc),
      ctx.makeTexture(msaaDesc)};
  TextureViewDesc msaaViewDesc;
  msaaViewDesc.mipCount = 1;
  msaaViewDesc.texture = msaaTextures[0].get();
  rcp<TextureView> msaa0 = ctx.makeTextureView(msaaViewDesc);
  msaaViewDesc.texture = msaaTextures[1].get();
  rcp<TextureView> msaa1 = ctx.makeTextureView(msaaViewDesc);
  REQUIRE(msaa0);
  REQUIRE(msaa1);
  pass.colorCount = 2;
  first = {};
  first.view = msaa0.get();
  first.resolveTarget = layer.get();
  second = {};
  second.view = msaa1.get();
  CHECK(attachmentError(pass).empty());
  second.resolveTarget = layer.get();
  CHECK(contains(attachmentError(pass), "the same layer of a texture"));
  pass.colorCount = 1;

  td.renderTarget = false;
  rcp<Texture> sampled = ctx.makeTexture(td);
  layerDesc.texture = sampled.get();
  rcp<TextureView> sampledLayer = ctx.makeTextureView(layerDesc);
  REQUIRE(sampledLayer);
  first = {};
  first.view = sampledLayer.get();
  CHECK(contains(attachmentError(pass), "is made with renderTarget"));
}
