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
    defined(ORE_BACKEND_D3D11) || defined(ORE_BACKEND_D3D12) ||                \
    defined(ORE_BACKEND_GL) || defined(ORE_BACKEND_WGPU)
#define ORE_TEST_COMPUTE
#endif

#if defined(ORE_TEST_COMPUTE) || defined(ORE_BACKEND_GL)
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/ore/cmd/ore_deferred_compute_pass.hpp"
#include "rive/renderer/ore/cmd/ore_deferred_context.hpp"
#include "rive/renderer/ore/ore_bind_group_layout.hpp"
#include "rive/renderer/ore/ore_binding_map.hpp"
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/ore/ore_dispatch_bounds.hpp"
#include "rive/renderer/ore/ore_draw_bounds.hpp"
#include "rive/renderer/ore/ore_render_pass.hpp"
#include "rive/renderer/ore/ore_rstb_entry_bindings.hpp"
#include "rive/renderer/ore/ore_rstb_workgroups.hpp"
#include "rive/renderer/ore/ore_script_guards.hpp"
#include "rive/renderer/ore/ore_shader_asset_modules.hpp"
#include "rive/renderer/ore/ore_shader_module.hpp"
#include "ore_compute_shaders.rstb.hpp"
#if defined(ORE_BACKEND_VK)
#include "rive/renderer/ore/ore_context_vulkan.hpp"
#endif
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>
#include <thread>
#include <vector>
#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#endif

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
#if defined(ORE_BACKEND_WGPU)
constexpr TestingWindow::Backend kWGPU[] = {TestingWindow::Backend::wgpu};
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
#if defined(ORE_TEST_COMPUTE)
constexpr uint32_t kCount = 64;
constexpr uint32_t kBytes = kCount * sizeof(uint32_t);
#endif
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

// How a baked shader's HLSL entries are numbered. `perFile` drops their own
// registers, as a bake from before them reads.
enum class Registers
{
  perEntry,
  perFile,
};

// Shader `index` of ore_compute_shaders.rstb.hpp, baked from WGSL.
Shader bakedShaderAt(
    Context& ctx,
    size_t index,
    Registers registers = Registers::perEntry)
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
        ShaderModuleDesc numbered = desc;
        if (registers == Registers::perFile)
        {
          numbered.entryRegisterBytes = nullptr;
          numbered.entryRegisterSize = 0;
        }
        // Direct3D compiles each entry point as a module of its own.
        rcp<ShaderModule> module = ctx.makeShaderModule(numbered);
        for (uint32_t i = first; i < first + count; ++i)
          shader.modules[i] = module;
        return true;
      });
  REQUIRE(visited);
  return shader;
}

#if defined(ORE_TEST_COMPUTE)
// The shader of kMSL, as WGSL.
Shader bakedShader(Context& ctx) { return bakedShaderAt(ctx, 0); }

// A compute pipeline and the layout of what its entry point binds.
rcp<ComputePipeline> computePipelineFor(
    Context& make,
    ShaderModule* module,
    const std::string& entry,
    rcp<BindGroupLayout>& layout)
{
  // With the entry's sampler pairs, as a script's layout is made: WebGPU takes
  // no filtering sampler on a depth texture.
  layout = makeBindGroupLayoutFromBindingMap(
      make,
      bindingMapForComputeEntry(module, entry.c_str()),
      0,
      nullptr,
      0,
      module,
      nullptr,
      entry.c_str());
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

#endif // ORE_TEST_COMPUTE

// A draw of one triangle list into `target`, and the layouts of what its
// entry points bind in the first `layoutCount` groups.
// Null with `outError` set where the backend refuses the pipeline.
rcp<Pipeline> tryDrawPipelineFor(
    Context& make,
    ShaderModule* vertexModule,
    const std::string& vertex,
    ShaderModule* fragmentModule,
    const std::string& fragment,
    rcp<BindGroupLayout>* outLayouts,
    uint32_t layoutCount,
    std::string* outError,
    TextureFormat target = TextureFormat::rgba8unorm,
    const VertexBufferLayout* vertices = nullptr)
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
  desc.colorTargets[0].format = target;
  desc.colorCount = 1;
  desc.bindGroupLayouts = layouts;
  desc.bindGroupLayoutCount = layoutCount;
  desc.vertexBuffers = vertices;
  desc.vertexBufferCount = vertices != nullptr ? 1 : 0;
  return make.makePipeline(desc, outError);
}

rcp<Pipeline> drawPipelineFor(
    Context& make,
    ShaderModule* vertexModule,
    const std::string& vertex,
    ShaderModule* fragmentModule,
    const std::string& fragment,
    rcp<BindGroupLayout>* outLayouts,
    uint32_t layoutCount,
    TextureFormat target = TextureFormat::rgba8unorm,
    const VertexBufferLayout* vertices = nullptr)
{
  std::string error;
  rcp<Pipeline> pipeline = tryDrawPipelineFor(
      make,
      vertexModule,
      vertex,
      fragmentModule,
      fragment,
      outLayouts,
      layoutCount,
      &error,
      target,
      vertices);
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
    rcp<BindGroupLayout>& layout,
    TextureFormat target = TextureFormat::rgba8unorm)
{
  return drawPipelineFor(
      make,
      vertexModule,
      vertex,
      fragmentModule,
      fragment,
      &layout,
      1,
      target);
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

#if defined(ORE_TEST_COMPUTE)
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

// Only an old Android driver or a GL context below OpenGL ES 3.1 may keep
// compute off, and the tests skip there. GL may also give a draw stage fewer
// storage buffers than the test's draw reads, one in its fragment stage unless
// told otherwise.
bool lacksCompute(
    Context& ctx,
    uint32_t vertexBuffers = 0,
    uint32_t fragmentBuffers = 1)
{
  const Features& features = ctx.features();
  REQUIRE(features.computeShaders == features.storageBuffers);
#ifdef __ANDROID__
  const bool mayLack = true;
#else
  const bool mayLack = TestingWindow::backend() == TestingWindow::Backend::gl ||
                       TestingWindow::backend() ==
                           TestingWindow::Backend::angle;
#endif
  const bool draws = features.maxStorageBuffersInVertexStage >= vertexBuffers &&
                     features.maxStorageBuffersInFragmentStage >=
                         fragmentBuffers;
  if (mayLack && !(features.computeShaders && draws))
  {
    WARN("this driver keeps compute or a draw's storage off; skipping");
    return true;
  }
  REQUIRE(features.computeShaders);
  if (!mayLack)
  {
    REQUIRE(features.maxStorageBuffersInVertexStage == 8);
    REQUIRE(features.maxStorageBuffersInFragmentStage == 8);
  }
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
  // Direct3D 11, GL and ANGLE have no command buffer for a frame to open, so
  // they draw.
  if (TestingWindow::backend() != TestingWindow::Backend::d3d &&
      TestingWindow::backend() != TestingWindow::Backend::gl &&
      TestingWindow::backend() != TestingWindow::Backend::angle)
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

#endif // ORE_TEST_COMPUTE

// The frames of a test that reads back, on the device or through a recorder.
struct ReadbackFrames
{
  TestingWindow* window;
  RenderContext* renderContext;
  ore_gm::OreGMContext oreGM;
  Context& ctx;
  ore::cmd::DeferredOreContext recorder;
  ore::cmd::OreResident replayed;
  const bool recorded;

  ReadbackFrames(TestingWindow* window, bool recorded)
      : window(window)
      , renderContext(window->renderContext())
      , ctx(deviceOf(window, oreGM))
      , recorder(&ctx)
      , recorded(recorded)
  {}

  static Context& deviceOf(TestingWindow* window, ore_gm::OreGMContext& oreGM)
  {
    window->resize(kSize, kSize);
    REQUIRE(oreGM.ensureContext(window->renderContext()));
    return *window->renderContext()->getOreContext();
  }

  Context& make() { return recorded ? static_cast<Context&>(recorder) : ctx; }
  // The EGL window drives no Ore frame, so reads settle as a replay has them.
  void begin()
  {
    ctx.earlierFramesSubmitted();
    beginOreFrame(window, oreGM, renderContext);
  }

  // Hands the device what the recorder holds, where there is one.
  void replay()
  {
    if (!recorded)
      return;
    ore::cmd::replayOreStream(
        ctx,
        recorder.stream(),
        replayed,
        [&](ore::cmd::ResourceHandle h) {
          return recorder.realResources()[h & ore::cmd::kRealResourceMask]
              .get();
        });
    recorder.resetFrame();
  }
  void endFrame()
  {
    replay();
    INFO("frame: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    oreGM.endFrame(renderContext);
    window->endFrame();
  }
  // The bytes of `read` once frames enough have gone by.
  std::vector<uint8_t> bytesOf(BufferRead& read)
  {
    for (int frame = 0;
         frame < 600 && read.state() == BufferRead::State::pending;
         ++frame)
    {
      begin();
      endFrame();
#ifdef __EMSCRIPTEN__
      // A browser settles a read from its event loop.
      emscripten_sleep(1);
#else
      // Empty frames can outrun a GPU that other work keeps busy.
      if (frame >= 60)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
    }
    REQUIRE(read.state() == BufferRead::State::done);
    return read.take();
  }
  // The window must not go with frames still on the GPU.
  void drain()
  {
    begin();
    replay();
    oreGM.endFrame(renderContext);
    std::vector<uint8_t> pixels;
    window->endFrame(&pixels);
  }
};

#if defined(ORE_TEST_COMPUTE)
// A dispatch's output comes back through a readback buffer, on the device or
// through a recorder, then what an update and a copy between storage buffers
// leave with no frame open. Where the device reads nothing back it says so.
void readBuffersBack(TestingWindow* window, bool recorded)
{
  ReadbackFrames frames(window, recorded);
  Context& ctx = frames.ctx;
  if (lacksCompute(ctx))
    return;
  std::string error;
  BufferDesc backDesc{};
  backDesc.usage = BufferUsage::readback;
  backDesc.size = kBytes;
  if (!ctx.features().bufferReadback)
  {
    CHECK(ctx.makeBuffer(backDesc) == nullptr);
    CHECK(ctx.lastError().find("reads no buffers back") != std::string::npos);
    rcp<Buffer> from = makeBuffer(ctx, BufferUsage::storage, nullptr, kBytes);
    rcp<Buffer> to = makeBuffer(ctx, BufferUsage::storage, nullptr, kBytes);
    CHECK_FALSE(
        ctx.copyBufferToBuffer(from.get(), 0, to.get(), 0, kBytes, &error));
    CHECK(
        error.find("does not copy or read back buffers") != std::string::npos);
    return;
  }

  Context& make = frames.make();

  const Shader shader = bakedShader(make);
  rcp<BindGroupLayout> computeLayout;
  rcp<ComputePipeline> computePipeline = computePipelineFor(
      make,
      shader.computeModule(),
      shader.compute,
      computeLayout);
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
  rcp<Buffer> middle = makeBuffer(make, BufferUsage::storage, nullptr, kBytes);
  rcp<Buffer> back = make.makeBuffer(backDesc);
  REQUIRE(back != nullptr);
  const BindGroupDesc::UBOEntry uniforms[] = {{0, params.get(), 0, 0}};
  const BindGroupDesc::StorageEntry computeStorage[] = {
      {1, input.get(), 0, 0},
      {2, output.get(), 0, 0}};
  BindGroupDesc groupDesc;
  groupDesc.layout = computeLayout.get();
  groupDesc.ubos = uniforms;
  groupDesc.uboCount = 1;
  groupDesc.storageBuffers = computeStorage;
  groupDesc.storageBufferCount = 2;
  rcp<BindGroup> group = make.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << make.lastError());
  REQUIRE(group != nullptr);

  auto wordsOf = [&](BufferRead& read) {
    const std::vector<uint8_t> bytes = frames.bytesOf(read);
    std::vector<uint32_t> words(bytes.size() / sizeof(uint32_t));
    memcpy(words.data(), bytes.data(), bytes.size());
    return words;
  };
  auto copy =
      [&](Buffer* from, uint32_t at, Buffer* to, uint32_t toAt, uint32_t size) {
        error.clear();
        make.copyBufferToBuffer(from, at, to, toAt, size, &error);
        return error;
      };

  frames.begin();
  ctx.clearLastError();
  auto compute = make.beginComputePass({}, &error);
  INFO("beginComputePass: " << error);
  REQUIRE(compute != nullptr);
  compute->setPipeline(computePipeline.get());
  compute->setBindGroup(0, group.get());
  compute->dispatchWorkgroups(kCount / 8);
  // A device cannot encode a copy beside the pass, and a recorder keeps one
  // from running ahead of a pass that binds its buffer.
  CHECK(
      copy(output.get(), 0, back.get(), 0, kBytes)
          .find(
              recorded ? "while a pass that binds it is open"
                       : "while a pass is open") != std::string::npos);
  compute->finish();
  ctx.clearLastError();
  CHECK(copy(output.get(), 0, back.get(), 0, kBytes).empty());
  auto whole = make_rcp<BufferRead>();
  CHECK(make.readBuffer(back.get(), 0, kBytes, whole, &error));
  CHECK(
      copy(output.get(), 0, back.get(), 0, kBytes).find("has not settled") !=
      std::string::npos);
  make.clearLastError();
  frames.endFrame();
  const std::vector<uint32_t> computed = wordsOf(*whole);
  REQUIRE(computed.size() == kCount);
  for (uint32_t i = 0; i < kCount; ++i)
  {
    INFO("word " << i);
    CHECK(computed[i] == i * 3 + 1);
  }

  // With no frame open. A recorder's commands reach the device in the next.
  const uint32_t patch[2] = {70, 71};
  output->update(patch, sizeof(patch), 8 * sizeof(uint32_t));
  CHECK(copy(output.get(), 32, middle.get(), 16, 8).empty());
  CHECK(copy(middle.get(), 16, back.get(), 40, 8).empty());
  auto range = make_rcp<BufferRead>();
  CHECK(make.readBuffer(back.get(), 40, 8, range, &error));
  CHECK(wordsOf(*range) == std::vector<uint32_t>{70, 71});

  // A read outlives its buffer.
  backDesc.size = 16;
  rcp<Buffer> brief = make.makeBuffer(backDesc);
  REQUIRE(brief != nullptr);
  frames.begin();
  CHECK(copy(output.get(), 16, brief.get(), 8, 8).empty());
  auto orphan = make_rcp<BufferRead>();
  CHECK(make.readBuffer(brief.get(), 8, 8, orphan, &error));
  brief = nullptr;
  frames.endFrame();
  CHECK(wordsOf(*orphan) == std::vector<uint32_t>{13, 16});
  frames.drain();
}

void readBuffersBackAtOnce(TestingWindow* window)
{
  readBuffersBack(window, false);
}
void readBuffersBackRecorded(TestingWindow* window)
{
  readBuffersBack(window, true);
}
#endif // ORE_TEST_COMPUTE

// Texel (x, y) of layer or slice z, in a texture's first byte.
constexpr uint8_t readbackTexel(uint32_t x, uint32_t y, uint32_t z)
{
  return static_cast<uint8_t>(1 + x + 8 * y + 64 * z);
}

// Texels come back through a readback buffer as WebGPU lays them out: an
// array's layers that end their buffer, a row packed tight, and a volume's
// slices with rows farther apart than Metal takes in one copy, and what was
// uploaded to a render target. Then what an upload after a copy left, with no
// frame open.
void readTexturesBack(TestingWindow* window, bool recorded)
{
  ReadbackFrames frames(window, recorded);
  Context& ctx = frames.ctx;
  std::string error;
  if (!ctx.features().textureReadback)
  {
    CHECK_FALSE(ctx.copyTextureToBuffer({}, {1, 1, 1}, nullptr, {}, &error));
    CHECK(error.find("does not copy textures to buffers") != std::string::npos);
    return;
  }
  Context& make = frames.make();

  auto upload = [&](ore::Texture* texture, uint32_t z, bool blank) {
    const uint32_t texelBytes = textureFormatBytesPerTexel(texture->format());
    const uint32_t width = texture->width();
    const uint32_t height = texture->height();
    std::vector<uint8_t> texels(width * height * texelBytes, blank ? 0 : 255);
    for (uint32_t i = 0; !blank && i < width * height; ++i)
      texels[i * texelBytes] = readbackTexel(i % width, i / width, z);
    TextureDataDesc data{};
    data.data = texels.data();
    data.dataSize = static_cast<uint32_t>(texels.size());
    data.bytesPerRow = width * texelBytes;
    data.rowsPerImage = height;
    data.width = width;
    data.height = height;
    data.depth = 1;
    if (texture->type() == TextureType::texture3D)
      data.z = z;
    else
      data.layer = z;
    INFO("upload: " << error);
    REQUIRE(texture->upload(data, &error));
  };
  auto filled = [&](TextureType type,
                    TextureFormat format,
                    uint32_t width,
                    uint32_t height,
                    uint32_t layers = 2) {
    TextureDesc desc{};
    desc.type = type;
    desc.format = format;
    desc.width = width;
    desc.height = height;
    desc.depthOrArrayLayers = layers;
    // Metal keeps a render target where the CPU cannot write it.
    desc.renderTarget = layers == 1;
    rcp<ore::Texture> texture = make.makeTexture(desc);
    INFO("makeTexture: " << make.lastError());
    REQUIRE(texture != nullptr);
    for (uint32_t z = 0; z < layers; ++z)
      upload(texture.get(), z, false);
    return texture;
  };
  auto backOf = [&](uint32_t size) {
    BufferDesc desc{};
    desc.usage = BufferUsage::readback;
    desc.size = size;
    rcp<Buffer> buffer = make.makeBuffer(desc);
    INFO("makeBuffer: " << make.lastError());
    REQUIRE(buffer != nullptr);
    return buffer;
  };
  auto copy = [&](const TextureCopySide& from,
                  const TextureCopySize& size,
                  Buffer* to,
                  const TextureBufferLayout& layout) {
    error.clear();
    make.copyTextureToBuffer(from, size, to, layout, &error);
    return error;
  };
  auto read = [&](Buffer* buffer) {
    auto all = make_rcp<BufferRead>();
    INFO("readBuffer: " << error);
    REQUIRE(make.readBuffer(buffer, 0, buffer->size(), all, &error));
    return all;
  };
  // Whether the read holds the box of `from` as `layout` places it.
  auto holds = [&](BufferRead& read,
                   const TextureCopySide& from,
                   const TextureCopySize& size,
                   const TextureBufferLayout& layout) {
    const std::vector<uint8_t> bytes = frames.bytesOf(read);
    const uint32_t texelBytes = textureFormatBytesPerTexel(
        from.texture->format());
    for (uint32_t z = 0; z < size.depthOrArrayLayers; ++z)
    {
      for (uint32_t y = 0; y < size.height; ++y)
      {
        for (uint32_t x = 0; x < size.width; ++x)
        {
          const size_t at = layout.offset +
                            size_t(layout.bytesPerRow) *
                                (layout.rowsPerImage * z + y) +
                            x * texelBytes;
          if (at >= bytes.size() ||
              bytes[at] != readbackTexel(from.x + x, from.y + y, from.z + z))
          {
            UNSCOPED_INFO("texel " << x << ", " << y << ", " << z);
            return false;
          }
        }
      }
    }
    return true;
  };

  frames.begin();
  ctx.clearLastError();
  rcp<ore::Texture> stack = filled(
      TextureType::array2D,
      TextureFormat::rgba8unorm,
      8,
      4);
  rcp<ore::Texture> volume = filled(
      TextureType::texture3D,
      TextureFormat::r8unorm,
      4,
      4);
  const TextureCopySide wholeStack{stack.get()};
  const TextureBufferLayout apart{8, 256, 6};
  rcp<Buffer> layers = backOf(8 + 256 * 6 + 256 * 3 + 8 * 4);
  CHECK(copy(wholeStack, {8, 4, 2}, layers.get(), apart).empty());
  const TextureCopySide inside{stack.get(), 0, 2, 1, 1};
  rcp<Buffer> row = backOf(16);
  CHECK(copy(inside, {4, 1, 1}, row.get(), {}).empty());
  // The copies took what the texture held then.
  upload(stack.get(), 1, true);
  const TextureCopySide wholeVolume{volume.get()};
  const TextureBufferLayout wide{0, 2304, 4};
  rcp<Buffer> slices = backOf(2304 * 4 + 2304 * 3 + 4);
  CHECK(copy(wholeVolume, {4, 4, 2}, slices.get(), wide).empty());
  rcp<ore::Texture> target = filled(
      TextureType::texture2D,
      TextureFormat::rgba8unorm,
      64,
      64,
      1);
  const TextureCopySide wholeTarget{target.get()};
  const TextureBufferLayout padded{0, 256, 0};
  rcp<Buffer> uploaded = backOf(256 * 64);
  CHECK(copy(wholeTarget, {64, 64, 1}, uploaded.get(), padded).empty());
  auto layersRead = read(layers.get());
  auto rowRead = read(row.get());
  auto slicesRead = read(slices.get());
  auto uploadedRead = read(uploaded.get());
  CHECK(
      copy(inside, {4, 1, 1}, row.get(), {}).find("has not settled") !=
      std::string::npos);
  make.clearLastError();
  frames.endFrame();
  CHECK(holds(*layersRead, wholeStack, {8, 4, 2}, apart));
  CHECK(holds(*rowRead, inside, {4, 1, 1}, {}));
  CHECK(holds(*slicesRead, wholeVolume, {4, 4, 2}, wide));
  CHECK(holds(*uploadedRead, wholeTarget, {64, 64, 1}, padded));

  // With no frame open. A recorder's commands reach the device in the next.
  rcp<Buffer> blanked = backOf(256 + 4 * 4);
  CHECK(copy(inside, {4, 2, 1}, blanked.get(), {0, 256, 0}).empty());
  const std::vector<uint8_t> after = frames.bytesOf(*read(blanked.get()));
  REQUIRE(after.size() == 256 + 16);
  CHECK(after[0] == 0);
  CHECK(after[256 + 12] == 0);
  CHECK(holds(*read(row.get()), inside, {4, 1, 1}, {}));
  frames.drain();
}

// A texture nothing wrote reads back as zeros, as in WebGPU, where one of its
// size held other texels a moment before.
void readUnwrittenTextures(TestingWindow* window)
{
  ReadbackFrames frames(window, false);
  Context& ctx = frames.ctx;
  if (!ctx.features().textureReadback)
    return;
  std::string error;
  for (uint32_t round = 0; round < 8; ++round)
  {
    const uint32_t side = 64u << (round % 2);
    TextureDesc desc{};
    desc.width = side;
    desc.height = side;
    desc.renderTarget = round % 4 >= 2;
    desc.numMipmaps = round >= 4 ? 2 : 1;
    {
      frames.begin();
      rcp<ore::Texture> old = ctx.makeTexture(desc);
      REQUIRE(old != nullptr);
      const std::vector<uint8_t> texels(side * side * 4, 0xAB);
      TextureDataDesc data{};
      data.data = texels.data();
      data.dataSize = static_cast<uint32_t>(texels.size());
      data.bytesPerRow = side * 4;
      data.rowsPerImage = side;
      data.width = side;
      data.height = side;
      data.depth = 1;
      INFO("upload: " << error);
      REQUIRE(old->upload(data, &error));
      frames.endFrame();
    }
    // The old texture's memory is free once its frames are done.
    for (int frame = 0; frame < 4; ++frame)
    {
      frames.begin();
      frames.endFrame();
    }
    frames.begin();
    rcp<ore::Texture> fresh = ctx.makeTexture(desc);
    REQUIRE(fresh != nullptr);
    BufferDesc backDesc{};
    backDesc.usage = BufferUsage::readback;
    backDesc.size = side * side * 4;
    rcp<Buffer> back = ctx.makeBuffer(backDesc);
    REQUIRE(back != nullptr);
    // With two mips the second is the one read, after an upload to the
    // first.
    const uint32_t mip = desc.numMipmaps - 1;
    const uint32_t size = side >> mip;
    if (mip != 0)
    {
      const std::vector<uint8_t> texels(side * side * 4, 0xCD);
      TextureDataDesc data{};
      data.data = texels.data();
      data.dataSize = static_cast<uint32_t>(texels.size());
      data.bytesPerRow = side * 4;
      data.rowsPerImage = side;
      data.width = side;
      data.height = side;
      data.depth = 1;
      REQUIRE(fresh->upload(data, &error));
    }
    const bool copied = ctx.copyTextureToBuffer(
        {fresh.get(), mip},
        {size, size, 1},
        back.get(),
        {0, std::max(256u, size * 4), 0},
        &error);
    INFO("copyTextureToBuffer: " << error);
    REQUIRE(copied);
    auto read = make_rcp<BufferRead>();
    REQUIRE(ctx.readBuffer(back.get(), 0, back->size(), read, &error));
    frames.endFrame();
    const std::vector<uint8_t> bytes = frames.bytesOf(*read);
    INFO("round " << round);
    CHECK(std::count(bytes.begin(), bytes.end(), 0) == ptrdiff_t(bytes.size()));
  }
  frames.drain();
}

// The rest of a new texture reads back as zeros where an upload or a copy
// filled part of one layer or slice, and all of it where nothing did,
// whatever a backend zeroes that kind of texture through.
void readAroundUploads(TestingWindow* window)
{
  ReadbackFrames frames(window, false);
  Context& ctx = frames.ctx;
  const Features& has = ctx.features();
  if (!has.textureReadback)
    return;
  struct Kind
  {
    TextureType type;
    bool renderTarget;
    bool storage;
  };
  const Kind kinds[] = {
      {TextureType::array2D, false, false},
      {TextureType::texture3D, false, false},
      {TextureType::texture2D, false, true},
      {TextureType::texture3D, false, true},
      {TextureType::array2D, true, false},
      {TextureType::texture3D, true, false},
  };
  const uint32_t side = 8;
  const TextureDataDesc box = [] {
    TextureDataDesc data{};
    data.x = 2;
    data.y = 3;
    data.width = 4;
    data.height = 2;
    data.depth = 1;
    return data;
  }();
  std::string error;
  uint32_t read = 0;
  for (const Kind& kind : kinds)
  {
    INFO(
        "type " << static_cast<int>(kind.type) << " target "
                << kind.renderTarget << " storage " << kind.storage);
    if ((kind.type == TextureType::texture3D && !has.texture3D) ||
        (kind.storage && !has.storageTextures))
    {
      continue;
    }
    frames.begin();
    TextureDesc desc{};
    desc.type = kind.type;
    desc.width = side;
    desc.height = side;
    desc.depthOrArrayLayers = kind.type == TextureType::texture2D ? 1 : 3;
    desc.renderTarget = kind.renderTarget;
    desc.storageBinding = kind.storage;
    rcp<ore::Texture> texture = ctx.makeTexture(desc);
    if (texture == nullptr)
    {
      ctx.clearLastError();
      frames.endFrame();
      continue;
    }
    const uint32_t last = desc.depthOrArrayLayers - 1;
    // Metal keeps a render target where the CPU cannot write it, so the box
    // reaches one through a copy.
    const bool uploaded = !kind.renderTarget || has.textureCopy;
    rcp<ore::Texture> staged = texture;
    if (kind.renderTarget && uploaded)
    {
      desc.renderTarget = false;
      staged = ctx.makeTexture(desc);
      REQUIRE(staged != nullptr);
    }
    if (uploaded)
    {
      const std::vector<uint8_t> texels(box.width * box.height * 4, 0xCD);
      TextureDataDesc data = box;
      data.data = texels.data();
      data.dataSize = static_cast<uint32_t>(texels.size());
      if (kind.type == TextureType::texture3D)
        data.z = last;
      else
        data.layer = last;
      INFO("upload: " << error);
      REQUIRE(staged->upload(data, &error));
    }
    if (staged != texture)
    {
      const bool copied = ctx.copyTextureToTexture(
          {staged.get(), 0, box.x, box.y, last},
          {texture.get(), 0, box.x, box.y, last},
          {box.width, box.height, 1},
          &error);
      INFO("copyTextureToTexture: " << error);
      REQUIRE(copied);
    }
    rcp<BufferRead> reads[2];
    for (uint32_t i = 0; i < 2; ++i)
    {
      BufferDesc backDesc{};
      backDesc.usage = BufferUsage::readback;
      backDesc.size = 256 * (side - 1) + side * 4;
      rcp<Buffer> back = ctx.makeBuffer(backDesc);
      REQUIRE(back != nullptr);
      const bool copied = ctx.copyTextureToBuffer(
          {texture.get(), 0, 0, 0, i * last},
          {side, side, 1},
          back.get(),
          {0, 256, 0},
          &error);
      INFO("copyTextureToBuffer: " << error);
      REQUIRE(copied);
      reads[i] = make_rcp<BufferRead>();
      REQUIRE(ctx.readBuffer(back.get(), 0, back->size(), reads[i], &error));
    }
    frames.endFrame();
    for (uint32_t i = 0; i < 2; ++i)
    {
      const std::vector<uint8_t> bytes = frames.bytesOf(*reads[i]);
      for (uint32_t at = 0; at < side * side * 4; ++at)
      {
        const uint32_t x = at / 4 % side;
        const uint32_t y = at / 4 / side;
        const bool inBox = uploaded && i * last == last && x >= box.x &&
                           x < box.x + box.width && y >= box.y &&
                           y < box.y + box.height;
        if (bytes[256 * y + at % (side * 4)] != (inBox ? 0xCD : 0))
        {
          FAIL_CHECK("layer " << i * last << " texel " << x << ", " << y);
          break;
        }
      }
    }
    ++read;
  }
  CHECK(read >= 2);

  // A pass that clears a new target leaves its color, one that loads it
  // leaves zeros, and so does a target made while a pass is open. An upload
  // that pass refuses leaves its new texture zeros as well.
  frames.begin();
  TextureDesc desc{};
  desc.width = side;
  desc.height = side;
  desc.renderTarget = true;
  rcp<ore::Texture> targets[4];
  rcp<TextureView> views[2];
  for (uint32_t i = 0; i < 2; ++i)
  {
    targets[i] = ctx.makeTexture(desc);
    REQUIRE(targets[i] != nullptr);
    TextureViewDesc viewDesc{};
    viewDesc.texture = targets[i].get();
    views[i] = ctx.makeTextureView(viewDesc);
    REQUIRE(views[i] != nullptr);
  }
  RenderPassDesc passDesc = clearInto(views[0].get());
  passDesc.colorAttachments[0].clearColor = {1.f, 0.f, 0.f, 1.f};
  auto pass = ctx.beginRenderPass(passDesc);
  REQUIRE(pass != nullptr);
  targets[2] = ctx.makeTexture(desc);
  REQUIRE(targets[2] != nullptr);
  desc.renderTarget = false;
  targets[3] = ctx.makeTexture(desc);
  REQUIRE(targets[3] != nullptr);
  const std::vector<uint8_t> whole(side * side * 4, 0xCD);
  TextureDataDesc all{};
  all.data = whole.data();
  all.dataSize = static_cast<uint32_t>(whole.size());
  CHECK_FALSE(targets[3]->upload(all, &error));
  CHECK(error.find("cannot go inside a pass") != std::string::npos);
  ctx.clearLastError();
  pass->finish();
  passDesc.colorAttachments[0].view = views[1].get();
  passDesc.colorAttachments[0].loadOp = LoadOp::load;
  pass = ctx.beginRenderPass(passDesc);
  REQUIRE(pass != nullptr);
  pass->finish();
  rcp<BufferRead> reads[4];
  for (uint32_t i = 0; i < 4; ++i)
  {
    BufferDesc backDesc{};
    backDesc.usage = BufferUsage::readback;
    backDesc.size = 256 * (side - 1) + side * 4;
    rcp<Buffer> back = ctx.makeBuffer(backDesc);
    REQUIRE(back != nullptr);
    const bool copied = ctx.copyTextureToBuffer(
        {targets[i].get()},
        {side, side, 1},
        back.get(),
        {0, 256, 0},
        &error);
    INFO("copyTextureToBuffer: " << error);
    REQUIRE(copied);
    reads[i] = make_rcp<BufferRead>();
    REQUIRE(ctx.readBuffer(back.get(), 0, back->size(), reads[i], &error));
  }
  frames.endFrame();
  const uint8_t red[] = {255, 0, 0, 255};
  const uint8_t none[] = {0, 0, 0, 0};
  for (uint32_t i = 0; i < 4; ++i)
  {
    INFO("target " << i);
    const std::vector<uint8_t> bytes = frames.bytesOf(*reads[i]);
    for (size_t at : {size_t(0), size_t(256 * (side - 1) + (side - 1) * 4)})
      CHECK(memcmp(&bytes[at], i == 0 ? red : none, 4) == 0);
  }

  // A mip larger than Metal stages zeros in at once, its last rows short of a
  // whole stage.
  {
    const uint32_t wide = 2048, tall = 1100;
    TextureDesc large{};
    large.width = wide;
    large.height = tall;
    frames.begin();
    rcp<ore::Texture> texture = ctx.makeTexture(large);
    REQUIRE(texture != nullptr);
    const std::vector<uint8_t> texels(box.width * box.height * 4, 0xCD);
    TextureDataDesc data = box;
    data.data = texels.data();
    data.dataSize = static_cast<uint32_t>(texels.size());
    INFO("upload: " << error);
    REQUIRE(texture->upload(data, &error));
    BufferDesc backDesc{};
    backDesc.usage = BufferUsage::readback;
    backDesc.size = wide * 4 * tall;
    rcp<Buffer> back = ctx.makeBuffer(backDesc);
    REQUIRE(back != nullptr);
    const bool copied = ctx.copyTextureToBuffer(
        {texture.get()},
        {wide, tall, 1},
        back.get(),
        {0, wide * 4, 0},
        &error);
    INFO("copyTextureToBuffer: " << error);
    REQUIRE(copied);
    auto largeRead = make_rcp<BufferRead>();
    REQUIRE(ctx.readBuffer(back.get(), 0, back->size(), largeRead, &error));
    frames.endFrame();
    const std::vector<uint8_t> bytes = frames.bytesOf(*largeRead);
    REQUIRE(bytes.size() == backDesc.size);
    CHECK(bytes[(box.y * wide + box.x) * 4] == 0xCD);
    CHECK(
        std::count(bytes.begin(), bytes.end(), 0) ==
        ptrdiff_t(bytes.size() - texels.size()));
  }
  frames.drain();
}

// Each format's texels come back as the bytes they were uploaded, or the copy
// says GL cannot read that format.
void readFormatsBack(TestingWindow* window)
{
  ReadbackFrames frames(window, false);
  Context& ctx = frames.ctx;
  if (!ctx.features().textureReadback)
    return;
  const TextureFormat formats[] = {
      TextureFormat::r8unorm,
      TextureFormat::rg8unorm,
      TextureFormat::rgba8unorm,
      TextureFormat::rgb10a2unorm,
      TextureFormat::r16float,
      TextureFormat::rg16float,
      TextureFormat::rgba16float,
      TextureFormat::r32float,
      TextureFormat::rg32float,
      TextureFormat::rgba32float,
      TextureFormat::r32uint,
      TextureFormat::rg32uint,
      TextureFormat::rgba8uint,
  };
  // Among them the smallest and largest of each kind, and infinities.
  const uint16_t halves[] = {
      0x0000,
      0x8000,
      0x3c00,
      0xc000,
      0x0001,
      0x03ff,
      0x0400,
      0x7bff,
      0x7c00,
      0xfc00,
      0x3555,
      0xbbbb,
  };
  const uint32_t side = 4;
  struct Sent
  {
    TextureFormat format;
    std::vector<uint8_t> texels;
    rcp<BufferRead> read;
  };
  std::vector<Sent> sent;
  std::string error;
  frames.begin();
  for (TextureFormat format : formats)
  {
    INFO("format " << static_cast<int>(format));
    const uint32_t texelBytes = textureFormatBytesPerTexel(format);
    std::vector<uint8_t> texels(side * side * texelBytes);
    for (size_t i = 0; i < texels.size(); ++i)
      texels[i] = static_cast<uint8_t>(37 * i + 11);
    const bool half = format == TextureFormat::r16float ||
                      format == TextureFormat::rg16float ||
                      format == TextureFormat::rgba16float;
    const bool whole = format == TextureFormat::r32float ||
                       format == TextureFormat::rg32float ||
                       format == TextureFormat::rgba32float;
    for (size_t i = 0; half && i < texels.size() / 2; ++i)
      memcpy(&texels[i * 2], &halves[i % std::size(halves)], 2);
    // No float here is a NaN, whose bits a driver may change.
    for (size_t i = 3; whole && i < texels.size(); i += 4)
      texels[i] &= 0xbf;
    TextureDesc desc{};
    desc.format = format;
    desc.width = side;
    desc.height = side;
    rcp<ore::Texture> texture = ctx.makeTexture(desc);
    if (texture == nullptr)
    {
      ctx.clearLastError();
      continue;
    }
    TextureDataDesc data{};
    data.data = texels.data();
    data.dataSize = static_cast<uint32_t>(texels.size());
    data.bytesPerRow = side * texelBytes;
    data.rowsPerImage = side;
    data.width = side;
    data.height = side;
    data.depth = 1;
    INFO("upload: " << error);
    REQUIRE(texture->upload(data, &error));
    BufferDesc backDesc{};
    backDesc.usage = BufferUsage::readback;
    backDesc.size = 256 * (side - 1) + side * texelBytes;
    rcp<Buffer> back = ctx.makeBuffer(backDesc);
    REQUIRE(back != nullptr);
    if (!ctx.copyTextureToBuffer(
            {texture.get()},
            {side, side, 1},
            back.get(),
            {0, 256, 0},
            &error))
    {
      // GL reads a float format back only where it can draw to it.
      const Features& has = ctx.features();
      INFO("copyTextureToBuffer: " << error);
      CHECK(error.find("GL ") != std::string::npos);
      CHECK(
          ((whole && !has.colorBufferFloat) ||
           (half && !has.colorBufferFloat && !has.colorBufferHalfFloat)));
      ctx.clearLastError();
      continue;
    }
    auto read = make_rcp<BufferRead>();
    REQUIRE(ctx.readBuffer(back.get(), 0, back->size(), read, &error));
    sent.push_back({format, std::move(texels), std::move(read)});
  }
  frames.endFrame();
  CHECK(sent.size() >= 3);
  for (Sent& each : sent)
  {
    INFO("format " << static_cast<int>(each.format));
    const std::vector<uint8_t> bytes = frames.bytesOf(*each.read);
    const size_t rowBytes = each.texels.size() / side;
    for (uint32_t y = 0; y < side; ++y)
    {
      INFO("row " << y);
      CHECK(memcmp(&bytes[256 * y], &each.texels[rowBytes * y], rowBytes) == 0);
    }
  }
  frames.drain();
}

void readTexturesBackAtOnce(TestingWindow* window)
{
  readTexturesBack(window, false);
}
void readTexturesBackRecorded(TestingWindow* window)
{
  readTexturesBack(window, true);
}

#if defined(ORE_BACKEND_GL)
// GL packs what it reads back as the host last asked: the texels still come
// back tight, and the host's packing stands after.
void readBackUnderHostPacking(TestingWindow* window)
{
  ReadbackFrames frames(window, false);
  Context& ctx = frames.ctx;
  if (!ctx.features().textureReadback)
    return;
  frames.begin();
  TextureDesc desc{};
  desc.width = 1;
  desc.height = 2;
  rcp<ore::Texture> texture = ctx.makeTexture(desc);
  REQUIRE(texture != nullptr);
  const std::vector<uint8_t> texels = {1, 2, 3, 4, 5, 6, 7, 8};
  TextureDataDesc data{};
  data.data = texels.data();
  data.dataSize = static_cast<uint32_t>(texels.size());
  data.bytesPerRow = 4;
  data.rowsPerImage = 2;
  data.width = 1;
  data.height = 2;
  data.depth = 1;
  std::string error;
  REQUIRE(texture->upload(data, &error));
  BufferDesc backDesc{};
  backDesc.usage = BufferUsage::readback;
  backDesc.size = 256 + 4;
  rcp<Buffer> back = ctx.makeBuffer(backDesc);
  REQUIRE(back != nullptr);

  const GLenum names[] = {
      GL_PACK_ALIGNMENT,
      GL_PACK_ROW_LENGTH,
      GL_PACK_SKIP_PIXELS,
      GL_PACK_SKIP_ROWS,
  };
  const GLint host[] = {8, 3, 1, 1};
  for (size_t i = 0; i < std::size(names); ++i)
    glPixelStorei(names[i], host[i]);
  const bool copied = ctx.copyTextureToBuffer(
      {texture.get()},
      {1, 2, 1},
      back.get(),
      {0, 256, 0},
      &error);
  for (size_t i = 0; i < std::size(names); ++i)
  {
    GLint left = -1;
    glGetIntegerv(names[i], &left);
    CHECK(left == host[i]);
    // As our renderer keeps them.
    glPixelStorei(names[i], names[i] == GL_PACK_ALIGNMENT ? 4 : 0);
  }
  INFO("copyTextureToBuffer: " << error);
  REQUIRE(copied);
  auto read = make_rcp<BufferRead>();
  REQUIRE(ctx.readBuffer(back.get(), 0, back->size(), read, &error));
  frames.endFrame();
  const std::vector<uint8_t> bytes = frames.bytesOf(*read);
  REQUIRE(bytes.size() == 256 + 4);
  CHECK(memcmp(&bytes[0], &texels[0], 4) == 0);
  CHECK(memcmp(&bytes[256], &texels[4], 4) == 0);
  frames.drain();
}
#endif

// A square texture a pass can render to and a later one read, with its view.
rcp<TextureView> makeTargetView(
    Context& ctx,
    TextureFormat format,
    uint32_t size,
    rcp<ore::Texture>& texture)
{
  TextureDesc desc{};
  desc.width = size;
  desc.height = size;
  desc.format = format;
  desc.type = TextureType::texture2D;
  desc.renderTarget = true;
  desc.numMipmaps = 1;
  desc.sampleCount = 1;
  texture = ctx.makeTexture(desc);
  INFO("makeTexture: " << ctx.lastError());
  REQUIRE(texture != nullptr);
  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.mipCount = 1;
  viewDesc.layerCount = 1;
  rcp<TextureView> view = ctx.makeTextureView(viewDesc);
  REQUIRE(view != nullptr);
  return view;
}

#if defined(ORE_TEST_COMPUTE)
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
  if (lacksCompute(ctx, 1, 2))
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
  if (lacksCompute(ctx, 0, 3))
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

// A dispatch writes a draw's vertices into a buffer made for both, which a
// draw's fragments may also read through a bind group.
void drawComputedVertices(TestingWindow* window)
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

  const Shader shader = bakedShaderAt(ctx, 21);
  rcp<BindGroupLayout> computeLayout;
  rcp<ComputePipeline> compute = computePipelineFor(
      ctx,
      shader.moduleFor("cs_corners"),
      shader.physical("cs_corners"),
      computeLayout);
  ore::VertexAttribute corner{};
  corner.format = VertexFormat::float2;
  VertexBufferLayout vertices{};
  vertices.stride = 2 * sizeof(float);
  vertices.attributes = &corner;
  vertices.attributeCount = 1;
  rcp<BindGroupLayout> drawLayout;
  rcp<Pipeline> draw = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_corner"),
      shader.physical("vs_corner"),
      shader.moduleFor("fs_seen"),
      shader.physical("fs_seen"),
      &drawLayout,
      1,
      TextureFormat::rgba8unorm,
      &vertices);
  // Takes the vertices and binds nothing.
  rcp<Pipeline> plain = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_corner"),
      shader.physical("vs_corner"),
      shader.moduleFor("fs_plain"),
      shader.physical("fs_plain"),
      nullptr,
      0,
      TextureFormat::rgba8unorm,
      &vertices);

  // Three corners at the origin: nothing to fill until the dispatch.
  const float none[6] = {};
  BufferDesc cornersDesc{};
  cornersDesc.usage = BufferUsage::storage;
  cornersDesc.extraUsage = bufferUsageBit(BufferUsage::vertex);
  cornersDesc.size = sizeof(none);
  cornersDesc.data = none;
  rcp<Buffer> corners = ctx.makeBuffer(cornersDesc);
  INFO("makeBuffer: " << ctx.lastError());
  REQUIRE(corners != nullptr);
  const BindGroupDesc::StorageEntry written[] = {{0, corners.get(), 0, 0}};
  rcp<BindGroup> writes = storageGroup(ctx, computeLayout, written, 1);
  const BindGroupDesc::StorageEntry read[] = {{1, corners.get(), 0, 0}};
  rcp<BindGroup> reads = storageGroup(ctx, drawLayout, read, 1);

  const RenderPassDesc passDesc = clearInto(target.get());
  enum class Frame
  {
    drawn,
    dispatched,
    updatedAfter
  };
  auto drawFrame = [&](Frame frame, const uint8_t(&rgb)[3]) {
    beginOreFrame(window, oreGM, renderContext);
    ctx.clearLastError();
    if (frame == Frame::dispatched)
    {
      auto computePass = ctx.beginComputePass({});
      REQUIRE(computePass != nullptr);
      computePass->setPipeline(compute.get());
      computePass->setBindGroup(0, writes.get());
      computePass->dispatchWorkgroups(1);
      computePass->finish();
    }
    auto pass = ctx.beginRenderPass(passDesc);
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    if (frame == Frame::updatedAfter)
    {
      pass->setPipeline(plain.get());
    }
    else
    {
      pass->setPipeline(draw.get());
      pass->setBindGroup(0, reads.get());
    }
    pass->setVertexBuffer(0, corners.get());
    pass->draw(3);
    pass->finish();
    // The write waits for a pass that only took vertices to read them.
    if (frame == Frame::updatedAfter)
      corners->update(none, sizeof(none), 0);
    INFO("frame: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    oreGM.endFrame(renderContext);
    window->endFrame();
    expectCenterPixel(window, canvas.get(), rgb);
  };

  const uint8_t kCleared[3] = {0, 0, 0};
  const uint8_t kGreen[3] = {0, 255, 0};
  drawFrame(Frame::drawn, kCleared);
  drawFrame(Frame::dispatched, kGreen);
  // The corners stay as the dispatch left them, until the update after.
  drawFrame(Frame::updatedAfter, kGreen);
  drawFrame(Frame::drawn, kCleared);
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
  if (lacksCompute(ctx, 0, 8))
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

// A draw reads nine textures of one bind group, one more than Metal and
// Direct3D 11 once bound.
void drawFromNineTextures(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  const Shader shader = bakedShaderAt(ctx, 15);
  rcp<BindGroupLayout> layout;
  rcp<Pipeline> draw = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_ninth"),
      shader.physical("fs_ninth"),
      layout);

  constexpr uint32_t kCount = 9;
  rcp<ore::Texture> textures[kCount];
  rcp<TextureView> views[kCount];
  BindGroupDesc::TexEntry entries[kCount];
  for (uint32_t i = 0; i < kCount; ++i)
  {
    TextureDesc textureDesc{};
    textureDesc.width = 1;
    textureDesc.height = 1;
    textureDesc.format = TextureFormat::rgba8unorm;
    textures[i] = ctx.makeTexture(textureDesc);
    REQUIRE(textures[i] != nullptr);
    TextureViewDesc viewDesc{};
    viewDesc.texture = textures[i].get();
    views[i] = ctx.makeTextureView(viewDesc);
    REQUIRE(views[i] != nullptr);
    entries[i] = {i, views[i].get()};
  }
  BindGroupDesc groupDesc;
  groupDesc.layout = layout.get();
  groupDesc.textures = entries;
  groupDesc.textureCount = kCount;
  ctx.clearLastError();
  rcp<BindGroup> group = ctx.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(group != nullptr);

  beginOreFrame(window, oreGM, renderContext);
  for (uint32_t i = 0; i < kCount; ++i)
  {
    const bool last = i == kCount - 1;
    const uint8_t texel[4] = {
        static_cast<uint8_t>(last ? 0 : 10 * (i + 1)),
        static_cast<uint8_t>(last ? 255 : 0),
        0,
        255};
    TextureDataDesc data{};
    data.data = texel;
    data.width = 1;
    data.height = 1;
    data.bytesPerRow = 4;
    data.rowsPerImage = 1;
    textures[i]->upload(data);
  }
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

// Both shaders of a pass read a canvas an earlier pass of the frame drew. One
// canvas through a view wrapped before that pass, as a script's kept
// Image:view is, and another through the view the earlier pass drew into.
void sampleACanvasAPassDrew(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  constexpr uint32_t kCanvases = 2;
  rcp<RenderCanvas> drawn[kCanvases];
  rcp<RenderCanvas> shown[kCanvases];
  rcp<TextureView> drawnTargets[kCanvases];
  rcp<TextureView> shownTargets[kCanvases];
  for (uint32_t i = 0; i < kCanvases; ++i)
  {
    drawn[i] = renderContext->makeRenderCanvas(kSize, kSize);
    shown[i] = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(drawn[i] != nullptr);
    REQUIRE(shown[i] != nullptr);
    drawnTargets[i] = ctx.wrapCanvasTexture(drawn[i].get());
    shownTargets[i] = ctx.wrapCanvasTexture(shown[i].get());
    REQUIRE(drawnTargets[i] != nullptr);
    REQUIRE(shownTargets[i] != nullptr);
  }

  const Shader shader = bakedShaderAt(ctx, 29);
  rcp<BindGroupLayout> layout;
  rcp<Pipeline> draw = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_seen"),
      shader.physical("vs_seen"),
      shader.moduleFor("fs_seen"),
      shader.physical("fs_seen"),
      layout);

  beginOreFrame(window, oreGM, renderContext);
  rcp<TextureView> sampled = ctx.wrapCanvasSampleView(drawn[0].get());
  INFO("wrapCanvasSampleView: " << ctx.lastError());
  REQUIRE(sampled != nullptr);
  TextureView* const views[kCanvases] = {sampled.get(), drawnTargets[1].get()};
  rcp<BindGroup> groups[kCanvases];
  for (uint32_t i = 0; i < kCanvases; ++i)
  {
    const BindGroupDesc::TexEntry entry = {0, views[i]};
    BindGroupDesc groupDesc;
    groupDesc.layout = layout.get();
    groupDesc.textures = &entry;
    groupDesc.textureCount = 1;
    ctx.clearLastError();
    groups[i] = ctx.makeBindGroup(groupDesc);
    INFO("makeBindGroup " << i << ": " << ctx.lastError());
    REQUIRE(groups[i] != nullptr);
  }

  for (uint32_t i = 0; i < kCanvases; ++i)
  {
    RenderPassDesc green = clearInto(drawnTargets[i].get());
    green.colorAttachments[0].clearColor = {0.f, 1.f, 0.f, 1.f};
    auto pass = ctx.beginRenderPass(green);
    REQUIRE(pass != nullptr);
    pass->finish();
    pass = ctx.beginRenderPass(clearInto(shownTargets[i].get()));
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(draw.get());
    pass->setBindGroup(0, groups[i].get());
    pass->draw(3);
    pass->finish();
  }
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  window->endFrame();
  const uint8_t kGreen[3] = {0, 255, 0};
  for (uint32_t i = 0; i < kCanvases; ++i)
  {
    INFO("canvas " << i);
    expectCenterPixel(window, shown[i].get(), kGreen);
  }
}

// Begins the window's frame with each canvas cleared green in it by the 2D
// renderer.
void beginFrameOverGreenCanvases(
    TestingWindow* window,
    RenderContext* renderContext,
    const rcp<RenderCanvas>* canvases,
    uint32_t count)
{
  window->beginFrame({
      .name = "ore_metal_compute",
      .clearColor = 0xff000000,
      .doClear = true,
  });
  const auto windowFrame = renderContext->frameDescriptor();
  window->flushPLSContext();
  for (uint32_t i = 0; i < count; ++i)
  {
    auto canvasFrame = windowFrame;
    canvasFrame.renderTargetWidth = canvases[i]->width();
    canvasFrame.renderTargetHeight = canvases[i]->height();
    canvasFrame.clearColor = 0xff00ff00;
    renderContext->beginFrame(std::move(canvasFrame));
    window->flushPLSContext(canvases[i]->renderTarget());
  }
  auto resumedFrame = windowFrame;
  resumedFrame.loadAction = gpu::LoadAction::preserveRenderTarget;
  renderContext->beginFrame(std::move(resumedFrame));
}

// A pass samples, through the view a pass would draw into, a canvas the 2D
// renderer drew.
void sampleACanvasTheRendererDrew(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  rcp<RenderCanvas> drawn = renderContext->makeRenderCanvas(kSize, kSize);
  rcp<RenderCanvas> shown = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(drawn != nullptr);
  REQUIRE(shown != nullptr);
  rcp<TextureView> drawnTarget = ctx.wrapCanvasTexture(drawn.get());
  rcp<TextureView> shownTarget = ctx.wrapCanvasTexture(shown.get());
  REQUIRE(drawnTarget != nullptr);
  REQUIRE(shownTarget != nullptr);

  const Shader shader = bakedShaderAt(ctx, 29);
  rcp<BindGroupLayout> layout;
  rcp<Pipeline> draw = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_seen"),
      shader.physical("vs_seen"),
      shader.moduleFor("fs_seen"),
      shader.physical("fs_seen"),
      layout);

  beginFrameOverGreenCanvases(window, renderContext, &drawn, 1);
  oreGM.beginFrame(renderContext);
  const BindGroupDesc::TexEntry entry = {0, drawnTarget.get()};
  BindGroupDesc groupDesc;
  groupDesc.layout = layout.get();
  groupDesc.textures = &entry;
  groupDesc.textureCount = 1;
  ctx.clearLastError();
  rcp<BindGroup> group = ctx.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(group != nullptr);
  auto pass = ctx.beginRenderPass(clearInto(shownTarget.get()));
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
  expectCenterPixel(window, shown.get(), kGreen);
  expectCenterPixel(window, drawn.get(), kGreen);
}

// A compute pass begins no render pass, so it orders its own read of a canvas
// the 2D renderer drew.
void computeFromCanvasesTheRendererDrew(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (lacksCompute(ctx))
    return;
  constexpr uint32_t kCanvases = 2;
  rcp<RenderCanvas> drawn[kCanvases];
  for (rcp<RenderCanvas>& canvas : drawn)
  {
    canvas = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(canvas != nullptr);
  }
  rcp<RenderCanvas> shown = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(shown != nullptr);
  rcp<TextureView> shownTarget = ctx.wrapCanvasTexture(shown.get());
  REQUIRE(shownTarget != nullptr);

  const Shader shader = bakedShaderAt(ctx, 34);
  rcp<BindGroupLayout> readLayout, showLayout;
  rcp<ComputePipeline> read = computePipelineFor(
      ctx,
      shader.moduleFor("cs_sampled"),
      shader.physical("cs_sampled"),
      readLayout);
  rcp<Pipeline> show = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_shown"),
      shader.physical("fs_shown"),
      showLayout);
  const float kUnread[8] = {};
  rcp<Buffer> texels = makeBuffer(
      ctx,
      BufferUsage::storage,
      kUnread,
      sizeof(kUnread));
  const BindGroupDesc::StorageEntry shownTexels = {3, texels.get(), 0, 0};
  rcp<BindGroup> showGroup = storageGroup(ctx, showLayout, &shownTexels, 1);

  beginFrameOverGreenCanvases(window, renderContext, drawn, kCanvases);
  oreGM.beginFrame(renderContext);
  // One through a view kept for sampling and one through its color view.
  const rcp<TextureView> views[kCanvases] = {
      ctx.wrapCanvasSampleView(drawn[0].get()),
      ctx.wrapCanvasTexture(drawn[1].get())};
  REQUIRE(views[0] != nullptr);
  REQUIRE(views[1] != nullptr);
  const BindGroupDesc::TexEntry textures[] = {
      {0, views[0].get()},
      {1, views[1].get()}};
  const BindGroupDesc::StorageEntry written = {2, texels.get(), 0, 0};
  BindGroupDesc readDesc;
  readDesc.layout = readLayout.get();
  readDesc.textures = textures;
  readDesc.textureCount = kCanvases;
  readDesc.storageBuffers = &written;
  readDesc.storageBufferCount = 1;
  ctx.clearLastError();
  auto computePass = ctx.beginComputePass({});
  REQUIRE(computePass != nullptr);
  // Made inside the pass, as WebGPU allows.
  rcp<BindGroup> readGroup = ctx.makeBindGroup(readDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(readGroup != nullptr);
  computePass->setPipeline(read.get());
  computePass->setBindGroup(0, readGroup.get());
  computePass->dispatchWorkgroups(1);
  computePass->finish();
  auto pass = ctx.beginRenderPass(clearInto(shownTarget.get()));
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
  const uint8_t kGreen[3] = {0, 255, 0};
  expectCenterPixel(window, shown.get(), kGreen);
}

// A draw reads nine uniform buffers and nine samplers over three bind groups,
// one more of each than Direct3D 12 once bound for a shader file.
void drawFromNinthRegisters(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  const Shader shader = bakedShaderAt(ctx, 22);
  constexpr uint32_t kGroups = 3;
  rcp<BindGroupLayout> layouts[kGroups];
  rcp<Pipeline> draw = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_registers"),
      shader.physical("fs_registers"),
      layouts,
      kGroups);

  constexpr uint32_t kCount = 9;
  rcp<Buffer> values[kCount];
  rcp<Sampler> samplers[kCount];
  BindGroupDesc::UBOEntry uniforms[kCount];
  BindGroupDesc::SampEntry sampled[kCount];
  for (uint32_t i = 0; i < kCount; ++i)
  {
    const bool last = i == kCount - 1;
    const float value[4] = {static_cast<float>(i + 1), 0, 0, 0};
    values[i] = makeBuffer(ctx, BufferUsage::uniform, value, sizeof(value));
    SamplerDesc samplerDesc{};
    samplerDesc.wrapU = last ? WrapMode::repeat : WrapMode::clampToEdge;
    samplers[i] = ctx.makeSampler(samplerDesc);
    REQUIRE(samplers[i] != nullptr);
    uniforms[i] = {last ? 0 : i, values[i].get(), 0, 0};
    sampled[i] = {last ? 1 : i, samplers[i].get()};
  }
  TextureDesc textureDesc{};
  textureDesc.width = 2;
  textureDesc.height = 1;
  textureDesc.format = TextureFormat::rgba8unorm;
  rcp<ore::Texture> texture = ctx.makeTexture(textureDesc);
  REQUIRE(texture != nullptr);
  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  rcp<TextureView> view = ctx.makeTextureView(viewDesc);
  REQUIRE(view != nullptr);
  const BindGroupDesc::TexEntry tint = {2, view.get()};

  BindGroupDesc groupDescs[kGroups];
  groupDescs[0].ubos = uniforms;
  groupDescs[0].uboCount = kCount - 1;
  groupDescs[1].samplers = sampled;
  groupDescs[1].samplerCount = kCount - 1;
  groupDescs[2].ubos = &uniforms[kCount - 1];
  groupDescs[2].uboCount = 1;
  groupDescs[2].samplers = &sampled[kCount - 1];
  groupDescs[2].samplerCount = 1;
  groupDescs[2].textures = &tint;
  groupDescs[2].textureCount = 1;
  rcp<BindGroup> groups[kGroups];
  for (uint32_t g = 0; g < kGroups; ++g)
  {
    groupDescs[g].layout = layouts[g].get();
    ctx.clearLastError();
    groups[g] = ctx.makeBindGroup(groupDescs[g]);
    INFO("makeBindGroup " << g << ": " << ctx.lastError());
    REQUIRE(groups[g] != nullptr);
  }

  beginOreFrame(window, oreGM, renderContext);
  // Green then red, so only a sampler that repeats reads green past the edge.
  const uint8_t texels[8] = {0, 255, 0, 255, 255, 0, 0, 255};
  TextureDataDesc data{};
  data.data = texels;
  data.width = 2;
  data.height = 1;
  data.bytesPerRow = sizeof(texels);
  data.rowsPerImage = 1;
  texture->upload(data);
  auto pass = ctx.beginRenderPass(clearInto(target.get()));
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kSize, kSize);
  pass->setPipeline(draw.get());
  for (uint32_t g = 0; g < kGroups; ++g)
    pass->setBindGroup(g, groups[g].get());
  pass->draw(3);
  pass->finish();
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  window->endFrame();
  const uint8_t kGreen[3] = {0, 255, 0};
  expectCenterPixel(window, canvas.get(), kGreen);
}

// A file may hold more uniform buffers than Direct3D leaves one shader, each
// entry counting its own. Numbered per file the thirteenth is refused there.
void drawFromThirteenthUniform(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  // The first twelve, then the first and the thirteenth.
  constexpr uint32_t kDraws = 2;
  constexpr uint32_t kGroups = 2;
  constexpr uint32_t kCount = 13;
  const char* const kFragments[kDraws] = {"fs_twelve", "fs_thirteenth"};
  const uint32_t kFirstOfGroup1[kDraws] = {1, kCount - 1};
  const uint32_t kCountOfGroup1[kDraws] = {kCount - 2, 1};

  rcp<Buffer> values[kCount];
  BindGroupDesc::UBOEntry uniforms[kCount];
  for (uint32_t i = 0; i < kCount; ++i)
  {
    const float value[4] = {static_cast<float>(i + 1), 0, 0, 0};
    values[i] = makeBuffer(ctx, BufferUsage::uniform, value, sizeof(value));
    // The first is alone in group 0 and the rest count from 0 in group 1.
    uniforms[i] = {i == 0 ? 0 : i - 1, values[i].get(), 0, 0};
  }

  const Shader shader = bakedShaderAt(ctx, 28);
  rcp<RenderCanvas> canvases[kDraws];
  rcp<TextureView> targets[kDraws];
  rcp<BindGroupLayout> layouts[kDraws][kGroups];
  rcp<Pipeline> pipelines[kDraws];
  rcp<BindGroup> groups[kDraws][kGroups];
  for (uint32_t d = 0; d < kDraws; ++d)
  {
    canvases[d] = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(canvases[d] != nullptr);
    targets[d] = ctx.wrapCanvasTexture(canvases[d].get());
    REQUIRE(targets[d] != nullptr);
    std::string error;
    pipelines[d] = tryDrawPipelineFor(
        ctx,
        shader.moduleFor("vs_cover"),
        shader.physical("vs_cover"),
        shader.moduleFor(kFragments[d]),
        shader.physical(kFragments[d]),
        layouts[d],
        kGroups,
        &error);
    INFO("makePipeline " << d << ": " << error);
    REQUIRE(pipelines[d] != nullptr);
    BindGroupDesc descs[kGroups];
    descs[0].ubos = uniforms;
    descs[0].uboCount = 1;
    descs[1].ubos = &uniforms[kFirstOfGroup1[d]];
    descs[1].uboCount = kCountOfGroup1[d];
    for (uint32_t g = 0; g < kGroups; ++g)
    {
      descs[g].layout = layouts[d][g].get();
      ctx.clearLastError();
      groups[d][g] = ctx.makeBindGroup(descs[g]);
      INFO("makeBindGroup " << d << ", " << g << ": " << ctx.lastError());
      REQUIRE(groups[d][g] != nullptr);
    }
  }

  const TestingWindow::Backend backend = TestingWindow::backend();
  if (backend == TestingWindow::Backend::d3d ||
      backend == TestingWindow::Backend::d3d12)
  {
    const Shader old = bakedShaderAt(ctx, 28, Registers::perFile);
    // A layout from another shader file can number the thirteenth lower.
    std::vector<BindGroupLayoutEntry> entries = layouts[1][1]->entries();
    for (BindGroupLayoutEntry& entry : entries)
      entry.nativeSlotVS = entry.nativeSlotFS = 1;
    BindGroupLayoutDesc lowerDesc;
    lowerDesc.groupIndex = 1;
    lowerDesc.entries = entries.data();
    lowerDesc.entryCount = static_cast<uint32_t>(entries.size());
    rcp<BindGroupLayout> lower = ctx.makeBindGroupLayout(lowerDesc);
    REQUIRE(lower != nullptr);
    BindGroupLayout* borrowed[kGroups] = {layouts[1][0].get(), lower.get()};
    const std::string vertex = old.physical("vs_cover");
    const std::string fragment = old.physical(kFragments[1]);
    PipelineDesc desc{};
    desc.vertexModule = old.moduleFor("vs_cover");
    desc.fragmentModule = old.moduleFor(kFragments[1]);
    desc.vertexEntryPoint = vertex.c_str();
    desc.fragmentEntryPoint = fragment.c_str();
    desc.topology = PrimitiveTopology::triangleList;
    desc.colorTargets[0].format = TextureFormat::rgba8unorm;
    desc.colorCount = 1;
    desc.bindGroupLayouts = borrowed;
    desc.bindGroupLayoutCount = kGroups;
    std::string error;
    rcp<Pipeline> refused = ctx.makePipeline(desc, &error);
    INFO("makePipeline with a borrowed layout: " << error);
    CHECK(refused == nullptr);
    CHECK(error.find("is register 12, past the 12") != std::string::npos);
  }

  beginOreFrame(window, oreGM, renderContext);
  for (uint32_t d = 0; d < kDraws; ++d)
  {
    auto pass = ctx.beginRenderPass(clearInto(targets[d].get()));
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(pipelines[d].get());
    for (uint32_t g = 0; g < kGroups; ++g)
      pass->setBindGroup(g, groups[d][g].get());
    // Counted from 0, as Direct3D does without our rewrite, nothing covers.
    pass->draw(3, 1, 3);
    pass->finish();
  }
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  window->endFrame();
  const uint8_t kGreen[3] = {0, 255, 0};
  for (uint32_t d = 0; d < kDraws; ++d)
    expectCenterPixel(window, canvases[d].get(), kGreen);
}

// A file may hold more samplers than Metal's table, each entry counting its
// own. Numbered per file the seventeenth has no slot there.
void drawFromSeventeenthSampler(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  // The first sixteen, then the first, the ninth and the seventeenth.
  constexpr uint32_t kDraws = 2;
  constexpr uint32_t kGroups = 3;
  constexpr uint32_t kCount = 17;
  constexpr uint32_t kPerGroup = 8;
  const char* const kFragments[kDraws] = {"fs_sixteen", "fs_seventeenth"};
  const uint32_t kReadOfGroup[kDraws] = {kPerGroup, 1};

  rcp<Sampler> samplers[kCount];
  BindGroupDesc::SampEntry sampled[kCount];
  for (uint32_t i = 0; i < kCount; ++i)
  {
    SamplerDesc samplerDesc{};
    // The last sampler each entry reads.
    samplerDesc.wrapU = i >= kCount - 2 ? WrapMode::repeat
                                        : WrapMode::clampToEdge;
    samplers[i] = ctx.makeSampler(samplerDesc);
    REQUIRE(samplers[i] != nullptr);
    sampled[i] = {i % kPerGroup, samplers[i].get()};
  }
  TextureDesc textureDesc{};
  textureDesc.width = 2;
  textureDesc.height = 1;
  textureDesc.format = TextureFormat::rgba8unorm;
  rcp<ore::Texture> texture = ctx.makeTexture(textureDesc);
  REQUIRE(texture != nullptr);
  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  rcp<TextureView> view = ctx.makeTextureView(viewDesc);
  REQUIRE(view != nullptr);
  const BindGroupDesc::TexEntry tint = {1, view.get()};

  const Shader shader = bakedShaderAt(ctx, 35);
  rcp<RenderCanvas> canvases[kDraws];
  rcp<TextureView> targets[kDraws];
  rcp<BindGroupLayout> layouts[kDraws][kGroups];
  rcp<Pipeline> pipelines[kDraws];
  rcp<BindGroup> groups[kDraws][kGroups];
  for (uint32_t d = 0; d < kDraws; ++d)
  {
    canvases[d] = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(canvases[d] != nullptr);
    targets[d] = ctx.wrapCanvasTexture(canvases[d].get());
    REQUIRE(targets[d] != nullptr);
    pipelines[d] = drawPipelineFor(
        ctx,
        shader.moduleFor("vs_cover"),
        shader.physical("vs_cover"),
        shader.moduleFor(kFragments[d]),
        shader.physical(kFragments[d]),
        layouts[d],
        kGroups);
    BindGroupDesc descs[kGroups];
    for (uint32_t g = 0; g < 2; ++g)
    {
      descs[g].samplers = &sampled[g * kPerGroup];
      descs[g].samplerCount = kReadOfGroup[d];
    }
    descs[2].textures = &tint;
    descs[2].textureCount = 1;
    if (d == 1)
    {
      descs[2].samplers = &sampled[kCount - 1];
      descs[2].samplerCount = 1;
    }
    for (uint32_t g = 0; g < kGroups; ++g)
    {
      descs[g].layout = layouts[d][g].get();
      ctx.clearLastError();
      groups[d][g] = ctx.makeBindGroup(descs[g]);
      INFO("makeBindGroup " << d << ", " << g << ": " << ctx.lastError());
      REQUIRE(groups[d][g] != nullptr);
    }
  }

  beginOreFrame(window, oreGM, renderContext);
  // Green then red, so only a sampler that repeats reads green past the edge.
  const uint8_t texels[8] = {0, 255, 0, 255, 255, 0, 0, 255};
  TextureDataDesc data{};
  data.data = texels;
  data.width = 2;
  data.height = 1;
  data.bytesPerRow = sizeof(texels);
  data.rowsPerImage = 1;
  texture->upload(data);
  for (uint32_t d = 0; d < kDraws; ++d)
  {
    auto pass = ctx.beginRenderPass(clearInto(targets[d].get()));
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(pipelines[d].get());
    for (uint32_t g = 0; g < kGroups; ++g)
      pass->setBindGroup(g, groups[d][g].get());
    pass->draw(3);
    pass->finish();
  }
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  window->endFrame();
  const uint8_t kGreen[3] = {0, 255, 0};
  for (uint32_t d = 0; d < kDraws; ++d)
    expectCenterPixel(window, canvases[d].get(), kGreen);
}

// A file may hold more buffers than Metal leaves an entry point, each entry
// counting its own. Numbered per file the thirty first is on the slot of our
// sizes buffer.
void drawFromThirtyFirstBuffer(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (lacksCompute(ctx))
    return;
  // Three uniforms of each group, then one of each and the thirty first.
  constexpr uint32_t kDraws = 2;
  constexpr uint32_t kGroups = 4;
  constexpr uint32_t kPerGroup = 8;
  const char* const kFragments[kDraws] = {"fs_twelve", "fs_thirty_first"};
  const uint32_t kReadOfGroup[kDraws] = {3, 1};

  rcp<Buffer> values[kGroups * kPerGroup];
  BindGroupDesc::UBOEntry uniforms[kGroups * kPerGroup];
  for (uint32_t i = 0; i < kGroups * kPerGroup; ++i)
  {
    const float value[4] = {static_cast<float>(i + 1), 0, 0, 0};
    values[i] = makeBuffer(ctx, BufferUsage::uniform, value, sizeof(value));
    uniforms[i] = {i % kPerGroup, values[i].get(), 0, 0};
  }
  const uint32_t words[3] = {5, 6, 7};
  rcp<Buffer> tail = makeBuffer(
      ctx,
      BufferUsage::storage,
      words,
      sizeof(words));
  const BindGroupDesc::StorageEntry stored = {kPerGroup - 1, tail.get(), 0, 0};

  const Shader shader = bakedShaderAt(ctx, 36);
  rcp<RenderCanvas> canvases[kDraws];
  rcp<TextureView> targets[kDraws];
  rcp<BindGroupLayout> layouts[kDraws][kGroups];
  rcp<Pipeline> pipelines[kDraws];
  rcp<BindGroup> groups[kDraws][kGroups];
  for (uint32_t d = 0; d < kDraws; ++d)
  {
    canvases[d] = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(canvases[d] != nullptr);
    targets[d] = ctx.wrapCanvasTexture(canvases[d].get());
    REQUIRE(targets[d] != nullptr);
    pipelines[d] = drawPipelineFor(
        ctx,
        shader.moduleFor("vs_cover"),
        shader.physical("vs_cover"),
        shader.moduleFor(kFragments[d]),
        shader.physical(kFragments[d]),
        layouts[d],
        kGroups);
    BindGroupDesc descs[kGroups];
    for (uint32_t g = 0; g < kGroups; ++g)
    {
      descs[g].ubos = &uniforms[g * kPerGroup];
      descs[g].uboCount = kReadOfGroup[d];
    }
    if (d == 1)
    {
      descs[kGroups - 1].uboCount = 0;
      descs[kGroups - 1].storageBuffers = &stored;
      descs[kGroups - 1].storageBufferCount = 1;
    }
    for (uint32_t g = 0; g < kGroups; ++g)
    {
      descs[g].layout = layouts[d][g].get();
      ctx.clearLastError();
      groups[d][g] = ctx.makeBindGroup(descs[g]);
      INFO("makeBindGroup " << d << ", " << g << ": " << ctx.lastError());
      REQUIRE(groups[d][g] != nullptr);
    }
  }

  beginOreFrame(window, oreGM, renderContext);
  for (uint32_t d = 0; d < kDraws; ++d)
  {
    auto pass = ctx.beginRenderPass(clearInto(targets[d].get()));
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(pipelines[d].get());
    for (uint32_t g = 0; g < kGroups; ++g)
      pass->setBindGroup(g, groups[d][g].get());
    pass->draw(3);
    pass->finish();
  }
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  window->endFrame();
  const uint8_t kGreen[3] = {0, 255, 0};
  for (uint32_t d = 0; d < kDraws; ++d)
    expectCenterPixel(window, canvases[d].get(), kGreen);
}

// A vertex and a fragment file may number the uniform they share differently.
void drawFromFilesNumberedApart(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  constexpr uint32_t kDraws = 2;
  rcp<RenderCanvas> canvases[kDraws];
  rcp<TextureView> targets[kDraws];
  for (uint32_t d = 0; d < kDraws; ++d)
  {
    canvases[d] = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(canvases[d] != nullptr);
    targets[d] = ctx.wrapCanvasTexture(canvases[d].get());
    REQUIRE(targets[d] != nullptr);
  }

  const Shader vertex = bakedShaderAt(ctx, 32);
  const Shader fragment = bakedShaderAt(ctx, 33);
  rcp<BindGroupLayout> layout;
  rcp<Pipeline> pipelines[kDraws];
  pipelines[0] = drawPipelineFor(
      ctx,
      vertex.moduleFor("vs_both"),
      vertex.physical("vs_both"),
      fragment.moduleFor("fs_both"),
      fragment.physical("fs_both"),
      layout);

  // The same layout, and so the same bind group, serves a fragment entry that
  // reads the shared uniform alone, from the first register where registers
  // count per entry point.
  const std::string both = vertex.physical("vs_both");
  const std::string plain = fragment.physical("fs_plain");
  BindGroupLayout* shared = layout.get();
  PipelineDesc plainDesc{};
  plainDesc.vertexModule = vertex.moduleFor("vs_both");
  plainDesc.fragmentModule = fragment.moduleFor("fs_plain");
  plainDesc.vertexEntryPoint = both.c_str();
  plainDesc.fragmentEntryPoint = plain.c_str();
  plainDesc.topology = PrimitiveTopology::triangleList;
  plainDesc.colorTargets[0].format = TextureFormat::rgba8unorm;
  plainDesc.colorCount = 1;
  plainDesc.bindGroupLayouts = &shared;
  plainDesc.bindGroupLayoutCount = 1;
  std::string plainError;
  pipelines[1] = ctx.makePipeline(plainDesc, &plainError);
  INFO("makePipeline for fs_plain: " << plainError);
  REQUIRE(pipelines[1] != nullptr);

  // Read from the other's register, the vertex stage would scale by 0 and
  // the fragment stage would show red.
  const float kTint[4] = {0.0f, 0.0f, 0.8f, 0.0f};
  const float kBoth[4] = {1.0f, 0.4f, 0.0f, 0.0f};
  rcp<Buffer> tint = makeBuffer(
      ctx,
      BufferUsage::uniform,
      kTint,
      sizeof(kTint));
  rcp<Buffer> scale = makeBuffer(
      ctx,
      BufferUsage::uniform,
      kBoth,
      sizeof(kBoth));
  const BindGroupDesc::UBOEntry uniforms[] = {
      {0, tint.get(), 0, 0},
      {1, scale.get(), 0, 0}};
  BindGroupDesc groupDesc;
  groupDesc.layout = layout.get();
  groupDesc.ubos = uniforms;
  groupDesc.uboCount = 2;
  rcp<BindGroup> group = ctx.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(group != nullptr);

  beginOreFrame(window, oreGM, renderContext);
  for (uint32_t d = 0; d < kDraws; ++d)
  {
    auto pass = ctx.beginRenderPass(clearInto(targets[d].get()));
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(pipelines[d].get());
    pass->setBindGroup(0, group.get());
    pass->draw(3);
    pass->finish();
  }
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  ore_gm::invalidateGLStateAfterOre(renderContext);
  window->endFrame();
  const uint8_t kShown[kDraws][3] = {{0, 102, 204}, {0, 102, 0}};
  for (uint32_t d = 0; d < kDraws; ++d)
    expectCenterPixel(window, canvases[d].get(), kShown[d]);
}

// Each stage samples one texture through a sampler of its own, whether or not
// the program keeps what the vertex stage samples, and one fragment stage
// through both.
void sampleThroughEachStagesSampler(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  constexpr uint32_t kDraws = 4;
  const char* const kVertices[kDraws] =
      {"vs_pointed", "vs_idle", "vs_pointed", "vs_idle"};
  const char* const kFragments[kDraws] =
      {"fs_filtered", "fs_filtered", "fs_both", "fs_both"};

  const Shader shader = bakedShaderAt(ctx, 38);
  rcp<BindGroupLayout> layouts[kDraws];
  rcp<Pipeline> pipelines[kDraws];
  for (uint32_t d = 0; d < kDraws; ++d)
  {
    pipelines[d] = drawPipelineFor(
        ctx,
        shader.moduleFor(kVertices[d]),
        shader.physical(kVertices[d]),
        shader.moduleFor(kFragments[d]),
        shader.physical(kFragments[d]),
        layouts[d]);
  }

  TextureDesc textureDesc{};
  textureDesc.width = 2;
  textureDesc.height = 1;
  textureDesc.format = TextureFormat::rgba8unorm;
  rcp<ore::Texture> texture = ctx.makeTexture(textureDesc);
  REQUIRE(texture != nullptr);
  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  rcp<TextureView> view = ctx.makeTextureView(viewDesc);
  REQUIRE(view != nullptr);
  rcp<Sampler> pointed = ctx.makeSampler(SamplerDesc{});
  SamplerDesc filteredDesc{};
  filteredDesc.minFilter = Filter::linear;
  filteredDesc.magFilter = Filter::linear;
  rcp<Sampler> filtered = ctx.makeSampler(filteredDesc);
  REQUIRE(pointed != nullptr);
  REQUIRE(filtered != nullptr);
  const BindGroupDesc::TexEntry sampled = {0, view.get()};
  const BindGroupDesc::SampEntry samplers[] = {
      {1, pointed.get()},
      {2, filtered.get()}};
  rcp<BindGroup> groups[kDraws];
  rcp<RenderCanvas> canvases[kDraws];
  rcp<TextureView> targets[kDraws];
  for (uint32_t d = 0; d < kDraws; ++d)
  {
    BindGroupDesc groupDesc;
    groupDesc.layout = layouts[d].get();
    groupDesc.textures = &sampled;
    groupDesc.textureCount = 1;
    groupDesc.samplers = samplers;
    groupDesc.samplerCount = 2;
    groups[d] = ctx.makeBindGroup(groupDesc);
    INFO("makeBindGroup: " << ctx.lastError());
    REQUIRE(groups[d] != nullptr);
    canvases[d] = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(canvases[d] != nullptr);
    targets[d] = ctx.wrapCanvasTexture(canvases[d].get());
    REQUIRE(targets[d] != nullptr);
  }

  beginOreFrame(window, oreGM, renderContext);
  const uint8_t texels[8] = {0, 0, 0, 255, 255, 0, 0, 255};
  TextureDataDesc data{};
  data.data = texels;
  data.width = 2;
  data.height = 1;
  data.bytesPerRow = 8;
  data.rowsPerImage = 1;
  texture->upload(data);
  for (uint32_t d = 0; d < kDraws; ++d)
  {
    auto pass = ctx.beginRenderPass(clearInto(targets[d].get()));
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(pipelines[d].get());
    pass->setBindGroup(0, groups[d].get());
    pass->draw(3);
    pass->finish();
  }
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  ore_gm::invalidateGLStateAfterOre(renderContext);
  window->endFrame();
  const uint8_t kGreen[3] = {0, 255, 0};
  for (uint32_t d = 0; d < kDraws; ++d)
  {
    INFO("entries " << kVertices[d] << " and " << kFragments[d]);
    expectCenterPixel(window, canvases[d].get(), kGreen);
  }
}

// A compute entry reads one texture through two samplers and by a fetch.
void computeThroughEachSampler(TestingWindow* window)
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

  const Shader shader = bakedShaderAt(ctx, 39);
  rcp<BindGroupLayout> readLayout, showLayout;
  rcp<ComputePipeline> read = computePipelineFor(
      ctx,
      shader.moduleFor("cs_both"),
      shader.physical("cs_both"),
      readLayout);
  rcp<Pipeline> show = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_shown"),
      shader.physical("fs_shown"),
      showLayout);

  TextureDesc textureDesc{};
  textureDesc.width = 2;
  textureDesc.height = 1;
  textureDesc.format = TextureFormat::rgba8unorm;
  rcp<ore::Texture> texture = ctx.makeTexture(textureDesc);
  REQUIRE(texture != nullptr);
  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  rcp<TextureView> view = ctx.makeTextureView(viewDesc);
  REQUIRE(view != nullptr);
  rcp<Sampler> pointed = ctx.makeSampler(SamplerDesc{});
  SamplerDesc filteredDesc{};
  filteredDesc.minFilter = Filter::linear;
  filteredDesc.magFilter = Filter::linear;
  rcp<Sampler> filtered = ctx.makeSampler(filteredDesc);
  REQUIRE(pointed != nullptr);
  REQUIRE(filtered != nullptr);
  const float kUnread[4] = {};
  rcp<Buffer> reads = makeBuffer(
      ctx,
      BufferUsage::storage,
      kUnread,
      sizeof(kUnread));
  const BindGroupDesc::TexEntry sampled = {0, view.get()};
  const BindGroupDesc::SampEntry samplers[] = {
      {1, pointed.get()},
      {2, filtered.get()}};
  const BindGroupDesc::StorageEntry written = {3, reads.get(), 0, 0};
  BindGroupDesc readDesc;
  readDesc.layout = readLayout.get();
  readDesc.textures = &sampled;
  readDesc.textureCount = 1;
  readDesc.samplers = samplers;
  readDesc.samplerCount = 2;
  readDesc.storageBuffers = &written;
  readDesc.storageBufferCount = 1;
  rcp<BindGroup> readGroup = ctx.makeBindGroup(readDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(readGroup != nullptr);
  const BindGroupDesc::StorageEntry shown = {4, reads.get(), 0, 0};
  rcp<BindGroup> showGroup = storageGroup(ctx, showLayout, &shown, 1);

  beginOreFrame(window, oreGM, renderContext);
  const uint8_t texels[8] = {64, 0, 0, 255, 255, 0, 0, 255};
  TextureDataDesc data{};
  data.data = texels;
  data.width = 2;
  data.height = 1;
  data.bytesPerRow = 8;
  data.rowsPerImage = 1;
  texture->upload(data);
  auto computePass = ctx.beginComputePass({});
  REQUIRE(computePass != nullptr);
  computePass->setPipeline(read.get());
  computePass->setBindGroup(0, readGroup.get());
  computePass->dispatchWorkgroups(1);
  computePass->finish();
  auto pass = ctx.beginRenderPass(clearInto(target.get()));
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kSize, kSize);
  pass->setPipeline(show.get());
  pass->setBindGroup(0, showGroup.get());
  pass->draw(3);
  pass->finish();
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  ore_gm::invalidateGLStateAfterOre(renderContext);
  window->endFrame();
  const uint8_t kGreen[3] = {0, 255, 0};
  expectCenterPixel(window, canvas.get(), kGreen);
}

// WebGPU lets a compute pipeline take a layout reflected from another shader
// file, whose registers a backend may number differently.
void computeThroughBorrowedLayout(TestingWindow* window)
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

  const Shader lent = bakedShaderAt(ctx, 30);
  const Shader borrowed = bakedShaderAt(ctx, 31);
  rcp<BindGroupLayout> lentLayout = makeBindGroupLayoutFromBindingMap(
      ctx,
      bindingMapForComputeEntry(
          lent.moduleFor("cs_lent"),
          lent.physical("cs_lent").c_str()),
      1);
  REQUIRE(lentLayout != nullptr);
  BindGroupLayout* computeLayouts[] = {nullptr, lentLayout.get()};
  const std::string entry = borrowed.physical("cs_borrowed");
  ComputePipelineDesc computeDesc;
  computeDesc.module = borrowed.moduleFor("cs_borrowed");
  computeDesc.entryPoint = entry.c_str();
  computeDesc.bindGroupLayouts = computeLayouts;
  computeDesc.bindGroupLayoutCount = 2;
  std::string error;
  rcp<ComputePipeline> compute = ctx.makeComputePipeline(computeDesc, &error);
  INFO("makeComputePipeline: " << error);
  REQUIRE(compute != nullptr);
  rcp<BindGroupLayout> drawLayout;
  rcp<Pipeline> draw = drawPipelineFor(
      ctx,
      borrowed.moduleFor("vs_cover"),
      borrowed.physical("vs_cover"),
      borrowed.moduleFor("fs_shown"),
      borrowed.physical("fs_shown"),
      drawLayout);

  // The layout has a uniform ahead of the scale that the pipeline never reads.
  const uint32_t kSkipped[4] = {7, 0, 0, 0};
  const uint32_t kScale[4] = {3, 0, 0, 0};
  const uint32_t kInput[4] = {10, 40, 85, 0};
  const uint32_t kOutput[4] = {};
  rcp<Buffer> skipped = makeBuffer(
      ctx,
      BufferUsage::uniform,
      kSkipped,
      sizeof(kSkipped));
  rcp<Buffer> scale = makeBuffer(
      ctx,
      BufferUsage::uniform,
      kScale,
      sizeof(kScale));
  rcp<Buffer> input = makeBuffer(
      ctx,
      BufferUsage::storage,
      kInput,
      sizeof(kInput));
  rcp<Buffer> output = makeBuffer(
      ctx,
      BufferUsage::storage,
      kOutput,
      sizeof(kOutput));
  const BindGroupDesc::UBOEntry uniforms[] = {
      {0, skipped.get(), 0, 0},
      {1, scale.get(), 0, 0}};
  const BindGroupDesc::StorageEntry storage[] = {
      {2, input.get(), 0, 0},
      {3, output.get(), 0, 0}};
  BindGroupDesc computeGroupDesc;
  computeGroupDesc.layout = lentLayout.get();
  computeGroupDesc.ubos = uniforms;
  computeGroupDesc.uboCount = 2;
  computeGroupDesc.storageBuffers = storage;
  computeGroupDesc.storageBufferCount = 2;
  rcp<BindGroup> computeGroup = ctx.makeBindGroup(computeGroupDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(computeGroup != nullptr);
  const BindGroupDesc::StorageEntry shown[] = {{0, output.get(), 0, 0}};
  rcp<BindGroup> drawGroup = storageGroup(ctx, drawLayout, shown, 1);

  beginOreFrame(window, oreGM, renderContext);
  ctx.clearLastError();
  auto computePass = ctx.beginComputePass({});
  REQUIRE(computePass != nullptr);
  computePass->setPipeline(compute.get());
  computePass->setBindGroup(1, computeGroup.get());
  computePass->dispatchWorkgroups(3);
  computePass->finish();
  auto pass = ctx.beginRenderPass(clearInto(target.get()));
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kSize, kSize);
  pass->setPipeline(draw.get());
  pass->setBindGroup(0, drawGroup.get());
  pass->draw(3);
  pass->finish();
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  window->endFrame();
  const uint8_t kScaled[3] = {30, 120, 255};
  expectCenterPixel(window, canvas.get(), kScaled);
}

// A draw reads one layer of an array and one face of a cube as plain 2D
// textures, through 2D views of them.
void sampleLayersThrough2DViews(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (!ctx.features().textureViewSampling)
  {
    WARN("no sampling through texture views on this backend; skipping");
    return;
  }
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  const Shader shader = bakedShaderAt(ctx, 16);
  rcp<BindGroupLayout> layout;
  rcp<Pipeline> draw = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_layers"),
      shader.physical("fs_layers"),
      layout);

  // Every layer holds its own texel, so a view of the wrong one shows.
  auto layered = [&](TextureType type, uint32_t layers) {
    TextureDesc desc{};
    desc.width = 2;
    desc.height = 2;
    desc.depthOrArrayLayers = layers;
    desc.format = TextureFormat::rgba8unorm;
    desc.type = type;
    rcp<ore::Texture> texture = ctx.makeTexture(desc);
    INFO("makeTexture: " << ctx.lastError());
    REQUIRE(texture != nullptr);
    return texture;
  };
  auto viewOf = [&](ore::Texture* texture, uint32_t layer) {
    TextureViewDesc desc{};
    desc.texture = texture;
    desc.dimension = TextureViewDimension::texture2D;
    desc.baseLayer = layer;
    rcp<TextureView> view = ctx.makeTextureView(desc);
    INFO("makeTextureView: " << ctx.lastError());
    REQUIRE(view != nullptr);
    return view;
  };
  rcp<ore::Texture> stack = layered(TextureType::array2D, 2);
  rcp<ore::Texture> cube = layered(TextureType::cube, 6);
  rcp<TextureView> lower = viewOf(stack.get(), 0);
  rcp<TextureView> upper = viewOf(stack.get(), 1);
  rcp<TextureView> face = viewOf(cube.get(), 3);
  rcp<Sampler> pointed = ctx.makeSampler(SamplerDesc{});
  REQUIRE(pointed != nullptr);
  const BindGroupDesc::TexEntry textures[] = {
      {0, lower.get()},
      {1, upper.get()},
      {2, face.get()}};
  const BindGroupDesc::SampEntry sampler = {3, pointed.get()};
  BindGroupDesc groupDesc;
  groupDesc.layout = layout.get();
  groupDesc.textures = textures;
  groupDesc.textureCount = 3;
  groupDesc.samplers = &sampler;
  groupDesc.samplerCount = 1;
  ctx.clearLastError();
  rcp<BindGroup> group = ctx.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(group != nullptr);

  beginOreFrame(window, oreGM, renderContext);
  auto fill = [&](ore::Texture* texture, uint32_t layer, uint8_t from) {
    const uint8_t texel[4] = {
        from,
        static_cast<uint8_t>(from + 10),
        static_cast<uint8_t>(from + 20),
        255};
    uint8_t texels[4 * 4];
    for (int i = 0; i < 4; ++i)
      memcpy(texels + i * 4, texel, 4);
    TextureDataDesc data{};
    data.data = texels;
    data.dataSize = sizeof(texels);
    data.bytesPerRow = 8;
    data.rowsPerImage = 2;
    data.layer = layer;
    data.width = 2;
    data.height = 2;
    std::string error;
    INFO("upload: " << error);
    REQUIRE(texture->upload(data, &error));
  };
  fill(stack.get(), 0, 10);
  fill(stack.get(), 1, 40);
  for (uint32_t f = 0; f < 6; ++f)
    fill(cube.get(), f, f == 3 ? 70 : static_cast<uint8_t>(100 + 20 * f));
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

  const std::vector<uint8_t> px = readCanvas(window, canvas.get());
  static const char* const kChecks[] = {
      "layer 0 of an array",
      "layer 1 of an array",
      "layer 1 of an array, through a sampler",
      "face 3 of a cube"};
  const uint8_t kRight[3] = {0, 255, 0};
  const uint8_t kUnused[3] = {0, 0, 255};
  for (int strip = 0; strip < 16; ++strip)
  {
    const bool isCheck = strip < static_cast<int>(std::size(kChecks));
    INFO(
        "strip " << strip << ": "
                 << (isCheck ? kChecks[strip] : "not a check"));
    expectPixel(px, strip * 2, kSize / 2, isCheck ? kRight : kUnused);
  }
}

// A pass paints a color and a depth texture, a compute pass of the same frame
// reads both every way a stage may, and a draw paints a strip per check.
void computeReadsTextures(TestingWindow* window)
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

  constexpr uint32_t kTexels = 8;
  rcp<ore::Texture> paintedTexture, depthTexture;
  rcp<TextureView> painted = makeTargetView(
      ctx,
      TextureFormat::rgba8unorm,
      kTexels,
      paintedTexture);
  rcp<TextureView> depth = makeTargetView(
      ctx,
      TextureFormat::depth32float,
      kTexels,
      depthTexture);

  const Shader shader = bakedShaderAt(ctx, 10);
  PipelineDesc paintDesc{};
  paintDesc.vertexModule = shader.moduleFor("vs_cover");
  paintDesc.fragmentModule = shader.moduleFor("fs_paint");
  const std::string cover = shader.physical("vs_cover");
  const std::string paintEntry = shader.physical("fs_paint");
  paintDesc.vertexEntryPoint = cover.c_str();
  paintDesc.fragmentEntryPoint = paintEntry.c_str();
  paintDesc.topology = PrimitiveTopology::triangleList;
  paintDesc.colorTargets[0].format = TextureFormat::rgba8unorm;
  paintDesc.colorCount = 1;
  paintDesc.depthStencil.format = TextureFormat::depth32float;
  paintDesc.depthStencil.depthCompare = CompareFunction::always;
  paintDesc.depthStencil.depthWriteEnabled = true;
  std::string error;
  rcp<Pipeline> paint = ctx.makePipeline(paintDesc, &error);
  INFO("makePipeline: " << error);
  REQUIRE(paint != nullptr);

  rcp<BindGroupLayout> readLayout, showLayout;
  rcp<ComputePipeline> read = computePipelineFor(
      ctx,
      shader.moduleFor("cs_reads"),
      shader.physical("cs_reads"),
      readLayout);
  rcp<Pipeline> show = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      cover,
      shader.moduleFor("fs_show"),
      shader.physical("fs_show"),
      showLayout);

  SamplerDesc samplerDesc{};
  rcp<Sampler> pointed = ctx.makeSampler(samplerDesc);
  samplerDesc.compare = CompareFunction::less;
  rcp<Sampler> compared = ctx.makeSampler(samplerDesc);
  samplerDesc.compare = CompareFunction::none;
  samplerDesc.minFilter = Filter::linear;
  samplerDesc.magFilter = Filter::linear;
  rcp<Sampler> filtered = ctx.makeSampler(samplerDesc);
  REQUIRE(pointed != nullptr);
  REQUIRE(compared != nullptr);
  REQUIRE(filtered != nullptr);

  const uint32_t unchecked[16] = {};
  rcp<Buffer> checks = makeBuffer(
      ctx,
      BufferUsage::storage,
      unchecked,
      sizeof(unchecked));
  const BindGroupDesc::TexEntry textures[] = {
      {0, painted.get()},
      {1, depth.get()}};
  const BindGroupDesc::SampEntry samplers[] = {
      {2, filtered.get()},
      {3, compared.get()},
      {6, pointed.get()}};
  const BindGroupDesc::StorageEntry written = {4, checks.get(), 0, 0};
  const BindGroupDesc::StorageEntry shown = {5, checks.get(), 0, 0};
  BindGroupDesc groupDesc;
  groupDesc.layout = readLayout.get();
  groupDesc.textures = textures;
  groupDesc.textureCount = 2;
  groupDesc.samplers = samplers;
  groupDesc.samplerCount = 3;
  groupDesc.storageBuffers = &written;
  groupDesc.storageBufferCount = 1;
  ctx.clearLastError();
  rcp<BindGroup> readGroup = ctx.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(readGroup != nullptr);
  // The draw gathers with two of the samplers and never points.
  groupDesc.layout = showLayout.get();
  groupDesc.samplerCount = 2;
  groupDesc.storageBuffers = &shown;
  rcp<BindGroup> showGroup = ctx.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(showGroup != nullptr);

  beginOreFrame(window, oreGM, renderContext);
  RenderPassDesc paintPass = clearInto(painted.get());
  paintPass.depthStencil.view = depth.get();
  auto pass = ctx.beginRenderPass(paintPass);
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kTexels, kTexels);
  pass->setPipeline(paint.get());
  pass->draw(3);
  pass->finish();
  auto compute = ctx.beginComputePass({}, &error);
  INFO("beginComputePass: " << error);
  REQUIRE(compute != nullptr);
  compute->setPipeline(read.get());
  compute->setBindGroup(0, readGroup.get());
  compute->dispatchWorkgroups(1);
  compute->finish();
  pass = ctx.beginRenderPass(clearInto(target.get()));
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

  static const char* const kChecks[] = {
      "textureLoad of a color",
      "textureSampleLevel at a texel",
      "textureSampleLevel between texels",
      "textureDimensions",
      "textureLoad of a depth",
      "textureSampleCompareLevel",
      "textureSampleLevel of a depth",
      "textureGather",
      "textureGatherCompare",
      "textureGather in a fragment stage",
      "textureGatherCompare in a fragment stage"};
  const std::vector<uint8_t> px = readCanvas(window, canvas.get());
  const uint8_t kRight[3] = {0, 255, 0};
  const uint8_t kUnused[3] = {0, 0, 255};
  for (int strip = 0; strip < 16; ++strip)
  {
    const bool check = strip < static_cast<int>(std::size(kChecks));
    INFO("strip " << strip << ": " << (check ? kChecks[strip] : "not a check"));
    expectPixel(px, strip * 2, kSize / 2, check ? kRight : kUnused);
  }
}

#endif // ORE_TEST_COMPUTE

// The textures a draw reads get their texels only through copies: out of a
// corner of one texture, between two mips of another, and from what a pass
// drew through a slice of a volume and the layers of an array to a cube face.
// Uploads made after a copy land after it.
void copyTextures(TestingWindow* window, bool recorded)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (!ctx.features().textureCopy)
  {
    WARN("no texture copies on this backend yet; skipping");
    return;
  }
  INFO((recorded ? "recorded" : "at once"));
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  ore::cmd::DeferredOreContext recorder(&ctx);
  ore::cmd::OreResident replayed;
  Context& make = recorded ? static_cast<Context&>(recorder) : ctx;
  const Shader shader = bakedShaderAt(make, 16);
  rcp<BindGroupLayout> layout;
  rcp<Pipeline> draw = drawPipelineFor(
      make,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_layers"),
      shader.physical("fs_layers"),
      layout);

  auto textureOf = [&](TextureType type,
                       uint32_t size,
                       uint32_t depthOrLayers = 1,
                       uint32_t mips = 1,
                       bool drawn = false) {
    TextureDesc desc{};
    desc.width = size;
    desc.height = size;
    desc.depthOrArrayLayers = depthOrLayers;
    desc.format = TextureFormat::rgba8unorm;
    desc.type = type;
    desc.numMipmaps = mips;
    desc.renderTarget = drawn;
    rcp<ore::Texture> texture = make.makeTexture(desc);
    INFO("makeTexture: " << make.lastError());
    REQUIRE(texture != nullptr);
    return texture;
  };
  auto viewOf = [&](ore::Texture* texture, uint32_t mip, uint32_t layer) {
    TextureViewDesc desc{};
    desc.texture = texture;
    desc.baseMipLevel = mip;
    desc.baseLayer = layer;
    rcp<TextureView> view = make.makeTextureView(desc);
    INFO("makeTextureView: " << make.lastError());
    REQUIRE(view != nullptr);
    return view;
  };
  // A render target, which Metal keeps where the CPU cannot write it.
  rcp<ore::Texture> corners = textureOf(TextureType::texture2D, 64, 1, 1, true);
  rcp<ore::Texture> painted = textureOf(TextureType::array2D, 4, 2, 1, true);
  rcp<TextureView> paintedView = viewOf(painted.get(), 0, 0);
  rcp<ore::Texture> volume = textureOf(TextureType::texture3D, 4, 4);
  rcp<ore::Texture> stack = textureOf(TextureType::array2D, 2, 3);
  rcp<ore::Texture> plain = textureOf(TextureType::texture2D, 2);
  rcp<ore::Texture> leveled = textureOf(TextureType::texture2D, 8, 1, 2);
  rcp<ore::Texture> cube = textureOf(TextureType::cube, 2, 6);
  rcp<TextureView> lower = viewOf(plain.get(), 0, 0);
  rcp<TextureView> upper = viewOf(leveled.get(), 1, 0);
  // Where no view samples one face of a cube, a last copy takes the face to
  // a texture of its own.
  rcp<ore::Texture> flat = ctx.features().textureViewSampling
                               ? nullptr
                               : textureOf(TextureType::texture2D, 2);
  rcp<TextureView> face = flat != nullptr ? viewOf(flat.get(), 0, 0)
                                          : viewOf(cube.get(), 0, 3);
  rcp<Sampler> pointed = make.makeSampler(SamplerDesc{});
  REQUIRE(pointed != nullptr);
  const BindGroupDesc::TexEntry textures[] = {
      {0, lower.get()},
      {1, upper.get()},
      {2, face.get()}};
  const BindGroupDesc::SampEntry sampler = {3, pointed.get()};
  BindGroupDesc groupDesc;
  groupDesc.layout = layout.get();
  groupDesc.textures = textures;
  groupDesc.textureCount = 3;
  groupDesc.samplers = &sampler;
  groupDesc.samplerCount = 1;
  make.clearLastError();
  rcp<BindGroup> group = make.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << make.lastError());
  REQUIRE(group != nullptr);

  beginOreFrame(window, oreGM, renderContext);
  // A square of one texel value in a layer, or a slice of a volume.
  auto fill = [&](ore::Texture* texture,
                  uint32_t mip,
                  uint32_t zOrLayer,
                  uint32_t origin,
                  uint32_t size,
                  uint8_t from) {
    std::vector<uint8_t> texels;
    for (uint32_t i = 0; i < size * size; ++i)
    {
      texels.insert(
          texels.end(),
          {from,
           static_cast<uint8_t>(from + 10),
           static_cast<uint8_t>(from + 20),
           255});
    }
    TextureDataDesc data{};
    data.data = texels.data();
    data.dataSize = static_cast<uint32_t>(texels.size());
    data.bytesPerRow = size * 4;
    data.rowsPerImage = size;
    data.mipLevel = mip;
    data.x = origin;
    data.y = origin;
    data.width = size;
    data.height = size;
    data.depth = 1;
    if (texture->type() == TextureType::texture3D)
      data.z = zOrLayer;
    else
      data.layer = zOrLayer;
    std::string error;
    INFO("upload: " << error);
    REQUIRE(texture->upload(data, &error));
  };
  // What the draw looks for sits where only a copy can take it from, and
  // what it reads starts as something else.
  constexpr uint8_t kWrong = 200;
  fill(corners.get(), 0, 0, 0, 64, kWrong);
  fill(corners.get(), 0, 0, 2, 2, 10);
  for (uint32_t slice = 0; slice < 4; ++slice)
    fill(volume.get(), 0, slice, 0, 4, kWrong);
  for (uint32_t layer = 0; layer < 3; ++layer)
    fill(stack.get(), 0, layer, 0, 2, kWrong);
  fill(plain.get(), 0, 0, 0, 2, kWrong);
  // A quarter of the first mip for the second, its middle still to patch.
  fill(leveled.get(), 0, 0, 0, 8, kWrong);
  fill(leveled.get(), 0, 0, 0, 4, 40);
  fill(leveled.get(), 0, 0, 1, 2, kWrong);
  fill(leveled.get(), 1, 0, 0, 4, kWrong);
  for (uint32_t f = 0; f < 6; ++f)
    fill(cube.get(), 0, f, 0, 2, kWrong);

  // A pass leaves the third texel value in a target, for a copy after it.
  RenderPassDesc paint = clearInto(paintedView.get());
  paint.colorAttachments[0]
      .clearColor = {70.f / 255.f, 80.f / 255.f, 90.f / 255.f, 1.f};
  auto painting = make.beginRenderPass(paint);
  REQUIRE(painting != nullptr);
  painting->finish();

  auto copy = [&](const TextureCopySide& from,
                  const TextureCopySide& to,
                  const TextureCopySize& size) {
    std::string error;
    const bool copied = make.copyTextureToTexture(from, to, size, &error);
    INFO("copyTextureToTexture: " << error);
    CHECK(copied);
  };
  copy({corners.get(), 0, 2, 2}, {plain.get()}, {2, 2});
  // The copy took what its source held then.
  fill(corners.get(), 0, 0, 2, 2, kWrong);
  copy({leveled.get(), 0}, {leveled.get(), 1}, {4, 4});
  // And what is written over a copy stays.
  fill(leveled.get(), 1, 0, 1, 2, 40);
  // Through a layer of the target that nothing has touched.
  copy({painted.get()}, {painted.get(), 0, 0, 0, 1}, {4, 4});
  copy({painted.get(), 0, 1, 1, 1}, {volume.get(), 0, 2, 2, 3}, {2, 2});
  // Two slices into two layers and back, where only the second holds it.
  copy({volume.get(), 0, 2, 2, 2}, {stack.get()}, {2, 2, 2});
  copy({stack.get()}, {volume.get()}, {2, 2, 2});
  copy({volume.get(), 0, 0, 0, 1}, {stack.get()}, {2, 2});
  copy({stack.get(), 0, 0, 0, 0}, {stack.get(), 0, 0, 0, 2}, {2, 2});
  copy({stack.get(), 0, 0, 0, 1}, {cube.get(), 0, 0, 0, 2}, {2, 2, 2});
  if (flat != nullptr)
    copy({cube.get(), 0, 0, 0, 3}, {flat.get()}, {2, 2});
  if (ctx.features().bc)
  {
    // Two blocks go between a level of whole blocks and one of six texels,
    // whose last block overhangs it, in each direction where the backend
    // can, and between two levels of six texels everywhere.
    TextureDesc blocks{};
    blocks.width = 16;
    blocks.height = 16;
    blocks.format = TextureFormat::bc1unorm;
    rcp<ore::Texture> wide = make.makeTexture(blocks);
    blocks.width = 12;
    blocks.height = 12;
    blocks.numMipmaps = 2;
    rcp<ore::Texture> narrow = make.makeTexture(blocks);
    rcp<ore::Texture> alike = make.makeTexture(blocks);
    REQUIRE(wide != nullptr);
    REQUIRE(narrow != nullptr);
    REQUIRE(alike != nullptr);
    const bool uneven = ctx.features().textureCopyPastLevelEdge;
    CHECK(uneven == (ctx.shaderTarget() != ShaderTarget::glsl));
    const TextureCopySide sides[] = {{wide.get()}, {narrow.get(), 1}};
    for (int from = 0; from < 2; ++from)
    {
      std::string error;
      CHECK(
          make.copyTextureToTexture(
              sides[from],
              sides[1 - from],
              {8, 8},
              &error) == uneven);
      CHECK(
          (error.find("past a mip level's edge") != std::string::npos) ==
          !uneven);
    }
    make.clearLastError();
    copy({narrow.get(), 1}, {alike.get(), 1}, {8, 8});
  }

  auto pass = make.beginRenderPass(clearInto(target.get()));
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kSize, kSize);
  pass->setPipeline(draw.get());
  pass->setBindGroup(0, group.get());
  // No copy touches a texture an open pass uses. One of textures it does
  // not use is recorded ahead of the pass, where a device's own open pass
  // takes none at all.
  std::string refusal;
  CHECK_FALSE(make.copyTextureToTexture(
      {corners.get()},
      {leveled.get()},
      {4, 4},
      &refusal));
  CHECK(refusal.find("while a pass") != std::string::npos);
  CHECK(
      make.copyTextureToTexture({corners.get()}, {painted.get()}, {4, 4}) ==
      recorded);
  // An upload after a copy of its texture goes ahead of the pass with it.
  // An open pass of a device's own takes none, and says so.
  if (recorded)
  {
    fill(corners.get(), 0, 0, 0, 4, kWrong);
  }
  else
  {
    const uint8_t texel[4] = {};
    TextureDataDesc data{};
    data.data = texel;
    data.dataSize = sizeof(texel);
    data.width = 1;
    data.height = 1;
    std::string error;
    CHECK_FALSE(corners->upload(data, &error));
    CHECK(error.find("cannot go inside a pass") != std::string::npos);
  }
  make.clearLastError();
  pass->draw(3);
  pass->finish();
  INFO("frame: " << make.lastError());
  CHECK(make.lastError().empty());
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

  const std::vector<uint8_t> px = readCanvas(window, canvas.get());
  static const char* const kChecks[] = {
      "a corner of one texture copied over another, its source then written "
      "over",
      "one mip of a texture copied to its next",
      "the same, where an upload after the copy patched it",
      "what a pass drew, copied through a volume and an array into a cube"};
  const uint8_t kRight[3] = {0, 255, 0};
  const uint8_t kUnused[3] = {0, 0, 255};
  for (int strip = 0; strip < 16; ++strip)
  {
    const bool isCheck = strip < static_cast<int>(std::size(kChecks));
    INFO(
        "strip " << strip << ": "
                 << (isCheck ? kChecks[strip] : "not a check"));
    expectPixel(px, strip * 2, kSize / 2, isCheck ? kRight : kUnused);
  }
}

void copyTexturesAtOnce(TestingWindow* window) { copyTextures(window, false); }
void copyTexturesRecorded(TestingWindow* window) { copyTextures(window, true); }

// Passes read a texture, with an upload to it between them. Each sees what
// was uploaded before it began or while it was open, also across Ore frames.
void uploadBetweenPasses(TestingWindow* window, bool recorded)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  INFO((recorded ? "recorded" : "at once"));
  constexpr int kPasses = 5;
  rcp<RenderCanvas> canvases[kPasses];
  rcp<TextureView> targets[kPasses];
  for (int i = 0; i < kPasses; ++i)
  {
    canvases[i] = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(canvases[i] != nullptr);
    targets[i] = ctx.wrapCanvasTexture(canvases[i].get());
    REQUIRE(targets[i] != nullptr);
  }

  ore::cmd::DeferredOreContext recorder(&ctx);
  ore::cmd::OreResident replayed;
  Context& make = recorded ? static_cast<Context&>(recorder) : ctx;
  const Shader shader = bakedShaderAt(make, 16);
  rcp<BindGroupLayout> layout;
  rcp<Pipeline> draw = drawPipelineFor(
      make,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_layers"),
      shader.physical("fs_layers"),
      layout);
  rcp<Sampler> pointed = make.makeSampler(SamplerDesc{});
  REQUIRE(pointed != nullptr);
  // The first strip is green where the texture's first texel holds 10.
  auto readerOf = [&](bool drawn, rcp<ore::Texture>& texture) {
    TextureDesc desc{};
    desc.width = 2;
    desc.height = 2;
    desc.format = TextureFormat::rgba8unorm;
    desc.renderTarget = drawn;
    texture = make.makeTexture(desc);
    REQUIRE(texture != nullptr);
    TextureViewDesc viewDesc{};
    viewDesc.texture = texture.get();
    rcp<TextureView> view = make.makeTextureView(viewDesc);
    REQUIRE(view != nullptr);
    return view;
  };
  auto groupOf = [&](TextureView* view) {
    const BindGroupDesc::TexEntry textures[] = {
        {0, view},
        {1, view},
        {2, view}};
    const BindGroupDesc::SampEntry sampler = {3, pointed.get()};
    BindGroupDesc desc;
    desc.layout = layout.get();
    desc.textures = textures;
    desc.textureCount = 3;
    desc.samplers = &sampler;
    desc.samplerCount = 1;
    rcp<BindGroup> group = make.makeBindGroup(desc);
    INFO("makeBindGroup: " << make.lastError());
    REQUIRE(group != nullptr);
    return group;
  };
  rcp<ore::Texture> plain, painted;
  rcp<TextureView> plainView = readerOf(false, plain);
  rcp<TextureView> paintedView = readerOf(true, painted);
  rcp<BindGroup> plainGroup = groupOf(plainView.get());
  rcp<BindGroup> paintedGroup = groupOf(paintedView.get());

  beginOreFrame(window, oreGM, renderContext);
  auto fill = [&](ore::Texture* texture, uint8_t from) {
    uint8_t texels[16];
    for (int i = 0; i < 16; ++i)
      texels[i] = i % 4 == 3 ? 255 : static_cast<uint8_t>(from + 10 * (i % 4));
    TextureDataDesc data{};
    data.data = texels;
    data.dataSize = sizeof(texels);
    data.bytesPerRow = 8;
    data.rowsPerImage = 2;
    data.width = 2;
    data.height = 2;
    data.depth = 1;
    std::string error;
    INFO("upload: " << error);
    REQUIRE(texture->upload(data, &error));
  };
  constexpr uint8_t kRead = 10, kWrong = 200;
  // As a script begins one: recorded, so an upload inside runs ahead of it.
  auto drawInto = [&](int i, BindGroup* group, uint8_t inside = 0) {
    auto pass = ore::cmd::beginRecordedRenderPass(
        make,
        clearInto(targets[i].get()));
    REQUIRE(pass != nullptr);
    if (inside != 0)
      fill(plain.get(), inside);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(draw.get());
    pass->setBindGroup(0, group);
    pass->draw(3);
    pass->finish();
  };
  fill(plain.get(), kRead);
  drawInto(0, plainGroup.get());
  fill(plain.get(), kWrong);
  drawInto(1, plainGroup.get());
  drawInto(2, plainGroup.get(), kRead);
  // An upload after a pass drew into its texture is over what the pass left.
  RenderPassDesc paint = clearInto(paintedView.get());
  paint.colorAttachments[0]
      .clearColor = {200.f / 255.f, 210.f / 255.f, 220.f / 255.f, 1.f};
  auto painting = ore::cmd::beginRecordedRenderPass(make, paint);
  REQUIRE(painting != nullptr);
  painting->finish();
  fill(painted.get(), kRead);
  drawInto(3, paintedGroup.get());
  auto endOreFrame = [&]() {
    INFO("frame: " << make.lastError());
    CHECK(make.lastError().empty());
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
  };
  // One script frame can replay as several Ore frames. An upload at the head
  // of the next leaves the passes of this one what they read.
  endOreFrame();
  oreGM.beginFrame(renderContext);
  fill(plain.get(), kWrong);
  drawInto(4, plainGroup.get());
  endOreFrame();
  ore_gm::invalidateGLStateAfterOre(renderContext);
  window->endFrame();

  static const char* const kChecks[kPasses] = {
      "a pass before a later upload reads the earlier one",
      "a pass after the upload reads it",
      "a pass reads an upload made while it was open",
      "an upload after a pass drew into its texture stays",
      "a pass of the next Ore frame reads the upload at its head"};
  const uint8_t kGreen[3] = {0, 255, 0};
  const uint8_t kRed[3] = {255, 0, 0};
  for (int i = 0; i < kPasses; ++i)
  {
    INFO(kChecks[i]);
    const std::vector<uint8_t> px = readCanvas(window, canvases[i].get());
    expectPixel(px, 0, kSize / 2, i == 1 || i == 4 ? kRed : kGreen);
  }
}

void uploadBetweenPassesAtOnce(TestingWindow* window)
{
  uploadBetweenPasses(window, false);
}
void uploadBetweenPassesRecorded(TestingWindow* window)
{
  uploadBetweenPasses(window, true);
}

// Colours every compressed format here holds to within two of 255.
const uint8_t kSolid[7][3] = {
    {255, 0, 0},
    {0, 255, 0},
    {0, 0, 255},
    {255, 255, 0},
    {0, 255, 255},
    {255, 0, 255},
    {255, 255, 255}};

// One block of `format` whose every texel is `rgb`, opaque.
std::vector<uint8_t> solidBlock(TextureFormat format, const uint8_t (&rgb)[3])
{
  switch (format)
  {
    case TextureFormat::bc1unorm:
    case TextureFormat::bc3unorm:
    {
      // Both end points the one 5:6:5 colour, and every texel the first.
      const uint16_t colour = static_cast<uint16_t>(
          (rgb[0] >> 3) << 11 | (rgb[1] >> 2) << 5 | rgb[2] >> 3);
      const uint8_t low = colour & 0xff, high = colour >> 8;
      std::vector<uint8_t> block;
      if (format == TextureFormat::bc3unorm)
        block = {255, 255, 0, 0, 0, 0, 0, 0};
      block.insert(block.end(), {low, high, low, high, 0, 0, 0, 0});
      return block;
    }
    case TextureFormat::etc2rgb8:
    case TextureFormat::etc2rgba8:
    {
      // Both halves the one 4:4:4 colour, two added to each channel. The
      // alpha before it is 255 with two added.
      std::vector<uint8_t> block;
      if (format == TextureFormat::etc2rgba8)
        block = {255, 0x10, 0x92, 0x49, 0x24, 0x92, 0x49, 0x24};
      block.insert(block.end(), {rgb[0], rgb[1], rgb[2], 0, 0, 0, 0, 0});
      return block;
    }
    default:
      // An ASTC block of one colour, whatever its footprint.
      return {
          0xfc,
          0xfd,
          0xff,
          0xff,
          0xff,
          0xff,
          0xff,
          0xff,
          rgb[0],
          rgb[0],
          rgb[1],
          rgb[1],
          rgb[2],
          rgb[2],
          0xff,
          0xff};
  }
}

// Solid blocks `columns` to a row, the rows `stride` blocks apart and the
// images `rowsPerImage` rows, with bytes that are no block's in between.
std::vector<uint8_t> blockRows(
    TextureFormat format,
    const std::vector<int>& colours,
    uint32_t columns,
    uint32_t stride,
    uint32_t rowsPerImage)
{
  const uint32_t blockBytes = textureFormatBlockBytes(format);
  std::vector<uint8_t> bytes(size_t(stride) * rowsPerImage * blockBytes, 0x5a);
  for (size_t i = 0; i < colours.size(); ++i)
  {
    const std::vector<uint8_t> block = solidBlock(format, kSolid[colours[i]]);
    memcpy(
        bytes.data() + (i / columns * stride + i % columns) * blockBytes,
        block.data(),
        blockBytes);
  }
  return bytes;
}

// ANGLE uploads a compressed cube face through a view of it, which the
// virtual GPU of our CI Macs writes to twice the face asked for.
bool compressedCubeFacesLand()
{
#if defined(ORE_BACKEND_GL)
  if (TestingWindow::backend() == TestingWindow::Backend::angle)
  {
    const auto* renderer = reinterpret_cast<const char*>(
        glGetString(GL_RENDERER));
    return renderer == nullptr || strstr(renderer, "Paravirtual") == nullptr;
  }
#endif
  return true;
}

struct CompressedFormat
{
  TextureFormat format;
  bool present;
  const char* name;
};
std::vector<CompressedFormat> compressedFormats(const Features& has)
{
  return {
      {TextureFormat::bc1unorm, has.bc, "bc1"},
      {TextureFormat::bc3unorm, has.bc, "bc3"},
      {TextureFormat::etc2rgb8, has.etc2, "etc2 rgb8"},
      {TextureFormat::etc2rgba8, has.etc2, "etc2 rgba8"},
      {TextureFormat::astc4x4, has.astc, "astc 4x4"},
      {TextureFormat::astc6x6, has.astc, "astc 6x6"},
      {TextureFormat::astc8x8, has.astc, "astc 8x8"}};
}

// Every compressed format the device has takes blocks in WebGPU's layout:
// packed, with rows and images further apart, into part of a mip, into a mip
// whose last block overhangs it, into a layer and a face, and after a copy.
void uploadCompressed(TestingWindow* window, bool recorded)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  INFO((recorded ? "recorded" : "at once"));
  const Features& has = ctx.features();
  const std::vector<CompressedFormat> kFormats = compressedFormats(has);
  if (!has.bc && !has.etc2 && !has.astc)
  {
    WARN("no compressed formats on this device; skipping");
    return;
  }
  const bool facesLand = compressedCubeFacesLand();
  if (!facesLand)
  {
    WARN("this GPU misplaces compressed cube faces; not reading them");
  }
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);
  for (const auto& kind : kFormats)
  {
    if (!kind.present)
      continue;
    INFO(kind.name);
    const TextureFormat format = kind.format;
    const uint32_t side = textureFormatBlockSide(format);
    const uint32_t blockBytes = textureFormatBlockBytes(format);
    ore::cmd::DeferredOreContext recorder(&ctx);
    ore::cmd::OreResident replayed;
    Context& make = recorded ? static_cast<Context&>(recorder) : ctx;
    const Shader shader = bakedShaderAt(make, 18);
    rcp<BindGroupLayout> layout;
    rcp<Pipeline> draw = drawPipelineFor(
        make,
        shader.moduleFor("vs_cover"),
        shader.physical("vs_cover"),
        shader.moduleFor("fs_texels"),
        shader.physical("fs_texels"),
        layout);

    auto textureOf =
        [&](TextureType type, uint32_t blocks, uint32_t layers, uint32_t mips) {
          TextureDesc desc{};
          desc.width = blocks * side;
          desc.height = blocks * side;
          desc.depthOrArrayLayers = layers;
          desc.format = format;
          desc.type = type;
          desc.numMipmaps = mips;
          rcp<ore::Texture> texture = make.makeTexture(desc);
          INFO("makeTexture: " << make.lastError());
          REQUIRE(texture != nullptr);
          return texture;
        };
    auto viewOf = [&](ore::Texture* texture, TextureViewDimension dimension) {
      TextureViewDesc desc{};
      desc.texture = texture;
      desc.dimension = dimension;
      desc.mipCount = 0;
      desc.layerCount = 0;
      rcp<TextureView> view = make.makeTextureView(desc);
      INFO("makeTextureView: " << make.lastError());
      REQUIRE(view != nullptr);
      return view;
    };
    // Three blocks a side, so the second mip is a block and a half.
    rcp<ore::Texture> flat = textureOf(TextureType::texture2D, 3, 1, 2);
    rcp<ore::Texture> twin = textureOf(TextureType::texture2D, 3, 1, 2);
    rcp<ore::Texture> stacked = textureOf(TextureType::array2D, 2, 2, 1);
    rcp<ore::Texture> boxed = textureOf(TextureType::cube, 1, 6, 1);
    rcp<TextureView> flatView = viewOf(
        flat.get(),
        TextureViewDimension::texture2D);
    rcp<TextureView> stackedView = viewOf(
        stacked.get(),
        TextureViewDimension::array2D);
    rcp<TextureView> boxedView = viewOf(
        boxed.get(),
        TextureViewDimension::cube);
    rcp<Sampler> pointed = make.makeSampler(SamplerDesc{});
    REQUIRE(pointed != nullptr);
    const BindGroupDesc::TexEntry textures[] = {
        {0, flatView.get()},
        {1, stackedView.get()},
        {2, boxedView.get()}};
    const BindGroupDesc::SampEntry sampler = {3, pointed.get()};
    BindGroupDesc groupDesc;
    groupDesc.layout = layout.get();
    groupDesc.textures = textures;
    groupDesc.textureCount = 3;
    groupDesc.samplers = &sampler;
    groupDesc.samplerCount = 1;
    make.clearLastError();
    rcp<BindGroup> group = make.makeBindGroup(groupDesc);
    INFO("makeBindGroup: " << make.lastError());
    REQUIRE(group != nullptr);

    beginOreFrame(window, oreGM, renderContext);
    // `colours` in rows of `columns` blocks at a block of a mip or layer. A
    // zero width or stride leaves that field for the upload to fill.
    struct Placed
    {
      uint32_t mip = 0, layer = 0, x = 0, y = 0;
      bool sized = true;
      uint32_t stride = 0, rowsPerImage = 0;
    };
    auto upload = [&](ore::Texture* texture,
                      const std::vector<int>& colours,
                      uint32_t columns,
                      const Placed& at) {
      const uint32_t rows = static_cast<uint32_t>(colours.size()) / columns;
      const std::vector<uint8_t> bytes = blockRows(
          format,
          colours,
          columns,
          std::max(columns, at.stride),
          std::max(rows, at.rowsPerImage));
      TextureDataDesc data{};
      data.data = bytes.data();
      data.dataSize = static_cast<uint32_t>(bytes.size());
      data.bytesPerRow = at.stride * blockBytes;
      data.rowsPerImage = at.rowsPerImage;
      data.mipLevel = at.mip;
      data.layer = at.layer;
      data.x = at.x * side;
      data.y = at.y * side;
      data.width = at.sized ? columns * side : 0;
      data.height = at.sized ? rows * side : 0;
      std::string error;
      const bool uploaded = texture->upload(data, &error);
      INFO("upload: " << error);
      CHECK(uploaded);
    };
    upload(flat.get(), {0, 1, 2, 3, 4, 5, 6, 0, 1}, 3, {0, 0, 0, 0, false});
    // Over four of them, a third block's bytes after each row and a third
    // row's after the image.
    upload(flat.get(), {2, 6, 5, 3}, 2, {0, 0, 1, 1, true, 3, 3});
    upload(flat.get(), {1, 2, 4, 5}, 2, {1, 0, 0, 0, false});
    // The block that overhangs the mip on both sides, named whole.
    upload(flat.get(), {6}, 1, {1, 0, 1, 1});
    if (ctx.features().textureCopy)
    {
      // Metal and WebGPU queue an upload behind a copy of its texture.
      std::string error;
      const bool copied = make.copyTextureToTexture(
          {flat.get(), 1},
          {twin.get(), 1},
          {2 * side, 2 * side},
          &error);
      INFO("copyTextureToTexture: " << error);
      CHECK(copied);
    }
    // The whole mip again, its rows and images further apart.
    upload(flat.get(), {0, 3, 5, 2}, 2, {1, 0, 0, 0, true, 3, 3});
    upload(stacked.get(), {6, 6, 6, 6}, 2, {0, 0, 0, 0, false});
    upload(stacked.get(), {1, 2, 3, 4}, 2, {0, 1, 0, 0, true, 2, 2});
    // A column of the second layer, a block's bytes after each of its rows.
    upload(stacked.get(), {5, 0}, 1, {0, 1, 1, 0, true, 2, 2});
    for (uint32_t face = 0; face < 6; ++face)
      upload(boxed.get(), {static_cast<int>(face)}, 1, {0, face});

    auto pass = make.beginRenderPass(clearInto(target.get()));
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(draw.get());
    pass->setBindGroup(0, group.get());
    pass->draw(3);
    pass->finish();
    INFO("frame: " << make.lastError());
    CHECK(make.lastError().empty());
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
    // GL shares its state with the renderer that draws the canvas next.
    ore_gm::invalidateGLStateAfterOre(renderContext);
    window->endFrame();

    const std::vector<uint8_t> px = readCanvas(window, canvas.get());
    // The draw shows every other texel, 16 pixels to a cell, and the window's
    // rows come bottom first.
    auto expectTexel = [&](int cellX, int cellY, int x, int y, int colour) {
      expectPixel(
          px,
          cellX * 16 + x / 2,
          kSize - 1 - (cellY * 16 + y / 2),
          kSolid[colour]);
    };
    // The first and last texel shown of each block, `texels` to a side.
    auto expectBlocks = [&](const char* what,
                            int cellX,
                            int cellY,
                            int texels,
                            const std::vector<int>& colours,
                            int columns) {
      for (int i = 0; i < static_cast<int>(colours.size()); ++i)
      {
        const int column = i % columns, row = i / columns;
        INFO(what << ", block " << column << "," << row);
        const int left = column * side, top = row * side;
        const int right = std::min<int>(left + side, texels) - 1;
        const int bottom = std::min<int>(top + side, texels) - 1;
        expectTexel(cellX, cellY, left, top, colours[i]);
        expectTexel(cellX, cellY, right, bottom, colours[i]);
      }
    };
    expectBlocks("mip 0", 0, 0, 3 * side, {0, 1, 2, 3, 2, 6, 6, 5, 3}, 3);
    expectBlocks("mip 1", 1, 0, 3 * side / 2, {0, 3, 5, 2}, 2);
    expectBlocks("layer 1", 0, 1, 2 * side, {1, 5, 3, 0}, 2);
    for (int face = 0; facesLand && face < 6; ++face)
    {
      INFO("face " << face);
      expectTexel(1, 1, face * 4, 16, face);
    }
  }
}

void uploadCompressedAtOnce(TestingWindow* window)
{
  uploadCompressed(window, false);
}
void uploadCompressedRecorded(TestingWindow* window)
{
  uploadCompressed(window, true);
}

#if defined(ORE_BACKEND_WGPU)
// A format whose feature the device lacks makes no texture and says why,
// where a browser would throw.
void refuseLackedCompression(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  for (const CompressedFormat& kind : compressedFormats(ctx.features()))
  {
    if (kind.present)
      continue;
    INFO(kind.name);
    TextureDesc desc{};
    desc.format = kind.format;
    desc.width = 4 * textureFormatBlockSide(kind.format);
    desc.height = desc.width;
    CHECK(ctx.makeTexture(desc) == nullptr);
    CHECK(ctx.lastError().find("feature") != std::string::npos);
  }
}
#endif

// Each slice of the volume the tests below show is one color.
void sliceColor(uint32_t slice, uint8_t rgb[3])
{
  rgb[0] = static_cast<uint8_t>(slice * 80);
  rgb[1] = static_cast<uint8_t>(255 - slice * 80);
  rgb[2] = 40;
}

// A pass over `slices` of a 3D view, each cleared to the color of the slice
// `colorsFrom` further on, or loaded.
RenderPassDesc slicePass(
    TextureView* view,
    std::initializer_list<uint32_t> slices,
    LoadOp loadOp,
    uint32_t colorsFrom = 0)
{
  RenderPassDesc desc{};
  desc.colorCount = 0;
  for (uint32_t slice : slices)
  {
    uint8_t rgb[3];
    sliceColor(slice + colorsFrom, rgb);
    ColorAttachment& color = desc.colorAttachments[desc.colorCount++];
    color.view = view;
    color.depthSlice = slice;
    color.loadOp = loadOp;
    color.storeOp = StoreOp::store;
    color.clearColor = {rgb[0] / 255.f, rgb[1] / 255.f, rgb[2] / 255.f, 1.f};
  }
  return desc;
}

void runEmptyPass(Context& ctx, const RenderPassDesc& desc)
{
  ctx.clearLastError();
  auto pass = ctx.beginRenderPass(desc);
  INFO("beginRenderPass: " << ctx.lastError());
  REQUIRE(pass != nullptr);
  pass->finish();
}

// The draw of vs_layered into a slice, a flat color target and a depth one.
rcp<Pipeline> layeredPipeline(Context& ctx, const Shader& shader)
{
  const std::string vertex = shader.physical("vs_layered");
  const std::string fragment = shader.physical("fs_layered");
  PipelineDesc desc{};
  desc.vertexModule = shader.moduleFor("vs_layered");
  desc.fragmentModule = shader.moduleFor("fs_layered");
  desc.vertexEntryPoint = vertex.c_str();
  desc.fragmentEntryPoint = fragment.c_str();
  desc.colorTargets[0].format = TextureFormat::rgba8unorm;
  desc.colorTargets[1].format = TextureFormat::rgba8unorm;
  desc.colorCount = 2;
  desc.depthStencil.format = TextureFormat::depth32float;
  desc.depthStencil.depthCompare = CompareFunction::less;
  desc.depthStencil.depthWriteEnabled = true;
  std::string error;
  rcp<Pipeline> pipeline = ctx.makePipeline(desc, &error);
  INFO("makePipeline: " << error);
  REQUIRE(pipeline != nullptr);
  return pipeline;
}

// Runs that draw over `desc`'s slice beside `flat` and `depth`, which is
// cleared to `depthClear`.
void drawLayered(
    Context& ctx,
    Pipeline* layered,
    RenderPassDesc desc,
    TextureView* flat,
    TextureView* depth,
    float depthClear)
{
  desc.colorAttachments[desc.colorCount++].view = flat;
  desc.depthStencil.view = depth;
  desc.depthStencil.depthClearValue = depthClear;
  ctx.clearLastError();
  auto pass = ctx.beginRenderPass(desc);
  INFO("beginRenderPass: " << ctx.lastError());
  REQUIRE(pass != nullptr);
  pass->setPipeline(layered);
  pass->draw(6);
  pass->finish();
}

// A draw samples and loads each slice of a 3D texture, and asks its size.
// It needs no compute, so it runs on GL too. The slices are uploaded, or
// rendered one at a time into the second level of a volume twice the size.
void showVolume(TestingWindow* window, bool rendered)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  REQUIRE(ctx.features().texture3D);
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  constexpr uint32_t kWide = 2;
  constexpr uint32_t kDeep = 4;
  const uint32_t level = rendered ? 1 : 0;
  TextureDesc textureDesc{};
  textureDesc.width = kWide << level;
  textureDesc.height = kWide << level;
  textureDesc.depthOrArrayLayers = kDeep << level;
  textureDesc.format = TextureFormat::rgba8unorm;
  textureDesc.type = TextureType::texture3D;
  textureDesc.renderTarget = rendered;
  textureDesc.numMipmaps = level + 1;
  textureDesc.sampleCount = 1;
  rcp<Sampler> pointed = ctx.makeSampler(SamplerDesc{});
  REQUIRE(pointed != nullptr);
  const Shader shader = bakedShaderAt(ctx, 12);
  rcp<ore::Texture> flatTexture, depthTexture;
  rcp<TextureView> flat, depth;
  rcp<Pipeline> layered;
  if (rendered)
  {
    flat = makeTargetView(ctx, TextureFormat::rgba8unorm, kWide, flatTexture);
    depth = makeTargetView(
        ctx,
        TextureFormat::depth32float,
        kWide,
        depthTexture);
    layered = layeredPipeline(ctx, shader);
  }

  rcp<BindGroupLayout> layout;
  rcp<Pipeline> draw = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_volume"),
      shader.physical("fs_volume"),
      layout);

  struct Volume
  {
    rcp<ore::Texture> texture;
    rcp<TextureView> top, view;
    rcp<BindGroup> group;
  };
  auto makeVolume = [&] {
    Volume volume;
    volume.texture = ctx.makeTexture(textureDesc);
    INFO("makeTexture: " << ctx.lastError());
    REQUIRE(volume.texture != nullptr);
    TextureViewDesc viewDesc{};
    viewDesc.texture = volume.texture.get();
    viewDesc.dimension = TextureViewDimension::texture3D;
    viewDesc.mipCount = 1;
    viewDesc.layerCount = 1;
    volume.top = ctx.makeTextureView(viewDesc);
    viewDesc.baseMipLevel = level;
    volume.view = ctx.makeTextureView(viewDesc);
    REQUIRE(volume.top != nullptr);
    REQUIRE(volume.view != nullptr);
    const BindGroupDesc::TexEntry sampled = {0, volume.view.get()};
    const BindGroupDesc::SampEntry sampler = {1, pointed.get()};
    BindGroupDesc groupDesc;
    groupDesc.layout = layout.get();
    groupDesc.textures = &sampled;
    groupDesc.textureCount = 1;
    groupDesc.samplers = &sampler;
    groupDesc.samplerCount = 1;
    ctx.clearLastError();
    volume.group = ctx.makeBindGroup(groupDesc);
    INFO("makeBindGroup: " << ctx.lastError());
    REQUIRE(volume.group != nullptr);
    return volume;
  };
  // Draws the volume's strips, ends the frame and reads them back.
  auto showStrips = [&](const Volume& volume) {
    auto pass = ctx.beginRenderPass(clearInto(target.get()));
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(draw.get());
    pass->setBindGroup(0, volume.group.get());
    pass->draw(3);
    pass->finish();
    INFO("frame: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    oreGM.endFrame(renderContext);
    // GL shares its state with the renderer that draws the canvas next.
    ore_gm::invalidateGLStateAfterOre(renderContext);
    window->endFrame();
    return readCanvas(window, canvas.get());
  };
  auto expectSlice = [](const std::vector<uint8_t>& px,
                        uint32_t slice,
                        const uint8_t(&rgb)[3]) {
    INFO("slice " << slice << ", sampled then loaded");
    for (int y : {kSize / 4, kSize * 3 / 4})
      expectPixel(px, slice * 4 + 1, y, rgb);
  };
  const Volume volume = makeVolume();
  ore::Texture* texture = volume.texture.get();
  TextureView* top = volume.top.get();
  TextureView* view = volume.view.get();

  std::vector<uint8_t> texels(kWide * kWide * kDeep * 4);
  for (uint32_t texel = 0; texel < kWide * kWide * kDeep; ++texel)
  {
    sliceColor(texel / (kWide * kWide), &texels[texel * 4]);
    texels[texel * 4 + 3] = 255;
  }

  beginOreFrame(window, oreGM, renderContext);
  if (rendered && !ctx.features().depthSlice)
  {
    // The backend refuses for itself, past the script guard.
    ctx.clearLastError();
    CHECK(ctx.beginRenderPass(slicePass(view, {0}, LoadOp::clear)) == nullptr);
    CHECK(
        ctx.lastError().find("cannot render into a slice") !=
        std::string::npos);
    oreGM.endFrame(renderContext);
    window->endFrame();
    return;
  }
  // Two slices at once, then one at a time, each from where it goes in z.
  constexpr uint32_t kSliceBytes = kWide * kWide * 4;
  static constexpr uint32_t kParts[][2] = {{0, 2}, {2, 1}, {3, 1}};
  for (const auto& part : kParts)
  {
    if (rendered)
      break;
    TextureDataDesc data{};
    data.data = texels.data() + part[0] * kSliceBytes;
    data.dataSize = part[1] * kSliceBytes;
    data.z = part[0];
    data.width = kWide;
    data.height = kWide;
    data.depth = part[1];
    data.bytesPerRow = kWide * 4;
    data.rowsPerImage = kWide;
    texture->upload(data);
  }
  if (rendered)
  {
    // Two slices in one pass, then one at a time, none disturbing the rest:
    // not a later clear, a load, or the level above in other colors.
    runEmptyPass(ctx, slicePass(view, {0, 2}, LoadOp::clear));
    // A slice beside a flat color target and a depth one. Slice 3 is cleared
    // to another color and takes the near triangle alone.
    drawLayered(
        ctx,
        layered.get(),
        slicePass(view, {3}, LoadOp::clear, kDeep),
        flat.get(),
        depth.get(),
        0.5f);
    // Slice 2 is loaded and stays, since no triangle is nearer than zero.
    drawLayered(
        ctx,
        layered.get(),
        slicePass(view, {2}, LoadOp::load),
        flat.get(),
        depth.get(),
        0.f);
    runEmptyPass(ctx, slicePass(view, {1}, LoadOp::clear));
    runEmptyPass(ctx, slicePass(view, {0}, LoadOp::load));
    runEmptyPass(ctx, slicePass(top, {2, 6}, LoadOp::clear, kDeep));
  }
  std::vector<uint8_t> px = showStrips(volume);
  for (uint32_t slice = 0; slice < kDeep; ++slice)
  {
    uint8_t rgb[3];
    sliceColor(slice, rgb);
    expectSlice(px, slice, rgb);
  }
  INFO("the size the shader was told");
  const uint8_t kRight[3] = {0, 255, 0};
  expectPixel(px, kSize - 2, kSize / 2, kRight);
  if (!rendered)
    return;

  // A volume made in the frame of its first pass: a slice no pass clears holds
  // zeros, loaded first or after the clear, and the cleared one is kept.
  beginOreFrame(window, oreGM, renderContext);
  const Volume fresh = makeVolume();
  runEmptyPass(ctx, slicePass(fresh.view.get(), {2}, LoadOp::load));
  runEmptyPass(ctx, slicePass(fresh.view.get(), {1}, LoadOp::clear));
  runEmptyPass(ctx, slicePass(fresh.view.get(), {0}, LoadOp::load));
  px = showStrips(fresh);
  for (uint32_t slice = 0; slice < kDeep; ++slice)
  {
    uint8_t rgb[3] = {};
    if (slice == 1)
      sliceColor(slice, rgb);
    expectSlice(px, slice, rgb);
  }
}

void sampleVolume(TestingWindow* window) { showVolume(window, false); }
void renderVolumeSlices(TestingWindow* window) { showVolume(window, true); }

// Two targets of one pipeline blend and mask unlike each other, where the
// device has perTargetBlend and perTargetWriteMask. It needs no compute, so
// it runs on GL too.
void blendAndMaskEachTarget(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (!ctx.features().perTargetBlend || !ctx.features().perTargetWriteMask)
  {
    WARN("the device blends and masks every target alike; skipping");
    return;
  }
  // Each pipeline's second target, then its first.
  constexpr int kTargets = 4;
  rcp<RenderCanvas> canvases[kTargets];
  rcp<TextureView> targets[kTargets];
  for (int i = 0; i < kTargets; ++i)
  {
    canvases[i] = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(canvases[i] != nullptr);
    targets[i] = ctx.wrapCanvasTexture(canvases[i].get());
    REQUIRE(targets[i] != nullptr);
  }

  const Shader shader = bakedShaderAt(ctx, 12);
  const std::string vertex = shader.physical("vs_layered");
  const std::string fragment = shader.physical("fs_layered");
  PipelineDesc desc{};
  desc.vertexModule = shader.moduleFor("vs_layered");
  desc.fragmentModule = shader.moduleFor("fs_layered");
  desc.vertexEntryPoint = vertex.c_str();
  desc.fragmentEntryPoint = fragment.c_str();
  desc.colorTargets[0].format = targets[0]->texture()->format();
  desc.colorTargets[1].format = desc.colorTargets[0].format;
  desc.colorCount = 2;
  PipelineDesc added = desc;
  added.colorTargets[1].blendEnabled = true;
  added.colorTargets[1].blend.dstColor = BlendFactor::one;
  added.colorTargets[1].blend.dstAlpha = BlendFactor::one;
  PipelineDesc masked = desc;
  masked.colorTargets[0].writeMask = ColorWriteMask::red;

  beginOreFrame(window, oreGM, renderContext);
  int target = 0;
  for (const PipelineDesc& each : {added, masked})
  {
    std::string error;
    rcp<Pipeline> pipeline = ctx.makePipeline(each, &error);
    INFO("makePipeline: " << error);
    REQUIRE(pipeline != nullptr);
    RenderPassDesc into = clearInto(targets[target + 1].get());
    into.colorAttachments[1] = into.colorAttachments[0];
    into.colorAttachments[0].view = targets[target].get();
    for (uint32_t i = 0; i < 2; ++i)
      into.colorAttachments[i]
          .clearColor = {10 / 255.f, 100 / 255.f, 50 / 255.f, 1.f};
    into.colorCount = 2;
    ctx.clearLastError();
    auto pass = ctx.beginRenderPass(into);
    INFO("beginRenderPass: " << ctx.lastError());
    REQUIRE(pass != nullptr);
    pass->setPipeline(pipeline.get());
    // GL zeroes it at once, which must leave each target its mask.
    TextureDesc several{};
    several.width = 4;
    several.height = 4;
    several.format = TextureFormat::rgba8unorm;
    several.renderTarget = true;
    several.sampleCount = 4;
    REQUIRE(ctx.makeTexture(several) != nullptr);
    pass->draw(3);
    pass->finish();
    target += 2;
  }
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  ore_gm::invalidateGLStateAfterOre(renderContext);
  window->endFrame();

  // The shader writes 240, 15, 40 over a clear to 10, 100, 50.
  static const char* const kChecks[kTargets] = {
      "a target beside a blended one does not blend",
      "a target blends beside one that does not",
      "a target takes a write mask of its own",
      "a target beside a masked one is written whole"};
  const uint8_t kExpected[kTargets][3] =
      {{240, 15, 40}, {250, 115, 90}, {240, 100, 50}, {240, 15, 40}};
  for (int i = 0; i < kTargets; ++i)
  {
    INFO(kChecks[i]);
    const std::vector<uint8_t> px = readCanvas(window, canvases[i].get());
    expectPixel(px, kSize / 2, kSize / 2, kExpected[i]);
  }
}

// A triangle past the far plane lands only where a pipeline leaves depth
// unclipped, and a 32 bit float texture read between two texels gives their
// mean. Each where the device has the feature, and is refused where not. It
// needs no compute, so it runs on GL too.
void clampDepthAndFilterFloats(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  const Shader shader = bakedShaderAt(ctx, 17);
  const std::string beyondVertex = shader.physical("vs_beyond");
  const std::string green = shader.physical("fs_green");
  auto beyond = [&](bool unclipped, std::string* error) {
    PipelineDesc desc{};
    desc.vertexModule = shader.moduleFor("vs_beyond");
    desc.fragmentModule = shader.moduleFor("fs_green");
    desc.vertexEntryPoint = beyondVertex.c_str();
    desc.fragmentEntryPoint = green.c_str();
    desc.colorTargets[0].format = TextureFormat::rgba8unorm;
    desc.colorCount = 1;
    desc.unclippedDepth = unclipped;
    return ctx.makePipeline(desc, error);
  };
  const bool clamps = ctx.features().depthClipControl;
  std::string error;
  rcp<Pipeline> clipped = beyond(false, &error);
  INFO("clipped: " << error);
  REQUIRE(clipped != nullptr);
  rcp<Pipeline> unclipped = beyond(true, &error);
  INFO("unclipped: " << error);
  CHECK((unclipped != nullptr) == clamps);
  CHECK((error.find("depthClipControl") != std::string::npos) == !clamps);

  TextureDesc textureDesc{};
  textureDesc.width = 2;
  textureDesc.height = 1;
  textureDesc.format = TextureFormat::r32float;
  textureDesc.type = TextureType::texture2D;
  textureDesc.numMipmaps = 1;
  textureDesc.sampleCount = 1;
  rcp<ore::Texture> ramp = ctx.makeTexture(textureDesc);
  INFO("makeTexture: " << ctx.lastError());
  REQUIRE(ramp != nullptr);
  TextureViewDesc viewDesc{};
  viewDesc.texture = ramp.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.mipCount = 1;
  viewDesc.layerCount = 1;
  rcp<TextureView> view = ctx.makeTextureView(viewDesc);
  REQUIRE(view != nullptr);
  SamplerDesc samplerDesc{};
  samplerDesc.minFilter = Filter::linear;
  samplerDesc.magFilter = Filter::linear;
  rcp<Sampler> blended = ctx.makeSampler(samplerDesc);
  REQUIRE(blended != nullptr);

  rcp<BindGroupLayout> layout;
  rcp<Pipeline> filtered = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_filtered"),
      shader.physical("fs_filtered"),
      layout);
  const BindGroupDesc::TexEntry texture = {0, view.get()};
  const BindGroupDesc::SampEntry sampler = {1, blended.get()};
  BindGroupDesc groupDesc;
  groupDesc.layout = layout.get();
  groupDesc.textures = &texture;
  groupDesc.textureCount = 1;
  groupDesc.samplers = &sampler;
  groupDesc.samplerCount = 1;
  // The shared rule as a device without the feature applies it.
  std::string refusal;
  CHECK(!validateBindGroupDesc(groupDesc, &refusal));
  INFO("refusal: " << refusal);
  CHECK(refusal.find("float32Filterable") != std::string::npos);
  const bool filters = ctx.features().float32Filterable;
  ctx.clearLastError();
  rcp<BindGroup> group = ctx.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  CHECK((group != nullptr) == filters);
  CHECK(
      (ctx.lastError().find("float32Filterable") != std::string::npos) ==
      !filters);

  beginOreFrame(window, oreGM, renderContext);
  const float texels[2] = {0.f, 1.f};
  TextureDataDesc data{};
  data.data = texels;
  data.dataSize = sizeof(texels);
  data.width = 2;
  data.height = 1;
  data.bytesPerRow = sizeof(texels);
  data.rowsPerImage = 1;
  ramp->upload(data);
  ctx.clearLastError();
  auto pass = ctx.beginRenderPass(clearInto(target.get()));
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kSize, kSize);
  constexpr uint32_t kStrip = kSize / 4;
  if (unclipped != nullptr)
  {
    pass->setScissorRect(0, 0, kStrip, kSize);
    pass->setPipeline(unclipped.get());
    pass->draw(3);
  }
  // After the unclipped one in the same pass, where a clamp left on shows.
  pass->setScissorRect(kStrip, 0, kStrip, kSize);
  pass->setPipeline(clipped.get());
  pass->draw(3);
  if (group != nullptr)
  {
    pass->setScissorRect(kStrip * 2, 0, kStrip, kSize);
    pass->setPipeline(filtered.get());
    pass->setBindGroup(0, group.get());
    pass->draw(3);
  }
  pass->finish();
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  // GL shares its state with the renderer that draws the canvas next.
  ore_gm::invalidateGLStateAfterOre(renderContext);
  window->endFrame();

  const std::vector<uint8_t> px = readCanvas(window, canvas.get());
  const uint8_t kDrawn[3] = {0, 255, 0};
  const uint8_t kCleared[3] = {0, 0, 0};
  INFO("past the far plane, unclipped");
  expectPixel(px, kStrip / 2, kSize / 2, clamps ? kDrawn : kCleared);
  INFO("past the far plane, clipped");
  expectPixel(px, kStrip + kStrip / 2, kSize / 2, kCleared);
  INFO("the mean of two 32 bit float texels");
  expectPixel(
      px,
      kStrip * 2 + kStrip / 2,
      kSize / 2,
      filters ? kDrawn : kCleared);
}

// A draw is kept only where uploaded depth16unorm is farther than it. The
// second round uploads to a texture no pass can attach and copies it across.
void drawAgainstUploadedDepth(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();

  const Shader shader = bakedShaderAt(ctx, 17);
  const std::string cover = shader.physical("vs_cover");
  const std::string green = shader.physical("fs_green");
  PipelineDesc pipelineDesc{};
  pipelineDesc.vertexModule = shader.moduleFor("vs_cover");
  pipelineDesc.fragmentModule = shader.moduleFor("fs_green");
  pipelineDesc.vertexEntryPoint = cover.c_str();
  pipelineDesc.fragmentEntryPoint = green.c_str();
  pipelineDesc.colorTargets[0].format = TextureFormat::rgba8unorm;
  pipelineDesc.colorCount = 1;
  pipelineDesc.depthStencil.format = TextureFormat::depth16unorm;
  pipelineDesc.depthStencil.depthCompare = CompareFunction::less;
  std::string error;
  rcp<Pipeline> nearer = ctx.makePipeline(pipelineDesc, &error);
  INFO("makePipeline: " << error);
  REQUIRE(nearer != nullptr);

  // The far plane above the diagonal and the near plane on and below it, so
  // rows out of order or out of step show.
  std::vector<uint16_t> planes(kSize * kSize);
  for (uint32_t i = 0; i < kSize * kSize; ++i)
    planes[i] = i % kSize > i / kSize ? 0xffff : 0;
  TextureDataDesc data{};
  data.data = planes.data();
  data.dataSize = static_cast<uint32_t>(planes.size() * 2);
  data.bytesPerRow = kSize * 2;
  data.rowsPerImage = kSize;
  data.width = kSize;
  data.height = kSize;
  data.depth = 1;

  for (const bool copied : {false, true})
  {
    if (copied && !ctx.features().textureCopy)
      break;
    INFO("copied " << copied);
    rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(canvas != nullptr);
    rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
    REQUIRE(target != nullptr);
    TextureDesc desc{};
    desc.width = kSize;
    desc.height = kSize;
    desc.format = TextureFormat::depth16unorm;
    rcp<ore::Texture> staged = ctx.makeTexture(desc);
    desc.renderTarget = true;
    rcp<ore::Texture> depth = ctx.makeTexture(desc);
    INFO("makeTexture: " << ctx.lastError());
    REQUIRE(staged != nullptr);
    REQUIRE(depth != nullptr);
    TextureViewDesc viewDesc{};
    viewDesc.texture = depth.get();
    rcp<TextureView> depthView = ctx.makeTextureView(viewDesc);
    REQUIRE(depthView != nullptr);

    beginOreFrame(window, oreGM, renderContext);
    ctx.clearLastError();
    const bool uploaded = (copied ? staged : depth)->upload(data, &error);
    INFO("upload: " << error);
    REQUIRE(uploaded);
    if (copied)
    {
      const bool made = ctx.copyTextureToTexture(
          {staged.get()},
          {depth.get()},
          {kSize, kSize, 1},
          &error);
      INFO("copyTextureToTexture: " << error);
      REQUIRE(made);
    }
    RenderPassDesc passDesc = clearInto(target.get());
    passDesc.depthStencil.view = depthView.get();
    passDesc.depthStencil.depthLoadOp = LoadOp::load;
    auto pass = ctx.beginRenderPass(passDesc);
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(nearer.get());
    pass->draw(3);
    pass->finish();
    INFO("frame: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    oreGM.endFrame(renderContext);
    // GL shares its state with the renderer that draws the canvas next.
    ore_gm::invalidateGLStateAfterOre(renderContext);
    window->endFrame();

    const std::vector<uint8_t> px = readCanvas(window, canvas.get());
    const uint8_t kDrawn[3] = {0, 255, 0};
    const uint8_t kCleared[3] = {0, 0, 0};
    // The window's rows come bottom first.
    const int mid = kSize / 2;
    const int last = kSize - 1;
    expectPixel(px, mid + 1, last - mid, kDrawn);
    expectPixel(px, mid, last - mid, kCleared);
    expectPixel(px, mid + 4, last - 4, kDrawn);
    expectPixel(px, 8, last - (mid + 8), kCleared);
  }
}

// A pass loads or clears stencil by its own op, whatever depth's is, and a
// new target's stencil is zero to a pass that does not clear it.
void loadStencilByItsOwnOp(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();

  const Shader shader = bakedShaderAt(ctx, 17);
  const std::string cover = shader.physical("vs_cover");
  const std::string green = shader.physical("fs_green");
  PipelineDesc pipelineDesc{};
  pipelineDesc.vertexModule = shader.moduleFor("vs_cover");
  pipelineDesc.fragmentModule = shader.moduleFor("fs_green");
  pipelineDesc.vertexEntryPoint = cover.c_str();
  pipelineDesc.fragmentEntryPoint = green.c_str();
  pipelineDesc.colorTargets[0].format = TextureFormat::rgba8unorm;
  pipelineDesc.colorCount = 1;
  pipelineDesc.depthStencil.format = TextureFormat::depth24plusStencil8;
  pipelineDesc.stencilFront.compare = CompareFunction::equal;
  pipelineDesc.stencilBack.compare = CompareFunction::equal;
  std::string error;
  rcp<Pipeline> whereEqual = ctx.makePipeline(pipelineDesc, &error);
  INFO("makePipeline: " << error);
  REQUIRE(whereEqual != nullptr);

  struct Round
  {
    bool stored;
    LoadOp depth;
    LoadOp stencil;
    uint32_t holds;
  };
  const uint32_t kStored = 5, kCleared = 2;
  const Round rounds[] = {
      {true, LoadOp::load, LoadOp::clear, kCleared},
      {true, LoadOp::clear, LoadOp::load, kStored},
      {false, LoadOp::dontCare, LoadOp::load, 0},
  };
  for (const Round& round : rounds)
  {
    INFO(
        "stored " << round.stored << " depth " << static_cast<int>(round.depth)
                  << " stencil " << static_cast<int>(round.stencil));
    rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(canvas != nullptr);
    rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
    REQUIRE(target != nullptr);
    TextureDesc desc{};
    desc.width = kSize;
    desc.height = kSize;
    desc.format = TextureFormat::depth24plusStencil8;
    desc.renderTarget = true;
    rcp<ore::Texture> stencil = ctx.makeTexture(desc);
    INFO("makeTexture: " << ctx.lastError());
    REQUIRE(stencil != nullptr);
    TextureViewDesc viewDesc{};
    viewDesc.texture = stencil.get();
    rcp<TextureView> stencilView = ctx.makeTextureView(viewDesc);
    REQUIRE(stencilView != nullptr);

    beginOreFrame(window, oreGM, renderContext);
    ctx.clearLastError();
    RenderPassDesc passDesc = clearInto(target.get());
    passDesc.depthStencil.view = stencilView.get();
    passDesc.depthStencil.stencilStoreOp = StoreOp::store;
    if (round.stored)
    {
      passDesc.depthStencil.stencilClearValue = kStored;
      auto first = ctx.beginRenderPass(passDesc);
      REQUIRE(first != nullptr);
      first->finish();
    }
    passDesc.depthStencil.depthLoadOp = round.depth;
    passDesc.depthStencil.stencilLoadOp = round.stencil;
    passDesc.depthStencil.stencilClearValue = kCleared;
    auto pass = ctx.beginRenderPass(passDesc);
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(whereEqual.get());
    pass->setStencilReference(round.holds);
    pass->draw(3);
    pass->finish();
    INFO("frame: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    oreGM.endFrame(renderContext);
    // GL shares its state with the renderer that draws the canvas next.
    ore_gm::invalidateGLStateAfterOre(renderContext);
    window->endFrame();

    const std::vector<uint8_t> px = readCanvas(window, canvas.get());
    const uint8_t kDrawn[3] = {0, 255, 0};
    expectPixel(px, kSize / 2, kSize / 2, kDrawn);
  }
}

// A pass tests depth against the one layer or face its view picks, and that
// layer keeps what the pass left when another has been attached since. A
// copy out of each by its index then says which layer it was. It needs no
// compute, so it runs on GL too.
void drawAgainstDepthLayers(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  const Shader shader = bakedShaderAt(ctx, 17);
  const std::string cover = shader.physical("vs_cover");
  const std::string green = shader.physical("fs_green");
  PipelineDesc pipelineDesc{};
  pipelineDesc.vertexModule = shader.moduleFor("vs_cover");
  pipelineDesc.fragmentModule = shader.moduleFor("fs_green");
  pipelineDesc.vertexEntryPoint = cover.c_str();
  pipelineDesc.fragmentEntryPoint = green.c_str();
  pipelineDesc.colorTargets[0].format = TextureFormat::rgba8unorm;
  pipelineDesc.colorCount = 1;
  pipelineDesc.depthStencil.format = TextureFormat::depth32float;
  pipelineDesc.depthStencil.depthCompare = CompareFunction::less;
  std::string error;
  rcp<Pipeline> nearer = ctx.makePipeline(pipelineDesc, &error);
  INFO("makePipeline: " << error);
  REQUIRE(nearer != nullptr);

  auto depthOf = [&](TextureType type, uint32_t layers) {
    TextureDesc desc{};
    desc.width = kSize;
    desc.height = kSize;
    desc.depthOrArrayLayers = layers;
    desc.format = TextureFormat::depth32float;
    desc.type = type;
    desc.renderTarget = true;
    ctx.clearLastError();
    rcp<ore::Texture> texture = ctx.makeTexture(desc);
    INFO("makeTexture: " << ctx.lastError());
    REQUIRE(texture != nullptr);
    return texture;
  };
  auto viewOf = [&](ore::Texture* texture, uint32_t layer) {
    TextureViewDesc desc{};
    desc.texture = texture;
    desc.baseLayer = layer;
    rcp<TextureView> view = ctx.makeTextureView(desc);
    INFO("makeTextureView: " << ctx.lastError());
    REQUIRE(view != nullptr);
    return view;
  };
  // Two layers or faces of each kind, the first not layer zero for the cube.
  struct Kind
  {
    TextureType type;
    uint32_t layers;
    uint32_t first;
  };
  const Kind kinds[] = {
      {TextureType::array2D, 2, 0},
      {TextureType::cube, 6, 2}};
  const bool copies = ctx.features().textureCopy;
  rcp<ore::Texture> textures[std::size(kinds)];
  rcp<TextureView> views[std::size(kinds)][2];
  rcp<ore::Texture> copied[std::size(kinds)][2];
  rcp<TextureView> copiedViews[std::size(kinds)][2];
  for (size_t kind = 0; kind < std::size(kinds); ++kind)
  {
    textures[kind] = depthOf(kinds[kind].type, kinds[kind].layers);
    for (uint32_t layer = 0; layer < 2; ++layer)
    {
      views[kind][layer] = viewOf(
          textures[kind].get(),
          kinds[kind].first + layer);
      copied[kind][layer] = depthOf(TextureType::texture2D, 1);
      copiedViews[kind][layer] = viewOf(copied[kind][layer].get(), 0);
    }
  }

  // Each kind takes five strips. Its second layer cleared to the near plane,
  // where nothing is nearer. Its first, left at the far plane by the pass
  // before. Its second again, loaded. Then a copy of its second and one of
  // its first.
  constexpr uint32_t kStrips = 5;
  constexpr uint32_t kStrip = kSize / (kStrips * std::size(kinds));
  beginOreFrame(window, oreGM, renderContext);
  ctx.clearLastError();
  RenderPassDesc passDesc = clearInto(target.get());
  for (uint32_t kind = 0; kind < std::size(kinds); ++kind)
  {
    passDesc.depthStencil.view = views[kind][0].get();
    passDesc.depthStencil.depthLoadOp = LoadOp::clear;
    passDesc.depthStencil.depthClearValue = 1.f;
    auto pass = ctx.beginRenderPass(passDesc);
    REQUIRE(pass != nullptr);
    pass->finish();
    passDesc.colorAttachments[0].loadOp = LoadOp::load;
    for (uint32_t strip = 0; strip < (copies ? kStrips : 3); ++strip)
    {
      if (strip == 3)
      {
        for (uint32_t layer = 0; layer < 2; ++layer)
        {
          const TextureCopySide
              from{textures[kind].get(), 0, 0, 0, kinds[kind].first + layer};
          const TextureCopySide to{copied[kind][layer].get()};
          const bool made = ctx.copyTextureToTexture(
              from,
              to,
              {kSize, kSize, 1},
              &error);
          INFO("copyTextureToTexture: " << error);
          CHECK(made);
        }
      }
      const uint32_t layer = strip == 1 || strip == 4 ? 0 : 1;
      passDesc.depthStencil.view = strip < 3 ? views[kind][layer].get()
                                             : copiedViews[kind][layer].get();
      passDesc.depthStencil.depthLoadOp = strip == 0 ? LoadOp::clear
                                                     : LoadOp::load;
      passDesc.depthStencil.depthClearValue = 0.f;
      pass = ctx.beginRenderPass(passDesc);
      REQUIRE(pass != nullptr);
      pass->setViewport(0, 0, kSize, kSize);
      pass->setScissorRect((kind * kStrips + strip) * kStrip, 0, kStrip, kSize);
      pass->setPipeline(nearer.get());
      pass->draw(3);
      pass->finish();
    }
  }
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  // GL shares its state with the renderer that draws the canvas next.
  ore_gm::invalidateGLStateAfterOre(renderContext);
  window->endFrame();

  const std::vector<uint8_t> px = readCanvas(window, canvas.get());
  const uint8_t kDrawn[3] = {0, 255, 0};
  const uint8_t kCleared[3] = {0, 0, 0};
  for (uint32_t kind = 0; kind < std::size(kinds); ++kind)
  {
    for (uint32_t strip = 0; strip < kStrips; ++strip)
    {
      INFO("kind " << kind << " strip " << strip);
      const bool drawn = strip == 1 || (strip == 4 && copies);
      expectPixel(
          px,
          static_cast<int>((kind * kStrips + strip) * kStrip + kStrip / 2),
          kSize / 2,
          drawn ? kDrawn : kCleared);
    }
  }
}

// The device makes a render target of every multisampled format at the most
// samples it reports, which every one of these backends has at four or more.
void makeEveryFormatAtMaxSamples(TestingWindow* window)
{
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  TextureDesc desc{};
  desc.width = 4;
  desc.height = 4;
  desc.sampleCount = ctx.features().maxSamples;
  desc.renderTarget = true;
  CHECK(desc.sampleCount >= 4);
  for (TextureFormat format : kMultisampledFormats)
  {
    desc.format = format;
    CAPTURE(static_cast<int>(format), desc.sampleCount);
    // A format the device renders to at all, as r11g11b10float may not be.
    if (!validateScriptTexture(&ctx, desc, nullptr))
      continue;
    ctx.clearLastError();
    rcp<ore::Texture> texture = ctx.makeTexture(desc);
    INFO("makeTexture: " << ctx.lastError());
    CHECK(texture != nullptr);
  }
}

// A multisampled pass resolves into the mip, layer or face its resolve view
// picks, each read back by a copy or a view that names it. It needs no
// compute, so it runs on GL too.
void resolveIntoLayers(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  // Without copies only the mip is read, through a view.
  const bool copies = ctx.features().textureCopy;
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  const Shader shader = bakedShaderAt(ctx, 16);
  rcp<BindGroupLayout> layout;
  rcp<Pipeline> draw = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_layers"),
      shader.physical("fs_layers"),
      layout);

  constexpr uint32_t kTexels = 4;
  auto textureOf = [&](TextureType type,
                       uint32_t size,
                       uint32_t layers,
                       uint32_t mips,
                       uint32_t samples) {
    TextureDesc desc{};
    desc.width = size;
    desc.height = size;
    desc.depthOrArrayLayers = layers;
    desc.format = TextureFormat::rgba8unorm;
    desc.type = type;
    desc.numMipmaps = mips;
    desc.sampleCount = samples;
    desc.renderTarget = true;
    ctx.clearLastError();
    rcp<ore::Texture> texture = ctx.makeTexture(desc);
    INFO("makeTexture: " << ctx.lastError());
    REQUIRE(texture != nullptr);
    return texture;
  };
  auto viewOf = [&](ore::Texture* texture, uint32_t mip, uint32_t layer) {
    TextureViewDesc desc{};
    desc.texture = texture;
    desc.baseMipLevel = mip;
    desc.baseLayer = layer;
    rcp<TextureView> view = ctx.makeTextureView(desc);
    INFO("makeTextureView: " << ctx.lastError());
    REQUIRE(view != nullptr);
    return view;
  };
  rcp<ore::Texture>
      several = textureOf(TextureType::texture2D, kTexels, 1, 1, 4);
  rcp<TextureView> severalView = viewOf(several.get(), 0, 0);
  rcp<ore::Texture>
      leveled = textureOf(TextureType::texture2D, kTexels * 2, 1, 2, 1);
  rcp<ore::Texture> stack = textureOf(TextureType::array2D, kTexels, 2, 1, 1);
  rcp<ore::Texture> cube = textureOf(TextureType::cube, kTexels, 6, 1, 1);
  rcp<ore::Texture> layer = textureOf(TextureType::texture2D, kTexels, 1, 1, 1);
  rcp<ore::Texture> flat = textureOf(TextureType::texture2D, kTexels, 1, 1, 1);
  // The colors the fixture looks for in its lower, upper and face textures.
  struct Resolve
  {
    rcp<TextureView> into;
    ClearColor color;
  };
  const Resolve resolves[] = {
      {viewOf(stack.get(), 0, 1), {10 / 255.f, 20 / 255.f, 30 / 255.f, 1.f}},
      {viewOf(leveled.get(), 1, 0), {40 / 255.f, 50 / 255.f, 60 / 255.f, 1.f}},
      {viewOf(cube.get(), 0, 3), {70 / 255.f, 80 / 255.f, 90 / 255.f, 1.f}}};

  rcp<TextureView> lower = viewOf(layer.get(), 0, 0);
  rcp<TextureView> face = viewOf(flat.get(), 0, 0);
  rcp<Sampler> pointed = ctx.makeSampler(SamplerDesc{});
  REQUIRE(pointed != nullptr);
  const BindGroupDesc::TexEntry textures[] = {
      {0, lower.get()},
      {1, resolves[1].into.get()},
      {2, face.get()}};
  const BindGroupDesc::SampEntry sampler = {3, pointed.get()};
  BindGroupDesc groupDesc;
  groupDesc.layout = layout.get();
  groupDesc.textures = textures;
  groupDesc.textureCount = 3;
  groupDesc.samplers = &sampler;
  groupDesc.samplerCount = 1;
  ctx.clearLastError();
  rcp<BindGroup> group = ctx.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(group != nullptr);

  beginOreFrame(window, oreGM, renderContext);
  ctx.clearLastError();
  for (const Resolve& resolve : resolves)
  {
    RenderPassDesc passDesc = clearInto(severalView.get());
    passDesc.colorAttachments[0].resolveTarget = resolve.into.get();
    passDesc.colorAttachments[0].clearColor = resolve.color;
    auto pass = ctx.beginRenderPass(passDesc);
    REQUIRE(pass != nullptr);
    pass->finish();
  }
  if (copies)
  {
    std::string error;
    const bool layerCopied = ctx.copyTextureToTexture(
        {stack.get(), 0, 0, 0, 1},
        {layer.get()},
        {kTexels, kTexels, 1},
        &error);
    INFO("copy of the layer: " << error);
    CHECK(layerCopied);
    const bool faceCopied = ctx.copyTextureToTexture(
        {cube.get(), 0, 0, 0, 3},
        {flat.get()},
        {kTexels, kTexels, 1},
        &error);
    INFO("copy of the face: " << error);
    CHECK(faceCopied);
  }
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
  // GL shares its state with the renderer that draws the canvas next.
  ore_gm::invalidateGLStateAfterOre(renderContext);
  window->endFrame();

  const std::vector<uint8_t> px = readCanvas(window, canvas.get());
  static const char* const kChecks[] = {
      "a layer of an array",
      "the second mip, loaded",
      "the second mip, sampled",
      "a face of a cube"};
  const uint8_t kRight[3] = {0, 255, 0};
  for (int strip = 0; strip < static_cast<int>(std::size(kChecks)); ++strip)
  {
    if (!copies && (strip == 0 || strip == 3))
      continue;
    INFO("strip " << strip << ": " << kChecks[strip]);
    expectPixel(px, strip * 2, kSize / 2, kRight);
  }
}

// One sample, and a view of every mip.
rcp<TextureView> integerTexture(
    Context& ctx,
    TextureFormat format,
    uint32_t size,
    bool renderTarget,
    rcp<ore::Texture>* outTexture = nullptr,
    uint32_t mips = 1)
{
  TextureDesc desc{};
  desc.width = size;
  desc.height = size;
  desc.format = format;
  desc.type = TextureType::texture2D;
  desc.renderTarget = renderTarget;
  desc.numMipmaps = mips;
  desc.sampleCount = 1;
  rcp<ore::Texture> texture = ctx.makeTexture(desc);
  INFO("makeTexture: " << ctx.lastError());
  REQUIRE(texture != nullptr);
  TextureViewDesc viewDesc{};
  viewDesc.texture = texture.get();
  viewDesc.dimension = TextureViewDimension::texture2D;
  viewDesc.mipCount = mips;
  viewDesc.layerCount = 1;
  rcp<TextureView> view = ctx.makeTextureView(viewDesc);
  REQUIRE(view != nullptr);
  if (outTexture != nullptr)
    *outTexture = std::move(texture);
  return view;
}

// A draw writes whole numbers past what a float holds into r32uint, rg32uint
// and rgba8uint targets, a clear leaves the rest of each at its clear value,
// and a second draw reads them and three uploaded textures back exactly.
void renderIntegers(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  REQUIRE(ctx.features().integerTextures);
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  static constexpr TextureFormat kFormats[] = {
      TextureFormat::r32uint,
      TextureFormat::rg32uint,
      TextureFormat::rgba8uint};
  constexpr uint32_t kDrawn = 4;
  constexpr uint32_t kSent = 2;
  rcp<TextureView> drawn[3];
  rcp<TextureView> sent[3];
  rcp<ore::Texture> sentTextures[3];
  for (size_t i = 0; i < 3; ++i)
  {
    drawn[i] = integerTexture(ctx, kFormats[i], kDrawn, true);
    sent[i] = integerTexture(ctx, kFormats[i], kSent, false, &sentTextures[i]);
  }
  rcp<ore::Texture> leveledTexture;
  rcp<TextureView> leveled = integerTexture(
      ctx,
      TextureFormat::r32uint,
      kDrawn,
      false,
      &leveledTexture,
      2);

  // A volume, which Metal and WebGPU keep apart from other sampled textures.
  constexpr uint32_t kDeep = 2;
  TextureDesc deepDesc{};
  deepDesc.width = kDeep;
  deepDesc.height = kDeep;
  deepDesc.depthOrArrayLayers = kDeep;
  deepDesc.format = TextureFormat::r32uint;
  deepDesc.type = TextureType::texture3D;
  deepDesc.numMipmaps = 1;
  deepDesc.sampleCount = 1;
  rcp<ore::Texture> deepTexture = ctx.makeTexture(deepDesc);
  INFO("makeTexture: " << ctx.lastError());
  REQUIRE(deepTexture != nullptr);
  TextureViewDesc deepViewDesc{};
  deepViewDesc.texture = deepTexture.get();
  deepViewDesc.dimension = TextureViewDimension::texture3D;
  deepViewDesc.mipCount = 1;
  deepViewDesc.layerCount = 1;
  rcp<TextureView> deep = ctx.makeTextureView(deepViewDesc);
  REQUIRE(deep != nullptr);

  const Shader shader = bakedShaderAt(ctx, 13);
  PipelineDesc writeDesc{};
  writeDesc.vertexModule = shader.moduleFor("vs_cover");
  writeDesc.fragmentModule = shader.moduleFor("fs_write");
  const std::string cover = shader.physical("vs_cover");
  const std::string write = shader.physical("fs_write");
  writeDesc.vertexEntryPoint = cover.c_str();
  writeDesc.fragmentEntryPoint = write.c_str();
  writeDesc.topology = PrimitiveTopology::triangleList;
  for (size_t i = 0; i < 3; ++i)
    writeDesc.colorTargets[i].format = kFormats[i];
  writeDesc.colorCount = 3;
  std::string error;
  rcp<Pipeline> writePipeline = ctx.makePipeline(writeDesc, &error);
  INFO("makePipeline: " << error);
  REQUIRE(writePipeline != nullptr);

  rcp<BindGroupLayout> layout;
  rcp<Pipeline> check = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      cover,
      shader.moduleFor("fs_check"),
      shader.physical("fs_check"),
      layout);
  const BindGroupDesc::TexEntry textures[] = {
      {0, drawn[0].get()},
      {1, drawn[1].get()},
      {2, drawn[2].get()},
      {3, sent[0].get()},
      {4, sent[1].get()},
      {5, sent[2].get()},
      {6, leveled.get()},
      {7, deep.get()}};
  BindGroupDesc groupDesc;
  groupDesc.layout = layout.get();
  groupDesc.textures = textures;
  groupDesc.textureCount = static_cast<uint32_t>(std::size(textures));
  ctx.clearLastError();
  rcp<BindGroup> group = ctx.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(group != nullptr);

  static const uint32_t kIds[] = {4294967295u, 16777217u, 2147483649u, 3u};
  static const uint32_t kPairs[] =
      {1u, 4294967295u, 16777217u, 2u, 2147483649u, 3u, 4u, 5u};
  static const uint8_t kBytes[] =
      {1, 2, 3, 4, 255, 254, 253, 252, 0, 128, 0, 128, 9, 8, 7, 6};
  // Each mip of the leveled texture, the first all fives.
  const std::vector<uint32_t> kLevels[] = {
      std::vector<uint32_t>(kDrawn * kDrawn, 5u),
      {70u, 71u, 76u, 77u}};
  const struct
  {
    const void* data;
    uint32_t size;
  } kUploads[] = {
      {kIds, sizeof(kIds)},
      {kPairs, sizeof(kPairs)},
      {kBytes, sizeof(kBytes)}};

  beginOreFrame(window, oreGM, renderContext);
  for (size_t i = 0; i < 3; ++i)
  {
    TextureDataDesc data{};
    data.data = static_cast<const uint8_t*>(kUploads[i].data);
    data.dataSize = kUploads[i].size;
    data.width = kSent;
    data.height = kSent;
    data.depth = 1;
    data.bytesPerRow = kUploads[i].size / kSent;
    data.rowsPerImage = kSent;
    sentTextures[i]->upload(data);
  }
  for (uint32_t mip = 0; mip < 2; ++mip)
  {
    const uint32_t size = kDrawn >> mip;
    TextureDataDesc data{};
    data.data = reinterpret_cast<const uint8_t*>(kLevels[mip].data());
    data.dataSize = static_cast<uint32_t>(kLevels[mip].size() * 4);
    data.mipLevel = mip;
    data.width = size;
    data.height = size;
    data.depth = 1;
    data.bytesPerRow = size * 4;
    data.rowsPerImage = size;
    leveledTexture->upload(data);
  }
  {
    // In x, then y, then z.
    static const uint32_t kVolume[] =
        {4294967295u, 2u, 3u, 4u, 5u, 16777217u, 7u, 8u};
    TextureDataDesc data{};
    data.data = reinterpret_cast<const uint8_t*>(kVolume);
    data.dataSize = sizeof(kVolume);
    data.width = kDeep;
    data.height = kDeep;
    data.depth = kDeep;
    data.bytesPerRow = kDeep * 4;
    data.rowsPerImage = kDeep;
    deepTexture->upload(data);
  }
  RenderPassDesc writePass{};
  // The largest whole number a float steps to by ones, then values at and
  // past what rg32uint and rgba8uint hold, which clear to their largest.
  static constexpr ClearColor kClears[] = {
      {16777216.f, 0.f, 0.f, 0.f},
      {5.f, 4294967296.f, 0.f, 0.f},
      {1.f, 2.f, 3.f, 300.f}};
  for (size_t i = 0; i < 3; ++i)
  {
    writePass.colorAttachments[i].view = drawn[i].get();
    writePass.colorAttachments[i].loadOp = LoadOp::clear;
    writePass.colorAttachments[i].storeOp = StoreOp::store;
    writePass.colorAttachments[i].clearColor = kClears[i];
  }
  writePass.colorCount = 3;
  auto pass = ctx.beginRenderPass(writePass);
  INFO("beginRenderPass: " << ctx.lastError());
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kDrawn / 2, kDrawn);
  pass->setPipeline(writePipeline.get());
  pass->draw(3);
  pass->finish();
  pass = ctx.beginRenderPass(clearInto(target.get()));
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kSize, kSize);
  pass->setPipeline(check.get());
  pass->setBindGroup(0, group.get());
  pass->draw(3);
  pass->finish();
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  // GL shares its state with the renderer that draws the canvas next.
  ore_gm::invalidateGLStateAfterOre(renderContext);
  window->endFrame();

  const std::vector<uint8_t> px = readCanvas(window, canvas.get());
  static const char* const kChecks[] = {
      "r32uint drawn",
      "r32uint cleared",
      "rg32uint drawn",
      "rg32uint cleared, clamped",
      "rgba8uint drawn",
      "rgba8uint cleared, clamped",
      "r32uint uploaded",
      "rg32uint uploaded",
      "rgba8uint uploaded",
      "textureDimensions",
      "r32uint read at each of two mips",
      "r32uint volume uploaded"};
  const uint8_t kRight[3] = {0, 255, 0};
  const uint8_t kUnused[3] = {0, 0, 255};
  for (int strip = 0; strip < 16; ++strip)
  {
    const bool isCheck = strip < static_cast<int>(std::size(kChecks));
    INFO(
        "strip " << strip << ": "
                 << (isCheck ? kChecks[strip] : "not a check"));
    expectPixel(px, strip * 2, kSize / 2, isCheck ? kRight : kUnused);
  }
}

#if defined(ORE_TEST_COMPUTE)
// A dispatch writes two storage textures, a second one layer of an array, a
// third reads the first's back into another, and a draw's fragment stage
// writes one more. A last draw reads them all back as ordinary textures.
void writeStorageTextures(TestingWindow* window, bool refusesLateStorageTexture)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (!ctx.features().storageTextures)
  {
    WARN("no storage textures on this backend yet; skipping");
    return;
  }
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  constexpr uint32_t kStored = 4;
  auto textureOf = [&](TextureFormat format, bool storage, bool drawn) {
    TextureDesc desc{};
    desc.width = kStored;
    desc.height = kStored;
    desc.format = format;
    desc.type = TextureType::texture2D;
    desc.storageBinding = storage;
    desc.renderTarget = drawn;
    desc.numMipmaps = 1;
    desc.sampleCount = 1;
    rcp<ore::Texture> texture = ctx.makeTexture(desc);
    INFO("makeTexture: " << ctx.lastError());
    REQUIRE(texture != nullptr);
    TextureViewDesc viewDesc{};
    viewDesc.texture = texture.get();
    viewDesc.dimension = TextureViewDimension::texture2D;
    viewDesc.mipCount = 1;
    viewDesc.layerCount = 1;
    rcp<TextureView> view = ctx.makeTextureView(viewDesc);
    REQUIRE(view != nullptr);
    return view;
  };
  rcp<TextureView> marks = textureOf(TextureFormat::rgba8unorm, true, true);
  rcp<TextureView> ids = textureOf(TextureFormat::r32uint, true, false);
  // The fragment stage stores to mip 1 of the texture whose mip 0 its pass
  // draws to, so the store lands beside a mip the pass has attached.
  TextureDesc besideDesc{};
  besideDesc.width = kStored * 2;
  besideDesc.height = kStored * 2;
  besideDesc.format = TextureFormat::rgba16float;
  besideDesc.type = TextureType::texture2D;
  besideDesc.storageBinding = true;
  besideDesc.renderTarget = true;
  besideDesc.numMipmaps = 2;
  besideDesc.sampleCount = 1;
  rcp<ore::Texture> beside = ctx.makeTexture(besideDesc);
  INFO("makeTexture: " << ctx.lastError());
  REQUIRE(beside != nullptr);
  TextureViewDesc besideView{};
  besideView.texture = beside.get();
  rcp<TextureView> seeTarget = ctx.makeTextureView(besideView);
  REQUIRE(seeTarget != nullptr);
  besideView.baseMipLevel = 1;
  rcp<TextureView> seen = ctx.makeTextureView(besideView);
  REQUIRE(seen != nullptr);
  TextureViewDesc firstMipDesc{};
  firstMipDesc.texture = beside.get();
  firstMipDesc.mipCount = 1;
  rcp<TextureView> firstMip = ctx.makeTextureView(firstMipDesc);
  REQUIRE(firstMip != nullptr);

  // An array, then a cube whose first two faces stand in for its layers.
  for (const TextureType layeredType :
       {TextureType::array2D, TextureType::cube})
  {
    const bool cube = layeredType == TextureType::cube;
    // The check samples the cube's faces through a 2D array view.
    if (cube && !ctx.features().textureViewSampling)
      continue;
    // Two layers of known texels, so a store to the wrong one shows.
    TextureDesc layeredDesc{};
    layeredDesc.width = kStored;
    layeredDesc.height = kStored;
    layeredDesc.depthOrArrayLayers = cube ? 6 : 2;
    layeredDesc.format = TextureFormat::rgba8unorm;
    layeredDesc.type = layeredType;
    layeredDesc.storageBinding = true;
    rcp<ore::Texture> layered = ctx.makeTexture(layeredDesc);
    INFO("makeTexture: " << ctx.lastError());
    REQUIRE(layered != nullptr);
    static const uint8_t kLayerTexels[2][4] = {
        {10, 20, 30, 255},
        {40, 50, 60, 255}};
    for (uint32_t layer = 0; layer < 2; ++layer)
    {
      std::vector<uint8_t> texels;
      for (uint32_t i = 0; i < kStored * kStored; ++i)
        texels.insert(
            texels.end(),
            kLayerTexels[layer],
            kLayerTexels[layer] + 4);
      TextureDataDesc data{};
      data.data = texels.data();
      data.dataSize = static_cast<uint32_t>(texels.size());
      data.bytesPerRow = kStored * 4;
      data.rowsPerImage = kStored;
      data.layer = layer;
      data.width = kStored;
      data.height = kStored;
      std::string uploadError;
      INFO("upload: " << uploadError);
      REQUIRE(layered->upload(data, &uploadError));
    }
    TextureViewDesc layerDesc{};
    layerDesc.texture = layered.get();
    layerDesc.dimension = TextureViewDimension::texture2D;
    layerDesc.baseLayer = 1;
    rcp<TextureView> layerOne = ctx.makeTextureView(layerDesc);
    REQUIRE(layerOne != nullptr);
    layerDesc.dimension = TextureViewDimension::array2D;
    layerDesc.baseLayer = 0;
    layerDesc.layerCount = 2;
    rcp<TextureView> layers = ctx.makeTextureView(layerDesc);
    REQUIRE(layers != nullptr);

    const Shader shader = bakedShaderAt(ctx, 14);
    rcp<BindGroupLayout> markLayout;
    rcp<ComputePipeline> mark = computePipelineFor(
        ctx,
        shader.moduleFor("cs_mark"),
        shader.physical("cs_mark"),
        markLayout);
    rcp<BindGroupLayout> carryLayout;
    rcp<ComputePipeline> carry = computePipelineFor(
        ctx,
        shader.moduleFor("cs_carry"),
        shader.physical("cs_carry"),
        carryLayout);
    rcp<BindGroupLayout> seeLayout;
    rcp<Pipeline> see = drawPipelineFor(
        ctx,
        shader.moduleFor("vs_cover"),
        shader.physical("vs_cover"),
        shader.moduleFor("fs_mark"),
        shader.physical("fs_mark"),
        seeLayout,
        TextureFormat::rgba16float);
    rcp<BindGroupLayout> checkLayout;
    rcp<Pipeline> check = drawPipelineFor(
        ctx,
        shader.moduleFor("vs_cover"),
        shader.physical("vs_cover"),
        shader.moduleFor("fs_check"),
        shader.physical("fs_check"),
        checkLayout);
    auto groupOf =
        [&](BindGroupLayout* layout,
            std::initializer_list<BindGroupDesc::TexEntry> textures) {
          BindGroupDesc desc;
          desc.layout = layout;
          desc.textures = textures.begin();
          desc.textureCount = static_cast<uint32_t>(textures.size());
          ctx.clearLastError();
          rcp<BindGroup> group = ctx.makeBindGroup(desc);
          INFO("makeBindGroup: " << ctx.lastError());
          REQUIRE(group != nullptr);
          return group;
        };
    rcp<BindGroup> markGroup = groupOf(
        markLayout.get(),
        {{0, marks.get()}, {1, ids.get()}});
    rcp<BindGroup> layerGroup = groupOf(
        markLayout.get(),
        {{0, layerOne.get()}, {1, ids.get()}});
    rcp<BindGroup> seeGroup = groupOf(seeLayout.get(), {{2, seen.get()}});

    beginOreFrame(window, oreGM, renderContext);
    // Sampled by its first mip alone, the texture still takes the store to
    // its second.
    rcp<BindGroup> firstMipGroup = groupOf(
        checkLayout.get(),
        {{3, marks.get()},
         {4, ids.get()},
         {5, firstMip.get()},
         {6, layers.get()},
         {8, ids.get()}});
    auto sampling = ctx.beginRenderPass(clearInto(target.get()));
    REQUIRE(sampling != nullptr);
    sampling->setPipeline(check.get());
    sampling->setBindGroup(0, firstMipGroup.get());
    sampling->draw(3);
    sampling->finish();
    INFO("sampling: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    std::string error;
    auto compute = ctx.beginComputePass({}, &error);
    INFO("beginComputePass: " << error);
    REQUIRE(compute != nullptr);
    compute->setPipeline(mark.get());
    compute->setBindGroup(0, markGroup.get());
    compute->dispatchWorkgroups(1, 1, 1);
    compute->setBindGroup(0, layerGroup.get());
    compute->dispatchWorkgroups(1, 1, 1);
    // The same pass reads what its first dispatch stored, into a texture
    // made after the pass began.
    rcp<TextureView> carried = textureOf(TextureFormat::r32uint, true, false);
    rcp<BindGroup> carryGroup = groupOf(
        carryLayout.get(),
        {{3, marks.get()}, {7, carried.get()}});
    compute->setPipeline(carry.get());
    compute->setBindGroup(0, carryGroup.get());
    compute->dispatchWorkgroups(1, 1, 1);
    compute->finish();
    // Attached with nothing drawn, it keeps what the dispatch stored.
    RenderPassDesc kept = clearInto(marks.get());
    kept.colorAttachments[0].loadOp = LoadOp::load;
    auto pass = ctx.beginRenderPass(kept);
    REQUIRE(pass != nullptr);
    pass->finish();
    rcp<BindGroup> checkGroup = groupOf(
        checkLayout.get(),
        {{3, marks.get()},
         {4, ids.get()},
         {5, seen.get()},
         {6, layers.get()},
         {8, carried.get()}});
    pass = ctx.beginRenderPass(clearInto(seeTarget.get()));
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kStored, kStored);
    pass->setPipeline(see.get());
    // Vulkan cannot move a layout inside a render pass, so there a draw
    // that binds a storage texture made after its pass began is refused.
    rcp<TextureView> late = textureOf(TextureFormat::rgba16float, true, false);
    rcp<BindGroup> lateGroup = groupOf(seeLayout.get(), {{2, late.get()}});
    pass->setBindGroup(0, lateGroup.get());
    pass->draw(3);
    INFO("late store: " << ctx.lastError());
    const bool refused = ctx.lastError().find("made after it began") !=
                         std::string::npos;
    CHECK(refused == refusesLateStorageTexture);
    CHECK((refused || ctx.lastError().empty()));
    ctx.clearLastError();
    pass->setBindGroup(0, seeGroup.get());
    pass->draw(3);
    pass->finish();
    pass = ctx.beginRenderPass(clearInto(target.get()));
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(check.get());
    // Sampled, such a texture is refused there too.
    rcp<TextureView> lateRead = textureOf(
        TextureFormat::rgba8unorm,
        true,
        false);
    rcp<BindGroup> lateCheck = groupOf(
        checkLayout.get(),
        {{3, lateRead.get()},
         {4, ids.get()},
         {5, seen.get()},
         {6, layers.get()},
         {8, carried.get()}});
    pass->setBindGroup(0, lateCheck.get());
    pass->draw(3);
    INFO("late read: " << ctx.lastError());
    CHECK(
        (ctx.lastError().find("made after it began") != std::string::npos) ==
        refusesLateStorageTexture);
    ctx.clearLastError();
    pass->setBindGroup(0, checkGroup.get());
    pass->draw(3);
    pass->finish();
    INFO("frame: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    oreGM.endFrame(renderContext);
    ore_gm::invalidateGLStateAfterOre(renderContext);
    window->endFrame();

    const std::vector<uint8_t> px = readCanvas(window, canvas.get());
    const char* const kChecks[] = {
        "rgba8unorm a dispatch stored, far corner",
        "rgba8unorm a dispatch stored, origin, with its size",
        "r32uint a dispatch stored",
        "r32uint a dispatch stored, another texel",
        "rgba16float a fragment stage stored",
        "rgba16float a fragment stage stored, another texel",
        cube ? "rgba8unorm a dispatch stored to face 1 of a cube, face 0 left "
               "alone"
             : "rgba8unorm a dispatch stored to layer 1 of two, layer 0 left "
               "alone",
        "r32uint a later dispatch of the pass stored from what the first did"};
    const uint8_t kRight[3] = {0, 255, 0};
    const uint8_t kUnused[3] = {0, 0, 255};
    for (int strip = 0; strip < 16; ++strip)
    {
      const bool isCheck = strip < static_cast<int>(std::size(kChecks));
      INFO(
          "strip " << strip << ": "
                   << (isCheck ? kChecks[strip] : "not a check"));
      expectPixel(px, strip * 2, kSize / 2, isCheck ? kRight : kUnused);
    }
  }
}

#if defined(ORE_BACKEND_METAL) || defined(ORE_BACKEND_D3D11) ||                \
    defined(ORE_BACKEND_D3D12) || defined(ORE_BACKEND_GL) ||                   \
    defined(ORE_BACKEND_WGPU)
void writeStorageTexturesFreely(TestingWindow* window)
{
  writeStorageTextures(window, false);
}
#endif

#if defined(ORE_BACKEND_VK)
void writeStorageTexturesOnVulkan(TestingWindow* window)
{
  writeStorageTextures(window, true);
}

// Resolves as old Adreno drivers need them, for as long as it lives.
struct ResolvesAfterThePass
{
  explicit ResolvesAfterThePass(TestingWindow* window)
  {
    RenderContext* renderContext = window->renderContext();
    ore_gm::OreGMContext oreGM;
    REQUIRE(oreGM.ensureContext(renderContext));
    context = static_cast<ContextVulkan*>(renderContext->getOreContext());
    was = context->vkSetResolvesAfterPass(true);
  }
  ~ResolvesAfterThePass() { context->vkSetResolvesAfterPass(was); }
  ContextVulkan* context;
  bool was;
};

void resolveIntoLayersAfterThePass(TestingWindow* window)
{
  ResolvesAfterThePass forced(window);
  resolveIntoLayers(window);
}

// One multisampled texture a pass does not keep resolves into two canvases in
// a frame, the first in its pass and the second after it.
void resolveTwiceIntoCanvases(TestingWindow* window)
{
  ResolvesAfterThePass forced(window);
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  rcp<RenderCanvas> canvases[2];
  rcp<TextureView> targets[2];
  for (int i = 0; i < 2; ++i)
  {
    canvases[i] = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(canvases[i] != nullptr);
    targets[i] = ctx.wrapCanvasTexture(canvases[i].get());
    REQUIRE(targets[i] != nullptr);
  }
  TextureDesc desc{};
  desc.width = kSize;
  desc.height = kSize;
  desc.format = targets[0]->texture()->format();
  desc.type = TextureType::texture2D;
  desc.numMipmaps = 1;
  desc.sampleCount = 4;
  desc.renderTarget = true;
  rcp<ore::Texture> several = ctx.makeTexture(desc);
  INFO("makeTexture: " << ctx.lastError());
  REQUIRE(several != nullptr);
  TextureViewDesc viewDesc{};
  viewDesc.texture = several.get();
  rcp<TextureView> severalView = ctx.makeTextureView(viewDesc);
  REQUIRE(severalView != nullptr);
  const uint8_t colors[2][3] = {{10, 200, 30}, {40, 50, 220}};

  beginOreFrame(window, oreGM, renderContext);
  ctx.clearLastError();
  for (int i = 0; i < 2; ++i)
  {
    RenderPassDesc passDesc = clearInto(severalView.get());
    passDesc.colorAttachments[0].resolveTarget = targets[i].get();
    passDesc.colorAttachments[0].storeOp = StoreOp::discard;
    passDesc.colorAttachments[0].clearColor =
        {colors[i][0] / 255.f, colors[i][1] / 255.f, colors[i][2] / 255.f, 1.f};
    auto pass = ctx.beginRenderPass(passDesc);
    REQUIRE(pass != nullptr);
    pass->finish();
  }
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  ore_gm::invalidateGLStateAfterOre(renderContext);
  window->endFrame();
  for (int i = 0; i < 2; ++i)
  {
    INFO("canvas " << i);
    expectPixel(
        readCanvas(window, canvases[i].get()),
        kSize / 2,
        kSize / 2,
        colors[i]);
  }
}
#endif

// A dispatch stores through an array view of mip 1 of the middle two layers
// of four and through a mip of a volume, then one layer past the view.
void storeToLayersAndSlices(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (!ctx.features().storageTextures)
  {
    WARN("no storage textures on this backend yet; skipping");
    return;
  }
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  constexpr uint32_t kStored = 4;
  constexpr uint32_t kLayers = 4;
  TextureDesc desc{};
  desc.width = kStored * 2;
  desc.height = kStored * 2;
  desc.depthOrArrayLayers = kLayers;
  desc.format = TextureFormat::rgba8unorm;
  desc.type = TextureType::array2D;
  desc.storageBinding = true;
  desc.renderTarget = true;
  desc.numMipmaps = 2;
  rcp<ore::Texture> pages = ctx.makeTexture(desc);
  INFO("makeTexture: " << ctx.lastError());
  REQUIRE(pages != nullptr);
  // Known texels either side of the view, so a store outside it shows.
  std::vector<uint8_t> texels;
  for (uint32_t i = 0; i < kStored * kStored; ++i)
    texels.insert(texels.end(), {10, 20, 30, 255});
  for (const uint32_t layer : {0u, kLayers - 1})
  {
    TextureDataDesc data{};
    data.data = texels.data();
    data.dataSize = static_cast<uint32_t>(texels.size());
    data.bytesPerRow = kStored * 4;
    data.rowsPerImage = kStored;
    data.mipLevel = 1;
    data.layer = layer;
    data.width = kStored;
    data.height = kStored;
    std::string uploadError;
    const bool uploaded = pages->upload(data, &uploadError);
    INFO("upload: " << uploadError);
    REQUIRE(uploaded);
  }
  desc.depthOrArrayLayers = kStored * 2;
  desc.type = TextureType::texture3D;
  desc.renderTarget = false;
  rcp<ore::Texture> block = ctx.makeTexture(desc);
  INFO("makeTexture: " << ctx.lastError());
  REQUIRE(block != nullptr);

  auto viewOf = [&](ore::Texture* texture,
                    TextureViewDimension dimension,
                    uint32_t baseMip,
                    uint32_t mips,
                    uint32_t baseLayer,
                    uint32_t layers) {
    TextureViewDesc viewDesc{};
    viewDesc.texture = texture;
    viewDesc.dimension = dimension;
    viewDesc.baseMipLevel = baseMip;
    viewDesc.mipCount = mips;
    viewDesc.baseLayer = baseLayer;
    viewDesc.layerCount = layers;
    rcp<TextureView> view = ctx.makeTextureView(viewDesc);
    INFO("makeTextureView: " << ctx.lastError());
    REQUIRE(view != nullptr);
    return view;
  };
  const TextureViewDimension kArray = TextureViewDimension::array2D;
  const TextureViewDimension kVolume = TextureViewDimension::texture3D;
  rcp<TextureView> middle = viewOf(pages.get(), kArray, 1, 1, 1, 2);
  rcp<TextureView> everyPage = viewOf(pages.get(), kArray, 1, 1, 0, kLayers);
  rcp<TextureView> lastStored = viewOf(
      pages.get(),
      TextureViewDimension::texture2D,
      1,
      1,
      2,
      1);
  rcp<TextureView> smallBlock = viewOf(block.get(), kVolume, 1, 1, 0, 1);
  rcp<TextureView> wholeBlock = viewOf(block.get(), kVolume, 0, 2, 0, 1);

  const Shader shader = bakedShaderAt(ctx, 19);
  rcp<BindGroupLayout> stackLayout;
  rcp<ComputePipeline> stack = computePipelineFor(
      ctx,
      shader.moduleFor("cs_stack"),
      shader.physical("cs_stack"),
      stackLayout);
  rcp<BindGroupLayout> pastLayout;
  rcp<ComputePipeline> past = computePipelineFor(
      ctx,
      shader.moduleFor("cs_past"),
      shader.physical("cs_past"),
      pastLayout);
  rcp<BindGroupLayout> checkLayout;
  rcp<Pipeline> check = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_check"),
      shader.physical("fs_check"),
      checkLayout);
  auto groupOf = [&](BindGroupLayout* layout,
                     std::initializer_list<BindGroupDesc::TexEntry> textures) {
    BindGroupDesc groupDesc;
    groupDesc.layout = layout;
    groupDesc.textures = textures.begin();
    groupDesc.textureCount = static_cast<uint32_t>(textures.size());
    ctx.clearLastError();
    rcp<BindGroup> group = ctx.makeBindGroup(groupDesc);
    INFO("makeBindGroup: " << ctx.lastError());
    REQUIRE(group != nullptr);
    return group;
  };
  rcp<BindGroup> stackGroup = groupOf(
      stackLayout.get(),
      {{0, middle.get()}, {1, smallBlock.get()}});
  rcp<BindGroup> pastGroup = groupOf(pastLayout.get(), {{0, middle.get()}});
  rcp<BindGroup> checkGroup = groupOf(
      checkLayout.get(),
      {{2, everyPage.get()}, {3, wholeBlock.get()}});

  beginOreFrame(window, oreGM, renderContext);
  std::string error;
  auto compute = ctx.beginComputePass({}, &error);
  INFO("beginComputePass: " << error);
  REQUIRE(compute != nullptr);
  compute->setPipeline(stack.get());
  compute->setBindGroup(0, stackGroup.get());
  compute->dispatchWorkgroups(1, 1, 1);
  compute->setPipeline(past.get());
  compute->setBindGroup(0, pastGroup.get());
  compute->dispatchWorkgroups(1, 1, 1);
  compute->finish();
  // Attached with nothing drawn, a layer keeps what the dispatch stored.
  RenderPassDesc kept = clearInto(lastStored.get());
  kept.colorAttachments[0].loadOp = LoadOp::load;
  auto pass = ctx.beginRenderPass(kept);
  REQUIRE(pass != nullptr);
  pass->finish();
  pass = ctx.beginRenderPass(clearInto(target.get()));
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kSize, kSize);
  pass->setPipeline(check.get());
  pass->setBindGroup(0, checkGroup.get());
  pass->draw(3);
  pass->finish();
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  ore_gm::invalidateGLStateAfterOre(renderContext);
  window->endFrame();

  const std::vector<uint8_t> px = readCanvas(window, canvas.get());
  const char* const kChecks[] = {
      "the view's first layer, the texture's second, with the layer count",
      "the view's second layer, the texture's third, kept by a pass that loads "
      "it",
      "the layers either side of the view left alone",
      "a store one layer past the view left them alone too",
      "a mip of a volume, a far slice",
      "a mip of a volume, its first slice"};
  const uint8_t kRight[3] = {0, 255, 0};
  const uint8_t kUnused[3] = {0, 0, 255};
  for (int strip = 0; strip < 16; ++strip)
  {
    const bool isCheck = strip < static_cast<int>(std::size(kChecks));
    INFO(
        "strip " << strip << ": "
                 << (isCheck ? kChecks[strip] : "not a check"));
    expectPixel(px, strip * 2, kSize / 2, isCheck ? kRight : kUnused);
  }
}

// Fixture 20: a dispatch loads from storage textures it only reads and ones it
// also stores to, and a draw loads what it left in both stages.
void loadFromStorageTextures(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (!ctx.features().storageTextureRead)
  {
    WARN("no read_write storage textures on this backend; skipping");
    return;
  }
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  constexpr uint32_t kSide = 4;
  constexpr uint32_t kDeep = 2;
  auto textureOf = [&](TextureFormat format, TextureType type) {
    TextureDesc desc{};
    desc.width = kSide;
    desc.height = kSide;
    desc.depthOrArrayLayers = type == TextureType::texture2D ? 1 : kDeep;
    desc.format = format;
    desc.type = type;
    desc.storageBinding = true;
    rcp<ore::Texture> texture = ctx.makeTexture(desc);
    INFO("makeTexture: " << ctx.lastError());
    REQUIRE(texture != nullptr);
    return texture;
  };
  auto fill = [&](ore::Texture* texture, const void* texels, uint32_t bytes) {
    TextureDataDesc data{};
    data.data = texels;
    data.dataSize = bytes;
    data.bytesPerRow = kSide * 4;
    data.rowsPerImage = kSide;
    data.width = kSide;
    data.height = kSide;
    data.depth = bytes / (kSide * kSide * 4);
    std::string uploadError;
    const bool uploaded = texture->upload(data, &uploadError);
    INFO("upload: " << uploadError);
    REQUIRE(uploaded);
  };
  rcp<ore::Texture> seen = textureOf(
      TextureFormat::rgba8unorm,
      TextureType::texture2D);
  std::vector<uint8_t> reds;
  for (uint32_t y = 0; y < kSide; ++y)
  {
    for (uint32_t x = 0; x < kSide; ++x)
      reds.insert(reds.end(), {static_cast<uint8_t>(x * 60 + y * 15), 0, 0, 0});
  }
  fill(seen.get(), reds.data(), static_cast<uint32_t>(reds.size()));
  // Never written, so the first load of each has to read zero.
  rcp<ore::Texture> heat = textureOf(
      TextureFormat::r32float,
      TextureType::texture2D);
  rcp<ore::Texture> tally = textureOf(
      TextureFormat::r32uint,
      TextureType::array2D);
  rcp<ore::Texture> block = textureOf(
      TextureFormat::r32float,
      TextureType::texture3D);
  std::vector<float> slices;
  for (uint32_t z = 0; z < kDeep; ++z)
  {
    for (uint32_t y = 0; y < kSide; ++y)
    {
      for (uint32_t x = 0; x < kSide; ++x)
        slices.push_back(x + 2.0f * y + 2.5f * z);
    }
  }
  fill(
      block.get(),
      slices.data(),
      static_cast<uint32_t>(slices.size() * sizeof(float)));

  auto viewOf = [&](ore::Texture* texture, TextureViewDimension dimension) {
    TextureViewDesc viewDesc{};
    viewDesc.texture = texture;
    viewDesc.dimension = dimension;
    viewDesc.mipCount = 1;
    viewDesc.layerCount = dimension == TextureViewDimension::array2D ? kDeep
                                                                     : 1;
    rcp<TextureView> view = ctx.makeTextureView(viewDesc);
    INFO("makeTextureView: " << ctx.lastError());
    REQUIRE(view != nullptr);
    return view;
  };
  rcp<TextureView> seenView = viewOf(
      seen.get(),
      TextureViewDimension::texture2D);
  rcp<TextureView> heatView = viewOf(
      heat.get(),
      TextureViewDimension::texture2D);
  rcp<TextureView> tallyView = viewOf(
      tally.get(),
      TextureViewDimension::array2D);
  rcp<TextureView> blockView = viewOf(
      block.get(),
      TextureViewDimension::texture3D);

  const Shader shader = bakedShaderAt(ctx, 20);
  rcp<BindGroupLayout> addLayout;
  rcp<ComputePipeline> add = computePipelineFor(
      ctx,
      shader.moduleFor("cs_add"),
      shader.physical("cs_add"),
      addLayout);
  rcp<BindGroupLayout> checkLayout;
  rcp<Pipeline> check = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor("fs_check"),
      shader.physical("fs_check"),
      checkLayout);
  auto groupOf = [&](BindGroupLayout* layout,
                     std::initializer_list<BindGroupDesc::TexEntry> textures) {
    BindGroupDesc groupDesc;
    groupDesc.layout = layout;
    groupDesc.textures = textures.begin();
    groupDesc.textureCount = static_cast<uint32_t>(textures.size());
    ctx.clearLastError();
    rcp<BindGroup> group = ctx.makeBindGroup(groupDesc);
    INFO("makeBindGroup: " << ctx.lastError());
    REQUIRE(group != nullptr);
    return group;
  };
  rcp<BindGroup> addGroup = groupOf(
      addLayout.get(),
      {{0, seenView.get()}, {1, heatView.get()}, {2, tallyView.get()}});
  rcp<BindGroup> checkGroup = groupOf(
      checkLayout.get(),
      {{3, heatView.get()}, {4, tallyView.get()}, {5, blockView.get()}});

  beginOreFrame(window, oreGM, renderContext);
  std::string error;
  auto compute = ctx.beginComputePass({}, &error);
  INFO("beginComputePass: " << error);
  REQUIRE(compute != nullptr);
  compute->setPipeline(add.get());
  compute->setBindGroup(0, addGroup.get());
  // The second has to load what the first stored.
  compute->dispatchWorkgroups(1, 1, 1);
  compute->dispatchWorkgroups(1, 1, 1);
  compute->finish();
  auto pass = ctx.beginRenderPass(clearInto(target.get()));
  REQUIRE(pass != nullptr);
  pass->setViewport(0, 0, kSize, kSize);
  pass->setPipeline(check.get());
  pass->setBindGroup(0, checkGroup.get());
  pass->draw(3);
  pass->finish();
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  ore_gm::invalidateGLStateAfterOre(renderContext);
  window->endFrame();

  const std::vector<uint8_t> px = readCanvas(window, canvas.get());
  const char* const kChecks[] = {
      "a texture never written loads as zero, then as what was stored",
      "the sum of a texture only read and one read and written",
      "the vertex stage loads it too",
      "a layer of an array, loaded and stored by two dispatches",
      "the layer beside it left at zero",
      "the size and layer count of textures only read",
      "a slice of a volume only read"};
  const uint8_t kRight[3] = {0, 255, 0};
  const uint8_t kUnused[3] = {0, 0, 255};
  for (int strip = 0; strip < 16; ++strip)
  {
    const bool isCheck = strip < static_cast<int>(std::size(kChecks));
    INFO(
        "strip " << strip << ": "
                 << (isCheck ? kChecks[strip] : "not a check"));
    expectPixel(px, strip * 2, kSize / 2, isCheck ? kRight : kUnused);
  }
}

uint32_t bitsOf(float value)
{
  uint32_t bits;
  memcpy(&bits, &value, sizeof(bits));
  return bits;
}

// Writes node `index` of the traced fixture's BVH, whose `count` children have
// the boxes at `boxes` from `first` on: a low corner, then a high one.
void writeBvhNode(
    std::vector<uint32_t>& words,
    uint32_t index,
    const std::vector<float>& boxes,
    uint32_t first,
    uint32_t count,
    uint32_t imask,
    uint32_t childBase,
    uint32_t primBase)
{
  uint32_t* node = &words[index * 20];
  uint32_t exps = 0;
  for (uint32_t axis = 0; axis < 3; ++axis)
  {
    float low = 1e30f;
    float high = -1e30f;
    for (uint32_t child = 0; child < count; ++child)
    {
      const float* box = &boxes[(first + child) * 6];
      low = std::min(low, box[axis]);
      high = std::max(high, box[3 + axis]);
    }
    const float extent = high - low;
    const int exponent = extent > 0 ? static_cast<int>(
                                          std::ceil(std::log2(extent / 255.0f)))
                                    : -100;
    const float scale = std::ldexp(1.0f, exponent);
    node[axis] = bitsOf(low);
    exps |= static_cast<uint32_t>(exponent + 128) << (axis * 8);
    for (uint32_t child = 0; child < count; ++child)
    {
      const float* box = &boxes[(first + child) * 6];
      const float lo = std::max(0.0f, std::floor((box[axis] - low) / scale));
      const float hi = std::min(
          255.0f,
          std::ceil((box[3 + axis] - low) / scale));
      const uint32_t word = axis * 2 + (child >> 2);
      const uint32_t shift = (child & 3) * 8;
      node[8 + word] |= static_cast<uint32_t>(lo) << shift;
      node[14 + word] |= static_cast<uint32_t>(hi) << shift;
    }
  }
  node[3] = exps;
  node[4] = childBase;
  node[5] = primBase;
  node[6] = imask;
  node[7] = count;
}

// Rays traced through an eight wide BVH with a stack and through every
// triangle in turn agree, in a compute pass or in the draw's fragment stage.
void traceBvh(TestingWindow* window, bool inFragment)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (lacksCompute(ctx, 0, 3))
    return;
  rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
  REQUIRE(canvas != nullptr);
  rcp<TextureView> target = ctx.wrapCanvasTexture(canvas.get());
  REQUIRE(target != nullptr);

  // Eight columns of eight triangles, each column a leaf of a binary tree.
  constexpr uint32_t kGroups = 8;
  constexpr uint32_t kPerGroup = 8;
  constexpr uint32_t kTris = kGroups * kPerGroup;
  uint32_t seed = 7;
  auto next = [&seed] {
    seed = seed * 1664525u + 1013904223u;
    return static_cast<float>(seed >> 8) / 16777216.0f;
  };
  std::vector<float> tris(kTris * 12);
  std::vector<float> triBoxes(kTris * 6);
  std::vector<float> groupBoxes(kGroups * 6);
  for (uint32_t group = 0; group < kGroups; ++group)
  {
    float* groupBox = &groupBoxes[group * 6];
    std::fill(groupBox, groupBox + 3, 1e30f);
    std::fill(groupBox + 3, groupBox + 6, -1e30f);
    for (uint32_t i = 0; i < kPerGroup; ++i)
    {
      const uint32_t tri = group * kPerGroup + i;
      float center[3];
      center[0] = static_cast<float>(group) - 4.0f + 0.2f + next() * 0.6f;
      center[1] = next() * 5.0f - 2.5f;
      center[2] = next() * 2.0f - 1.0f;
      float corners[9];
      for (uint32_t corner = 0; corner < 3; ++corner)
      {
        corners[corner * 3] = center[0] + next() - 0.5f;
        corners[corner * 3 + 1] = center[1] + next() * 1.8f - 0.9f;
        corners[corner * 3 + 2] = center[2] + next() * 0.5f - 0.25f;
      }
      for (uint32_t axis = 0; axis < 3; ++axis)
      {
        const float a = corners[axis];
        const float b = corners[3 + axis];
        const float c = corners[6 + axis];
        tris[tri * 12 + axis] = a;
        tris[tri * 12 + 4 + axis] = b - a;
        tris[tri * 12 + 8 + axis] = c - a;
        const float low = std::min(a, std::min(b, c));
        const float high = std::max(a, std::max(b, c));
        triBoxes[tri * 6 + axis] = low;
        triBoxes[tri * 6 + 3 + axis] = high;
        groupBox[axis] = std::min(groupBox[axis], low);
        groupBox[3 + axis] = std::max(groupBox[3 + axis], high);
      }
    }
  }
  // Leaves pair columns four apart, so sibling boxes overlap above them and a
  // ray leaves two nodes on the stack: node 0 over nodes 1 and 2, those over
  // 3 to 6, those over the leaves 7 to 14.
  static constexpr uint32_t kLeafGroup[kGroups] = {0, 4, 1, 5, 2, 6, 3, 7};
  auto unions = [](const std::vector<float>& boxes) {
    std::vector<float> out(boxes.size() / 2);
    for (size_t pair = 0; pair < out.size() / 6; ++pair)
    {
      const float* a = &boxes[pair * 12];
      for (size_t axis = 0; axis < 3; ++axis)
      {
        out[pair * 6 + axis] = std::min(a[axis], a[6 + axis]);
        out[pair * 6 + 3 + axis] = std::max(a[3 + axis], a[9 + axis]);
      }
    }
    return out;
  };
  std::vector<float> leafBoxes(kGroups * 6);
  for (uint32_t leaf = 0; leaf < kGroups; ++leaf)
  {
    std::copy_n(&groupBoxes[kLeafGroup[leaf] * 6], 6, &leafBoxes[leaf * 6]);
  }
  const std::vector<float> pairBoxes = unions(leafBoxes);
  const std::vector<float> halfBoxes = unions(pairBoxes);
  std::vector<uint32_t> nodes(15 * 20);
  writeBvhNode(nodes, 0, halfBoxes, 0, 2, 3, 1, 0);
  for (uint32_t half = 0; half < 2; ++half)
    writeBvhNode(nodes, 1 + half, pairBoxes, half * 2, 2, 3, 3 + half * 2, 0);
  for (uint32_t pair = 0; pair < 4; ++pair)
    writeBvhNode(nodes, 3 + pair, leafBoxes, pair * 2, 2, 3, 7 + pair * 2, 0);
  for (uint32_t leaf = 0; leaf < kGroups; ++leaf)
  {
    const uint32_t first = kLeafGroup[leaf] * kPerGroup;
    writeBvhNode(nodes, 7 + leaf, triBoxes, first, kPerGroup, 0, 0, first);
  }
  rcp<Buffer> nodeBuffer = makeBuffer(
      ctx,
      BufferUsage::storage,
      nodes.data(),
      static_cast<uint32_t>(nodes.size() * sizeof(uint32_t)));
  rcp<Buffer> triBuffer = makeBuffer(
      ctx,
      BufferUsage::storage,
      tris.data(),
      static_cast<uint32_t>(tris.size() * sizeof(float)));
  const std::vector<uint32_t> untraced(16 * 16);
  rcp<Buffer> rays = makeBuffer(
      ctx,
      BufferUsage::storage,
      untraced.data(),
      static_cast<uint32_t>(untraced.size() * sizeof(uint32_t)));

  const Shader shader = bakedShaderAt(ctx, 11);
  const char* fragment = inFragment ? "fs_trace" : "fs_shown";
  rcp<BindGroupLayout> traceLayout, showLayout;
  rcp<ComputePipeline> trace = computePipelineFor(
      ctx,
      shader.moduleFor("cs_trace"),
      shader.physical("cs_trace"),
      traceLayout);
  rcp<Pipeline> show = drawPipelineFor(
      ctx,
      shader.moduleFor("vs_cover"),
      shader.physical("vs_cover"),
      shader.moduleFor(fragment),
      shader.physical(fragment),
      showLayout);
  const BindGroupDesc::StorageEntry scene[] = {
      {0, nodeBuffer.get(), 0, 0},
      {1, triBuffer.get(), 0, 0},
      {2, rays.get(), 0, 0}};
  const BindGroupDesc::StorageEntry traced = {3, rays.get(), 0, 0};
  BindGroupDesc groupDesc;
  groupDesc.layout = traceLayout.get();
  groupDesc.storageBuffers = scene;
  groupDesc.storageBufferCount = 3;
  ctx.clearLastError();
  rcp<BindGroup> traceGroup = ctx.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(traceGroup != nullptr);
  groupDesc.layout = showLayout.get();
  groupDesc.storageBuffers = inFragment ? scene : &traced;
  groupDesc.storageBufferCount = inFragment ? 2 : 1;
  rcp<BindGroup> showGroup = ctx.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << ctx.lastError());
  REQUIRE(showGroup != nullptr);

  beginOreFrame(window, oreGM, renderContext);
  if (!inFragment)
  {
    std::string error;
    auto compute = ctx.beginComputePass({}, &error);
    INFO("beginComputePass: " << error);
    REQUIRE(compute != nullptr);
    compute->setPipeline(trace.get());
    compute->setBindGroup(0, traceGroup.get());
    compute->dispatchWorkgroups(16, 16);
    compute->finish();
  }
  auto pass = ctx.beginRenderPass(clearInto(target.get()));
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

  // Green where both ways hit the same triangle, blue where both miss.
  const std::vector<uint8_t> px = readCanvas(window, canvas.get());
  int hits = 0;
  int misses = 0;
  int others = 0;
  for (size_t at = 0; at < px.size(); at += 4)
  {
    const bool red = px[at] > 2;
    const bool green = px[at + 1] > 253;
    const bool blue = px[at + 2] > 253;
    hits += !red && green && !blue;
    misses += !red && !green && blue;
    others += red || green == blue;
  }
  CHECK(others == 0);
  CHECK(hits >= 64);
  CHECK(misses >= 64);
}

void traceBvhInCompute(TestingWindow* window) { traceBvh(window, false); }
void traceBvhInFragment(TestingWindow* window) { traceBvh(window, true); }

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

// A recorded draw of indices a shader may have written reads them where a
// kernel keeps each to a vertex held, or draws nothing when none could be.
void drawClampedIndices(TestingWindow* window)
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
  const Shader shader = bakedShaderAt(recorder, 21);
  rcp<BindGroupLayout> writeLayout;
  rcp<ComputePipeline> write = computePipelineFor(
      recorder,
      shader.moduleFor("cs_indices"),
      shader.physical("cs_indices"),
      writeLayout);
  ore::VertexAttribute corner{};
  corner.format = VertexFormat::float2;
  VertexBufferLayout layout{};
  layout.stride = 2 * sizeof(float);
  layout.attributes = &corner;
  layout.attributeCount = 1;
  rcp<Pipeline> draw = drawPipelineFor(
      recorder,
      shader.moduleFor("vs_corner"),
      shader.physical("vs_corner"),
      shader.moduleFor("fs_plain"),
      shader.physical("fs_plain"),
      nullptr,
      0,
      TextureFormat::rgba8unorm,
      &layout);

  // Three vertices that fill nothing, then three that fill the viewport.
  const float corners[12] = {0, 0, 0, 0, 0, 0, -1, -1, 3, -1, -1, 3};
  constexpr uint32_t kVertices = 6;
  const uint32_t kFar[3] = {3, 4, 5};
  rcp<Buffer> vertices = makeBuffer(
      recorder,
      BufferUsage::vertex,
      corners,
      sizeof(corners));
  // Zeros until cs_indices writes its twelve.
  constexpr uint32_t kIndices = 12;
  const uint32_t none[kIndices] = {};
  BufferDesc indicesDesc{};
  indicesDesc.usage = BufferUsage::storage;
  indicesDesc.extraUsage = bufferUsageBit(BufferUsage::index);
  indicesDesc.size = sizeof(none);
  indicesDesc.data = none;
  rcp<Buffer> wide = recorder.makeBuffer(indicesDesc);
  INFO("makeBuffer: " << recorder.lastError());
  REQUIRE(wide != nullptr);
  // A triangle from the second half of a word that ends past every vertex,
  // then one for a base of -4.
  const uint16_t halves[8] = {9, 3, 4, 65535, 7, 8, 9, 0};
  indicesDesc.size = sizeof(halves);
  indicesDesc.data = halves;
  rcp<Buffer> narrow = recorder.makeBuffer(indicesDesc);
  REQUIRE(narrow != nullptr);
  // Its last triangle is past the first row of the kernel's dispatch.
  constexpr uint32_t kLong = 200001;
  std::vector<uint32_t> many(kLong);
  std::copy_n(std::begin(kFar), 3, many.end() - 3);
  indicesDesc.size = kLong * sizeof(uint32_t);
  indicesDesc.data = many.data();
  rcp<Buffer> rows = recorder.makeBuffer(indicesDesc);
  REQUIRE(rows != nullptr);
  const uint32_t asked[15] =
      {3, 1, 3, 0, 0, 3, 1, 10, 0, 0, 3, 1, kLong - 3, 0, 0};
  BufferDesc argsDesc{};
  argsDesc.usage = BufferUsage::storage;
  argsDesc.extraUsage = bufferUsageBit(BufferUsage::indirect);
  argsDesc.size = sizeof(asked);
  argsDesc.data = asked;
  rcp<Buffer> args = recorder.makeBuffer(argsDesc);
  REQUIRE(args != nullptr);
  const BindGroupDesc::StorageEntry written[] = {{2, wide.get(), 0, 0}};
  rcp<BindGroup> writes = storageGroup(recorder, writeLayout, written, 1);

  constexpr uint32_t kBack = static_cast<uint32_t>(-4);
  constexpr uint32_t kLast = UINT32_MAX;
  struct Draw
  {
    Buffer* indices;
    IndexFormat format;
    // A script's arguments, or where a shader's are in `args`.
    bool given;
    uint32_t words[5];
    uint32_t offset;
    // Whether the far triangle fills its column once the indices are written.
    bool drawn;
    uint32_t instances = DrawLimits::kUnbounded;
  };
  const Draw kDraws[] = {
      {wide.get(), IndexFormat::uint32, true, {3, 1, 0, 0, 0}, 0, true},
      // The index past every vertex names the last.
      {wide.get(), IndexFormat::uint32, true, {3, 1, 3, 0, 0}, 0, true},
      {wide.get(), IndexFormat::uint32, true, {3, 1, 6, 3, 0}, 0, true},
      {wide.get(), IndexFormat::uint32, true, {3, 1, 9, kBack, 0}, 0, true},
      // Each index below the base names the first vertex.
      {wide.get(), IndexFormat::uint32, true, {3, 1, 6, kBack, 0}, 0, false},
      // No index names a vertex from a base past them all.
      {wide.get(),
       IndexFormat::uint32,
       true,
       {3, 1, 0, kVertices, 0},
       0,
       false},
      {wide.get(), IndexFormat::uint32, false, {}, 0, true},
      // Its arguments read past the indices held.
      {wide.get(), IndexFormat::uint32, false, {}, 20, false},
      {narrow.get(), IndexFormat::uint16, true, {3, 1, 1, 0, 0}, 0, true},
      {narrow.get(), IndexFormat::uint16, true, {3, 1, 4, kBack, 0}, 0, true},
      // More instances than a buffer stepped by them holds.
      {wide.get(), IndexFormat::uint32, true, {3, 2, 0, 0, 0}, 0, false, 1},
      {rows.get(), IndexFormat::uint32, false, {}, 40, true},
      // No buffer is stepped by instances, so the last instance of all draws.
      {wide.get(), IndexFormat::uint32, true, {3, 1, 0, 0, kLast}, 0, true},
  };
  constexpr int kColumn = kSize / static_cast<int>(std::size(kDraws));

  // Before the indices are written, as they are, and into the same places
  // again.
  for (int frame = 0; frame < 3; ++frame)
  {
    beginOreFrame(window, oreGM, renderContext);
    ctx.clearLastError();
    recorder.clearLastError();
    if (frame == 1)
    {
      auto computePass = recorder.beginComputePass({});
      REQUIRE(computePass != nullptr);
      computePass->setPipeline(write.get());
      computePass->setBindGroup(0, writes.get());
      computePass->dispatchWorkgroups(1);
      computePass->finish();
    }
    auto pass = recorder.beginRenderPass(clearInto(target.get()));
    REQUIRE(pass != nullptr);
    pass->setPipeline(draw.get());
    pass->setVertexBuffer(0, vertices.get());
    const uint32_t beyond[5] = {3, 1, kIndices - 2, 0, 0};
    CHECK(
        recorder
            .boundIndexedDraw(
                pass.get(),
                IndexRange{wide.get(), IndexFormat::uint32, 0, kIndices},
                nullptr,
                0,
                beyond,
                DrawLimits{})
            .indices == nullptr);
    CHECK(recorder.lastError() == "the draw reads past the index buffer");
    recorder.clearLastError();
    for (uint32_t i = 0; i < std::size(kDraws); ++i)
    {
      const Draw& d = kDraws[i];
      pass->setViewport(i * kColumn, 0, kColumn, kSize);
      pass->setScissorRect(i * kColumn, 0, kColumn, kSize);
      const uint32_t held = d.indices->size() / indexFormatSize(d.format);
      DrawLimits limits;
      limits.instances = d.instances;
      limits.vertices = kVertices;
      const IndirectDrawBounds::Clamped clamped = recorder.boundIndexedDraw(
          pass.get(),
          IndexRange{d.indices, d.format, 0, held},
          d.given ? nullptr : args.get(),
          d.offset,
          d.given ? d.words : nullptr,
          limits);
      INFO("check: " << recorder.lastError());
      REQUIRE(clamped.indices != nullptr);
      pass->setIndexBuffer(clamped.indices, d.format);
      pass->drawIndexedIndirect(
          clamped.arguments.buffer,
          clamped.arguments.offset);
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
      const Draw& d = kDraws[i];
      // Only the wide buffer waits for a dispatch to write its indices.
      const bool drawn = d.drawn && (frame > 0 || d.indices != wide.get());
      const uint8_t seen[3] = {0, static_cast<uint8_t>(drawn ? 255 : 0), 0};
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

bool readsNoBuffers(Context& ctx)
{
  if (ctx.features().bufferReadback)
    return false;
  WARN("this device reads no buffers back; skipping");
  return true;
}

// Asks for all of `from` in a frame that is open, after its passes.
rcp<BufferRead> readWhole(ReadbackFrames& frames, Buffer* from)
{
  Context& make = frames.make();
  BufferDesc desc{};
  desc.usage = BufferUsage::readback;
  desc.size = from->size();
  rcp<Buffer> back = make.makeBuffer(desc);
  REQUIRE(back != nullptr);
  std::string error;
  const bool copied = make.copyBufferToBuffer(
      from,
      0,
      back.get(),
      0,
      from->size(),
      &error);
  INFO("copyBufferToBuffer: " << error);
  REQUIRE(copied);
  auto read = make_rcp<BufferRead>();
  REQUIRE(make.readBuffer(back.get(), 0, from->size(), read, &error));
  return read;
}

std::vector<uint32_t> wordsOf(ReadbackFrames& frames, BufferRead& read)
{
  const std::vector<uint8_t> bytes = frames.bytesOf(read);
  std::vector<uint32_t> words(bytes.size() / sizeof(uint32_t));
  memcpy(words.data(), bytes.data(), words.size() * sizeof(uint32_t));
  return words;
}

// Sixty-four invocations in eight workgroups use every atomic builtin on one
// buffer, and each workgroup counts its own in an atomic it shares.
void countWithAtomics(TestingWindow* window, bool recorded)
{
  ReadbackFrames frames(window, recorded);
  Context& ctx = frames.ctx;
  if (lacksCompute(ctx) || readsNoBuffers(ctx))
    return;
  Context& make = frames.make();
  const Shader shader = bakedShaderAt(make, 23);
  rcp<BindGroupLayout> layout;
  rcp<ComputePipeline> pipeline = computePipelineFor(
      make,
      shader.computeModule(),
      shader.compute,
      layout);
  enum
  {
    hits,
    sum,
    most,
    least,
    bits,
    parity,
    kept,
    owed,
    swapped,
    was,
    traded,
    groups,
    wordCount = groups + 8,
  };
  uint32_t start[wordCount] = {};
  start[least] = 0xffffffffu;
  start[kept] = 0xffffffffu;
  rcp<Buffer> tally = makeBuffer(
      make,
      BufferUsage::storage,
      start,
      sizeof(start));
  const BindGroupDesc::StorageEntry bound[] = {{0, tally.get(), 0, 0}};
  rcp<BindGroup> group = storageGroup(make, layout, bound, 1);

  std::string error;
  frames.begin();
  auto pass = make.beginComputePass({}, &error);
  INFO("beginComputePass: " << error);
  REQUIRE(pass != nullptr);
  pass->setPipeline(pipeline.get());
  pass->setBindGroup(0, group.get());
  pass->dispatchWorkgroups(8);
  pass->finish();
  rcp<BufferRead> read = readWhole(frames, tally.get());
  frames.endFrame();
  const std::vector<uint32_t> words = wordsOf(frames, *read);
  REQUIRE(words.size() == wordCount);
  uint32_t allParity = 0;
  for (uint32_t i = 0; i < 64; ++i)
    allParity ^= i * 2654435761u;
  CHECK(words[hits] == 64);
  CHECK(words[sum] == 2016);
  CHECK(words[most] == 63);
  CHECK(words[least] == 5);
  CHECK(words[bits] == 0xffffffffu);
  CHECK(words[parity] == allParity);
  CHECK(words[kept] == 0xffffff00u);
  CHECK(static_cast<int32_t>(words[owed]) == -2016);
  CHECK(words[swapped] == 10);
  CHECK(words[was] == 9);
  CHECK(words[traded] == 77);
  for (uint32_t g = 0; g < 8; ++g)
  {
    INFO("workgroup " << g);
    CHECK(words[groups + g] == 36);
  }
  frames.drain();
}

void countWithAtomicsAtOnce(TestingWindow* window)
{
  countWithAtomics(window, false);
}
void countWithAtomicsRecorded(TestingWindow* window)
{
  countWithAtomics(window, true);
}

// Four dispatches of one pass, each with its uniform block picked by a
// dynamic offset, fill a buffer four words at a time.
void fillByDynamicOffsets(TestingWindow* window, bool recorded)
{
  ReadbackFrames frames(window, recorded);
  Context& ctx = frames.ctx;
  if (lacksCompute(ctx) || readsNoBuffers(ctx))
    return;
  Context& make = frames.make();
  const Shader shader = bakedShaderAt(make, 24);
  const uint32_t dynamic[] = {0};
  rcp<BindGroupLayout> layout = makeBindGroupLayoutFromBindingMap(
      make,
      bindingMapForComputeEntry(shader.computeModule(), shader.compute.c_str()),
      0,
      dynamic,
      1);
  REQUIRE(layout != nullptr);
  BindGroupLayout* layouts[] = {layout.get()};
  ComputePipelineDesc pipelineDesc;
  pipelineDesc.module = shader.computeModule();
  pipelineDesc.entryPoint = shader.compute.c_str();
  pipelineDesc.bindGroupLayouts = layouts;
  pipelineDesc.bindGroupLayoutCount = 1;
  std::string error;
  rcp<ComputePipeline> pipeline = make.makeComputePipeline(
      pipelineDesc,
      &error);
  INFO("makeComputePipeline: " << error);
  REQUIRE(pipeline != nullptr);

  const uint32_t step = ctx.features().minUniformBufferOffsetAlignment;
  const uint32_t scales[4] = {3, 5, 7, 11};
  std::vector<uint32_t> blocks(step);
  for (uint32_t block = 0; block < 4; ++block)
  {
    blocks[block * step / 4] = block * 4;
    blocks[block * step / 4 + 1] = scales[block];
  }
  rcp<Buffer> picks = makeBuffer(
      make,
      BufferUsage::uniform,
      blocks.data(),
      step * 4);
  rcp<Buffer> filled = makeBuffer(
      make,
      BufferUsage::storage,
      nullptr,
      16 * sizeof(uint32_t));
  const BindGroupDesc::UBOEntry uniforms[] = {{0, picks.get(), 0, 16}};
  const BindGroupDesc::StorageEntry storage[] = {{1, filled.get(), 0, 0}};
  BindGroupDesc groupDesc;
  groupDesc.layout = layout.get();
  groupDesc.ubos = uniforms;
  groupDesc.uboCount = 1;
  groupDesc.storageBuffers = storage;
  groupDesc.storageBufferCount = 1;
  rcp<BindGroup> group = make.makeBindGroup(groupDesc);
  INFO("makeBindGroup: " << make.lastError());
  REQUIRE(group != nullptr);

  frames.begin();
  auto pass = make.beginComputePass({}, &error);
  INFO("beginComputePass: " << error);
  REQUIRE(pass != nullptr);
  pass->setPipeline(pipeline.get());
  // Out of order, so a block is not right by being the next one along.
  for (uint32_t block : {2u, 0u, 3u, 1u})
  {
    const uint32_t offset = block * step;
    pass->setBindGroup(0, group.get(), &offset, 1);
    pass->dispatchWorkgroups(1);
  }
  pass->finish();
  rcp<BufferRead> read = readWhole(frames, filled.get());
  frames.endFrame();
  const std::vector<uint32_t> words = wordsOf(frames, *read);
  REQUIRE(words.size() == 16);
  for (uint32_t i = 0; i < 16; ++i)
  {
    INFO("word " << i);
    CHECK(words[i] == i * scales[i / 4] + 1);
  }
  frames.drain();
}

void fillByDynamicOffsetsAtOnce(TestingWindow* window)
{
  fillByDynamicOffsets(window, false);
}
void fillByDynamicOffsetsRecorded(TestingWindow* window)
{
  fillByDynamicOffsets(window, true);
}

// Exact for the values the format fixtures store, which need no rounding.
uint16_t halfOf(float value)
{
  uint32_t bits;
  memcpy(&bits, &value, sizeof(bits));
  const uint16_t sign = static_cast<uint16_t>((bits >> 16) & 0x8000);
  if ((bits & 0x7fffffff) == 0)
    return sign;
  const uint32_t exponent = ((bits >> 23) & 0xff) - 127 + 15;
  return static_cast<uint16_t>(
      sign | (exponent << 10) | ((bits >> 13) & 0x3ff));
}

// The sixteen texels the format fixtures store to a texture of `format`.
std::vector<uint8_t> storedTexels(TextureFormat format)
{
  std::vector<uint8_t> texels;
  auto put = [&](const void* data, size_t size) {
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    texels.insert(texels.end(), bytes, bytes + size);
  };
  for (uint32_t n = 0; n < 16; ++n)
  {
    const float f = static_cast<float>(n);
    switch (format)
    {
      case TextureFormat::rgba8unorm:
      {
        const uint8_t texel[] = {
            static_cast<uint8_t>(n * 17),
            static_cast<uint8_t>(255 - n * 17),
            51,
            255};
        put(texel, sizeof(texel));
        break;
      }
      case TextureFormat::rgba8snorm:
      {
        const int8_t texel[] =
            {static_cast<int8_t>(static_cast<int>(n) * 8 - 60), 127, -127, 1};
        put(texel, sizeof(texel));
        break;
      }
      case TextureFormat::rgba16float:
      {
        const uint16_t texel[] =
            {halfOf(f * 0.5f), halfOf(-f - 1.f), halfOf(1024.f), halfOf(0.25f)};
        put(texel, sizeof(texel));
        break;
      }
      case TextureFormat::rgba32float:
      {
        const float texel[] = {f * 0.125f, -f * 1000.f - 1.f, 16777216.f, 0.1f};
        put(texel, sizeof(texel));
        break;
      }
      case TextureFormat::rg32float:
      {
        const float texel[] = {f + 0.5f, -0.75f};
        put(texel, sizeof(texel));
        break;
      }
      case TextureFormat::r32float:
      {
        const float texel = f * 3.f - 1.5f;
        put(&texel, sizeof(texel));
        break;
      }
      case TextureFormat::r32uint:
      {
        const uint32_t texel = n * 1000001u + 7u;
        put(&texel, sizeof(texel));
        break;
      }
      case TextureFormat::rg32uint:
      {
        const uint32_t texel[] = {n, 0xffffffffu - n};
        put(texel, sizeof(texel));
        break;
      }
      default:
      {
        REQUIRE(format == TextureFormat::rgba8uint);
        const uint8_t texel[] = {
            static_cast<uint8_t>(n * 16),
            static_cast<uint8_t>(255 - n),
            1,
            254};
        put(texel, sizeof(texel));
        break;
      }
    }
  }
  return texels;
}

// What a shader loads from one of storedTexels' texels, as four floats or
// four integers. The channels a format lacks load 0, 0 and 1.
void loadedTexel(TextureFormat format, const uint8_t* texel, void* out)
{
  float floats[4] = {0, 0, 0, 1};
  uint32_t integers[4] = {0, 0, 0, 1};
  switch (format)
  {
    case TextureFormat::rgba8unorm:
      for (int c = 0; c < 4; ++c)
        floats[c] = texel[c] / 255.f;
      break;
    case TextureFormat::rgba8snorm:
      for (int c = 0; c < 4; ++c)
        floats[c] = static_cast<int8_t>(texel[c]) / 127.f;
      break;
    case TextureFormat::rgba16float:
      for (int c = 0; c < 4; ++c)
      {
        uint16_t half;
        memcpy(&half, texel + c * 2, sizeof(half));
        const float magnitude = std::ldexp(
            static_cast<float>((half & 0x3ff) | 0x400),
            ((half >> 10) & 0x1f) - 25);
        floats[c] = (half & 0x8000) != 0 ? -magnitude : magnitude;
        if ((half & 0x7fff) == 0)
          floats[c] = 0;
      }
      break;
    case TextureFormat::rgba32float:
      memcpy(floats, texel, 4 * sizeof(float));
      break;
    case TextureFormat::rg32float:
      memcpy(floats, texel, 2 * sizeof(float));
      break;
    case TextureFormat::r32float:
      memcpy(floats, texel, sizeof(float));
      break;
    case TextureFormat::r32uint:
      memcpy(integers, texel, sizeof(uint32_t));
      break;
    case TextureFormat::rg32uint:
      memcpy(integers, texel, 2 * sizeof(uint32_t));
      break;
    default:
      for (int c = 0; c < 4; ++c)
        integers[c] = texel[c];
      break;
  }
  const bool whole = format == TextureFormat::r32uint ||
                     format == TextureFormat::rg32uint ||
                     format == TextureFormat::rgba8uint;
  memcpy(out, whole ? static_cast<const void*>(integers) : floats, 16);
}

// Every storage format: a kernel stores to a texture that is then read back
// as bytes, and another loads from an uploaded one into a buffer.
void storeAndLoadFormats(
    TestingWindow* window,
    bool recorded,
    bool readsSnorm = true)
{
  ReadbackFrames frames(window, recorded);
  Context& ctx = frames.ctx;
  if (lacksCompute(ctx) || readsNoBuffers(ctx))
    return;
  if (!ctx.features().storageTextures)
  {
    WARN("no storage textures on this backend yet; skipping");
    return;
  }
  const bool readsBytes = ctx.features().textureReadback;
  const bool loads = ctx.features().storageTextureRead;
  if (!readsBytes)
    WARN("this device reads no textures back; skipping the stored bytes");
  if (!loads)
    WARN("no read storage textures on this backend; skipping the loads");
  Context& make = frames.make();
  constexpr uint32_t kSide = 4;
  struct File
  {
    size_t shader;
    TextureFormat formats[3];
  };
  const File files[] = {
      {25,
       {TextureFormat::rgba8unorm,
        TextureFormat::rgba8snorm,
        TextureFormat::rgba16float}},
      {26,
       {TextureFormat::rgba32float,
        TextureFormat::rg32float,
        TextureFormat::r32float}},
      {27,
       {TextureFormat::r32uint,
        TextureFormat::rg32uint,
        TextureFormat::rgba8uint}},
  };
  std::string error;
  for (const File& file : files)
  {
    const Shader shader = bakedShaderAt(make, file.shader);
    rcp<BindGroupLayout> storeLayout, loadLayout;
    rcp<ComputePipeline> store = computePipelineFor(
        make,
        shader.moduleFor("cs_store"),
        shader.physical("cs_store"),
        storeLayout);
    rcp<ComputePipeline> load;
    if (loads)
    {
      load = computePipelineFor(
          make,
          shader.moduleFor("cs_load"),
          shader.physical("cs_load"),
          loadLayout);
    }

    rcp<ore::Texture> stored[3];
    rcp<TextureView> storedViews[3], uploadedViews[3];
    std::vector<uint8_t> texels[3];
    BindGroupDesc::TexEntry storeEntries[3], loadEntries[3];
    for (uint32_t k = 0; k < 3; ++k)
    {
      INFO("format " << static_cast<int>(file.formats[k]));
      texels[k] = storedTexels(file.formats[k]);
      TextureDesc desc{};
      desc.width = kSide;
      desc.height = kSide;
      desc.format = file.formats[k];
      desc.type = TextureType::texture2D;
      desc.storageBinding = true;
      desc.numMipmaps = 1;
      desc.sampleCount = 1;
      stored[k] = make.makeTexture(desc);
      INFO("makeTexture: " << make.lastError());
      REQUIRE(stored[k] != nullptr);
      rcp<ore::Texture> uploaded = make.makeTexture(desc);
      REQUIRE(uploaded != nullptr);
      TextureDataDesc data{};
      data.data = texels[k].data();
      data.dataSize = static_cast<uint32_t>(texels[k].size());
      data.bytesPerRow = data.dataSize / kSide;
      data.rowsPerImage = kSide;
      data.width = kSide;
      data.height = kSide;
      data.depth = 1;
      const bool sent = uploaded->upload(data, &error);
      INFO("upload: " << error);
      REQUIRE(sent);
      TextureViewDesc viewDesc{};
      viewDesc.texture = stored[k].get();
      storedViews[k] = make.makeTextureView(viewDesc);
      REQUIRE(storedViews[k] != nullptr);
      viewDesc.texture = uploaded.get();
      uploadedViews[k] = make.makeTextureView(viewDesc);
      REQUIRE(uploadedViews[k] != nullptr);
      storeEntries[k] = {k, storedViews[k].get()};
      loadEntries[k] = {3 + k, uploadedViews[k].get()};
    }
    BindGroupDesc storeDesc;
    storeDesc.layout = storeLayout.get();
    storeDesc.textures = storeEntries;
    storeDesc.textureCount = 3;
    rcp<BindGroup> storeGroup = make.makeBindGroup(storeDesc);
    INFO("makeBindGroup: " << make.lastError());
    REQUIRE(storeGroup != nullptr);
    rcp<Buffer> loaded;
    rcp<BindGroup> loadGroup;
    if (loads)
    {
      loaded = makeBuffer(make, BufferUsage::storage, nullptr, 48 * 16);
      const BindGroupDesc::StorageEntry storage[] = {{6, loaded.get(), 0, 0}};
      BindGroupDesc loadDesc;
      loadDesc.layout = loadLayout.get();
      loadDesc.textures = loadEntries;
      loadDesc.textureCount = 3;
      loadDesc.storageBuffers = storage;
      loadDesc.storageBufferCount = 1;
      loadGroup = make.makeBindGroup(loadDesc);
      INFO("makeBindGroup: " << make.lastError());
      REQUIRE(loadGroup != nullptr);
    }

    frames.begin();
    auto pass = make.beginComputePass({}, &error);
    INFO("beginComputePass: " << error);
    REQUIRE(pass != nullptr);
    // Loads first, as a load bound where the stores were would read the same
    // texels.
    if (loads)
    {
      pass->setPipeline(load.get());
      pass->setBindGroup(0, loadGroup.get());
      pass->dispatchWorkgroups(1);
    }
    pass->setPipeline(store.get());
    pass->setBindGroup(0, storeGroup.get());
    pass->dispatchWorkgroups(1);
    pass->finish();
    rcp<BufferRead> storedReads[3];
    for (uint32_t k = 0; readsBytes && k < 3; ++k)
    {
      if (!readsSnorm && file.formats[k] == TextureFormat::rgba8snorm)
        continue;
      const uint32_t rowBytes = static_cast<uint32_t>(texels[k].size()) / kSide;
      BufferDesc backDesc{};
      backDesc.usage = BufferUsage::readback;
      backDesc.size = 256 * (kSide - 1) + rowBytes;
      rcp<Buffer> back = make.makeBuffer(backDesc);
      REQUIRE(back != nullptr);
      const bool copied = make.copyTextureToBuffer(
          {stored[k].get()},
          {kSide, kSide, 1},
          back.get(),
          {0, 256, 0},
          &error);
      INFO("copyTextureToBuffer: " << error);
      REQUIRE(copied);
      storedReads[k] = make_rcp<BufferRead>();
      REQUIRE(
          make.readBuffer(back.get(), 0, back->size(), storedReads[k], &error));
    }
    rcp<BufferRead> loadedRead;
    if (loads)
      loadedRead = readWhole(frames, loaded.get());
    frames.endFrame();

    for (uint32_t k = 0; readsBytes && k < 3; ++k)
    {
      INFO("stored format " << static_cast<int>(file.formats[k]));
      if (storedReads[k] == nullptr)
        continue;
      const std::vector<uint8_t> bytes = frames.bytesOf(*storedReads[k]);
      const size_t rowBytes = texels[k].size() / kSide;
      REQUIRE(bytes.size() == 256 * (kSide - 1) + rowBytes);
      for (uint32_t y = 0; y < kSide; ++y)
      {
        INFO("row " << y);
        CHECK(
            std::vector<uint8_t>(
                bytes.begin() + y * 256,
                bytes.begin() + y * 256 + rowBytes) ==
            std::vector<uint8_t>(
                texels[k].begin() + y * rowBytes,
                texels[k].begin() + (y + 1) * rowBytes));
      }
    }
    if (loads)
    {
      const std::vector<uint8_t> bytes = frames.bytesOf(*loadedRead);
      REQUIRE(bytes.size() == 48 * 16);
      const bool whole = file.formats[0] == TextureFormat::r32uint;
      for (uint32_t k = 0; k < 3; ++k)
      {
        INFO("loaded format " << static_cast<int>(file.formats[k]));
        const size_t texelBytes = texels[k].size() / 16;
        for (uint32_t n = 0; n < 16; ++n)
        {
          INFO("texel " << n);
          uint8_t want[16];
          loadedTexel(file.formats[k], &texels[k][n * texelBytes], want);
          const uint8_t* got = &bytes[(k * 16 + n) * 16];
          for (int c = 0; c < 4; ++c)
          {
            INFO("channel " << c);
            if (whole)
            {
              uint32_t wantWord, gotWord;
              memcpy(&wantWord, want + c * 4, 4);
              memcpy(&gotWord, got + c * 4, 4);
              CHECK(gotWord == wantWord);
            }
            else
            {
              float wantFloat, gotFloat;
              memcpy(&wantFloat, want + c * 4, 4);
              memcpy(&gotFloat, got + c * 4, 4);
              CHECK(std::abs(gotFloat - wantFloat) <= 1e-6f);
            }
          }
        }
      }
    }
  }
  frames.drain();
}

void storeAndLoadFormatsAtOnce(TestingWindow* window)
{
  storeAndLoadFormats(window, false);
}
void storeAndLoadFormatsRecorded(TestingWindow* window)
{
  storeAndLoadFormats(window, true);
}

// GL reads no snorm texture back.
void storeAndLoadFormatsOnGL(TestingWindow* window)
{
  storeAndLoadFormats(window, false, false);
}
void storeAndLoadFormatsRecordedOnGL(TestingWindow* window)
{
  storeAndLoadFormats(window, true, false);
}

// One recorded pass writes the counts and dispatches by them, so replay runs
// the indirect dispatch.
void dispatchByRecordedCounts(TestingWindow* window)
{
  ReadbackFrames frames(window, true);
  Context& ctx = frames.ctx;
  if (lacksCompute(ctx) || readsNoBuffers(ctx))
    return;
  if (!ctx.features().indirectDispatch)
  {
    WARN("this device dispatches from no counts buffer; skipping");
    return;
  }
  Context& make = frames.make();
  const Shader shader = bakedShaderAt(make, 7);
  rcp<BindGroupLayout> askLayout, ranLayout;
  rcp<ComputePipeline> ask = computePipelineFor(
      make,
      shader.moduleFor("cs_ask"),
      shader.physical("cs_ask"),
      askLayout);
  rcp<ComputePipeline> ran = computePipelineFor(
      make,
      shader.moduleFor("cs_ran"),
      shader.physical("cs_ran"),
      ranLayout);
  BufferDesc countsDesc{};
  countsDesc.usage = BufferUsage::storage;
  countsDesc.extraUsage = bufferUsageBit(BufferUsage::indirect);
  countsDesc.size = 4 * sizeof(uint32_t);
  rcp<Buffer> counts = make.makeBuffer(countsDesc);
  INFO("makeBuffer: " << make.lastError());
  REQUIRE(counts != nullptr);
  const uint32_t unmarked[8] = {};
  rcp<Buffer> marks = makeBuffer(
      make,
      BufferUsage::storage,
      unmarked,
      sizeof(unmarked));
  const BindGroupDesc::StorageEntry asked[] = {{0, counts.get(), 0, 0}};
  const BindGroupDesc::StorageEntry marked[] = {{1, marks.get(), 0, 0}};
  rcp<BindGroup> askGroup = storageGroup(make, askLayout, asked, 1);
  rcp<BindGroup> ranGroup = storageGroup(make, ranLayout, marked, 1);

  std::string error;
  frames.begin();
  auto pass = make.beginComputePass({}, &error);
  INFO("beginComputePass: " << error);
  REQUIRE(pass != nullptr);
  pass->setPipeline(ask.get());
  pass->setBindGroup(0, askGroup.get());
  pass->dispatchWorkgroups(1);
  pass->setPipeline(ran.get());
  pass->setBindGroup(0, ranGroup.get());
  pass->dispatchWorkgroupsIndirect(counts.get(), sizeof(uint32_t));
  pass->finish();
  rcp<BufferRead> read = readWhole(frames, marks.get());
  frames.endFrame();
  // 3 by 2 by 1 workgroups each leave their counts.
  CHECK(
      wordsOf(frames, *read) ==
      std::vector<uint32_t>{321, 321, 321, 321, 321, 321, 0, 0});
  frames.drain();
}

// Kept past the window, to see what its device left of it.
rcp<BufferRead> s_leftWaiting;

// A read is asked in the last frame a device gets.
void leaveAReadWaiting(TestingWindow* window)
{
  ReadbackFrames frames(window, false);
  Context& ctx = frames.ctx;
  if (lacksCompute(ctx) || readsNoBuffers(ctx))
    return;
  const uint32_t words[4] = {1, 2, 3, 4};
  rcp<Buffer> from = makeBuffer(
      ctx,
      BufferUsage::storage,
      words,
      sizeof(words));
  frames.begin();
  s_leftWaiting = readWhole(frames, from.get());
  frames.endFrame();
}

// True when a device ran: its read then came back whole or failed.
bool readSettlesWithItsDevice(int ran)
{
  rcp<BufferRead> read = std::move(s_leftWaiting);
  if (ran == 0 || read == nullptr)
    return false;
  // Metal settles a read from the thread its command buffers complete on, a
  // browser from its event loop.
  for (int ms = 0; ms < 5000 && read->state() == BufferRead::State::pending;
       ++ms)
  {
#ifdef __EMSCRIPTEN__
    emscripten_sleep(1);
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
  }
  CHECK(read->state() != BufferRead::State::pending);
  if (read->state() == BufferRead::State::done)
    CHECK(read->take().size() == 16);
  return true;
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
#endif // ORE_TEST_COMPUTE
} // namespace

TEST_CASE("ore's own resources stay out of a creation observer", "[ore]")
{
  struct Counting : ore::cmd::CreationObserver
  {
    int made = 0;
    int layouts = 0;
    void onShaderAsset(const ShaderAsset&, const std::vector<RstbEntryView>&)
        override
    {
      made++;
    }
    void onShaderModule(const ShaderModule*, const ShaderModuleDesc&) override
    {
      made++;
    }
    void onBindGroupLayout(const BindGroupLayout*, const BindGroupLayoutDesc&)
        override
    {
      layouts++;
    }
    void onComputePipeline(const ComputePipeline*, const ComputePipelineDesc&)
        override
    {
      made++;
    }
    void onBindGroup(const BindGroup*, const BindGroupDesc&) override
    {
      made++;
    }
  } observer;
  ReplayCaps caps;
  caps.shaderTarget = ShaderTarget::msl;
  ore::cmd::DeferredOreContext ctx(caps);
  BufferDesc argsDesc{};
  argsDesc.usage = BufferUsage::storage;
  argsDesc.size = 16;
  rcp<Buffer> args = ctx.makeBuffer(argsDesc);
  REQUIRE(args != nullptr);

  ore::cmd::setCreationObserver(&observer);
  DispatchBounds dispatches;
  const bool dispatchBound = dispatches.prepare(ctx);
  IndirectDrawBounds draws;
  const bool drawBound = draws.reserve(ctx, nullptr, args.get(), 0, {})
                             .buffer != nullptr;
  const int madeByOre = observer.made;
  ShaderAsset asset;
  const bool decoded = decodeBareRstb(
      asset,
      ore_compute_shaders::kShaderData,
      ore_compute_shaders::kShaderOffsets[1]);
  const bool visited = visitShaderAssetModules(
      ShaderTarget::msl,
      asset,
      [&](const ShaderModuleDesc& desc,
          uint32_t,
          uint32_t,
          const std::vector<RstbEntryView>&) {
        return ctx.makeShaderModule(desc) != nullptr;
      });
  ore::cmd::setCreationObserver(nullptr);

  CHECK(dispatchBound);
  CHECK(drawBound);
  CHECK(madeByOre == 0);
  // One a kernel, as scripts share layouts with them.
  CHECK(observer.layouts == 2);
  CHECK(decoded);
  CHECK(visited);
  CHECK(observer.made == 2);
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

TEST_CASE("ore metal draws vertices a dispatch wrote", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, drawComputedVertices) == 0)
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

TEST_CASE("ore metal draws from nine textures of one bind group", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, drawFromNineTextures) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal samples a canvas an earlier pass drew", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, sampleACanvasAPassDrew) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal samples a canvas the renderer drew", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, sampleACanvasTheRendererDrew) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal computes from canvases the renderer drew", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, computeFromCanvasesTheRendererDrew) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE(
    "ore metal draws from a ninth uniform buffer and a ninth sampler",
    "[ore]")
{
  if (ore_test::runOnBackends(kMetal, drawFromNinthRegisters) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE(
    "ore metal draws from the thirteenth uniform buffer of a shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kMetal, drawFromThirteenthUniform) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE(
    "ore metal draws from the seventeenth sampler of a shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kMetal, drawFromSeventeenthSampler) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE(
    "ore metal draws from the thirty first buffer of a shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kMetal, drawFromThirtyFirstBuffer) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE(
    "ore metal samples a texture through each stage's own sampler",
    "[ore]")
{
  if (ore_test::runOnBackends(kMetal, sampleThroughEachStagesSampler) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE(
    "ore metal draws from files that number a shared uniform differently",
    "[ore]")
{
  if (ore_test::runOnBackends(kMetal, drawFromFilesNumberedApart) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE(
    "ore metal computes through a layout from another shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kMetal, computeThroughBorrowedLayout) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal computes through each sampler of one texture", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, computeThroughEachSampler) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal reads a layer and a cube face through 2d views", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, sampleLayersThrough2DViews) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal copies texels between textures", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, copyTexturesAtOnce) == 0)
    WARN("Metal is not available headless; skipping");
  ore_test::runOnBackends(kMetal, copyTexturesRecorded);
}

TEST_CASE("ore metal uploads to a texture in call order", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, uploadBetweenPassesAtOnce) == 0)
    WARN("Metal is not available headless; skipping");
  ore_test::runOnBackends(kMetal, uploadBetweenPassesRecorded);
}

TEST_CASE("ore metal uploads compressed blocks in rows", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, uploadCompressedAtOnce) == 0)
    WARN("Metal is not available headless; skipping");
  ore_test::runOnBackends(kMetal, uploadCompressedRecorded);
}

TEST_CASE("ore metal reads buffers back", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, readBuffersBackAtOnce) == 0)
    WARN("Metal is not available headless; skipping");
  ore_test::runOnBackends(kMetal, readBuffersBackRecorded);
}

TEST_CASE("ore metal reads each format back as uploaded", "[ore]")
{
  ore_test::runOnBackends(kMetal, readFormatsBack);
}

TEST_CASE("ore metal reads textures back", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, readTexturesBackAtOnce) == 0)
    WARN("Metal is not available headless; skipping");
  ore_test::runOnBackends(kMetal, readTexturesBackRecorded);
}

TEST_CASE("ore metal reads zeros from a texture nothing wrote", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, readUnwrittenTextures) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal reads zeros around an upload to a new texture", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, readAroundUploads) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal compute reads textures a pass drew", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, computeReadsTextures) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal leaves depth unclipped and filters 32 bit floats", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, clampDepthAndFilterFloats) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal draws against uploaded depth16unorm", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, drawAgainstUploadedDepth) == 0)
    WARN("no Ore metal backend available headless; skipping");
}

TEST_CASE("ore metal loads stencil by its own op", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, loadStencilByItsOwnOp) == 0)
    WARN("no Ore metal backend available headless; skipping");
}

TEST_CASE("ore metal attaches the layer a view picks", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, drawAgainstDepthLayers) == 0)
    WARN("Metal is not available headless; skipping");
  ore_test::runOnBackends(kMetal, resolveIntoLayers);
}

TEST_CASE("ore metal makes every format at its most samples", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, makeEveryFormatAtMaxSamples) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal draws every slice of a 3d texture", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, sampleVolume) == 0)
    WARN("Metal is not available headless; skipping");
  ore_test::runOnBackends(kMetal, renderVolumeSlices);
}

TEST_CASE("ore metal blends and masks each color target apart", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, blendAndMaskEachTarget) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal renders and reads integer textures exactly", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, renderIntegers) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal stores to textures from a dispatch and a draw", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, writeStorageTexturesFreely) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal stores to array layers and volume slices", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, storeToLayersAndSlices) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal loads from storage textures", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, loadFromStorageTextures) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal traces a bvh with a stack in either stage", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, traceBvhInCompute) == 0)
    WARN("Metal is not available headless; skipping");
  ore_test::runOnBackends(kMetal, traceBvhInFragment);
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

TEST_CASE("ore metal draws indices a shader may have written", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, drawClampedIndices) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal counts with every atomic builtin", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, countWithAtomicsAtOnce) == 0)
    WARN("Metal is not available headless; skipping");
  ore_test::runOnBackends(kMetal, countWithAtomicsRecorded);
}

TEST_CASE("ore metal picks a compute uniform by dynamic offset", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, fillByDynamicOffsetsAtOnce) == 0)
    WARN("Metal is not available headless; skipping");
  ore_test::runOnBackends(kMetal, fillByDynamicOffsetsRecorded);
}

TEST_CASE("ore metal stores to and loads from every storage format", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, storeAndLoadFormatsAtOnce) == 0)
    WARN("Metal is not available headless; skipping");
  ore_test::runOnBackends(kMetal, storeAndLoadFormatsRecorded);
}

TEST_CASE("ore metal replays a recorded indirect dispatch", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, dispatchByRecordedCounts) == 0)
    WARN("Metal is not available headless; skipping");
}

TEST_CASE("ore metal settles a read its device leaves waiting", "[ore]")
{
  if (!readSettlesWithItsDevice(
          ore_test::runOnBackends(kMetal, leaveAReadWaiting)))
    WARN("Metal read nothing back; skipping");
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

TEST_CASE("ore vulkan draws vertices a dispatch wrote", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, drawComputedVertices) == 0)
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

TEST_CASE("ore vulkan draws from nine textures of one bind group", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, drawFromNineTextures) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan samples a canvas an earlier pass drew", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, sampleACanvasAPassDrew) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan samples a canvas the renderer drew", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, sampleACanvasTheRendererDrew) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan computes from canvases the renderer drew", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, computeFromCanvasesTheRendererDrew) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE(
    "ore vulkan draws from a ninth uniform buffer and a ninth sampler",
    "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, drawFromNinthRegisters) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE(
    "ore vulkan draws from the thirteenth uniform buffer of a shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, drawFromThirteenthUniform) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE(
    "ore vulkan draws from the seventeenth sampler of a shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, drawFromSeventeenthSampler) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE(
    "ore vulkan draws from the thirty first buffer of a shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, drawFromThirtyFirstBuffer) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE(
    "ore vulkan draws from files that number a shared uniform differently",
    "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, drawFromFilesNumberedApart) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE(
    "ore vulkan computes through a layout from another shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, computeThroughBorrowedLayout) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan computes through each sampler of one texture", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, computeThroughEachSampler) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan reads a layer and a cube face through 2d views", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, sampleLayersThrough2DViews) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan copies texels between textures", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, copyTexturesAtOnce) == 0)
    WARN("Vulkan is not available headless; skipping");
  ore_test::runOnBackends(kVulkan, copyTexturesRecorded);
}

TEST_CASE("ore vulkan uploads to a texture in call order", "[ore]")
{
  ore_test::runOnBackends(kVulkan, uploadBetweenPassesAtOnce);
  ore_test::runOnBackends(kVulkan, uploadBetweenPassesRecorded);
}

TEST_CASE("ore vulkan uploads compressed blocks in rows", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, uploadCompressedAtOnce) == 0)
    WARN("Vulkan is not available headless; skipping");
  ore_test::runOnBackends(kVulkan, uploadCompressedRecorded);
}

TEST_CASE("ore vulkan reads buffers back", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, readBuffersBackAtOnce) == 0)
    WARN("Vulkan is not available headless; skipping");
  ore_test::runOnBackends(kVulkan, readBuffersBackRecorded);
}

TEST_CASE("ore vulkan reads each format back as uploaded", "[ore]")
{
  ore_test::runOnBackends(kVulkan, readFormatsBack);
}

TEST_CASE("ore vulkan reads textures back", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, readTexturesBackAtOnce) == 0)
    WARN("Vulkan is not available headless; skipping");
  ore_test::runOnBackends(kVulkan, readTexturesBackRecorded);
}

TEST_CASE("ore vulkan reads zeros from a texture nothing wrote", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, readUnwrittenTextures) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan reads zeros around an upload to a new texture", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, readAroundUploads) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan compute reads textures a pass drew", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, computeReadsTextures) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE(
    "ore vulkan leaves depth unclipped and filters 32 bit floats",
    "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, clampDepthAndFilterFloats) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan draws against uploaded depth16unorm", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, drawAgainstUploadedDepth) == 0)
    WARN("no Ore vulkan backend available headless; skipping");
}

TEST_CASE("ore vulkan loads stencil by its own op", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, loadStencilByItsOwnOp) == 0)
    WARN("no Ore vulkan backend available headless; skipping");
}

TEST_CASE("ore vulkan attaches the layer a view picks", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, drawAgainstDepthLayers) == 0)
    WARN("Vulkan is not available headless; skipping");
  ore_test::runOnBackends(kVulkan, resolveIntoLayers);
  ore_test::runOnBackends(kVulkan, resolveIntoLayersAfterThePass);
  ore_test::runOnBackends(kVulkan, resolveTwiceIntoCanvases);
}

TEST_CASE("ore vulkan makes every format at its most samples", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, makeEveryFormatAtMaxSamples) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan draws every slice of a 3d texture", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, sampleVolume) == 0)
    WARN("Vulkan is not available headless; skipping");
  ore_test::runOnBackends(kVulkan, renderVolumeSlices);
}

TEST_CASE("ore vulkan blends and masks each color target apart", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, blendAndMaskEachTarget) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan renders and reads integer textures exactly", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, renderIntegers) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan stores to textures from a dispatch and a draw", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, writeStorageTexturesOnVulkan) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan stores to array layers and volume slices", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, storeToLayersAndSlices) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan loads from storage textures", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, loadFromStorageTextures) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan traces a bvh with a stack in either stage", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, traceBvhInCompute) == 0)
    WARN("Vulkan is not available headless; skipping");
  ore_test::runOnBackends(kVulkan, traceBvhInFragment);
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

TEST_CASE("ore vulkan draws indices a shader may have written", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, drawClampedIndices) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan counts with every atomic builtin", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, countWithAtomicsAtOnce) == 0)
    WARN("Vulkan is not available headless; skipping");
  ore_test::runOnBackends(kVulkan, countWithAtomicsRecorded);
}

TEST_CASE("ore vulkan picks a compute uniform by dynamic offset", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, fillByDynamicOffsetsAtOnce) == 0)
    WARN("Vulkan is not available headless; skipping");
  ore_test::runOnBackends(kVulkan, fillByDynamicOffsetsRecorded);
}

TEST_CASE("ore vulkan stores to and loads from every storage format", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, storeAndLoadFormatsAtOnce) == 0)
    WARN("Vulkan is not available headless; skipping");
  ore_test::runOnBackends(kVulkan, storeAndLoadFormatsRecorded);
}

TEST_CASE("ore vulkan replays a recorded indirect dispatch", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, dispatchByRecordedCounts) == 0)
    WARN("Vulkan is not available headless; skipping");
}

TEST_CASE("ore vulkan settles a read its device leaves waiting", "[ore]")
{
  if (!readSettlesWithItsDevice(
          ore_test::runOnBackends(kVulkan, leaveAReadWaiting)))
    WARN("Vulkan read nothing back; skipping");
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

TEST_CASE("ore d3d11 draws vertices a dispatch wrote", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, drawComputedVertices) == 0)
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

TEST_CASE("ore d3d11 draws from nine textures of one bind group", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, drawFromNineTextures) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 samples a canvas an earlier pass drew", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, sampleACanvasAPassDrew) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 samples a canvas the renderer drew", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, sampleACanvasTheRendererDrew) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 computes from canvases the renderer drew", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, computeFromCanvasesTheRendererDrew) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d11 draws from a ninth uniform buffer and a ninth sampler",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, drawFromNinthRegisters) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d11 draws from the thirteenth uniform buffer of a shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, drawFromThirteenthUniform) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d11 draws from the seventeenth sampler of a shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, drawFromSeventeenthSampler) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d11 draws from the thirty first buffer of a shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, drawFromThirtyFirstBuffer) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d11 draws from files that number a shared uniform differently",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, drawFromFilesNumberedApart) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d11 computes through a layout from another shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, computeThroughBorrowedLayout) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 computes through each sampler of one texture", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, computeThroughEachSampler) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 reads a layer and a cube face through 2d views", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, sampleLayersThrough2DViews) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 copies texels between textures", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, copyTexturesAtOnce) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
  ore_test::runOnBackends(kD3D11, copyTexturesRecorded);
}

TEST_CASE("ore d3d11 uploads to a texture in call order", "[ore]")
{
  ore_test::runOnBackends(kD3D11, uploadBetweenPassesAtOnce);
  ore_test::runOnBackends(kD3D11, uploadBetweenPassesRecorded);
}

TEST_CASE("ore d3d11 uploads compressed blocks in rows", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, uploadCompressedAtOnce) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
  ore_test::runOnBackends(kD3D11, uploadCompressedRecorded);
}

TEST_CASE("ore d3d11 reads buffers back", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, readBuffersBackAtOnce) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
  ore_test::runOnBackends(kD3D11, readBuffersBackRecorded);
}

TEST_CASE("ore d3d11 reads each format back as uploaded", "[ore]")
{
  ore_test::runOnBackends(kD3D11, readFormatsBack);
}

TEST_CASE("ore d3d11 reads textures back", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, readTexturesBackAtOnce) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
  ore_test::runOnBackends(kD3D11, readTexturesBackRecorded);
}

TEST_CASE("ore d3d11 reads zeros from a texture nothing wrote", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, readUnwrittenTextures) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 reads zeros around an upload to a new texture", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, readAroundUploads) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 compute reads textures a pass drew", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, computeReadsTextures) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 leaves depth unclipped and filters 32 bit floats", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, clampDepthAndFilterFloats) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 draws against uploaded depth16unorm", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, drawAgainstUploadedDepth) == 0)
    WARN("no Ore d3d11 backend available headless; skipping");
}

TEST_CASE("ore d3d11 loads stencil by its own op", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, loadStencilByItsOwnOp) == 0)
    WARN("no Ore d3d11 backend available headless; skipping");
}

TEST_CASE("ore d3d11 attaches the layer a view picks", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, drawAgainstDepthLayers) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
  ore_test::runOnBackends(kD3D11, resolveIntoLayers);
}

TEST_CASE("ore d3d11 makes every format at its most samples", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, makeEveryFormatAtMaxSamples) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 draws every slice of a 3d texture", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, sampleVolume) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
  ore_test::runOnBackends(kD3D11, renderVolumeSlices);
}

TEST_CASE("ore d3d11 blends and masks each color target apart", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, blendAndMaskEachTarget) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 renders and reads integer textures exactly", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, renderIntegers) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 stores to textures from a dispatch and a draw", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, writeStorageTexturesFreely) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 stores to array layers and volume slices", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, storeToLayersAndSlices) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 loads from storage textures", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, loadFromStorageTextures) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 traces a bvh with a stack in either stage", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, traceBvhInCompute) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
  ore_test::runOnBackends(kD3D11, traceBvhInFragment);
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

TEST_CASE("ore d3d11 draws indices a shader may have written", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, drawClampedIndices) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 counts with every atomic builtin", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, countWithAtomicsAtOnce) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
  ore_test::runOnBackends(kD3D11, countWithAtomicsRecorded);
}

TEST_CASE("ore d3d11 picks a compute uniform by dynamic offset", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, fillByDynamicOffsetsAtOnce) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
  ore_test::runOnBackends(kD3D11, fillByDynamicOffsetsRecorded);
}

TEST_CASE("ore d3d11 stores to and loads from every storage format", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, storeAndLoadFormatsAtOnce) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
  ore_test::runOnBackends(kD3D11, storeAndLoadFormatsRecorded);
}

TEST_CASE("ore d3d11 replays a recorded indirect dispatch", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, dispatchByRecordedCounts) == 0)
    WARN("Direct3D 11 is not available headless; skipping");
}

TEST_CASE("ore d3d11 settles a read its device leaves waiting", "[ore]")
{
  if (!readSettlesWithItsDevice(
          ore_test::runOnBackends(kD3D11, leaveAReadWaiting)))
    WARN("Direct3D 11 read nothing back; skipping");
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

TEST_CASE("ore d3d12 draws vertices a dispatch wrote", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, drawComputedVertices) == 0)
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

TEST_CASE("ore d3d12 draws from nine textures of one bind group", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, drawFromNineTextures) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 samples a canvas an earlier pass drew", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, sampleACanvasAPassDrew) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 samples a canvas the renderer drew", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, sampleACanvasTheRendererDrew) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 computes from canvases the renderer drew", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, computeFromCanvasesTheRendererDrew) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d12 draws from a ninth uniform buffer and a ninth sampler",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, drawFromNinthRegisters) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d12 draws from the thirteenth uniform buffer of a shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, drawFromThirteenthUniform) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d12 draws from the seventeenth sampler of a shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, drawFromSeventeenthSampler) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d12 draws from the thirty first buffer of a shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, drawFromThirtyFirstBuffer) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d12 draws from files that number a shared uniform differently",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, drawFromFilesNumberedApart) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE(
    "ore d3d12 computes through a layout from another shader file",
    "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, computeThroughBorrowedLayout) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 computes through each sampler of one texture", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, computeThroughEachSampler) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 reads a layer and a cube face through 2d views", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, sampleLayersThrough2DViews) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 copies texels between textures", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, copyTexturesAtOnce) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
  ore_test::runOnBackends(kD3D12, copyTexturesRecorded);
}

TEST_CASE("ore d3d12 uploads to a texture in call order", "[ore]")
{
  ore_test::runOnBackends(kD3D12, uploadBetweenPassesAtOnce);
  ore_test::runOnBackends(kD3D12, uploadBetweenPassesRecorded);
}

TEST_CASE("ore d3d12 uploads compressed blocks in rows", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, uploadCompressedAtOnce) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
  ore_test::runOnBackends(kD3D12, uploadCompressedRecorded);
}

TEST_CASE("ore d3d12 reads buffers back", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, readBuffersBackAtOnce) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
  ore_test::runOnBackends(kD3D12, readBuffersBackRecorded);
}

TEST_CASE("ore d3d12 reads each format back as uploaded", "[ore]")
{
  ore_test::runOnBackends(kD3D12, readFormatsBack);
}

TEST_CASE("ore d3d12 reads textures back", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, readTexturesBackAtOnce) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
  ore_test::runOnBackends(kD3D12, readTexturesBackRecorded);
}

TEST_CASE("ore d3d12 reads zeros from a texture nothing wrote", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, readUnwrittenTextures) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 reads zeros around an upload to a new texture", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, readAroundUploads) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 compute reads textures a pass drew", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, computeReadsTextures) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 leaves depth unclipped and filters 32 bit floats", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, clampDepthAndFilterFloats) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 draws against uploaded depth16unorm", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, drawAgainstUploadedDepth) == 0)
    WARN("no Ore d3d12 backend available headless; skipping");
}

TEST_CASE("ore d3d12 loads stencil by its own op", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, loadStencilByItsOwnOp) == 0)
    WARN("no Ore d3d12 backend available headless; skipping");
}

TEST_CASE("ore d3d12 attaches the layer a view picks", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, drawAgainstDepthLayers) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
  ore_test::runOnBackends(kD3D12, resolveIntoLayers);
}

TEST_CASE("ore d3d12 makes every format at its most samples", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, makeEveryFormatAtMaxSamples) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 draws every slice of a 3d texture", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, sampleVolume) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
  ore_test::runOnBackends(kD3D12, renderVolumeSlices);
}

TEST_CASE("ore d3d12 blends and masks each color target apart", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, blendAndMaskEachTarget) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 renders and reads integer textures exactly", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, renderIntegers) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 stores to textures from a dispatch and a draw", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, writeStorageTexturesFreely) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 stores to array layers and volume slices", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, storeToLayersAndSlices) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 loads from storage textures", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, loadFromStorageTextures) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 traces a bvh with a stack in either stage", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, traceBvhInCompute) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
  ore_test::runOnBackends(kD3D12, traceBvhInFragment);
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

TEST_CASE("ore d3d12 draws indices a shader may have written", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, drawClampedIndices) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 counts with every atomic builtin", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, countWithAtomicsAtOnce) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
  ore_test::runOnBackends(kD3D12, countWithAtomicsRecorded);
}

TEST_CASE("ore d3d12 picks a compute uniform by dynamic offset", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, fillByDynamicOffsetsAtOnce) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
  ore_test::runOnBackends(kD3D12, fillByDynamicOffsetsRecorded);
}

TEST_CASE("ore d3d12 stores to and loads from every storage format", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, storeAndLoadFormatsAtOnce) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
  ore_test::runOnBackends(kD3D12, storeAndLoadFormatsRecorded);
}

TEST_CASE("ore d3d12 replays a recorded indirect dispatch", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, dispatchByRecordedCounts) == 0)
    WARN("Direct3D 12 is not available headless; skipping");
}

TEST_CASE("ore d3d12 settles a read its device leaves waiting", "[ore]")
{
  if (!readSettlesWithItsDevice(
          ore_test::runOnBackends(kD3D12, leaveAReadWaiting)))
    WARN("Direct3D 12 read nothing back; skipping");
}

#endif // ORE_BACKEND_D3D12

#if defined(ORE_BACKEND_WGPU)
TEST_CASE("ore wgpu sizes runtime arrays from the bound buffers", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, sizeArraysFromWhatIsBound) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu computes from a shader baked from WGSL", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, computeFromBakedWGSL) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu draws zeros from a fresh storage buffer", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, freshStorageReadsZero) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu replays recorded compute in order", "[ore]")
{
  SECTION("from a recording context")
  {
    if (ore_test::runOnBackends(kWGPU, computeThroughRecorder) == 0)
      WARN("WebGPU is not available; skipping");
  }
  SECTION("as each pass finishes")
  {
    if (ore_test::runOnBackends(kWGPU, computeReplayedInline) == 0)
      WARN("WebGPU is not available; skipping");
  }
}

TEST_CASE("ore wgpu writes one buffer from two pipelines of a pass", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, writeAcrossPipelines) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu draws vertices a dispatch wrote", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, drawComputedVertices) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu draws with arguments a dispatch wrote", "[ore]")
{
  SECTION("plain")
  {
    if (ore_test::runOnBackends(kWGPU, drawIndirectComputed) == 0)
      WARN("WebGPU is not available; skipping");
  }
  SECTION("indexed")
  {
    if (ore_test::runOnBackends(kWGPU, drawIndexedIndirectComputed) == 0)
      WARN("WebGPU is not available; skipping");
  }
}

TEST_CASE("ore wgpu dispatches by counts a dispatch wrote", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, dispatchWithComputedCounts) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE(
    "ore wgpu draws from eight storage buffers and a texture past them",
    "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, drawFromCrowdedRegisters) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu draws from nine textures of one bind group", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, drawFromNineTextures) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu samples a canvas an earlier pass drew", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, sampleACanvasAPassDrew) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu samples a canvas the renderer drew", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, sampleACanvasTheRendererDrew) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu computes from canvases the renderer drew", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, computeFromCanvasesTheRendererDrew) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu computes through each sampler of one texture", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, computeThroughEachSampler) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu reads a layer and a cube face through 2d views", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, sampleLayersThrough2DViews) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu copies texels between textures", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, copyTexturesAtOnce) == 0)
    WARN("WebGPU is not available; skipping");
  ore_test::runOnBackends(kWGPU, copyTexturesRecorded);
}

TEST_CASE("ore wgpu uploads to a texture in call order", "[ore]")
{
  ore_test::runOnBackends(kWGPU, uploadBetweenPassesAtOnce);
  ore_test::runOnBackends(kWGPU, uploadBetweenPassesRecorded);
}

TEST_CASE("ore wgpu uploads compressed blocks in rows", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, uploadCompressedAtOnce) == 0)
    WARN("WebGPU is not available; skipping");
  ore_test::runOnBackends(kWGPU, uploadCompressedRecorded);
}

TEST_CASE("ore wgpu refuses a compressed format its device lacks", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, refuseLackedCompression) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu reads buffers back", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, readBuffersBackAtOnce) == 0)
    WARN("WebGPU is not available; skipping");
  ore_test::runOnBackends(kWGPU, readBuffersBackRecorded);
}

TEST_CASE("ore wgpu reads each format back as uploaded", "[ore]")
{
  ore_test::runOnBackends(kWGPU, readFormatsBack);
}

TEST_CASE("ore wgpu reads textures back", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, readTexturesBackAtOnce) == 0)
    WARN("WebGPU is not available; skipping");
  ore_test::runOnBackends(kWGPU, readTexturesBackRecorded);
}

TEST_CASE("ore wgpu reads zeros from a texture nothing wrote", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, readUnwrittenTextures) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu reads zeros around an upload to a new texture", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, readAroundUploads) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu compute reads textures a pass drew", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, computeReadsTextures) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu leaves depth unclipped and filters 32 bit floats", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, clampDepthAndFilterFloats) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu draws against uploaded depth16unorm", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, drawAgainstUploadedDepth) == 0)
    WARN("no Ore wgpu backend available; skipping");
}

TEST_CASE("ore wgpu loads stencil by its own op", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, loadStencilByItsOwnOp) == 0)
    WARN("no Ore wgpu backend available; skipping");
}

TEST_CASE("ore wgpu attaches the layer a view picks", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, drawAgainstDepthLayers) == 0)
    WARN("WebGPU is not available; skipping");
  ore_test::runOnBackends(kWGPU, resolveIntoLayers);
}

TEST_CASE("ore wgpu draws every slice of a 3d texture", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, sampleVolume) == 0)
    WARN("WebGPU is not available; skipping");
  ore_test::runOnBackends(kWGPU, renderVolumeSlices);
}

TEST_CASE("ore wgpu blends and masks each color target apart", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, blendAndMaskEachTarget) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu renders and reads integer textures exactly", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, renderIntegers) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu stores to textures from a dispatch and a draw", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, writeStorageTexturesFreely) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu stores to array layers and volume slices", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, storeToLayersAndSlices) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu loads from storage textures", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, loadFromStorageTextures) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu traces a bvh with a stack in either stage", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, traceBvhInCompute) == 0)
    WARN("WebGPU is not available; skipping");
  ore_test::runOnBackends(kWGPU, traceBvhInFragment);
}

TEST_CASE(
    "ore wgpu counts indices from a draw's first vertex and instance",
    "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, drawFromBases) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu draws nothing for arguments past a draw's buffers", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, drawIndirectBounded) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu draws indices a shader may have written", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, drawClampedIndices) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu counts with every atomic builtin", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, countWithAtomicsAtOnce) == 0)
    WARN("WebGPU is not available; skipping");
  ore_test::runOnBackends(kWGPU, countWithAtomicsRecorded);
}

TEST_CASE("ore wgpu picks a compute uniform by dynamic offset", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, fillByDynamicOffsetsAtOnce) == 0)
    WARN("WebGPU is not available; skipping");
  ore_test::runOnBackends(kWGPU, fillByDynamicOffsetsRecorded);
}

TEST_CASE("ore wgpu stores to and loads from every storage format", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, storeAndLoadFormatsAtOnce) == 0)
    WARN("WebGPU is not available; skipping");
  ore_test::runOnBackends(kWGPU, storeAndLoadFormatsRecorded);
}

TEST_CASE("ore wgpu replays a recorded indirect dispatch", "[ore]")
{
  if (ore_test::runOnBackends(kWGPU, dispatchByRecordedCounts) == 0)
    WARN("WebGPU is not available; skipping");
}

TEST_CASE("ore wgpu settles a read its device leaves waiting", "[ore]")
{
  if (!readSettlesWithItsDevice(
          ore_test::runOnBackends(kWGPU, leaveAReadWaiting)))
    WARN("WebGPU read nothing back; skipping");
}

#endif // ORE_BACKEND_WGPU

#if defined(ORE_BACKEND_GL)
// Our bake writes ES 3.10 only for modules that need it, and GLSL ES links
// stages of one version.
static void linkStagesOfTwoVersions(TestingWindow* window)
{
  Context& ctx = *window->renderContext()->getOreContext();
  if (!ctx.features().computeShaders)
    return;
  BindingMap empty;
  empty.finalize();
  const std::vector<uint8_t> map = empty.toBlob();
  std::vector<rcp<ShaderModule>> keep;
  auto module = [&](const char* code, ShaderStage stage) {
    ShaderModuleDesc d{};
    d.code = code;
    d.codeSize = static_cast<uint32_t>(strlen(code));
    d.stage = stage;
    d.bindingMapBytes = map.data();
    d.bindingMapSize = static_cast<uint32_t>(map.size());
    keep.push_back(ctx.makeShaderModule(d));
    REQUIRE(keep.back() != nullptr);
    return keep.back().get();
  };
  static const char
      kVS300[] = "#version 300 es\nvoid main() { gl_Position = vec4(0.0); }\n";
  static const char
      kVS310[] = "#version 310 es\nvoid main() { gl_Position = vec4(0.0); }\n";
  static const char kFS310[] = "#version 310 es\nprecision mediump float;\n"
                               "out vec4 o;\nvoid main() { o = vec4(1.0); }\n";

  PipelineDesc mixed{};
  mixed.vertexModule = module(kVS300, ShaderStage::vertex);
  mixed.fragmentModule = module(kFS310, ShaderStage::fragment);
  mixed.vertexEntryPoint = "main";
  mixed.fragmentEntryPoint = "main";
  mixed.colorTargets[0].format = TextureFormat::rgba8unorm;
  mixed.colorCount = 1;
  ctx.clearLastError();
  rcp<Pipeline> mixedPipeline = ctx.makePipeline(mixed);
  INFO(ctx.lastError());
  CHECK(mixedPipeline != nullptr);

  PipelineDesc vertexOnly{};
  vertexOnly.vertexModule = module(kVS310, ShaderStage::vertex);
  vertexOnly.vertexEntryPoint = "main";
  vertexOnly.colorCount = 0;
  vertexOnly.depthStencil.format = TextureFormat::depth32float;
  vertexOnly.depthStencil.depthCompare = CompareFunction::always;
  vertexOnly.depthStencil.depthWriteEnabled = true;
  ctx.clearLastError();
  rcp<Pipeline> vertexOnlyPipeline = ctx.makePipeline(vertexOnly);
  INFO(ctx.lastError());
  CHECK(vertexOnlyPipeline != nullptr);
}

// The uniform buffer binding points and texture units the current program
// reads, each sorted.
struct ProgramNumbers
{
  std::vector<GLint> points;
  std::vector<GLint> units;
};

static ProgramNumbers currentProgramNumbers()
{
  GLint program = 0;
  glGetIntegerv(GL_CURRENT_PROGRAM, &program);
  ProgramNumbers numbers;
  GLint blocks = 0;
  glGetProgramiv(program, GL_ACTIVE_UNIFORM_BLOCKS, &blocks);
  for (GLint i = 0; i < blocks; ++i)
  {
    GLint point = -1;
    glGetActiveUniformBlockiv(program, i, GL_UNIFORM_BLOCK_BINDING, &point);
    numbers.points.push_back(point);
  }
  GLint uniforms = 0;
  glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &uniforms);
  for (GLint i = 0; i < uniforms; ++i)
  {
    char name[128] = {};
    GLint size = 0;
    GLenum type = 0;
    glGetActiveUniform(program, i, sizeof(name), nullptr, &size, &type, name);
    if (type != GL_SAMPLER_2D)
      continue;
    GLint unit = -1;
    glGetUniformiv(program, glGetUniformLocation(program, name), &unit);
    numbers.units.push_back(unit);
  }
  std::sort(numbers.points.begin(), numbers.points.end());
  std::sort(numbers.units.begin(), numbers.units.end());
  return numbers;
}

// A program counts its uniform buffers and textures from 0, whatever number
// they have in its file, and a group kept across a pipeline switch moves to
// where the next program reads it.
static void numberPerProgram(TestingWindow* window)
{
  window->resize(kSize, kSize);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  constexpr uint32_t kGroups = 2;
  // Both of each, then the second alone.
  constexpr uint32_t kPipelines = 2;
  const char* const kFragments[kPipelines] = {"fs_both", "fs_second"};

  const Shader shader = bakedShaderAt(ctx, 37);
  rcp<BindGroupLayout> layouts[kPipelines][kGroups];
  rcp<Pipeline> pipelines[kPipelines];
  for (uint32_t p = 0; p < kPipelines; ++p)
  {
    pipelines[p] = drawPipelineFor(
        ctx,
        shader.moduleFor("vs_cover"),
        shader.physical("vs_cover"),
        shader.moduleFor(kFragments[p]),
        shader.physical(kFragments[p]),
        layouts[p],
        kGroups);
  }

  rcp<Buffer> values[kGroups];
  rcp<ore::Texture> textures[kGroups];
  rcp<TextureView> views[kGroups];
  rcp<BindGroup> groups[kGroups];
  for (uint32_t g = 0; g < kGroups; ++g)
  {
    const float value[4] = {static_cast<float>(g + 1), 0, 0, 0};
    values[g] = makeBuffer(ctx, BufferUsage::uniform, value, sizeof(value));
    TextureDesc textureDesc{};
    textureDesc.width = 1;
    textureDesc.height = 1;
    textureDesc.format = TextureFormat::rgba8unorm;
    textures[g] = ctx.makeTexture(textureDesc);
    REQUIRE(textures[g] != nullptr);
    TextureViewDesc viewDesc{};
    viewDesc.texture = textures[g].get();
    views[g] = ctx.makeTextureView(viewDesc);
    REQUIRE(views[g] != nullptr);
    const BindGroupDesc::UBOEntry uniform = {0, values[g].get(), 0, 0};
    const BindGroupDesc::TexEntry texture = {1, views[g].get()};
    BindGroupDesc desc;
    desc.layout = layouts[0][g].get();
    desc.ubos = &uniform;
    desc.uboCount = 1;
    desc.textures = &texture;
    desc.textureCount = 1;
    ctx.clearLastError();
    groups[g] = ctx.makeBindGroup(desc);
    INFO("makeBindGroup " << g << ": " << ctx.lastError());
    REQUIRE(groups[g] != nullptr);
  }

  // Each canvas ends on the other pipeline, with the second group kept.
  rcp<RenderCanvas> canvases[kPipelines];
  rcp<TextureView> targets[kPipelines];
  for (uint32_t c = 0; c < kPipelines; ++c)
  {
    canvases[c] = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(canvases[c] != nullptr);
    targets[c] = ctx.wrapCanvasTexture(canvases[c].get());
    REQUIRE(targets[c] != nullptr);
  }
  beginOreFrame(window, oreGM, renderContext);
  for (uint32_t g = 0; g < kGroups; ++g)
  {
    const uint8_t texel[4] = {static_cast<uint8_t>(g * 255), 0, 0, 255};
    TextureDataDesc data{};
    data.data = texel;
    data.width = 1;
    data.height = 1;
    data.bytesPerRow = 4;
    data.rowsPerImage = 1;
    textures[g]->upload(data);
  }
  for (uint32_t c = 0; c < kPipelines; ++c)
  {
    INFO("canvas " << c);
    auto pass = ctx.beginRenderPass(clearInto(targets[c].get()));
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(pipelines[c].get());
    pass->setBindGroup(1, groups[1].get());
    if (c == 0)
      pass->setBindGroup(0, groups[0].get());
    pass->draw(3);
    pass->setPipeline(pipelines[1 - c].get());
    if (c == 1)
      pass->setBindGroup(0, groups[0].get());
    pass->draw(3);
    const ProgramNumbers numbers = currentProgramNumbers();
    const std::vector<GLint> want = c == 0 ? std::vector<GLint>{0}
                                           : std::vector<GLint>{0, 1};
    CHECK(numbers.points == want);
    CHECK(numbers.units == want);
    pass->finish();
  }
  INFO("frame: " << ctx.lastError());
  CHECK(ctx.lastError().empty());
  oreGM.endFrame(renderContext);
  ore_gm::invalidateGLStateAfterOre(renderContext);
  window->endFrame();
  const uint8_t kGreen[3] = {0, 255, 0};
  for (uint32_t c = 0; c < kPipelines; ++c)
    expectCenterPixel(window, canvases[c].get(), kGreen);
}

TEST_CASE(
    "ore gl numbers uniform buffers and textures per program",
    "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, numberPerProgram) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE(
    "ore gl draws from files that number a shared uniform differently",
    "[ore][gl]")
{
  if (ore_test::runOnBackends(
          ore_test::kGLBackends,
          drawFromFilesNumberedApart) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE(
    "ore gl samples a texture through each stage's own sampler",
    "[ore][gl]")
{
  if (ore_test::runOnBackends(
          ore_test::kGLBackends,
          sampleThroughEachStagesSampler) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl computes through each sampler of one texture", "[ore][gl]")
{
  if (ore_test::runOnBackends(
          ore_test::kGLBackends,
          computeThroughEachSampler) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl links stages our bake wrote at two versions", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, linkStagesOfTwoVersions) ==
      0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl computes from a shader baked from WGSL", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, computeFromBakedWGSL) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl replays recorded compute in order", "[ore][gl]")
{
  SECTION("from a recording context")
  {
    if (ore_test::runOnBackends(
            ore_test::kGLBackends,
            computeThroughRecorder) == 0)
      WARN("no Ore GL backend available headless; skipping");
  }
  SECTION("as each pass finishes")
  {
    if (ore_test::runOnBackends(ore_test::kGLBackends, computeReplayedInline) ==
        0)
      WARN("no Ore GL backend available headless; skipping");
  }
}

TEST_CASE("ore gl draws zeros from a fresh storage buffer", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, freshStorageReadsZero) ==
      0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl writes one buffer from two pipelines of a pass", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, writeAcrossPipelines) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl sizes runtime arrays from the bound buffers", "[ore][gl]")
{
  if (ore_test::runOnBackends(
          ore_test::kGLBackends,
          sizeArraysFromWhatIsBound) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl draws vertices a dispatch wrote", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, drawComputedVertices) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl dispatches by counts a dispatch wrote", "[ore][gl]")
{
  if (ore_test::runOnBackends(
          ore_test::kGLBackends,
          dispatchWithComputedCounts) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl stores to and loads from every storage format", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, storeAndLoadFormatsOnGL) ==
      0)
    WARN("no Ore GL backend available headless; skipping");
  ore_test::runOnBackends(
      ore_test::kGLBackends,
      storeAndLoadFormatsRecordedOnGL);
}

TEST_CASE("ore gl replays a recorded indirect dispatch", "[ore][gl]")
{
  if (ore_test::runOnBackends(
          ore_test::kGLBackends,
          dispatchByRecordedCounts) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl compute reads textures a pass drew", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, computeReadsTextures) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl stores to textures from a dispatch and a draw", "[ore][gl]")
{
  if (ore_test::runOnBackends(
          ore_test::kGLBackends,
          writeStorageTexturesFreely) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl stores to array layers and volume slices", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, storeToLayersAndSlices) ==
      0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl loads from storage textures", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, loadFromStorageTextures) ==
      0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl traces a bvh with a stack in either stage", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, traceBvhInCompute) == 0)
    WARN("no Ore GL backend available headless; skipping");
  ore_test::runOnBackends(ore_test::kGLBackends, traceBvhInFragment);
}

TEST_CASE(
    "ore gl leaves depth unclipped and filters 32 bit floats",
    "[ore][gl]")
{
  if (ore_test::runOnBackends(
          ore_test::kGLBackends,
          clampDepthAndFilterFloats) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl draws against uploaded depth16unorm", "[ore][gl]")
{
  if (ore_test::runOnBackends(
          ore_test::kGLBackends,
          drawAgainstUploadedDepth) == 0)
    WARN("no Ore gl backend available headless; skipping");
}

TEST_CASE("ore gl loads stencil by its own op", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, loadStencilByItsOwnOp) ==
      0)
    WARN("no Ore gl backend available headless; skipping");
}

TEST_CASE("ore gl attaches the layer a view picks", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, drawAgainstDepthLayers) ==
      0)
    WARN("no Ore GL backend available headless; skipping");
  ore_test::runOnBackends(ore_test::kGLBackends, resolveIntoLayers);
}

TEST_CASE("ore gl draws every slice of a 3d texture", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, sampleVolume) == 0)
    WARN("no Ore GL backend available headless; skipping");
  ore_test::runOnBackends(ore_test::kGLBackends, renderVolumeSlices);
}

TEST_CASE("ore gl copies texels between textures", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, copyTexturesAtOnce) == 0)
    WARN("no Ore GL backend available headless; skipping");
  ore_test::runOnBackends(ore_test::kGLBackends, copyTexturesRecorded);
}

TEST_CASE("ore gl uploads to a texture in call order", "[ore][gl]")
{
  ore_test::runOnBackends(ore_test::kGLBackends, uploadBetweenPassesAtOnce);
  ore_test::runOnBackends(ore_test::kGLBackends, uploadBetweenPassesRecorded);
}

TEST_CASE("ore gl uploads compressed blocks in rows", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, uploadCompressedAtOnce) ==
      0)
    WARN("no Ore GL backend available headless; skipping");
  ore_test::runOnBackends(ore_test::kGLBackends, uploadCompressedRecorded);
}

TEST_CASE("ore gl blends and masks each color target apart", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, blendAndMaskEachTarget) ==
      0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl renders and reads integer textures exactly", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, renderIntegers) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl reads buffers back", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, readBuffersBackAtOnce) ==
      0)
    WARN("no Ore GL backend available headless; skipping");
  ore_test::runOnBackends(ore_test::kGLBackends, readBuffersBackRecorded);
}

TEST_CASE("ore gl reads textures back", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, readTexturesBackAtOnce) ==
      0)
    WARN("no Ore GL backend available headless; skipping");
  ore_test::runOnBackends(ore_test::kGLBackends, readTexturesBackRecorded);
}

TEST_CASE("ore gl reads each format back as uploaded", "[ore][gl]")
{
  ore_test::runOnBackends(ore_test::kGLBackends, readFormatsBack);
}

TEST_CASE("ore gl reads back tight under a host's packing", "[ore][gl]")
{
  if (ore_test::runOnBackends(
          ore_test::kGLBackends,
          readBackUnderHostPacking) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl reads zeros from a texture nothing wrote", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, readUnwrittenTextures) ==
      0)
    WARN("no Ore GL backend available headless; skipping");
}

TEST_CASE("ore gl reads zeros around an upload to a new texture", "[ore][gl]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, readAroundUploads) == 0)
    WARN("no Ore GL backend available headless; skipping");
}

#endif // ORE_BACKEND_GL

#endif // ORE_TEST_COMPUTE || ORE_BACKEND_GL
