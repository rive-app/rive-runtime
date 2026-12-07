/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/cmd/process_scene.hpp"

#ifdef RIVE_PROCESS_SCENE
#ifdef WITH_RIVE_SCRIPTNET
#include "rive/async/work_pool.hpp"
#include <unordered_set>
#endif
#include <algorithm>
#include <cstring>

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

using Inbox = ProcessScene::Inbox;

// Appends what the link holds to the inbox: how much, 0 once the other end
// is gone and -1 when there is nothing yet.
ptrdiff_t receiveInto(SceneLink& link, Inbox& inbox)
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
    uint32_t length;
    memcpy(&length, data + at, sizeof(length));
    if (inbox.size - at - sizeof(length) < length)
    {
      break;
    }
    size_t whole = sizeof(length) + length;
    if (!drop(data + at + sizeof(length)))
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

// Whether the inbox ends part way through one of a child's answers.
bool endsInAnswer(const Inbox& inbox)
{
  size_t whole = scene_wire::takeMessages(
      inbox.bytes.get(),
      inbox.size,
      [](const uint8_t*) { return true; });
  if (inbox.size - whole <= sizeof(uint32_t))
  {
    return false;
  }
  auto kind = static_cast<Kind>(inbox.bytes[whole + sizeof(uint32_t)]);
  return kind == Kind::frame || kind == Kind::ack;
}

// A file or a large body leaves the inbox as large as itself.
void fit(Inbox& inbox)
{
  Inbox fitted;
  fitted.size = fitted.capacity = inbox.size;
  fitted.bytes.reset(new uint8_t[fitted.size]);
  memcpy(fitted.bytes.get(), inbox.bytes.get(), fitted.size);
  inbox = std::move(fitted);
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
  limits.allowedHosts.resize(reader.pod<uint32_t>());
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
  scriptnet::HttpHeaders headers(reader.pod<uint32_t>());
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
#endif
} // namespace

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
  load.pod(static_cast<uint8_t>(host.decodesLaneImages()));
  load.text(options.note);
#ifdef WITH_RIVE_SCRIPTNET
  // What its own policy starts from. This process checks each request again.
  putLimits(load, scriptnet::limits());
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
  m_outgoing.clear();
  m_sent = 0;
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
  m_outgoing.push_back(std::move(messages));
  flushOutgoing();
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
      m_outgoing.clear();
      m_sent = 0;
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
// some calls take frames: any other takes the acks before the first of them.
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
    while (m_incoming.size - before < kPumpBytes &&
           (got = receiveInto(*m_child, m_incoming)) > 0)
    {
      read = true;
    }
    // A child part way through an answer is not stuck, however long its
    // host took to read. One that only logs or asks for the network may be.
    if (read && endsInAnswer(m_incoming))
    {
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
  tellSizes();
  // Behind a frame that waits to be taken: an answer is one the child no
  // longer owes, and a request or a line is taken now, since no frame orders
  // it and lines kept would only grow.
  dropMessages(m_incoming, [this](const uint8_t* at) {
    Reader reader(at);
    auto kind = reader.pod<Kind>();
    if (kind == Kind::frame || kind == Kind::ack)
    {
      answered(reader.pod<uint64_t>());
      return false;
    }
    if (kind != Kind::fetch && kind != Kind::unfetch && kind != Kind::log)
    {
      return false;
    }
    receive(at);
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
  if (m_state != State::loading && m_state != State::ready)
  {
    stop();
  }
  tellLogged();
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
    case Kind::log:
    {
      bool error = reader.pod<uint8_t>() != 0;
      m_logged.push_back({error, reader.text()});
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
      if (m_child == nullptr)
      {
        break;
      }
      // Its own check refuses these: here one would carry this host's token.
      if (request.url.compare(
              0,
              scriptnet::kCloudScheme.size(),
              scriptnet::kCloudScheme) == 0)
      {
        scriptnet::NetError refused{
            scriptnet::NetErrorCode::Disabled,
            "rive-cloud is not asked of a host"};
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
      if (found != m_fetches.end())
      {
        scriptnet::RequestId ours = found->second;
        m_fetches.erase(found);
        scriptnet::cancel(ours);
      }
      break;
    }
#endif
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
    // What may go to its host between two ticks. A file that asks for more
    // hears so here, and its host hears of no more until the next.
    constexpr uint32_t kRequestsATurn = 64;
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
  while ((got = receiveInto(m_host, m_incoming)) > 0)
  {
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
    sizesFollow = reader.pod<uint8_t>() != 0;
    m_options.note = reader.text();
#ifdef WITH_RIVE_SCRIPTNET
    scriptnet::setLimits(takeLimits(reader));
#endif
    Span<const uint8_t> bytes = reader.bytes();
    file.assign(bytes.begin(), bytes.end());
    sent = true;
    return true;
  });
  if (!sent)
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
  fit(m_incoming);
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
        if (static_cast<Kind>(*at) == Kind::tick)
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
    if (static_cast<Kind>(*at) == Kind::fetched)
    {
      fetched(at);
      heard = true;
      return true;
    }
#endif
    m_body->take(at);
    return true;
  });
  if (heard)
  {
    fit(m_incoming);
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
  message.text(text);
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
    scriptnet::complete(id, std::move(response));
    return;
  }
  scriptnet::NetError error;
  error.code = reader.pod<scriptnet::NetErrorCode>();
  error.message = reader.text();
  scriptnet::fail(id, std::move(error));
}
#endif

bool SceneChildRun::write(SceneFrame& frame)
{
  m_head.clear();
  Writer message(m_head, frame.drew ? Kind::frame : Kind::ack);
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
    SceneLink::Bytes ack{m_head.data(), m_head.size()};
    return send(&ack, 1);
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
