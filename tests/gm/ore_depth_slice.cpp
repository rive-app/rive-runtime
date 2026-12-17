/*
 * Copyright 2026 Rive
 *
 * Renders into the slices of a 3D texture one pass at a time, then shows each
 * level's slices in a row. Every slice of level zero gets its own clear
 * colour and a triangle, and slice three is then loaded back for a second,
 * flipped triangle. Level one takes three of its slices as the attachments of
 * one pass, and a later pass that only clears the fourth must leave them be.
 */

#include "gm.hpp"
#include "gmutils.hpp"
#include "ore_gm_helper.hpp"
#if ORE_GM_HAS_BACKEND
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_texture.hpp"
#include "rive/renderer/ore/ore_sampler.hpp"
#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_pipeline.hpp"
#include "rive/renderer/ore/ore_render_pass.hpp"
#endif

using namespace rivegm;
using namespace rive;
using namespace rive::gpu;
#if ORE_GM_HAS_BACKEND
using namespace rive::ore;
#endif

class OreDepthSliceGM : public GM
{
public:
  OreDepthSliceGM() : GM(256, 64) {}

  ColorInt clearColor() const override { return 0xff000000; }

  void onDraw(rive::Renderer* originalRenderer) override
  {
    auto renderContext = TestingWindow::Get()->renderContext();
    if (!renderContext || !m_ore.ensureContext(renderContext))
      return;

#if ORE_GM_HAS_BACKEND
    auto& ctx = *renderContext->getOreContext();
    if (!ctx.features().texture3D || !ctx.features().depthSlice)
      return;
    constexpr uint32_t kSize = 32;
    constexpr uint32_t kDepth = 8;
    constexpr uint32_t kLevels = 2;

    TextureDesc volumeDesc{};
    volumeDesc.width = kSize;
    volumeDesc.height = kSize;
    volumeDesc.depthOrArrayLayers = kDepth;
    volumeDesc.type = TextureType::texture3D;
    volumeDesc.format = TextureFormat::rgba8unorm;
    volumeDesc.renderTarget = true;
    volumeDesc.numMipmaps = kLevels;
    volumeDesc.label = "ore_depth_slice_volume";
    auto volume = ctx.makeTexture(volumeDesc);
    if (!volume)
      return;

    rcp<TextureView> levelViews[kLevels];
    for (uint32_t i = 0; i < kLevels; ++i)
    {
      TextureViewDesc vd{};
      vd.texture = volume.get();
      vd.dimension = TextureViewDimension::texture3D;
      vd.baseMipLevel = i;
      vd.mipCount = 1;
      levelViews[i] = ctx.makeTextureView(vd);
      if (!levelViews[i])
        return;
    }

    BufferDesc bd{};
    bd.usage = BufferUsage::vertex;
    bd.size = sizeof(ore_gm::kTriVertices);
    bd.data = ore_gm::kTriVertices;
    bd.label = "ore_depth_slice_vb";
    auto vb = ctx.makeBuffer(bd);
    ore_gm::TriVertex flipped[3];
    for (int i = 0; i < 3; ++i)
    {
      flipped[i] = ore_gm::kTriVertices[i];
      flipped[i].y = -flipped[i].y;
    }
    bd.data = flipped;
    bd.label = "ore_depth_slice_vb_flipped";
    auto vbFlipped = ctx.makeBuffer(bd);
    if (!vb || !vbFlipped)
      return;

    auto triShader = ore_gm::loadShader(ctx, ore_gm::kTriangle);
    if (!triShader.vsModule)
      return;
    ore_gm::TrianglePipeline tri(
        triShader,
        TextureFormat::rgba8unorm,
        "ore_depth_slice_tri");
    auto triPipeline = ctx.makePipeline(tri.desc);

    auto mrtShader = ore_gm::loadShader(ctx, ore_gm::kMrt);
    if (!mrtShader.vsModule)
      return;
    PipelineDesc mrtPd{};
    mrtPd.vertexModule = mrtShader.vsModule.get();
    mrtPd.fragmentModule = mrtShader.psModule.get();
    mrtPd.vertexEntryPoint = mrtShader.vsEntryPoint;
    mrtPd.fragmentEntryPoint = mrtShader.fsEntryPoint;
    mrtPd.vertexBufferCount = 0;
    mrtPd.topology = PrimitiveTopology::triangleList;
    mrtPd.colorCount = 3;
    for (uint32_t i = 0; i < mrtPd.colorCount; ++i)
      mrtPd.colorTargets[i].format = TextureFormat::rgba8unorm;
    mrtPd.label = "ore_depth_slice_mrt";
    auto mrtPipeline = ctx.makePipeline(mrtPd);

    auto canvas = renderContext->makeRenderCanvas(256, 64);
    if (!canvas)
      return;
    auto canvasTarget = ctx.wrapCanvasTexture(canvas.get());
    if (!canvasTarget)
      return;

    auto showShader = ore_gm::loadShader(ctx, ore_gm::kVolumeSlices);
    if (!showShader.vsModule)
      return;
    auto layout1 = ore_gm::makeLayoutFromShader(
        ctx,
        showShader.vsModule.get(),
        1);
    auto layout2 = ore_gm::makeLayoutFromShader(
        ctx,
        showShader.vsModule.get(),
        2);
    BindGroupLayout* layouts[] = {nullptr, layout1.get(), layout2.get()};
    PipelineDesc showPd{};
    showPd.vertexModule = showShader.vsModule.get();
    showPd.fragmentModule = showShader.psModule.get();
    showPd.vertexEntryPoint = showShader.vsEntryPoint;
    showPd.fragmentEntryPoint = showShader.fsEntryPoint;
    showPd.vertexBufferCount = 0;
    showPd.topology = PrimitiveTopology::triangleList;
    showPd.colorTargets[0].format = canvasTarget->texture()->format();
    showPd.colorCount = 1;
    showPd.bindGroupLayouts = layouts;
    showPd.bindGroupLayoutCount = 3;
    showPd.label = "ore_depth_slice_show";
    auto showPipeline = ctx.makePipeline(showPd);
    if (!triPipeline || !mrtPipeline || !showPipeline)
    {
      fprintf(
          stderr,
          "[ore_depth_slice] pipeline failed: %s\n",
          ctx.lastError().c_str());
      return;
    }

    rcp<BindGroup> levelBGs[kLevels];
    for (uint32_t i = 0; i < kLevels; ++i)
    {
      BindGroupDesc::TexEntry texEntry{};
      texEntry.slot = 0;
      texEntry.view = levelViews[i].get();
      BindGroupDesc texBGDesc{};
      texBGDesc.layout = layout1.get();
      texBGDesc.textures = &texEntry;
      texBGDesc.textureCount = 1;
      levelBGs[i] = ctx.makeBindGroup(texBGDesc);
    }
    SamplerDesc sampDesc{};
    sampDesc.minFilter = Filter::nearest;
    sampDesc.magFilter = Filter::nearest;
    auto sampler = ctx.makeSampler(sampDesc);
    BindGroupDesc::SampEntry sampEntry{};
    sampEntry.slot = 0;
    sampEntry.sampler = sampler.get();
    BindGroupDesc sampBGDesc{};
    sampBGDesc.layout = layout2.get();
    sampBGDesc.samplers = &sampEntry;
    sampBGDesc.samplerCount = 1;
    auto sampBG = ctx.makeBindGroup(sampBGDesc);

    m_ore.beginFrame(renderContext);

    for (uint32_t slice = 0; slice < kDepth; ++slice)
    {
      const float shade = slice / static_cast<float>(kDepth);
      RenderPassDesc rp{};
      rp.colorAttachments[0].view = levelViews[0].get();
      rp.colorAttachments[0].depthSlice = slice;
      rp.colorAttachments[0].loadOp = LoadOp::clear;
      rp.colorAttachments[0].storeOp = StoreOp::store;
      rp.colorAttachments[0].clearColor = {shade, 0.15f, 0.5f - shade / 2, 1};
      rp.colorCount = 1;
      rp.label = "ore_depth_slice_level0";
      auto pass = ctx.beginRenderPass(rp);
      pass->setPipeline(triPipeline.get());
      pass->setVertexBuffer(0, vb.get());
      pass->draw(3);
      pass->finish();
    }

    {
      RenderPassDesc rp{};
      rp.colorAttachments[0].view = levelViews[0].get();
      rp.colorAttachments[0].depthSlice = 3;
      rp.colorAttachments[0].loadOp = LoadOp::load;
      rp.colorAttachments[0].storeOp = StoreOp::store;
      rp.colorCount = 1;
      rp.label = "ore_depth_slice_reload";
      auto pass = ctx.beginRenderPass(rp);
      pass->setPipeline(triPipeline.get());
      pass->setVertexBuffer(0, vbFlipped.get());
      pass->draw(3);
      pass->finish();
    }

    {
      static constexpr uint32_t kSlices[] = {0, 2, 3};
      RenderPassDesc rp{};
      rp.colorCount = 3;
      for (uint32_t i = 0; i < rp.colorCount; ++i)
      {
        rp.colorAttachments[i].view = levelViews[1].get();
        rp.colorAttachments[i].depthSlice = kSlices[i];
        rp.colorAttachments[i].loadOp = LoadOp::clear;
        rp.colorAttachments[i].storeOp = StoreOp::store;
        rp.colorAttachments[i].clearColor = {0, 0, 0, 1};
      }
      rp.label = "ore_depth_slice_level1";
      auto pass = ctx.beginRenderPass(rp);
      pass->setPipeline(mrtPipeline.get());
      pass->draw(3);
      pass->finish();
    }

    {
      RenderPassDesc rp{};
      rp.colorAttachments[0].view = levelViews[1].get();
      rp.colorAttachments[0].depthSlice = 1;
      rp.colorAttachments[0].loadOp = LoadOp::clear;
      rp.colorAttachments[0].storeOp = StoreOp::store;
      rp.colorAttachments[0].clearColor = {0.9f, 0.8f, 0.1f, 1};
      rp.colorCount = 1;
      rp.label = "ore_depth_slice_clear_only";
      ctx.beginRenderPass(rp)->finish();
    }

    RenderPassDesc rpShow{};
    rpShow.colorAttachments[0].view = canvasTarget.get();
    rpShow.colorAttachments[0].loadOp = LoadOp::clear;
    rpShow.colorAttachments[0].storeOp = StoreOp::store;
    rpShow.colorAttachments[0].clearColor = {0, 0, 0, 1};
    rpShow.colorCount = 1;
    rpShow.label = "ore_depth_slice_show";
    auto show = ctx.beginRenderPass(rpShow);
    show->setPipeline(showPipeline.get());
    show->setBindGroup(2, sampBG.get());
    show->setBindGroup(1, levelBGs[0].get());
    show->setViewport(0, 0, 256, 32);
    show->draw(6);
    show->setBindGroup(1, levelBGs[1].get());
    show->setViewport(0, 32, 128, 32);
    show->draw(6);
    show->finish();

    m_ore.endFrame(renderContext);
    ore_gm::invalidateGLStateAfterOre(renderContext);

    originalRenderer->save();
    originalRenderer->drawImage(
        canvas->renderImage(),
        {.filter = ImageFilter::nearest},
        BlendMode::srcOver,
        1);
    originalRenderer->restore();
#endif
  }

private:
  ore_gm::OreGMContext m_ore;
};

GMREGISTER(ore_depth_slice, return new OreDepthSliceGM)
