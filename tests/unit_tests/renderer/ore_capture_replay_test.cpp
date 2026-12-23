/*
 * Copyright 2026 Rive
 */

// A capture replays on a live device up to any event of its frame, and what
// its passes drew by then reads back from their targets.

#include "ore_test_backends.hpp"

#include "rive/renderer/ore/cmd/ore_capture_replay.hpp"
#include "rive/renderer/ore/cmd/ore_make_recording.hpp"
#include "rive/renderer/render_context.hpp"

#include <string>
#include <vector>

using namespace rive;
using namespace rive::gpu;
using namespace rive::ore;
using namespace rive::ore::cmd;

namespace
{
// Ids with gaps, as a capture of what was still live has.
enum : ResourceHandle
{
  kTexture = 3,
  kView = 4,
  kCanvasView = 7,
  kCanvasSample = 8,
  kHostView = 9,
  kVolume = 11,
  kVolumeView = 12,
};
constexpr uint32_t kCanvasId = 5;
constexpr uint32_t kTextureSize = 8;
constexpr uint32_t kCanvasSize = 16;

void recordClear(
    OreCommandBuffer& frame,
    ResourceHandle view,
    float red,
    float green,
    uint32_t depthSlice = kDepthSliceUndefined)
{
  BeginRenderPassCmd begin{};
  begin.label = kNoBlob;
  begin.colorCount = 1;
  begin.colors[0].view = view;
  begin.colors[0].depthSlice = depthSlice;
  begin.colors[0].resolveTarget = kInvalidHandle;
  begin.colors[0].clearR = red;
  begin.colors[0].clearG = green;
  begin.colors[0].clearA = 1;
  begin.colors[0].loadOp = LoadOp::clear;
  begin.colors[0].storeOp = StoreOp::store;
  begin.depthStencil.view = kInvalidHandle;
  frame.append(CommandType::beginRenderPass, begin);
  frame.appendOpcode(CommandType::finish);
}

OreCapture taken(OreCaptureTap& tap, const OreCommandBuffer& frame)
{
  OreCapture capture;
  tap.request([&](OreCapture taken) { capture = std::move(taken); });
  tap.onFrame(
      frame.commandBytes(),
      frame.blobBytes(),
      [](const WrapCanvasViewPOD& wrap, uint32_t& width, uint32_t& height) {
        width = height = kCanvasSize;
        return wrap.canvasId == kCanvasId;
      });
  return capture;
}

// A texture and a host canvas made in one frame, the canvas wrapped once to
// draw and once to sample, then a frame that clears the texture red and the
// canvas green.
OreCapture captureOfTwoClears()
{
  OreCaptureTap tap;
  OreCommandBuffer setup;
  TextureDesc texture;
  texture.width = kTextureSize;
  texture.height = kTextureSize;
  texture.renderTarget = true;
  recordMakeTexture(setup, kTexture, 1, texture);
  recordMakeTextureView(setup, kView, 1, TextureViewDesc{}, kTexture);
  recordWrapCanvasView(setup, kCanvasView, 1, kCanvasId);
  recordWrapCanvasView(
      setup,
      kCanvasSample,
      1,
      kCanvasId,
      WrapCanvasViewMode::sampleView);
  tap.onFrame(setup.commandBytes(), setup.blobBytes());

  OreCommandBuffer frame;
  recordClear(frame, kView, 1, 0);
  recordClear(frame, kCanvasView, 0, 1);
  return taken(tap, frame);
}

// A frame that clears the second slice of a volume red, then the host's
// target, which no capture holds.
OreCapture captureOfASliceAndTheHostTarget()
{
  OreCaptureTap tap;
  OreCommandBuffer setup;
  TextureDesc volume;
  volume.width = volume.height = kTextureSize;
  volume.depthOrArrayLayers = 2;
  volume.type = TextureType::texture3D;
  volume.renderTarget = true;
  recordMakeTexture(setup, kVolume, 1, volume);
  TextureViewDesc view;
  view.dimension = TextureViewDimension::texture3D;
  recordMakeTextureView(setup, kVolumeView, 1, view, kVolume);
  tap.onFrame(setup.commandBytes(), setup.blobBytes());

  OreCommandBuffer frame;
  recordClear(frame, kVolumeView, 1, 0, 1);
  recordWrapCanvasView(
      frame,
      kHostView,
      1,
      packTargetSize(kCanvasSize, kCanvasSize),
      WrapCanvasViewMode::targetView);
  recordClear(frame, kHostView, 0, 1);
  return taken(tap, frame);
}

const char* const kHostTargetLeftOut =
    "render pass at event 3 was not drawn again: it draws into the host's "
    "target, which a capture does not hold";

std::vector<CommandType> typesOf(const CaptureStream& stream)
{
  std::vector<CommandType> types;
  OreCommandReader reader(stream.commandBytes(), stream.blobBytes());
  CommandType type;
  while (reader.next(type))
  {
    types.push_back(type);
    reader.skip(orePayloadSizeOf(type));
  }
  return types;
}

// The first texel of `layer` of what `view` shows once `events` events have
// replayed, empty where the device reads no texture back. `failures` hears
// what the replay could not do.
std::vector<uint8_t> texelAfter(
    TestingWindow* window,
    OreCapture capture,
    size_t events,
    ResourceHandle view,
    uint32_t layer = 0,
    ReplayFailures* failures = nullptr)
{
  window->resize(32, 32);
  RenderContext* renderContext = window->renderContext();
  ore_gm::OreGMContext oreGM;
  REQUIRE(oreGM.ensureContext(renderContext));
  Context& ctx = *renderContext->getOreContext();
  if (!ctx.features().textureReadback)
  {
    return {};
  }
  // Recorded by hand, for no device.
  capture.shaderTarget = ctx.shaderTarget();
  auto frame = [&](auto&& draw) {
    ctx.earlierFramesSubmitted();
    window->beginFrame({
        .name = "ore_capture_replay",
        .clearColor = 0xff000000,
        .doClear = true,
    });
    oreGM.beginFrame(renderContext);
    draw();
    oreGM.endFrame(renderContext);
    window->endFrame();
  };
  OreResident table;
  table.failures = failures;
  TextureReadback back;
  frame([&] {
    REQUIRE(replayCapture(ctx, capture, events, table));
    auto* shown = static_cast<TextureView*>(
        table.getAs(view, OreKind::textureView));
    REQUIRE(shown != nullptr);
    REQUIRE(shown->texture() != nullptr);
    std::string error;
    const bool
        asked = readTextureBack(ctx, shown->texture(), 0, layer, back, &error);
    INFO("read back: " << error);
    REQUIRE(asked);
  });
  for (int i = 0; i < 600 && back.read->state() == BufferRead::State::pending;
       ++i)
  {
    frame([] {});
  }
  REQUIRE(back.read->state() == BufferRead::State::done);
  std::vector<uint8_t> texels = back.texels();
  REQUIRE(texels.size() >= 4);
  texels.resize(4);
  // The table goes with a frame open on no device work.
  table = OreResident();
  return texels;
}

void replaysToAnEvent(TestingWindow* window)
{
  const OreCapture capture = captureOfTwoClears();
  const std::vector<uint8_t> red = {255, 0, 0, 255};
  // The first pass only begun: replay finishes it, so its clear has landed.
  std::vector<uint8_t> begun = texelAfter(window, capture, 1, kView);
  if (begun.empty())
  {
    WARN("this device reads no texture back");
    return;
  }
  CHECK(begun == red);
  // The canvas has yet to be drawn then, and is green by the frame's end.
  CHECK(texelAfter(window, capture, 2, kCanvasView) != red);
  std::vector<uint8_t> canvas = texelAfter(window, capture, 4, kCanvasView);
  CHECK(canvas[1] == 255);
  CHECK(canvas[0] + canvas[2] == 0);
  // The wrap that samples the canvas shows what the other drew into it.
  CHECK(texelAfter(window, capture, 4, kCanvasSample) == canvas);
}

Context& contextOf(TestingWindow* window)
{
  REQUIRE(ore_gm::OreGMContext().ensureContext(window->renderContext()));
  return *window->renderContext()->getOreContext();
}

void replaysIntoASlice(TestingWindow* window)
{
  Context& ctx = contextOf(window);
  if (!ctx.features().texture3D || !ctx.features().depthSlice)
  {
    WARN("this device draws into no slice of a 3D texture");
    return;
  }
  const OreCapture capture = captureOfASliceAndTheHostTarget();
  const std::vector<uint8_t> red = {255, 0, 0, 255};
  ReplayFailures failures;
  failures.listen();
  std::vector<uint8_t>
      drawn = texelAfter(window, capture, 5, kVolumeView, 1, &failures);
  if (drawn.empty())
  {
    WARN("this device reads no texture back");
    return;
  }
  CHECK(drawn == red);
  CHECK(failures.take() == std::vector<std::string>{kHostTargetLeftOut});
  CHECK(texelAfter(window, capture, 5, kVolumeView, 0) != red);
}

void refusesAnotherBackend(TestingWindow* window)
{
  Context& ctx = contextOf(window);
  OreCapture capture = captureOfTwoClears();
  capture.shaderTarget = ctx.shaderTarget() == ShaderTarget::spirv
                             ? ShaderTarget::msl
                             : ShaderTarget::spirv;
  OreResident table;
  CHECK(!replayCapture(ctx, capture, 4, table));
  CHECK(table.objects.empty());
}

const TestingWindow::Backend kBackends[] = {
#if defined(ORE_BACKEND_METAL)
    TestingWindow::Backend::metal,
#endif
#if defined(ORE_BACKEND_VK)
    TestingWindow::Backend::vk,
#endif
#if defined(ORE_BACKEND_D3D11)
    TestingWindow::Backend::d3d,
#endif
#if defined(ORE_BACKEND_D3D12)
    TestingWindow::Backend::d3d12,
#endif
#if defined(ORE_BACKEND_GL)
    ore_test::kGLBackends[0],
#endif
};
} // namespace

TEST_CASE(
    "a capture made to stand alone ends at an event and finishes its pass",
    "[ore][cmd]")
{
  const OreCapture capture = captureOfTwoClears();
  REQUIRE(capture.hostSurfaces.size() == 1);
  CHECK(capture.hostSurfaces[0].width == kCanvasSize);
  auto through = [&](size_t events) {
    CaptureStream stream;
    // One more id than the capture names, for the canvas's stand in.
    CHECK(
        standaloneThrough(capture, events, TextureFormat::rgba8unorm, stream) ==
        kCanvasSample + 2);
    return typesOf(stream);
  };
  // The texture and its view, then one texture standing in for the canvas
  // with a view for each of its two wraps.
  std::vector<CommandType> expected = {
      CommandType::makeTexture,
      CommandType::makeTextureView,
      CommandType::makeTexture,
      CommandType::makeTextureView,
      CommandType::makeTextureView};
  CHECK(through(0) == expected);
  expected.push_back(CommandType::beginRenderPass);
  expected.push_back(CommandType::finish);
  CHECK(through(1) == expected);
  CHECK(through(2) == expected);
  expected.push_back(CommandType::beginRenderPass);
  expected.push_back(CommandType::finish);
  CHECK(through(99) == expected);
}

TEST_CASE(
    "a capture made to stand alone leaves out a pass into the host's target",
    "[ore][cmd]")
{
  const OreCapture capture = captureOfASliceAndTheHostTarget();
  CaptureStream stream;
  std::vector<std::string> unplayed;
  standaloneThrough(capture, 99, TextureFormat::rgba8unorm, stream, &unplayed);
  // Neither the host's wrap nor the pass into it.
  CHECK(
      typesOf(stream) == std::vector<CommandType>{
                             CommandType::makeTexture,
                             CommandType::makeTextureView,
                             CommandType::beginRenderPass,
                             CommandType::finish});
  CHECK(unplayed == std::vector<std::string>{kHostTargetLeftOut});
}

TEST_CASE("an ore capture replays to an event on a live device", "[ore]")
{
  if (ore_test::runOnBackends(kBackends, replaysToAnEvent) == 0)
    WARN("no Ore backend available headless; skipping");
}

TEST_CASE(
    "an ore capture replays into a slice and says what it left out",
    "[ore]")
{
  if (ore_test::runOnBackends(kBackends, replaysIntoASlice) == 0)
    WARN("no Ore backend available headless; skipping");
}

TEST_CASE("an ore capture replays only on the backend it was taken on", "[ore]")
{
  if (ore_test::runOnBackends(kBackends, refusesAnotherBackend) == 0)
    WARN("no Ore backend available headless; skipping");
}
