/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/cmd/process_scene.hpp"

#include "rive/animation/state_machine_instance.hpp"
#include "rive/artboard.hpp"
#include "rive/input/focus_manager.hpp"
#include "rive/scripted/decoded_file.hpp"
#include "rive/scroll_event.hpp"
#include "rive/viewmodel/viewmodel.hpp"
#include "rive/viewmodel/viewmodel_instance.hpp"
#include "rive/wasm/gamepad_wire.hpp"
#include <algorithm>
#include <cassert>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif

#ifdef RIVE_SPLICED_SCENES
namespace rive::cmd
{
using scene_wire::Kind;
using scene_wire::Reader;
using scene_wire::Want;
using scene_wire::Writer;

ArtboardLane* DeferredFactory::makeArtboardLane(
    Span<const uint8_t> bytes,
    const ArtboardLaneOptions& options)
{
  std::vector<uint8_t> file(bytes.begin(), bytes.end());
#ifdef RIVE_PROCESS_SCENE
#ifdef RIVE_THREADED_SCENE
  if (options.process)
#endif
  {
    if (auto scene = ProcessScene::start(*this, file, options))
    {
      return scene.release();
    }
  }
#endif
#ifdef RIVE_THREADED_SCENE
  if (!(options.process && options.processOnly))
  {
    return new ThreadedScene(*this, std::move(file), options);
  }
#endif
  return nullptr;
}

// ---- the scene's own side --------------------------------------------------

// The thread becomes the scene's own before anything of the file is made.
static rcp<File> importScene(
    const std::vector<uint8_t>& bytes,
    const ArtboardLaneOptions& options,
    const LaneLog& log,
    std::shared_ptr<ScriptCallControl> control,
    DeferredSession& recorder,
    const SceneBody::Target& target,
    bool sizesFollow,
    ImportResult& result)
{
  ArtboardLane::ownThread(std::move(control));
  recorder.oreContext().setTarget(target);
  recorder.commandBuffer().bindRecordingThread();
  if (sizesFollow)
  {
    recorder.awaitImageSizes();
  }
  if (options.import)
  {
    return options.import(
        bytes,
        &recorder,
        &result,
        {options.note, log, options.requireSignedScripts});
  }
  // A lane's own file sees what its lane was told of the headset, which is
  // nothing unless the host granted the lane.
  return importDecodedFile(
      bytes,
      &recorder,
      &result,
      options.requireSignedScripts,
      /*laneRoot=*/true);
}

SceneBody::SceneBody(
    const std::vector<uint8_t>& bytes,
    const ArtboardLaneOptions& options,
    std::shared_ptr<ScriptCallControl> control,
    const ore::ReplayCaps& caps,
    const Target& target,
    bool sizesFollow,
    LaneLog log)
    : m_options(options)
    , m_log(std::move(log))
    , m_recorder(caps)
    , m_file(importScene(
          bytes,
          options,
          m_log,
          std::move(control),
          m_recorder,
          target,
          sizesFollow,
          m_importResult))
    , m_target(target)
    , m_displayScale(options.displayScale)
{
  if (m_file != nullptr)
  {
    m_state = scriptsStopped(*m_file) ? State::stopped : State::ready;
    m_schema = LaneSchema::of(*m_file);
    m_renderer = m_recorder.makeScreenRenderer();
  }
}

bool SceneBody::stoppable() const
{
  return m_file != nullptr && scriptsStoppable(*m_file);
}

std::vector<ArtboardLane::Artboard> SceneBody::artboards() const
{
  std::vector<ArtboardLane::Artboard> artboards;
  for (size_t i = 0; m_file != nullptr && i < m_file->artboardCount(); i++)
  {
    const Artboard* header = m_file->artboardHeader(i);
    size_t viewModel = header->viewModelId();
    artboards.push_back(
        {header->name(),
         Vec2D(header->width(), header->height()),
         viewModel < m_schema.viewModels.size()
             ? static_cast<int32_t>(viewModel)
             : -1});
  }
  return artboards;
}

void SceneBody::open(uint32_t instance, size_t artboard, bool scene)
{
  if (artboard >= m_file->artboardCount())
  {
    return;
  }
  DecodedRoot decoded = decodedRoot(*m_file, artboard);
  if (decoded.artboard == nullptr)
  {
    return;
  }
  decoded.artboard->displayScale(m_displayScale);
  auto root = std::make_unique<Root>(std::move(decoded));
  root->viewModel = m_file->artboardHeader(artboard)->viewModelId();
  // Its first frame draws it, advanced or not.
  root->advanced = true;
  StateMachineInstance* machine = root->root.stateMachine.get();
  if (scene)
  {
    ArtboardInstance& played = *root->root.artboard;
    played.frameOrigin(true);
    root->keys.emplace();
    if (machine != nullptr)
    {
      // Focus given before its first advance does not hold.
      played.advance(0.0f);
      if (FocusData* focus = scriptedLayoutFocus(played))
      {
        machine->setFocus(focus);
      }
    }
    else if (played.animationCount() > 0)
    {
      root->animation = played.animationAt(0);
    }
    NestedEventNotifier* reports = machine;
    if (root->animation != nullptr)
    {
      reports = root->animation.get();
    }
    if (reports != nullptr && m_options.opened)
    {
      m_options.opened(*reports, m_log);
    }
  }
  m_roots[instance] = std::move(root);
}

static void gamepadInput(
    StateMachineInstance* machine,
    Span<const uint8_t> bytes)
{
  GamepadWire wire;
  if (machine == nullptr || !decodeGamepadWire(
                                bytes.data(),
                                static_cast<uint32_t>(bytes.size()),
                                wire))
  {
    return;
  }
  auto invocation = decodeGamepadInvocation(wire, bytes.data());
  if (!invocation)
  {
    return;
  }
  ScriptedDrawable* dispatched = nullptr;
  if (auto* focus = machine->focusManager())
  {
    (void)focus->gamepadDispatch(*invocation, &dispatched);
  }
  machine->broadcastGamepadToScriptedDrawables(*invocation, dispatched);
}

bool SceneBody::take(const uint8_t* message)
{
  Reader reader(message);
  take(reader);
  return !reader.failed();
}

void SceneBody::take(Reader& reader)
{
  if (!m_inTurn)
  {
    m_inTurn = true;
    m_began = std::chrono::steady_clock::now();
  }
  auto kind = reader.pod<Kind>();
  switch (kind)
  {
    case Kind::xr:
      readXR(reader);
      return;
    case Kind::tick:
    {
      m_turn = reader.pod<uint64_t>();
      m_want = std::max(m_want, reader.pod<Want>());
      m_target = reader.pod<Target>();
      auto offscreen = reader.pod<Offscreen>();
      m_recorder.replaysOnHost(
          offscreen.canvases != 0,
          offscreen.layerMasks != 0);
      return;
    }
    case Kind::playing:
      scriptsPlaying(*m_file, reader.pod<uint8_t>() != 0);
      return;
    case Kind::scale:
      m_displayScale = reader.pod<float>();
      for (auto& [id, root] : m_roots)
      {
        if (root->displayScale == 0.0f)
        {
          root->root.artboard->displayScale(m_displayScale);
        }
      }
      return;
    case Kind::sized:
    {
      auto sized = reader.pod<SplicedStream::Sized>();
      m_recorder
          .imageSized(sized.id, sized.generation, sized.width, sized.height);
      return;
    }
    default:
      break;
  }
  auto instance = reader.pod<uint32_t>();
  if (kind == Kind::open)
  {
    auto artboard = reader.pod<uint32_t>();
    open(instance, artboard, reader.pod<uint8_t>() != 0);
    return;
  }
  auto found = m_roots.find(instance);
  if (found == m_roots.end())
  {
    return;
  }
  Root& root = *found->second;
  ArtboardInstance* artboard = root.root.artboard.get();
  StateMachineInstance* machine = root.root.stateMachine.get();
  switch (kind)
  {
    case Kind::close:
      m_roots.erase(found);
      break;
    case Kind::mirror:
      root.data = std::make_unique<LaneData>();
      root.data->bind(m_schema, root.viewModel, root.root.viewModel.get());
      root.unsent = true;
      break;
    case Kind::pointer:
    {
      auto pointer = reader.pod<ArtboardLane::Pointer>();
      auto position = reader.pod<Vec2D>();
      auto id = reader.pod<int32_t>();
      auto button = reader.pod<PointerButton>();
      HitResult hit = HitResult::none;
      if (machine != nullptr)
      {
        switch (pointer)
        {
          case ArtboardLane::Pointer::down:
            hit = machine->pointerDown(position, id, button);
            break;
          case ArtboardLane::Pointer::move:
            hit = machine->pointerMove(position, 0, id);
            break;
          case ArtboardLane::Pointer::up:
            hit = machine->pointerUp(position, id, button);
            break;
          case ArtboardLane::Pointer::exit:
            hit = machine->pointerExit(position, id);
            break;
          case ArtboardLane::Pointer::moveRelative:
            hit = machine->pointerMoveRelative(position, 0, id);
            break;
        }
      }
      root.answers.pointer = static_cast<uint8_t>(hit);
      // A locked pointer is over what it was over when it locked.
      if (pointer != ArtboardLane::Pointer::moveRelative)
      {
        root.answers.bounded = machine != nullptr &&
                               pointer != ArtboardLane::Pointer::exit &&
                               machine->hitTestBounded(position);
      }
      break;
    }
    case Kind::canLockPointer:
    {
      bool value = reader.pod<uint8_t>() != 0;
      if (machine != nullptr)
      {
        machine->canLockPointer(value);
      }
      break;
    }
    case Kind::pointerLockChanged:
    {
      bool locked = reader.pod<uint8_t>() != 0;
      if (machine != nullptr)
      {
        machine->pointerLockChanged(locked);
      }
      break;
    }
    case Kind::deviceScale:
    {
      auto scale = reader.pod<Vec2D>();
      if (machine != nullptr)
      {
        machine->deviceScale(scale);
      }
      break;
    }
    case Kind::scroll:
    {
      auto position = reader.pod<Vec2D>();
      auto event = reader.pod<ScrollEvent>();
      auto timeStamp = reader.pod<float>();
      auto id = reader.pod<int32_t>();
      root.answers.scroll = machine != nullptr
                                ? static_cast<uint8_t>(machine->pointerScroll(
                                      position,
                                      event,
                                      timeStamp,
                                      id))
                                : 0;
      break;
    }
    case Kind::key:
    {
      auto key = reader.pod<Key>();
      auto modifiers = reader.pod<KeyModifiers>();
      bool pressed = reader.pod<uint8_t>() != 0;
      bool repeat = reader.pod<uint8_t>() != 0;
      bool used = false;
      if (machine != nullptr)
      {
        used = root.keys
                   ? root.keys->key(*machine, key, modifiers, pressed, repeat)
                   : machine->keyInput(key, modifiers, pressed, repeat);
      }
      root.answers.key = used;
      break;
    }
    case Kind::text:
      root.answers.text = machine != nullptr &&
                          machine->textInput(reader.text());
      break;
    case Kind::gamepad:
      gamepadInput(machine, reader.bytes());
      break;
    case Kind::gamepads:
      if (machine != nullptr)
      {
        Span<const uint8_t> batch = reader.bytes();
        machine->submitGamepadsFromBuffer(batch.data(), batch.size());
      }
      break;
    case Kind::resize:
    {
      auto width = reader.pod<float>();
      artboard->width(width);
      artboard->height(reader.pod<float>());
      break;
    }
    case Kind::frameOrigin:
      artboard->frameOrigin(reader.pod<uint8_t>() != 0);
      break;
    case Kind::instanceScale:
      root.displayScale = reader.pod<float>();
      artboard->displayScale(root.displayScale);
      break;
    case Kind::placed:
      root.placement = reader.pod<Mat2D>();
      break;
    case Kind::set:
      if (root.data != nullptr)
      {
        LaneData::Change change;
        change.slot = reader.pod<uint32_t>();
        change.number = reader.pod<double>();
        change.text = reader.text();
        root.data->apply(change, true);
      }
      break;
    case Kind::advance:
      root.seconds += reader.pod<float>();
      root.advanced = true;
      break;
    default:
      break;
  }
}

SceneFrame SceneBody::answer()
{
  SceneFrame finished;
  finished.turn = m_turn;
  finished.drew = m_want == Want::frame;
  if (m_want != Want::answer)
  {
    m_recorder.oreContext().setTarget(m_target);
  }
  if (finished.drew)
  {
    frame(finished);
  }
  else if (m_want == Want::step)
  {
    for (auto& [id, root] : m_roots)
    {
      advance(*root);
    }
  }
  for (auto& [id, root] : m_roots)
  {
    StateMachineInstance* machine = root->root.stateMachine.get();
    finished.instances.push_back(
        {id,
         static_cast<uint8_t>(root->keepGoing),
         root->answers.pointer,
         root->answers.scroll,
         static_cast<uint8_t>(root->answers.key),
         static_cast<uint8_t>(root->answers.text),
         static_cast<uint8_t>(root->answers.bounded),
         static_cast<uint8_t>(
             machine != nullptr && machine->focusState().expectsKeyboardInput),
         static_cast<uint8_t>(
             machine != nullptr && machine->pointerLockState().wanted),
         static_cast<uint8_t>(
             machine != nullptr && machine->pointerLockState().unadjusted)});
    if (root->data != nullptr)
    {
      for (LaneData::Change& change : root->data->take(root->unsent))
      {
        finished.changes.push_back({id, std::move(change)});
      }
      root->unsent = false;
    }
  }
  finished.stopped = scriptsStopped(*m_file);
  finished.holdsPasses = !m_recorder.oreSegments().empty();
  finished.micros = static_cast<uint32_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now() - m_began)
          .count());
  m_want = Want::answer;
  m_inTurn = false;
  return finished;
}

void SceneBody::collect()
{
  if (m_uncollected)
  {
    m_uncollected = false;
    scriptsFrameBoundary(*m_file);
  }
}

void SceneBody::advance(Root& root)
{
  if (root.advanced)
  {
    root.keepGoing = root.animation != nullptr
                         ? root.animation->advanceAndApply(root.seconds) ||
                               root.root.artboard->hasPendingAsyncWork()
                         : advanceDecodedRoot(
                               *root.root.artboard,
                               root.root.stateMachine.get(),
                               root.seconds);
    root.seconds = 0;
    root.advanced = false;
    m_uncollected = true;
  }
}

// The host's headset as it latched it for this turn: what the scripts here
// read, since the host itself is on another thread or in another process.
void SceneBody::readXR(Reader& reader)
{
  m_xr.state = reader.pod<XRHost::SessionState>();
  m_xr.blend = reader.pod<XRHost::BlendMode>();
  m_xr.origin = reader.pod<XRHost::Space>();
  m_xr.frame = reader.pod<uint32_t>();
  m_xr.time = reader.pod<double>();
  m_xr.configures = reader.pod<uint8_t>() != 0;
  // What a script here asked for and the host has not yet been told stands:
  // the host's word would otherwise take it back before it is sent.
  const float nearZ = reader.pod<float>();
  const float farZ = reader.pod<float>();
  if (!m_xrGranted ||
      (m_xr.nearZ() == m_xrNearGiven && m_xr.farZ() == m_xrFarGiven))
  {
    m_xrNearGiven = nearZ;
    m_xrFarGiven = farZ;
    m_xr.setClipPlanes(nearZ, farZ);
  }
  const XRPanelState panel = reader.pod<XRPanelState>();
  if (!m_xrGranted ||
      memcmp(&m_xr.panel(), &m_xrPanelGiven, sizeof(panel)) == 0)
  {
    m_xrPanelGiven = panel;
    m_xr.panel() = panel;
  }
  const uint32_t width = reader.pod<uint32_t>();
  const uint32_t height = reader.pod<uint32_t>();
  // Counts from a host are never more than a headset's eyes and hands.
  const uint32_t views = std::min(reader.pod<uint32_t>(), 16u);
  m_xr.views.resize(views);
  for (XRViewState& view : m_xr.views)
  {
    view = reader.pod<XRViewState>();
  }
  const uint32_t inputs = std::min(reader.pod<uint32_t>(), 16u);
  m_xr.inputs.resize(inputs);
  m_xr.joints.resize(inputs * kXRJointCount);
  for (uint32_t i = 0; i < inputs; i++)
  {
    m_xr.inputs[i] = reader.pod<XRInputState>();
    for (uint32_t joint = 0; joint < kXRJointCount && m_xr.inputs[i].hasJoints;
         joint++)
    {
      m_xr.joints[i * kXRJointCount + joint] = reader.pod<XRJointState>();
    }
  }
  // A message cut short tells of no headset, not of half of one.
  if (reader.failed())
  {
    m_xr.state = XRHost::SessionState::none;
    m_xr.views.clear();
    m_xr.inputs.clear();
    return;
  }
  if (!m_xrGranted)
  {
    m_xrGranted = true;
    m_recorder.setXRHost(&m_xr);
  }
  // Every view has an image of the same size, with depth, as the host's.
  if (views != m_xrOutputs || width != m_xrWidth || height != m_xrHeight)
  {
    m_xrOutputs = views;
    m_xrWidth = width;
    m_xrHeight = height;
    ore::Context::OutputDesc desc;
    desc.color = {width, height, ore::TextureFormat::rgba8unorm, 1};
    desc.hasDepth = true;
    desc.depthFormat = ore::TextureFormat::depth32float;
    const std::vector<ore::Context::OutputDesc> descs(views, desc);
    m_recorder.oreContext().setOutputs(descs);
  }
}

void SceneBody::frame(SceneFrame& finished)
{
  if (m_options.beforeFrame)
  {
    m_options.beforeFrame(*m_file);
  }
  m_recorder.forgetUnheldImages();
  std::vector<uint32_t> groups;
  // Its draws run scripts too.
  m_uncollected = true;
  for (auto& [id, root] : m_roots)
  {
    ArtboardInstance* artboard = root->root.artboard.get();
    advance(*root);
#ifdef WITH_RIVE_TOOLS
    artboard->settleIfImagesRevealed();
#endif
    // A top level save to restore run is what tells its draws from the
    // next instance's.
    m_renderer->save();
    m_renderer->placeUnder(root->placement);
    artboard->drawInternal(m_renderer.get());
    m_renderer->restore();
    groups.push_back(id);
  }
  if (m_xrGranted)
  {
    // As a host does for its own file: told of a session's changes once the
    // cameras are in, then asked to draw the views.
    const bool running = m_xr.viewCount() != 0;
    const bool changed = running != m_xrTold ||
                         (running && m_xr.state != m_xrToldState);
    m_xrTold = running;
    m_xrToldState = m_xr.state;
    for (auto& [id, root] : m_roots)
    {
      ArtboardInstance* artboard = root->root.artboard.get();
      if (changed)
      {
        artboard->xrSessionChanged();
      }
      if (running)
      {
        artboard->xrDraw();
      }
    }
    // What its scripts asked of the headset goes back for the host to weigh.
    SceneFrame::XR& xr = finished.xr;
    xr.granted = 1;
    if (m_xr.preferredBlendMode() != m_xrBlendSent)
    {
      m_xrBlendSent = m_xr.preferredBlendMode();
      xr.prefersBlend = m_xrBlendSent ? 1 : 2;
      xr.blend = (uint32_t)m_xrBlendSent.value_or(XRHost::BlendMode::opaque);
    }
    if (m_xr.preferredSpace() != m_xrSpaceSent)
    {
      m_xrSpaceSent = m_xr.preferredSpace();
      xr.prefersSpace = m_xrSpaceSent ? 1 : 2;
      xr.space = (uint32_t)m_xrSpaceSent.value_or(XRHost::Space::floor);
    }
    xr.nearZ = m_xr.nearZ();
    xr.farZ = m_xr.farZ();
    xr.clipped = xr.nearZ != m_xrNearGiven || xr.farZ != m_xrFarGiven;
    xr.panel = m_xr.panel();
    xr.panelChanged = memcmp(&xr.panel, &m_xrPanelGiven, sizeof(xr.panel)) != 0;
    // Told now. The host's next word says what came of it.
    m_xrNearGiven = xr.nearZ;
    m_xrFarGiven = xr.farZ;
    m_xrPanelGiven = xr.panel;
    xr.viewsDrawn = m_recorder.oreContext().drawnOutputs();
  }
  finished.frame = takeSplicedFrame(m_recorder);
  finished.frame.groups = std::move(groups);
}

// ---- the host's side -------------------------------------------------------

ore::ReplayCaps SplicedScene::capsOf(DeferredFactory& host)
{
  ore::Context* gpu = host.ore();
  ore::ReplayCaps caps = gpu != nullptr ? ore::ReplayCaps::from(*gpu)
                                        : ore::ReplayCaps();
  // A read's bytes have no way back across the splice.
  caps.features.bufferReadback = false;
  caps.features.textureReadback = false;
  return caps;
}

SceneBody::Offscreen SplicedScene::offscreenOf(DeferredFactory& host)
{
  // As the host's own artboards find them.
  DeferredCanvasHost* canvases = host.renderContext() != nullptr
                                     ? host.deferredCanvasHost()
                                     : nullptr;
  return {
      canvases != nullptr,
      canvases != nullptr && canvases->supportsLayerMask()};
}

SceneBody::Target SplicedScene::targetOf(DeferredFactory& host)
{
  ore::Context* gpu = host.ore();
  return gpu != nullptr ? gpu->declaredTarget() : SceneBody::Target{0, 0};
}

ArtboardLane::State SplicedScene::state() const
{
  const_cast<SplicedScene*>(this)->pump(false);
  return m_state;
}

ImportResult SplicedScene::importResult() const
{
  const_cast<SplicedScene*>(this)->pump(false);
  return m_importResult;
}

bool SplicedScene::stoppable() const
{
  const_cast<SplicedScene*>(this)->pump(false);
  return m_stoppable;
}

std::chrono::milliseconds SplicedScene::busyFor() const
{
  const_cast<SplicedScene*>(this)->pump(false);
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      owedFor() - m_unseen);
}

void SplicedScene::stopAfter(std::chrono::milliseconds limit)
{
  m_limitFrom = std::chrono::steady_clock::now();
  m_limit = limit;
}

void SplicedScene::heedLimit()
{
  // Time its host was not there to see, asleep or held itself, is not the
  // lane's to answer for: a host that looks again after longer than this
  // was away for the rest.
  constexpr auto kLongestLook = std::chrono::seconds(1);
  auto now = std::chrono::steady_clock::now();
  auto owed = owedFor();
  auto away = std::chrono::duration_cast<std::chrono::microseconds>(
      now - m_heeded - kLongestLook);
  m_heeded = now;
  m_unseen = std::min(m_unseen + std::max(away, away.zero()), owed);
  if (m_limit.count() <= 0 || m_state != State::ready)
  {
    return;
  }
  auto sinceSet = std::chrono::duration_cast<std::chrono::microseconds>(
      now - m_limitFrom);
  if (std::min(owed - m_unseen, sinceSet) > m_limit)
  {
    stop();
  }
}

const std::vector<ArtboardLane::Artboard>& SplicedScene::artboards() const
{
  const_cast<SplicedScene*>(this)->pump(false);
  return m_artboards;
}

void SplicedScene::loaded(
    State state,
    ImportResult importResult,
    bool stoppable,
    std::vector<Artboard> artboards,
    LaneSchema schema)
{
  // One stopped while it loaded stays stopped.
  if (m_state != State::loading)
  {
    return;
  }
  m_state = state;
  m_importResult = importResult;
  m_stoppable = stoppable;
  m_artboards = std::move(artboards);
  m_schema = std::move(schema);
  for (auto& [id, hosted] : m_instances)
  {
    if (hosted.artboard < m_artboards.size() && hosted.size == Vec2D())
    {
      hosted.size = m_artboards[hosted.artboard].size;
    }
  }
}

SplicedScene::Hosted* SplicedScene::hosted(Instance instance)
{
  auto found = m_instances.find(instance);
  return found != m_instances.end() ? &found->second : nullptr;
}

const SplicedScene::Hosted* SplicedScene::hosted(Instance instance) const
{
  auto found = m_instances.find(instance);
  return found != m_instances.end() ? &found->second : nullptr;
}

bool SplicedScene::mirrors(Instance instance, uint32_t slot) const
{
  const Hosted* found = hosted(instance);
  return found != nullptr && slot < found->held.size();
}

// What the host wrote to a mirror before saying this goes before it.
Writer SplicedScene::say(Kind kind)
{
  sendWrites();
  m_said = m_turn + 1;
  return Writer(m_outbox, kind);
}

void SplicedScene::tellSizes()
{
  for (const SplicedStream::Sized& sized : m_stream.takeSized())
  {
    Writer message = say(Kind::sized);
    message.pod(sized);
    message.finish();
  }
}

Writer SplicedScene::say(Kind kind, Instance instance)
{
  Writer message = say(kind);
  message.pod(instance);
  return message;
}

ArtboardLane::Instance SplicedScene::open(size_t artboard, bool scene)
{
  Instance instance = m_nextInstance++;
  Hosted& made = m_instances[instance];
  made.artboard = artboard;
  made.frameOrigin = scene;
  if (artboard < artboards().size())
  {
    made.size = m_artboards[artboard].size;
  }
  Writer message = say(Kind::open, instance);
  message.pod(static_cast<uint32_t>(artboard));
  message.pod(static_cast<uint8_t>(scene));
  message.finish();
  // Its first picture, advanced or not.
  m_frameDue = true;
  return instance;
}

void SplicedScene::close(Instance instance)
{
  if (hosted(instance) == nullptr)
  {
    return;
  }
  // What the host last wrote to its mirror goes before it does.
  sendWrites();
  m_instances.erase(instance);
  say(Kind::close, instance).finish();
}

rcp<ViewModelInstance> SplicedScene::data(Instance instance)
{
  Hosted* found = hosted(instance);
  if (found == nullptr)
  {
    return nullptr;
  }
  if (found->mirror == nullptr && found->artboard < artboards().size() &&
      m_artboards[found->artboard].viewModel >= 0)
  {
    if (m_definitions.empty())
    {
      m_definitions = m_schema.define();
    }
    found->data = std::make_shared<LaneData>();
    found->mirror = found->data->mirror(
        m_schema,
        m_artboards[found->artboard].viewModel,
        m_definitions);
    found->held.assign(found->data->slotCount(), 0);
    say(Kind::mirror, instance).finish();
  }
  return found->mirror;
}

Vec2D SplicedScene::size(Instance instance) const
{
  const Hosted* found = hosted(instance);
  return found != nullptr ? found->size : Vec2D();
}

void SplicedScene::resize(Instance instance, float width, float height)
{
  if (Hosted* found = hosted(instance))
  {
    found->size = Vec2D(width, height);
    Writer message = say(Kind::resize, instance);
    message.pod(width);
    message.pod(height);
    message.finish();
  }
}

bool SplicedScene::frameOrigin(Instance instance) const
{
  const Hosted* found = hosted(instance);
  return found != nullptr && found->frameOrigin;
}

void SplicedScene::frameOrigin(Instance instance, bool on)
{
  if (Hosted* found = hosted(instance))
  {
    found->frameOrigin = on;
    Writer message = say(Kind::frameOrigin, instance);
    message.pod(static_cast<uint8_t>(on));
    message.finish();
  }
}

ArtboardLane::Answers SplicedScene::answers(Instance instance) const
{
  const Hosted* found = hosted(instance);
  return found != nullptr ? found->answers : Answers();
}

void SplicedScene::pointer(
    Instance instance,
    Pointer kind,
    Vec2D position,
    int id,
    PointerButton button)
{
  Writer message = say(Kind::pointer, instance);
  message.pod(kind);
  message.pod(position);
  message.pod(static_cast<int32_t>(id));
  message.pod(button);
  message.finish();
}

void SplicedScene::canLockPointer(Instance instance, bool value)
{
  Writer message = say(Kind::canLockPointer, instance);
  message.pod(static_cast<uint8_t>(value));
  message.finish();
}

void SplicedScene::pointerLockChanged(Instance instance, bool locked)
{
  Hosted* found = hosted(instance);
  if (found != nullptr && !locked)
  {
    found->answers.pointerLockWanted = false;
    found->lockLost = m_turn + 1;
  }
  Writer message = say(Kind::pointerLockChanged, instance);
  message.pod(static_cast<uint8_t>(locked));
  message.finish();
}

void SplicedScene::deviceScale(Instance instance, Vec2D scale)
{
  Hosted* found = hosted(instance);
  if (found != nullptr && found->deviceScale != scale)
  {
    found->deviceScale = scale;
    Writer message = say(Kind::deviceScale, instance);
    message.pod(scale);
    message.finish();
  }
}

void SplicedScene::scroll(
    Instance instance,
    Vec2D position,
    const ScrollEvent& event,
    float timeStamp,
    int id)
{
  Writer message = say(Kind::scroll, instance);
  message.pod(position);
  message.pod(event);
  message.pod(timeStamp);
  message.pod(static_cast<int32_t>(id));
  message.finish();
}

void SplicedScene::key(
    Instance instance,
    Key key,
    KeyModifiers modifiers,
    bool pressed,
    bool repeat)
{
  Writer message = say(Kind::key, instance);
  message.pod(key);
  message.pod(modifiers);
  message.pod(static_cast<uint8_t>(pressed));
  message.pod(static_cast<uint8_t>(repeat));
  message.finish();
}

void SplicedScene::text(Instance instance, const std::string& text)
{
  Writer message = say(Kind::text, instance);
  message.text(text);
  message.finish();
}

void SplicedScene::gamepad(Instance instance, Span<const uint8_t> payload)
{
  Writer message = say(Kind::gamepad, instance);
  message.bytes(payload.data(), payload.size());
  message.finish();
}

void SplicedScene::gamepads(Instance instance, Span<const uint8_t> batch)
{
  Writer message = say(Kind::gamepads, instance);
  message.bytes(batch.data(), batch.size());
  message.finish();
}

void SplicedScene::playing(bool on)
{
  Writer message = say(Kind::playing);
  message.pod(static_cast<uint8_t>(on));
  message.finish();
}

void SplicedScene::displayScale(float scale)
{
  Writer message = say(Kind::scale);
  message.pod(scale);
  message.finish();
}

void SplicedScene::displayScale(Instance instance, float scale)
{
  Hosted* found = hosted(instance);
  if (found != nullptr && found->displayScale != scale)
  {
    found->displayScale = scale;
    Writer message = say(Kind::instanceScale, instance);
    message.pod(scale);
    message.finish();
  }
}

void SplicedScene::sendWrites()
{
  uint64_t next = m_turn + 1;
  for (auto& [id, found] : m_instances)
  {
    if (found.data == nullptr)
    {
      continue;
    }
    for (const LaneData::Change& change : found.data->take())
    {
      // A fire is no value the lane's own could be stale against.
      if (!found.data->trigger(change.slot))
      {
        found.held[change.slot] = next;
      }
      m_said = next;
      Writer message(m_outbox, Kind::set);
      message.pod(id);
      message.pod(change.slot);
      message.pod(change.number);
      message.text(change.text);
      message.finish();
    }
  }
}

// The host's writes first: what the lane said of a slot before it heard one
// would undo it.
void SplicedScene::settle()
{
  m_synced = true;
  if (state() == State::ready)
  {
    sendWrites();
  }
  pump(true);
  std::vector<Pending> changes;
  changes.swap(m_changes);
  // What every trigger together may fire in one settle, so a lane with
  // thousands of them holds its host no longer: any past it are dropped.
  double fires = LaneData::kSettleFires;
  [[maybe_unused]] bool cut = false;
  for (Pending& pending : changes)
  {
    // Found again each time: a listener may close an instance.
    Hosted* found = hosted(pending.change.instance);
    LaneData::Change& change = pending.change.change;
    if (found != nullptr && found->data != nullptr &&
        change.slot < found->held.size() &&
        pending.turn >= found->held[change.slot])
    {
      std::shared_ptr<LaneData> data = found->data;
      if (data->trigger(change.slot))
      {
        double most = std::min<double>(LaneData::kFires, fires);
        double asked = std::max(0.0, change.number);
        cut = cut || asked > most;
        change.number = std::min(asked, most);
        fires -= change.number;
      }
      else
      {
        // An older turn's, from a frame an answer passed, no longer shows.
        found->held[change.slot] = pending.turn;
      }
      data->apply(change, false);
      // What a listener wrote in answer is newer than the changes left.
      sendWrites();
    }
  }
#ifdef WITH_RIVE_TOOLS
  if (cut)
  {
    m_logged.push_back(
        {true, "lane triggers cut: it fired more than its host takes at once"});
    tellLogged();
  }
#endif
}

void SplicedScene::awaitAnswers(std::chrono::microseconds patience)
{
  // After an advance or an open, the input stays in that turn.
  if (state() != State::ready || m_frameDue || m_stepDue ||
      m_skip == Skip::begun)
  {
    return;
  }
  post();
  // One that has owed an answer this long is behind.
  auto left = patience - owedFor();
  if (left.count() > 0)
  {
    awaitTurn(left);
  }
  // Frames too, to reach an answer behind one. What they changed shows
  // with the next settle, so no listener runs inside the input's call.
  pump(true);
}

bool SplicedScene::awaitSettled(std::chrono::microseconds patience)
{
  // Inside a host frame a frame it cannot take may hold changes unseen.
  if (state() != State::ready || m_stepDue || m_skip == Skip::begun ||
      !mayTake())
  {
    return true;
  }
  // A turn that asks for no frame: the one due stays due.
  bool due = m_frameDue;
  m_frameDue = false;
  post();
  m_frameDue = due;
  awaitTurn(patience);
  settle();
  // What it still owes is the next advance's to settle.
  m_synced = m_state != State::ready || (m_heard >= m_turn && current());
  return m_synced;
}

void SplicedScene::take(
    const SceneFrame& answer,
    Span<const SceneFrame::Instance> instances,
    std::vector<SceneFrame::Change>& changes,
    const SplicedFrame::View& frame)
{
  // The turn a lane was stopped in is cut short: the frame before stays.
  if (m_state != State::ready)
  {
    return;
  }
  if (answer.stopped)
  {
    m_state = State::stopped;
    return;
  }
  // Our own grant decides, not the lane's word that it has one.
  if (m_xrGranted && answer.xr.granted != 0)
  {
    XRHost* headset = m_xrConfigures ? m_host.xrHost() : nullptr;
    if (headset != nullptr)
    {
      const SceneFrame::XR& xr = answer.xr;
      if (xr.prefersBlend == 2)
      {
        headset->preferBlendMode(std::nullopt);
      }
      else if (
          xr.prefersBlend == 1 &&
          xr.blend <= (uint32_t)XRHost::BlendMode::alphaBlend)
      {
        headset->preferBlendMode((XRHost::BlendMode)xr.blend);
      }
      if (xr.prefersSpace == 2)
      {
        headset->preferSpace(std::nullopt);
      }
      else if (
          xr.prefersSpace == 1 &&
          xr.space <= (uint32_t)XRHost::Space::headStart)
      {
        headset->preferSpace((XRHost::Space)xr.space);
      }
      if (xr.clipped != 0)
      {
        headset->setClipPlanes(xr.nearZ, xr.farZ);
      }
      if (xr.panelChanged != 0 && xrPanelIsSound(xr.panel))
      {
        headset->panel() = xr.panel;
      }
    }
    m_xrDrewViews = m_xrDrewViews || answer.xr.viewsDrawn != 0;
  }
  if (answer.drew)
  {
    m_tookSinceDraw = true;
    m_stream.submit(frame);
    m_takenHolds = m_stream.drawn();
    m_takenFrame = answer.turn;
    m_frameTimes[m_frameCount++ % m_frameTimes.size()] = answer.micros;
  }
  for (SceneFrame::Change& change : changes)
  {
    m_changes.push_back({answer.turn, std::move(change)});
  }
  // A frame that waited while a later answer passed it says nothing new of
  // its instances.
  if (answer.turn < m_heard)
  {
    return;
  }
  m_heard = answer.turn;
  m_holdsPasses = answer.holdsPasses;
  for (const SceneFrame::Instance& open : instances)
  {
    if (Hosted* found = hosted(open.id))
    {
      found->keepGoing = open.keepGoing != 0;
      found->answers = {
          open.pointer,
          open.scroll,
          open.key != 0,
          open.text != 0,
          open.bounded != 0,
          open.expectsKeyboard != 0,
          open.pointerLockWanted != 0 && answer.turn >= found->lockLost,
          open.pointerLockUnadjusted != 0};
    }
  }
}

bool SplicedScene::advance(Instance instance, float seconds)
{
  State now = state();
  if (now != State::ready || hosted(instance) == nullptr)
  {
    return now == State::loading;
  }
  // A second advance of one instance begins the next frame.
  if (hosted(instance)->advanced)
  {
    post();
  }
  if (!m_synced)
  {
    settle();
  }
  else if (m_takenHolds && m_asked)
  {
    // Undrawn since a frame was asked of it: what has come is taken before
    // more is asked for (see below).
    pump(true);
  }
  // A listener may have closed it.
  Hosted* found = hosted(instance);
  if (found == nullptr)
  {
    return false;
  }
  // What it was told since its newest frame may have started it again,
  // what the host only now wrote included. A frame still on its way says
  // nothing new of a lane at rest that was told nothing.
  sendWrites();
  bool going = found->keepGoing || m_takenFrame < m_said;
  bool keepGoing = going || m_takenFrame < found->moved;
  // Heard to rest past a frame that waits or on a step, its host goes on
  // until it has a frame from this turn on.
  found->moved = going ? m_turn + 1 : found->moved;
  found->advanced = true;
  found->seconds += seconds;
  if (m_skip != Skip::none)
  {
    m_skip = Skip::begun;
  }
  else if (
      m_takenHolds && m_asked && (m_takenFrame < m_frameTurn || !mayTake()))
  {
    // Not drawn since a frame was asked of it, and this host frame can take
    // no other: one more would only queue, so its time is a step.
    m_stepDue = true;
  }
  else
  {
    m_frameDue = true;
  }
  return keepGoing;
}

void SplicedScene::flush()
{
  State now = state();
  if (now == State::ready)
  {
    post();
  }
  else if (now != State::loading)
  {
    // Kept while it loads, for when it has; of no use once it is over.
    m_outbox.clear();
    m_frameDue = false;
  }
}

void SplicedScene::grantXR(bool configures)
{
  // Sent now as well as with every turn: an artboard may be opened, and its
  // scripts look, before the next.
  m_xrGranted = true;
  m_xrConfigures = configures;
  writeXR();
}

void SplicedScene::writeXR()
{
  XRHostSnapshot said;
  uint32_t width = 0;
  uint32_t height = 0;
  if (XRHost* headset = m_host.xrHost())
  {
    said.copy(*headset);
    said.setClipPlanes(headset->nearZ(), headset->farZ());
    said.panel() = headset->panel();
    // The size of the images the host gives its views.
#ifdef RIVE_DEFERRED_ORE
    ore::Context* gpu = m_host.ore();
    if (rcp<ore::TextureView> view = gpu != nullptr && said.viewCount() != 0
                                         ? gpu->outputView(0)
                                         : nullptr)
    {
      width = view->width();
      height = view->height();
    }
#endif
  }
  Writer message(m_outbox, Kind::xr);
  message.pod(said.state);
  message.pod(said.blend);
  message.pod(said.origin);
  message.pod(said.frame);
  message.pod(said.time);
  message.pod<uint8_t>(m_xrConfigures ? 1 : 0);
  message.pod(said.nearZ());
  message.pod(said.farZ());
  message.pod(said.panel());
  message.pod(width);
  message.pod(height);
  // A host with no images for its views has none to draw.
  message.pod(width != 0 ? said.viewCount() : 0u);
  for (uint32_t i = 0; width != 0 && i < said.viewCount(); i++)
  {
    message.pod(said.views[i]);
  }
  message.pod(said.inputCount());
  for (uint32_t i = 0; i < said.inputCount(); i++)
  {
    message.pod(said.inputs[i]);
    for (uint32_t joint = 0; joint < kXRJointCount && said.inputs[i].hasJoints;
         joint++)
    {
      message.pod(said.joints[i * kXRJointCount + joint]);
    }
  }
  message.finish();
}

void SplicedScene::post()
{
  sendWrites();
  if (m_skip == Skip::begun)
  {
    // Sent all the same: its time is the lane's to keep for its next frame.
    m_skip = Skip::none;
  }
  else if (m_outbox.empty() && !m_frameDue && !m_stepDue)
  {
    return;
  }
  for (auto& [id, found] : m_instances)
  {
    if (found.advanced)
    {
      Writer message(m_outbox, Kind::advance);
      message.pod(id);
      message.pod(found.seconds);
      message.finish();
      found.advanced = false;
      found.seconds = 0;
    }
  }
  if (m_xrGranted)
  {
    writeXR();
  }
  Writer tick(m_outbox, Kind::tick);
  tick.pod(++m_turn);
  tick.pod(m_frameDue ? Want::frame : m_stepDue ? Want::step : Want::answer);
  tick.pod(target());
  tick.pod(offscreenOf(m_host));
  tick.finish();
  if (m_frameDue)
  {
    m_frameTurn = m_turn;
    m_frameDue = false;
    m_asked = true;
    m_undrawn = false;
  }
  else if (m_stepDue)
  {
    m_undrawn = true;
  }
  m_stepDue = false;
  m_synced = false;
  send(std::move(m_outbox));
  m_outbox.clear();
}

// The middle of the last few, so one slow frame does not end the waiting.
uint32_t SplicedScene::usualFrameMicros() const
{
  size_t count = std::min(m_frameCount, m_frameTimes.size());
  if (count == 0)
  {
    return 0;
  }
  std::array<uint32_t, 5> sorted = m_frameTimes;
  std::sort(sorted.begin(), sorted.begin() + count);
  return sorted[count / 2];
}

void SplicedScene::draw(
    Instance instance,
    Renderer& renderer,
    std::chrono::microseconds patience)
{
  Hosted* found = hosted(instance);
  const uint32_t hostFrame = m_host.commandBuffer().frameId();
  Mat2D placement;
  // One placement a host frame, or two draws of it would take turns.
  if (found != nullptr && found->placedFrame != hostFrame &&
      renderer.currentTransform(&placement))
  {
    found->placedFrame = hostFrame;
    if (placement != found->placement)
    {
      // What it rasters offscreen is sized by where its draws land.
      found->placement = placement;
      Writer message = say(Kind::placed, instance);
      message.pod(placement);
      message.finish();
      m_undrawn = true;
    }
  }
  if (state() == State::ready)
  {
    // Steps it took undrawn and a new placement are not in its newest frame,
    // where this host frame can still take another.
    m_frameDue = m_frameDue ||
                 (m_undrawn && m_takenFrame >= m_frameTurn && mayTake());
    post();
  }
  pump(true);
  bool waits = usualFrameMicros() <= patience.count();
  if (m_state == State::ready && mayTake() && m_takenFrame < m_frameTurn &&
      waits)
  {
    // Only for what is left of the wait: a lane that has owed this frame
    // that long already is behind, and is drawn from its last one.
    auto left = patience - owedFor();
    if (left.count() > 0)
    {
      await(left);
      pump(true);
    }
  }
  if (m_asked)
  {
    m_asked = false;
    // Behind a late frame that drew into a canvas, each frame asked for
    // finds the host's frame held by the one before and trails by a frame.
    bool trails = m_takenHolds && !mayTake() && m_takenFrame < m_frameTurn;
    // One turn that asks for none ends that for a lane that keeps up. Any
    // other only loses the step, so it is seldom done.
    bool skip = trails && waits && m_sinceSkip >= kSkipEvery;
    m_skip = skip ? Skip::due : m_skip;
    m_sinceSkip = skip ? 0 : std::min<uint8_t>(m_sinceSkip + 1, kSkipEvery);
  }
  else if (m_skip == Skip::due && m_takenFrame >= m_frameTurn)
  {
    // A host that drew again before it advanced has what trailed already.
    m_skip = Skip::none;
  }
  // A lane that draws the headset's views and has nothing new leaves them
  // as they were, where the host would otherwise show them empty.
  if (m_xrGranted && m_xrDrewViews && !m_tookSinceDraw)
  {
    m_host.holdOutputs();
  }
  m_tookSinceDraw = false;
  m_stream.draw(renderer, instance);
}

#ifdef RIVE_THREADED_SCENE
// ---- a scene on a thread ---------------------------------------------------

// A thread's calls get a deadline they never meet, so their fuel checks go
// on reading the clock, which is where its host ends one.
static constexpr uint32_t kFarBudgetMs = 10u * 24 * 60 * 60 * 1000;

ThreadedScene::ThreadedScene(
    DeferredFactory& host,
    std::vector<uint8_t> bytes,
    Options options)
    : SplicedScene(host, options)
    , m_shared(share(host, std::move(options), target()))
    , m_thread(LaneThread::start(
          [shared = m_shared, bytes = std::move(bytes)]() mutable {
            run(*shared, std::move(bytes));
            {
              std::lock_guard<std::mutex> lock(shared->mutex);
              shared->ended = true;
            }
            shared->done.notify_all();
          }))
{}

// Its budget is set before its thread makes any script VM.
std::shared_ptr<ThreadedScene::Shared> ThreadedScene::share(
    DeferredFactory& host,
    Options options,
    SceneBody::Target target)
{
  std::shared_ptr<Shared> shared(
      new Shared{std::move(options), capsOf(host), target});
  shared->control->budgetMs = kFarBudgetMs;
  return shared;
}

ThreadedScene::~ThreadedScene()
{
  // Long enough for a scene between frames or inside an ordinary one, then
  // for a call that is cut short to unwind.
  constexpr auto kPatience = std::chrono::milliseconds(20);
  constexpr auto kUnwind = std::chrono::milliseconds(250);
  Shared& shared = *m_shared;
  bool ended;
  {
    std::unique_lock<std::mutex> lock(shared.mutex);
    shared.stop = true;
    shared.wake.notify_all();
    auto over = [&] { return shared.ended; };
    ended = shared.done.wait_for(lock, kPatience, over);
    if (!ended)
    {
      // Ends the call it is inside at its next fuel check, so its memory
      // goes without waiting out the call's budget.
      shared.control->cut = true;
      ended = shared.done.wait_for(lock, kUnwind, over);
    }
  }
  if (ended)
  {
    m_thread.join();
  }
  else
  {
    // Inside a call nothing can end: its thread goes when that returns.
    m_thread.detach();
  }
  m_stream.release();
}

std::chrono::microseconds ThreadedScene::owedFor() const
{
  std::lock_guard<std::mutex> lock(m_shared->mutex);
  return m_shared->busy
             ? std::chrono::duration_cast<std::chrono::microseconds>(
                   std::chrono::steady_clock::now() - m_shared->began)
             : std::chrono::microseconds(0);
}

void ThreadedScene::stop()
{
  m_shared->control->cut = true;
  {
    std::lock_guard<std::mutex> lock(m_shared->mutex);
    m_shared->stop = true;
  }
  m_shared->wake.notify_all();
  if (m_state == State::loading || m_state == State::ready)
  {
    m_state = State::stopped;
  }
}

void ThreadedScene::send(std::vector<uint8_t>&& messages)
{
  {
    std::lock_guard<std::mutex> lock(m_shared->mutex);
    m_shared->inbox.insert(
        m_shared->inbox.end(),
        messages.begin(),
        messages.end());
  }
  m_shared->wake.notify_all();
}

void ThreadedScene::pump(bool frames)
{
  Shared& shared = *m_shared;
  for (;;)
  {
    SceneFrame answer;
    {
      std::lock_guard<std::mutex> lock(shared.mutex);
      if (!m_loaded && shared.state != State::loading)
      {
        m_loaded = true;
        loaded(
            shared.state,
            shared.importResult,
            shared.stoppable,
            std::move(shared.artboards),
            std::move(shared.schema));
      }
      // Asked of each frame: the one before it may now hold the host's.
      // What draws nothing passes those that wait, up to a stop.
      bool waits = !(frames && mayTake());
      auto next = shared.finished.begin();
      while (next != shared.finished.end() && next->drew && waits)
      {
        ++next;
      }
      if (next == shared.finished.end() ||
          (next->stopped && next != shared.finished.begin()))
      {
        break;
      }
      answer = std::move(*next);
      shared.finished.erase(next);
    }
    take(
        answer,
        Span<const SceneFrame::Instance>(
            answer.instances.data(),
            answer.instances.size()),
        answer.changes,
        answer.frame.view());
  }
  heedLimit();
  // After the state above, so a host that sees it loaded has all its import
  // logged.
  if (!m_telling)
  {
    std::lock_guard<std::mutex> lock(shared.mutex);
    m_logged.insert(
        m_logged.end(),
        std::make_move_iterator(shared.logged.begin()),
        std::make_move_iterator(shared.logged.end()));
    shared.logged.clear();
  }
  tellLogged();
}

void ThreadedScene::await(std::chrono::microseconds patience)
{
  Shared& shared = *m_shared;
  std::unique_lock<std::mutex> lock(shared.mutex);
  shared.done.wait_for(lock, patience, [&] {
    return shared.finishedFrame >= m_frameTurn || shared.ended;
  });
}

void ThreadedScene::awaitTurn(std::chrono::microseconds patience)
{
  Shared& shared = *m_shared;
  std::unique_lock<std::mutex> lock(shared.mutex);
  shared.done.wait_for(lock, patience, [&] {
    return shared.finishedTurn >= m_turn || shared.ended;
  });
}

// On the scene's thread, where everything it makes also goes.
void ThreadedScene::run(Shared& shared, std::vector<uint8_t> bytes)
{
#ifdef __APPLE__
  // The host's frame waits on this thread, which the default class would
  // leave behind an interactive app's own.
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
  SceneBody body(
      bytes,
      shared.options,
      shared.control,
      shared.caps,
      shared.target,
      false,
      [&shared](bool error, const std::string& text) {
        std::lock_guard<std::mutex> lock(shared.mutex);
        // Stopped, or its host is gone: nothing more is told.
        if (!shared.stop)
        {
          shared.logged.push_back({error, text});
        }
      });
  bytes = std::vector<uint8_t>();
  {
    std::lock_guard<std::mutex> lock(shared.mutex);
    shared.importResult = body.importResult();
    shared.stoppable = body.stoppable();
    shared.artboards = body.artboards();
    shared.schema = body.schema();
    shared.state = body.state();
  }
  shared.done.notify_all();
  if (body.state() != State::ready)
  {
    return;
  }
  std::vector<uint8_t> inbox;
  for (;;)
  {
    {
      std::unique_lock<std::mutex> lock(shared.mutex);
      shared.wake.wait(lock, [&] {
        return shared.stop || !shared.inbox.empty();
      });
      if (shared.stop)
      {
        break;
      }
      inbox.swap(shared.inbox);
      shared.busy = true;
      shared.began = std::chrono::steady_clock::now();
    }
    scene_wire::takeMessages(
        inbox.data(),
        inbox.size(),
        [&](const uint8_t* message) {
          // Its host is this process, which writes what this reads.
          bool taken = body.take(message);
          assert(taken);
          (void)taken;
          return true;
        });
    inbox.clear();
    SceneFrame finished = body.answer();
    bool stopped = finished.stopped;
    {
      std::lock_guard<std::mutex> lock(shared.mutex);
      shared.finishedTurn = finished.turn;
      if (finished.drew)
      {
        shared.finishedFrame = finished.turn;
      }
      shared.finished.push_back(std::move(finished));
      shared.busy = false;
      if (stopped)
      {
        shared.state = State::stopped;
      }
    }
    shared.done.notify_all();
    if (stopped)
    {
      break;
    }
    body.collect();
  }
}
#endif
} // namespace rive::cmd
#endif
