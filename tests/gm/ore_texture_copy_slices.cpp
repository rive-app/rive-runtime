/*
 * Copyright 2026 Rive
 *
 * An array's layers copied into the slices of a 3D texture and back out into
 * a second array, which is drawn (256x256): past the first slice and layer,
 * one at a time, two at once, a box inside a slice, and a slice of over 4 MiB,
 * which a wasm build of WebGPU copies in two bands of rows.
 *
 * Bottom left green, bottom right blue, top right red with a yellow quarter,
 * top left yellow with a quarter of magenta over cyan, the rows either side
 * of where the bands meet. A backend with no texture copies, or whose 3D
 * textures stop short of 2048, leaves the clear color, and one that refuses a
 * copy draws red.
 */

#include "gm.hpp"
#include "gmutils.hpp"
#include "ore_gm_helper.hpp"
#if defined(ORE_BACKEND_METAL) || defined(ORE_BACKEND_GL) ||                   \
    defined(ORE_BACKEND_VK) || defined(ORE_BACKEND_WGPU) ||                    \
    defined(ORE_BACKEND_D3D11) || defined(ORE_BACKEND_D3D12) ||                \
    defined(ORE_BACKEND_RHI)
#define ORE_TEXTURE_COPY_SLICES_ACTIVE
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_pipeline.hpp"
#include "rive/renderer/ore/ore_render_pass.hpp"
#include "rive/renderer/ore/ore_sampler.hpp"
#include "rive/renderer/ore/ore_shader_module.hpp"
#include "rive/renderer/ore/ore_texture.hpp"
#include <cstring>
#include <vector>
#endif

using namespace rivegm;
using namespace rive;
using namespace rive::gpu;

class OreTextureCopySlicesGM : public GM
{
public:
  OreTextureCopySlicesGM() : GM(kSize, kSize) {}

  ColorInt clearColor() const override { return 0xff203040; }

  void onDraw(rive::Renderer* originalRenderer) override
  {
    auto renderContext = TestingWindow::Get()->renderContext();
    if (!renderContext || !m_ore.ensureContext(renderContext))
      return;

#ifdef ORE_TEXTURE_COPY_SLICES_ACTIVE
    auto& ctx = *renderContext->getOreContext();
    const rive::ore::Features& features = ctx.features();
    if (!features.textureCopy || !features.texture3D ||
        !features.textureArrays || features.maxTextureSize3D < kWide)
    {
      return;
    }

    ctx.clearLastError();
    rcp<RenderCanvas> canvas = copySlices(ctx, renderContext);
    ore_gm::invalidateGLStateAfterOre(renderContext);
    if (canvas == nullptr || !ctx.lastError().empty())
    {
      // Red, so a backend that refuses a copy cannot pass for one with none.
      fprintf(
          stderr,
          "[ore_texture_copy_slices] failed: %s\n",
          ctx.lastError().c_str());
      Paint red(0xffff0000);
      draw_rect(originalRenderer, {0.f, 0.f, float(kSize), float(kSize)}, red);
      return;
    }
    originalRenderer->save();
    originalRenderer->drawImage(
        canvas->renderImage(),
        {.filter = ImageFilter::nearest},
        BlendMode::srcOver,
        1);
    originalRenderer->restore();
#endif // ORE_TEXTURE_COPY_SLICES_ACTIVE
  }

private:
  static constexpr uint32_t kSize = 256;
  // Rows of 8192 bytes: ContextWGPU's 4 MiB copy buffer takes 512 of them,
  // and the slice has eight more.
  static constexpr uint32_t kWide = 2048;
  static constexpr uint32_t kTall = 520;
  static constexpr uint32_t kBandRows = 512;

#ifdef ORE_TEXTURE_COPY_SLICES_ACTIVE
  // The canvas the second array was drawn into, or null on a failure.
  rcp<RenderCanvas> copySlices(
      rive::ore::Context& ctx,
      RenderContext* renderContext)
  {
    using namespace rive::ore;
    constexpr uint32_t kSide = 4;
    constexpr uint32_t kCount = 4;

    auto textureOf = [&](TextureType type,
                         uint32_t width,
                         uint32_t height,
                         uint32_t depthOrLayers,
                         const char* label) {
      TextureDesc desc{};
      desc.width = width;
      desc.height = height;
      desc.depthOrArrayLayers = depthOrLayers;
      desc.format = TextureFormat::rgba8unorm;
      desc.type = type;
      desc.label = label;
      return ctx.makeTexture(desc);
    };
    rcp<ore::Texture> layers = textureOf(
        TextureType::array2D,
        kSide,
        kSide,
        kCount,
        "copy_from");
    rcp<ore::Texture> volume = textureOf(
        TextureType::texture3D,
        kSide,
        kSide,
        kCount,
        "copy_3d");
    rcp<ore::Texture> shown = textureOf(
        TextureType::array2D,
        kSide,
        kSide,
        kCount,
        "copy_shown");
    rcp<ore::Texture>
        wide = textureOf(TextureType::texture2D, kWide, kTall, 1, "copy_wide");
    rcp<ore::Texture>
        deep = textureOf(TextureType::texture3D, kWide, kTall, 2, "copy_deep");
    if (layers == nullptr || volume == nullptr || shown == nullptr ||
        wide == nullptr || deep == nullptr)
      return nullptr;

    TextureViewDesc viewDesc{};
    viewDesc.texture = shown.get();
    viewDesc.dimension = TextureViewDimension::array2D;
    viewDesc.layerCount = kCount;
    rcp<TextureView> shownView = ctx.makeTextureView(viewDesc);
    rcp<Sampler> sampler = ctx.makeSampler(SamplerDesc{});
    auto shader = ore_gm::loadShader(ctx, ore_gm::kArray2DWitness);
    rcp<RenderCanvas> canvas = renderContext->makeRenderCanvas(kSize, kSize);
    rcp<TextureView> canvasView = canvas != nullptr
                                      ? ctx.wrapCanvasTexture(canvas.get())
                                      : nullptr;
    if (shownView == nullptr || sampler == nullptr || !shader.vsModule ||
        canvasView == nullptr)
    {
      return nullptr;
    }

    auto layout1 = ore_gm::makeLayoutFromShader(ctx, shader.vsModule.get(), 1);
    auto layout2 = ore_gm::makeLayoutFromShader(ctx, shader.vsModule.get(), 2);
    BindGroupLayout* layouts[] = {nullptr, layout1.get(), layout2.get()};
    PipelineDesc pipeDesc{};
    pipeDesc.vertexModule = shader.vsModule.get();
    pipeDesc.fragmentModule = shader.psModule.get();
    pipeDesc.vertexEntryPoint = shader.vsEntryPoint;
    pipeDesc.fragmentEntryPoint = shader.fsEntryPoint;
    pipeDesc.topology = PrimitiveTopology::triangleList;
    pipeDesc.colorTargets[0].format = canvasView->texture()->format();
    pipeDesc.colorCount = 1;
    pipeDesc.depthStencil.depthCompare = CompareFunction::always;
    pipeDesc.depthStencil.depthWriteEnabled = false;
    pipeDesc.bindGroupLayouts = layouts;
    pipeDesc.bindGroupLayoutCount = 3;
    pipeDesc.label = "ore_texture_copy_slices_pipeline";
    rcp<Pipeline> pipeline = ctx.makePipeline(pipeDesc);

    BindGroupDesc::TexEntry texEntry{0, shownView.get()};
    BindGroupDesc texGroupDesc{};
    texGroupDesc.layout = layout1.get();
    texGroupDesc.textures = &texEntry;
    texGroupDesc.textureCount = 1;
    rcp<BindGroup> texGroup = ctx.makeBindGroup(texGroupDesc);
    BindGroupDesc::SampEntry sampEntry{0, sampler.get()};
    BindGroupDesc sampGroupDesc{};
    sampGroupDesc.layout = layout2.get();
    sampGroupDesc.samplers = &sampEntry;
    sampGroupDesc.samplerCount = 1;
    rcp<BindGroup> sampGroup = ctx.makeBindGroup(sampGroupDesc);
    if (pipeline == nullptr || texGroup == nullptr || sampGroup == nullptr)
      return nullptr;

    static const uint8_t kColors[kCount][4] = {
        {255, 0, 0, 255},
        {0, 255, 0, 255},
        {0, 0, 255, 255},
        {255, 255, 0, 255}};
    for (uint32_t layer = 0; layer < kCount; ++layer)
    {
      uint8_t texels[kSide * kSide * 4];
      for (uint32_t i = 0; i < kSide * kSide; ++i)
        memcpy(texels + i * 4, kColors[layer], 4);
      TextureDataDesc upload{};
      upload.data = texels;
      upload.dataSize = sizeof(texels);
      upload.layer = layer;
      upload.width = kSide;
      upload.height = kSide;
      upload.depth = 1;
      layers->upload(upload);
    }
    // Grey, but for the end of the first band's last row, cyan, and of the
    // next, magenta.
    static const uint8_t kCyan[4] = {0, 255, 255, 255};
    static const uint8_t kMagenta[4] = {255, 0, 255, 255};
    std::vector<uint8_t> wideTexels(size_t(kWide) * kTall * 4, 128);
    for (uint32_t x = kWide - 2; x < kWide; ++x)
    {
      const size_t at = (size_t(kBandRows - 1) * kWide + x) * 4;
      memcpy(wideTexels.data() + at, kCyan, 4);
      memcpy(wideTexels.data() + at + size_t(kWide) * 4, kMagenta, 4);
    }
    TextureDataDesc wideUpload{};
    wideUpload.data = wideTexels.data();
    wideUpload.dataSize = static_cast<uint32_t>(wideTexels.size());
    wideUpload.width = kWide;
    wideUpload.height = kTall;
    wideUpload.depth = 1;
    wide->upload(wideUpload);

    m_ore.beginFrame(renderContext);
    bool copied = true;
    auto copy = [&](const TextureCopySide& from,
                    const TextureCopySide& to,
                    const TextureCopySize& size) {
      copied = ctx.copyTextureToTexture(from, to, size) && copied;
    };
    copy({layers.get(), 0, 0, 0, 3}, {volume.get()}, {kSide, kSide});
    copy({layers.get()}, {volume.get(), 0, 0, 0, 1}, {kSide, kSide});
    copy(
        {layers.get(), 0, 0, 0, 1},
        {volume.get(), 0, 0, 0, 2},
        {kSide, kSide, 2});
    copy({layers.get(), 0, 0, 0, 3}, {volume.get(), 0, 2, 2, 1}, {2, 2});
    copy({volume.get(), 0, 0, 0, 2}, {shown.get()}, {kSide, kSide});
    copy({volume.get(), 0, 0, 0, 3}, {shown.get(), 0, 0, 0, 1}, {kSide, kSide});
    copy({volume.get()}, {shown.get(), 0, 0, 0, 2}, {kSide, kSide, 2});
    copy({wide.get()}, {deep.get(), 0, 0, 0, 1}, {kWide, kTall});
    copy(
        {deep.get(), 0, kWide - 2, kBandRows - 1, 1},
        {shown.get(), 0, 0, 0, 2},
        {2, 2});

    ColorAttachment ca{};
    ca.view = canvasView.get();
    ca.loadOp = LoadOp::clear;
    ca.storeOp = StoreOp::store;
    ca.clearColor = {0, 0, 0, 1};
    RenderPassDesc rpDesc{};
    rpDesc.colorAttachments[0] = ca;
    rpDesc.colorCount = 1;
    rpDesc.label = "ore_texture_copy_slices_show";
    auto pass = ctx.beginRenderPass(rpDesc);
    if (pass != nullptr)
    {
      pass->setPipeline(pipeline.get());
      pass->setBindGroup(1, texGroup.get());
      pass->setBindGroup(2, sampGroup.get());
      pass->setViewport(0, 0, kSize, kSize);
      pass->draw(3);
      pass->finish();
    }
    m_ore.endFrame(renderContext);
    return copied && pass != nullptr ? canvas : nullptr;
  }
#endif // ORE_TEXTURE_COPY_SLICES_ACTIVE

  ore_gm::OreGMContext m_ore;
};

GMREGISTER(ore_texture_copy_slices, return new OreTextureCopySlicesGM)
