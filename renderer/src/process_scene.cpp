/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/cmd/process_scene.hpp"

#ifdef RIVE_PROCESS_SCENE
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <pthread/qos.h>
#include <sys/event.h>
#include <thread>
#else
#include <sys/prctl.h>
extern char** environ;
#endif

namespace rive::cmd
{
namespace
{
using Clock = std::chrono::steady_clock;
using scene_wire::Kind;
using scene_wire::Reader;
using scene_wire::Writer;

// A frame usually crosses in one write.
constexpr int kSocketBytes = 4 << 20;
constexpr size_t kReadBytes = 64 << 10;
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

using Inbox = ProcessScene::Inbox;

// Appends what the socket holds to the inbox: how much, 0 once the other
// end is gone and -1 when there is nothing yet.
ssize_t receiveInto(int socket, Inbox& inbox, bool wait)
{
  if (inbox.capacity - inbox.size < kReadBytes)
  {
    size_t capacity = std::max(inbox.capacity * 2, inbox.size + kReadBytes);
    std::unique_ptr<uint8_t[]> grown(new uint8_t[capacity]);
    if (inbox.size != 0)
    {
      memcpy(grown.get(), inbox.bytes.get(), inbox.size);
    }
    inbox.bytes = std::move(grown);
    inbox.capacity = capacity;
  }
  ssize_t got;
  do
  {
    got = recv(
        socket,
        inbox.bytes.get() + inbox.size,
        inbox.capacity - inbox.size,
        wait ? 0 : MSG_DONTWAIT);
  } while (got < 0 && errno == EINTR);
  inbox.size += got > 0 ? got : 0;
  return got < 0 && errno != EAGAIN && errno != EWOULDBLOCK ? 0 : got;
}

// Calls message with each whole message the inbox holds, in order, and drops
// those it takes: one it answers false to stays, with all after it.
template <typename F> void takeMessages(Inbox& inbox, F message)
{
  size_t taken = scene_wire::takeMessages(
      inbox.bytes.get(),
      inbox.size,
      message);
  if (taken != 0)
  {
    inbox.size -= taken;
    memmove(inbox.bytes.get(), inbox.bytes.get() + taken, inbox.size);
  }
}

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

std::vector<std::string>& childArguments()
{
  static std::vector<std::string> arguments{kSceneChildArgument};
  return arguments;
}

// A blocking write of every part, in as few writes as it takes.
bool sendParts(int socket, iovec* parts, int count)
{
  while (count > 0)
  {
    msghdr message{};
    message.msg_iov = parts;
    message.msg_iovlen = count;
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

// A child whose host is gone ends, even inside a frame it never leaves. A
// host gone before this is called left the child another parent to watch,
// which never goes: the socket still says who the host was.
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

bool sendMessage(int socket, std::vector<uint8_t>& message)
{
  iovec part{message.data(), message.size()};
  return sendParts(socket, &part, 1);
}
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

std::unique_ptr<ProcessScene> ProcessScene::start(
    DeferredFactory& host,
    std::vector<uint8_t>& bytes,
    const Options& options)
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

  std::vector<char*> arguments{path.data()};
  for (std::string& argument : childArguments())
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
  return std::unique_ptr<ProcessScene>(
      new ProcessScene(host, options, child, sockets[0], std::move(bytes)));
}

ProcessScene::ProcessScene(
    DeferredFactory& host,
    const Options& options,
    int child,
    int socket,
    std::vector<uint8_t>&& bytes)
    : SplicedScene(host, options)
    , m_child(child)
    , m_socket(socket)
    , m_owedSince(Clock::now())
{
  std::vector<uint8_t> head;
  Writer load(head, Kind::load);
  load.pod(capsOf(host));
  load.pod(target());
  load.pod(options.displayScale);
  load.pod(static_cast<uint32_t>(bytes.size()));
  load.finish(bytes.size());
  m_loader = std::thread([socket,
                          sent = &m_fileSent,
                          head = std::move(head),
                          file = std::move(bytes)]() mutable {
    iovec parts[] = {
        {head.data(), head.size()},
        {file.data(), file.size()},
    };
    sendParts(socket, parts, 2);
    sent->store(true);
  });
}

ProcessScene::~ProcessScene()
{
  stop();
  m_stream.release();
}

void ProcessScene::stop()
{
  if (m_child > 0)
  {
    kill(m_child, SIGKILL);
    int status;
    while (waitpid(m_child, &status, 0) < 0 && errno == EINTR)
    {
    }
    m_child = -1;
  }
  closeSocket();
  if (m_state == State::loading || m_state == State::ready)
  {
    m_state = State::stopped;
  }
}

// The loader's write ends once the child is gone, and only then may the
// descriptor go.
void ProcessScene::closeSocket()
{
  if (m_loader.joinable())
  {
    m_loader.join();
  }
  if (m_socket >= 0)
  {
    ::close(m_socket);
    m_socket = -1;
  }
  m_outgoing.clear();
  m_sent = 0;
}

void ProcessScene::send(std::vector<uint8_t>&& messages)
{
  if (m_socket < 0)
  {
    return;
  }
  // The turn this is is the first it owes.
  if (m_answered + 1 == m_turn)
  {
    m_owedSince = Clock::now();
  }
  m_outgoing.push_back(std::move(messages));
  flushSocket();
}

// Never waits: a child inside a long frame reads nothing, and what it has
// yet to take is kept here.
void ProcessScene::flushSocket()
{
  while (m_fileSent.load() && !m_outgoing.empty())
  {
    const std::vector<uint8_t>& message = m_outgoing.front();
    ssize_t wrote = ::send(
        m_socket,
        message.data() + m_sent,
        message.size() - m_sent,
        MSG_DONTWAIT | kNoSignal);
    if (wrote < 0)
    {
      if (errno == EINTR)
      {
        continue;
      }
      if (errno != EAGAIN && errno != EWOULDBLOCK)
      {
        // The child is gone, which the next read says.
        m_outgoing.clear();
        m_sent = 0;
      }
      return;
    }
    m_sent += wrote;
    if (m_sent == message.size())
    {
      m_outgoing.pop_front();
      m_sent = 0;
    }
  }
}

std::chrono::microseconds ProcessScene::owedFor() const
{
  bool owes = m_socket >= 0 && m_state == State::ready && m_answered < m_turn;
  return owes ? std::chrono::duration_cast<std::chrono::microseconds>(
                    Clock::now() - m_owedSince)
              : std::chrono::microseconds(0);
}

// A frame's changes must come before the host frame's draws of it, so only
// a settle and a draw take frames; a question about its state takes the
// acks before the first of them.
void ProcessScene::pump(bool frames)
{
  ssize_t got = -1;
  if (m_socket >= 0)
  {
    flushSocket();
    while ((got = receiveInto(m_socket, m_incoming, false)) > 0)
    {
      // A child part way through an answer is not stuck, however long its
      // host took to read.
      m_owedSince = Clock::now();
    }
  }
  takeMessages(m_incoming, [this, frames](const uint8_t* at) {
    // Asked of each frame: the one before it may now hold the host's.
    if (static_cast<Kind>(*at) == Kind::frame && !(frames && mayTake()))
    {
      return false;
    }
    receive(at);
    return true;
  });
  // An answer that waits here to be taken is one the child no longer owes.
  scene_wire::takeMessages(
      m_incoming.bytes.get(),
      m_incoming.size,
      [this](const uint8_t* at) {
        Reader reader(at);
        auto kind = reader.pod<Kind>();
        if (kind == Kind::frame || kind == Kind::ack)
        {
          answered(reader.pod<uint64_t>());
        }
        return true;
      });
  if (got == 0)
  {
    // It ended or was killed: what it last drew stays.
    if (m_state == State::loading)
    {
      m_state = State::failed;
    }
    else if (m_state == State::ready)
    {
      m_state = State::stopped;
    }
  }
  else
  {
    heedLimit();
  }
  // Over, whichever way it came to be: nothing of the child is kept.
  if (m_state != State::loading && m_state != State::ready && m_socket >= 0)
  {
    stop();
  }
}

void ProcessScene::receive(const uint8_t* at)
{
  Reader reader(at);
  auto kind = reader.pod<Kind>();
  switch (kind)
  {
    case Kind::loaded:
    {
      auto state = reader.pod<State>();
      auto importResult = reader.pod<ImportResult>();
      std::vector<Artboard> artboards(reader.pod<uint32_t>());
      for (Artboard& artboard : artboards)
      {
        artboard.name = reader.text();
        artboard.size = reader.pod<Vec2D>();
        artboard.viewModel = reader.pod<int32_t>();
      }
      LaneSchema schema;
      schema.viewModels.resize(reader.pod<uint32_t>());
      for (LaneSchema::ViewModel& viewModel : schema.viewModels)
      {
        viewModel.name = reader.text();
        viewModel.properties.resize(reader.pod<uint32_t>());
        for (LaneSchema::Property& property : viewModel.properties)
        {
          property.name = reader.text();
          property.kind = reader.pod<LaneSchema::Kind>();
          property.id = reader.pod<uint32_t>();
          property.reference = reader.pod<uint32_t>();
        }
      }
      schema.enums.resize(reader.pod<uint32_t>());
      for (std::vector<std::string>& keys : schema.enums)
      {
        keys.resize(reader.pod<uint32_t>());
        for (std::string& key : keys)
        {
          key = reader.text();
        }
      }
      // Killing it ends it whatever its scripts are doing.
      loaded(
          state,
          importResult,
          true,
          std::move(artboards),
          std::move(schema));
      break;
    }
    case Kind::frame:
    case Kind::ack:
    {
      SceneFrame answer;
      answer.drew = kind == Kind::frame;
      answer.turn = reader.pod<uint64_t>();
      answer.stopped = reader.pod<uint8_t>() != 0;
      answer.micros = reader.pod<uint32_t>();
      // Small, and copied so they are aligned; the streams are read where
      // they lie.
      std::vector<SceneFrame::Instance> instances;
      reader.list(instances);
      std::vector<SceneFrame::Change> changes(reader.pod<uint32_t>());
      for (SceneFrame::Change& change : changes)
      {
        change.instance = reader.pod<uint32_t>();
        change.change.slot = reader.pod<uint32_t>();
        change.change.number = reader.pod<double>();
        change.change.text = reader.text();
      }
      SplicedFrame::View frame;
      std::vector<SplicedFrame::Canvas> images;
      std::vector<uint64_t> retired;
      std::vector<uint32_t> groups;
      if (answer.drew)
      {
        reader.list(images);
        reader.list(retired);
        frame.canvasStarts = reader.bytes();
        reader.list(groups);
        uint32_t sizes[4];
        for (uint32_t& size : sizes)
        {
          size = reader.pod<uint32_t>();
        }
        frame.commands = reader.raw(sizes[0]);
        frame.blobs = reader.raw(sizes[1]);
        frame.oreCommands = reader.raw(sizes[2]);
        frame.oreBlobs = reader.raw(sizes[3]);
        frame.images = Span<const SplicedFrame::Canvas>(
            images.data(),
            images.size());
        frame.retired = Span<const uint64_t>(retired.data(), retired.size());
        frame.groups = Span<const uint32_t>(groups.data(), groups.size());
      }
      take(
          answer,
          Span<const SceneFrame::Instance>(instances.data(), instances.size()),
          changes,
          frame);
      answered(answer.turn);
      break;
    }
    default:
      break;
  }
}

void ProcessScene::answered(uint64_t turn)
{
  if (turn > m_answered)
  {
    m_answered = turn;
    // It goes straight on to the turns sent since.
    m_owedSince = Clock::now();
  }
}

void ProcessScene::await(std::chrono::microseconds patience)
{
  auto deadline = Clock::now() + patience;
  // Only while a frame may be taken: one held back is not on its way.
  while (mayTake() && m_takenFrame < m_frameTurn && m_socket >= 0 &&
         m_socket < FD_SETSIZE)
  {
    auto left = std::chrono::duration_cast<std::chrono::microseconds>(
        deadline - Clock::now());
    if (left.count() <= 0)
    {
      break;
    }
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(m_socket, &readable);
    timeval wait{
        static_cast<time_t>(left.count() / 1000000),
        static_cast<suseconds_t>(left.count() % 1000000)};
    select(m_socket + 1, &readable, nullptr, nullptr, &wait);
    pump(true);
  }
}

int runSceneChild(int socket)
{
  endWithHost(socket);
  if (const char* priority = getenv("RIVE_SCENE_PRIORITY");
      priority == nullptr || priority[0] != '0')
  {
    takeInteractivePriority();
  }

  Inbox incoming;
  ArtboardLaneOptions options;
  ore::ReplayCaps caps;
  SceneBody::Target target{0, 0};
  std::vector<uint8_t> file;
  bool loaded = false;
  while (!loaded)
  {
    if (receiveInto(socket, incoming, true) <= 0)
    {
      return 1;
    }
    takeMessages(incoming, [&](const uint8_t* at) {
      Reader reader(at);
      if (loaded || reader.pod<Kind>() != Kind::load)
      {
        return false;
      }
      caps = reader.pod<ore::ReplayCaps>();
      target = reader.pod<SceneBody::Target>();
      options.displayScale = reader.pod<float>();
      Span<const uint8_t> bytes = reader.bytes();
      file.assign(bytes.begin(), bytes.end());
      loaded = true;
      return true;
    });
  }

  // Its host ends it by killing it, so nothing bounds its calls.
  SceneBody
      body(file, options, std::make_shared<ScriptCallControl>(), caps, target);
  file = std::vector<uint8_t>();
  // The file left the inbox as large as itself.
  Inbox after;
  after.size = after.capacity = incoming.size;
  after.bytes.reset(new uint8_t[after.size]);
  memcpy(after.bytes.get(), incoming.bytes.get(), after.size);
  incoming = std::move(after);
  std::vector<uint8_t> answer;
  {
    Writer message(answer, Kind::loaded);
    message.pod(body.state());
    message.pod(body.importResult());
    std::vector<ArtboardLane::Artboard> artboards = body.artboards();
    message.pod(static_cast<uint32_t>(artboards.size()));
    for (const ArtboardLane::Artboard& artboard : artboards)
    {
      message.text(artboard.name);
      message.pod(artboard.size);
      message.pod(artboard.viewModel);
    }
    const LaneSchema& schema = body.schema();
    message.pod(static_cast<uint32_t>(schema.viewModels.size()));
    for (const LaneSchema::ViewModel& viewModel : schema.viewModels)
    {
      message.text(viewModel.name);
      message.pod(static_cast<uint32_t>(viewModel.properties.size()));
      for (const LaneSchema::Property& property : viewModel.properties)
      {
        message.text(property.name);
        message.pod(property.kind);
        message.pod(property.id);
        message.pod(property.reference);
      }
    }
    message.pod(static_cast<uint32_t>(schema.enums.size()));
    for (const std::vector<std::string>& keys : schema.enums)
    {
      message.pod(static_cast<uint32_t>(keys.size()));
      for (const std::string& key : keys)
      {
        message.text(key);
      }
    }
    message.finish();
  }
  if (!sendMessage(socket, answer) ||
      body.state() != ArtboardLane::State::ready)
  {
    return 1;
  }

  std::vector<uint8_t> head;
  for (;;)
  {
    // Everything sent while the last turn ran makes one turn.
    while (receiveInto(socket, incoming, false) > 0)
    {
    }
    // Whole turns only: what follows the last tick here is the next one's,
    // and would be answered under a turn it is not part of.
    const uint8_t* tick = nullptr;
    scene_wire::takeMessages(
        incoming.bytes.get(),
        incoming.size,
        [&](const uint8_t* at) {
          if (static_cast<Kind>(*at) == Kind::tick)
          {
            tick = at;
          }
          return true;
        });
    if (tick == nullptr)
    {
      if (receiveInto(socket, incoming, true) <= 0)
      {
        return 0;
      }
      continue;
    }
    takeMessages(incoming, [&](const uint8_t* at) {
      if (at > tick)
      {
        return false;
      }
      body.take(at);
      return true;
    });
    SceneFrame frame = body.answer();

    head.clear();
    Writer message(head, frame.drew ? Kind::frame : Kind::ack);
    message.pod(frame.turn);
    message.pod(static_cast<uint8_t>(frame.stopped));
    message.pod(frame.micros);
    message.list(frame.instances);
    message.pod(static_cast<uint32_t>(frame.changes.size()));
    for (const SceneFrame::Change& change : frame.changes)
    {
      message.pod(change.instance);
      message.pod(change.change.slot);
      message.pod(change.change.number);
      message.text(change.change.text);
    }
    if (!frame.drew)
    {
      message.finish();
      if (!sendMessage(socket, head))
      {
        return 0;
      }
      continue;
    }
    SplicedFrame& spliced = frame.frame;
    message.list(spliced.images);
    message.list(spliced.retired);
    message.list(spliced.canvasStarts);
    message.list(spliced.groups);
    // The streams follow the head as they are, each its size then its bytes.
    std::vector<uint8_t>* streams[] = {
        &spliced.commands,
        &spliced.blobs,
        &spliced.oreCommands,
        &spliced.oreBlobs,
    };
    size_t following = 0;
    for (std::vector<uint8_t>* stream : streams)
    {
      message.pod(static_cast<uint32_t>(stream->size()));
      following += stream->size();
    }
    message.finish(following);
    iovec parts[] = {
        {head.data(), head.size()},
        {spliced.commands.data(), spliced.commands.size()},
        {spliced.blobs.data(), spliced.blobs.size()},
        {spliced.oreCommands.data(), spliced.oreCommands.size()},
        {spliced.oreBlobs.data(), spliced.oreBlobs.size()},
    };
    if (!sendParts(socket, parts, 5))
    {
      return 0;
    }
  }
}
} // namespace rive::cmd
#endif
