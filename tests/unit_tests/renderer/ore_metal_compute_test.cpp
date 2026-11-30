/*
 * Copyright 2026 Rive
 *
 * A compute pass writes a storage buffer and a draw reads it back, so what the
 * kernel computed is checked as pixels. From Metal source written here, from
 * the WGSL the scripting workspace baked as an exporter does, and through each
 * way a script's passes are recorded and replayed.
 */

#include "ore_test_backends.hpp"

#if defined(ORE_BACKEND_METAL) || defined(ORE_BACKEND_VK) ||                   \
    defined(ORE_BACKEND_D3D11) || defined(ORE_BACKEND_D3D12)
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/ore/cmd/ore_deferred_compute_pass.hpp"
#include "rive/renderer/ore/cmd/ore_deferred_context.hpp"
#include "rive/renderer/ore/ore_bind_group_layout.hpp"
#include "rive/renderer/ore/ore_binding_map.hpp"
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/ore/ore_render_pass.hpp"
#include "rive/renderer/ore/ore_rstb_entry_bindings.hpp"
#include "rive/renderer/ore/ore_rstb_workgroups.hpp"
#include "rive/renderer/ore/ore_shader_asset_modules.hpp"
#include "rive/renderer/ore/ore_shader_module.hpp"
#include "ore_compute_shaders.rstb.hpp"
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace rive;
using namespace rive::gpu;
using namespace rive::ore;

namespace
{
#if defined(ORE_BACKEND_METAL)
constexpr TestingWindow::Backend kMetal[] = {TestingWindow::Backend::metal};
#endif
#if defined(ORE_BACKEND_VK)
constexpr TestingWindow::Backend kVulkan[] = {TestingWindow::Backend::vk};
#endif
#if defined(ORE_BACKEND_D3D11)
constexpr TestingWindow::Backend kD3D11[] = {TestingWindow::Backend::d3d};
#endif
#if defined(ORE_BACKEND_D3D12)
constexpr TestingWindow::Backend kD3D12[] = {TestingWindow::Backend::d3d12};
#endif

#if defined(ORE_BACKEND_METAL)
// cs_main scales 64 values into `output` by way of a workgroup variable, which
// reads back zero unless Metal was given its size; fs_show paints three.
const char kMSL[] = R"(
#include <metal_stdlib>
using namespace metal;

struct Params { uint scale; };
struct Values { uint v[64]; };
struct Scratch { uint v[8]; };
struct VertexOut { float4 position [[position]]; };

kernel void cs_main(uint3 id [[thread_position_in_grid]],
                    uint3 local [[thread_position_in_threadgroup]],
                    constant Params& params [[buffer(0)]],
                    const device Values& input [[buffer(1)]],
                    device Values& output [[buffer(2)]],
                    threadgroup Scratch& scratch) {
    scratch.v[local.x] = input.v[id.x];
    threadgroup_barrier(mem_flags::mem_threadgroup);
    output.v[id.x] = scratch.v[local.x] * params.scale + 1u;
}

vertex VertexOut vs_cover(uint vid [[vertex_id]]) {
    const float2 positions[3] = {
        float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0)};
    VertexOut out;
    out.position = float4(positions[vid], 0.0, 1.0);
    return out;
}

fragment float4 fs_show(VertexOut in [[stage_in]],
                        const device Values& output [[buffer(2)]]) {
    return float4(float(output.v[5]) / 255.0,
                  float(output.v[6]) / 255.0,
                  float(output.v[63]) / 255.0,
                  1.0);
}
)";
#endif

constexpr int kSize = 32;
constexpr uint32_t kCount = 64;
constexpr uint32_t kBytes = kCount * sizeof(uint32_t);
#if defined(ORE_BACKEND_METAL)
constexpr uint8_t kCompute = BindingMap::kStageCompute;
constexpr uint8_t kFragment = BindingMap::kStageFragment;

BindingMap::Entry row(
    uint8_t binding,
    ResourceKind kind,
    uint8_t stageMask,
    uint32_t minBindingSize)
{
  BindingMap::Entry e{};
  e.binding = binding;
  e.kind = kind;
  e.stageMask = stageMask;
  for (int stage = 0; stage < 3; ++stage)
  {
    e.backendSlot[stage] = (stageMask & (1u << stage)) != 0
                               ? binding
                               : BindingMap::kAbsent;
  }
  e.minBindingSize = minBindingSize;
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
#endif

// A module and the names its source gave the three entry points.
struct Shader
{
  // One module per entry point of `entries`, the same one for all of them on
  // a target whose entry points share a module.
  std::vector<rcp<ShaderModule>> modules;
  std::string compute = "cs_main";
  std::string vertex = "vs_cover";
  std::string fragment = "fs_show";
  // Every entry point as written and as the bake named it.
  std::vector<std::pair<std::string, std::string>> entries;

  std::string physical(const char* logical) const
  {
    for (const auto& entry : entries)
    {
      if (entry.first == logical)
        return entry.second;
    }
    FAIL("the shader has no entry point " << logical);
    return {};
  }

  // The module that holds the entry point written as `logical`. HLSL names
  // every entry point main, so the bake's names cannot tell them apart.
  ShaderModule* moduleFor(const char* logical) const
  {
    for (size_t i = 0; i < entries.size(); ++i)
    {
      if (entries[i].first == logical)
        return modules[i].get();
    }
    return modules.empty() ? nullptr : modules[0].get();
  }

  // Where `compute`, `vertex` and `fragment` sit among the entry points.
  size_t computeIndex = 0;
  size_t vertexIndex = 0;
  size_t fragmentIndex = 0;
  ShaderModule* moduleAt(size_t index) const
  {
    return modules.empty() ? nullptr
                           : modules[index < modules.size() ? index : 0].get();
  }
  ShaderModule* computeModule() const { return moduleAt(computeIndex); }
  ShaderModule* vertexModule() const { return moduleAt(vertexIndex); }
  ShaderModule* fragmentModule() const { return moduleAt(fragmentIndex); }
};

#if defined(ORE_BACKEND_METAL)
Shader handWrittenShader(Context& ctx)
{
  BindingMap bindings;
  bindings.push(row(0, ResourceKind::UniformBuffer, kCompute, 4));
  bindings.push(row(1, ResourceKind::StorageBufferRO, kCompute, kBytes));
  bindings.push(
      row(2, ResourceKind::StorageBufferRW, kFragment | kCompute, kBytes));
  bindings.finalize();
  const std::vector<uint8_t> map = bindings.toBlob();
  const std::vector<uint8_t> entries = encodeEntryBindings(
      {uses(0, "vs_cover", {}),
       uses(1, "fs_show", {2}),
       uses(2, "cs_main", {0, 1, 2})});
  RstbWorkgroup workgroup;
  workgroup.name = "cs_main";
  workgroup.size[0] = 8;
  workgroup.memory = {8 * sizeof(uint32_t)};
  const std::vector<uint8_t> workgroups = encodeWorkgroups({workgroup});

  ShaderModuleDesc desc{};
  desc.code = kMSL;
  desc.codeSize = sizeof(kMSL) - 1;
  desc.bindingMapBytes = map.data();
  desc.bindingMapSize = static_cast<uint32_t>(map.size());
  desc.entryBindingBytes = entries.data();
  desc.entryBindingSize = static_cast<uint32_t>(entries.size());
  desc.workgroupBytes = workgroups.data();
  desc.workgroupBytesSize = static_cast<uint32_t>(workgroups.size());
  Shader shader;
  shader.modules = {ctx.makeShaderModule(desc)};
  return shader;
}
#endif

// Shader `index` of ore_compute_shaders.rstb.hpp, baked from WGSL.
Shader bakedShaderAt(Context& ctx, size_t index)
{
  const uint32_t* offsets = ore_compute_shaders::kShaderOffsets;
  ShaderAsset asset;
  REQUIRE(decodeBareRstb(
      asset,
      ore_compute_shaders::kShaderData + offsets[index],
      offsets[index + 1] - offsets[index]));
  Shader shader;
  const bool visited = visitShaderAssetModules(
      ctx.shaderTarget(),
      asset,
      [&](const ShaderModuleDesc& desc,
          uint32_t first,
          uint32_t count,
          const std::vector<RstbEntryView>& entries) {
        if (shader.entries.empty())
        {
          for (size_t i = 0; i < entries.size(); ++i)
          {
            const RstbEntryView& entry = entries[i];
            const bool compute = entry.stage == 2;
            const bool vertex = entry.stage == 0;
            (compute  ? shader.compute
             : vertex ? shader.vertex
                      : shader.fragment) = entry.physical;
            (compute  ? shader.computeIndex
             : vertex ? shader.vertexIndex
                      : shader.fragmentIndex) = i;
            shader.entries.emplace_back(entry.logical, entry.physical);
          }
          shader.modules.resize(entries.size());
        }
        // Direct3D compiles each entry point as a module of its own.
        rcp<ShaderModule> module = ctx.makeShaderModule(desc);
        for (uint32_t i = first; i < first + count; ++i)
          shader.modules[i] = module;
        return true;
      });
  REQUIRE(visited);
  return shader;
}

// The shader of kMSL, as WGSL.
Shader bakedShader(Context& ctx) { return bakedShaderAt(ctx, 0); }

// A compute pipeline and the layout of what its entry point binds.
rcp<ComputePipeline> computePipelineFor(
    Context& make,
    ShaderModule* module,
    const std::string& entry,
    rcp<BindGroupLayout>& layout)
{
  layout = makeBindGroupLayoutFromBindingMap(
      make,
      bindingMapForComputeEntry(module, entry.c_str()),
      0);
  REQUIRE(layout != nullptr);
  BindGroupLayout* layouts[] = {layout.get()};
  ComputePipelineDesc desc;
  desc.module = module;
  desc.entryPoint = entry.c_str();
  desc.bindGroupLayouts = layouts;
  desc.bindGroupLayoutCount = 1;
  std::string error;
  rcp<ComputePipeline> pipeline = make.makeComputePipeline(desc, &error);
  INFO("makeComputePipeline: " << error);
  REQUIRE(pipeline != nullptr);
  return pipeline;
}

// A draw of one triangle list into rgba8, and the layouts of what its entry
// points bind in the first `layoutCount` groups.
rcp<Pipeline> drawPipelineFor(
    Context& make,
    ShaderModule* vertexModule,
    const std::string& vertex,
    ShaderModule* fragmentModule,
    const std::string& fragment,
    rcp<BindGroupLayout>* outLayouts,
    uint32_t layoutCount)
{
  BindGroupLayout* layouts[kMaxBindGroups] = {};
  REQUIRE(layoutCount <= kMaxBindGroups);
  for (uint32_t g = 0; g < layoutCount; ++g)
  {
    outLayouts[g] = makeBindGroupLayoutFromBindingMap(
        make,
        bindingMapForEntries(
            vertexModule,
            vertex.c_str(),
            fragmentModule,
            fragment.c_str()),
        g);
    REQUIRE(outLayouts[g] != nullptr);
    layouts[g] = outLayouts[g].get();
  }
  PipelineDesc desc{};
  desc.vertexModule = vertexModule;
  desc.fragmentModule = fragmentModule;
  desc.vertexEntryPoint = vertex.c_str();
  desc.fragmentEntryPoint = fragment.c_str();
  desc.topology = PrimitiveTopology::triangleList;
  desc.colorTargets[0].format = TextureFormat::rgba8unorm;
  desc.colorCount = 1;
  desc.bindGroupLayouts = layouts;
  desc.bindGroupLayoutCount = layoutCount;
  std::string error;
  rcp<Pipeline> pipeline = make.makePipeline(desc, &error);
  INFO("makePipeline: " << error);
  REQUIRE(pipeline != nullptr);
  return pipeline;
}

rcp<Pipeline> drawPipelineFor(
    Context& make,
    ShaderModule* vertexModule,
    const std::string& vertex,
    ShaderModule* fragmentModule,
    const std::string& fragment,
    rcp<BindGroupLayout>& layout)
{
  return drawPipelineFor(
      make,
      vertexModule,
      vertex,
      fragmentModule,
      fragment,
      &layout,
      1);
}

RenderPassDesc clearInto(TextureView* target)
{
  RenderPassDesc desc{};
  desc.colorAttachments[0].view = target;
  desc.colorAttachments[0].loadOp = LoadOp::clear;
  desc.colorAttachments[0].storeOp = StoreOp::store;
  desc.colorAttachments[0].clearColor = {0.f, 0.f, 0.f, 1.f};
  desc.colorCount = 1;
  return desc;
}

void beginOreFrame(
    TestingWindow* window,
    ore_gm::OreGMContext& oreGM,
    RenderContext* renderContext)
{
  window->beginFrame({
      .name = "ore_metal_compute",
      .clearColor = 0xff000000,
      .doClear = true,
  });
  oreGM.beginFrame(renderContext);
}

// Draws `canvas` to the window and returns the window's pixels.
std::vector<uint8_t> readCanvas(TestingWindow* window, RenderCanvas* canvas)
{
  auto renderer = window->beginFrame({
      .name = "ore_metal_compute_read",
      .clearColor = 0xff000000,
      .doClear = true,
  });
  renderer->drawImage(
      canvas->renderImage(),
      {.filter = ImageFilter::nearest},
      BlendMode::srcOver,
      1);
  std::vector<uint8_t> px;
  window->endFrame(&px);
  REQUIRE(px.size() == static_cast<size_t>(kSize) * kSize * 4);
  return px;
}

void expectPixel(
    const std::vector<uint8_t>& px,
    int x,
    int y,
    const uint8_t (&rgb)[3])
{
  const uint8_t* p = &px[(static_cast<size_t>(y) * kSize + x) * 4];
  INFO(
      "pixel " << x << "," << y << " = " << +p[0] << "," << +p[1] << ","
               << +p[2]);
  for (int c = 0; c < 3; ++c)
    CHECK(std::abs(p[c] - rgb[c]) <= 2);
}

void expectCenterPixel(
    TestingWindow* window,
    RenderCanvas* canvas,
    const uint8_t (&rgb)[3])
{
  expectPixel(readCanvas(window, canvas), kSize / 2, kSize / 2, rgb);
}

rcp<Buffer> makeBuffer(
    Context& ctx,
    BufferUsage usage,
    const void* data,
    uint32_t size)
{
  BufferDesc desc{};
  desc.usage = usage;
  desc.size = size;
  desc.data = data;
  auto buffer = ctx.makeBuffer(desc);
  INFO("makeBuffer: " << ctx.lastError());
  REQUIRE(buffer != nullptr);
  return buffer;
}

// Only an old Android driver may keep compute off, and the tests skip there.
bool lacksCompute(Context& ctx)
{
  const Features& features = ctx.features();
  REQUIRE(features.computeShaders == features.storageBuffers);
#ifdef __ANDROID__
  if (!features.computeShaders)
  {
    WARN("this driver keeps compute and storage off; skipping");
    return true;
  }
#endif
  REQUIRE(features.computeShaders);
  return false;
}

// How the passes reach the device.
enum class Path
{
  immediate,
  // Made and drawn through a recording context, replayed each frame.
  recorder,
  // A script's entry points on the device: replayed as each pass finishes,
  inlineReplay,
  // or all together when the frame ends.
  frameReplay,
};

void computeIntoStorage(
    TestingWindow* window,
    Shader (*makeShader)(Context&),
    Path path = Path::immediate)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (lacksCompute(ctx))
    return;
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  ore::cmd::DeferredOreContext recorder(&ctx);
  ore::cmd::OreResident replayed;
  const bool recorded = path == Path::recorder;
  Context& make = recorded ? static_cast<Context&>(recorder) : ctx;
  ctx.setDeferredRecording(path == Path::frameReplay);

  const Shader shader = makeShader(make);
  REQUIRE(shader.computeModule() != nullptr);

  rcp<BindGroupLayout> computeLayout;
  rcp<ComputePipeline> computePipeline = computePipelineFor(
      make,
      shader.computeModule(),
      shader.compute,
      computeLayout);
  rcp<BindGroupLayout> drawLayout;
  rcp<Pipeline> drawPipeline = drawPipelineFor(
      make,
      shader.vertexModule(),
      shader.vertex,
      shader.fragmentModule(),
      shader.fragment,
      drawLayout);
  std::string error;

  uint32_t values[kCount];
  for (uint32_t i = 0; i < kCount; ++i)
    values[i] = i;
  const uint32_t scale = 3;
  rcp<Buffer> params = makeBuffer(
      make,
      BufferUsage::uniform,
      &scale,
      sizeof(scale));
  rcp<Buffer> input = makeBuffer(make, BufferUsage::storage, values, kBytes);
  rcp<Buffer> output = makeBuffer(make, BufferUsage::storage, nullptr, kBytes);

  const BindGroupDesc::UBOEntry uniforms[] = {{0, params.get(), 0, 0}};
  const BindGroupDesc::StorageEntry computeStorage[] = {
      {1, input.get(), 0, 0},
      {2, output.get(), 0, 0}};
  BindGroupDesc computeGroupDesc;
  computeGroupDesc.layout = computeLayout.get();
  computeGroupDesc.ubos = uniforms;
  computeGroupDesc.uboCount = 1;
  computeGroupDesc.storageBuffers = computeStorage;
  computeGroupDesc.storageBufferCount = 2;
  rcp<BindGroup> computeGroup = make.makeBindGroup(computeGroupDesc);
  INFO("makeBindGroup: " << make.lastError());
  REQUIRE(computeGroup != nullptr);

  const BindGroupDesc::StorageEntry drawStorage[] = {{2, output.get(), 0, 0}};
  BindGroupDesc drawGroupDesc;
  drawGroupDesc.layout = drawLayout.get();
  drawGroupDesc.storageBuffers = drawStorage;
  drawGroupDesc.storageBufferCount = 1;
  rcp<BindGroup> drawGroup = make.makeBindGroup(drawGroupDesc);
  INFO("makeBindGroup: " << make.lastError());
  REQUIRE(drawGroup != nullptr);

  // Outside a frame there is nothing to encode a pass into.
  CHECK(ctx.beginComputePass({}, &error) == nullptr);
  CHECK(error.find("no frame is open") != std::string::npos);
  error.clear();

  const RenderPassDesc passDesc = clearInto(target.get());
  // Direct3D 11 has no command buffer for a frame to open, so it draws.
  if (TestingWindow::backend() != TestingWindow::Backend::d3d)
  {
    CHECK(ctx.beginRenderPass(passDesc, &error) == nullptr);
    CHECK(error.find("no frame is open") != std::string::npos);
    error.clear();
  }

  // What an update of the fifth value writes.
  auto setFifth = [&](uint32_t value) {
    input->update(&value, sizeof(value), 5 * sizeof(uint32_t));
  };

  enum class Update
  {
    none,
    beforeBind,
    insidePass,
    afterPass,
  };

  auto beginCompute = [&]() -> std::unique_ptr<ComputePass> {
    switch (path)
    {
      case Path::immediate:
        return ctx.beginComputePass({}, &error);
      case Path::recorder:
        return recorder.beginComputePass({}, &error);
      default:
        return ore::cmd::beginRecordedComputePass(ctx, {}, &error);
    }
  };
  auto beginDraw = [&]() -> std::unique_ptr<RenderPass> {
    switch (path)
    {
      case Path::immediate:
        return ctx.beginRenderPass(passDesc);
      case Path::recorder:
        return recorder.beginRenderPass(passDesc);
      default:
        return ore::cmd::beginRecordedRenderPass(ctx, passDesc);
    }
  };

  // Computes, draws v[5], v[6] and v[63] of the result and checks the center
  // pixel. `update` sets the fifth value to 7 at that point of the frame, and
  // `nested` begins the draw's pass before the compute pass.
  auto expect =
      [&](const uint8_t(&rgb)[3], Update update, bool nested = false) {
        beginOreFrame(window, oreGM, renderContext);
        ctx.clearLastError();
        make.clearLastError();

        std::unique_ptr<RenderPass> pass;
        if (nested)
          pass = beginDraw();
        auto compute = beginCompute();
        INFO("beginComputePass: " << error);
        REQUIRE(compute != nullptr);
        if (update == Update::beforeBind)
        {
          // No open pass binds the buffer yet, so the copy runs ahead of them.
          setFifth(7);
          CHECK(make.lastError().empty());
        }
        compute->setPipeline(computePipeline.get());
        compute->setBindGroup(0, computeGroup.get());
        // A group at an index the pipeline has no layout for is left out.
        compute->setBindGroup(3, computeGroup.get());
        if (update == Update::insidePass)
        {
          // A device cannot encode a copy beside the pass, and a recorder
          // keeps one from running ahead of a pass that binds its buffer.
          setFifth(7);
          CHECK(
              make.lastError().find(
                  path == Path::recorder
                      ? "while a pass that binds it is open"
                      : "while a pass is open") != std::string::npos);
          make.clearLastError();
        }
        if (update == Update::insidePass && path == Path::immediate)
        {
          // Neither can a draw, which a recording moves ahead instead.
          CHECK(ctx.beginRenderPass(passDesc, &error) == nullptr);
          CHECK(error.find("another pass is still open") != std::string::npos);
        }
        compute->dispatchWorkgroups(kCount / 8);
        compute->finish();
        if (update == Update::afterPass)
          setFifth(7);
        INFO("compute: " << make.lastError());
        CHECK(make.lastError().empty());

        if (!nested)
          pass = beginDraw();
        REQUIRE(pass != nullptr);
        pass->setViewport(0, 0, kSize, kSize);
        pass->setPipeline(drawPipeline.get());
        pass->setBindGroup(0, drawGroup.get());
        if (path == Path::immediate)
        {
          CHECK(ctx.beginComputePass({}, &error) == nullptr);
          CHECK(error.find("another pass is still open") != std::string::npos);
        }
        pass->draw(3);
        pass->finish();
        if (recorded)
        {
          ore::cmd::replayOreStream(
              ctx,
              recorder.stream(),
              replayed,
              [&](ore::cmd::ResourceHandle h) {
                return recorder.realResources()[h & ore::cmd::kRealResourceMask]
                    .get();
              });
          recorder.resetFrame();
          INFO("replay: " << ctx.lastError());
          CHECK(ctx.lastError().empty());
        }
        oreGM.endFrame(renderContext);
        window->endFrame();
        expectCenterPixel(window, canvas.get(), rgb);
      };

  // n * 3 + 1 for 5, 6 and 63.
  const uint8_t kFirst[3] = {16, 19, 190};
  expect(kFirst, Update::none);

  // A write between frames lands before the next dispatch and leaves its
  // neighbor alone.
  setFifth(40);
  CHECK(ctx.lastError().empty());
  const uint8_t kForty[3] = {121, 19, 190};
  expect(kForty, Update::none);

  // A write after the pass is copied after it, where a write into the
  // buffer's memory would have reached the dispatch still waiting to run.
  expect(kForty, Update::afterPass);
  const uint8_t kSeven[3] = {22, 19, 190};
  expect(kSeven, Update::none);

  // A write refused inside a pass changes nothing.
  setFifth(40);
  expect(kForty, Update::insidePass);
  expect(kForty, Update::none);

  // A recorded compute pass begun inside the draw's still runs first, on
  // input the buffer has not seen computed.
  if (path != Path::immediate)
  {
    setFifth(7);
    expect(kSeven, Update::none, true);
  }
  // Only a recorder can move a copy made inside open passes ahead of them.
  if (path == Path::recorder)
  {
    setFifth(40);
    expect(kSeven, Update::beforeBind);
    setFifth(40);
    expect(kSeven, Update::beforeBind, true);
    // One made after the compute pass, inside the draw's, still follows it.
    setFifth(40);
    expect(kForty, Update::afterPass, true);
    expect(kSeven, Update::none);
  }
  ctx.setDeferredRecording(false);
}

// A storage buffer made without data is drawn before anything writes it.
void freshStorageReadsZero(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (lacksCompute(ctx))
    return;
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  const Shader shader = bakedShader(ctx);
  rcp<BindGroupLayout> layout;
  rcp<Pipeline> pipeline = drawPipelineFor(
      ctx,
      shader.vertexModule(),
      shader.vertex,
      shader.fragmentModule(),
      shader.fragment,
      layout);

  // Freed over the next frames, their memory comes back still holding these.
  uint32_t used[kCount];
  for (uint32_t& value : used)
    value = 100;
  for (int i = 0; i < 64; ++i)
    makeBuffer(ctx, BufferUsage::storage, used, kBytes);
  for (int frame = 0; frame < 8; ++frame)
  {
    beginOreFrame(window, oreGM, renderContext);
    oreGM.endFrame(renderContext);
    window->endFrame();
  }
  rcp<Buffer> fresh = makeBuffer(ctx, BufferUsage::storage, nullptr, kBytes);

  const BindGroupDesc::StorageEntry storage[] = {{2, fresh.get(), 0, 0}};
  BindGroupDesc groupDesc;
  groupDesc.layout = layout.get();
  groupDesc.storageBuffers = storage;
  groupDesc.storageBufferCount = 1;
  rcp<BindGroup> group = ctx.makeBindGroup(groupDesc);
  REQUIRE(group != nullptr);

  // Cleared white, so black is the draw's own.
  RenderPassDesc passDesc = clearInto(target.get());
  passDesc.colorAttachments[0].clearColor = {1.f, 1.f, 1.f, 1.f};
  beginOreFrame(window, oreGM, renderContext);
  auto pass = ctx.beginRenderPass(passDesc);
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kSize, kSize);
  pass->setPipeline(pipeline.get());
  pass->setBindGroup(0, group.get());
  pass->draw(3);
  pass->finish();
  oreGM.endFrame(renderContext);
  window->endFrame();
  const uint8_t kBlack[3] = {0, 0, 0};
  expectCenterPixel(window, canvas.get(), kBlack);
}

rcp<BindGroup> storageGroup(
    Context& ctx,
    const rcp<BindGroupLayout>& layout,
    const BindGroupDesc::StorageEntry* storage,
    uint32_t count)
{
  BindGroupDesc desc;
  desc.layout = layout.get();
  desc.storageBuffers = storage;
  desc.storageBufferCount = count;
  rcp<BindGroup> group = ctx.makeBindGroup(desc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(group != nullptr);
  return group;
}

// Binds `inputBytes` of `input` from `inputOffset`, the rest of it for 0,
// beside all of `output`.
rcp<BindGroup> sizedGroup(
    Context& ctx,
    const rcp<BindGroupLayout>& layout,
    Buffer* input,
    uint32_t inputOffset,
    uint32_t inputBytes,
    Buffer* output)
{
  const BindGroupDesc::StorageEntry storage[] = {
      {0, input, inputOffset, inputBytes},
      {1, output, 0, 0}};
  return storageGroup(ctx, layout, storage, 2);
}

// Each stage reads an array's length and clamps an index past its end, both
// against the bytes its bind group bound.
void sizeArraysFromWhatIsBound(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (lacksCompute(ctx))
    return;
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  // `crossed` declares the same buffers in another order, so its fragment
  // stage reads its sizes where `shader` reads others.
  const Shader shader = bakedShaderAt(ctx, 1);
  const Shader crossed = bakedShaderAt(ctx, 2);
  const std::string vertex = shader.physical("vs_sized");
  ShaderModule* vertexModule = shader.moduleFor("vs_sized");
  REQUIRE(vertexModule != nullptr);
  const std::string sizes = shader.physical("cs_sizes");
  rcp<BindGroupLayout> computeLayout;
  rcp<ComputePipeline> compute = computePipelineFor(
      ctx,
      shader.moduleFor("cs_sizes"),
      sizes,
      computeLayout);
  const std::string computed = shader.physical("fs_computed");
  rcp<BindGroupLayout> computedLayout;
  rcp<Pipeline> showComputed = drawPipelineFor(
      ctx,
      vertexModule,
      vertex,
      shader.moduleFor("fs_computed"),
      computed,
      computedLayout);
  const std::string sized = shader.physical("fs_sized");
  rcp<BindGroupLayout> sizedLayout;
  rcp<Pipeline> showSized = drawPipelineFor(
      ctx,
      vertexModule,
      vertex,
      shader.moduleFor("fs_sized"),
      sized,
      sizedLayout);
  const std::string crossedName = crossed.physical("fs_crossed");
  rcp<BindGroupLayout> crossedLayout;
  rcp<Pipeline> showCrossed = drawPipelineFor(
      ctx,
      vertexModule,
      vertex,
      crossed.moduleFor("fs_crossed"),
      crossedName,
      crossedLayout);
  const std::string bothName = crossed.physical("fs_both");
  rcp<BindGroupLayout> bothLayout;
  rcp<Pipeline> showBoth = drawPipelineFor(
      ctx,
      vertexModule,
      vertex,
      crossed.moduleFor("fs_both"),
      bothName,
      bothLayout);

  // 96 values counting up from 100, and 64 results ending in 190.
  constexpr uint32_t kInputCount = 96;
  constexpr uint32_t kSixteen = 16 * sizeof(uint32_t);
  constexpr uint32_t kTailOffset = 64 * sizeof(uint32_t);
  uint32_t values[kInputCount];
  for (uint32_t i = 0; i < kInputCount; ++i)
    values[i] = 100 + i;
  uint32_t results[kCount] = {};
  results[kCount - 1] = 190;
  const uint16_t indices[4] = {0, 1, 2, 0};
  rcp<Buffer> input = makeBuffer(
      ctx,
      BufferUsage::storage,
      values,
      sizeof(values));
  rcp<Buffer> output = makeBuffer(
      ctx,
      BufferUsage::storage,
      results,
      sizeof(results));
  rcp<Buffer> triangle = makeBuffer(
      ctx,
      BufferUsage::index,
      indices,
      sizeof(indices));
  Buffer* in = input.get();
  Buffer* out = output.get();

  const RenderPassDesc passDesc = clearInto(target.get());
  auto beginDraws = [&](Pipeline* pipeline) {
    auto pass = ctx.beginRenderPass(passDesc);
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(pipeline);
    return pass;
  };
  auto endFrame = [&](const uint8_t(&rgb)[3]) {
    INFO("frame: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    oreGM.endFrame(renderContext);
    window->endFrame();
    expectCenterPixel(window, canvas.get(), rgb);
  };

  // The pass binds the first 16 values, so that many and the last of them,
  // 115, where the whole buffer holds 96.
  beginOreFrame(window, oreGM, renderContext);
  ctx.clearLastError();
  auto computePass = ctx.beginComputePass({});
  REQUIRE(computePass != nullptr);
  computePass->setPipeline(compute.get());
  computePass->setBindGroup(
      0,
      sizedGroup(ctx, computeLayout, in, 0, kSixteen, out).get());
  computePass->dispatchWorkgroups(1);
  computePass->finish();
  auto pass = beginDraws(showComputed.get());
  pass->setBindGroup(0, sizedGroup(ctx, computedLayout, in, 0, 0, out).get());
  pass->draw(3);
  pass->finish();
  const uint8_t kComputed[3] = {16, 64, 115};
  endFrame(kComputed);

  // The vertex stage's length of the input, the fragment stage's of the
  // output, and the output's last value from an index past its end.
  rcp<BindGroup> whole = sizedGroup(ctx, sizedLayout, in, 0, 0, out);
  rcp<BindGroup> tail = sizedGroup(ctx, sizedLayout, in, kTailOffset, 0, out);
  beginOreFrame(window, oreGM, renderContext);
  pass = beginDraws(showSized.get());
  pass->setBindGroup(0, whole.get());
  pass->setIndexBuffer(triangle.get(), IndexFormat::uint16);
  pass->drawIndexed(3);
  pass->finish();
  const uint8_t kWhole[3] = {96, 64, 190};
  endFrame(kWhole);

  // A group bound later in the pass sizes the draws after it, here by what
  // the buffer holds past the group's offset.
  beginOreFrame(window, oreGM, renderContext);
  pass = beginDraws(showSized.get());
  pass->setBindGroup(0, whole.get());
  pass->draw(3);
  pass->setBindGroup(0, tail.get());
  pass->draw(3);
  pass->finish();
  const uint8_t kTail[3] = {32, 64, 190};
  endFrame(kTail);

  // A pipeline whose fragment stage comes from the other file takes that
  // file's order, with the group left as the pipeline before it bound it.
  beginOreFrame(window, oreGM, renderContext);
  pass = beginDraws(showSized.get());
  pass->setBindGroup(0, tail.get());
  pass->draw(3);
  pass->setPipeline(showCrossed.get());
  pass->draw(3);
  pass->finish();
  const uint8_t kCrossed[3] = {64, 32, 190};
  endFrame(kCrossed);

  // That file's fragment stage reads the input's size too, declared after a
  // buffer nothing binds.
  beginOreFrame(window, oreGM, renderContext);
  pass = beginDraws(showBoth.get());
  pass->setBindGroup(
      0,
      sizedGroup(ctx, bothLayout, in, 0, kSixteen, out).get());
  pass->draw(3);
  pass->finish();
  const uint8_t kBoth[3] = {16, 64, 190};
  endFrame(kBoth);
}

// One pass writes a buffer through group 1, then through group 0 with a
// pipeline that has no group 1. Direct3D writes neither while both stay set.
void writeAcrossPipelines(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (lacksCompute(ctx))
    return;
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  const Shader shader = bakedShaderAt(ctx, 4);
  const std::string vertex = shader.physical("vs_cover");
  ShaderModule* vertexModule = shader.moduleFor("vs_cover");
  rcp<BindGroupLayout> bothLayouts[2];
  rcp<Pipeline> writeBoth = drawPipelineFor(
      ctx,
      vertexModule,
      vertex,
      shader.moduleFor("fs_both"),
      shader.physical("fs_both"),
      bothLayouts,
      2);
  rcp<BindGroupLayout> firstLayout;
  rcp<Pipeline> writeFirst = drawPipelineFor(
      ctx,
      vertexModule,
      vertex,
      shader.moduleFor("fs_first"),
      shader.physical("fs_first"),
      firstLayout);
  rcp<BindGroupLayout> shownLayout;
  rcp<Pipeline> show = drawPipelineFor(
      ctx,
      vertexModule,
      vertex,
      shader.moduleFor("fs_shown"),
      shader.physical("fs_shown"),
      shownLayout);

  uint32_t values[kCount] = {};
  values[2] = 200;
  rcp<Buffer> other = makeBuffer(ctx, BufferUsage::storage, nullptr, kBytes);
  rcp<Buffer> buffer = makeBuffer(ctx, BufferUsage::storage, values, kBytes);
  const BindGroupDesc::StorageEntry otherAtZero[] = {{0, other.get(), 0, 0}};
  const BindGroupDesc::StorageEntry atZero[] = {{0, buffer.get(), 0, 0}};
  const BindGroupDesc::StorageEntry atOne[] = {{1, buffer.get(), 0, 0}};
  rcp<BindGroup> otherFirst = storageGroup(ctx, bothLayouts[0], otherAtZero, 1);
  rcp<BindGroup> second = storageGroup(ctx, bothLayouts[1], atZero, 1);
  rcp<BindGroup> first = storageGroup(ctx, firstLayout, atZero, 1);
  rcp<BindGroup> shown = storageGroup(ctx, shownLayout, atOne, 1);

  const RenderPassDesc passDesc = clearInto(target.get());
  beginOreFrame(window, oreGM, renderContext);
  ctx.clearLastError();
  auto pass = ctx.beginRenderPass(passDesc);
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kSize, kSize);
  pass->setPipeline(writeBoth.get());
  pass->setBindGroup(0, otherFirst.get());
  pass->setBindGroup(1, second.get());
  pass->draw(3);
  pass->setPipeline(writeFirst.get());
  pass->setBindGroup(0, first.get());
  pass->draw(3);
  pass->finish();
  pass = ctx.beginRenderPass(passDesc);
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kSize, kSize);
  pass->setPipeline(show.get());
  pass->setBindGroup(0, shown.get());
  pass->draw(3);
  pass->finish();
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  window->endFrame();
  const uint8_t kWritten[3] = {100, 150, 200};
  expectCenterPixel(window, canvas.get(), kWritten);
}

// A dispatch writes a draw's arguments, and the draw the GPU reads them for
// paints the target. `indexed` takes the second set, with an index buffer.
void drawWithComputedArguments(TestingWindow* window, bool indexed)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (lacksCompute(ctx))
    return;
  if (!ctx.features().indirectDraw)
  {
    WARN("this device draws from no argument buffer; skipping");
    return;
  }
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  const Shader shader = bakedShaderAt(ctx, 5);
  rcp<BindGroupLayout> computeLayout;
  rcp<ComputePipeline> compute = computePipelineFor(
      ctx,
      shader.moduleFor("cs_args"),
      shader.physical("cs_args"),
      computeLayout);
  rcp<BindGroupLayout> drawLayout;
  rcp<Pipeline> draw = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_green"),
      shader.physical("fs_green"),
      drawLayout);

  // Nine words of zeros: no vertices until the dispatch says three.
  BufferDesc argsDesc{};
  argsDesc.usage = BufferUsage::storage;
  argsDesc.extraUsage = bufferUsageBit(BufferUsage::indirect);
  argsDesc.size = 9 * sizeof(uint32_t);
  rcp<Buffer> args = ctx.makeBuffer(argsDesc);
  INFO("makeBuffer: " << ctx.lastError());
  REQUIRE(args != nullptr);
  const uint16_t indices[4] = {0, 1, 2, 0};
  rcp<Buffer> triangle = makeBuffer(
      ctx,
      BufferUsage::index,
      indices,
      sizeof(indices));
  const BindGroupDesc::StorageEntry storage[] = {{0, args.get(), 0, 0}};
  rcp<BindGroup> group = storageGroup(ctx, computeLayout, storage, 1);

  const RenderPassDesc passDesc = clearInto(target.get());
  auto drawFrame = [&](bool dispatch, const uint8_t(&rgb)[3]) {
    beginOreFrame(window, oreGM, renderContext);
    ctx.clearLastError();
    if (dispatch)
    {
      auto computePass = ctx.beginComputePass({});
      REQUIRE(computePass != nullptr);
      computePass->setPipeline(compute.get());
      computePass->setBindGroup(0, group.get());
      computePass->dispatchWorkgroups(1);
      computePass->finish();
    }
    auto pass = ctx.beginRenderPass(passDesc);
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(draw.get());
    if (indexed)
    {
      pass->setIndexBuffer(triangle.get(), IndexFormat::uint16);
      pass->drawIndexedIndirect(args.get(), 4 * sizeof(uint32_t));
    }
    else
    {
      pass->drawIndirect(args.get());
    }
    pass->finish();
    INFO("frame: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    oreGM.endFrame(renderContext);
    window->endFrame();
    expectCenterPixel(window, canvas.get(), rgb);
  };

  const uint8_t kCleared[3] = {0, 0, 0};
  const uint8_t kGreen[3] = {0, 255, 0};
  drawFrame(false, kCleared);
  drawFrame(true, kGreen);
  // The arguments stay as the dispatch left them.
  drawFrame(false, kGreen);
  // An update from the CPU lands before the next frame's draw.
  const uint32_t none[9] = {};
  args->update(none, sizeof(none), 0);
  CHECK(ctx.lastError().empty());
  drawFrame(false, kCleared);
}

// A dispatch runs by counts another wrote, read by the GPU, and a draw paints
// whether it ran once for each with the counts in num_workgroups.
void dispatchWithComputedCounts(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (lacksCompute(ctx))
    return;
  if (!ctx.features().indirectDispatch)
  {
    WARN("this device dispatches from no counts buffer; skipping");
    return;
  }
  // The frame past the limit asks for 0xffffffff, which a device with that
  // for a limit would run.
  REQUIRE(ctx.features().maxComputeWorkgroupsPerDimension < 0xffffffffu);
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  const Shader shader = bakedShaderAt(ctx, 7);
  rcp<BindGroupLayout> askLayout, pastLayout, ranLayout, showLayout;
  rcp<ComputePipeline> ask = computePipelineFor(
      ctx,
      shader.moduleFor("cs_ask"),
      shader.physical("cs_ask"),
      askLayout);
  rcp<ComputePipeline> askPast = computePipelineFor(
      ctx,
      shader.moduleFor("cs_ask_past"),
      shader.physical("cs_ask_past"),
      pastLayout);
  rcp<ComputePipeline> ranPipeline = computePipelineFor(
      ctx,
      shader.moduleFor("cs_ran"),
      shader.physical("cs_ran"),
      ranLayout);
  rcp<Pipeline> show = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_ran"),
      shader.physical("fs_ran"),
      showLayout);

  // A word the dispatch skips, then its three counts, zero until asked.
  BufferDesc countsDesc{};
  countsDesc.usage = BufferUsage::storage;
  countsDesc.extraUsage = bufferUsageBit(BufferUsage::indirect);
  countsDesc.size = 4 * sizeof(uint32_t);
  rcp<Buffer> counts = ctx.makeBuffer(countsDesc);
  INFO("makeBuffer: " << ctx.lastError());
  REQUIRE(counts != nullptr);
  const uint32_t unmarked[8] = {};
  rcp<Buffer> marks = makeBuffer(
      ctx,
      BufferUsage::storage,
      unmarked,
      sizeof(unmarked));
  const BindGroupDesc::StorageEntry asked[] = {{0, counts.get(), 0, 0}};
  const BindGroupDesc::StorageEntry marked[] = {{1, marks.get(), 0, 0}};
  const BindGroupDesc::StorageEntry shown[] = {{2, marks.get(), 0, 0}};
  rcp<BindGroup> askGroup = storageGroup(ctx, askLayout, asked, 1);
  rcp<BindGroup> pastGroup = storageGroup(ctx, pastLayout, asked, 1);
  rcp<BindGroup> ranGroup = storageGroup(ctx, ranLayout, marked, 1);
  rcp<BindGroup> showGroup = storageGroup(ctx, showLayout, shown, 1);
  // Marks nothing shows, for a dispatch ahead of the one that is drawn.
  rcp<Buffer> spare = makeBuffer(
      ctx,
      BufferUsage::storage,
      unmarked,
      sizeof(unmarked));
  const BindGroupDesc::StorageEntry spared[] = {{1, spare.get(), 0, 0}};
  rcp<BindGroup> spareGroup = storageGroup(ctx, ranLayout, spared, 1);

  enum class Ran
  {
    // 3 by 2 by 1 passed to the dispatch.
    direct,
    // The counts read from the buffer.
    indirect,
    // An indirect dispatch into `spare`, then a direct one with the pipeline
    // left as that found it.
    directAfterIndirect,
  };
  const RenderPassDesc passDesc = clearInto(target.get());
  // `asking` writes the counts first, when there is one.
  auto frame = [&](ComputePipeline* asking,
                   BindGroup* askingGroup,
                   Ran ran,
                   const uint8_t(&rgb)[3]) {
    ctx.clearLastError();
    marks->update(unmarked, sizeof(unmarked), 0);
    beginOreFrame(window, oreGM, renderContext);
    auto computePass = ctx.beginComputePass({});
    REQUIRE(computePass != nullptr);
    if (asking != nullptr)
    {
      computePass->setPipeline(asking);
      computePass->setBindGroup(0, askingGroup);
      computePass->dispatchWorkgroups(1);
    }
    computePass->setPipeline(ranPipeline.get());
    if (ran != Ran::direct)
    {
      computePass->setBindGroup(
          0,
          ran == Ran::indirect ? ranGroup.get() : spareGroup.get());
      computePass->dispatchWorkgroupsIndirect(counts.get(), sizeof(uint32_t));
    }
    if (ran != Ran::indirect)
    {
      computePass->setBindGroup(0, ranGroup.get());
      computePass->dispatchWorkgroups(3, 2, 1);
    }
    computePass->finish();

    auto pass = ctx.beginRenderPass(passDesc);
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(show.get());
    pass->setBindGroup(0, showGroup.get());
    pass->draw(3);
    pass->finish();
    INFO("frame: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    oreGM.endFrame(renderContext);
    window->endFrame();
    expectCenterPixel(window, canvas.get(), rgb);
  };

  const uint8_t kSix[3] = {0, 255, 0};
  const uint8_t kNone[3] = {0, 0, 255};
  frame(nullptr, nullptr, Ran::direct, kSix);
  // The device's first indirect dispatch has counts to run.
  frame(ask.get(), askGroup.get(), Ran::indirect, kSix);
  // The counts stay as the dispatch left them.
  frame(nullptr, nullptr, Ran::indirect, kSix);
  frame(nullptr, nullptr, Ran::directAfterIndirect, kSix);
  // One past the device's limit runs nothing rather than what the GPU would.
  frame(askPast.get(), pastGroup.get(), Ran::indirect, kNone);
  frame(ask.get(), askGroup.get(), Ran::indirect, kSix);
  // Counts of zero run nothing, and an update lands before the dispatch.
  const uint32_t none[4] = {};
  counts->update(none, sizeof(none), 0);
  CHECK(ctx.lastError().empty());
  frame(nullptr, nullptr, Ran::indirect, kNone);
}

// A draw reads eight storage buffers and a texture, which on Direct3D sit in
// one run of registers with the texture past the eighth.
void drawFromCrowdedRegisters(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (lacksCompute(ctx))
    return;
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  const Shader shader = bakedShaderAt(ctx, 8);
  rcp<BindGroupLayout> layout;
  rcp<Pipeline> draw = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_crowded"),
      shader.physical("fs_crowded"),
      layout);

  rcp<Buffer> values[8];
  BindGroupDesc::StorageEntry storage[8];
  for (uint32_t i = 0; i < 8; ++i)
  {
    const uint32_t value = i + 1;
    values[i] = makeBuffer(ctx, BufferUsage::storage, &value, sizeof(value));
    storage[i] = {i, values[i].get(), 0, 0};
  }
  TextureDesc textureDesc{};
  textureDesc.width = 1;
  textureDesc.height = 1;
  textureDesc.format = TextureFormat::rgba8unorm;
  textureDesc.type = TextureType::texture2D;
  textureDesc.numMipmaps = 1;
  textureDesc.sampleCount = 1;
  rcp<ore::Texture> texture = ctx.makeTexture(textureDesc);
  REQUIRE(texture != nullptr);
  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.mipCount = 1;
  viewDesc.layerCount = 1;
  rcp<TextureView> view = ctx.makeTextureView(viewDesc);
  REQUIRE(view != nullptr);
  const BindGroupDesc::TexEntry tint = {8, view.get()};
  BindGroupDesc groupDesc;
  groupDesc.layout = layout.get();
  groupDesc.storageBuffers = storage;
  groupDesc.storageBufferCount = 8;
  groupDesc.textures = &tint;
  groupDesc.textureCount = 1;
  ctx.clearLastError();
  rcp<BindGroup> group = ctx.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(group != nullptr);

  beginOreFrame(window, oreGM, renderContext);
  const uint8_t green[4] = {0, 255, 0, 255};
  TextureDataDesc texel{};
  texel.data = green;
  texel.width = 1;
  texel.height = 1;
  texel.bytesPerRow = 4;
  texel.rowsPerImage = 1;
  texture->upload(texel);
  auto pass = ctx.beginRenderPass(clearInto(target.get()));
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kSize, kSize);
  pass->setPipeline(draw.get());
  pass->setBindGroup(0, group.get());
  pass->draw(3);
  pass->finish();
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  window->endFrame();
  const uint8_t kGreen[3] = {0, 255, 0};
  expectCenterPixel(window, canvas.get(), kGreen);
}

// Draws of every kind count vertex_index and instance_index from their first
// vertex and instance. Each paints a column of the target what it saw.
void drawFromBases(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (!ctx.features().drawBaseInstance)
  {
    WARN("this device draws from no first instance; skipping");
    return;
  }
  const bool indirect = ctx.features().indirectDraw;
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  const Shader shader = bakedShaderAt(ctx, 9);
  rcp<Pipeline> draw = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_based"),
      shader.physical("vs_based"),
      shader.moduleFor("fs_based"),
      shader.physical("fs_based"),
      nullptr,
      0);

  struct Draw
  {
    bool indexed;
    bool indirect;
    // The base vertex of an indexed one.
    uint32_t firstVertex;
    uint32_t firstInstance;
  };
  // The third repeats the first past an indirect draw, and the last counts
  // its vertices from 0 again.
  const Draw kDraws[] = {
      {false, false, 6, 3},
      {false, true, 9, 4},
      {false, false, 6, 3},
      {true, false, 3, 2},
      {true, true, 12, 1},
      {false, false, 0, 5},
  };
  constexpr uint32_t kArgWords = 5;
  constexpr int kColumn = kSize / 8;
  std::vector<uint32_t> words;
  for (const Draw& d : kDraws)
  {
    const size_t at = words.size();
    words.insert(words.end(), {3, 1, d.firstVertex, d.firstInstance, 0});
    // An indexed draw's first index sits ahead of its base vertex.
    if (d.indexed)
      std::rotate(words.begin() + at + 2, words.end() - 1, words.end());
  }
  rcp<Buffer> args;
  if (indirect)
  {
    args = makeBuffer(
        ctx,
        BufferUsage::indirect,
        words.data(),
        static_cast<uint32_t>(words.size() * sizeof(uint32_t)));
  }
  const uint16_t indices[4] = {0, 1, 2, 0};
  rcp<Buffer> triangle = makeBuffer(
      ctx,
      BufferUsage::index,
      indices,
      sizeof(indices));

  beginOreFrame(window, oreGM, renderContext);
  ctx.clearLastError();
  auto pass = ctx.beginRenderPass(clearInto(target.get()));
  REQUIRE(pass != nullptr);
  pass->setPipeline(draw.get());
  pass->setIndexBuffer(triangle.get(), IndexFormat::uint16);
  for (uint32_t i = 0; i < std::size(kDraws); ++i)
  {
    const Draw& d = kDraws[i];
    const uint32_t offset = i * kArgWords * sizeof(uint32_t);
    pass->setViewport(i * kColumn, 0, kColumn, kSize);
    pass->setScissorRect(i * kColumn, 0, kColumn, kSize);
    if (d.indirect && !indirect)
      continue;
    if (d.indirect && d.indexed)
      pass->drawIndexedIndirect(args.get(), offset);
    else if (d.indirect)
      pass->drawIndirect(args.get(), offset);
    else if (d.indexed)
      pass->drawIndexed(3, 1, 0, d.firstVertex, d.firstInstance);
    else
      pass->draw(3, 1, d.firstVertex, d.firstInstance);
  }
  pass->finish();
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  window->endFrame();

  const std::vector<uint8_t> px = readCanvas(window, canvas.get());
  for (uint32_t i = 0; i < std::size(kDraws); ++i)
  {
    const Draw& d = kDraws[i];
    const bool drawn = indirect || !d.indirect;
    const uint8_t seen[3] = {
        static_cast<uint8_t>(drawn ? d.firstVertex / 3 * 50 : 0),
        static_cast<uint8_t>(drawn ? d.firstInstance * 50 : 0),
        0};
    INFO("draw " << i);
    expectPixel(px, i * kColumn + kColumn / 2, kSize / 2, seen);
  }
}

// A recorded draw whose arguments a shader may have written is checked on the
// device ahead of its pass: one inside what its buffers hold draws, and one
// past them draws nothing.
void drawIndirectBounded(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (lacksCompute(ctx) || !ctx.features().indirectDraw)
  {
    WARN("this device draws from no buffer a shader writes; skipping");
    return;
  }
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  ore::cmd::DeferredOreContext recorder(&ctx);
  ore::cmd::OreResident replayed;
  const Shader shader = bakedShaderAt(recorder, 9);
  rcp<Pipeline> draw = drawPipelineFor(
      recorder,
      shader.moduleFor("vs_based"),
      shader.physical("vs_based"),
      shader.moduleFor("fs_based"),
      shader.physical("fs_based"),
      nullptr,
      0);

  constexpr uint32_t kOpen = DrawLimits::kUnbounded;
  struct Draw
  {
    // Count, instances, first vertex or index, then first instance, or base
    // vertex and first instance.
    uint32_t words[5];
    // Whether indexed, what is held, instances, lowest and highest index,
    // and the vertices they may reach.
    DrawLimits limits;
    bool drawn;
  };
  const uint32_t kBack = static_cast<uint32_t>(-1);
  // Each one drawn starts at vertex 3, so reads 50 in red.
  const Draw kDraws[] = {
      {{3, 1, 3, 0, 0}, {0, 6, kOpen, 0, 0, kOpen}, true},
      {{3, 1, 3, 0, 0}, {0, 5, kOpen, 0, 0, kOpen}, false},
      {{3, 2, 3, 0, 0}, {0, 6, 1, 0, 0, kOpen}, false},
      {{3, 1, 0, 3, 0}, {1, 4, kOpen, 0, 2, 6}, true},
      {{3, 1, 0, 3, 0}, {1, 4, kOpen, 0, 2, 5}, false},
      {{3, 1, 2, 3, 0}, {1, 4, kOpen, 0, 2, 6}, false},
      {{3, 1, 0, kBack, 0}, {1, 4, kOpen, 0, 2, 6}, false},
      {{3, 1, 0, 3, 0}, {1, 4, kOpen, 0, 0, kOpen}, true},
  };
  constexpr uint32_t kArgWords = 5;
  constexpr int kColumn = kSize / 8;
  std::vector<uint32_t> words;
  for (const Draw& d : kDraws)
    words.insert(words.end(), std::begin(d.words), std::end(d.words));
  BufferDesc argsDesc{};
  argsDesc.usage = BufferUsage::storage;
  argsDesc.extraUsage = bufferUsageBit(BufferUsage::indirect);
  argsDesc.size = static_cast<uint32_t>(words.size() * sizeof(uint32_t));
  argsDesc.data = words.data();
  rcp<Buffer> args = recorder.makeBuffer(argsDesc);
  INFO("makeBuffer: " << recorder.lastError());
  REQUIRE(args != nullptr);
  const uint16_t indices[4] = {0, 1, 2, 0};
  rcp<Buffer> triangle = makeBuffer(
      recorder,
      BufferUsage::index,
      indices,
      sizeof(indices));

  // Twice, since the second frame checks into the first one's slots again.
  for (int frame = 0; frame < 2; ++frame)
  {
    beginOreFrame(window, oreGM, renderContext);
    ctx.clearLastError();
    recorder.clearLastError();
    auto pass = recorder.beginRenderPass(clearInto(target.get()));
    REQUIRE(pass != nullptr);
    pass->setPipeline(draw.get());
    pass->setIndexBuffer(triangle.get(), IndexFormat::uint16);
    for (uint32_t i = 0; i < std::size(kDraws); ++i)
    {
      const Draw& d = kDraws[i];
      pass->setViewport(i * kColumn, 0, kColumn, kSize);
      pass->setScissorRect(i * kColumn, 0, kColumn, kSize);
      const IndirectDrawBounds::Checked checked = recorder.boundIndirectDraw(
          pass.get(),
          args.get(),
          i * kArgWords * sizeof(uint32_t),
          d.limits);
      INFO("check: " << recorder.lastError());
      REQUIRE(checked.buffer != nullptr);
      if (d.limits.indexed != 0)
        pass->drawIndexedIndirect(checked.buffer, checked.offset);
      else
        pass->drawIndirect(checked.buffer, checked.offset);
    }
    pass->finish();
    INFO("record: " << recorder.lastError());
    CHECK(recorder.lastError().empty());
    ore::cmd::replayOreStream(
        ctx,
        recorder.stream(),
        replayed,
        [&](ore::cmd::ResourceHandle h) {
          return recorder.realResources()[h & ore::cmd::kRealResourceMask]
              .get();
        });
    recorder.resetFrame();
    INFO("replay: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    oreGM.endFrame(renderContext);
    window->endFrame();

    const std::vector<uint8_t> px = readCanvas(window, canvas.get());
    for (uint32_t i = 0; i < std::size(kDraws); ++i)
    {
      const uint8_t seen[3] = {
          static_cast<uint8_t>(kDraws[i].drawn ? 50 : 0),
          0,
          0};
      INFO("frame " << frame << " draw " << i);
      expectPixel(px, i * kColumn + kColumn / 2, kSize / 2, seen);
    }
  }
}

void drawIndirectComputed(TestingWindow* window)
{
  drawWithComputedArguments(window, false);
}

void drawIndexedIndirectComputed(TestingWindow* window)
{
  drawWithComputedArguments(window, true);
}

#if defined(ORE_BACKEND_METAL)
void computeFromMetalSource(TestingWindow* window)
{
  computeIntoStorage(window, handWrittenShader);
}

// Only Metal replays a frame's recorded passes when the frame ends.
void computeReplayedWithFrame(TestingWindow* window)
{
  computeIntoStorage(window, bakedShader, Path::frameReplay);
}
#endif

void computeFromBakedWGSL(TestingWindow* window)
{
  computeIntoStorage(window, bakedShader);
}

void computeThroughRecorder(TestingWindow* window)
{
  computeIntoStorage(window, bakedShader, Path::recorder);
}

void computeReplayedInline(TestingWindow* window)
{
  computeIntoStorage(window, bakedShader, Path::inlineReplay);
}
} // namespace

TEST_CASE("ore's own shaders stay out of a creation observer", "[ore]")
{
  struct Counting : ore::cmd::CreationObserver
  {
    int assets = 0;
    void onShaderAsset(const ShaderAsset&, const std::vector<RstbEntryView>&)
        override
    {
      assets++;
    }
  } observer;
  ShaderAsset asset;
  REQUIRE(decodeBareRstb(
      asset,
      ore_compute_shaders::kShaderData,
      ore_compute_shaders::kShaderOffsets[1]));
  auto visit = [](const ShaderModuleDesc&,
                  uint32_t,
                  uint32_t,
                  const std::vector<RstbEntryView>&) { return true; };
  ore::cmd::setCreationObserver(&observer);
  const bool asScript = visitShaderAssetModules(
      ShaderTarget::msl,
      asset,
      visit);
  const bool asOre = visitShaderAssetModules(
      ShaderTarget::msl,
      asset,
      visit,
      true,
      false);
  ore::cmd::setCreationObserver(nullptr);
  CHECK(asScript);
  CHECK(asOre);
  CHECK(observer.assets == 1);
}

#if defined(ORE_BACKEND_METAL)

TEST_CASE("ore metal sizes runtime arrays from the bound buffers", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, sizeArraysFromWhatIsBound) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal computes into a storage buffer a draw reads", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, computeFromMetalSource) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal computes from a shader baked from WGSL", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, computeFromBakedWGSL) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal draws zeros from a fresh storage buffer", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, freshStorageReadsZero) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal replays recorded compute in order", "[ore]")
{
  SECTION("from a recording context")
  {
    if (ore_test::runOnBackends(kMetal, computeThroughRecorder) == 0)
      WARN("Metal is not available headless; skipping");
  }
  SECTION("as each pass finishes")
  {
    if (ore_test::runOnBackends(kMetal, computeReplayedInline) == 0)
      WARN("Metal is not available headless; skipping");
  }
  SECTION("when the frame ends")
  {
    if (ore_test::runOnBackends(kMetal, computeReplayedWithFrame) == 0)
      WARN("Metal is not available headless; skipping");
  }
}

TEST_CASE("ore metal writes one buffer from two pipelines of a pass", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, writeAcrossPipelines) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal draws with arguments a dispatch wrote", "[ore]")
{
  SECTION("plain")
  {
    if (ore_test::runOnBackends(kMetal, drawIndirectComputed) == 0)
      WARN("Metal is not available headless; skipping");
  }
  SECTION("indexed")
  {
    if (ore_test::runOnBackends(kMetal, drawIndexedIndirectComputed) == 0)
      WARN("Metal is not available headless; skipping");
  }
}

TEST_CASE("ore metal dispatches by counts a dispatch wrote", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, dispatchWithComputedCounts) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE(
    "ore metal draws from eight storage buffers and a texture past them",
    "[ore]")
{
  if (ore_test::runOnBackends(kMetal, drawFromCrowdedRegisters) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE(
    "ore metal counts indices from a draw's first vertex and instance",
    "[ore]")
{
  if (ore_test::runOnBackends(kMetal, drawFromBases) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE(
    "ore metal draws nothing for arguments past a draw's buffers",
    "[ore]")
{
  if (ore_test::runOnBackends(kMetal, drawIndirectBounded) == 0)
    WARN("Metal is not available headless; skipping");
}
#endif // ORE_BACKEND_METAL

#if defined(ORE_BACKEND_VK)
TEST_CASE("ore vulkan sizes runtime arrays from the bound buffers", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, sizeArraysFromWhatIsBound) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan computes from a shader baked from WGSL", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, computeFromBakedWGSL) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan draws zeros from a fresh storage buffer", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, freshStorageReadsZero) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan replays recorded compute in order", "[ore]")
{
  SECTION("from a recording context")
  {
    if (ore_test::runOnBackends(kVulkan, computeThroughRecorder) == 0)
      WARN("Vulkan is not available headless; skipping");
  }
  SECTION("as each pass finishes")
  {
    if (ore_test::runOnBackends(kVulkan, computeReplayedInline) == 0)
      WARN("Vulkan is not available headless; skipping");
  }
}

TEST_CASE("ore vulkan writes one buffer from two pipelines of a pass", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, writeAcrossPipelines) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan draws with arguments a dispatch wrote", "[ore]")
{
  SECTION("plain")
  {
    if (ore_test::runOnBackends(kVulkan, drawIndirectComputed) == 0)
      WARN("Vulkan is not available headless; skipping");
  }
  SECTION("indexed")
  {
    if (ore_test::runOnBackends(kVulkan, drawIndexedIndirectComputed) == 0)
      WARN("Vulkan is not available headless; skipping");
  }
}

TEST_CASE("ore vulkan dispatches by counts a dispatch wrote", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, dispatchWithComputedCounts) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE(
    "ore vulkan draws from eight storage buffers and a texture past them",
    "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, drawFromCrowdedRegisters) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE(
    "ore vulkan counts indices from a draw's first vertex and instance",
    "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, drawFromBases) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE(
    "ore vulkan draws nothing for arguments past a draw's buffers",
    "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, drawIndirectBounded) == 0)
    WARN("Vulkan is not available headless; skipping");
}
#endif // ORE_BACKEND_VK

#if defined(ORE_BACKEND_D3D11)
TEST_CASE("ore d3d11 sizes runtime arrays from the bound buffers", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, sizeArraysFromWhatIsBound) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 computes from a shader baked from WGSL", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, computeFromBakedWGSL) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 draws zeros from a fresh storage buffer", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, freshStorageReadsZero) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 replays recorded compute in order", "[ore]")
{
  SECTION("from a recording context")
  {
    if (ore_test::runOnBackends(kD3D11, computeThroughRecorder) == 0)
      WARN("Direct3D 11 is not available headless; skipping");
  }
  SECTION("as each pass finishes")
  {
    if (ore_test::runOnBackends(kD3D11, computeReplayedInline) == 0)
      WARN("Direct3D 11 is not available headless; skipping");
  }
}

TEST_CASE("ore d3d11 writes one buffer from two pipelines of a pass", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, writeAcrossPipelines) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 draws with arguments a dispatch wrote", "[ore]")
{
  SECTION("plain")
  {
    if (ore_test::runOnBackends(kD3D11, drawIndirectComputed) == 0)
      WARN("Direct3D 11 is not available headless; skipping");
  }
  SECTION("indexed")
  {
    if (ore_test::runOnBackends(kD3D11, drawIndexedIndirectComputed) == 0)
      WARN("Direct3D 11 is not available headless; skipping");
  }
}

TEST_CASE("ore d3d11 dispatches by counts a dispatch wrote", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, dispatchWithComputedCounts) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d11 draws from eight storage buffers and a texture past them",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, drawFromCrowdedRegisters) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d11 counts indices from a draw's first vertex and instance",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, drawFromBases) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d11 draws nothing for arguments past a draw's buffers",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, drawIndirectBounded) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}
#endif // ORE_BACKEND_D3D11

#if defined(ORE_BACKEND_D3D12)
TEST_CASE("ore d3d12 sizes runtime arrays from the bound buffers", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, sizeArraysFromWhatIsBound) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 computes from a shader baked from WGSL", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, computeFromBakedWGSL) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 draws zeros from a fresh storage buffer", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, freshStorageReadsZero) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 replays recorded compute in order", "[ore]")
{
  SECTION("from a recording context")
  {
    if (ore_test::runOnBackends(kD3D12, computeThroughRecorder) == 0)
      WARN("Direct3D 12 is not available headless; skipping");
  }
  SECTION("as each pass finishes")
  {
    if (ore_test::runOnBackends(kD3D12, computeReplayedInline) == 0)
      WARN("Direct3D 12 is not available headless; skipping");
  }
}

TEST_CASE("ore d3d12 writes one buffer from two pipelines of a pass", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, writeAcrossPipelines) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 draws with arguments a dispatch wrote", "[ore]")
{
  SECTION("plain")
  {
    if (ore_test::runOnBackends(kD3D12, drawIndirectComputed) == 0)
      WARN("Direct3D 12 is not available headless; skipping");
  }
  SECTION("indexed")
  {
    if (ore_test::runOnBackends(kD3D12, drawIndexedIndirectComputed) == 0)
      WARN("Direct3D 12 is not available headless; skipping");
  }
}

TEST_CASE("ore d3d12 dispatches by counts a dispatch wrote", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, dispatchWithComputedCounts) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d12 draws from eight storage buffers and a texture past them",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, drawFromCrowdedRegisters) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d12 counts indices from a draw's first vertex and instance",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, drawFromBases) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d12 draws nothing for arguments past a draw's buffers",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, drawIndirectBounded) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}
#endif // ORE_BACKEND_D3D12

#endif // ORE_BACKEND_METAL || ORE_BACKEND_VK || ORE_BACKEND_D3D11 || D3D12
