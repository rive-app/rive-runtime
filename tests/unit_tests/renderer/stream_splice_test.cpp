/*
 * Copyright 2026 Rive
 */

// A second recorder's frames spliced into a host recorder's stream have to
// replay as if the host had drawn them itself, on every host frame, though the
// other recorder finishes its frames on its own thread and at its own pace.

#include "rive/renderer/cmd/deferred_render_factory.hpp"
#include "rive/renderer/cmd/deferred_replayer.hpp"
#include "rive/renderer/cmd/stream_splice.hpp"
#include "splice_test_helpers.hpp"
#include "assets/nomoon.png.hpp"
#include "rive/renderer/cmd/deferred_session.hpp"

#include <catch.hpp>
#include <thread>

// Built only where a scene can be spliced: with AnimaScript and threads.
#ifdef RIVE_SPLICED_SCENES
using namespace rive;
using namespace splice_test;
using deferred_test::TestSink;

namespace
{
constexpr ColorInt kRed = 0xffff0000;
constexpr ColorInt kBlue = 0xff0000ff;
constexpr ColorInt kGreen = 0xff00ff00;

rcp<RenderPath> rect(Factory& factory, float x)
{
  RawPath raw;
  raw.addRect(AABB(x, 0, x + 10, 10));
  return factory.makeRenderPath(raw, FillRule::nonZero);
}

// What the other recorder draws in these tests: a body, a wing that moves
// each frame, a gradient, a clip, and one paint that is two colors in a frame.
struct Scene
{
  rcp<RenderPath> body, wing;
  rcp<RenderPaint> paint;
  rcp<RenderShader> glow;

  void make(Factory& factory)
  {
    body = rect(factory, 0);
    wing = factory.makeEmptyRenderPath();
    paint = factory.makeRenderPaint();
    ColorInt colors[] = {kRed, kBlue};
    float stops[] = {0, 1};
    glow = factory.makeLinearGradient(0, 0, 10, 0, colors, stops, 2);
  }

  void draw(Renderer& renderer, int frame)
  {
    RawPath raw;
    raw.addRect(AABB(float(frame), 20, float(frame) + 5, 25));
    wing->rewind();
    wing->addRawPath(raw);
    renderer.save();
    renderer.transform(Mat2D::fromTranslate(5, 7));
    paint->color(kRed);
    renderer.drawPath(body.get(), paint.get());
    renderer.clipPath(body.get());
    // Changed after a draw: the first draw keeps the paint's old version.
    paint->color(kBlue);
    paint->shader(glow);
    renderer.drawPath(wing.get(), paint.get());
    renderer.restore();
  }
};
} // namespace

TEST_CASE(
    "a spliced frame replays as the host's own drawing would",
    "[deferred][splice]")
{
  // The host draws all of it.
  std::vector<uint8_t> alone;
  {
    cmd::DeferredFactory host;
    auto renderer = host.makeRenderer();
    auto ground = rect(host, 100);
    auto ink = host.makeRenderPaint();
    renderer->drawPath(ground.get(), ink.get());
    Scene scene;
    scene.make(host);
    renderer->save();
    scene.draw(*renderer, 1);
    renderer->restore();
    auto over = rect(host, 200);
    renderer->drawPath(over.get(), ink.get());

    TestSink sink;
    cmd::DeferredReplayer replayer;
    replay(host, replayer, sink);
    CHECK(replayer.droppedDraws() == 0);
    alone = made(sink);
  }

  // Another recorder draws the scene on a thread of its own.
  cmd::DeferredFactory host;
  host.commandBuffer().bindRecordingThread();
  auto renderer = host.makeRenderer();
  auto ground = rect(host, 100);
  auto ink = host.makeRenderPaint();
  renderer->drawPath(ground.get(), ink.get());

  cmd::SplicedFrame frame;
  std::thread other([&] {
    cmd::DeferredFactory game;
    game.commandBuffer().bindRecordingThread();
    auto gameRenderer = game.makeRenderer();
    Scene scene;
    scene.make(game);
    scene.draw(*gameRenderer, 1);
    frame = cmd::takeSplicedFrame(game);
  });
  other.join();

  cmd::SplicedStream stream(host);
  stream.submit(frame);
  stream.draw(*renderer);
  auto over = rect(host, 200);
  renderer->drawPath(over.get(), ink.get());

  TestSink sink;
  cmd::DeferredReplayer replayer;
  replay(host, replayer, sink);
  CHECK(replayer.droppedDraws() == 0);
  CHECK_FALSE(stream.lostContent());
  CHECK(made(sink) == alone);
}

namespace
{
class LateImage : public RenderImage
{
public:
  void arrive(int width, int height)
  {
    m_Width = width;
    m_Height = height;
  }
};

// Decodes a spliced stream's images itself and late, as a web session does.
class LateHost : public cmd::DeferredSession
{
public:
  LateHost() : cmd::DeferredSession(ore::ReplayCaps{}) {}
  bool decodesLaneImages() const override { return true; }
  rcp<RenderImage> decodeImage(Span<const uint8_t>) override
  {
    decoded.push_back(make_rcp<LateImage>());
    return decoded.back();
  }
  std::vector<rcp<LateImage>> decoded;
};
} // namespace

TEST_CASE(
    "a spliced recorder's image reads no size until its host has decoded it",
    "[deferred][splice]")
{
  LateHost host;
  auto renderer = host.makeRenderer();
  cmd::DeferredFactory game;
  game.awaitImageSizes();
  cmd::SplicedStream stream(host);

  rcp<RenderImage> kept = game.decodeImage(assets::nomoon_png());
  rcp<RenderImage> dropped = game.decodeImage(assets::nomoon_png());
  CHECK(kept->width() == 0);
  stream.submit(cmd::takeSplicedFrame(game));
  stream.draw(*renderer);
  host.resetFrame();
  REQUIRE(host.decoded.size() == 2);
  CHECK(stream.takeSized().empty());

  host.decoded[0]->arrive(640, 480);
  auto sized = stream.takeSized();
  REQUIRE(sized.size() == 1);
  CHECK(stream.takeSized().empty());
  game.imageSized(
      sized[0].id,
      sized[0].generation,
      sized[0].width,
      sized[0].height);
  CHECK(kept->width() == 640);
  CHECK(kept->height() == 480);
  CHECK(host.decoded[0]->unique());

  // The second never decodes, so the host holds it until its recorder lets go.
  auto* stale = static_cast<cmd::DeferredRenderImage*>(dropped.get());
  const cmd::RenderHandle staleId = stale->id();
  const uint32_t staleGeneration = stale->generation();
  CHECK_FALSE(host.decoded[1]->unique());
  dropped = nullptr;
  game.forgetUnheldImages();
  // A free is recorded at the head of the frame after.
  for (int i = 0; i < 2; i++)
  {
    stream.submit(cmd::takeSplicedFrame(game));
    stream.draw(*renderer);
    host.resetFrame();
  }
  CHECK(host.decoded[1]->unique());

  // The next image takes its id, and a size still on its way to the freed
  // one does not reach it.
  rcp<RenderImage> next = game.decodeImage(assets::nomoon_png());
  auto* reused = static_cast<cmd::DeferredRenderImage*>(next.get());
  REQUIRE(reused->id() == staleId);
  REQUIRE(reused->generation() != staleGeneration);
  game.imageSized(staleId, staleGeneration, 9, 9);
  CHECK(next->width() == 0);
  stream.release();
}

TEST_CASE(
    "the newest spliced frame draws again until another arrives",
    "[deferred][splice]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  cmd::DeferredFactory game;
  auto gameRenderer = game.makeRenderer();
  Scene scene;
  scene.make(game);

  cmd::SplicedStream stream(host);
  LogSink sink;
  cmd::DeferredReplayer replayer;
  const std::vector<ColorInt> twoColors = {kRed, kBlue};

  scene.draw(*gameRenderer, 1);
  stream.submit(cmd::takeSplicedFrame(game));
  // Three host frames while the other recorder finishes nothing new: the
  // red draw pins a version of the paint that only the first replay made.
  for (int i = 0; i < 3; i++)
  {
    stream.draw(*renderer);
    replay(host, replayer, sink);
    CHECK(sink.renderer.colors == twoColors);
    CHECK(sink.renderer.depth == 0);
  }
  CHECK(replayer.droppedDraws() == 0);
  // The paint, and the version of it the red draw holds.
  CHECK(LogPaint::alive == 2);

  // Its next frame replaces the first, old version and all.
  scene.draw(*gameRenderer, 2);
  stream.submit(cmd::takeSplicedFrame(game));
  stream.draw(*renderer);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors == twoColors);
  CHECK(replayer.droppedDraws() == 0);
  CHECK(LogPaint::alive == 2);

  // Let go of in a host frame that drew it, which still draws all of it.
  stream.draw(*renderer);
  stream.release();
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors == twoColors);
  CHECK(replayer.droppedDraws() == 0);
  replay(host, replayer, sink);
  CHECK(LogPaint::alive == 0);
}

TEST_CASE(
    "what a spliced frame freed after drawing stays until it is replaced",
    "[deferred][splice]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  cmd::DeferredFactory game;
  auto gameRenderer = game.makeRenderer();
  auto path = rect(game, 0);

  cmd::SplicedStream stream(host);
  LogSink sink;
  cmd::DeferredReplayer replayer;

  // A paint made, drawn and freed inside one frame.
  {
    auto brief = game.makeRenderPaint();
    brief->color(kGreen);
    gameRenderer->drawPath(path.get(), brief.get());
  }
  game.commandBuffer().drainDestroys();
  stream.submit(cmd::takeSplicedFrame(game));
  for (int i = 0; i < 2; i++)
  {
    stream.draw(*renderer);
    replay(host, replayer, sink);
    CHECK(sink.renderer.colors == std::vector<ColorInt>{kGreen});
  }
  CHECK(replayer.droppedDraws() == 0);
  CHECK(LogPaint::alive == 1);

  // The next frame draws without it, and it dies in the host's frame after.
  auto lasting = game.makeRenderPaint();
  lasting->color(kRed);
  gameRenderer->drawPath(path.get(), lasting.get());
  stream.submit(cmd::takeSplicedFrame(game));
  stream.draw(*renderer);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors == std::vector<ColorInt>{kRed});
  CHECK(replayer.droppedDraws() == 0);
  CHECK(LogPaint::alive == 2);
  stream.draw(*renderer);
  replay(host, replayer, sink);
  CHECK(LogPaint::alive == 1);

  stream.release();
  replayFreed(host, replayer, sink);
  CHECK(LogPaint::alive == 0);
}

TEST_CASE(
    "what the other recorder freed before a frame's draws is not held for them",
    "[deferred][splice]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  cmd::DeferredFactory game;
  auto gameRenderer = game.makeRenderer();
  auto path = rect(game, 0);
  auto lasting = game.makeRenderPaint();
  lasting->color(kRed);

  cmd::SplicedStream stream(host);
  LogSink sink;
  cmd::DeferredReplayer replayer;

  auto brief = game.makeRenderPaint();
  brief->color(kGreen);
  gameRenderer->drawPath(path.get(), brief.get());
  gameRenderer->drawPath(path.get(), lasting.get());
  stream.submit(cmd::takeSplicedFrame(game));
  stream.draw(*renderer);
  replay(host, replayer, sink);
  CHECK(LogPaint::alive == 2);

  // Freed between frames: a recorder writes its destroys at the head of the
  // frame after, where the id it had goes to a new paint.
  brief = nullptr;
  gameRenderer->drawPath(path.get(), lasting.get());
  stream.submit(cmd::takeSplicedFrame(game));
  auto reused = game.makeRenderPaint();
  reused->color(kBlue);
  gameRenderer->drawPath(path.get(), reused.get());
  stream.draw(*renderer);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors == std::vector<ColorInt>{kRed});
  CHECK(LogPaint::alive == 2);

  // Held until that frame was replaced, three paints would still be alive
  // after the host's next frame.
  stream.submit(cmd::takeSplicedFrame(game));
  stream.draw(*renderer);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors == std::vector<ColorInt>{kBlue});
  CHECK(replayer.droppedDraws() == 0);
  stream.draw(*renderer);
  replay(host, replayer, sink);
  CHECK(LogPaint::alive == 2);

  stream.release();
  replayFreed(host, replayer, sink);
  CHECK(LogPaint::alive == 0);
}

TEST_CASE(
    "a spliced frame leaves the host renderer's state as it found it",
    "[deferred][splice]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  cmd::DeferredFactory game;
  auto gameRenderer = game.makeRenderer();
  auto path = rect(game, 0);
  auto paint = game.makeRenderPaint();

  // A save the other recorder never closed, and a restore it never opened.
  gameRenderer->save();
  gameRenderer->save();
  gameRenderer->drawPath(path.get(), paint.get());
  cmd::SplicedFrame frame = cmd::takeSplicedFrame(game);
  frame.commands.insert(
      frame.commands.begin(),
      static_cast<uint8_t>(cmd::RenderCmd::restore));

  cmd::SplicedStream stream(host);
  stream.submit(frame);
  Mat2D before, after;
  renderer->transform(Mat2D::fromTranslate(3, 4));
  REQUIRE(renderer->currentTransform(&before));
  stream.draw(*renderer);
  REQUIRE(renderer->currentTransform(&after));
  CHECK(before == after);

  LogSink sink;
  cmd::DeferredReplayer replayer;
  replay(host, replayer, sink);
  CHECK(sink.renderer.depth == 0);
  CHECK(sink.renderer.colors.size() == 1);
  stream.release();
}

TEST_CASE(
    "a spliced frame with canvas content says so and draws the rest",
    "[deferred][splice]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  cmd::DeferredFactory game;
  auto gameRenderer = game.makeRenderer();
  auto path = rect(game, 0);
  auto paint = game.makeRenderPaint();
  paint->color(kRed);

  constexpr cmd::RenderHandle kCanvas = 3 | cmd::kCanvasHandleFlag;
  game.commandBuffer().append(
      static_cast<uint8_t>(cmd::RenderCmd::canvasContentBegin),
      cmd::CanvasContentPOD{kCanvas, 0xff000000});
  gameRenderer->drawPath(path.get(), paint.get());
  game.commandBuffer().append(
      static_cast<uint8_t>(cmd::RenderCmd::canvasContentEnd),
      cmd::ResIdPOD{kCanvas});
  paint->color(kBlue);
  gameRenderer->drawPath(path.get(), paint.get());

  cmd::SplicedStream stream(host);
  stream.submit(cmd::takeSplicedFrame(game));
  stream.draw(*renderer);
  CHECK(stream.lostContent());

  LogSink sink;
  cmd::DeferredReplayer replayer;
  replay(host, replayer, sink);
  // The draw into the canvas is not the screen's to make.
  CHECK(sink.renderer.colors == std::vector<ColorInt>{kBlue});
  CHECK(replayer.droppedDraws() == 0);
  stream.release();
}

#ifdef RIVE_CANVAS
TEST_CASE(
    "a lane's pipelines count on the host when the host takes its frame",
    "[deferred][splice][canvas]")
{
  ore::ReplayCaps caps;
  caps.neverWaitsOnBuilds = true;
  cmd::DeferredSession host{caps};
  cmd::DeferredSession lane{ore::ReplayCaps::from(*host.ore())};
  rcp<gpu::RenderCanvas> canvas = lane.makeUnboundContentCanvas(8, 8);
  REQUIRE(canvas != nullptr);
  ore::Context& gpu = lane.oreContext();
  rcp<ore::TextureView> view = gpu.wrapCanvasTexture(canvas.get());
  REQUIRE(view != nullptr);
  rcp<ore::ShaderModule> module = gpu.makeShaderModule({});
  ore::PipelineDesc desc{};
  desc.vertexModule = module.get();
  desc.fragmentModule = module.get();
  desc.colorCount = 1;
  rcp<ore::Pipeline> pipeline = gpu.makePipeline(desc);
  REQUIRE(pipeline != nullptr);
  ore::RenderPassDesc passDesc{};
  passDesc.colorAttachments[0].view = view.get();
  passDesc.colorCount = 1;
  auto pass = gpu.beginRenderPass(passDesc);
  REQUIRE(pass != nullptr);
  pass->setPipeline(pipeline.get());
  pass->draw(3);
  pass->finish();

  cmd::SplicedStream stream(host);
  stream.submit(cmd::takeSplicedFrame(lane));
  CHECK_FALSE(stream.lostContent());
  // Counted once, by the host, before anything replays.
  CHECK(host.pendingShaderBuilds() == 1);
  CHECK(lane.pendingShaderBuilds() == 0);

  stream.release();
  host.oreContext().drainPendingDestroys();
  const auto& bytes = host.oreContext().stream().commandBytes();
  int destroys = 0;
  for (size_t at = 0; at < bytes.size();)
  {
    ore::cmd::CommandType type;
    memcpy(&type, bytes.data() + at, sizeof(type));
    destroys += type == ore::cmd::CommandType::destroyResource;
    at += sizeof(type) + ore::cmd::orePayloadSizeOf(type);
  }
  CHECK(destroys > 0);
}

TEST_CASE(
    "what a spliced frame draws into a canvas reaches a canvas of the host's",
    "[deferred][splice][canvas]")
{
  // The other recorder is a session: it draws a box into a canvas and the
  // canvas onto its screen.
  cmd::DeferredSession game{ore::ReplayCaps()};
  auto gameRenderer = game.makeScreenRenderer();
  rcp<gpu::RenderCanvas> canvas = game.makeUnboundContentCanvas(64, 32);
  REQUIRE(canvas != nullptr);
  rcp<RenderPath> box = rect(game, 0);
  rcp<RenderPaint> paint = game.makeRenderPaint();
  paint->color(kRed);
  const uint32_t kClear = 0xff112233;
  auto drawGame = [&] {
    Renderer* into = game.beginCanvasContent(canvas.get(), kClear);
    into->drawPath(box.get(), paint.get());
    game.endCanvasContent(canvas.get());
    gameRenderer->drawImage(
        canvas->renderImage(),
        ImageSampler::LinearClamp(),
        BlendMode::srcOver,
        1);
    // A draw after the canvas's names no canvas.
    gameRenderer->drawPath(box.get(), paint.get());
  };

  cmd::DeferredSession host{ore::ReplayCaps()};
  auto hostRenderer = host.makeScreenRenderer();
  cmd::SplicedStream stream(host);
  // Twice, so the second host frame draws a canvas it was given the frame
  // before under a new id.
  for (int frame = 0; frame < 2; frame++)
  {
    CHECK_FALSE(stream.drawn());
    drawGame();
    stream.submit(cmd::takeSplicedFrame(game));
    // The host's frame holds the box drawn into the canvas, which the
    // stream's next frame may change: that one waits for the host's next.
    CHECK(stream.drawn());
    stream.draw(*hostRenderer);
    host.closeOpenRange();
    CHECK_FALSE(stream.lostContent());

    // The box was drawn inside a run of the host's canvas, which starts its
    // frame with the other recorder's clear.
    cmd::RenderCommandReader reader(
        host.commandBuffer().commandBytes(),
        host.commandBuffer().blobBytes());
    cmd::RenderHandle into = cmd::kInvalidRenderHandle;
    cmd::RenderHandle drawn = cmd::kInvalidRenderHandle;
    cmd::RenderHandle insidePath = cmd::kInvalidRenderHandle;
    cmd::RenderHandle screenPath = cmd::kInvalidRenderHandle;
    int inside = 0, runs = 0;
    uint8_t type;
    while (reader.next(type))
    {
      auto cmd = static_cast<cmd::RenderCmd>(type);
      if (cmd == cmd::RenderCmd::canvasContentBegin)
      {
        auto begin = reader.read<cmd::CanvasContentPOD>();
        CHECK(begin.clearColor == kClear);
        into = begin.canvasId;
        runs++;
      }
      else if (cmd == cmd::RenderCmd::canvasContentEnd)
      {
        reader.read<cmd::ResIdPOD>();
        into = cmd::kInvalidRenderHandle;
      }
      else if (cmd == cmd::RenderCmd::drawPath)
      {
        cmd::RenderHandle path = reader.read<cmd::DrawPathPOD>().path;
        if (into != cmd::kInvalidRenderHandle)
        {
          inside++;
          insidePath = path;
        }
        else
        {
          screenPath = path;
        }
      }
      else if (cmd == cmd::RenderCmd::drawImage)
      {
        drawn = reader.read<cmd::DrawImagePOD>().image;
      }
      else
      {
        reader.skip(cmd::payloadSizeOf(cmd));
      }
    }
    CHECK(runs == 1);
    CHECK(inside == 1);
    CHECK(screenPath == insidePath);
    bool startsFrame = false;
    for (const cmd::DeferredSegment& segment : host.recordedSegments())
    {
      startsFrame = startsFrame ||
                    (segment.target == cmd::DeferredSegment::Target::canvas &&
                     segment.startsFrame);
    }
    CHECK(startsFrame);

    // The screen draws that canvas, which is the host's own and as large.
    REQUIRE((drawn & cmd::kCanvasHandleFlag) != 0);
    RenderImage* image = host.canvasImageAt(drawn & cmd::kCanvasHandleMask);
    REQUIRE(image != nullptr);
    CHECK(image != canvas->renderImage());
    CHECK(image->width() == 64);
    CHECK(image->height() == 32);
    host.resetFrame();
  }
  stream.release();
}
#endif
#endif
