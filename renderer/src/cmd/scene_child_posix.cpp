/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/cmd/process_scene.hpp"
#include "rive/renderer/cmd/scene_wire.hpp"

// A scene's child as a process of this executable, over a socket.
#if defined(RIVE_PROCESS_SCENE) && !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#ifndef __ANDROID__
#include <spawn.h>
#endif
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <pthread/qos.h>
#include <sys/event.h>
#else
#include <sys/prctl.h>
extern char** environ;
#endif

namespace rive::cmd
{
namespace
{
// A frame usually crosses in one write.
constexpr int kSocketBytes = 4 << 20;
#ifdef __APPLE__
constexpr int kNoSignal = 0;
// The child is spawned with only the descriptors it is named.
constexpr int kSocketType = SOCK_STREAM;
#else
constexpr int kNoSignal = MSG_NOSIGNAL;
// Closed in every other child, which a scene starting on another thread
// would else hand its own: an end held open there keeps a write to a killed
// child from ever ending.
constexpr int kSocketType = SOCK_STREAM | SOCK_CLOEXEC;
#endif

void sizeSocket(int socket)
{
  setsockopt(
      socket,
      SOL_SOCKET,
      SO_SNDBUF,
      &kSocketBytes,
      sizeof(kSocketBytes));
  setsockopt(
      socket,
      SOL_SOCKET,
      SO_RCVBUF,
      &kSocketBytes,
      sizeof(kSocketBytes));
}

#ifndef __ANDROID__
std::string executablePath()
{
  char path[4096];
#ifdef __APPLE__
  uint32_t size = sizeof(path);
  return _NSGetExecutablePath(path, &size) == 0 ? path : "";
#else
  ssize_t size = readlink("/proc/self/exe", path, sizeof(path) - 1);
  return size > 0 ? std::string(path, size) : "";
#endif
}
#endif

std::vector<std::string>& childArguments()
{
  static std::vector<std::string> arguments{kSceneChildArgument};
  return arguments;
}

// A child whose host is gone ends, even inside a frame it never leaves. A
// host gone before this is called left the child another parent to watch,
// which never goes: the socket still says who the host was.
#ifdef __ANDROID__
// The system starts the child there, so the host is no parent to watch: its
// end of the socket closing says it is gone.
void endWithHost(int socket)
{
  std::thread([socket] {
    pollfd host{socket, POLLRDHUP, 0};
    while ((host.revents & (POLLRDHUP | POLLHUP | POLLERR)) == 0)
    {
      poll(&host, 1, -1);
    }
    _exit(0);
  }).detach();
}
#else
void endWithHost(int socket)
{
  pid_t host = getppid();
#ifdef __APPLE__
  pid_t made = host;
  socklen_t size = sizeof(made);
  getsockopt(socket, SOL_LOCAL, LOCAL_PEERPID, &made, &size);
#else
  prctl(PR_SET_PDEATHSIG, SIGKILL);
  ucred peer{host, 0, 0};
  socklen_t size = sizeof(peer);
  getsockopt(socket, SOL_SOCKET, SO_PEERCRED, &peer, &size);
  pid_t made = peer.pid;
#endif
  if (made != host)
  {
    _exit(0);
  }
#ifdef __APPLE__
  std::thread([host] {
    int queue = kqueue();
    struct kevent change, event;
    EV_SET(&change, host, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, nullptr);
    // Returns for a host already gone too.
    while (kevent(queue, &change, 1, &event, 1, nullptr) < 0 && errno == EINTR)
    {
    }
    _exit(0);
  }).detach();
#endif
}
#endif

// In as few writes as it takes, waiting for the other end to take them.
bool writeAllTo(int socket, const SceneLink::Bytes* bytes, size_t count)
{
  std::vector<iovec> held(count);
  for (size_t i = 0; i < count; i++)
  {
    held[i] = {const_cast<uint8_t*>(bytes[i].data), bytes[i].size};
  }
  iovec* parts = held.data();
  while (count > 0)
  {
    msghdr message{};
    message.msg_iov = parts;
    message.msg_iovlen = static_cast<int>(count);
    ssize_t sent = sendmsg(socket, &message, kNoSignal);
    if (sent < 0)
    {
      if (errno == EINTR)
      {
        continue;
      }
      return false;
    }
    while (count > 0 && static_cast<size_t>(sent) >= parts->iov_len)
    {
      sent -= parts->iov_len;
      parts++;
      count--;
    }
    if (count > 0)
    {
      parts->iov_base = static_cast<char*>(parts->iov_base) + sent;
      parts->iov_len -= sent;
    }
  }
  return true;
}

// Either end of the socket, as the interface its end is. The descriptor is
// its maker's to close.
template <typename End> class OverSocket : public End
{
public:
  explicit OverSocket(int socket) : m_socket(socket) {}

  ptrdiff_t read(uint8_t* into, size_t room) override
  {
    ssize_t got;
    do
    {
      got = recv(m_socket, into, room, MSG_DONTWAIT);
    } while (got < 0 && errno == EINTR);
    return got < 0 && errno != EAGAIN && errno != EWOULDBLOCK ? 0 : got;
  }

  ptrdiff_t write(const uint8_t* from, size_t size) override
  {
    ssize_t wrote;
    do
    {
      wrote = ::send(m_socket, from, size, MSG_DONTWAIT | kNoSignal);
    } while (wrote < 0 && errno == EINTR);
    if (wrote >= 0)
    {
      return wrote;
    }
    return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : -1;
  }

  bool writeAll(const SceneLink::Bytes* parts, size_t count) override
  {
    return writeAllTo(m_socket, parts, count);
  }

  void awaitReadable(std::chrono::microseconds patience) override
  {
    if (m_socket >= FD_SETSIZE)
    {
      // No set holds it, so to the millisecond, and up: 0 would not wait.
      pollfd waited{m_socket, POLLIN, 0};
      poll(&waited, 1, static_cast<int>((patience.count() + 999) / 1000));
      return;
    }
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(m_socket, &readable);
    timeval wait{
        static_cast<time_t>(patience.count() / 1000000),
        static_cast<suseconds_t>(patience.count() % 1000000)};
    select(m_socket + 1, &readable, nullptr, nullptr, &wait);
  }

protected:
  int m_socket;
};

#ifdef __ANDROID__
using CompiledModules = std::function<std::vector<ProcessScene::CompiledModule>(
    Span<const uint8_t>,
    const std::atomic<bool>&)>;

CompiledModules& compiledModules()
{
  static CompiledModules compiled;
  return compiled;
}

// The message a file's compiled scripts cross in, empty with none to send.
std::vector<uint8_t> compiledMessage(
    const std::vector<uint8_t>& file,
    const std::atomic<bool>& stopped)
{
  std::vector<uint8_t> out;
  if (!compiledModules())
  {
    return out;
  }
  std::vector<ProcessScene::CompiledModule> compiled = compiledModules()(
      file,
      stopped);
  if (stopped.load())
  {
    return out;
  }
  scene_wire::Writer message(out, scene_wire::Kind::compiled);
  message.pod(static_cast<uint32_t>(compiled.size()));
  for (const ProcessScene::CompiledModule& module : compiled)
  {
    message.pod(module.moduleKey);
    message.pod(static_cast<uint8_t>(module.hardwareBounds));
    message.bytes(module.artifact.data(), module.artifact.size());
  }
  message.finish();
  return out;
}
#endif

class ProcessChild : public OverSocket<SceneChild>
{
public:
  ProcessChild(
      pid_t child,
      int socket,
      std::vector<uint8_t> head,
      std::vector<uint8_t>&& file)
      : OverSocket(socket)
      , m_child(child)
      // Megabytes the host's thread must not wait on the socket to take, and
      // on Android scripts it must not wait on to compile.
      , m_loader([socket,
                  sent = &m_sent,
#ifdef __ANDROID__
                  stopped = &m_stopped,
#endif
                  head = std::move(head),
                  file = std::move(file)] {
#ifdef __ANDROID__
        std::vector<uint8_t> compiled = compiledMessage(file, *stopped);
        Bytes ahead{compiled.data(), compiled.size()};
        writeAllTo(socket, &ahead, 1);
        compiled = std::vector<uint8_t>();
#endif
        Bytes parts[] = {
            {head.data(), head.size()},
            {file.data(), file.size()},
        };
        writeAllTo(socket, parts, 2);
        // From here its host only writes what the socket takes at once, and
        // on Apple systems a send's own flag does not keep it from waiting.
        fcntl(socket, F_SETFL, fcntl(socket, F_GETFL) | O_NONBLOCK);
        sent->store(true);
      })
  {}

  ~ProcessChild() override
  {
#ifdef __ANDROID__
    m_stopped.store(true);
    // The child is the system's to end, which it does on losing its host.
    shutdown(m_socket, SHUT_RDWR);
#else
    kill(m_child, SIGKILL);
    int status;
    while (waitpid(m_child, &status, 0) < 0 && errno == EINTR)
    {
    }
#endif
    // The loader's write ends once the child is gone, and only then may the
    // descriptor go.
    m_loader.join();
    ::close(m_socket);
  }

  bool started() const override { return m_sent.load(); }
  int id() const override { return m_child; }

#ifdef __ANDROID__
  // What the app keeps the child's process by.
  std::shared_ptr<void> process;
#endif

private:
  pid_t m_child;
  std::atomic<bool> m_sent{false};
#ifdef __ANDROID__
  std::atomic<bool> m_stopped{false};
#endif
  std::thread m_loader;
};
} // namespace

void takeInteractivePriority()
{
#ifdef __APPLE__
  // Without an app's role a quality of service class gives no priority.
  // The role and tiers are what Chromium gives each of its helpers.
  task_category_policy_data_t role{TASK_FOREGROUND_APPLICATION};
  task_policy_set(
      mach_task_self(),
      TASK_CATEGORY_POLICY,
      reinterpret_cast<task_policy_t>(&role),
      TASK_CATEGORY_POLICY_COUNT);
  task_qos_policy tiers{LATENCY_QOS_TIER_0, THROUGHPUT_QOS_TIER_0};
  task_policy_set(
      mach_task_self(),
      TASK_BASE_QOS_POLICY,
      reinterpret_cast<task_policy_t>(&tiers),
      TASK_QOS_POLICY_COUNT);
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
}

void ProcessScene::setChildArguments(std::vector<std::string> arguments)
{
  childArguments() = std::move(arguments);
}

#ifdef __ANDROID__
static std::function<ProcessScene::StartedChild()>& childStarter()
{
  static std::function<ProcessScene::StartedChild()> starter;
  return starter;
}

void ProcessScene::setCompiledModules(CompiledModules compiled)
{
  compiledModules() = std::move(compiled);
}

void ProcessScene::setChildStarter(std::function<StartedChild()> start)
{
  childStarter() = std::move(start);
}

std::unique_ptr<SceneChild> SceneChild::start(
    std::vector<uint8_t> head,
    std::vector<uint8_t>& file,
    const std::vector<std::string>&)
{
  ProcessScene::StartedChild started = childStarter()
                                           ? childStarter()()
                                           : ProcessScene::StartedChild();
  if (started.socket < 0)
  {
    return nullptr;
  }
  sizeSocket(started.socket);
  auto child = std::make_unique<ProcessChild>(
      0,
      started.socket,
      std::move(head),
      std::move(file));
  child->process = std::move(started.process);
  return child;
}
#else
std::unique_ptr<SceneChild> SceneChild::start(
    std::vector<uint8_t> head,
    std::vector<uint8_t>& file,
    const std::vector<std::string>& ownArguments)
{
  int sockets[2];
  std::string path = executablePath();
  if (path.empty() || socketpair(AF_UNIX, kSocketType, 0, sockets) != 0)
  {
    return nullptr;
  }
  sizeSocket(sockets[0]);
  sizeSocket(sockets[1]);
  fcntl(sockets[0], F_SETFD, FD_CLOEXEC);
#ifdef __APPLE__
  int on = 1;
  setsockopt(sockets[0], SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif

  std::vector<std::string> after = ownArguments.empty() ? childArguments()
                                                        : ownArguments;
  std::vector<char*> arguments{path.data()};
  for (std::string& argument : after)
  {
    arguments.push_back(argument.data());
  }
  arguments.push_back(nullptr);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, sockets[1], kSceneChildSocket);
  posix_spawnattr_t attributes;
  posix_spawnattr_init(&attributes);
#ifdef __APPLE__
  // The child takes its socket and the standard three, nothing else.
  posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
  for (int inherited : {0, 1, 2, kSceneChildSocket})
  {
    posix_spawn_file_actions_addinherit_np(&actions, inherited);
  }
  char** environment = *_NSGetEnviron();
#else
  char** environment = environ;
#endif
  pid_t child;
  int failed = posix_spawn(
      &child,
      path.c_str(),
      &actions,
      &attributes,
      arguments.data(),
      environment);
  posix_spawn_file_actions_destroy(&actions);
  posix_spawnattr_destroy(&attributes);
  ::close(sockets[1]);
  if (failed != 0)
  {
    ::close(sockets[0]);
    return nullptr;
  }
  return std::make_unique<ProcessChild>(
      child,
      sockets[0],
      std::move(head),
      std::move(file));
}
#endif

int runSceneChild(int socket, const ArtboardLaneOptions& options)
{
  endWithHost(socket);
  if (const char* priority = getenv("RIVE_SCENE_PRIORITY");
      priority == nullptr || priority[0] != '0')
  {
    takeInteractivePriority();
  }
  OverSocket<SceneLink> host(socket);
  return runSceneChild(host, options);
}

int runSceneChild(int socket)
{
  return runSceneChild(socket, ArtboardLaneOptions());
}
} // namespace rive::cmd
#endif
