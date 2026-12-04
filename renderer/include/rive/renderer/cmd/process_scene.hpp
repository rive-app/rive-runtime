/*
 * Copyright 2026 Rive
 */
#pragma once

#include "rive/renderer/cmd/threaded_scene.hpp"
#include <atomic>
#include <deque>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// A scene in a process of its own, so its host ends it by killing it and
// nothing of its scripts has to be bounded from inside (see scene_child.hpp
// for where it is built).
#ifdef RIVE_PROCESS_SCENE

namespace rive::cmd
{
// A scene in a child process. What its host says goes to it over a socket
// and each frame it finishes comes back as bytes, spliced into the host's
// stream as a thread's are.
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

  // The arguments a child is started with after this executable's path,
  // which must make it call runSceneChild.
  static void setChildArguments(std::vector<std::string> arguments);

  bool inProcess() const override { return true; }
  void stop() override;

  int childProcess() const { return m_child; }

  // Bytes read off a socket, held until whole messages can be taken.
  // Raw, so megabytes arrive with one copy in every build.
  struct Inbox
  {
    std::unique_ptr<uint8_t[]> bytes;
    size_t size = 0;
    size_t capacity = 0;
  };

protected:
  void send(std::vector<uint8_t>&& messages) override;
  void pump(bool frames) override;
  void await(std::chrono::microseconds patience) override;
  std::chrono::microseconds owedFor() const override;

private:
  ProcessScene(
      DeferredFactory& host,
      const Options& options,
      int child,
      int socket,
      std::vector<uint8_t>&& bytes);
  void flushSocket();
  void receive(const uint8_t* at);
  // The child answered turn.
  void answered(uint64_t turn);
  void closeSocket();

  int m_child = -1;
  int m_socket = -1;
  // Sends the file, megabytes the host's thread must not wait on the
  // socket to take. Nothing else is sent until it has.
  std::thread m_loader;
  std::atomic<bool> m_fileSent{false};
  // Whole messages in order, and how much of the first is sent.
  std::deque<std::vector<uint8_t>> m_outgoing;
  size_t m_sent = 0;
  Inbox m_incoming;
  // The newest turn the child is known to have answered, taken or not.
  uint64_t m_answered = 0;
  // When the child began what it owes.
  std::chrono::steady_clock::time_point m_owedSince;
};

} // namespace rive::cmd
#endif
