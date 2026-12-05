/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/cmd/process_scene.hpp"

#ifdef RIVE_PROCESS_SCENE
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
  load.pod(static_cast<uint32_t>(bytes.size()));
  load.finish(bytes.size());
  std::unique_ptr<SceneChild> child = SceneChild::start(std::move(head), bytes);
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

int ProcessScene::childProcess() const
{
  return m_child != nullptr ? m_child->id() : -1;
}

void ProcessScene::stop()
{
  m_child = nullptr;
  m_outgoing.clear();
  m_sent = 0;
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
  ptrdiff_t got = -1;
  if (m_child != nullptr)
  {
    flushOutgoing();
    while ((got = receiveInto(*m_child, m_incoming)) > 0)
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
  if (m_state != State::loading && m_state != State::ready)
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

bool ProcessScene::awaitChild(Clock::time_point deadline)
{
  auto left = std::chrono::duration_cast<std::chrono::microseconds>(
      deadline - Clock::now());
  if (left.count() <= 0 || m_child == nullptr)
  {
    return false;
  }
  m_child->awaitReadable(left);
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

SceneChildRun::SceneChildRun(SceneLink& host) : m_host(host) {}
SceneChildRun::~SceneChildRun() = default;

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
      target);
  file = std::vector<uint8_t>();
  // The file left the inbox as large as itself.
  Inbox after;
  after.size = after.capacity = m_incoming.size;
  after.bytes.reset(new uint8_t[after.size]);
  memcpy(after.bytes.get(), m_incoming.bytes.get(), after.size);
  m_incoming = std::move(after);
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
  if (!m_host.writeAll(&whole, 1) ||
      m_body->state() != ArtboardLane::State::ready)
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
  takeMessages(m_incoming, [&](const uint8_t* at) {
    if (at > tick)
    {
      return false;
    }
    m_body->take(at);
    return true;
  });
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
    return m_host.writeAll(&ack, 1);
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
  return m_host.writeAll(parts, 5);
}

int runSceneChild(SceneLink& host)
{
  SceneChildRun run(host);
  while (run.step())
  {
    // Until its host says more or is gone.
    host.awaitReadable(std::chrono::hours(1));
  }
  return run.code();
}
} // namespace rive::cmd
#endif
