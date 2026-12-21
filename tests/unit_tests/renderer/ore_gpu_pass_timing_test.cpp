/*
 * Copyright 2026 Rive
 */

// A backend that times passes hands back a row for every pass of a profiled
// frame, render or compute, under the pass's label and the tag the frame
// began with.

#include "ore_test_backends.hpp"

#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/ore/ore_render_pass.hpp"
#include "rive/renderer/render_canvas.hpp"
#include "rive/renderer/render_context.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

using namespace rive;
using namespace rive::gpu;
using namespace rive::ore;

namespace
{
constexpr uint32_t kSize = 64;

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

// Draws one labelled pass of each kind a frame, over two measures run back
// to back as rive-cli runs them, and returns how many frames the measure
// that heard fewer heard. Nothing is drawn between them, so each has to
// drain its own frames, and neither may hear the other's.
size_t hearPasses(TestingWindow* window)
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

  std::vector<std::string> expected = {"clear target"};
  if (ctx.features().computeShaders)
  {
    expected.push_back("idle compute");
  }
  struct Measure
  {
    uint64_t firstTag;
    uint64_t frames;
  };
  size_t fewest = SIZE_MAX;
  for (Measure measure : {Measure{1, 4}, Measure{101, 1}})
  {
    std::map<uint64_t, std::vector<std::string>> heard;
    bool wentBackwards = false;
    ctx.setGpuPassTimingSink(
        [&](uint64_t tag, const std::vector<Context::GpuPassTiming>& passes) {
          std::vector<std::string>& labels = heard[tag];
          for (const Context::GpuPassTiming& pass : passes)
          {
            labels.push_back(pass.label);
            wentBackwards = wentBackwards || !(pass.milliseconds >= 0.0);
          }
        });
    ctx.setGpuProfiling(true);
    for (uint64_t frame = 0; frame < measure.frames; ++frame)
    {
      ctx.setGpuProfileTag(measure.firstTag + frame);
      window->beginFrame({
          .name = "ore_gpu_pass_timing",
          .clearColor = 0xff000000,
          .doClear = true,
      });
      oreGM.beginFrame(renderContext);
      std::string error;
      RenderPassDesc clear{};
      clear.label = "clear target";
      clear.colorAttachments[0].view = target.get();
      clear.colorAttachments[0].loadOp = LoadOp::clear;
      clear.colorAttachments[0].storeOp = StoreOp::store;
      clear.colorCount = 1;
      auto render = ctx.beginRenderPass(clear, &error);
      INFO("beginRenderPass: " << error);
      REQUIRE(render != nullptr);
      render->finish();
      if (ctx.features().computeShaders)
      {
        ComputePassDesc idle{};
        idle.label = "idle compute";
        auto compute = ctx.beginComputePass(idle, &error);
        INFO("beginComputePass: " << error);
        REQUIRE(compute != nullptr);
        compute->finish();
      }
      oreGM.endFrame(renderContext);
      window->endFrame();
    }
    ctx.flushGpuPassTimings();
    ctx.setGpuProfiling(false);
    ctx.setGpuProfileTag(0);
    ctx.setGpuPassTimingSink(nullptr);

    CHECK(!wentBackwards);
    for (const auto& frame : heard)
    {
      INFO("frame tagged " << frame.first);
      CHECK(frame.first >= measure.firstTag);
      CHECK(frame.first < measure.firstTag + measure.frames);
      CHECK(frame.second == expected);
    }
    fewest = std::min(fewest, heard.size());
  }
  return fewest;
}

void timesPasses(TestingWindow* window) { CHECK(hearPasses(window) != 0); }

// A virtual Apple GPU or a GL with no timer queries times nothing.
void timesPassesWhereItCan(TestingWindow* window)
{
  if (hearPasses(window) == 0)
    WARN("this device cannot time passes, so none was timed");
}
} // namespace

#if defined(ORE_BACKEND_METAL)
TEST_CASE("ore metal times each pass of a profiled frame", "[ore]")
{
  if (ore_test::runOnBackends(kMetal, timesPassesWhereItCan) == 0)
    WARN("Metal is not available headless; skipping");
}
#endif

#if defined(ORE_BACKEND_VK)
TEST_CASE("ore vulkan times each pass of a profiled frame", "[ore]")
{
  if (ore_test::runOnBackends(kVulkan, timesPasses) == 0)
    WARN("Vulkan is not available headless; skipping");
}
#endif

#if defined(ORE_BACKEND_D3D11)
TEST_CASE("ore d3d11 times each pass of a profiled frame", "[ore]")
{
  if (ore_test::runOnBackends(kD3D11, timesPasses) == 0)
    WARN("D3D11 is not available headless; skipping");
}
#endif

#if defined(ORE_BACKEND_D3D12)
TEST_CASE("ore d3d12 times each pass of a profiled frame", "[ore]")
{
  if (ore_test::runOnBackends(kD3D12, timesPasses) == 0)
    WARN("D3D12 is not available headless; skipping");
}
#endif

#if defined(ORE_BACKEND_GL)
TEST_CASE("ore gl times each pass of a profiled frame", "[ore]")
{
  if (ore_test::runOnBackends(ore_test::kGLBackends, timesPassesWhereItCan) ==
      0)
    WARN("GL is not available headless; skipping");
}
#endif
