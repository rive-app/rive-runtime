/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/cmd/process_scene.hpp"

#ifndef __has_feature
#define __has_feature(x) 0
#endif

// ASan's larger frames overflow WAMR's native stack check at instantiate.
#if defined(RIVE_PROCESS_SCENE) && defined(WITH_RIVE_SCRIPTING_WASM) &&        \
    defined(WITH_RIVE_TOOLS) && !defined(__SANITIZE_ADDRESS__) &&              \
    !__has_feature(address_sanitizer)
#include "rive/renderer/cmd/deferred_replayer.hpp"
#include "rive/scripted/decoded_file.hpp"
#include "rive/viewmodel/viewmodel_instance.hpp"
#include "rive/viewmodel/viewmodel_instance_number.hpp"
#include "rive/viewmodel/viewmodel_instance_string.hpp"
#ifdef WITH_RIVE_SCRIPTNET
#include "rive/scriptnet/net.hpp"
#endif
#include "splice_test_helpers.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>

using namespace rive;
using namespace splice_test;
using deferred_test::TestSink;
using Clock = std::chrono::steady_clock;

namespace
{
// Built from assets/rml/threaded_game.
constexpr const char* kGame = "assets/threaded_game.riv";

// A scene's child is this binary, at the test below.
void childIsThisBinary()
{
  cmd::ProcessScene::setChildArguments({"[scene-child]"});
}

// The file on a lane of the kind asked for, loaded.
std::unique_ptr<ArtboardLane> open(
    cmd::DeferredFactory& host,
    const std::vector<uint8_t>& bytes,
    bool process,
    ArtboardLane::Options options = ArtboardLane::Options())
{
  options.process = process;
  std::unique_ptr<ArtboardLane> scene(host.makeArtboardLane(
      Span<const uint8_t>(bytes.data(), bytes.size()),
      options));
  REQUIRE(scene != nullptr);
  REQUIRE(scene->inProcess() == process);
  untilLoaded(*scene);
  REQUIRE(scene->state() == ArtboardLane::State::ready);
  return scene;
}

ViewModelInstanceNumber* number(
    ArtboardLane& scene,
    uint32_t instance,
    const char* name)
{
  auto data = scene.data(instance);
  REQUIRE(data != nullptr);
  auto value = data->propertyValue(name);
  REQUIRE(value != nullptr);
  return value->as<ViewModelInstanceNumber>();
}

bool alive(int process) { return kill(process, 0) == 0 || errno != ESRCH; }

#ifdef WITH_RIVE_SCRIPTNET
// A network that answers each request at once, with its address as the body
// or one of bodyBytes, or holds them all.
class TestNet : public scriptnet::Provider
{
public:
  explicit TestNet(bool holds, size_t bodyBytes = 0)
      : m_holds(holds)
      , m_bodyBytes(bodyBytes)
  {}
  void start(scriptnet::RequestId id, const scriptnet::HttpRequest& request)
      override
  {
    starts++;
    if (request.url == kPress)
    {
      presses++;
    }
    if (m_holds)
    {
      return;
    }
    scriptnet::HttpResponse response;
    response.status = 200;
    response.url = request.url;
    if (m_bodyBytes != 0)
    {
      response.body.assign(m_bodyBytes, 'a');
    }
    else
    {
      response.body.assign(request.url.begin(), request.url.end());
    }
    scriptnet::complete(id, std::move(response));
  }
  void abort(scriptnet::RequestId) override { aborts++; }
  std::atomic<int> starts{0};
  std::atomic<int> aborts{0};
  // Of what the game asks from a press.
  std::atomic<int> presses{0};
  static constexpr const char* kPress = "https://example.com/press";

private:
  bool m_holds;
  size_t m_bodyBytes;
};

// The host's network for a scope, under the default limits, which leaves none
// and the limits as they were.
struct NetScope
{
  explicit NetScope(rcp<scriptnet::Provider> net) : limits(scriptnet::limits())
  {
    scriptnet::setLimits(scriptnet::NetLimits());
    scriptnet::setProvider(std::move(net));
  }
  ~NetScope()
  {
    scriptnet::setProvider(nullptr);
    scriptnet::setLimits(limits);
  }
  scriptnet::NetLimits limits;
};

// Has the game fetch url, and gives what it said came of it once it has.
std::string fetched(
    cmd::DeferredFactory& host,
    ArtboardLane& scene,
    uint32_t game,
    Renderer& renderer,
    const std::string& url)
{
  auto data = scene.data(game);
  auto said = data->propertyValue("said")->as<ViewModelInstanceString>();
  auto got = number(scene, game, "got");
  got->propertyValue(0);
  data->propertyValue("ask")->as<ViewModelInstanceString>()->propertyValue(url);
  auto began = Clock::now();
  while (got->propertyValue() == 0)
  {
    REQUIRE(Clock::now() - began < kPlenty);
    host.resetFrame();
    frame(scene, game, renderer);
    scene.settle();
    // As a host's own artboard does each frame.
    scriptnet::poll();
  }
  return std::to_string(static_cast<int>(got->propertyValue())) + " " +
         said->propertyValue();
}
#endif
} // namespace

TEST_CASE("a scene's child process", "[.scene-child]")
{
  _exit(cmd::runSceneChild(cmd::kSceneChildSocket));
}

// A child with an import of its own, which logs its host's note as an error.
// A note of "flood" has it log without end from its first frame as fast as
// it can, and one of "flood later" from its third, a line each millisecond.
TEST_CASE(
    "a scene's child process with its own import",
    "[.scene-child-import]")
{
  static LaneLog log;
  static int floodFrom = 0;
  static int frames = 0;
  ArtboardLane::Options options;
  options.import = [](Span<const uint8_t> bytes,
                      Factory* factory,
                      ImportResult* result,
                      const LaneImport& lane) {
    log = lane.log;
    floodFrom = lane.note == "flood" ? 1 : lane.note == "flood later" ? 3 : 0;
    lane.log(true, lane.note);
    return importDecodedFile(bytes, factory, result);
  };
  options.beforeFrame = [](File&) {
    frames++;
    while (floodFrom != 0 && frames >= floodFrom)
    {
      log(false, "still here");
      if (floodFrom != 1)
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
  };
  _exit(cmd::runSceneChild(cmd::kSceneChildSocket, options));
}

TEST_CASE(
    "a lane imports as its host says and logs to it",
    "[deferred][splice][process][thread][wasm]")
{
  const bool process = GENERATE(false, true);
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  std::vector<std::pair<bool, std::string>> lines;
  ArtboardLane::Options options;
  options.note = "from the host";
  options.log = [&](bool error, const std::string& text) {
    lines.push_back({error, text});
  };
  // A thread's import. A process has its child's, which logs an error.
  options.import = [](Span<const uint8_t> bytes,
                      Factory* factory,
                      ImportResult* result,
                      const LaneImport& lane) {
    lane.log(false, lane.note);
    return importDecodedFile(bytes, factory, result);
  };
  options.childArguments = {"[scene-child-import]"};
  auto scene = open(host, read(kGame), process, options);
  REQUIRE(lines.size() == 1);
  CHECK(lines[0].first == process);
  CHECK(lines[0].second == "from the host");

  auto game = scene->open(0);
  frame(*scene, game, *renderer);
  CHECK(scene->current());
  scene.reset();
  host.resetFrame();
}

TEST_CASE(
    "a scene in a process draws what one on a thread does",
    "[deferred][splice][process][wasm]")
{
  childIsThisBinary();
  auto bytes = read(kGame);
  auto drawn = [&](bool process) {
    cmd::DeferredFactory host;
    auto renderer = host.makeRenderer();
    TestSink sink;
    cmd::DeferredReplayer replayer;
    {
      auto scene = open(host, bytes, process);
      auto game = scene->open(0);
      for (int i = 0; i < 6; i++)
      {
        if (i == 3)
        {
          scene->pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
        }
        frame(*scene, game, *renderer);
        REQUIRE(scene->current());
        replay(host, replayer, sink);
      }
    }
    CHECK(replayer.droppedDraws() == 0);
    return made(sink);
  };
  CHECK(drawn(true) == drawn(false));
}

TEST_CASE(
    "a scene in a process hears its host and mirrors its view model",
    "[deferred][splice][process][wasm]")
{
  childIsThisBinary();
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  auto scene = open(host, read(kGame), true);
  REQUIRE(scene->artboards().size() == 1);
  CHECK(scene->stoppable());
  auto game = scene->open(0);
  CHECK(scene->size(game) == Vec2D(400, 300));
  auto score = number(*scene, game, "score");

  auto host_frame = [&] {
    host.resetFrame();
    frame(*scene, game, *renderer);
  };
  host_frame();
  scene->pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
  host_frame();
  // What a frame changed shows with the host's next advance.
  host_frame();
  CHECK(score->propertyValue() == 1);
  CHECK(scene->answers(game).pointer != 0);
  host.resetFrame();
}

TEST_CASE(
    "a scene stuck in a process is killed where it is",
    "[deferred][splice][process][wasm]")
{
  childIsThisBinary();
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  auto scene = open(host, read(kGame), true);
  auto game = scene->open(0);
  int child = static_cast<cmd::ProcessScene&>(*scene).childProcess();
  frame(*scene, game, *renderer);
  number(*scene, game, "stall")->propertyValue(600000);
  auto began = Clock::now();
  while (scene->busyFor() < std::chrono::milliseconds(50))
  {
    REQUIRE(Clock::now() - began < kPlenty);
    host.resetFrame();
    frame(*scene, game, *renderer, std::chrono::milliseconds(1));
    // A host's frames come no faster.
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(scene->state() == ArtboardLane::State::ready);
  REQUIRE(alive(child));

  began = Clock::now();
  scene.reset();
  CHECK(Clock::now() - began < std::chrono::seconds(1));
  CHECK_FALSE(alive(child));
  host.resetFrame();
}

TEST_CASE(
    "a scene on a lane answers for the key or text its host waits on",
    "[deferred][splice][process][thread][wasm]")
{
  childIsThisBinary();
  for (bool process : {false, true})
  {
    INFO("in a process: " << process);
    cmd::DeferredFactory host;
    auto renderer = host.makeRenderer();
    auto scene = open(host, read(kGame), process);
    auto game = scene->open(0);
    frame(*scene, game, *renderer);
    // A host hears keys between its frames.
    host.resetFrame();
    // Before it hears one it answers as if it took it.
    CHECK(scene->answers(game).key);
    CHECK(scene->answers(game).text);

    // Nothing in the game takes a key or text, which only the answer to
    // this one says: the one before it is that default.
    scene->key(game, Key::tab, KeyModifiers::none, true, false);
    scene->awaitAnswers(kPlenty);
    CHECK_FALSE(scene->answers(game).key);
    // After an advance it stays in that turn, unsent, and is answered with
    // its frame.
    scene->advance(game, kFrame);
    scene->text(game, "a");
    scene->awaitAnswers(kPlenty);
    CHECK(scene->answers(game).text);
    frame(*scene, game, *renderer);
    CHECK_FALSE(scene->answers(game).text);

    // One stuck inside a frame does not hold its host.
    number(*scene, game, "stall")->propertyValue(600000);
    auto began = Clock::now();
    while (scene->busyFor() < std::chrono::milliseconds(50))
    {
      REQUIRE(Clock::now() - began < kPlenty);
      host.resetFrame();
      frame(*scene, game, *renderer, std::chrono::milliseconds(1));
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    began = Clock::now();
    scene->key(game, Key::tab, KeyModifiers::none, true, false);
    scene->awaitAnswers(std::chrono::milliseconds(4));
    CHECK(Clock::now() - began < std::chrono::seconds(1));
    scene.reset();
    host.resetFrame();
  }
}

TEST_CASE(
    "a scene in a process given bytes that are no file fails, and stays so",
    "[deferred][splice][process]")
{
  childIsThisBinary();
  cmd::DeferredFactory host;
  ArtboardLane::Options options;
  options.process = true;
  const std::vector<uint8_t> bytes{1, 2, 3, 4};
  std::unique_ptr<ArtboardLane> scene(host.makeArtboardLane(
      Span<const uint8_t>(bytes.data(), bytes.size()),
      options));
  REQUIRE(scene != nullptr);
  REQUIRE(scene->inProcess());
  int child = static_cast<cmd::ProcessScene&>(*scene).childProcess();
  untilLoaded(*scene);
  CHECK(scene->state() == ArtboardLane::State::failed);
  CHECK(scene->importResult() == ImportResult::malformed);
  // Its process going is not the scene being stopped.
  CHECK_FALSE(alive(child));
  CHECK(scene->state() == ArtboardLane::State::failed);
}

TEST_CASE(
    "a scene whose process ends while it loads fails",
    "[deferred][splice][process]")
{
  // This binary run for a tag no test has: it ends without a word.
  cmd::ProcessScene::setChildArguments({"[no-such-scene-child]"});
  cmd::DeferredFactory host;
  ArtboardLane::Options options;
  options.process = true;
  std::unique_ptr<ArtboardLane> scene(
      host.makeArtboardLane(read(kGame), options));
  REQUIRE(scene != nullptr);
  REQUIRE(scene->inProcess());
  untilLoaded(*scene);
  CHECK(scene->state() == ArtboardLane::State::failed);
  // No import said why.
  CHECK(scene->importResult() == ImportResult::success);
}

TEST_CASE(
    "a scene in a process that stays busy past its limit is killed",
    "[deferred][splice][process][wasm]")
{
  childIsThisBinary();
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  ArtboardLane::Options options;
  options.stopAfter = std::chrono::milliseconds(200);
  // Its loading, a process to start and a file to send, is not held to it.
  auto scene = open(host, read(kGame), true, options);
  auto game = scene->open(0);
  int child = static_cast<cmd::ProcessScene&>(*scene).childProcess();
  frame(*scene, game, *renderer);
  replay(host, replayer, sink);
  REQUIRE(sink.renderer.colors.size() == 1);

  number(*scene, game, "stall")->propertyValue(600000);
  auto began = Clock::now();
  while (scene->state() != ArtboardLane::State::stopped)
  {
    REQUIRE(Clock::now() - began < kPlenty);
    frame(*scene, game, *renderer, std::chrono::milliseconds(1));
    // A host's frames come no faster.
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    replay(host, replayer, sink);
  }
  CHECK(Clock::now() - began < std::chrono::seconds(15));
  CHECK_FALSE(alive(child));

  // What it last drew stays.
  CHECK_FALSE(scene->advance(game, kFrame));
  scene->draw(game, *renderer, kPlenty);
  replay(host, replayer, sink);
  CHECK(sink.renderer.colors.size() == 1);
  CHECK(replayer.droppedDraws() == 0);
}

TEST_CASE(
    "a scene in a process that only logs past its limit is killed",
    "[deferred][splice][process][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  std::unique_ptr<ArtboardLane> scene;
  size_t lines = 0;
  ArtboardLane::Options options;
  options.stopAfter = std::chrono::milliseconds(200);
  options.note = "flood";
  // A host's log may ask the lane how it is.
  options.log = [&](bool, const std::string&) {
    lines++;
    if (scene != nullptr)
    {
      scene->state();
    }
  };
  options.childArguments = {"[scene-child-import]"};
  scene = open(host, read(kGame), true, options);
  auto game = scene->open(0);
  int child = static_cast<cmd::ProcessScene&>(*scene).childProcess();

  auto began = Clock::now();
  while (scene->state() != ArtboardLane::State::stopped)
  {
    REQUIRE(Clock::now() - began < kPlenty);
    host.resetFrame();
    frame(*scene, game, *renderer, std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(lines > 2);
  CHECK_FALSE(alive(child));
  host.resetFrame();
}

TEST_CASE(
    "a scene in a process that only logs behind a frame its host has yet to "
    "take is killed",
    "[deferred][splice][process][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  size_t lines = 0;
  ArtboardLane::Options options;
  options.stopAfter = std::chrono::milliseconds(200);
  options.note = "flood later";
  options.log = [&](bool, const std::string&) { lines++; };
  options.childArguments = {"[scene-child-import]"};
  auto scene = open(host, read(kGame), true, options);
  auto game = scene->open(0);
  int child = static_cast<cmd::ProcessScene&>(*scene).childProcess();
  frame(*scene, game, *renderer);

  // Its second frame waits for the host's next, which never comes, and its
  // third never ends.
  tick(*scene, game);
  scene->awaitAnswers(kPlenty);
  tick(*scene, game);
  auto began = Clock::now();
  size_t told = 0;
  while (scene->state() != ArtboardLane::State::stopped)
  {
    told = lines;
    REQUIRE(Clock::now() - began < kPlenty);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK_FALSE(alive(child));
  // That frame held none of what it logged behind it.
  CHECK(told > 2);
  host.resetFrame();
}

TEST_CASE(
    "a scene's script heaps are collected as its frames go by",
    "[deferred][splice][process][wasm]")
{
  childIsThisBinary();
  const bool process = GENERATE(false, true);
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  REQUIRE(LogPaint::alive == 0);
  {
    // Built from assets/rml/churn_game: it lets go of a paint each frame,
    // which only a collection frees.
    auto scene = open(host, read("assets/churn_game.riv"), process);
    auto game = scene->open(0);
    for (int i = 0; i < 120; i++)
    {
      frame(*scene, game, *renderer);
      replay(host, replayer, sink);
    }
    CHECK(LogPaint::alive < 30);
  }
  replayFreed(host, replayer, sink);
  CHECK(LogPaint::alive == 0);
}

#ifdef RIVE_CANVAS
TEST_CASE(
    "a scene that draws into a canvas is not left behind by a host that "
    "steps it undrawn",
    "[deferred][splice][process][wasm][canvas]")
{
  childIsThisBinary();
  const bool process = GENERATE(false, true);
  cmd::DeferredSession host{ore::ReplayCaps()};
  auto renderer = host.makeScreenRenderer();
  // Built from assets/rml/canvas_game: it says how long it was advanced.
  auto scene = open(host, read("assets/canvas_game.riv"), process);
  auto game = scene->open(0);
  auto elapsed = number(*scene, game, "elapsed");
  int steps = 0;
  auto drawnFrame = [&] {
    scene->advance(game, kFrame);
    steps++;
    scene->flush();
    scene->draw(game, *renderer, kPlenty);
    scene->settle();
    host.closeOpenRange();
    host.resetFrame();
  };
  for (int i = 0; i < 5; i++)
  {
    drawnFrame();
  }
  REQUIRE(scene->current());

  // A hidden window's host: steps at its pace, no draws, one long frame.
  for (int i = 0; i < 60; i++)
  {
    tick(*scene, game);
    steps++;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  // Its scripts ran each of those steps, before anything is drawn again.
  auto since = Clock::now();
  while (elapsed->propertyValue() != Approx(steps * kFrame))
  {
    REQUIRE(Clock::now() - since < kPlenty);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    scene->settle();
  }
  // Shown again, it is drawn where it has got to, not sixty frames back.
  for (int i = 0; i < 12; i++)
  {
    drawnFrame();
  }
  CHECK(scene->current());
  CHECK(elapsed->propertyValue() == Approx(steps * kFrame));
}
#endif

namespace
{
double setting(const char* name, double fallback)
{
  const char* text = getenv(name);
  return text != nullptr ? atof(text) : fallback;
}

double microseconds(Clock::duration time)
{
  return std::chrono::duration<double, std::micro>(time).count();
}

// The share of sorted at or under which a part of them fall.
double part(const std::vector<double>& sorted, double share)
{
  return sorted.empty() ? 0
                        : sorted[std::min(
                              sorted.size() - 1,
                              static_cast<size_t>(share * sorted.size()))];
}

void say(const char* what, std::vector<double> times)
{
  std::sort(times.begin(), times.end());
  fprintf(
      stderr,
      "  %-34s p50 %7.0f  p95 %7.0f  p99 %7.0f  max %7.0f us  (%zu)\n",
      what,
      part(times, 0.5),
      part(times, 0.95),
      part(times, 0.99),
      times.empty() ? 0 : times.back(),
      times.size());
}

void showPriority(const char* whose, int process)
{
  std::string command = "ps -M -p " + std::to_string(process) +
                        " | grep -oE '[0-9]+[TRF] ' | tr '\\n' ' ' >&2";
  fprintf(stderr, "  %s thread priorities: ", whose);
  (void)system(command.c_str());
  fprintf(stderr, "\n");
}
} // namespace

// What a game's frame costs to reach its host, from a thread and from a
// process. Run from tests/unit_tests with a release build:
//   SCENE_MODE=process out/wasm_release/unit_tests "[scene-bench]"
// Settings, all optional: SCENE_MODE thread or process, SCENE_FILE,
// SCENE_HZ, SCENE_FRAMES, SCENE_STALL_MS a frame of the game's scripts,
// SCENE_PATIENCE_US the host's wait at its draw, SCENE_HOST_PRIORITY 1 to
// give the host an app's priority, SCENE_INPUT_FLUSH 1 to send each input
// event as a script's handler call does, on its own, SCENE_MOVES pointer
// moves a host frame, RIVE_SCENE_PRIORITY 0 to leave a child
// without it.
TEST_CASE("what a scene's frame costs to reach its host", "[.scene-bench]")
{
  childIsThisBinary();
  const char* mode = getenv("SCENE_MODE");
  const bool process = mode != nullptr && std::string(mode) == "process";
  const char* path = getenv("SCENE_FILE");
  const double hz = setting("SCENE_HZ", 120);
  const int frames = static_cast<int>(setting("SCENE_FRAMES", 1200));
  const double stall = setting("SCENE_STALL_MS", 0);
  const bool inputFlush = setting("SCENE_INPUT_FLUSH", 0) != 0;
  const int moves = static_cast<int>(setting("SCENE_MOVES", 0));
  const auto patience = std::chrono::microseconds(
      static_cast<int64_t>(setting("SCENE_PATIENCE_US", 2000)));
  if (setting("SCENE_HOST_PRIORITY", 0) != 0)
  {
    cmd::takeInteractivePriority();
  }
  ArtboardLane::Options options;
  options.stopAfter = std::chrono::milliseconds(0);

  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  LogSink sink;
  cmd::DeferredReplayer replayer;
  auto began = Clock::now();
  auto scene = open(
      host,
      read(path != nullptr ? path : kGame),
      process,
      options);
  double opened = microseconds(Clock::now() - began) / 1000;
  auto game = scene->open(0);
  auto scored = number(*scene, game, "score");
  number(*scene, game, "stall")->propertyValue(static_cast<float>(stall));

  const auto period = std::chrono::duration_cast<Clock::duration>(
      std::chrono::duration<double>(1 / hz));
  std::vector<double> roundTrips, hostFrames, advances, inputs, pressTrips;
  std::vector<double> answers;
  int fresh = 0, sameFrame = 0, pressed = -1;
  double score = 0;
  size_t bytes = 0;
  Clock::time_point pressedAt;
  auto next = Clock::now();
  // The first frames carry what the file makes once.
  const int warmUp = 30;
  for (int i = -warmUp; i < frames; i++)
  {
    auto start = Clock::now();
    // As the end of a script's handler call does.
    auto handled = [&] {
      if (inputFlush)
      {
        scene->flush();
      }
    };
    for (int move = 0; move < moves; move++)
    {
      scene->pointer(
          game,
          ArtboardLane::Pointer::move,
          Vec2D(200.0f + move, 200));
      handled();
    }
    const bool pressing = i >= 0 && i % 20 == 0;
    if (pressing)
    {
      scene->pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
      handled();
      // How soon what the press changed is back, with no frame asked for.
      while (inputFlush && scored->propertyValue() == score &&
             Clock::now() - start < std::chrono::milliseconds(5))
      {
        scene->settle();
      }
      if (inputFlush && scored->propertyValue() != score)
      {
        answers.push_back(microseconds(Clock::now() - start));
      }
      scene->pointer(game, ArtboardLane::Pointer::up, Vec2D(5, 5));
      handled();
      pressed = i;
      pressedAt = start;
    }
    scene->advance(game, static_cast<float>(1 / hz));
    scene->flush();
    auto advanced = Clock::now();
    scene->draw(game, *renderer, patience);
    // As a script's draw does.
    scene->settle();
    auto drawn = Clock::now();
    bool current = scene->current();
    size_t frameBytes = replay(host, replayer, sink);
    if (i >= 0)
    {
      bytes += frameBytes;
      hostFrames.push_back(microseconds(drawn - start));
      advances.push_back(microseconds(advanced - start));
      if (current)
      {
        fresh++;
        (pressing ? pressTrips : roundTrips)
            .push_back(microseconds(drawn - start));
      }
      double now = scored->propertyValue();
      if (pressed >= 0 && now > score)
      {
        sameFrame += i == pressed;
        inputs.push_back(microseconds(drawn - pressedAt));
        pressed = -1;
      }
      score = now;
    }
    next += period;
    std::this_thread::sleep_until(next);
  }

  double load[1] = {0};
  getloadavg(load, 1);
  fprintf(
      stderr,
      "\n%s  %.0f Hz  game %.1f ms  input %s, %d moves  patience %lld us  "
      "load %.0f  (%s, %.0f bytes a host frame)\n",
      process ? "PROCESS" : "THREAD ",
      hz,
      stall,
      inputFlush ? "each on its own" : "with the frame",
      moves,
      static_cast<long long>(patience.count()),
      load[0],
      path != nullptr ? path : kGame,
      static_cast<double>(bytes) / frames);
  showPriority("host", getpid());
  if (process)
  {
    showPriority(
        "child",
        static_cast<cmd::ProcessScene&>(*scene).childProcess());
  }
  fprintf(
      stderr,
      "  fresh in its own host frame        %5.1f%%  (%d of %d)\n",
      100.0 * fresh / frames,
      fresh,
      frames);
  say("advance to spliced, fresh frames", roundTrips);
  say("the same on a frame with a press", pressTrips);
  say("press to what it changed, no frame", answers);
  say("host's advance and draw, all", hostFrames);
  say("host's advance alone", advances);
  if (!inputs.empty())
  {
    fprintf(
        stderr,
        "  press seen in its own host frame   %5.1f%%  (%d of %zu)\n",
        100.0 * sameFrame / inputs.size(),
        sameFrame,
        inputs.size());
    say("press to its frame spliced", inputs);
  }
  began = Clock::now();
  scene.reset();
  fprintf(
      stderr,
      "  open %.1f ms  close %.2f ms\n",
      opened,
      microseconds(Clock::now() - began) / 1000);
  host.resetFrame();
}
#ifdef WITH_RIVE_SCRIPTNET
TEST_CASE(
    "a file on a lane of its own fetches through its host's network",
    "[deferred][splice][process][thread][wasm][scriptnet]")
{
  childIsThisBinary();
  for (bool process : {false, true})
  {
    INFO("in a process: " << process);
    NetScope net(make_rcp<TestNet>(false));
    cmd::DeferredFactory host;
    auto renderer = host.makeRenderer();
    auto scene = open(host, read(kGame), process);
    auto game = scene->open(0);
    frame(*scene, game, *renderer);
    CHECK(
        fetched(host, *scene, game, *renderer, "https://example.com/a") ==
        "200 https://example.com/a");

    // What the host stops allowing after the file loaded is refused, though
    // a child's own copy of the limits still allows it.
    scriptnet::NetLimits narrowed = scriptnet::limits();
    narrowed.allowedHosts = {"other.example.com"};
    scriptnet::setLimits(narrowed);
    CHECK(
        fetched(host, *scene, game, *renderer, "https://example.com/b")
            .rfind("-1 policy", 0) == 0);

    // With no network in its host it hears there is none.
    scriptnet::setProvider(nullptr);
    CHECK(
        fetched(host, *scene, game, *renderer, "https://example.com/c")
            .rfind("-1 disabled", 0) == 0);
    scene.reset();
    host.resetFrame();
  }
}

TEST_CASE(
    "a scene in a process takes a response larger than its socket holds",
    "[deferred][splice][process][wasm][scriptnet]")
{
  childIsThisBinary();
  constexpr size_t kBodyBytes = 12 << 20;
  NetScope net(make_rcp<TestNet>(false, kBodyBytes));
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  // A host that took the bytes still to send for a stuck child would stop it.
  ArtboardLane::Options options;
  options.stopAfter = std::chrono::seconds(10);
  auto scene = open(host, read(kGame), true, options);
  auto game = scene->open(0);
  frame(*scene, game, *renderer);
  std::string
      came = fetched(host, *scene, game, *renderer, "https://example.com/big");
  CHECK(came.size() == 4 + kBodyBytes);
  CHECK(came.rfind("200 a", 0) == 0);
  CHECK(scene->state() == ArtboardLane::State::ready);
  scene.reset();
  host.resetFrame();
}

TEST_CASE(
    "a scene in a process that keeps asking for the network while stuck is "
    "still killed",
    "[deferred][splice][process][wasm][scriptnet]")
{
  childIsThisBinary();
  auto held = make_rcp<TestNet>(true);
  NetScope net(held);
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  ArtboardLane::Options options;
  options.stopAfter = std::chrono::milliseconds(1000);
  auto scene = open(host, read(kGame), true, options);
  auto game = scene->open(0);
  int child = static_cast<cmd::ProcessScene&>(*scene).childProcess();
  frame(*scene, game, *renderer);

  // It asks ten times a second, and its host must not read that as a sign
  // of life: by that it would live for all 64 it may ask for.
  scene->data(game)
      ->propertyValue("ask")
      ->as<ViewModelInstanceString>()
      ->propertyValue("https://example.com/held");
  number(*scene, game, "stall")->propertyValue(600000);
  auto began = Clock::now();
  while (scene->state() != ArtboardLane::State::stopped)
  {
    REQUIRE(Clock::now() - began < kPlenty);
    host.resetFrame();
    frame(*scene, game, *renderer, std::chrono::milliseconds(1));
    scriptnet::poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(Clock::now() - began < std::chrono::seconds(6));
  CHECK_FALSE(alive(child));
  CHECK(held->starts.load() > 1);
  host.resetFrame();
}

TEST_CASE(
    "a scene in a process may ask its host's network for only so much at "
    "once",
    "[deferred][splice][process][wasm][scriptnet]")
{
  childIsThisBinary();
  auto held = make_rcp<TestNet>(true);
  NetScope net(held);
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  auto scene = open(host, read(kGame), true);
  auto game = scene->open(0);
  frame(*scene, game, *renderer);

  // One advance asks 72 times: its host hears of 64, and the game is told
  // the rest were too many.
  auto got = number(*scene, game, "got");
  number(*scene, game, "burst")->propertyValue(1);
  auto began = Clock::now();
  while (got->propertyValue() < 8)
  {
    REQUIRE(Clock::now() - began < kPlenty);
    host.resetFrame();
    frame(*scene, game, *renderer);
    scene->settle();
    scriptnet::poll();
  }
  CHECK(got->propertyValue() == 8);
  CHECK(held->starts.load() == 64);
  scene.reset();
  host.resetFrame();
}

TEST_CASE(
    "what a scene in a process asks from an input counts with its turn's "
    "advance",
    "[deferred][splice][process][wasm][scriptnet]")
{
  childIsThisBinary();
  auto held = make_rcp<TestNet>(true);
  NetScope net(held);
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  auto scene = open(host, read(kGame), true);
  auto game = scene->open(0);
  frame(*scene, game, *renderer);

  // The press asks once and the advance behind it 72 times: 64 reach the
  // host between them.
  auto got = number(*scene, game, "got");
  number(*scene, game, "burst")->propertyValue(2);
  scene->pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
  auto began = Clock::now();
  while (got->propertyValue() < 8)
  {
    REQUIRE(Clock::now() - began < kPlenty);
    host.resetFrame();
    frame(*scene, game, *renderer);
    scene->settle();
    scriptnet::poll();
  }
  CHECK(held->presses.load() == 1);
  CHECK(held->starts.load() == 64);
  scene.reset();
  host.resetFrame();
}

TEST_CASE(
    "a request of a scene in a process passes a frame its host has yet to "
    "take",
    "[deferred][splice][process][wasm][scriptnet]")
{
  childIsThisBinary();
  auto held = make_rcp<TestNet>(true);
  NetScope net(held);
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  auto scene = open(host, read(kGame), true);
  auto game = scene->open(0);
  // The host's frame holds this one from here on, so it can take no other.
  frame(*scene, game, *renderer);

  // A frame that arrives and waits.
  scene->advance(game, kFrame);
  scene->flush();
  auto began = Clock::now();
  while (Clock::now() - began < std::chrono::milliseconds(200))
  {
    CHECK(scene->state() == ArtboardLane::State::ready);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  // What the game asks for in a later turn is behind it.
  scene->data(game)
      ->propertyValue("ask")
      ->as<ViewModelInstanceString>()
      ->propertyValue("https://example.com/behind");
  scene->advance(game, kFrame);
  scene->flush();
  began = Clock::now();
  while (held->starts.load() == 0)
  {
    REQUIRE(Clock::now() - began < kPlenty);
    CHECK(scene->state() == ArtboardLane::State::ready);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  // Taken once, however often the host looks again.
  for (int i = 0; i < 10; i++)
  {
    CHECK(scene->state() == ArtboardLane::State::ready);
    scriptnet::poll();
  }
  CHECK(held->starts.load() == 1);
  scene.reset();
  host.resetFrame();
}

TEST_CASE(
    "what a file on a lane of its own asked its host's network for goes "
    "with it",
    "[deferred][splice][process][thread][wasm][scriptnet]")
{
  childIsThisBinary();
  for (bool process : {false, true})
  {
    INFO("in a process: " << process);
    auto held = make_rcp<TestNet>(true);
    NetScope net(held);
    cmd::DeferredFactory host;
    auto renderer = host.makeRenderer();
    auto scene = open(host, read(kGame), process);
    auto game = scene->open(0);
    frame(*scene, game, *renderer);
    scene->data(game)
        ->propertyValue("ask")
        ->as<ViewModelInstanceString>()
        ->propertyValue("https://example.com/held");
    auto began = Clock::now();
    while (held->starts.load() == 0)
    {
      REQUIRE(Clock::now() - began < kPlenty);
      host.resetFrame();
      frame(*scene, game, *renderer);
      scriptnet::poll();
    }
    CHECK(held->aborts.load() == 0);
    scene.reset();
    // A thread's scripts go a moment after their scene.
    began = Clock::now();
    while (held->aborts.load() == 0)
    {
      REQUIRE(Clock::now() - began < kPlenty);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(held->aborts.load() == 1);
    host.resetFrame();
  }
}
#endif
#endif
