/*
 * Copyright 2026 Rive
 *
 * Draws and dispatches by counts, most of them written by a compute pass
 * (128x128 each).
 *
 * ore_indirect_draw: five bars along the top from drawIndirect and three along
 * the bottom from drawIndexedIndirect, out of a buffer that held zeros until
 * the dispatch.
 *
 * ore_compute_counts: green for a dispatch passed 3 by 2 by 1 that ran once
 * for each workgroup and read those counts in num_workgroups.
 *
 * ore_indirect_dispatch: the same on the left half for counts another dispatch
 * wrote, and the right half blue for a dispatch that ran nothing, its counts
 * being past the device's limit.
 *
 * Each paints whole pixels in whole 8 bit colors, so a backend that has the
 * feature paints the same image as any other. One that does not leaves the
 * clear color, and one that does and fails draws red.
 */

#include "gm.hpp"
#include "gmutils.hpp"
#include "ore_gm_helper.hpp"
#if defined(ORE_BACKEND_METAL) || defined(ORE_BACKEND_GL) ||                   \
    defined(ORE_BACKEND_VK) || defined(ORE_BACKEND_WGPU) ||                    \
    defined(ORE_BACKEND_D3D11) || defined(ORE_BACKEND_D3D12) ||                \
    defined(ORE_BACKEND_RHI)
#define ORE_INDIRECT_ACTIVE
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_bind_group_layout.hpp"
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_compute_pass.hpp"
#include "rive/renderer/ore/ore_compute_pipeline.hpp"
#include "rive/renderer/ore/ore_pipeline.hpp"
#include "rive/renderer/ore/ore_render_pass.hpp"
#include "rive/renderer/ore/ore_shader_asset_modules.hpp"
#include "rive/renderer/ore/ore_shader_module.hpp"
#include "../unit_tests/renderer/ore_compute_shaders.rstb.hpp"
#include <cstring>
#include <string>
#include <vector>
#endif

using namespace rivegm;
using namespace rive;
using namespace rive::gpu;

// Draws what a subclass renders from one of the compute fixtures.
class OreIndirectGM : public GM
{
public:
  OreIndirectGM(uint32_t fixture, const char* fixtureName)
      : GM(kSize, kSize)
      , m_fixture(fixture)
      , m_fixtureName(fixtureName)
  {}

  ColorInt clearColor() const override { return 0xff203040; }

  void onDraw(rive::Renderer* originalRenderer) override
  {
    auto renderContext = TestingWindow::Get()->renderContext();
    if (!renderContext || !m_ore.ensureContext(renderContext))
      return;

#ifdef ORE_INDIRECT_ACTIVE
    auto& ctx = *renderContext->getOreContext();
    const rive::ore::Features& features = ctx.features();
    if (!features.computeShaders || !features.storageBuffers ||
        !supported(features))
    {
      return;
    }

    ctx.clearLastError();
    rcp<RenderCanvas> canvas = renderFixture(ctx, renderContext);
    ore_gm::invalidateGLStateAfterOre(renderContext);
    if (canvas == nullptr || !ctx.lastError().empty())
    {
      // Red, so a backend that has the feature and fails cannot pass for
      // one without it.
      fprintf(
          stderr,
          "[ore_indirect %s] failed: %s\n",
          m_fixtureName,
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
#endif // ORE_INDIRECT_ACTIVE
  }

protected:
  static constexpr uint32_t kSize = 128;

#ifdef ORE_INDIRECT_ACTIVE
  // An entry point of the fixture and the module that holds it.
  struct Entry
  {
    std::string logical;
    std::string physical;
    rcp<rive::ore::ShaderModule> module;
  };
  using Entries = std::vector<Entry>;

  virtual bool supported(const rive::ore::Features& features) const = 0;
  // Records the frame's passes, the last of them into `target`. False on a
  // failure.
  virtual bool render(
      rive::ore::Context& ctx,
      const Entries& entries,
      rive::ore::TextureView* target) = 0;

  static const Entry* find(const Entries& entries, const char* name)
  {
    for (const Entry& entry : entries)
    {
      if (entry.logical == name && entry.module != nullptr)
        return &entry;
    }
    return nullptr;
  }

  // The pipeline of the fixture's compute entry `name`, with its group 0
  // layout in `layout`. Null when either cannot be made.
  static rcp<rive::ore::ComputePipeline> computePipeline(
      rive::ore::Context& ctx,
      const Entries& entries,
      const char* name,
      rcp<rive::ore::BindGroupLayout>& layout)
  {
    using namespace rive::ore;
    const Entry* entry = find(entries, name);
    if (entry == nullptr)
      return nullptr;
    layout = makeBindGroupLayoutFromBindingMap(
        ctx,
        bindingMapForComputeEntry(entry->module.get(), entry->physical.c_str()),
        0);
    if (layout == nullptr)
      return nullptr;
    BindGroupLayout* layouts[] = {layout.get()};
    ComputePipelineDesc desc;
    desc.module = entry->module.get();
    desc.entryPoint = entry->physical.c_str();
    desc.bindGroupLayouts = layouts;
    desc.bindGroupLayoutCount = 1;
    return ctx.makeComputePipeline(desc);
  }

  // The same for a draw of triangles into the canvas by two entries.
  static rcp<rive::ore::Pipeline> drawPipeline(
      rive::ore::Context& ctx,
      const Entries& entries,
      const char* vertexName,
      const char* fragmentName,
      rcp<rive::ore::BindGroupLayout>& layout)
  {
    using namespace rive::ore;
    const Entry* vertex = find(entries, vertexName);
    const Entry* fragment = find(entries, fragmentName);
    if (vertex == nullptr || fragment == nullptr)
      return nullptr;
    layout = makeBindGroupLayoutFromBindingMap(
        ctx,
        bindingMapForEntries(
            vertex->module.get(),
            vertex->physical.c_str(),
            fragment->module.get(),
            fragment->physical.c_str()),
        0);
    if (layout == nullptr)
      return nullptr;
    BindGroupLayout* layouts[] = {layout.get()};
    PipelineDesc desc{};
    desc.vertexModule = vertex->module.get();
    desc.fragmentModule = fragment->module.get();
    desc.vertexEntryPoint = vertex->physical.c_str();
    desc.fragmentEntryPoint = fragment->physical.c_str();
    desc.topology = PrimitiveTopology::triangleList;
    desc.colorTargets[0].format = TextureFormat::rgba8unorm;
    desc.colorCount = 1;
    desc.bindGroupLayouts = layouts;
    desc.bindGroupLayoutCount = 1;
    return ctx.makePipeline(desc);
  }

  // A group of `layout` with `buffer` whole at `binding`.
  static rcp<rive::ore::BindGroup> storageGroup(
      rive::ore::Context& ctx,
      const rcp<rive::ore::BindGroupLayout>& layout,
      uint32_t binding,
      rive::ore::Buffer* buffer)
  {
    using namespace rive::ore;
    if (layout == nullptr || buffer == nullptr)
      return nullptr;
    const BindGroupDesc::StorageEntry storage[] = {{binding, buffer, 0, 0}};
    BindGroupDesc desc;
    desc.layout = layout.get();
    desc.storageBuffers = storage;
    desc.storageBufferCount = 1;
    return ctx.makeBindGroup(desc);
  }

  // `words` zeroed words a shader writes, and a draw or dispatch reads its
  // arguments from when `indirect`.
  static rcp<rive::ore::Buffer> storageBuffer(
      rive::ore::Context& ctx,
      uint32_t words,
      bool indirect)
  {
    using namespace rive::ore;
    BufferDesc desc{};
    desc.usage = BufferUsage::storage;
    desc.extraUsage = indirect ? bufferUsageBit(BufferUsage::indirect) : 0;
    desc.size = words * sizeof(uint32_t);
    return ctx.makeBuffer(desc);
  }

  // A render pass that clears `target` to black.
  static std::unique_ptr<rive::ore::RenderPass> beginCleared(
      rive::ore::Context& ctx,
      rive::ore::TextureView* target)
  {
    using namespace rive::ore;
    ColorAttachment ca{};
    ca.view = target;
    ca.loadOp = LoadOp::clear;
    ca.storeOp = StoreOp::store;
    ca.clearColor = {0, 0, 0, 1};
    RenderPassDesc desc{};
    desc.colorAttachments[0] = ca;
    desc.colorCount = 1;
    desc.label = "ore_indirect";
    return ctx.beginRenderPass(desc);
  }

private:
  // The canvas the subclass rendered into, or null on a failure.
  rcp<RenderCanvas> renderFixture(
      rive::ore::Context& ctx,
      RenderContext* renderContext)
  {
    using namespace rive::ore;
    if (m_fixture >= ore_compute_shaders::kShaderCount ||
        strcmp(ore_compute_shaders::kShaderNames[m_fixture], m_fixtureName) !=
            0)
    {
      return nullptr;
    }
    ShaderAsset asset;
    const uint32_t* offsets = ore_compute_shaders::kShaderOffsets;
    if (!decodeBareRstb(
            asset,
            ore_compute_shaders::kShaderData + offsets[m_fixture],
            offsets[m_fixture + 1] - offsets[m_fixture]))
    {
      return nullptr;
    }
    // One module holds every entry point, or on Direct3D each has its own.
    Entries entries;
    visitShaderAssetModules(
        ctx.shaderTarget(),
        asset,
        [&](const ShaderModuleDesc& desc,
            uint32_t first,
            uint32_t count,
            const std::vector<RstbEntryView>& views) {
          rcp<ShaderModule> module = ctx.makeShaderModule(desc);
          for (uint32_t i = first; i < first + count; ++i)
            entries.push_back({views[i].logical, views[i].physical, module});
          return true;
        });

    auto canvas = renderContext->makeRenderCanvas(kSize, kSize);
    if (!canvas)
      return nullptr;
    auto target = ctx.wrapCanvasTexture(canvas.get());
    if (!target)
      return nullptr;
    m_ore.beginFrame(renderContext);
    const bool rendered = render(ctx, entries, target.get());
    m_ore.endFrame(renderContext);
    return rendered ? canvas : nullptr;
  }
#endif // ORE_INDIRECT_ACTIVE

  const uint32_t m_fixture;
  const char* const m_fixtureName;
  ore_gm::OreGMContext m_ore;
};

class OreIndirectDrawGM : public OreIndirectGM
{
public:
  OreIndirectDrawGM() : OreIndirectGM(6, "bars") {}

#ifdef ORE_INDIRECT_ACTIVE
protected:
  bool supported(const rive::ore::Features& features) const override
  {
    return features.indirectDraw;
  }

  bool render(
      rive::ore::Context& ctx,
      const Entries& entries,
      rive::ore::TextureView* target) override
  {
    using namespace rive::ore;
    rcp<BindGroupLayout> argsLayout, plainLayout, indexedLayout;
    rcp<ComputePipeline> argsPipeline = computePipeline(
        ctx,
        entries,
        "cs_bars",
        argsLayout);
    rcp<Pipeline> plainPipeline = drawPipeline(
        ctx,
        entries,
        "vs_plain",
        "fs_bar",
        plainLayout);
    rcp<Pipeline> indexedPipeline = drawPipeline(
        ctx,
        entries,
        "vs_indexed",
        "fs_bar",
        indexedLayout);

    // Nine words of zeros: the plain draw's four, then the indexed draw's
    // five. Nothing is drawn unless the dispatch writes them.
    constexpr uint32_t kIndexedOffset = 4 * sizeof(uint32_t);
    rcp<Buffer> arguments = storageBuffer(ctx, 9, true);
    static const uint16_t kCorners[6] = {0, 1, 2, 2, 1, 3};
    BufferDesc indexDesc{};
    indexDesc.usage = BufferUsage::index;
    indexDesc.size = sizeof(kCorners);
    indexDesc.data = kCorners;
    rcp<Buffer> corners = ctx.makeBuffer(indexDesc);
    rcp<BindGroup> group = storageGroup(ctx, argsLayout, 0, arguments.get());
    if (argsPipeline == nullptr || plainPipeline == nullptr ||
        indexedPipeline == nullptr || corners == nullptr || group == nullptr)
    {
      return false;
    }

    auto compute = ctx.beginComputePass({});
    if (compute == nullptr)
      return false;
    compute->setPipeline(argsPipeline.get());
    compute->setBindGroup(0, group.get());
    compute->dispatchWorkgroups(1);
    compute->finish();

    auto pass = beginCleared(ctx, target);
    if (pass == nullptr)
      return false;
    pass->setViewport(0, 0, kSize, kSize);
    pass->setPipeline(plainPipeline.get());
    pass->drawIndirect(arguments.get());
    pass->setPipeline(indexedPipeline.get());
    pass->setIndexBuffer(corners.get(), IndexFormat::uint16);
    pass->drawIndexedIndirect(arguments.get(), kIndexedOffset);
    pass->finish();
    return true;
  }
#endif // ORE_INDIRECT_ACTIVE
};

// One column for a dispatch passed 3 by 2 by 1, or when `indirect` two for
// dispatches that read their counts: within the limit, then past it.
class OreDispatchCountsGM : public OreIndirectGM
{
public:
  explicit OreDispatchCountsGM(bool indirect)
      : OreIndirectGM(7, "dispatched")
      , m_indirect(indirect)
  {}

#ifdef ORE_INDIRECT_ACTIVE
protected:
  bool supported(const rive::ore::Features& features) const override
  {
    // The fragment stage reads what ran from a storage buffer.
    return features.maxStorageBuffersInFragmentStage != 0 &&
           (!m_indirect || features.indirectDispatch);
  }

  // The column past the limit asks for 0xffffffff, which a device with that
  // for a limit would run.
  static bool boundsCounts(const rive::ore::Features& features)
  {
    return features.maxComputeWorkgroupsPerDimension < 0xffffffffu;
  }

  bool render(
      rive::ore::Context& ctx,
      const Entries& entries,
      rive::ore::TextureView* target) override
  {
    using namespace rive::ore;
    static const char* const kAsking[2] = {"cs_ask", "cs_ask_past"};
    const uint32_t columns = m_indirect ? 2 : 1;
    if (m_indirect && !boundsCounts(ctx.features()))
      return false;
    rcp<BindGroupLayout> askLayouts[2], ranLayout, showLayout;
    rcp<ComputePipeline> askPipelines[2];
    rcp<Buffer> counts[2], marks[2];
    rcp<BindGroup> askGroups[2], ranGroups[2], showGroups[2];
    rcp<ComputePipeline> ranPipeline = computePipeline(
        ctx,
        entries,
        "cs_ran",
        ranLayout);
    rcp<Pipeline> showPipeline = drawPipeline(
        ctx,
        entries,
        "vs_cover",
        "fs_ran",
        showLayout);
    if (ranPipeline == nullptr || showPipeline == nullptr)
      return false;
    for (uint32_t i = 0; i < columns; ++i)
    {
      marks[i] = storageBuffer(ctx, 8, false);
      ranGroups[i] = storageGroup(ctx, ranLayout, 1, marks[i].get());
      showGroups[i] = storageGroup(ctx, showLayout, 2, marks[i].get());
      if (ranGroups[i] == nullptr || showGroups[i] == nullptr)
        return false;
      if (!m_indirect)
        continue;
      askPipelines[i] = computePipeline(
          ctx,
          entries,
          kAsking[i],
          askLayouts[i]);
      // A word the dispatch skips, then its three counts.
      counts[i] = storageBuffer(ctx, 4, true);
      askGroups[i] = storageGroup(ctx, askLayouts[i], 0, counts[i].get());
      if (askPipelines[i] == nullptr || askGroups[i] == nullptr)
        return false;
    }

    auto compute = ctx.beginComputePass({});
    if (compute == nullptr)
      return false;
    for (uint32_t i = 0; m_indirect && i < columns; ++i)
    {
      compute->setPipeline(askPipelines[i].get());
      compute->setBindGroup(0, askGroups[i].get());
      compute->dispatchWorkgroups(1);
    }
    compute->setPipeline(ranPipeline.get());
    for (uint32_t i = 0; i < columns; ++i)
    {
      compute->setBindGroup(0, ranGroups[i].get());
      if (m_indirect)
        compute->dispatchWorkgroupsIndirect(counts[i].get(), sizeof(uint32_t));
      else
        compute->dispatchWorkgroups(3, 2, 1);
    }
    compute->finish();

    auto pass = beginCleared(ctx, target);
    if (pass == nullptr)
      return false;
    pass->setPipeline(showPipeline.get());
    const uint32_t width = kSize / columns;
    for (uint32_t i = 0; i < columns; ++i)
    {
      pass->setViewport(i * width, 0, width, kSize);
      // The triangle covers more than the viewport, which clips nothing.
      pass->setScissorRect(i * width, 0, width, kSize);
      pass->setBindGroup(0, showGroups[i].get());
      pass->draw(3);
    }
    pass->finish();
    return true;
  }
#endif // ORE_INDIRECT_ACTIVE

private:
  const bool m_indirect;
};

GMREGISTER(ore_indirect_draw, return new OreIndirectDrawGM)
GMREGISTER(ore_compute_counts, return new OreDispatchCountsGM(false))
GMREGISTER(ore_indirect_dispatch, return new OreDispatchCountsGM(true))
