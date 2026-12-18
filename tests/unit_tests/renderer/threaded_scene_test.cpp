/*
 * Copyright 2026 Rive
 */

// A file on a lane of its own has to draw each of its artboards into the
// host's stream exactly as the host drawing the file itself would, keep the
// host's frame from waiting on it, and leave nothing behind in the host when
// it goes.

#include "rive/animation/state_machine_instance.hpp"
#include "rive/artboard.hpp"
#include "rive/assets/shader_asset.hpp"
#include "rive/file.hpp"
#include "rive/renderer/cmd/threaded_scene.hpp"
#include "rive/scripted/decoded_file.hpp"
#include "rive/viewmodel/viewmodel_instance.hpp"
#include "rive/viewmodel/viewmodel_instance_boolean.hpp"
#include "rive/viewmodel/viewmodel_instance_number.hpp"
#include "rive/viewmodel/viewmodel_instance_trigger.hpp"
#include "rive/viewmodel/viewmodel_instance_viewmodel.hpp"
#ifdef WITH_RIVE_SCRIPTING_WASM
#include "rive/wasm/wasm_lane_policy.hpp"
#endif
#include "common/render_context_null.hpp"
#include "splice_test_helpers.hpp"

#include <algorithm>
#include <atomic>
#include <catch.hpp>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>

// Built only where a scene can be spliced: with AnimaScript and threads.
#ifdef RIVE_SPLICED_SCENES
using namespace rive;
using namespace splice_test;
using deferred_test::TestSink;
using Clock = std::chrono::steady_clock;

namespace
{
// The host decodes and draws the file itself, as a script's
// RiveFile.artboard() does, a frame at a time.
std::vector<uint8_t> drawnByHost(const std::vector<uint8_t>& bytes, int frames)
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  ImportResult result;
  auto file = importDecodedFile(bytes, &host, &result);
  REQUIRE(file != nullptr);
  DecodedRoot root = decodedRoot(*file, nullptr);
  REQUIRE(root.artboard != nullptr);
  TestSink sink;
  cmd::DeferredReplayer replayer;
  for (int i = 0; i < frames; i++)
  {
    advanceDecodedRoot(*root.artboard, root.stateMachine.get(), kFrame);
    renderer->save();
    root.artboard->drawInternal(renderer.get());
    renderer->restore();
    replay(host, replayer, sink);
  }
  CHECK(replayer.droppedDraws() == 0);
  return made(sink);
}
} // namespace

struct LaneCaps : cmd::SplicedScene
{
  using cmd::SplicedScene::capsOf;
  using cmd::SplicedScene::offscreenOf;
};

TEST_CASE(
    "a scene on a lane of its own is told its host reads no buffers back",
    "[deferred][splice]")
{
  ore::ReplayCaps caps;
  caps.featuresKnown = true;
  caps.features.storageBuffers = true;
  caps.features.bufferReadback = true;
  cmd::DeferredSession host(caps);
  // A read's bytes have no way back across the splice.
  const ore::ReplayCaps lane = LaneCaps::capsOf(host);
  CHECK(lane.featuresKnown);
  CHECK(lane.features.storageBuffers);
  CHECK_FALSE(lane.features.bufferReadback);
}

TEST_CASE(
    "a threaded scene replays as the host drawing the file would",
    "[deferred][splice][thread]")
{
  // A character with image meshes and one with nested artboards.
  for (const char* path :
       {"assets/zombie_skins.riv", "assets/nested_remap_time_lag.riv"})
  {
    auto bytes = read(path);
    const int frames = 8;
    std::vector<uint8_t> alone = drawnByHost(bytes, frames);

    cmd::DeferredFactory host;
    host.commandBuffer().bindRecordingThread();
    auto renderer = host.makeRenderer();
    TestSink sink;
    cmd::DeferredReplayer replayer;
    {
      cmd::ThreadedScene scene(host, bytes);
      auto game = scene.open(0);
      untilLoaded(scene);
      REQUIRE(scene.state() == ArtboardLane::State::ready);
      for (int i = 0; i < frames; i++)
      {
        frame(scene, game, *renderer);
        CHECK(scene.current());
        replay(host, replayer, sink);
      }
    }
    CHECK(replayer.droppedDraws() == 0);
    INFO(path);
    CHECK(made(sink) == alone);
  }
}

TEST_CASE(
    "a root opened as its host's scene plays its first animation",
    "[deferred][splice][thread]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  std::atomic<int> opened{0};
  ArtboardLane::Options options;
  options.opened = [&](NestedEventNotifier&, const LaneLog&) { opened++; };
  // A timeline and no state machine.
  cmd::ThreadedScene scene(host, read("assets/juice.riv"), options);
  untilLoaded(scene);
  auto still = scene.open(0);
  auto played = scene.open(0, true);
  CHECK_FALSE(scene.frameOrigin(still));
  CHECK(scene.frameOrigin(played));
  for (int i = 0; i < 4; i++)
  {
    scene.advance(still, kFrame);
    frame(scene, played, *renderer);
    scene.draw(still, *renderer, kPlenty);
    host.resetFrame();
  }
  scene.settle();
  CHECK_FALSE(scene.advance(still, kFrame));
  CHECK(scene.advance(played, kFrame));
  // Its host listens to the scene alone.
  CHECK(opened.load() == 1);
}

TEST_CASE(
    "a scene's file uses unsigned shaders only where its options allow",
    "[deferred][splice][thread]")
{
  // The shader's signature taken out, so only a host that runs unsigned
  // content uses it.
  auto bytes = read("assets/animascript_shader_signed.riv");
  const uint8_t key[] = {0x8F, 0x07, 64};
  auto at = std::search(bytes.begin(), bytes.end(), key, key + 3);
  REQUIRE(at != bytes.end());
  bytes.erase(at, at + 3 + 64);
#ifdef WITH_RIVE_TOOLS
  constexpr bool kUnsignedRuns = true;
#else
  constexpr bool kUnsignedRuns = false;
#endif
  for (bool requireSigned : {true, false})
  {
    cmd::DeferredFactory host;
    auto renderer = host.makeRenderer();
    std::atomic<int> used{-1};
    ArtboardLane::Options options;
    options.requireSignedScripts = requireSigned;
    options.beforeFrame = [&](File& file) {
      int count = 0;
      for (auto asset : file.assets())
      {
        if (asset->is<ShaderAsset>() &&
            !asset->as<ShaderAsset>()->rstb().empty())
        {
          count++;
        }
      }
      used = count;
    };
    cmd::ThreadedScene scene(host, bytes, options);
    untilLoaded(scene);
    auto root = scene.open(0);
    frame(scene, root, *renderer);
    auto began = Clock::now();
    while (used.load() < 0)
    {
      REQUIRE(Clock::now() - began < kPlenty);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(used.load() == (kUnsignedRuns && !requireSigned ? 1 : 0));
    host.resetFrame();
  }
}

TEST_CASE(
    "a scene's next frame waits for the host's next once the host drew it",
    "[deferred][splice][thread]")
{
  // The next frame changes what the last one's draws drew, and a host frame
  // that already holds those draws would replay the change under them.
  cmd::DeferredFactory host;
  host.commandBuffer().bindRecordingThread();
  auto renderer = host.makeRenderer();
  TestSink sink;
  cmd::DeferredReplayer replayer;
  std::atomic<int> finished{0};
  ArtboardLane::Options options;
  options.beforeFrame = [&](File&) { finished++; };
  cmd::ThreadedScene scene(host, read("assets/zombie_skins.riv"), options);
  auto game = scene.open(0);
  untilLoaded(scene);

  frame(scene, game, *renderer);
  REQUIRE(scene.current());
  tick(scene, game);
  auto began = Clock::now();
  while (finished.load() < 2)
  {
    REQUIRE(Clock::now() - began < kPlenty);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  // Asked for again inside the same host frame, it draws the frame it drew.
  scene.draw(game, *renderer, kPlenty);
  CHECK_FALSE(scene.current());
  CHECK(Clock::now() - began < kPlenty);

  replay(host, replayer, sink);
  scene.draw(game, *renderer, kPlenty);
  CHECK(scene.current());
  replay(host, replayer, sink);
  CHECK(replayer.droppedDraws() == 0);
}

TEST_CASE(
    "a host can tell how many of a threaded scene's frames it has taken",
    "[deferred][splice][thread]")
{
  auto bytes = read("assets/off_road_car.riv");
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;

  std::atomic<bool> stall{true};
  ArtboardLane::Options options;
  options.beforeFrame = [&](File&) {
    while (stall.load())
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  };
  cmd::ThreadedScene scene(host, bytes, options);
  auto game = scene.open(0);
  untilLoaded(scene);
  CHECK(scene.frames() == 0);

  // A frame asked for and still on its way is none taken.
  frame(scene, game, *renderer, std::chrono::milliseconds(2));
  CHECK_FALSE(scene.current());
  CHECK(scene.frames() == 0);
  replay(host, replayer, sink);

  stall = false;
  frame(scene, game, *renderer);
  REQUIRE(scene.current());
  const uint64_t taken = scene.frames();
  CHECK(taken >= 1);
  replay(host, replayer, sink);

  // An answer to input alone is no frame.
  scene.pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
  scene.awaitAnswers(kPlenty);
  CHECK(scene.frames() == taken);

  frame(scene, game, *renderer);
  REQUIRE(scene.current());
  CHECK(scene.frames() == taken + 1);
}

TEST_CASE(
    "a threaded scene that is slow does not hold the host's frame",
    "[deferred][splice][thread]")
{
  auto bytes = read("assets/off_road_car.riv");
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;

  std::atomic<bool> stall{false};
  ArtboardLane::Options options;
  options.beforeFrame = [&](File&) {
    while (stall.load())
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  };
  cmd::ThreadedScene scene(host, bytes, options);
  auto game = scene.open(0);
  untilLoaded(scene);

  frame(scene, game, *renderer);
  replay(host, replayer, sink);
  REQUIRE(scene.current());
  const size_t drawn = sink.renderer.colors.size();
  REQUIRE(drawn > 0);

  // The scene hangs on its next frame. The host keeps its pace, drawing the
  // last frame the scene finished.
  stall = true;
  for (int i = 0; i < 5; i++)
  {
    auto began = Clock::now();
    frame(scene, game, *renderer, std::chrono::milliseconds(2));
    // The scene would hold it for good.
    CHECK(Clock::now() - began < kPlenty / 2);
    CHECK_FALSE(scene.current());
    replay(host, replayer, sink);
    CHECK(sink.renderer.colors.size() == drawn);
  }

  // The host can tell how long the scene has been inside that frame.
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK(scene.busyFor() >= std::chrono::milliseconds(20));

  // It comes back, and its next frame is the newest tick: no backlog.
  stall = false;
  frame(scene, game, *renderer);
  CHECK(scene.current());
  CHECK(scene.busyFor().count() == 0);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors.size() == drawn);
  CHECK(replayer.droppedDraws() == 0);
}

TEST_CASE(
    "a threaded scene leaves nothing in the host when it goes",
    "[deferred][splice][thread]")
{
  auto bytes = read("assets/off_road_car.riv");
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  REQUIRE(LogPaint::alive == 0);
  {
    cmd::ThreadedScene scene(host, bytes);
    auto game = scene.open(0);
    untilLoaded(scene);
    for (int i = 0; i < 3; i++)
    {
      scene.pointer(game, ArtboardLane::Pointer::move, Vec2D(10, 10));
      frame(scene, game, *renderer);
      replay(host, replayer, sink);
    }
    CHECK(LogPaint::alive > 0);
    // Gone with a tick still on its way.
    tick(scene, game);
  }
  replayFreed(host, replayer, sink);
  CHECK(LogPaint::alive == 0);
  CHECK(replayer.droppedDraws() == 0);
}

#ifndef __has_feature
#define __has_feature(x) 0
#endif

// ASan's larger frames overflow WAMR's native stack check at instantiate.
#if defined(WITH_RIVE_SCRIPTING_WASM) && defined(WITH_RIVE_TOOLS) &&           \
    !defined(__SANITIZE_ADDRESS__) && !__has_feature(address_sanitizer)
// Built from assets/rml/threaded_game.
constexpr const char* kGame = "assets/threaded_game.riv";
constexpr ColorInt kRed = 0xffff0000;
constexpr ColorInt kBlue = 0xff0000ff;

// Sets how long a call on the host's own thread may run, until it goes.
struct MainCallBudget
{
  ScriptingLimits before = ScriptingLimits::get();
  explicit MainCallBudget(uint32_t ms)
  {
    ScriptingLimits limits = before;
    limits.mainCallBudgetMs = ms;
    ScriptingLimits::set(limits);
  }
  ~MainCallBudget() { ScriptingLimits::set(before); }
};

// A scene that may stay busy for limit.
ArtboardLane::Options stopAfter(std::chrono::milliseconds limit)
{
  ArtboardLane::Options options;
  options.stopAfter = limit;
  return options;
}

template <typename T>
T* mirrored(ArtboardLane& scene, uint32_t instance, const char* name)
{
  auto data = scene.data(instance);
  REQUIRE(data != nullptr);
  auto value = data->propertyValue(name);
  return value != nullptr && value->is<T>() ? value->template as<T>() : nullptr;
}

// How long each advance of the game's script spins, from its next frame.
void stall(ArtboardLane& scene, uint32_t instance, float ms)
{
  mirrored<ViewModelInstanceNumber>(scene, instance, "stall")
      ->propertyValue(ms);
}

TEST_CASE(
    "a threaded scene runs the file's scripts on its thread",
    "[deferred][splice][thread][wasm]")
{
  auto bytes = read(kGame);
  const int frames = 6;
  std::vector<uint8_t> alone = drawnByHost(bytes, frames);

  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  TestSink sink;
  cmd::DeferredReplayer replayer;
  {
    cmd::ThreadedScene scene(host, bytes);
    auto game = scene.open(0);
    untilLoaded(scene);
    for (int i = 0; i < frames; i++)
    {
      frame(scene, game, *renderer);
      REQUIRE(scene.current());
      replay(host, replayer, sink);
    }
  }
  CHECK(replayer.droppedDraws() == 0);
  CHECK(made(sink) == alone);
}

TEST_CASE(
    "a threaded scene's scripts run beside the host's own",
    "[deferred][splice][thread][wasm]")
{
  auto bytes = read(kGame);
  const int frames = 20;
  std::vector<uint8_t> alone = drawnByHost(bytes, frames);

  // The host plays the same game itself, a VM on each thread.
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  ImportResult result;
  auto file = importDecodedFile(bytes, &host, &result);
  REQUIRE(file != nullptr);
  DecodedRoot own = decodedRoot(*file, nullptr);
  REQUIRE(own.artboard != nullptr);

  cmd::DeferredFactory other;
  auto otherRenderer = other.makeRenderer();
  TestSink sink, ownSink;
  cmd::DeferredReplayer replayer, ownReplayer;
  {
    cmd::ThreadedScene scene(other, bytes);
    auto game = scene.open(0);
    untilLoaded(scene);
    for (int i = 0; i < frames; i++)
    {
      tick(scene, game);
      advanceDecodedRoot(*own.artboard, own.stateMachine.get(), kFrame);
      renderer->save();
      own.artboard->drawInternal(renderer.get());
      renderer->restore();
      replay(host, ownReplayer, ownSink);
      scene.draw(game, *otherRenderer, kPlenty);
      REQUIRE(scene.current());
      replay(other, replayer, sink);
    }
  }
  CHECK(replayer.droppedDraws() == 0);
  CHECK(made(sink) == alone);
  CHECK(made(ownSink) == alone);
}

TEST_CASE(
    "a threaded scene's scripts hear the pointer",
    "[deferred][splice][thread][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  cmd::ThreadedScene scene(host, read(kGame));
  auto game = scene.open(0);
  untilLoaded(scene);

  frame(scene, game, *renderer);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors == std::vector<ColorInt>{kRed});

  scene.pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
  frame(scene, game, *renderer);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors == std::vector<ColorInt>{kBlue});
  CHECK(replayer.droppedDraws() == 0);
}

TEST_CASE(
    "a threaded scene's view model is mirrored in its host",
    "[deferred][splice][thread][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  cmd::ThreadedScene scene(host, read(kGame));
  untilLoaded(scene);
  auto game = scene.open(0);
  CHECK(scene.size(game) == Vec2D(400, 300));

  auto score = mirrored<ViewModelInstanceNumber>(scene, game, "score");
  auto finished = mirrored<ViewModelInstanceTrigger>(scene, game, "finished");
  auto wants = mirrored<ViewModelInstanceBoolean>(
      scene,
      game,
      "wantsTextInput");
  REQUIRE(score != nullptr);
  REQUIRE(finished != nullptr);
  REQUIRE(wants != nullptr);
  CHECK(scene.data(game)->propertyValue("absent") == nullptr);
  // One kind's name asked for as another finds nothing.
  CHECK(mirrored<ViewModelInstanceBoolean>(scene, game, "score") == nullptr);

  // What a frame changed shows with the host's next advance.
  auto host_frame = [&] {
    host.resetFrame();
    frame(scene, game, *renderer);
  };
  // The script counts presses into score and fires finished on the third.
  for (int press = 1; press <= 3; press++)
  {
    scene.pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
    host_frame();
    host_frame();
    CHECK(score->propertyValue() == press);
    CHECK(finished->propertyValue() == (press == 3 ? 1 : 0));
  }

  // The host's writes reach the scene, and a fire of the host's is not said
  // back to it.
  wants->propertyValue(true);
  finished->trigger();
  host_frame();
  host_frame();
  CHECK(wants->propertyValue());
  CHECK(score->propertyValue() == 3);
  CHECK(finished->propertyValue() == 2);

  // A write the script then changes settles on the script's value.
  score->propertyValue(10);
  scene.pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
  host_frame();
  host_frame();
  CHECK(score->propertyValue() == 4);
}

TEST_CASE(
    "a threaded scene hears input at once and answers without a frame",
    "[deferred][splice][thread][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  std::atomic<int> frames{0};
  ArtboardLane::Options options;
  options.beforeFrame = [&](File&) { frames++; };
  cmd::ThreadedScene scene(host, read(kGame), options);
  untilLoaded(scene);
  auto game = scene.open(0);
  auto score = mirrored<ViewModelInstanceNumber>(scene, game, "score");
  REQUIRE(score != nullptr);
  frame(scene, game, *renderer);
  REQUIRE(scene.current());
  const int drawn = frames.load();

  // A press with no advance: the script hears it, and what it changed
  // comes back, with nothing drawn for it.
  scene.pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
  scene.flush();
  auto began = Clock::now();
  while (score->propertyValue() != 1)
  {
    REQUIRE(Clock::now() - began < kPlenty);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    scene.settle();
  }
  CHECK(scene.answers(game).pointer != 0);
  CHECK(scene.answers(game).bounded);
  CHECK(frames.load() == drawn);
  CHECK(scene.current());

  // A frame's changes show once it is taken and the host settles.
  scene.pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
  host.resetFrame();
  frame(scene, game, *renderer);
  scene.settle();
  CHECK(score->propertyValue() == 2);
  CHECK(frames.load() == drawn + 1);
}

TEST_CASE(
    "a threaded scene answers and fills its mirror ahead of its first frame",
    "[deferred][splice][thread][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  std::atomic<int> frames{0};
  ArtboardLane::Options options;
  options.beforeFrame = [&](File&) { frames++; };
  cmd::ThreadedScene scene(host, read(kGame), options);
  untilLoaded(scene);
  auto game = scene.open(0);
  auto score = mirrored<ViewModelInstanceNumber>(scene, game, "score");
  REQUIRE(score != nullptr);
  scene.pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
  auto began = Clock::now();
  while (!scene.awaitSettled(std::chrono::milliseconds(10)))
  {
    REQUIRE(Clock::now() - began < kPlenty);
  }
  CHECK(score->propertyValue() == 1);
  CHECK(scene.answers(game).pointer != 0);
  CHECK(frames.load() == 0);

  // The open's frame is still its next.
  frame(scene, game, *renderer);
  CHECK(frames.load() == 1);
  CHECK(scene.current());
}

TEST_CASE(
    "a threaded scene whose frames outlast the wait is not waited for",
    "[deferred][splice][thread]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  ArtboardLane::Options options;
  options.beforeFrame = [](File&) {
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
  };
  cmd::ThreadedScene scene(host, read("assets/off_road_car.riv"), options);
  auto game = scene.open(0);
  untilLoaded(scene);
  // Until it knows how long the scene's frames take, the host waits.
  for (int i = 0; i < 3; i++)
  {
    host.resetFrame();
    frame(scene, game, *renderer);
    REQUIRE(scene.current());
  }

  // Five draws that would each wait 20 ms for a frame that takes 60.
  auto began = Clock::now();
  for (int i = 0; i < 5; i++)
  {
    host.resetFrame();
    frame(scene, game, *renderer, std::chrono::milliseconds(20));
  }
  CHECK(Clock::now() - began < std::chrono::milliseconds(50));
  host.resetFrame();
}

namespace
{
// Closes the instance it hears from, as a script's listener may.
struct Closer : public ViewModelInstanceValueDelegate
{
  ArtboardLane* scene = nullptr;
  ArtboardLane::Instance instance = 0;
  int heard = 0;
  void valueChanged() override
  {
    heard++;
    scene->close(instance);
  }
};
} // namespace

TEST_CASE(
    "a listener may close the artboard whose change it is hearing",
    "[deferred][splice][thread][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  cmd::ThreadedScene scene(host, read(kGame));
  untilLoaded(scene);
  auto game = scene.open(0);
  auto other = scene.open(0);
  rcp<ViewModelInstance> data = scene.data(game);
  REQUIRE(data != nullptr);
  ViewModelInstanceValue* score = data->propertyValue("score");
  REQUIRE(score != nullptr);
  Closer closer;
  closer.scene = &scene;
  closer.instance = game;
  score->addDelegate(&closer);

  scene.pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
  frame(scene, game, *renderer);
  scene.settle();
  CHECK(closer.heard == 1);
  score->removeDelegate(&closer);
  CHECK(scene.data(game) == nullptr);

  // The file's other artboard goes on.
  host.resetFrame();
  frame(scene, other, *renderer);
  CHECK(scene.current());
  host.resetFrame();
}

namespace
{
// Writes the value it hears change back to one of its own, once.
struct Overwriter : public ViewModelInstanceValueDelegate
{
  ViewModelInstanceNumber* value = nullptr;
  int heard = 0;
  void valueChanged() override
  {
    heard++;
    value->propertyValue(50);
  }
};
} // namespace

TEST_CASE(
    "what a listener writes over a change it hears outlasts those behind it",
    "[deferred][splice][thread][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  cmd::ThreadedScene scene(host, read(kGame));
  untilLoaded(scene);
  auto game = scene.open(0);
  auto score = mirrored<ViewModelInstanceNumber>(scene, game, "score");
  REQUIRE(score != nullptr);
  frame(scene, game, *renderer);
  scene.settle();
  Overwriter over;
  over.value = score;
  score->addDelegate(&over);

  // Two presses, each answered with the score it came to, before the host
  // looks at either.
  for (int press = 0; press < 2; press++)
  {
    scene.pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
    scene.flush();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  scene.settle();
  // The listener's write is newer than the second press's score.
  CHECK(over.heard == 1);
  CHECK(score->propertyValue() == 50);

  // The scene heard it too, and says nothing else of the score.
  for (int i = 0; i < 3; i++)
  {
    host.resetFrame();
    frame(scene, game, *renderer);
    scene.settle();
  }
  CHECK(over.heard == 1);
  CHECK(score->propertyValue() == 50);
  score->removeDelegate(&over);
  host.resetFrame();
}

TEST_CASE(
    "a mirror says back what a listener wrote over the change it heard",
    "[deferred][splice]")
{
  LaneSchema schema;
  schema.viewModels.push_back(
      {"Game", {{"score", LaneSchema::Kind::number, 0, 0}}});
  auto definitions = schema.define();
  LaneData data;
  rcp<ViewModelInstance> mirror = data.mirror(schema, 0, definitions);
  REQUIRE(mirror != nullptr);
  auto score = mirror->propertyValue("score")->as<ViewModelInstanceNumber>();

  // The other side's change is not this side's to say back.
  LaneData::Change change;
  change.number = 7;
  data.apply(change, false);
  CHECK(score->propertyValue() == 7);
  CHECK(data.take().empty());

  Overwriter over;
  over.value = score;
  score->addDelegate(&over);
  change.number = 8;
  data.apply(change, false);
  score->removeDelegate(&over);
  auto said = data.take();
  REQUIRE(said.size() == 1);
  CHECK(said[0].number == 50);

  // A side whose instance lacks the value has nothing to say of it.
  LaneData without;
  without.bind(schema, 0, nullptr);
  REQUIRE(without.slotCount() == 1);
  without.apply(change, true);
  CHECK(without.take().empty());
}

namespace
{
// How many instances hang under one whose view models each hold fanout
// properties.
size_t instancesUnder(ViewModelInstance* instance, uint32_t fanout)
{
  size_t count = 1;
  for (uint32_t id = 0; id < fanout; id++)
  {
    ViewModelInstanceValue* value = instance->propertyValue(id);
    if (value == nullptr || !value->is<ViewModelInstanceViewModel>())
    {
      continue;
    }
    rcp<ViewModelInstance> child = value->as<ViewModelInstanceViewModel>()
                                       ->referenceViewModelInstance();
    if (child != nullptr)
    {
      count += instancesUnder(child.get(), fanout);
    }
  }
  return count;
}
} // namespace

TEST_CASE(
    "a mirror's walk ends at its limit however its view models nest",
    "[deferred][splice]")
{
  // Six view models, each holding ten of the next: a hundred thousand
  // instances, were every one of them made.
  constexpr uint32_t kFanout = 10;
  constexpr uint32_t kLevels = 6;
  LaneSchema schema;
  for (uint32_t level = 0; level < kLevels; level++)
  {
    LaneSchema::ViewModel viewModel;
    viewModel.name = "Level";
    for (uint32_t id = 0; id < kFanout; id++)
    {
      viewModel.properties.push_back(
          level + 1 < kLevels
              ? LaneSchema::
                    Property{"child", LaneSchema::Kind::viewModel, id, level + 1}
              : LaneSchema::Property{"leaf", LaneSchema::Kind::number, id, 0});
    }
    schema.viewModels.push_back(std::move(viewModel));
  }
  auto definitions = schema.define();
  LaneData host;
  rcp<ViewModelInstance> mirror = host.mirror(schema, 0, definitions);
  REQUIRE(mirror != nullptr);
  CHECK(instancesUnder(mirror.get(), kFanout) <= 4096);

  // The side that binds what is there stops at the same slot.
  LaneData lane;
  lane.bind(schema, 0, mirror.get());
  CHECK(lane.slotCount() == host.slotCount());
}

TEST_CASE(
    "a mirror follows a nested view model that is replaced",
    "[deferred][splice]")
{
  LaneSchema schema;
  schema.viewModels.push_back(
      {"Game", {{"player", LaneSchema::Kind::viewModel, 0, 1}}});
  schema.viewModels.push_back(
      {"Player", {{"score", LaneSchema::Kind::number, 0, 0}}});
  auto definitions = schema.define();
  // The file's own instances, made as a mirror makes its own.
  LaneData maker, otherMaker;
  rcp<ViewModelInstance> game = maker.mirror(schema, 0, definitions);
  rcp<ViewModelInstance> substitute = otherMaker.mirror(schema, 1, definitions);
  REQUIRE(game != nullptr);
  REQUIRE(substitute != nullptr);
  auto player = game->propertyValue("player")->as<ViewModelInstanceViewModel>();
  rcp<ViewModelInstance> first = player->referenceViewModelInstance();
  auto score = [](const rcp<ViewModelInstance>& of) {
    return of->propertyValue("score")->as<ViewModelInstanceNumber>();
  };

  LaneData lane;
  lane.bind(schema, 0, game.get());
  REQUIRE(lane.slotCount() == 1);
  score(first)->propertyValue(5);
  auto said = lane.take();
  REQUIRE(said.size() == 1);
  CHECK(said[0].number == 5);

  // Another player takes its place: the slot is its score from then on.
  score(substitute)->propertyValue(9);
  player->referenceViewModelInstance(substitute);
  said = lane.take();
  REQUIRE(said.size() == 1);
  CHECK(said[0].number == 9);
  score(first)->propertyValue(6);
  CHECK(lane.take().empty());
  score(substitute)->propertyValue(10);
  said = lane.take();
  REQUIRE(said.size() == 1);
  CHECK(said[0].number == 10);

  // What the other side writes lands on it too.
  LaneData::Change change;
  change.number = 3;
  lane.apply(change, true);
  CHECK(score(substitute)->propertyValue() == 3);
}

TEST_CASE(
    "a threaded scene at rest asks for a frame once it hears something",
    "[deferred][splice][thread]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  cmd::ThreadedScene scene(host, read("assets/artboardclipping.riv"));
  untilLoaded(scene);
  auto game = scene.open(0);
  // Nothing in the file moves, so it comes to rest.
  bool moving = true;
  for (int i = 0; i < 60 && moving; i++)
  {
    host.resetFrame();
    moving = scene.advance(game, kFrame);
    scene.draw(game, *renderer, kPlenty);
  }
  REQUIRE_FALSE(moving);

  // What it hears may move it, which only its next frame says.
  scene.pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
  scene.flush();
  host.resetFrame();
  CHECK(scene.advance(game, kFrame));
  scene.draw(game, *renderer, kPlenty);
  host.resetFrame();
  CHECK_FALSE(scene.advance(game, kFrame));
  scene.draw(game, *renderer, kPlenty);
  host.resetFrame();
}

TEST_CASE(
    "a threaded scene at rest says so though its frames come late",
    "[deferred][splice][thread]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  ArtboardLane::Options options;
  options.beforeFrame = [](File&) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  };
  cmd::ThreadedScene scene(host, read("assets/artboardclipping.riv"), options);
  untilLoaded(scene);
  auto game = scene.open(0);
  // A host that does not wait, in the order a script's calls come: each
  // frame is drawn a host frame after it was asked for.
  bool moving = true;
  for (int i = 0; i < 60 && moving; i++)
  {
    host.resetFrame();
    moving = scene.advance(game, kFrame);
    scene.flush();
    scene.draw(game, *renderer, std::chrono::microseconds(0));
    scene.settle();
    scene.flush();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK_FALSE(moving);
  host.resetFrame();
}

TEST_CASE(
    "a trigger the scene fires is heard though its host fired it since",
    "[deferred][splice][thread][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  cmd::ThreadedScene scene(host, read(kGame));
  untilLoaded(scene);
  auto game = scene.open(0);
  auto finished = mirrored<ViewModelInstanceTrigger>(scene, game, "finished");
  REQUIRE(finished != nullptr);
  frame(scene, game, *renderer);
  scene.settle();

  // The third press fires it in the scene, whose answer waits unseen while
  // the host fires it too.
  for (int press = 0; press < 3; press++)
  {
    scene.pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
    scene.flush();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  finished->trigger();
  for (int i = 0; i < 3; i++)
  {
    host.resetFrame();
    frame(scene, game, *renderer);
    scene.settle();
  }
  // One fire of each.
  CHECK(finished->propertyValue() == 2);
  host.resetFrame();
}

TEST_CASE(
    "a threaded scene is not stopped for the time its host was away",
    "[deferred][splice][thread]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  auto slow = std::make_shared<std::atomic<bool>>(false);
  ArtboardLane::Options options;
  options.stopAfter = std::chrono::milliseconds(1500);
  options.beforeFrame = [slow](File&) {
    if (slow->exchange(false))
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(2200));
    }
  };
  cmd::ThreadedScene scene(host, read("assets/off_road_car.riv"), options);
  auto game = scene.open(0);
  untilLoaded(scene);
  frame(scene, game, *renderer);
  host.resetFrame();

  // The scene is inside one frame for longer than its limit, most of it
  // with its host away, as a device asleep is: the host saw a second of it.
  *slow = true;
  tick(scene, game);
  std::this_thread::sleep_for(std::chrono::milliseconds(2000));
  CHECK(scene.state() == ArtboardLane::State::ready);
  frame(scene, game, *renderer);
  CHECK(scene.current());
  host.resetFrame();
}

TEST_CASE(
    "the artboards of a threaded scene's file draw apart",
    "[deferred][splice][thread][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  cmd::ThreadedScene scene(host, read(kGame));
  untilLoaded(scene);
  REQUIRE(scene.artboards().size() == 1);
  CHECK(scene.artboards()[0].size == Vec2D(400, 300));
  CHECK(scene.artboards()[0].viewModel >= 0);

  // Two of the same artboard, each with its own state, one frame for both.
  auto first = scene.open(0);
  auto second = scene.open(0);
  scene.pointer(second, ArtboardLane::Pointer::down, Vec2D(5, 5));
  scene.advance(first, kFrame);
  scene.advance(second, kFrame);
  scene.draw(first, *renderer, kPlenty);
  scene.draw(second, *renderer, kPlenty);
  CHECK(scene.current());
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors == std::vector<ColorInt>{kRed, kBlue});
  CHECK(sink.renderer.depth == 0);

  // Only the one the host draws is drawn, wherever it draws it.
  scene.advance(first, kFrame);
  scene.advance(second, kFrame);
  scene.draw(second, *renderer, kPlenty);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors == std::vector<ColorInt>{kBlue});

  // One that is closed leaves the other as it was.
  scene.close(second);
  frame(scene, first, *renderer);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors == std::vector<ColorInt>{kRed});
  CHECK(replayer.droppedDraws() == 0);
}

TEST_CASE(
    "a threaded scene whose script stalls does not hold the host's frame",
    "[deferred][splice][thread][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  cmd::ThreadedScene scene(host, read(kGame));
  auto game = scene.open(0);
  untilLoaded(scene);
  frame(scene, game, *renderer);
  replay(host, replayer, sink);
  REQUIRE(scene.current());

  // Each advance of the script now spins for 40 ms.
  stall(scene, game, 40);
  int late = 0;
  for (int i = 0; i < 30; i++)
  {
    frame(scene, game, *renderer, std::chrono::milliseconds(2));
    late += scene.current() ? 0 : 1;
    // The last frame the script finished, whole.
    replay(host, replayer, sink);
    CHECK(sink.renderer.colors.size() == 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(8));
  }
  // Host frames went by while the script was still inside one of its own.
  CHECK(late > 0);

  // The script is unharmed, and catches up once it stops stalling.
  stall(scene, game, 0);
  for (int i = 0; i < 2; i++)
  {
    frame(scene, game, *renderer);
    replay(host, replayer, sink);
  }
  CHECK(scene.current());
  CHECK(sink.renderer.colors.size() == 1);
  CHECK(replayer.droppedDraws() == 0);
}

#ifdef RIVE_CANVAS
TEST_CASE(
    "a scene on a lane of its own is told what its host's device rasters",
    "[deferred][splice]")
{
  ore::ReplayCaps caps;
  caps.featuresKnown = true;
  cmd::DeferredSession host(caps);
  CHECK(LaneCaps::offscreenOf(host).canvases == 0);
  CHECK(LaneCaps::offscreenOf(host).layerMasks == 0);
  auto renderContext = RenderContextNULL::MakeContext();
  host.bindRenderContext(renderContext.get());
  CHECK(LaneCaps::offscreenOf(host).canvases == 1);
  CHECK(LaneCaps::offscreenOf(host).layerMasks == 1);
  // A device that failed to compose a mask.
  host.layerMaskFailed()->store(true);
  CHECK(LaneCaps::offscreenOf(host).canvases == 1);
  CHECK(LaneCaps::offscreenOf(host).layerMasks == 0);
}

// A session that says how large each canvas drawn into was.
struct RasterHost : cmd::DeferredSession
{
  RasterHost() : cmd::DeferredSession(ore::ReplayCaps()) {}
  std::vector<uint32_t> widths;
  Renderer* beginCanvasContent(gpu::RenderCanvas* canvas, uint32_t clearColor)
      override
  {
    widths.push_back(canvas->width());
    return cmd::DeferredSession::beginCanvasContent(canvas, clearColor);
  }
};

TEST_CASE(
    "what a scene on a lane rasters offscreen reaches a canvas of its host's",
    "[deferred][splice][thread][canvas]")
{
  // An artboard cached as a bitmap, and one that fills a shape with another.
  struct Rastered
  {
    const char* path;
    const char* artboard;
  };
  const Rastered rastered = GENERATE(
      Rastered{"assets/cache_as_bitmap_test.riv", nullptr},
      Rastered{"assets/paint_artboard_bind.riv", "Host"});
  // A host with no device draws no canvas, so the scene draws vectors.
  const bool device = GENERATE(false, true);
  auto renderContext = RenderContextNULL::MakeContext();
  RasterHost host;
  host.bindRenderContext(device ? renderContext.get() : nullptr);
  auto renderer = host.makeScreenRenderer();
  cmd::ThreadedScene scene(host, read(rastered.path));
  untilLoaded(scene);
  REQUIRE(scene.state() == ArtboardLane::State::ready);
  size_t artboard = 0;
  if (rastered.artboard != nullptr)
  {
    while (artboard < scene.artboards().size() &&
           scene.artboards()[artboard].name != rastered.artboard)
    {
      artboard++;
    }
    REQUIRE(artboard < scene.artboards().size());
  }
  auto root = scene.open(artboard);
  INFO(rastered.path);
  frame(scene, root, *renderer);
  REQUIRE(scene.current());
  CHECK(host.widths.empty() != device);
  host.resetFrame();
  if (!device)
  {
    return;
  }

  // Drawn twice as large, it rasters again near twice the size: a fill's
  // raster comes in steps of 64. Its frame may be asked for before the draw
  // that places it, as a script's host does, or by the draw alone.
  enum class Asked
  {
    withDraw,
    beforeDraw,
    byDraw,
  };
  const Asked asked = GENERATE(
      Asked::withDraw,
      Asked::beforeDraw,
      Asked::byDraw);
  const uint32_t width = host.widths.back();
  bool moving = true;
  for (int i = 0; i < 100 && (i < 3 || moving); i++)
  {
    renderer->save();
    renderer->transform(Mat2D::fromScale(2, 2));
    if (asked != Asked::byDraw || i >= 3)
    {
      moving = scene.advance(root, kFrame);
    }
    if (asked == Asked::beforeDraw)
    {
      scene.flush();
    }
    scene.draw(root, *renderer, kPlenty);
    // A second draw elsewhere in the same host frame places nothing.
    renderer->transform(Mat2D::fromScale(4, 4));
    scene.draw(root, *renderer, kPlenty);
    renderer->restore();
    scene.settle();
    host.resetFrame();
  }
  CHECK(host.widths.back() * 2 > width * 3);
  CHECK(host.widths.back() < width * 3);
  // Placed by both draws in turn, it would never come to rest.
  CHECK_FALSE(moving);
}

// Built from assets/rml/canvas_game.
constexpr const char* kCanvasGame = "assets/canvas_game.riv";

// A canvas game on a thread, its host a session, and frames of that host.
struct CanvasHost
{
  cmd::DeferredSession host{ore::ReplayCaps()};
  std::unique_ptr<Renderer> renderer = host.makeScreenRenderer();
  // While set, the game's next frame does not finish.
  std::shared_ptr<std::atomic<bool>>
      stalled = std::make_shared<std::atomic<bool>>(false);
  // Frames the game began.
  std::shared_ptr<std::atomic<int>> began = std::make_shared<std::atomic<int>>(
      0);
  std::unique_ptr<cmd::ThreadedScene> scene;
  std::vector<uint32_t> games;
  // Flushes before its draws and settles after them, as a script's host
  // does: it meets a late frame in its next draw, not its next advance.
  bool scripted = false;
  int frames = 0;
  bool intoCanvas = false;

  explicit CanvasHost(int instances = 1)
  {
    ArtboardLane::Options options;
    options.beforeFrame = [stalled = stalled, began = began](File&) {
      (*began)++;
      while (stalled->load())
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    };
    scene = std::make_unique<cmd::ThreadedScene>(
        host,
        read(kCanvasGame),
        options);
    for (int i = 0; i < instances; i++)
    {
      games.push_back(scene->open(0));
    }
    untilLoaded(*scene);
    REQUIRE(scene->state() == ArtboardLane::State::ready);
    for (uint32_t game : games)
    {
      REQUIRE(scene->data(game) != nullptr);
    }
  }

  void frame(std::chrono::microseconds patience = kPlenty)
  {
    for (uint32_t game : games)
    {
      scene->advance(game, kFrame);
    }
    if (scripted)
    {
      scene->flush();
    }
    frames++;
    draw(patience);
  }

  // A host frame that only draws, as one whose scene is paused does.
  void draw(std::chrono::microseconds patience = kPlenty)
  {
    for (uint32_t game : games)
    {
      scene->draw(game, *renderer, patience);
    }
    if (scripted)
    {
      scene->settle();
    }
    host.closeOpenRange();
    for (const cmd::DeferredSegment& segment : host.recordedSegments())
    {
      intoCanvas = intoCanvas || segment.target == Target::canvas;
    }
    host.resetFrame();
  }

  void untilBegun(int frame)
  {
    auto since = Clock::now();
    while (began->load() < frame)
    {
      REQUIRE(Clock::now() - since < kPlenty);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

  // Host frames that wait for no frame, the game held inside its next for
  // the first of them, until the scene says it may stop. Whether it did.
  bool comesToRest(bool draws = true, int heldFor = 0)
  {
    bool moving = true;
    for (int i = 0; i < 1000 && moving; i++)
    {
      *stalled = i < heldFor;
      if (draws)
      {
        draw(std::chrono::microseconds(0));
      }
      else
      {
        host.resetFrame();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      moving = scene->advance(games[0], kFrame);
      scene->flush();
    }
    *stalled = false;
    return !moving;
  }

  // In step, then a frame the game is still inside when its host draws,
  // then the host frame that finds the next one trailing it.
  void fallBehind()
  {
    for (int i = 0; i < 5; i++)
    {
      frame();
      REQUIRE(scene->current());
    }
    REQUIRE(intoCanvas);
    *stalled = true;
    int late = began->load() + 1;
    frame(std::chrono::milliseconds(50));
    REQUIRE_FALSE(scene->current());
    // Inside it before it may finish, or the next ask could join it.
    untilBegun(late);
    *stalled = false;
    auto since = Clock::now();
    while (scene->busyFor().count() != 0)
    {
      REQUIRE(Clock::now() - since < kPlenty);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    int asked = began->load() + 1;
    frame();
    REQUIRE_FALSE(scene->current());
    // Begun apart from the next, or the game would answer both as one and
    // be in step by chance.
    untilBegun(asked);
  }
};

TEST_CASE(
    "a scene that draws into a canvas is drawn in step again after a late "
    "frame",
    "[deferred][splice][thread][wasm][canvas]")
{
  CanvasHost host(GENERATE(1, 2));
  host.scripted = GENERATE(false, true);
  host.fallBehind();

  // One host frame draws the frame that trailed and asks for none, then
  // each draws the frame it asked for.
  host.frame();
  CHECK(host.scene->current());
  for (int i = 0; i < 4; i++)
  {
    host.frame();
    CHECK(host.scene->current());
  }
  // The turn that asked for no frame kept its time.
  host.scene->settle();
  for (uint32_t game : host.games)
  {
    auto elapsed = mirrored<ViewModelInstanceNumber>(
        *host.scene,
        game,
        "elapsed");
    REQUIRE(elapsed != nullptr);
    CHECK(elapsed->propertyValue() == Approx(host.frames * kFrame));
  }
}

TEST_CASE(
    "a scene still inside a frame is asked for the next by a host that "
    "draws it",
    "[deferred][splice][thread][wasm][canvas]")
{
  CanvasHost host;
  host.scripted = GENERATE(false, true);
  for (int i = 0; i < 5; i++)
  {
    host.frame();
  }
  REQUIRE(host.intoCanvas);
  *host.stalled = true;
  int late = host.began->load() + 1;
  host.frame(std::chrono::milliseconds(1));
  host.untilBegun(late);
  host.frame(std::chrono::milliseconds(1));
  *host.stalled = false;
  // It goes straight on to that one: a slow scene draws as fast as it can,
  // not once for every second frame of its host's.
  host.untilBegun(late + 1);
}

TEST_CASE(
    "a scene its host steps without drawing keeps its time and draws no "
    "frames",
    "[deferred][splice][thread][wasm][canvas]")
{
  CanvasHost host;
  host.scripted = GENERATE(false, true);
  host.fallBehind();

  // A hidden window's host goes on stepping, and sending input, for what
  // the scene's scripts do besides draw.
  uint32_t game = host.games[0];
  int before = host.began->load();
  for (int i = 0; i < 20; i++)
  {
    host.scene->pointer(game, ArtboardLane::Pointer::move, Vec2D(1, 1));
    tick(*host.scene, game);
    host.frames++;
    // A turn each, as steps a refresh apart are.
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  auto since = Clock::now();
  while (host.scene->busyFor().count() != 0)
  {
    REQUIRE(Clock::now() - since < kPlenty);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  // One frame at most: a second could not be taken until the host drew.
  CHECK(host.began->load() <= before + 1);

  // Drawn again, it is where those steps took it once it may skip a turn.
  for (int i = 0; i < 20; i++)
  {
    host.frame();
  }
  CHECK(host.scene->current());
  host.scene->settle();
  auto elapsed = mirrored<ViewModelInstanceNumber>(
      *host.scene,
      game,
      "elapsed");
  REQUIRE(elapsed != nullptr);
  CHECK(elapsed->propertyValue() == Approx(host.frames * kFrame));
}

TEST_CASE(
    "a scene whose host pauses once it trails is asked for its next step",
    "[deferred][splice][thread][wasm][canvas]")
{
  CanvasHost host;
  host.scripted = GENERATE(false, true);
  host.fallBehind();

  // Drawn again with no time given, the host has the frame that trailed,
  // so its next step has nothing to wait for.
  host.draw();
  REQUIRE(host.scene->current());
  int asked = host.began->load() + 1;
  host.frame();
  CHECK(host.began->load() == asked);
  CHECK(host.scene->current());
}

TEST_CASE(
    "a scene that comes to rest on a step keeps its host going until it has "
    "the picture",
    "[deferred][splice][thread][wasm][canvas]")
{
  CanvasHost host;
  host.scripted = true;
  bool draws = GENERATE(true, false);
  uint32_t game = host.games[0];
  // At rest three steps after it fell behind, which took it seven.
  mirrored<ViewModelInstanceNumber>(*host.scene, game, "rest")
      ->propertyValue(10);
  host.fallBehind();
  // Each answered before the next, or the scene would take two as one step.
  for (int i = 0; i < 12; i++)
  {
    tick(*host.scene, game);
    host.scene->awaitAnswers(kPlenty);
  }
  // Heard to rest, in a host frame that could take no frame of it.
  CHECK(host.scene->advance(game, kFrame));
  host.scene->flush();

  uint64_t before = host.began->load();
  CHECK(host.comesToRest(draws));
  // It has a frame the scene began after its steps.
  CHECK(host.scene->frames() > before);
}

TEST_CASE(
    "a scene its host woke that rests again on a step keeps its host going "
    "until it has the picture",
    "[deferred][splice][thread][wasm][canvas]")
{
  CanvasHost host;
  host.scripted = true;
  uint32_t game = host.games[0];
  auto rest = mirrored<ViewModelInstanceNumber>(*host.scene, game, "rest");
  // Each advance answered before the next, so the game's steps are counted.
  rest->propertyValue(7);
  int steps = 0;
  bool moving = true;
  for (; steps < 30 && moving; steps++)
  {
    moving = host.scene->advance(game, kFrame);
    host.scene->flush();
    host.scene->awaitAnswers(kPlenty);
    host.draw();
  }
  REQUIRE_FALSE(moving);

  // A write wakes it for one advance, a frame the game is still inside
  // when the next, on which it rests again, goes to it as a step.
  rest->propertyValue(steps + 2);
  *host.stalled = true;
  int woken = host.began->load() + 1;
  tick(*host.scene, game);
  host.untilBegun(woken);
  tick(*host.scene, game);
  *host.stalled = false;
  host.draw();
  host.scene->awaitAnswers(kPlenty);

  // Its next frame comes thirty host frames late.
  uint64_t before = host.began->load();
  CHECK(host.comesToRest(true, 30));
  CHECK(host.scene->frames() > before);
}

TEST_CASE(
    "a scene is not settled while a frame its host cannot take yet holds "
    "what it changed",
    "[deferred][splice][thread][wasm][canvas]")
{
  CanvasHost host;
  for (int i = 0; i < 5; i++)
  {
    host.frame();
  }
  // Two frames asked of a game still inside the first.
  *host.stalled = true;
  int late = host.began->load() + 1;
  host.frame(std::chrono::microseconds(0));
  host.untilBegun(late);
  host.frame(std::chrono::microseconds(0));
  *host.stalled = false;
  // Inside the second, or it would answer the next turn with it.
  host.untilBegun(late + 1);
  // A write makes it a turn. The first frame holds the host's, and the
  // turn's answer passes the second.
  mirrored<ViewModelInstanceNumber>(*host.scene, host.games[0], "rest")
      ->propertyValue(1000);
  CHECK_FALSE(host.scene->awaitSettled(kPlenty));
  CHECK_FALSE(host.scene->current());
  host.draw();
  CHECK(host.scene->awaitSettled(kPlenty));
  CHECK(host.scene->current());
}

TEST_CASE(
    "a scene at rest lets its host rest however it advances it",
    "[deferred][splice][thread][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  ArtboardLane::Options options;
  bool slow = GENERATE(false, true);
  if (slow)
  {
    options.beforeFrame = [](File&) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    };
  }
  cmd::ThreadedScene scene(host, read("assets/artboardclipping.riv"), options);
  untilLoaded(scene);
  auto drawn = scene.open(0);
  auto other = scene.open(0);
  // Twice a draw, as two of a script host's calls, and one it never draws.
  bool flushes = GENERATE(false, true);
  auto patience = slow ? std::chrono::microseconds(0) : kPlenty;
  bool moving = true;
  for (int i = 0; i < 300 && moving; i++)
  {
    host.resetFrame();
    moving = scene.advance(drawn, kFrame / 2);
    if (flushes)
    {
      scene.flush();
    }
    moving = scene.advance(other, kFrame) || moving;
    moving = scene.advance(drawn, kFrame / 2) || moving;
    scene.flush();
    scene.draw(drawn, *renderer, patience);
    scene.settle();
    std::this_thread::sleep_for(std::chrono::milliseconds(slow ? 3 : 0));
  }
  CHECK_FALSE(moving);
  host.resetFrame();
}
#endif
#endif

#if defined(WITH_RIVE_SCRIPTING_WASM) && defined(WITH_RIVE_TOOLS) &&           \
    !defined(__SANITIZE_ADDRESS__) && !__has_feature(address_sanitizer)
TEST_CASE(
    "a threaded scene's scripts take the scene's limit, not the host's",
    "[deferred][splice][thread][wasm]")
{
  // A call on the host's own thread may run 50 ms; the scene's far longer.
  MainCallBudget budget(50);
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  cmd::ThreadedScene scene(
      host,
      read(kGame),
      stopAfter(std::chrono::seconds(60)));
  auto game = scene.open(0);
  untilLoaded(scene);

  // Each advance of the script spins three times what the host's may.
  stall(scene, game, 150);
  for (int i = 0; i < 3; i++)
  {
    frame(scene, game, *renderer);
    REQUIRE(scene.current());
    replay(host, replayer, sink);
    CHECK(sink.renderer.colors.size() == 1);
  }
  CHECK(scene.state() == ArtboardLane::State::ready);
  CHECK(replayer.droppedDraws() == 0);
  stall(scene, game, 0);
  tick(scene, game);
}

TEST_CASE(
    "a threaded scene whose script runs past its limit ends where it was",
    "[deferred][splice][thread][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  cmd::ThreadedScene scene(
      host,
      read(kGame),
      stopAfter(std::chrono::milliseconds(100)));
  auto game = scene.open(0);
  CHECK(scene.stopAfter() == std::chrono::milliseconds(100));
  untilLoaded(scene);
  frame(scene, game, *renderer);
  replay(host, replayer, sink);
  REQUIRE(scene.state() == ArtboardLane::State::ready);
  CHECK(sink.renderer.colors.size() == 1);

  // One advance of the script now asks for far longer than it may have.
  stall(scene, game, 20000);
  auto began = Clock::now();
  while (scene.state() != ArtboardLane::State::stopped)
  {
    REQUIRE(Clock::now() - began < kPlenty);
    frame(scene, game, *renderer, std::chrono::milliseconds(2));
    replay(host, replayer, sink);
    // A host's frames come no faster.
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  // Stopped at its limit, long before the script would have returned.
  CHECK(Clock::now() - began < std::chrono::seconds(15));

  // It asks for no more frames, and what it last drew stays.
  CHECK_FALSE(scene.advance(game, kFrame));
  scene.draw(game, *renderer, kPlenty);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors.size() == 1);
  CHECK(replayer.droppedDraws() == 0);
}

TEST_CASE(
    "a threaded scene whose limit is set again while stuck runs on",
    "[deferred][splice][thread][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  cmd::ThreadedScene scene(
      host,
      read(kGame),
      stopAfter(std::chrono::seconds(2)));
  auto game = scene.open(0);
  untilLoaded(scene);

  // One advance of the script takes well over what a frame may.
  stall(scene, game, 3000);
  tick(scene, game);
  while (scene.busyFor() < std::chrono::milliseconds(1500))
  {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  // The same limit, which counts from now.
  scene.stopAfter(std::chrono::seconds(2));
  scene.draw(game, *renderer, kPlenty);
  CHECK(scene.current());
  CHECK(scene.state() == ArtboardLane::State::ready);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors.size() == 1);
  CHECK(replayer.droppedDraws() == 0);
  stall(scene, game, 0);
  tick(scene, game);
}

TEST_CASE(
    "a threaded scene let go of inside a stuck call ends the call",
    "[deferred][splice][thread][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  // The scene's thread holds the token for as long as it lives.
  auto token = std::make_shared<int>(0);
  Clock::time_point began;
  {
    ArtboardLane::Options options = stopAfter(std::chrono::seconds(60));
    options.beforeFrame = [token](File&) {};
    cmd::ThreadedScene scene(host, read(kGame), std::move(options));
    auto game = scene.open(0);
    options = ArtboardLane::Options();
    untilLoaded(scene);
    frame(scene, game, *renderer);

    // Its script is half a minute into one call, with as long again to go.
    stall(scene, game, 30000);
    tick(scene, game);
    while (scene.busyFor() < std::chrono::milliseconds(20))
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    began = Clock::now();
  }
  // Its thread, and with it everything the game held, goes long before the
  // call would have returned.
  while (token.use_count() > 1)
  {
    REQUIRE(Clock::now() - began < std::chrono::seconds(15));
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}
#endif

TEST_CASE(
    "a threaded scene inside a long frame does not hold the host when it goes",
    "[deferred][splice][thread]")
{
  auto bytes = read("assets/off_road_car.riv");
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  REQUIRE(LogPaint::alive == 0);

  // The scene's thread holds the gate for as long as it lives.
  struct Gate
  {
    std::atomic<bool> stall{false};
    std::atomic<bool> inside{false};
  };
  auto gate = std::make_shared<Gate>();
  Clock::time_point began;
  {
    ArtboardLane::Options options;
    options.beforeFrame = [gate](File&) {
      while (gate->stall.load())
      {
        gate->inside = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    };
    cmd::ThreadedScene scene(host, bytes, std::move(options));
    auto game = scene.open(0);
    options = ArtboardLane::Options();
    untilLoaded(scene);
    frame(scene, game, *renderer);
    replay(host, replayer, sink);
    CHECK(LogPaint::alive > 0);

    gate->stall = true;
    tick(scene, game);
    while (!gate->inside.load())
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    began = Clock::now();
  }
  // The frame would hold it for good.
  CHECK(Clock::now() - began < kPlenty / 2);
  // What the scene made in the host goes without waiting for its thread.
  replayFreed(host, replayer, sink);
  CHECK(LogPaint::alive == 0);
  CHECK(replayer.droppedDraws() == 0);

  // Its thread ends with its frame.
  REQUIRE(gate.use_count() == 2);
  gate->stall = false;
  began = Clock::now();
  while (gate.use_count() > 1)
  {
    REQUIRE(Clock::now() - began < kPlenty);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

TEST_CASE(
    "a threaded scene given bytes that are no file fails and draws nothing",
    "[deferred][splice][thread]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  cmd::ThreadedScene scene(host, std::vector<uint8_t>{1, 2, 3, 4});
  auto game = scene.open(0);
  untilLoaded(scene);
  CHECK(scene.state() == ArtboardLane::State::failed);
  CHECK(scene.importResult() == ImportResult::malformed);
  CHECK_FALSE(scene.advance(game, kFrame));
  scene.draw(game, *renderer, kPlenty);
  CHECK(host.commandBuffer().empty());
}

TEST_CASE(
    "an instance of an artboard a threaded scene's file lacks draws nothing",
    "[deferred][splice][thread]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  cmd::ThreadedScene scene(host, read("assets/off_road_car.riv"));
  untilLoaded(scene);
  CHECK(scene.state() == ArtboardLane::State::ready);
  auto none = scene.open(scene.artboards().size());
  CHECK(scene.data(none) == nullptr);
  frame(scene, none, *renderer);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors.empty());
  CHECK(replayer.droppedDraws() == 0);
}

TEST_CASE(
    "a threaded scene's loading is not held to its limit",
    "[deferred][splice][thread]")
{
  // A large file may take long to load, compiled first as it may be.
  cmd::DeferredFactory host;
  ArtboardLane::Options options;
  options.stopAfter = std::chrono::milliseconds(1);
  options.beforeFrame = [](File&) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  };
  cmd::ThreadedScene scene(host, read("assets/off_road_car.riv"), options);
  auto game = scene.open(0);
  untilLoaded(scene);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  CHECK(scene.state() == ArtboardLane::State::ready);

  // A frame is.
  tick(scene, game);
  auto began = Clock::now();
  while (scene.state() != ArtboardLane::State::stopped)
  {
    REQUIRE(Clock::now() - began < kPlenty);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

TEST_CASE(
    "a threaded scene its host stops ends with its last frame left",
    "[deferred][splice][thread]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  cmd::ThreadedScene scene(host, read("assets/off_road_car.riv"));
  auto game = scene.open(0);
  untilLoaded(scene);
  frame(scene, game, *renderer);
  replay(host, replayer, sink);
  const size_t drawn = sink.renderer.colors.size();
  REQUIRE(drawn > 0);

  scene.stop();
  CHECK(scene.state() == ArtboardLane::State::stopped);
  CHECK_FALSE(scene.advance(game, kFrame));
  scene.draw(game, *renderer, kPlenty);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors.size() == drawn);
  CHECK(replayer.droppedDraws() == 0);
}

TEST_CASE(
    "a threaded scene the host stops drawing queues no frames",
    "[deferred][splice][thread]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  cmd::ThreadedScene scene(host, read("assets/off_road_car.riv"));
  auto game = scene.open(0);
  untilLoaded(scene);
  frame(scene, game, *renderer);
  replay(host, replayer, sink);
  const size_t drawn = sink.renderer.colors.size();
  REQUIRE(drawn > 0);

  // Advanced but not drawn: what each frame made and freed still reaches
  // the host, so nothing waits for a draw.
  for (int i = 0; i < 20; i++)
  {
    tick(scene, game);
    replay(host, replayer, sink);
    CHECK(sink.renderer.colors.empty());
  }
  frame(scene, game, *renderer);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors.size() == drawn);
  CHECK(replayer.droppedDraws() == 0);
}
#endif
