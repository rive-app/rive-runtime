/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/cmd/process_scene.hpp"

#ifdef RIVE_PROCESS_SCENE
#if defined(__ANDROID__) && defined(WITH_RIVE_SCRIPTING_WASM)
#include "rive/wasm/wasm_runtime.hpp"
#endif
#ifdef WITH_RIVE_SCRIPTNET
#include "rive/async/work_pool.hpp"
#include <unordered_set>
#endif
#include <algorithm>
#include <cstring>
#include <new>

namespace rive::cmd
{
namespace
{
using Clock = std::chrono::steady_clock;
using scene_wire::Kind;
using scene_wire::Reader;
using scene_wire::Writer;

constexpr size_t kReadBytes = 64 << 10;
// One pump reads no more: a child that logs without end must not hold its
// host.
constexpr size_t kPumpBytes = 8 << 20;
// The most an answer may say it holds, with the textures its file uploads
// and the text it set.
#ifdef __EMSCRIPTEN__
// Less on the web, where an inbox doubling to hold two must fit a 2 GiB heap.
constexpr uint32_t kAnswerBytes = 256 << 20;
#else
constexpr uint32_t kAnswerBytes = 1u << 30;
#endif
#ifdef TESTING
// Lowered by a test, which cannot fill what an answer may hold.
uint32_t mostAnswerBytes = kAnswerBytes;
#else
constexpr uint32_t mostAnswerBytes = kAnswerBytes;
#endif
// The most any other message may: a schema, a line, a request less its body.
// And the most of each list its host copies out of a frame.
constexpr uint32_t kMessageBytes = 4 << 20;
// What an inbox may hold: an answer its host has yet to take, and the next.
size_t inboxBytes() { return 2 * size_t(mostAnswerBytes); }
// What may wait unread for a child past what its answers may: turns and
// refusals, each small.
constexpr uint64_t kQueuedBytes = 64 << 20;
// No steady frame takes an inbox this large.
constexpr size_t kSpareBytes = 64 << 20;
// What a child's log line may hold, which leaves its message room to say so.
constexpr size_t kLineBytes = kMessageBytes - 64;

using Inbox = ProcessScene::Inbox;

// Gives the inbox room for capacity bytes and no more, which is no less
// than it holds. False, with the inbox as it was, without the memory.
bool fit(Inbox& inbox, size_t capacity)
{
  Inbox fitted;
  fitted.size = inbox.size;
  fitted.capacity = capacity;
  fitted.bytes.reset(new (std::nothrow) uint8_t[capacity]);
  if (fitted.bytes == nullptr)
  {
    return false;
  }
  if (inbox.size != 0)
  {
    memcpy(fitted.bytes.get(), inbox.bytes.get(), inbox.size);
  }
  inbox = std::move(fitted);
  return true;
}

// What receiveInto answers when the inbox may hold no more.
constexpr ptrdiff_t kNoRoom = -2;

// Appends what the link holds to the inbox, which holds no more than most:
// how much, 0 once the other end is gone and -1 when there is nothing yet.
ptrdiff_t receiveInto(SceneLink& link, Inbox& inbox, size_t most)
{
  if (!ProcessScene::makeRoom(inbox, most))
  {
    return kNoRoom;
  }
  ptrdiff_t got = link.read(
      inbox.bytes.get() + inbox.size,
      inbox.capacity - inbox.size);
  inbox.size += got > 0 ? got : 0;
  return got;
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

// Walks the inbox's whole messages and takes out those drop answers true to,
// wherever they are.
template <typename F> void dropMessages(Inbox& inbox, F drop)
{
  uint8_t* data = inbox.bytes.get();
  size_t at = 0;
  size_t kept = 0;
  while (inbox.size - at >= sizeof(uint32_t))
  {
    const uint8_t* message = data + at + sizeof(uint32_t);
    uint32_t length = scene_wire::sizeOf(message);
    if (inbox.size - at - sizeof(length) < length)
    {
      break;
    }
    size_t whole = sizeof(length) + length;
    if (!drop(message))
    {
      // Nothing moves until something was dropped: what waits may be large.
      if (kept != at)
      {
        memmove(data + kept, data + at, whole);
      }
      kept += whole;
    }
    at += whole;
  }
  if (kept != at)
  {
    memmove(data + kept, data + at, inbox.size - at);
    inbox.size -= at - kept;
  }
}

// The message the inbox ends part way through: null when it ends on a whole
// one or has yet to say what kind the next is.
const uint8_t* partial(const Inbox& inbox)
{
  size_t whole = scene_wire::takeMessages(
      inbox.bytes.get(),
      inbox.size,
      [](const uint8_t*) { return true; });
  return inbox.size - whole > sizeof(uint32_t)
             ? inbox.bytes.get() + whole + sizeof(uint32_t)
             : nullptr;
}

#ifdef WITH_RIVE_SCRIPTNET
using scriptnet::NetLimits;
constexpr uint32_t NetLimits::* kLimitCounts[] = {
    &NetLimits::maxInFlightPerOwner,
    &NetLimits::maxQueuedPerOwner,
    &NetLimits::maxQueuedBodyBytesPerOwner,
    &NetLimits::maxUndeliveredPerOwner,
    &NetLimits::maxUndeliveredBytesPerOwner,
    &NetLimits::maxRequestBodyBytes,
    &NetLimits::maxResponseBodyBytes,
    &NetLimits::defaultTimeoutMs,
    &NetLimits::maxTimeoutMs,
    &NetLimits::watchdogGraceMs,
    &NetLimits::maxUrlLength,
    &NetLimits::maxHeaderCount,
    &NetLimits::maxHeaderBytes,
    &NetLimits::maxRedirects,
};

void putLimits(Writer& message, const NetLimits& limits)
{
  for (auto count : kLimitCounts)
  {
    message.pod(limits.*count);
  }
  message.pod(static_cast<uint8_t>(limits.allowLocalAddresses));
  message.pod(static_cast<uint32_t>(limits.allowedHosts.size()));
  for (const std::string& host : limits.allowedHosts)
  {
    message.text(host);
  }
}

NetLimits takeLimits(Reader& reader)
{
  NetLimits limits;
  for (auto count : kLimitCounts)
  {
    limits.*count = reader.pod<uint32_t>();
  }
  limits.allowLocalAddresses = reader.pod<uint8_t>() != 0;
  limits.allowedHosts.resize(reader.count(sizeof(uint32_t)));
  for (std::string& host : limits.allowedHosts)
  {
    host = reader.text();
  }
  return limits;
}

void putHeaders(Writer& message, const scriptnet::HttpHeaders& headers)
{
  message.pod(static_cast<uint32_t>(headers.size()));
  for (const scriptnet::HttpHeader& header : headers)
  {
    message.text(header.name);
    message.text(header.value);
  }
}

scriptnet::HttpHeaders takeHeaders(Reader& reader)
{
  scriptnet::HttpHeaders headers(reader.count(2 * sizeof(uint32_t)));
  for (scriptnet::HttpHeader& header : headers)
  {
    header.name = reader.text();
    header.value = reader.text();
  }
  return headers;
}

std::vector<uint8_t> takeBody(Reader& reader)
{
  Span<const uint8_t> body = reader.bytes();
  return std::vector<uint8_t>(body.begin(), body.end());
}

// The requests a child may send its host in one turn.
constexpr uint32_t kRequestsATurn = 64;
#endif

// The bodies of as many answers as a child may have out at once and more
// besides, each as large as one may be.
uint64_t answersBytes(uint32_t more)
{
#ifdef WITH_RIVE_SCRIPTNET
  scriptnet::NetLimits limits = scriptnet::limits();
  return (uint64_t(limits.maxInFlightPerOwner) + more) *
         limits.maxResponseBodyBytes;
#else
  (void)more;
  return 0;
#endif
}

// The most a child's message of a kind may say it holds.
uint64_t mostBytes(Kind kind)
{
  if (kind == Kind::frame || kind == Kind::ack)
  {
    return mostAnswerBytes;
  }
#ifdef WITH_RIVE_SCRIPTNET
  if (kind == Kind::fetch)
  {
    return uint64_t(kMessageBytes) + scriptnet::limits().maxRequestBodyBytes;
  }
#endif
  return kMessageBytes;
}

// Whether a child's schema is one LaneSchema::of makes: its host builds a
// view model from each kind and looks each enumeration up.
bool sound(const LaneSchema& schema)
{
  for (const LaneSchema::ViewModel& viewModel : schema.viewModels)
  {
    for (const LaneSchema::Property& property : viewModel.properties)
    {
      if (property.kind > LaneSchema::Kind::viewModel ||
          (property.kind == LaneSchema::Kind::enumeration &&
           property.reference >= schema.enums.size()))
      {
        return false;
      }
    }
  }
  return true;
}
} // namespace

bool ProcessScene::makeRoom(Inbox& inbox, size_t most)
{
  if (inbox.capacity - inbox.size >= kReadBytes)
  {
    return true;
  }
  size_t capacity = std::min(
      std::max(inbox.capacity * 2, inbox.size + kReadBytes),
      most);
  return capacity >= inbox.size + kReadBytes && fit(inbox, capacity);
}

#ifdef TESTING
void ProcessScene::testingAnswerBytes(uint32_t bytes)
{
  mostAnswerBytes = bytes != 0 ? bytes : kAnswerBytes;
}
#endif

void ProcessScene::giveBack(Inbox& inbox, size_t spare)
{
  if (inbox.size == 0 && inbox.capacity > spare)
  {
    inbox = Inbox();
  }
}

#ifdef __ANDROID__
using CompiledModules = std::function<std::vector<ProcessScene::CompiledModule>(
    Span<const uint8_t>)>;

static CompiledModules& compiledModules()
{
  static CompiledModules compiled;
  return compiled;
}

void ProcessScene::setCompiledModules(CompiledModules compiled)
{
  compiledModules() = std::move(compiled);
}
#endif

std::unique_ptr<ProcessScene> ProcessScene::start(
    DeferredFactory& host,
    std::vector<uint8_t>& bytes,
    const Options& options)
{
  std::vector<uint8_t> head;
  Writer load(head, Kind::load);
  load.pod(capsOf(host));
  load.pod(targetOf(host));
  load.pod(options.displayScale);
  load.pod(static_cast<uint8_t>(options.requireSignedScripts));
  load.pod(static_cast<uint8_t>(host.decodesLaneImages()));
  load.text(options.note);
#ifdef WITH_RIVE_SCRIPTNET
  // What its own policy starts from. This process checks each request again.
  putLimits(load, scriptnet::limits());
#endif
#ifdef __ANDROID__
  std::vector<CompiledModule> compiled;
  if (compiledModules())
  {
    compiled = compiledModules()(bytes);
  }
  load.pod(static_cast<uint32_t>(compiled.size()));
  for (const CompiledModule& module : compiled)
  {
    load.pod(module.moduleKey);
    load.pod(static_cast<uint8_t>(module.hardwareBounds));
    load.bytes(module.artifact.data(), module.artifact.size());
  }
#endif
  load.pod(static_cast<uint32_t>(bytes.size()));
  load.finish(bytes.size());
  std::unique_ptr<SceneChild> child = SceneChild::start(
      std::move(head),
      bytes,
      options.childArguments);
  if (child == nullptr)
  {
    return nullptr;
  }
  return std::unique_ptr<ProcessScene>(
      new ProcessScene(host, options, std::move(child)));
}

ProcessScene::ProcessScene(
    DeferredFactory& host,
    const Options& options,
    std::unique_ptr<SceneChild> child)
    : SplicedScene(host, options)
    , m_child(std::move(child))
    , m_owedSince(Clock::now())
{}

ProcessScene::~ProcessScene()
{
  stop();
  m_stream.release();
}

#ifdef WITH_RIVE_SCRIPTNET
// Tells the scene how a request of its child's came out.
class ProcessScene::Fetch : public scriptnet::FetchListener
{
public:
  Fetch(ProcessScene& scene, scriptnet::RequestId id) : m_scene(scene), m_id(id)
  {}
  void onResponse(scriptnet::HttpResponse&& response) override
  {
    m_scene.fetched(m_id, &response, nullptr);
  }
  void onError(const scriptnet::NetError& error) override
  {
    m_scene.fetched(m_id, nullptr, &error);
  }

private:
  // Outlived by it: the scene cancels what it asked for before it goes.
  ProcessScene& m_scene;
  scriptnet::RequestId m_id;
};

void ProcessScene::fetched(
    scriptnet::RequestId id,
    const scriptnet::HttpResponse* response,
    const scriptnet::NetError* error)
{
  m_fetches.erase(id);
  if (m_broke)
  {
    return;
  }
  // A child that leaves unread as many answers as it may ask for at once
  // hears so in place of the next.
  if (response != nullptr && m_queued + m_outbox.size() > answersBytes(0))
  {
    scriptnet::NetError unread{
        scriptnet::NetErrorCode::RateLimited,
        "the file left its answers unread"};
    fetched(id, nullptr, &unread);
    return;
  }
  Writer message = say(Kind::fetched);
  message.pod(id);
  message.pod(static_cast<uint8_t>(response != nullptr));
  if (response != nullptr)
  {
    message.pod(response->status);
    message.text(response->statusText);
    message.text(response->url);
    putHeaders(message, response->headers);
    message.bytes(response->body.data(), response->body.size());
  }
  else
  {
    message.pod(error->code);
    message.text(error->message);
  }
  message.finish();
  heedQueued();
}

void ProcessScene::cancelFetches()
{
  // An owner that has asked keeps a record in scriptnet until this, with or
  // without a request still out.
  if (m_fetchOwner != 0)
  {
    scriptnet::cancelAllForOwner(m_fetchOwner);
    m_fetchOwner = 0;
    m_fetches.clear();
  }
}
#endif

int ProcessScene::childProcess() const
{
  return m_child != nullptr ? m_child->id() : -1;
}

void ProcessScene::stop()
{
#ifdef WITH_RIVE_SCRIPTNET
  cancelFetches();
#endif
  m_child = nullptr;
  dropOutgoing();
  // Nothing a stopped scene was sent is taken.
  m_incoming = Inbox();
  if (m_state == State::loading || m_state == State::ready)
  {
    m_state = State::stopped;
  }
}

void ProcessScene::send(std::vector<uint8_t>&& messages)
{
  if (m_child == nullptr)
  {
    return;
  }
  // The turn this is is the first it owes.
  if (m_answered + 1 == m_turn)
  {
    m_owedSince = Clock::now();
  }
  m_queued += messages.size();
  m_outgoing.push_back(std::move(messages));
  flushOutgoing();
  heedQueued();
}

void ProcessScene::dropOutgoing()
{
  m_outgoing.clear();
  m_sent = 0;
  m_queued = 0;
}

// Answers stop one body past their allowance, short of this, so a child
// past it has left its turns unread and is not coming back for them.
void ProcessScene::heedQueued()
{
  uint64_t queued = m_queued + m_outbox.size();
  // The first alone most times: the second copies the limits under a lock.
  if (queued > kQueuedBytes && queued > kQueuedBytes + answersBytes(1))
  {
    broke(Broke::unread);
  }
}

void ProcessScene::broke(Broke why)
{
#ifdef WITH_RIVE_TOOLS
  static const char* const kWhy[] = {
      "sent a message that does not hold what it says",
      "sent a message larger than its kind may be",
      "sent a message only its host sends",
      "answered a turn it was never sent",
      "answered out of order",
      "sent an answer whose instances or changes are out of order",
      "reused the id of a request still out",
      "said it loaded what no file holds",
      "sent more than its host may hold",
      "left too much unread",
  };
  static_assert(
      sizeof(kWhy) / sizeof(kWhy[0]) == static_cast<size_t>(Broke::unread) + 1,
      "a reason for each");
  if (!m_broke)
  {
    m_logged.push_back(
        {true,
         std::string("lane ended: its process ") +
             kWhy[static_cast<size_t>(why)]});
  }
#else
  (void)why;
#endif
  m_broke = true;
}

// Never waits: a child inside a long frame reads nothing, and what it has
// yet to take is kept here.
void ProcessScene::flushOutgoing()
{
  while (m_child->started() && !m_outgoing.empty())
  {
    const std::vector<uint8_t>& message = m_outgoing.front();
    ptrdiff_t wrote = m_child->write(
        message.data() + m_sent,
        message.size() - m_sent);
    if (wrote < 0)
    {
      // The child is gone, which the next read says.
      dropOutgoing();
      return;
    }
    if (wrote == 0)
    {
      return;
    }
    // One a full socket held back moves on as the child reads: it is taking
    // its turn in, not stuck on it.
    if (m_sent != 0)
    {
      m_owedSince = Clock::now();
    }
    m_sent += wrote;
    m_queued -= wrote;
    if (m_sent == message.size())
    {
      m_outgoing.pop_front();
      m_sent = 0;
    }
  }
}

std::chrono::microseconds ProcessScene::owedFor() const
{
  bool owes = m_child != nullptr && m_state == State::ready &&
              m_answered < m_turn;
  return owes ? std::chrono::duration_cast<std::chrono::microseconds>(
                    Clock::now() - m_owedSince)
              : std::chrono::microseconds(0);
}

// A frame's changes must come before the host frame's draws of it, so only
// some calls take frames: any other takes what draws nothing.
void ProcessScene::pump(bool frames)
{
  // Asked from the host's log: the pump telling it has taken all there is.
  if (m_telling)
  {
    return;
  }
  ptrdiff_t got = -1;
  if (m_child != nullptr)
  {
    flushOutgoing();
    bool read = false;
    size_t before = m_incoming.size;
    while (
        m_incoming.size - before < kPumpBytes &&
        (got = receiveInto(*m_child, m_incoming, inboxBytes() + kReadBytes)) >
            0)
    {
      read = true;
    }
    if (got == kNoRoom)
    {
      broke(Broke::held);
    }
    if (const uint8_t* message = read ? partial(m_incoming) : nullptr)
    {
      auto kind = Reader(message).pod<Kind>();
      if (scene_wire::sizeOf(message) > mostBytes(kind))
      {
        broke(Broke::size);
      }
      // A child part way through an answer is not stuck, however long its
      // host took to read. One that only logs or asks for the network may be.
      else if (kind == Kind::frame || kind == Kind::ack)
      {
        m_owedSince = Clock::now();
      }
    }
  }
  takeMessages(m_incoming, [this, frames](const uint8_t* at) {
    // Asked of each frame: the one before it may now hold the host's.
    if (Reader(at).pod<Kind>() == Kind::frame && !(frames && mayTake()))
    {
      return false;
    }
    receive(at);
    return true;
  });
  tellSizes();
  // Behind a frame that waits to be taken, a frame is one the child no
  // longer owes and all else is taken now, up to a stop: no frame orders it.
  uint64_t last = 0;
  uint64_t kept = 0;
  bool stopped = false;
  dropMessages(m_incoming, [this, &last, &kept, &stopped](const uint8_t* at) {
    Reader reader(at);
    auto kind = reader.pod<Kind>();
    if (kind == Kind::frame || kind == Kind::ack)
    {
      // Rising here, so no more are kept than turns were sent.
      auto turn = reader.pod<uint64_t>();
      if (turn <= last ||
          (kind == Kind::frame ? !frameInOrder(turn) : turn <= m_heard))
      {
        broke(Broke::order);
      }
      last = turn;
      stopped = stopped || reader.pod<uint8_t>() != 0;
      if (kind == Kind::frame || stopped)
      {
        kept = kind == Kind::frame ? turn : kept;
        answered(turn);
        return false;
      }
      m_passed = std::max(m_passed, kept);
    }
    receive(at);
    return true;
  });
  giveBack(m_incoming, kSpareBytes);
  if (got == 0 || m_broke)
  {
    // It ended, was killed or is to be: what it last drew stays.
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
  if (m_state != State::loading && m_state != State::ready)
  {
    stop();
  }
  tellLogged();
}

bool ProcessScene::frameInOrder(uint64_t turn) const
{
  return turn > m_takenFrame && (turn > m_heard || turn <= m_passed);
}

void ProcessScene::receive(const uint8_t* at)
{
  if (m_broke)
  {
    return;
  }
  // Read to its end before any of it is acted on.
  Reader reader(at);
  auto kind = reader.pod<Kind>();
  if (reader.failed() || scene_wire::sizeOf(at) > mostBytes(kind))
  {
    broke(reader.failed() ? Broke::read : Broke::size);
    return;
  }
  switch (kind)
  {
    case Kind::loaded:
    {
      auto state = reader.pod<State>();
      auto importResult = reader.pod<ImportResult>();
      // Each count is held to the least its items take in the message.
      std::vector<Artboard> artboards(
          reader.count(sizeof(uint32_t) + sizeof(Vec2D) + sizeof(int32_t)));
      for (Artboard& artboard : artboards)
      {
        artboard.name = reader.text();
        artboard.size = reader.pod<Vec2D>();
        artboard.viewModel = reader.pod<int32_t>();
      }
      LaneSchema schema;
      schema.viewModels.resize(reader.count(2 * sizeof(uint32_t)));
      for (LaneSchema::ViewModel& viewModel : schema.viewModels)
      {
        viewModel.name = reader.text();
        viewModel.properties.resize(
            reader.count(3 * sizeof(uint32_t) + sizeof(LaneSchema::Kind)));
        for (LaneSchema::Property& property : viewModel.properties)
        {
          property.name = reader.text();
          property.kind = reader.pod<LaneSchema::Kind>();
          property.id = reader.pod<uint32_t>();
          property.reference = reader.pod<uint32_t>();
        }
      }
      schema.enums.resize(reader.count(sizeof(uint32_t)));
      for (std::vector<std::string>& keys : schema.enums)
      {
        keys.resize(reader.count(sizeof(uint32_t)));
        for (std::string& key : keys)
        {
          key = reader.text();
        }
      }
      if (!reader.whole())
      {
        break;
      }
      // What a child may say came of its file, and no more.
      if (state == State::loading || state > State::failed ||
          importResult < ImportResult::success ||
          importResult > ImportResult::malformed || !sound(schema))
      {
        broke(Broke::schema);
        break;
      }
#ifdef WITH_RIVE_SCRIPTNET
      if (m_state == State::loading)
      {
        m_requests = 0;
      }
#endif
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
      answer.holdsPasses = reader.pod<uint8_t>() != 0;
      answer.micros = reader.pod<uint32_t>();
      answer.xr = reader.pod<SceneFrame::XR>();
      // Small, and copied so they are aligned; the streams are read where
      // they lie.
      std::vector<SceneFrame::Instance> instances;
      Span<const uint8_t> listed = reader.bytes();
      // Each instance its host opened once and each of its slots once, in
      // order, as this code says them: no answer holds its host for more.
      uint64_t last = 0;
      for (size_t next = 0;
           next + sizeof(SceneFrame::Instance) <= listed.size();
           next += sizeof(SceneFrame::Instance))
      {
        SceneFrame::Instance instance;
        memcpy(&instance, listed.data() + next, sizeof(instance));
        if (instance.id <= last || !opened(instance.id))
        {
          broke(Broke::listed);
          break;
        }
        last = instance.id;
        instances.push_back(instance);
      }
      std::vector<SceneFrame::Change> changes;
      last = 0;
      for (uint32_t left = reader.count(3 * sizeof(uint32_t) + sizeof(double));
           left > 0 && !m_broke;
           left--)
      {
        SceneFrame::Change change;
        change.instance = reader.pod<uint32_t>();
        change.change.slot = reader.pod<uint32_t>();
        change.change.number = reader.pod<double>();
        change.change.text = reader.text();
        // One cut short reads as nothing, which is no place to be out of.
        if (reader.failed())
        {
          break;
        }
        uint64_t place = uint64_t(change.instance) << 32 | change.change.slot;
        if (place <= last)
        {
          broke(Broke::listed);
        }
        else if (mirrors(change.instance, change.change.slot))
        {
          changes.push_back(std::move(change));
        }
        last = place;
      }
      SplicedFrame::View frame;
      std::vector<SplicedFrame::Canvas> images;
      std::vector<uint64_t> retired;
      std::vector<uint32_t> groups;
      if (answer.drew)
      {
        reader.list(images, kMessageBytes);
        reader.list(retired, kMessageBytes);
        frame.canvasStarts = reader.bytes();
        reader.list(groups, kMessageBytes);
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
      if (m_broke || !reader.whole())
      {
        break;
      }
      // One answer a turn, as this code gives.
      if (answer.drew ? !frameInOrder(answer.turn) : answer.turn <= m_heard)
      {
        broke(Broke::order);
      }
      answered(answer.turn);
      if (m_broke)
      {
        break;
      }
      take(
          answer,
          Span<const SceneFrame::Instance>(instances.data(), instances.size()),
          changes,
          frame);
      break;
    }
    case Kind::log:
    {
      bool error = reader.pod<uint8_t>() != 0;
      std::string line = reader.text();
      if (reader.whole())
      {
        m_logged.push_back({error, std::move(line)});
      }
      break;
    }
#ifdef WITH_RIVE_SCRIPTNET
    case Kind::fetch:
    {
      auto id = reader.pod<scriptnet::RequestId>();
      scriptnet::HttpRequest request;
      request.url = reader.text();
      request.method = reader.text();
      request.headers = takeHeaders(reader);
      request.body = takeBody(reader);
      request.timeoutMs = reader.pod<uint32_t>();
      if (!reader.whole() || m_child == nullptr)
      {
        break;
      }
      // Its own ids never repeat while one is out.
      if (m_fetches.count(id) != 0)
      {
        broke(Broke::request);
        break;
      }
      const char* refusal = nullptr;
      scriptnet::NetErrorCode code = scriptnet::NetErrorCode::Disabled;
      // Its own checks refuse both: here the first would carry this host's
      // token, and the second is a child that does not count.
      if (request.url.compare(
              0,
              scriptnet::kCloudScheme.size(),
              scriptnet::kCloudScheme) == 0)
      {
        refusal = "rive-cloud is not asked of a host";
      }
      else if (++m_requests > kRequestsATurn)
      {
        code = scriptnet::NetErrorCode::RateLimited;
        refusal = "too much asked of the host at once";
      }
      if (refusal != nullptr)
      {
        scriptnet::NetError refused{code, refusal};
        fetched(id, nullptr, &refused);
        break;
      }
      if (m_fetchOwner == 0)
      {
        m_fetchOwner = WorkPool::nextOwnerId();
      }
      scriptnet::RequestId ours = scriptnet::fetch(
          m_fetchOwner,
          std::move(request),
          make_rcp<Fetch>(*this, id));
      m_fetches[id] = ours;
      break;
    }
    case Kind::unfetch:
    {
      auto found = m_fetches.find(reader.pod<scriptnet::RequestId>());
      if (reader.whole() && found != m_fetches.end())
      {
        scriptnet::RequestId ours = found->second;
        m_fetches.erase(found);
        scriptnet::cancel(ours);
      }
      break;
    }
#endif
    default:
      // No kind of a child's: its host's, or none at all.
      broke(Broke::kind);
      break;
  }
  // No message of this code's holds more or less than it reads.
  if (!reader.whole())
  {
    broke(Broke::read);
  }
}

void ProcessScene::answered(uint64_t turn)
{
  // A turn its host has yet to send is no answer.
  if (turn > m_turn)
  {
    broke(Broke::turn);
    return;
  }
  if (turn > m_answered)
  {
    m_answered = turn;
    // It goes straight on to the turns sent since.
    m_owedSince = Clock::now();
#ifdef WITH_RIVE_SCRIPTNET
    m_requests = 0;
#endif
  }
}

bool ProcessScene::awaitChild(Clock::time_point deadline)
{
  auto left = std::chrono::duration_cast<std::chrono::microseconds>(
      deadline - Clock::now());
  if (left.count() <= 0 || m_child == nullptr)
  {
    return false;
  }
  // With more to send, the child may be waiting on that: look again soon.
  constexpr std::chrono::microseconds kSendSlice(250);
  m_child->awaitReadable(
      m_outgoing.empty() ? left : std::min(left, kSendSlice));
  return true;
}

void ProcessScene::await(std::chrono::microseconds patience)
{
  auto deadline = Clock::now() + patience;
  // Only while a frame may be taken: one held back is not on its way.
  while (mayTake() && m_takenFrame < m_frameTurn && awaitChild(deadline))
  {
    pump(true);
  }
}

void ProcessScene::awaitTurn(std::chrono::microseconds patience)
{
  auto deadline = Clock::now() + patience;
  pump(false);
  while (m_answered < m_turn && awaitChild(deadline))
  {
    pump(false);
  }
}

#ifdef WITH_RIVE_SCRIPTNET
// A child's network: its host's, asked over the link.
class SceneChildRun::HostNet : public scriptnet::Provider
{
public:
  explicit HostNet(SceneChildRun& run) : m_run(run) {}
  void start(scriptnet::RequestId id, const scriptnet::HttpRequest& request)
      override
  {
    // A file that asks for more in a turn hears so here, and its host hears
    // of no more until the next.
    scriptnet::NetLimits limits = scriptnet::limits();
    m_bytes += request.body.size();
    if (++m_requests > kRequestsATurn ||
        m_bytes >
            uint64_t(limits.maxInFlightPerOwner) * limits.maxRequestBodyBytes)
    {
      scriptnet::fail(
          id,
          {scriptnet::NetErrorCode::RateLimited,
           "too much asked of the host at once"});
      return;
    }
    m_sent.insert(id);
    std::vector<uint8_t> out;
    Writer message(out, Kind::fetch);
    message.pod(id);
    message.text(request.url);
    message.text(request.method);
    putHeaders(message, request.headers);
    message.bytes(request.body.data(), request.body.size());
    message.pod(request.timeoutMs);
    message.finish();
    tell(out);
  }
  void abort(scriptnet::RequestId id) override
  {
    if (m_sent.erase(id) == 0)
    {
      return;
    }
    std::vector<uint8_t> out;
    Writer message(out, Kind::unfetch);
    message.pod(id);
    message.finish();
    tell(out);
  }
  // The host said how a request came out.
  void heard(scriptnet::RequestId id) { m_sent.erase(id); }
  // Its host ticked: what was asked before counts no more.
  void turned()
  {
    m_requests = 0;
    m_bytes = 0;
  }

private:
  void tell(const std::vector<uint8_t>& out)
  {
    SceneLink::Bytes whole{out.data(), out.size()};
    m_run.send(&whole, 1);
  }
  SceneChildRun& m_run;
  // Unlocked: only the child's main thread fetches, polls and ends its
  // scripts. The requests its host has and has not answered.
  std::unordered_set<scriptnet::RequestId> m_sent;
  uint32_t m_requests = 0;
  uint64_t m_bytes = 0;
};
#endif

SceneChildRun::SceneChildRun(SceneLink& host, ArtboardLaneOptions options)
    : m_host(host)
    , m_options(std::move(options))
{
#ifdef WITH_RIVE_SCRIPTNET
  m_net = make_rcp<HostNet>(*this);
  scriptnet::setProvider(m_net);
#endif
}

SceneChildRun::~SceneChildRun()
{
#ifdef WITH_RIVE_SCRIPTNET
  scriptnet::setProvider(nullptr);
#endif
}

void SceneChildRun::end(int code)
{
  m_over = true;
  m_code = code;
}

bool SceneChildRun::step()
{
  if (m_over)
  {
    return false;
  }
  // Everything sent while the last turn ran makes one turn.
  ptrdiff_t got;
  while ((got = receiveInto(m_host, m_incoming, SIZE_MAX)) > 0)
  {
  }
  if (got == kNoRoom)
  {
    end(1);
    return false;
  }
  if (m_body == nullptr)
  {
    load();
  }
  // One turn a step: a child that steps from an event loop has to get back
  // to it, and what came meanwhile wakes the next step.
  bool turned = !m_over && m_body != nullptr && answered();
  if (!m_over && !turned && got == 0)
  {
    // Its host is gone: before the file loaded that is a failure.
    end(m_body == nullptr ? 1 : 0);
  }
  return !m_over;
}

// Imports the file once its host has sent all of it, and says what came of
// that.
void SceneChildRun::load()
{
  ore::ReplayCaps caps;
  SceneBody::Target target{0, 0};
  bool sizesFollow = false;
  std::vector<uint8_t> file;
  bool sent = false;
  takeMessages(m_incoming, [&](const uint8_t* at) {
    Reader reader(at);
    if (sent || reader.pod<Kind>() != Kind::load)
    {
      return false;
    }
    caps = reader.pod<ore::ReplayCaps>();
    target = reader.pod<SceneBody::Target>();
    m_options.displayScale = reader.pod<float>();
    m_options.requireSignedScripts = reader.pod<uint8_t>() != 0;
    sizesFollow = reader.pod<uint8_t>() != 0;
    m_options.note = reader.text();
#ifdef WITH_RIVE_SCRIPTNET
    scriptnet::setLimits(takeLimits(reader));
#endif
#ifdef __ANDROID__
    for (uint32_t left = reader.count(13); left > 0; left--)
    {
      [[maybe_unused]] auto moduleKey = reader.pod<uint64_t>();
      [[maybe_unused]] bool hardwareBounds = reader.pod<uint8_t>() != 0;
      [[maybe_unused]] Span<const uint8_t> artifact = reader.bytes();
#ifdef WITH_RIVE_SCRIPTING_WASM
      if (auto* engine = wasmProvider().resolve())
      {
        engine->provideAotArtifact(
            moduleKey,
            hardwareBounds,
            std::vector<uint8_t>(artifact.begin(), artifact.end()));
      }
#endif
    }
#endif
    Span<const uint8_t> bytes = reader.bytes();
    file.assign(bytes.begin(), bytes.end());
    sent = true;
    // Its host is this code: one that says less than it sent is not it.
    if (reader.failed())
    {
      end(1);
    }
    return true;
  });
  if (!sent || m_over)
  {
    return;
  }
  // Its host ends it by killing it, so nothing bounds its calls.
  m_body = std::make_unique<SceneBody>(
      file,
      m_options,
      std::make_shared<ScriptCallControl>(),
      caps,
      target,
      sizesFollow,
      [this](bool error, const std::string& text) { log(error, text); });
  file = std::vector<uint8_t>();
  fit(m_incoming, m_incoming.size);
  std::vector<uint8_t> answer;
  {
    Writer message(answer, Kind::loaded);
    message.pod(m_body->state());
    message.pod(m_body->importResult());
    std::vector<ArtboardLane::Artboard> artboards = m_body->artboards();
    message.pod(static_cast<uint32_t>(artboards.size()));
    for (const ArtboardLane::Artboard& artboard : artboards)
    {
      message.text(artboard.name);
      message.pod(artboard.size);
      message.pod(artboard.viewModel);
    }
    const LaneSchema& schema = m_body->schema();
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
  SceneLink::Bytes whole{answer.data(), answer.size()};
  if (!send(&whole, 1) || m_body->state() != ArtboardLane::State::ready)
  {
    end(1);
  }
}

// Answers the whole turns the inbox holds as one. False when it holds none,
// and once the host is gone.
bool SceneChildRun::answered()
{
  // Whole turns only: what follows the last tick here is the next one's,
  // and would be answered under a turn it is not part of.
  const uint8_t* tick = nullptr;
  scene_wire::takeMessages(
      m_incoming.bytes.get(),
      m_incoming.size,
      [&](const uint8_t* at) {
        if (Reader(at).pod<Kind>() == Kind::tick)
        {
          tick = at;
        }
        return true;
      });
  if (tick == nullptr)
  {
    return false;
  }
#ifdef WITH_RIVE_SCRIPTNET
  // Before its inputs are taken: what they ask counts with its advance.
  m_net->turned();
#endif
  // Whether the turn brought a request's outcome, whose body may be large.
  bool heard = false;
  takeMessages(m_incoming, [&](const uint8_t* at) {
    if (at > tick)
    {
      return false;
    }
#ifdef WITH_RIVE_SCRIPTNET
    if (Reader(at).pod<Kind>() == Kind::fetched)
    {
      fetched(at);
      heard = true;
      return true;
    }
#endif
    // Its host is this code: one that says less than it sent is not it.
    if (!m_body->take(at))
    {
      end(1);
    }
    return true;
  });
  if (m_over)
  {
    return false;
  }
  if (heard)
  {
    fit(m_incoming, m_incoming.size);
  }
  SceneFrame frame = m_body->answer();
  if (!write(frame))
  {
    end(0);
    return false;
  }
  if (!frame.stopped)
  {
    m_body->collect();
  }
  return true;
}

// Whole and alone: a script logs from any of its threads.
bool SceneChildRun::send(const SceneLink::Bytes* parts, size_t count)
{
  std::lock_guard<std::mutex> lock(m_sending);
  return m_host.writeAll(parts, count);
}

// At once, so what a script logged before a call it never left is seen.
void SceneChildRun::log(bool error, const std::string& text)
{
  std::vector<uint8_t> line;
  Writer message(line, Kind::log);
  message.pod(static_cast<uint8_t>(error));
  if (text.size() <= kLineBytes)
  {
    message.text(text);
  }
  else
  {
    // Its host ends a child for a longer line. Cut between two characters.
    size_t kept = kLineBytes;
    while (kept > 0 && (text[kept] & 0xc0) == 0x80)
    {
      kept--;
    }
    message.text(text.substr(0, kept) + "... (cut)");
  }
  message.finish();
  SceneLink::Bytes whole{line.data(), line.size()};
  send(&whole, 1);
}
#ifdef WITH_RIVE_SCRIPTNET
// The host's outcome for a request, which the file's script hears with its
// next frame.
void SceneChildRun::fetched(const uint8_t* at)
{
  Reader reader(at);
  reader.pod<Kind>();
  auto id = reader.pod<scriptnet::RequestId>();
  m_net->heard(id);
  if (reader.pod<uint8_t>() != 0)
  {
    scriptnet::HttpResponse response;
    response.status = reader.pod<uint16_t>();
    response.statusText = reader.text();
    response.url = reader.text();
    response.headers = takeHeaders(reader);
    response.body = takeBody(reader);
    if (!reader.failed())
    {
      scriptnet::complete(id, std::move(response));
      return;
    }
  }
  scriptnet::NetError error;
  error.code = reader.pod<scriptnet::NetErrorCode>();
  error.message = reader.text();
  if (reader.failed())
  {
    end(1);
    return;
  }
  scriptnet::fail(id, std::move(error));
}
#endif

void SceneChildRun::holdBack(
    std::vector<uint64_t>& retired,
    std::vector<uint64_t>& held,
    size_t most)
{
  held.insert(held.end(), retired.begin(), retired.end());
  auto kept = held.begin() + std::min(held.size(), most);
  retired.assign(held.begin(), kept);
  held.erase(held.begin(), kept);
}

bool SceneChildRun::write(SceneFrame& frame)
{
  m_head.clear();
  Writer message(m_head, frame.drew ? Kind::frame : Kind::ack);
  message.pod(frame.turn);
  message.pod(static_cast<uint8_t>(frame.stopped));
  message.pod(static_cast<uint8_t>(frame.holdsPasses));
  message.pod(frame.micros);
  message.pod(frame.xr);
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
    SceneLink::Bytes ack{m_head.data(), m_head.size()};
    return send(&ack, 1);
  }
  SplicedFrame& spliced = frame.frame;
  message.list(spliced.images);
  // They gather while nothing is drawn, past what its host takes in one.
  holdBack(spliced.retired, m_retiring, kMessageBytes / sizeof(uint64_t));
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
  SceneLink::Bytes parts[] = {
      {m_head.data(), m_head.size()},
      {spliced.commands.data(), spliced.commands.size()},
      {spliced.blobs.data(), spliced.blobs.size()},
      {spliced.oreCommands.data(), spliced.oreCommands.size()},
      {spliced.oreBlobs.data(), spliced.oreBlobs.size()},
  };
  return send(parts, 5);
}

int runSceneChild(SceneLink& host, ArtboardLaneOptions options)
{
  SceneChildRun run(host, std::move(options));
  while (run.step())
  {
    // Until its host says more or is gone.
    host.awaitReadable(std::chrono::hours(1));
  }
  return run.code();
}
} // namespace rive::cmd
#endif
