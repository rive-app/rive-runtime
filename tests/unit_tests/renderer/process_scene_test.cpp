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
#include "rive/viewmodel/viewmodel_instance_trigger.hpp"
#ifdef WITH_RIVE_SCRIPTNET
#include "rive/scriptnet/net.hpp"
#endif
#include "splice_test_helpers.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#ifdef _WIN32
#include <process.h>
#include <windows.h>
// A type's name there, and a variable's here.
#undef small
#else
#include <unistd.h>
#endif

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

#ifdef _WIN32
bool alive(int process)
{
  HANDLE opened = OpenProcess(SYNCHRONIZE, FALSE, process);
  bool alive = opened != nullptr &&
               WaitForSingleObject(opened, 0) == WAIT_TIMEOUT;
  if (opened != nullptr)
  {
    CloseHandle(opened);
  }
  return alive;
}
#else
bool alive(int process) { return kill(process, 0) == 0 || errno != ESRCH; }
#endif

// What a child that is not this code does with its end of the stream, and
// how its host has one that reads nothing begin to.
#ifdef _WIN32
HANDLE childPipe()
{
  static HANDLE pipe = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(
      _strtoui64(getenv("RIVE_SCENE_PIPE"), nullptr, 10)));
  return pipe;
}

// The pipe is opened for overlapped use, so each call waits out its own.
template <typename Move> ptrdiff_t childMoves(Move move)
{
  OVERLAPPED moving{};
  moving.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  DWORD moved = 0;
  bool done = (move(&moving) || GetLastError() == ERROR_IO_PENDING) &&
              GetOverlappedResult(childPipe(), &moving, &moved, TRUE);
  CloseHandle(moving.hEvent);
  return done ? static_cast<ptrdiff_t>(moved) : -1;
}

ptrdiff_t childWrite(const uint8_t* from, size_t size)
{
  return childMoves([&](OVERLAPPED* moving) {
    return WriteFile(
        childPipe(),
        from,
        static_cast<DWORD>(size),
        nullptr,
        moving);
  });
}

ptrdiff_t childRead(uint8_t* into, size_t room)
{
  return childMoves([&](OVERLAPPED* moving) {
    return ReadFile(
        childPipe(),
        into,
        static_cast<DWORD>(room),
        nullptr,
        moving);
  });
}

HANDLE listenEvent(int child)
{
  std::string name = "rive-scene-test-listen-" + std::to_string(child);
  return CreateEventA(nullptr, TRUE, FALSE, name.c_str());
}

void listenForHost() {}
bool toldToListen()
{
  static HANDLE told = listenEvent(static_cast<int>(GetCurrentProcessId()));
  return WaitForSingleObject(told, 0) == WAIT_OBJECT_0;
}
void tellToListen(int child) { SetEvent(listenEvent(child)); }
// Its host's job ends it with its host.
bool hostGone() { return false; }
void setVariable(const char* name, const char* value)
{
  _putenv_s(name, value);
}
#else
ptrdiff_t childWrite(const uint8_t* from, size_t size)
{
  return write(cmd::kSceneChildSocket, from, size);
}

ptrdiff_t childRead(uint8_t* into, size_t room)
{
  return read(cmd::kSceneChildSocket, into, room);
}

volatile sig_atomic_t listens = 0;
void listenForHost()
{
  signal(SIGUSR1, [](int) { listens = 1; });
}
bool toldToListen() { return listens != 0; }
void tellToListen(int child) { kill(child, SIGUSR1); }
// A host that went may leave it to a parent not the first.
bool hostGone() { return getppid() == 1; }
void setVariable(const char* name, const char* value)
{
  setenv(name, value, 1);
}
#endif

#ifdef WITH_RIVE_SCRIPTNET
// A network that answers each request at once, with its address as the body
// or one of bodyBytes, or holds them all.
class TestNet : public scriptnet::Provider
{
public:
  // Letters no stretch of which repeats, so a part out of place shows.
  static std::string body(size_t bytes)
  {
    std::string body(bytes, 'a');
    uint32_t next = 1;
    for (char& letter : body)
    {
      next = next * 1664525u + 1013904223u;
      letter += (next >> 24) % 26;
    }
    return body;
  }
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
      std::string sent = body(m_bodyBytes);
      response.body.assign(sent.begin(), sent.end());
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
  _exit(cmd::runSceneChild());
}

// Its host's stream behind a message of compiled scripts, with the load cut
// inside its size. Each part comes in a step of its own.
class CompiledAhead : public cmd::SceneLink
{
public:
  explicit CompiledAhead(bool malformed)
  {
    cmd::scene_wire::Writer message(
        m_compiled,
        cmd::scene_wire::Kind::compiled);
    message.pod(uint32_t(1));
    if (!malformed)
    {
      const uint8_t artifact[] = {1, 2, 3};
      message.pod(uint64_t(1));
      message.pod(uint8_t(0));
      message.bytes(artifact, sizeof(artifact));
    }
    message.finish();
  }

  ptrdiff_t read(uint8_t* into, size_t room) override
  {
    if (!m_readable)
    {
      return -1;
    }
    m_readable = false;
    switch (m_part++)
    {
      case 0:
        REQUIRE(room >= m_compiled.size());
        std::copy(m_compiled.begin(), m_compiled.end(), into);
        return m_compiled.size();
      case 1:
        room = 3;
        break;
    }
    return std::max<ptrdiff_t>(childRead(into, room), 0);
  }
  ptrdiff_t write(const uint8_t* from, size_t size) override
  {
    return childWrite(from, size);
  }
  bool writeAll(const Bytes* parts, size_t count) override
  {
    for (size_t i = 0; i < count; i++)
    {
      for (size_t at = 0; at < parts[i].size;)
      {
        ptrdiff_t wrote = write(parts[i].data + at, parts[i].size - at);
        if (wrote <= 0)
        {
          return false;
        }
        at += wrote;
      }
    }
    return true;
  }
  void awaitReadable(std::chrono::microseconds) override { m_readable = true; }

private:
  std::vector<uint8_t> m_compiled;
  int m_part = 0;
  bool m_readable = false;
};

TEST_CASE(
    "a scene's child process sent compiled scripts",
    "[.scene-child-compiled]")
{
  CompiledAhead host(false);
  _exit(cmd::runSceneChild(host));
}

TEST_CASE(
    "a scene's child process sent malformed compiled scripts",
    "[.scene-child-miscompiled]")
{
  CompiledAhead host(true);
  _exit(cmd::runSceneChild(host));
}

// A child with an import of its own, which logs its host's note as an error,
// with " (unsigned)" after it where the host lets the file run unsigned
// scripts.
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
    lane.log(
        true,
        lane.requireSignedScripts ? lane.note : lane.note + " (unsigned)");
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

// A child that is not this code. It says it loaded, then what RIVE_SCENE_LIE
// names, and logs how its host answers each request.
TEST_CASE("a scene's child process that lies", "[.scene-child-liar]")
{
  using cmd::scene_wire::Kind;
  using cmd::scene_wire::Reader;
  using cmd::scene_wire::Writer;
  using Property = std::pair<std::string, uint8_t>;
  const char* named = getenv("RIVE_SCENE_LIE");
  const std::string lie = named != nullptr ? named : "";
  std::vector<uint8_t> out;
  // That it loaded: with properties, one artboard whose view model has them.
  auto loaded = [&](uint8_t state,
                    int result,
                    const std::vector<Property>& properties = {}) {
    const uint32_t data = properties.empty() ? 0 : 1;
    Writer message(out, Kind::loaded);
    message.pod(state);
    message.pod(result);
    message.pod<uint32_t>(lie == "artboards" ? 0xffffffffu : data);
    if (data != 0)
    {
      message.text("main");
      message.pod(Vec2D(100, 100));
      message.pod<int32_t>(0);
    }
    message.pod(data);
    if (data != 0)
    {
      message.text("data");
      message.pod(static_cast<uint32_t>(properties.size()));
      uint32_t id = 0;
      for (const Property& property : properties)
      {
        message.text(property.first);
        message.pod(property.second);
        message.pod(id++);
        message.pod<uint32_t>(0);
      }
    }
    message.pod<uint32_t>(0);
    message.finish();
  };
  // A request with no body, whatever it says of its headers and its body.
  auto fetch = [&](uint32_t id,
                   const char* url = "https://example.com/lie",
                   uint32_t headers = 0,
                   uint32_t bodyBytes = 0) {
    Writer message(out, Kind::fetch);
    message.pod(id);
    message.text(url);
    message.text("GET");
    message.pod(headers);
    message.pod(bodyBytes);
    message.pod<uint32_t>(0);
    message.finish();
  };
  // An answer to a turn, with the slots of an instance it says changed and
  // the instances it says it has.
  auto ack = [&](uint64_t turn,
                 uint32_t instance = 0,
                 const std::vector<std::pair<uint32_t, double>>& changes = {},
                 const std::vector<cmd::SceneFrame::Instance>& instances = {},
                 bool stopped = false) {
    Writer message(out, Kind::ack);
    message.pod(turn);
    message.pod<uint8_t>(stopped ? 1 : 0);
    message.pod<uint8_t>(0);
    message.pod<uint32_t>(0);
    message.pod(cmd::SceneFrame::XR{});
    message.list(instances);
    message.pod(static_cast<uint32_t>(changes.size()));
    for (const auto& [slot, number] : changes)
    {
      message.pod(instance);
      message.pod(slot);
      message.pod(number);
      message.text("");
    }
    message.finish();
  };
  // A turn's frame of nothing: each of its lists and streams is empty, but
  // for the one list it is given the bytes of.
  auto frame = [&](uint64_t turn, int list = -1, uint32_t bytes = 0) {
    Writer message(out, Kind::frame);
    message.pod(turn);
    message.pod<uint8_t>(0);
    message.pod<uint8_t>(0);
    for (int i = 0; i < 11; i++)
    {
      message.pod<uint32_t>(i == list ? bytes : 0);
      out.insert(out.end(), i == list ? bytes : 0, 0);
      // What it asks of a headset follows the first, its time.
      if (i == 0)
      {
        message.pod(cmd::SceneFrame::XR{});
      }
    }
    message.finish();
  };

  const auto ready = static_cast<uint8_t>(ArtboardLane::State::ready);
  if (lie == "kind")
  {
    loaded(ready, 0, {{"none", 7}});
  }
  else if (lie == "enum")
  {
    loaded(ready, 0, {{"none", uint8_t(LaneSchema::Kind::enumeration)}});
  }
  else if (lie == "state")
  {
    loaded(9, 0);
  }
  else if (lie == "import")
  {
    loaded(ready, 7);
  }
  else if (lie == "fires" || lie == "deaf")
  {
    // Two triggers, then more than may all fire at once, then a string.
    std::vector<Property> properties;
    for (int i = -2; i < 66; i++)
    {
      properties.push_back(
          {i == -2   ? "none"
           : i == -1 ? "less"
                     : "fire" + std::to_string(i),
           uint8_t(LaneSchema::Kind::trigger)});
    }
    properties.push_back({"text", uint8_t(LaneSchema::Kind::string)});
    loaded(ready, 0, properties);
  }
  else
  {
    loaded(ready, 0);
  }

  if (lie == "log")
  {
    Writer line(out, Kind::log);
    line.pod<uint8_t>(0);
    line.pod<uint32_t>(1 << 20);
    line.finish();
  }
  else if (lie == "trailing")
  {
    Writer line(out, Kind::log);
    line.pod<uint8_t>(0);
    line.text("a line");
    line.pod<uint8_t>(0);
    line.finish();
  }
  else if (lie == "long")
  {
    Writer line(out, Kind::log);
    line.pod<uint8_t>(0);
    line.finish(5 << 20);
  }
  else if (lie == "size")
  {
    Writer answer(out, Kind::frame);
    answer.finish(0x80000000u);
  }
  else if (lie == "empty")
  {
    out.insert(out.end(), sizeof(uint32_t), 0);
  }
  else if (lie == "unknown")
  {
    Writer(out, static_cast<Kind>(200)).finish();
  }
  else if (lie == "host")
  {
    Writer tick(out, Kind::tick);
    tick.pod<uint64_t>(1);
    tick.finish();
  }
  else if (lie == "turn")
  {
    ack(99);
  }
  else if (lie == "headers")
  {
    fetch(1, "https://example.com/lie", 0xffffffffu);
  }
  else if (lie == "body")
  {
    fetch(1, "https://example.com/lie", 0, 1 << 20);
  }
  else if (lie == "twice")
  {
    fetch(1);
    fetch(1);
  }
  else if (lie == "cloud")
  {
    fetch(1, "rive-cloud:file");
  }
  else if (lie == "many" || lie == "deaf")
  {
    for (uint32_t id = 1; id <= (lie == "many" ? 66u : 8u); id++)
    {
      fetch(id);
    }
  }
  else if (lie == "rounds")
  {
    // A turn's worth twice, with that it loaded said again between.
    for (uint32_t id = 1; id <= 128; id++)
    {
      fetch(id);
      if (id == 64)
      {
        loaded(ready, 0);
      }
    }
  }
  auto say = [&] {
    for (size_t sent = 0; sent < out.size();)
    {
      ptrdiff_t wrote = childWrite(out.data() + sent, out.size() - sent);
      if (wrote <= 0)
      {
        _exit(1);
      }
      sent += wrote;
    }
    out.clear();
  };
  listenForHost();
  say();
  if (lie == "deaf")
  {
    // Until its host says to read, ends it or is gone itself, and no longer
    // than a minute.
    auto began = Clock::now();
    while (!toldToListen() && !hostGone() &&
           Clock::now() - began < std::chrono::minutes(1))
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!toldToListen())
    {
      _exit(0);
    }
  }
  std::vector<uint8_t> in;
  uint8_t part[1 << 16];
  uint32_t opened = 0;
  bool fired = false;
  ptrdiff_t got;
  while ((got = childRead(part, sizeof(part))) > 0)
  {
    in.insert(in.end(), part, part + got);
    size_t taken = cmd::scene_wire::takeMessages(
        in.data(),
        in.size(),
        [&](const uint8_t* at) {
          Reader reader(at);
          auto kind = reader.pod<Kind>();
          if (kind == Kind::open)
          {
            opened = reader.pod<uint32_t>();
          }
          else if (kind == Kind::tick)
          {
            auto turn = reader.pod<uint64_t>();
            if (lie == "stops" && fired)
            {
              // Both with its second turn, so its host has taken neither.
              frame(turn - 1);
              ack(turn, 0, {}, {}, true);
            }
            else if (lie == "restops" && fired)
            {
              // Its second turn's answer again as a stop, once its host has
              // taken the first past the frame.
              frame(turn - 1);
              ack(turn);
              say();
              std::this_thread::sleep_for(std::chrono::milliseconds(300));
              ack(turn, 0, {}, {}, true);
            }
            if (fired)
            {
              return true;
            }
            fired = true;
            if (lie == "order")
            {
              frame(turn);
              ack(turn);
            }
            else if (lie == "again")
            {
              ack(turn);
              ack(turn);
            }
            else if (lie == "both")
            {
              ack(turn);
              frame(turn);
            }
            else if (lie == "images" || lie == "retired" || lie == "groups")
            {
              // A list its host copies, longer than one may be.
              const int list = lie == "images" ? 3 : lie == "retired" ? 4 : 6;
              frame(turn, list, (4 << 20) + 16);
            }
            else if (lie == "fills")
            {
              // Part of a line that is more than its host may hold.
              Writer line(out, Kind::log);
              line.pod<uint8_t>(0);
              line.finish(1 << 20);
              out.insert(out.end(), 300 << 10, 0);
            }
            else if (lie == "unordered")
            {
              ack(turn, opened, {{0, 1}, {0, 1}});
            }
            else if (lie == "instances")
            {
              ack(turn, opened, {}, {{opened}, {opened}});
            }
            else if (lie == "fires")
            {
              // No count, less than none, and for each of the rest more
              // than a host has time for.
              std::vector<std::pair<uint32_t, double>> changes{
                  {0, std::numeric_limits<double>::quiet_NaN()},
                  {1, -5}};
              for (uint32_t slot = 2; slot < 68; slot++)
              {
                changes.push_back({slot, 4294967295.0});
              }
              ack(turn, opened, changes);
            }
            else if (lie == "short")
            {
              // Two changes, the first with a text it does not hold.
              Writer message(out, Kind::ack);
              message.pod(turn);
              message.pod<uint8_t>(0);
              message.pod<uint8_t>(0);
              message.pod<uint32_t>(0);
              message.pod<uint32_t>(0);
              message.pod<uint32_t>(2);
              message.pod(opened);
              message.pod<uint32_t>(0);
              message.pod<double>(1);
              message.pod<uint32_t>(1000);
              out.insert(out.end(), 20, 0);
              message.finish();
            }
            else if (lie == "parked")
            {
              // Behind a frame its host has yet to take, a turn's worth
              // twice, the second after its host has looked again.
              frame(turn);
              for (uint32_t id = 1; id <= 128; id++)
              {
                fetch(id);
                if (id == 64)
                {
                  say();
                  std::this_thread::sleep_for(std::chrono::milliseconds(300));
                }
              }
            }
          }
#ifdef WITH_RIVE_SCRIPTNET
          else if (kind == Kind::fetched)
          {
            std::string came = std::to_string(
                reader.pod<scriptnet::RequestId>());
            if (reader.pod<uint8_t>() == 0)
            {
              reader.pod<scriptnet::NetErrorCode>();
              came = "refused " + came + ": " + reader.text();
            }
            else
            {
              came = "answered " + came;
            }
            Writer line(out, Kind::log);
            line.pod<uint8_t>(0);
            line.text(came);
            line.finish();
          }
#endif
          return true;
        });
    in.erase(in.begin(), in.begin() + taken);
    say();
  }
  _exit(0);
}

TEST_CASE(
    "a lane imports as its host says and logs to it",
    "[deferred][splice][process][thread][wasm]")
{
  const bool process = GENERATE(false, true);
  const bool requireSigned = GENERATE(true, false);
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  std::vector<std::pair<bool, std::string>> lines;
  ArtboardLane::Options options;
  options.note = "from the host";
  options.requireSignedScripts = requireSigned;
  options.log = [&](bool error, const std::string& text) {
    lines.push_back({error, text});
  };
  // A thread's import. A process has its child's, which logs an error.
  options.import = [](Span<const uint8_t> bytes,
                      Factory* factory,
                      ImportResult* result,
                      const LaneImport& lane) {
    lane.log(
        false,
        lane.requireSignedScripts ? lane.note : lane.note + " (unsigned)");
    return importDecodedFile(bytes, factory, result);
  };
  options.childArguments = {"[scene-child-import]"};
  auto scene = open(host, read(kGame), process, options);
  REQUIRE(lines.size() == 1);
  CHECK(lines[0].first == process);
  CHECK(
      lines[0].second ==
      (requireSigned ? "from the host" : "from the host (unsigned)"));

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
    "a lane's answer that draws nothing passes a frame its host has yet to "
    "take",
    "[deferred][splice][process][thread][wasm]")
{
  childIsThisBinary();
  const bool process = GENERATE(false, true);
  INFO("in a process: " << process);
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  auto scene = open(host, read(kGame), process);
  auto game = scene->open(0);
  auto score = number(*scene, game, "score");
  REQUIRE(score != nullptr);
  frame(*scene, game, *renderer);
  scene->settle();

  // A press and a frame, which waits: the host's frame holds the scene's
  // draws. Answered before the next turn is sent, or one answer holds both.
  scene->pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
  tick(*scene, game);
  scene->awaitAnswers(kPlenty);
  CHECK(scene->answers(game).key);
  // A second press and a key nothing takes, answered behind it.
  scene->pointer(game, ArtboardLane::Pointer::down, Vec2D(5, 5));
  scene->key(game, Key::tab, KeyModifiers::none, true, false);
  scene->awaitAnswers(kPlenty);
  scene->settle();
  CHECK(score->propertyValue() == 2);
  CHECK_FALSE(scene->answers(game).key);
  CHECK_FALSE(scene->current());

  // The frame's own word of the score and the key is older and undoes
  // neither.
  host.resetFrame();
  scene->draw(game, *renderer, kPlenty);
  scene->settle();
  CHECK(scene->current());
  CHECK(score->propertyValue() == 2);
  CHECK_FALSE(scene->answers(game).key);
  CHECK(scene->state() == ArtboardLane::State::ready);
  scene.reset();
  host.resetFrame();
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
    "a scene loads behind its compiled scripts, and not if they are malformed",
    "[deferred][splice][process]")
{
  bool malformed = GENERATE(false, true);
  cmd::ProcessScene::setChildArguments(
      {malformed ? "[scene-child-miscompiled]" : "[scene-child-compiled]"});
  cmd::DeferredFactory host;
  ArtboardLane::Options options;
  options.process = true;
  std::unique_ptr<ArtboardLane> scene(
      host.makeArtboardLane(read(kGame), options));
  REQUIRE(scene != nullptr);
  REQUIRE(scene->inProcess());
  untilLoaded(*scene);
  CHECK(
      scene->state() ==
      (malformed ? ArtboardLane::State::failed : ArtboardLane::State::ready));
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
    "a line of a scene's child longer than its host takes is cut to fit",
    "[deferred][splice][process][wasm]")
{
  cmd::DeferredFactory host;
  auto renderer = host.makeRenderer();
  std::vector<std::string> lines;
  ArtboardLane::Options options;
  // Its child logs the note. Each character is two bytes.
  for (int i = 0; i < 2500000; i++)
  {
    options.note += "\xc3\xa9";
  }
  options.log = [&](bool, const std::string& text) { lines.push_back(text); };
  options.childArguments = {"[scene-child-import]"};
  auto scene = open(host, read(kGame), true, options);
  REQUIRE(lines.size() == 1);
  const std::string cut = "... (cut)";
  const std::string& line = lines[0];
  CHECK(line.size() < (4 << 20));
  CHECK(line.size() > (4 << 20) - 128);
  REQUIRE(line.size() > cut.size());
  size_t kept = line.size() - cut.size();
  CHECK(line.compare(kept, cut.size(), cut) == 0);
  // Whole characters, to the last.
  CHECK(kept % 2 == 0);
  CHECK(options.note.compare(0, kept, line, 0, kept) == 0);

  auto game = scene->open(0);
  frame(*scene, game, *renderer);
  CHECK(scene->current());
  scene.reset();
  host.resetFrame();
}

// A scene whose child tells the lie named, and the lines it logged.
struct Lied
{
  explicit Lied(const char* lie)
  {
    setVariable("RIVE_SCENE_LIE", lie);
    ArtboardLane::Options options;
    options.process = true;
    options.childArguments = {"[scene-child-liar]"};
    // No limit, so only what it said or left unread ends it.
    options.stopAfter = std::chrono::milliseconds(0);
    options.log = [this](bool, const std::string& text) {
      lines.push_back(text);
    };
    scene.reset(host.makeArtboardLane(read(kGame), options));
    REQUIRE(scene != nullptr);
    child = static_cast<cmd::ProcessScene&>(*scene).childProcess();
  }
  ~Lied()
  {
    scene.reset();
    host.resetFrame();
  }
  // Past its loading, for a lie that comes after.
  void loaded()
  {
    untilLoaded(*scene);
    REQUIRE(scene->state() == ArtboardLane::State::ready);
  }
  // Whether its host's log has why it was ended, and nothing else.
  bool endedFor(const std::string& why) const
  {
    return lines == std::vector<std::string>{"lane ended: its process " + why};
  }
  // The scene's state once it is over or done says so, its host's frames
  // going by meanwhile.
  ArtboardLane::State until(const std::function<bool()>& done = [] {
    return false;
  })
  {
    auto began = Clock::now();
    ArtboardLane::State state;
    while (((state = scene->state()) == ArtboardLane::State::loading ||
            state == ArtboardLane::State::ready) &&
           !done() && Clock::now() - began < kPlenty)
    {
      scene->flush();
#ifdef WITH_RIVE_SCRIPTNET
      scriptnet::poll();
#endif
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return state;
  }

  cmd::DeferredFactory host;
  std::unique_ptr<ArtboardLane> scene;
  int child = -1;
  std::vector<std::string> lines;
};

namespace
{
struct Lie
{
  const char* name;
  // Why a tooling build's log says its child was ended.
  const char* why;
  bool loading = false;
};
constexpr const char*
    kUnheld = "sent a message that does not hold what it says";
constexpr const char* kTooLarge = "sent a message larger than its kind may be";
constexpr const char* kNotItsOwn = "sent a message only its host sends";
constexpr const char* kNoFile = "said it loaded what no file holds";
constexpr const char*
    kUnordered = "sent an answer whose instances or changes are out of order";
} // namespace

TEST_CASE(
    "a scene whose child says what none of this code would is ended",
    "[deferred][splice][process][wasm]")
{
  Lie lie = GENERATE(
      // More artboards than its message holds, a line longer than it, a line
      // with more after it and a message of nothing.
      Lie{"artboards", kUnheld, true},
      Lie{"log", kUnheld},
      Lie{"trailing", kUnheld},
      Lie{"empty", kUnheld},
      // A frame of two gigabytes and a line of five megabytes.
      Lie{"size", kTooLarge},
      Lie{"long", kTooLarge},
      // A kind there is none of, and one of its host's.
      Lie{"unknown", kNotItsOwn},
      Lie{"host", kNotItsOwn},
      // A property of no kind, an enumeration it never listed, a state and
      // an import result there are none of.
      Lie{"kind", kNoFile, true},
      Lie{"enum", kNoFile, true},
      Lie{"state", kNoFile, true},
      Lie{"import", kNoFile, true},
      Lie{"turn", "answered a turn it was never sent"});
  INFO(lie.name);
  Lied lied(lie.name);
  // Failed where the lie came before its host took that it had loaded.
  ArtboardLane::State state = lied.until();
  CHECK(
      (state == ArtboardLane::State::failed ||
       (state == ArtboardLane::State::stopped && !lie.loading)));
  CHECK_FALSE(alive(lied.child));
  CHECK(lied.endedFor(lie.why));
}

TEST_CASE(
    "a scene whose child repeats an answer or answers out of order is ended",
    "[deferred][splice][process][wasm]")
{
  Lie lie = GENERATE(
      // A turn's answer again, behind its frame, with nothing between and
      // as a frame behind one that drew nothing.
      Lie{"order", "answered out of order"},
      Lie{"again", "answered out of order"},
      Lie{"both", "answered out of order"},
      // A slot changed twice, and an instance named twice.
      Lie{"unordered", kUnordered},
      Lie{"instances", kUnordered},
      // A change cut short, which is not one out of order.
      Lie{"short", kUnheld});
  // Its host only looks, so a frame waits and what follows is behind it,
  // or takes frames.
  bool takes = GENERATE(false, true);
  INFO(lie.name << (takes ? " taken" : " left"));
  Lied lied(lie.name);
  lied.loaded();
  auto renderer = lied.host.makeRenderer();
  auto game = lied.scene->open(0);
  tick(*lied.scene, game);
  if (takes)
  {
    // Waited for, so its answers come to a host that takes frames.
    lied.scene->draw(game, *renderer, kPlenty);
  }
  CHECK(lied.until() == ArtboardLane::State::stopped);
  CHECK_FALSE(alive(lied.child));
  CHECK(lied.endedFor(lie.why));
}

TEST_CASE(
    "a scene whose child stops behind a frame its host has yet to take is "
    "over once that frame is taken",
    "[deferred][splice][process][wasm]")
{
  Lied lied("stops");
  lied.loaded();
  auto renderer = lied.host.makeRenderer();
  auto game = lied.scene->open(0);
  tick(*lied.scene, game);
  tick(*lied.scene, game);
  // Its host only looks, long enough for both to have come.
  auto began = Clock::now();
  CHECK(lied.until([&] {
    return Clock::now() - began > std::chrono::milliseconds(200);
  }) == ArtboardLane::State::ready);
  CHECK(lied.scene->frames() == 0);
  // Taking frames now, for as long as its child takes to answer.
  CHECK(lied.until([&] {
    lied.host.resetFrame();
    lied.scene->draw(game, *renderer, std::chrono::microseconds(0));
    return false;
  }) == ArtboardLane::State::stopped);
  CHECK(lied.scene->frames() == 1);
}

TEST_CASE(
    "a scene whose child stops with an answer it gave already is ended",
    "[deferred][splice][process][wasm]")
{
  Lied lied("restops");
  lied.loaded();
  auto game = lied.scene->open(0);
  tick(*lied.scene, game);
  tick(*lied.scene, game);
  // Its host only looks, so the frame waits and the stop stays behind it.
  CHECK(lied.until() == ArtboardLane::State::stopped);
  CHECK(lied.endedFor("answered out of order"));
}

TEST_CASE(
    "a scene whose child's frame lists more than its host copies is ended",
    "[deferred][splice][process][wasm]")
{
  const char* list = GENERATE("images", "retired", "groups");
  CAPTURE(list);
  Lied lied(list);
  lied.loaded();
  auto renderer = lied.host.makeRenderer();
  auto game = lied.scene->open(0);
  tick(*lied.scene, game);
  // Waited for, so its host takes the frame.
  lied.scene->draw(game, *renderer, kPlenty);
  CHECK(lied.until() == ArtboardLane::State::stopped);
  CHECK_FALSE(alive(lied.child));
  CHECK(lied.endedFor(kUnheld));
}

namespace
{
// Lets a test fill what a scene's host may hold of its child's.
struct SmallAnswers
{
  SmallAnswers() { cmd::ProcessScene::testingAnswerBytes(1 << 10); }
  ~SmallAnswers() { cmd::ProcessScene::testingAnswerBytes(0); }
};
} // namespace

TEST_CASE(
    "a scene whose child sends more than its host may hold is ended",
    "[deferred][splice][process][wasm]")
{
  SmallAnswers small;
  Lied lied("fills");
  lied.loaded();
  tick(*lied.scene, lied.scene->open(0));
  CHECK(lied.until() == ArtboardLane::State::stopped);
  CHECK_FALSE(alive(lied.child));
  CHECK(lied.endedFor("sent more than its host may hold"));
}

TEST_CASE(
    "a scene's host fires triggers no more often than a turn could have",
    "[deferred][splice][process][wasm]")
{
  Lied lied("fires");
  lied.loaded();
  auto game = lied.scene->open(0);
  auto data = lied.scene->data(game);
  REQUIRE(data != nullptr);
  auto fires = [&](const char* name) {
    return data->propertyValue(name)
        ->as<ViewModelInstanceTrigger>()
        ->propertyValue();
  };
  tick(*lied.scene, game);
  CHECK(lied.until([&] {
    lied.scene->settle();
    return fires("fire0") != 0;
  }) == ArtboardLane::State::ready);
  CHECK(fires("none") == 0);
  CHECK(fires("less") == 0);
  // No more than 1024 of one, nor than 65536 in all.
  CHECK(fires("fire0") == 1024);
  CHECK(fires("fire63") == 1024);
  CHECK(fires("fire64") == 0);
  CHECK(fires("fire65") == 0);
  CHECK(
      lied.lines ==
      std::vector<std::string>{
          "lane triggers cut: it fired more than its host takes at once"});
}

TEST_CASE(
    "a scene's inbox doubles and holds no more than it may",
    "[deferred][splice][process][wasm]")
{
  using cmd::ProcessScene;
  constexpr size_t kMost = 1 << 20;
  ProcessScene::Inbox inbox;
  std::vector<size_t> sizes;
  while (ProcessScene::makeRoom(inbox, kMost))
  {
    REQUIRE(inbox.capacity <= kMost);
    REQUIRE(inbox.capacity > inbox.size);
    if (inbox.size == 0)
    {
      inbox.bytes[0] = 42;
    }
    // Read full.
    inbox.size = inbox.capacity;
    sizes.push_back(inbox.size);
  }
  CHECK(
      sizes ==
      std::vector<size_t>{64 << 10, 128 << 10, 256 << 10, 512 << 10, kMost});
  CHECK(inbox.bytes[0] == 42);

  // What it holds is kept, and so is an empty one no larger than spare.
  ProcessScene::giveBack(inbox, kMost / 2);
  CHECK(inbox.capacity == kMost);
  inbox.size = 0;
  ProcessScene::giveBack(inbox, kMost);
  CHECK(inbox.capacity == kMost);
  ProcessScene::giveBack(inbox, kMost / 2);
  CHECK(inbox.capacity == 0);
  CHECK(inbox.bytes == nullptr);
}

TEST_CASE(
    "a scene's child holds back the retirements one frame cannot carry",
    "[deferred][splice][process][wasm]")
{
  using cmd::SceneChildRun;
  std::vector<uint64_t> held;
  std::vector<uint64_t> retired = {1, 2, 3};
  SceneChildRun::holdBack(retired, held, 2);
  CHECK(retired == std::vector<uint64_t>{1, 2});
  CHECK(held == std::vector<uint64_t>{3});
  // Those held go before the next frame's own.
  retired = {4, 5};
  SceneChildRun::holdBack(retired, held, 2);
  CHECK(retired == std::vector<uint64_t>{3, 4});
  CHECK(held == std::vector<uint64_t>{5});
  retired.clear();
  SceneChildRun::holdBack(retired, held, 2);
  CHECK(retired == std::vector<uint64_t>{5});
  CHECK(held.empty());
}

// The thread sanitizer ends the process on an allocation this large.
#if !defined(__SANITIZE_THREAD__) && !__has_feature(thread_sanitizer)
TEST_CASE(
    "a scene's inbox stays as it was without the memory to grow",
    "[deferred][splice][process][wasm]")
{
  using cmd::ProcessScene;
  ProcessScene::Inbox inbox;
  REQUIRE(ProcessScene::makeRoom(inbox, 1 << 20));
  uint8_t* held = inbox.bytes.get();
  // Said to be full of more than any machine has, so twice it is not there.
  constexpr size_t kHuge = std::numeric_limits<size_t>::max() / 4;
  inbox.size = inbox.capacity = kHuge;
  CHECK_FALSE(
      ProcessScene::makeRoom(inbox, std::numeric_limits<size_t>::max()));
  CHECK(inbox.bytes.get() == held);
  CHECK(inbox.size == kHuge);
  CHECK(inbox.capacity == kHuge);
}
#endif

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
#ifdef _WIN32
  HANDLE opened = OpenProcess(
      PROCESS_QUERY_LIMITED_INFORMATION,
      FALSE,
      process);
  fprintf(
      stderr,
      "  %s priority class: 0x%lx\n",
      whose,
      GetPriorityClass(opened));
  CloseHandle(opened);
#else
  std::string command = "ps -M -p " + std::to_string(process) +
                        " | grep -oE '[0-9]+[TRF] ' | tr '\\n' ' ' >&2";
  fprintf(stderr, "  %s thread priorities: ", whose);
  (void)system(command.c_str());
  fprintf(stderr, "\n");
#endif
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
#ifndef _WIN32
  getloadavg(load, 1);
#endif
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
  CHECK(came.rfind("200 ", 0) == 0);
  CHECK(came.compare(4, std::string::npos, TestNet::body(kBodyBytes)) == 0);
  CHECK(scene->state() == ArtboardLane::State::ready);
  scene.reset();
  host.resetFrame();
}

TEST_CASE(
    "a request that says more than its child sent reaches no network",
    "[deferred][splice][process][wasm][scriptnet]")
{
  // More headers than its message holds, a body longer than it, and an id
  // already out.
  const char* lie = GENERATE("headers", "body", "twice");
  INFO(lie);
  const bool twice = std::string(lie) == "twice";
  auto held = make_rcp<TestNet>(true);
  NetScope net(held);
  Lied lied(lie);
  CHECK(lied.until() == ArtboardLane::State::stopped);
  CHECK_FALSE(alive(lied.child));
  CHECK(held->starts.load() <= (twice ? 1 : 0));
  CHECK(
      lied.endedFor(twice ? "reused the id of a request still out" : kUnheld));
}

TEST_CASE(
    "a scene's host refuses what its child should have refused itself",
    "[deferred][splice][process][wasm][scriptnet]")
{
  auto held = make_rcp<TestNet>(true);
  NetScope net(held);
  SECTION("rive-cloud")
  {
    Lied lied("cloud");
    lied.until([&] { return !lied.lines.empty(); });
    REQUIRE(lied.lines.size() == 1);
    CHECK(lied.lines[0] == "refused 1: rive-cloud is not asked of a host");
    CHECK(held->starts.load() == 0);
  }
  SECTION("more than a turn's requests")
  {
    Lied lied("many");
    CHECK(lied.until([&] {
      return lied.lines.size() >= 2;
    }) == ArtboardLane::State::ready);
    REQUIRE(lied.lines.size() == 2);
    CHECK(lied.lines[0] == "refused 65: too much asked of the host at once");
    CHECK(lied.lines[1] == "refused 66: too much asked of the host at once");
  }
  SECTION("a turn's requests again with no new turn answered")
  {
    // After saying again that it loaded, and behind a frame that waits.
    const char* lie = GENERATE("rounds", "parked");
    INFO(lie);
    Lied lied(lie);
    lied.loaded();
    tick(*lied.scene, lied.scene->open(0));
    CHECK(lied.until([&] {
      return lied.lines.size() >= 64;
    }) == ArtboardLane::State::ready);
    REQUIRE(lied.lines.size() == 64);
    CHECK(lied.lines[0] == "refused 65: too much asked of the host at once");
    CHECK(lied.lines[63] == "refused 128: too much asked of the host at once");
  }
}

TEST_CASE(
    "a scene whose child reads nothing is ended for its turns and never for "
    "its answers",
    "[deferred][splice][process][wasm][scriptnet]")
{
  // Eight answers of half a megabyte to a child that may have two megabytes
  // of them waiting.
  constexpr uint32_t kBodyBytes = 512 << 10;
  auto answers = make_rcp<TestNet>(false, kBodyBytes);
  NetScope net(answers);
  scriptnet::NetLimits limits;
  limits.maxInFlightPerOwner = 2;
  limits.maxResponseBodyBytes = 2 * kBodyBytes;
  scriptnet::setLimits(limits);
  Lied lied("deaf");
  lied.until([&] { return answers->starts.load() == 8; });
  for (int i = 0; i < 3; i++)
  {
    scriptnet::poll();
    lied.scene->flush();
  }
  REQUIRE(lied.scene->state() == ArtboardLane::State::ready);
  REQUIRE(lied.lines.empty());

  SECTION("it hears that it left those past what may wait unread")
  {
    tellToListen(lied.child);
    CHECK(lied.until([&] {
      return lied.lines.size() >= 8;
    }) == ArtboardLane::State::ready);
    REQUIRE(lied.lines.size() == 8);
    // The first always fits.
    CHECK(lied.lines[0] == "answered 1");
    size_t refused = 0;
    for (const std::string& line : lied.lines)
    {
      if (line.rfind("answered ", 0) != 0)
      {
        refused++;
        CHECK(line.rfind("refused ", 0) == 0);
        CHECK(line.find(": the file left its answers unread") != line.npos);
      }
    }
    CHECK(refused >= 1);
  }
  SECTION("it is ended once its turns come to more than may wait")
  {
    auto game = lied.scene->open(0);
    auto text = lied.scene->data(game)
                    ->propertyValue("text")
                    ->as<ViewModelInstanceString>();
    // A megabyte a turn.
    auto turns = [&](int count) {
      for (int i = 0; i < count; i++)
      {
        text->propertyValue(
            std::string(1 << 20, static_cast<char>('a' + i % 2)));
        tick(*lied.scene, game);
      }
    };
    turns(60);
    CHECK(lied.scene->state() == ArtboardLane::State::ready);
    CHECK(lied.lines.empty());
    // Well past it, whatever a system's socket takes of them.
    turns(40);
    CHECK(lied.until() == ArtboardLane::State::stopped);
    CHECK_FALSE(alive(lied.child));
    CHECK(lied.endedFor("left too much unread"));
  }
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
