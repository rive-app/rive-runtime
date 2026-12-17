/*
 * Copyright 2026 Rive
 *
 * A host hands Ore two images of its own beside its render target, of
 * different sizes, each with a depth image, as a headset hands over a pair
 * per eye. Two depth tested passes draw a triangle into each, immediately and
 * through a DeferredSession whose output views are wrapped at replay, then
 * Rive draws both images. The host owns an output's clear, so the deferred
 * passes ask for the wrong one and must still come out as the first clearing
 * and the second keeping what is there. The goldens must be byte identical,
 * and in each the small triangle must show only where the large one is not.
 */

#include "gm.hpp"
#include "gmutils.hpp"
#include "ore_gm_sink.hpp"
#if ORE_GM_HAS_BACKEND
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_pipeline.hpp"
#include "rive/renderer/ore/ore_render_pass.hpp"
#include "rive/renderer/cmd/deferred_session.hpp"
#include "rive/renderer/render_canvas.hpp"
#endif

using namespace rivegm;
using namespace rive;
using namespace rive::gpu;

class OreDeferredOutputsGM : public GM
{
public:
  OreDeferredOutputsGM(bool deferred) : GM(256, 256), m_deferred(deferred) {}

  void onDraw(rive::Renderer* renderer) override
  {
    auto renderContext = TestingWindow::Get()->renderContext();
    TestingWindow* window = TestingWindow::Get();
    drawBackground(*window->factory(), renderer);
#if ORE_GM_HAS_BACKEND
    // A backend that wraps its host's target wraps any of its render targets.
    if (renderContext == nullptr || !m_ore.ensureContext(renderContext) ||
        !window->oreTarget().exposed)
    {
      return;
    }
    rcp<RenderCanvas> outputs[2] = {
        renderContext->makeRenderCanvas(kSizes[0][0], kSizes[0][1]),
        renderContext->makeRenderCanvas(kSizes[1][0], kSizes[1][1])};
    if (outputs[0] == nullptr || outputs[1] == nullptr)
    {
      return;
    }
    auto& realCtx = *renderContext->getOreContext();
    rcp<ore::TextureView> depths[2] = {
        makeDepth(realCtx, 0),
        makeDepth(realCtx, 1)};
    if (depths[0] == nullptr || depths[1] == nullptr)
    {
      return;
    }
    if (m_deferred)
    {
      drawDeferred(renderContext, renderer, outputs, depths);
    }
    else
    {
      drawImmediate(renderContext, outputs, depths);
    }
    float y = 16;
    for (auto& output : outputs)
    {
      renderer->save();
      renderer->translate(16, y);
      renderer->drawImage(
          output->renderImage(),
          {.filter = ImageFilter::nearest},
          BlendMode::srcOver,
          1);
      renderer->restore();
      y += output->height() + 16;
    }
#endif
  }

private:
  static void drawBackground(Factory& factory, Renderer* renderer)
  {
    auto paint = factory.makeRenderPaint();
    paint->color(0xff202830);
    auto path = factory.makeEmptyRenderPath();
    path->moveTo(0, 0);
    path->lineTo(256, 0);
    path->lineTo(256, 256);
    path->lineTo(0, 256);
    path->close();
    renderer->drawPath(path.get(), paint.get());
  }

#if ORE_GM_HAS_BACKEND
  static constexpr uint32_t kSizes[2][2] = {{96, 64}, {160, 128}};
  static constexpr ore::TextureFormat
      kDepthFormat = ore::TextureFormat::depth32float;

  // Stands in for the depth image a host owns beside each output.
  static rcp<ore::TextureView> makeDepth(ore::Context& ctx, uint32_t slot)
  {
    ore::TextureDesc td{};
    td.width = kSizes[slot][0];
    td.height = kSizes[slot][1];
    td.format = kDepthFormat;
    td.renderTarget = true;
    td.numMipmaps = 1;
    td.label = "ore_deferred_outputs_depth";
    auto texture = ctx.makeTexture(td);
    if (texture == nullptr)
    {
      return nullptr;
    }
    ore::TextureViewDesc vd{};
    vd.texture = texture.get();
    vd.mipCount = 1;
    vd.layerCount = 1;
    return ctx.makeTextureView(vd);
  }

  // The second triangle shows only where the first left the depth clear, so
  // a wiped color or depth changes what shows.
  static void recordTriangle(
      ore::Context& ctx,
      ore::TextureView* target,
      ore::TextureView* depth,
      uint32_t slot,
      bool first,
      ore::LoadOp loadOp)
  {
    if (target == nullptr || depth == nullptr)
    {
      return;
    }
    auto shader = ore_gm::loadShader(ctx, ore_gm::kTriangle);
    if (!shader.vsModule)
    {
      return;
    }
    ore::BufferDesc bd{};
    bd.usage = ore::BufferUsage::vertex;
    bd.size = sizeof(ore_gm::kTriVertices);
    bd.data = ore_gm::kTriVertices;
    bd.label = "ore_deferred_outputs_vb";
    auto vb = ctx.makeBuffer(bd);
    ore_gm::TrianglePipeline tri(
        shader,
        target->texture()->format(),
        "ore_deferred_outputs_pipeline");
    tri.desc.depthStencil.format = kDepthFormat;
    tri.desc.depthStencil.depthCompare = ore::CompareFunction::less;
    tri.desc.depthStencil.depthWriteEnabled = true;
    auto pipeline = ctx.makePipeline(tri.desc);
    if (!vb || !pipeline)
    {
      return;
    }

    ore::ColorAttachment ca{};
    ca.view = target;
    ca.loadOp = loadOp;
    ca.storeOp = ore::StoreOp::store;
    ca.clearColor = first ? ore::ClearColor{0, 0, 0, 0}
                          : ore::ClearColor{0.85f, 0.45f, 0.10f, 1.0f};
    ore::RenderPassDesc rp{};
    rp.colorAttachments[0] = ca;
    rp.colorCount = 1;
    rp.depthStencil.view = depth;
    rp.depthStencil.depthLoadOp = loadOp;
    rp.depthStencil.depthStoreOp = ore::StoreOp::store;
    rp.depthStencil.depthClearValue = 1.0f;
    rp.label = "ore_deferred_outputs_pass";
    auto pass = ctx.beginRenderPass(rp);
    if (pass == nullptr)
    {
      return;
    }
    pass->setPipeline(pipeline.get());
    pass->setVertexBuffer(0, vb.get());
    const uint32_t divisor = first ? 1 : 2;
    pass->setViewport(
        0,
        first ? 0 : kSizes[slot][1] / 4,
        kSizes[slot][0] / divisor,
        kSizes[slot][1] / divisor);
    pass->draw(3);
    pass->finish();
  }

  void drawImmediate(
      RenderContext* renderContext,
      rcp<RenderCanvas>* outputs,
      rcp<ore::TextureView>* depths)
  {
    auto& realCtx = *renderContext->getOreContext();
    m_ore.beginFrame(renderContext);
    // The second first: nothing ties the order of drawing to the slots.
    for (uint32_t slot : {1u, 0u})
    {
      auto view = realCtx.wrapRenderTarget(outputs[slot]->renderTarget());
      ore::TextureView* depth = depths[slot].get();
      recordTriangle(
          realCtx,
          view.get(),
          depth,
          slot,
          true,
          ore::LoadOp::clear);
      recordTriangle(
          realCtx,
          view.get(),
          depth,
          slot,
          false,
          ore::LoadOp::load);
    }
    m_ore.endFrame(renderContext);
    ore_gm::invalidateGLStateAfterOre(renderContext);
  }

  class OutputsSink : public ore_gm::GMFrameSink
  {
  public:
    OutputsSink(
        RenderContext* rc,
        Renderer* screen,
        ore_gm::OreGMContext* ore,
        rcp<RenderCanvas>* outputs,
        rcp<ore::TextureView>* depths)
        : GMFrameSink(rc, screen, ore)
        , m_outputs(outputs)
        , m_depths(depths)
    {}
    RenderTarget* outputRenderTarget(uint32_t slot) override
    {
      return slot < 2 ? m_outputs[slot]->renderTarget() : nullptr;
    }

    rcp<ore::TextureView> outputDepthView(uint32_t slot) override
    {
      return slot < 2 ? m_depths[slot] : nullptr;
    }

  private:
    rcp<RenderCanvas>* m_outputs;
    rcp<ore::TextureView>* m_depths;
  };

  void drawDeferred(
      RenderContext* renderContext,
      Renderer* renderer,
      rcp<RenderCanvas>* outputs,
      rcp<ore::TextureView>* depths)
  {
    auto& realCtx = *renderContext->getOreContext();
    rive::cmd::DeferredSession session(ore::ReplayCaps::from(realCtx));
    const ore::TextureFormat format = realCtx.canvasTargetFormat();
    const ore::Context::OutputDesc descs[2] = {
        {{kSizes[0][0], kSizes[0][1], format, 1}, true, kDepthFormat},
        {{kSizes[1][0], kSizes[1][1], format, 1}, true, kDepthFormat}};
    session.oreContext().setOutputs(descs);
    for (uint32_t slot : {1u, 0u})
    {
      auto& ctx = session.oreContext();
      auto view = ctx.outputView(slot);
      auto depth = ctx.outputDepthView(slot);
      recordTriangle(
          ctx,
          view.get(),
          depth.get(),
          slot,
          true,
          ore::LoadOp::load);
      recordTriangle(
          ctx,
          view.get(),
          depth.get(),
          slot,
          false,
          ore::LoadOp::clear);
    }
    session.recordOreReplayMarker();

    rive::cmd::DeferredFrame frame = rive::cmd::snapshotFrame(session);
    OutputsSink sink(renderContext, renderer, &m_ore, outputs, depths);
    rive::cmd::DeferredReplayer replayer;
    replayer.replayFrame(frame, sink);
  }
#endif

  bool m_deferred;
  ore_gm::OreGMContext m_ore;
};

GMREGISTER(
    ore_deferred_outputs_immediate,
    return new OreDeferredOutputsGM(false))
GMREGISTER(ore_deferred_outputs, return new OreDeferredOutputsGM(true))
