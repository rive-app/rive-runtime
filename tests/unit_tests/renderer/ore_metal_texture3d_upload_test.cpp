/*
 * Copyright 2026 Rive
 *
 * On Apple GPUs a sampled 3D texture lives in Private storage without lossless
 * compression, so its uploads are blits rather than CPU writes. Each upload
 * here, between frames, inside a frame and with a pass open, must reach the
 * draws that follow it, uploads must keep call order, and a partial upload must
 * land at its own depth.
 */

#include "ore_test_backends.hpp"

#if defined(ORE_BACKEND_METAL)
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/ore/ore_bind_group_layout.hpp"
#include "rive/renderer/ore/ore_binding_map.hpp"
#include "rive/renderer/ore/cmd/ore_deferred_render_pass.hpp"
#include "rive/renderer/ore/ore_render_pass.hpp"
#include "rive/renderer/ore/ore_shader_module.hpp"
#include "ore/metal/ore_texture_metal.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <string>
#include <vector>

using namespace rive;
using namespace rive::gpu;
using namespace rive::ore;

namespace
{
constexpr TestingWindow::Backend kMetal[] = {TestingWindow::Backend::metal};

// A cover triangle that shows the voxel the uniform names.
const char kMSL[] = R"(
#include <metal_stdlib>
using namespace metal;

struct Voxel { uint4 at; };

vertex float4 vs_cover(uint vid [[vertex_id]]) {
    const float2 positions[3] = {
        float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0)};
    return float4(positions[vid], 0.0, 1.0);
}

fragment float4 fs_voxel(texture3d<float> volume [[texture(0)]],
                         constant Voxel& voxel [[buffer(0)]]) {
    return volume.read(voxel.at.xyz);
}
)";

constexpr int kSize = 16;
constexpr uint32_t kEdge = 4;
constexpr uint32_t kVoxel[4] = {1, 2, 3, 0};

using RGBA = std::array<uint8_t, 4>;

// Every voxel `fill`, except the one the draw reads, which is `color`.
std::vector<uint8_t> volumeBytes(const RGBA& fill, const RGBA& color)
{
  std::vector<uint8_t> bytes(kEdge * kEdge * kEdge * 4);
  for (uint32_t i = 0; i < kEdge * kEdge * kEdge; ++i)
    std::copy(fill.begin(), fill.end(), bytes.begin() + i * 4);
  const uint32_t at = (kVoxel[2] * kEdge + kVoxel[1]) * kEdge + kVoxel[0];
  std::copy(color.begin(), color.end(), bytes.begin() + at * 4);
  return bytes;
}

bool upload(
    ore::Texture* texture,
    const std::vector<uint8_t>& bytes,
    uint32_t z = 0,
    uint32_t depth = kEdge)
{
  TextureDataDesc d{};
  d.data = bytes.data();
  d.dataSize = static_cast<uint32_t>(bytes.size());
  d.bytesPerRow = kEdge * 4;
  d.rowsPerImage = kEdge;
  d.z = z;
  d.width = kEdge;
  d.height = kEdge;
  d.depth = depth;
  std::string error;
  bool ok = texture->upload(d, &error);
  INFO("upload: " << error);
  return ok;
}

struct VoxelScene
{
  TestingWindow* window;
  RenderContext* renderContext;
  ore_gm::OreGMContext oreGM;
  rcp<RenderCanvas> canvas;
  rcp<TextureView> target;
  rcp<ore::Texture> volume;
  rcp<TextureView> volumeView;
  rcp<Buffer> voxel;
  rcp<ShaderModule> module;
  rcp<BindGroupLayout> layout;
  rcp<Pipeline> pipeline;
  rcp<BindGroup> group;

  explicit VoxelScene(TestingWindow* w) : window(w)
  {
    window->resize(kSize, kSize);
    renderContext = window->renderContext();
    REQUIRE(oreGM.ensureContext(renderContext));
    canvas = renderContext->makeRenderCanvas(kSize, kSize);
    REQUIRE(canvas != nullptr);
    target = ctx().wrapCanvasTexture(canvas.get());
    REQUIRE(target != nullptr);

    TextureDesc td{};
    td.width = kEdge;
    td.height = kEdge;
    td.depthOrArrayLayers = kEdge;
    td.type = TextureType::texture3D;
    td.format = TextureFormat::rgba8unorm;
    volume = ctx().makeTexture(td);
    REQUIRE(volume != nullptr);
    TextureViewDesc vd{};
    vd.texture = volume.get();
    vd.dimension = TextureViewDimension::texture3D;
    volumeView = ctx().makeTextureView(vd);
    REQUIRE(volumeView != nullptr);

    BufferDesc bd{};
    bd.usage = BufferUsage::uniform;
    bd.size = sizeof(kVoxel);
    bd.data = kVoxel;
    voxel = ctx().makeBuffer(bd);
    REQUIRE(voxel != nullptr);

    BindingMap bindings;
    BindingMap::Entry tex{};
    tex.binding = 0;
    tex.kind = ResourceKind::SampledTexture;
    tex.stageMask = BindingMap::kStageFragment;
    tex.backendSlot[1] = 0;
    tex.textureViewDim = TextureViewDim::D3;
    tex.textureSampleType = TextureSampleType::Float;
    bindings.push(tex);
    BindingMap::Entry ubo{};
    ubo.binding = 1;
    ubo.kind = ResourceKind::UniformBuffer;
    ubo.stageMask = BindingMap::kStageFragment;
    ubo.backendSlot[1] = 0;
    ubo.minBindingSize = sizeof(kVoxel);
    bindings.push(ubo);
    bindings.finalize();
    const std::vector<uint8_t> blob = bindings.toBlob();
    ShaderModuleDesc moduleDesc{};
    moduleDesc.code = kMSL;
    moduleDesc.codeSize = sizeof(kMSL) - 1;
    moduleDesc.bindingMapBytes = blob.data();
    moduleDesc.bindingMapSize = static_cast<uint32_t>(blob.size());
    module = ctx().makeShaderModule(moduleDesc);
    REQUIRE(module != nullptr);
    layout = makeBindGroupLayoutFromShader(ctx(), module.get(), 0);
    REQUIRE(layout != nullptr);
    BindGroupLayout* layouts[] = {layout.get()};
    PipelineDesc pd{};
    pd.vertexModule = module.get();
    pd.fragmentModule = module.get();
    pd.vertexEntryPoint = "vs_cover";
    pd.fragmentEntryPoint = "fs_voxel";
    pd.topology = PrimitiveTopology::triangleList;
    pd.colorTargets[0].format = TextureFormat::rgba8unorm;
    pd.colorCount = 1;
    pd.bindGroupLayouts = layouts;
    pd.bindGroupLayoutCount = 1;
    pd.label = "ore_metal_texture3d_upload";
    std::string error;
    pipeline = ctx().makePipeline(pd, &error);
    INFO("makePipeline: " << error);
    REQUIRE(pipeline != nullptr);
    BindGroupDesc::TexEntry texEntry{0, volumeView.get()};
    BindGroupDesc::UBOEntry uboEntry{1, voxel.get(), 0, sizeof(kVoxel)};
    BindGroupDesc gd{};
    gd.layout = layout.get();
    gd.textures = &texEntry;
    gd.textureCount = 1;
    gd.ubos = &uboEntry;
    gd.uboCount = 1;
    group = ctx().makeBindGroup(gd);
    INFO("makeBindGroup: " << ctx().lastError());
    REQUIRE(group != nullptr);
  }

  Context& ctx() { return *renderContext->getOreContext(); }

  RenderPassDesc passDesc(const char* label)
  {
    RenderPassDesc passDesc{};
    passDesc.colorAttachments[0].view = target.get();
    passDesc.colorAttachments[0].loadOp = LoadOp::clear;
    passDesc.colorAttachments[0].storeOp = StoreOp::store;
    passDesc.colorAttachments[0].clearColor = {0.f, 0.f, 0.f, 1.f};
    passDesc.colorCount = 1;
    passDesc.label = label;
    return passDesc;
  }

  std::unique_ptr<RenderPass> beginPass(const char* label)
  {
    auto pass = ctx().beginRenderPass(passDesc(label));
    REQUIRE(pass != nullptr);
    pass->setViewport(0, 0, kSize, kSize);
    return pass;
  }

  void drawVoxel(RenderPass& pass)
  {
    pass.setPipeline(pipeline.get());
    pass.setBindGroup(0, group.get());
    pass.draw(3);
  }

  // One frame: `before` runs inside it ahead of the pass that draws the voxel,
  // then the canvas is read back and its center compared with `color`.
  template <typename Before> void expect(const RGBA& color, Before&& before)
  {
    window->beginFrame({
        .name = "ore_metal_texture3d_upload",
        .clearColor = 0xff000000,
        .doClear = true,
    });
    oreGM.beginFrame(renderContext);
    before();
    auto pass = beginPass("ore_metal_texture3d_upload_draw");
    drawVoxel(*pass);
    pass->finish();
    oreGM.endFrame(renderContext);
    window->endFrame();

    auto renderer = window->beginFrame({
        .name = "ore_metal_texture3d_upload_read",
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
    const uint8_t*
        p = &px[(static_cast<size_t>(kSize / 2) * kSize + kSize / 2) * 4];
    INFO("center pixel = " << +p[0] << "," << +p[1] << "," << +p[2]);
    for (int c = 0; c < 3; ++c)
      CHECK(std::abs(p[c] - color[c]) <= 2);
  }
};

constexpr RGBA kFill = {0xff, 0x00, 0xff, 0xff};
constexpr RGBA kRed = {0xc0, 0x10, 0x10, 0xff};
constexpr RGBA kGreen = {0x10, 0xc0, 0x10, 0xff};
constexpr RGBA kBlue = {0x10, 0x10, 0xc0, 0xff};
constexpr RGBA kYellow = {0xc0, 0xc0, 0x10, 0xff};

void uploadsReachDraws(TestingWindow* window)
{
  VoxelScene scene(window);

  id<MTLTexture> mtl = static_cast<TextureMetal*>(scene.volume.get())
                           ->mtlTexture();
#if defined(RIVE_MACOSX)
  const bool apple = [mtl.device supportsFamily:MTLGPUFamilyApple1];
#else
  const bool apple = true;
#endif
  if (apple)
  {
    CHECK(mtl.storageMode == MTLStorageModePrivate);
    CHECK(!mtl.allowGPUOptimizedContents);
  }

  // Between frames.
  REQUIRE(upload(scene.volume.get(), volumeBytes(kFill, kRed)));
  scene.expect(kRed, [] {});

  // Inside a frame, ahead of the pass that reads it.
  scene.expect(kGreen, [&] {
    REQUIRE(upload(scene.volume.get(), volumeBytes(kFill, kGreen)));
  });

  // The device's own open pass takes none: what the volume held stays.
  scene.expect(kGreen, [&] {
    auto open = scene.beginPass("ore_metal_texture3d_upload_open");
    CHECK_FALSE(upload(scene.volume.get(), volumeBytes(kFill, kBlue)));
    open->finish();
  });

  // Nor does a pass recording into the frame's own stream.
  scene.expect(kGreen, [&] {
    // It replays at the frame's end, behind the draw.
    RenderPassDesc keeps = scene.passDesc(
        "ore_metal_texture3d_upload_recording");
    keeps.colorAttachments[0].loadOp = LoadOp::load;
    scene.ctx().setDeferredRecording(true);
    auto open = ore::cmd::beginRecordedRenderPass(scene.ctx(), keeps);
    scene.ctx().setDeferredRecording(false);
    CHECK_FALSE(upload(scene.volume.get(), volumeBytes(kFill, kBlue)));
    open->finish();
  });

  // Uploads keep call order, the second wins, with a pass between them.
  scene.expect(kRed, [&] {
    REQUIRE(upload(scene.volume.get(), volumeBytes(kFill, kGreen)));
    scene.beginPass("ore_metal_texture3d_upload_between")->finish();
    REQUIRE(upload(scene.volume.get(), volumeBytes(kFill, kRed)));
  });

  // Only the slice the voxel is in, at its own depth.
  const std::vector<uint8_t> whole = volumeBytes(kFill, kYellow);
  const size_t slice = kEdge * kEdge * 4;
  const std::vector<uint8_t> one(
      whole.begin() + kVoxel[2] * slice,
      whole.begin() + (kVoxel[2] + 1) * slice);
  scene.expect(kYellow, [&] {
    REQUIRE(upload(scene.volume.get(), one, kVoxel[2], 1));
  });

  // Padded rows and images, from a buffer that ends at the region's last
  // texel, which is the voxel.
  constexpr uint32_t kRow = 3 * 4;
  constexpr uint32_t kImage = 3 * kRow;
  std::vector<uint8_t> padded(kImage + kRow + 2 * 4, 0xff);
  std::copy(kGreen.begin(), kGreen.end(), padded.end() - 4);
  TextureDataDesc region{};
  region.data = padded.data();
  region.bytesPerRow = kRow;
  region.rowsPerImage = 3;
  region.x = kVoxel[0] - 1;
  region.y = kVoxel[1] - 1;
  region.z = kVoxel[2] - 1;
  region.width = region.height = region.depth = 2;
  scene.expect(kGreen, [&] { REQUIRE(scene.volume->upload(region)); });

  // The same from rows further apart than Metal's blit takes.
  constexpr uint32_t kWideRow = 16384;
  std::vector<uint8_t> wide(3 * kWideRow + kWideRow + 2 * 4, 0xff);
  std::copy(kBlue.begin(), kBlue.end(), wide.end() - 4);
  region.data = wide.data();
  region.bytesPerRow = kWideRow;
  scene.expect(kBlue, [&] { REQUIRE(scene.volume->upload(region)); });
}
} // namespace

TEST_CASE(
    "ore metal uploads into a 3D texture reach the draws after them",
    "[ore]")
{
  if (ore_test::runOnBackends(kMetal, uploadsReachDraws) == 0)
    WARN("Metal is not available headless; skipping");
}
#endif // ORE_BACKEND_METAL
