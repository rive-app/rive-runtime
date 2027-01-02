/*
 * Copyright 2026 Rive
 */
#pragma once

#include "rive/renderer/cmd/scene_link.hpp"
#include "rive/renderer/cmd/threaded_scene.hpp"
#ifdef WITH_RIVE_SCRIPTNET
#include "rive/scriptnet/net.hpp"
#include <unordered_map>
#endif
#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// A scene in a child of its own, a process where the system has them, so
// its host ends it by killing it and nothing of its scripts has to be
// bounded from inside. On the web the child is a Worker with an instance of
// the module of its own (see scene_child.hpp for where it is built).
#ifdef RIVE_PROCESS_SCENE

namespace rive::cmd
{
// A scene in a child. What its host says goes to it over a SceneLink and
// each frame it finishes comes back as bytes, spliced into the host's stream
// as a thread's are.
class ProcessScene : public SplicedScene
{
public:
  // Starts the child, which imports bytes, taking them only when it
  // started; null when no child could be made. host outlives the scene.
  static std::unique_ptr<ProcessScene> start(
      DeferredFactory& host,
      std::vector<uint8_t>& bytes,
      const Options& options);
  // Kills the child, whatever it is doing.
  ~ProcessScene() override;

#ifndef __EMSCRIPTEN__
  // The arguments a child process is started with after this executable's
  // path, which must make it call runSceneChild.
  static void setChildArguments(std::vector<std::string> arguments);
#endif
#ifdef __ANDROID__
  // Android starts no programs, so there the app starts each child: a
  // process of its own that calls runSceneChild on the socket's other end.
  // process is held for as long as the scene has the child.
  struct StartedChild
  {
    int socket = -1;
    std::shared_ptr<void> process;
  };
  static void setChildStarter(std::function<StartedChild()> start);
  // A sandboxed child can read no cache of compiled scripts, so the app
  // may give it a file's. Called off the host's thread, and its answer goes
  // unused once stopped is set.
  struct CompiledModule
  {
    uint64_t moduleKey = 0;
    bool hardwareBounds = false;
    std::vector<uint8_t> artifact;
  };
  static void setCompiledModules(
      std::function<std::vector<CompiledModule>(
          Span<const uint8_t> file,
          const std::atomic<bool>& stopped)> compiled);
#endif

  bool inProcess() const override { return true; }
  void stop() override;

  // What the system knows the child by, -1 once it is gone.
  int childProcess() const;

  // Bytes read off a socket, held until whole messages can be taken.
  // Raw, so megabytes arrive with one copy in every build.
  struct Inbox
  {
    std::unique_ptr<uint8_t[]> bytes;
    size_t size = 0;
    size_t capacity = 0;
  };
  // Makes room in the inbox for one more read, twice what it had. False
  // when that is more than most or the memory is not there.
  static bool makeRoom(Inbox& inbox, size_t most);
  // Frees an empty inbox with room for more than spare: one heavy frame's
  // is not kept for the frames after it.
  static void giveBack(Inbox& inbox, size_t spare);
#ifdef TESTING
  // The most an answer may hold, for scenes pumped from here on. Zero for
  // what the build allows.
  static void testingAnswerBytes(uint32_t bytes);
#endif

protected:
  void send(std::vector<uint8_t>&& messages) override;
  void pump(bool frames) override;
  void await(std::chrono::microseconds patience) override;
  void awaitTurn(std::chrono::microseconds patience) override;
  std::chrono::microseconds owedFor() const override;

private:
  ProcessScene(
      DeferredFactory& host,
      const Options& options,
      std::unique_ptr<SceneChild> child);
  void flushOutgoing();
  void dropOutgoing();
  void heedQueued();
  // Why a child is believed no further, which a tooling build's log says.
  enum class Broke : uint8_t
  {
    read,
    size,
    kind,
    turn,
    order,
    listed,
    request,
    schema,
    held,
    unread,
  };
  void broke(Broke why);
  // Waits for the child to say more. False with no time or no child left.
  bool awaitChild(std::chrono::steady_clock::time_point deadline);
  void receive(const uint8_t* at);
  // Whether a frame of the turn comes after every answer taken, or waited
  // while those that draw nothing passed it.
  bool frameInOrder(uint64_t turn) const;
  // The child answered turn.
  void answered(uint64_t turn);
#ifdef WITH_RIVE_SCRIPTNET
  class Fetch;
  // Tells the child how its request came out, with its next turn.
  void fetched(
      scriptnet::RequestId id,
      const scriptnet::HttpResponse* response,
      const scriptnet::NetError* error);
  void cancelFetches();

  // The child's requests in flight, by its id for each, and whose they are
  // to this process's limits.
  std::unordered_map<scriptnet::RequestId, scriptnet::RequestId> m_fetches;
  uint64_t m_fetchOwner = 0;
  // How many the child has sent since its last answer.
  uint32_t m_requests = 0;
#endif

  // Null once it is stopped or gone.
  std::unique_ptr<SceneChild> m_child;
  // Whole messages in order, and how much of the first is sent.
  std::deque<std::vector<uint8_t>> m_outgoing;
  size_t m_sent = 0;
  // Their bytes yet to be sent.
  uint64_t m_queued = 0;
  // The child said or left what this code never would: the next pump ends it.
  bool m_broke = false;
  // The newest turn of the frames an answer passed while they waited.
  uint64_t m_passed = 0;
  Inbox m_incoming;
  // The newest turn the child is known to have answered, taken or not.
  uint64_t m_answered = 0;
  // When the child began what it owes.
  std::chrono::steady_clock::time_point m_owedSince;
};

// A child's life over the link to its host, in steps for a child that cannot
// wait inside a call, as a Worker cannot without holding its own event loop.
class SceneChildRun
{
public:
  // host outlives it. options are the child's own, as runSceneChild's.
  explicit SceneChildRun(SceneLink& host, ArtboardLaneOptions options = {});
  ~SceneChildRun();
  // Takes what the host has sent and answers the turns it finds whole,
  // without waiting for more. False once the child is over.
  bool step();
  // Its exit code once it is over.
  int code() const { return m_code; }
  // Leaves retired the first most of held then its own, and held the rest.
  static void holdBack(
      std::vector<uint64_t>& retired,
      std::vector<uint64_t>& held,
      size_t most);

private:
  void end(int code);
  void load();
  bool answered();
  bool write(SceneFrame& frame);
  void log(bool error, const std::string& text);
  bool send(const SceneLink::Bytes* parts, size_t count);
#ifdef WITH_RIVE_SCRIPTNET
  class HostNet;
  void fetched(const uint8_t* at);
#endif

  SceneLink& m_host;
  std::mutex m_sending;
#ifdef WITH_RIVE_SCRIPTNET
  rcp<HostNet> m_net;
#endif
  ProcessScene::Inbox m_incoming;
  // Before the body, which keeps a reference to them.
  ArtboardLaneOptions m_options;
  std::unique_ptr<SceneBody> m_body;
  std::vector<uint8_t> m_head;
  // Retirements past what one frame may carry, for the next.
  std::vector<uint64_t> m_retiring;
  int m_code = 0;
  bool m_over = false;
};

// The same for a child that may wait: its whole life, returning its exit
// code.
int runSceneChild(SceneLink& host, ArtboardLaneOptions options = {});

} // namespace rive::cmd
#endif
