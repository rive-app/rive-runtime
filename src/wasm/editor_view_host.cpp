#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/wasm/editor_view_host.hpp"

#include "editor_module_calls.hpp"

#include "rive/artboard.hpp"
#include "rive/file.hpp"
#include "rive/hit_result.hpp"
#include "rive/input/focusable.hpp"
#include "rive/listener_type.hpp"
#include "rive/renderer.hpp"
#include "rive/scroll_event.hpp"
#include "rive/scripted/decoded_file.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rive
{
using editor_calls::GuestBytes;
using editor_calls::guestString;
using editor_calls::moduleText;

// Playback instances share a file's script VMs. Allow audio starts only
// during the playing view's call, including when it instances the root.
EditorViewHost::PlaybackScope::PlaybackScope(const EditorViewHost& view)
    : PlaybackScope(
          view,
          !view.m_playbackFiles.empty() && view.previewPlaying())
{}

EditorViewHost::PlaybackScope::PlaybackScope(
    const EditorViewHost& view,
    bool playing)
    : PlaybackScope(view.m_playbackFiles, playing)
{}

EditorViewHost::PlaybackScope::PlaybackScope(
    Span<const rcp<File>> files,
    bool playing)
    : m_files(playing ? files : Span<const rcp<File>>{})
{
  for (const auto& file : m_files)
  {
    scriptsPlaying(*file, true);
  }
}

EditorViewHost::PlaybackScope::~PlaybackScope()
{
  for (const auto& file : m_files)
  {
    scriptsPlaying(*file, false);
  }
}

namespace
{
const char* pointerMethod(int kind)
{
  switch ((ListenerType)kind)
  {
    case ListenerType::down:
      return "pointerDown";
    case ListenerType::up:
      return "pointerUp";
    case ListenerType::exit:
      return "pointerExit";
    default:
      return "pointerMove";
  }
}
} // namespace

EditorModule::EditorModule(std::unique_ptr<WasmScriptingVM> vm, Log log)
    : m_vm(std::move(vm))
    , m_log(std::move(log))
{}

EditorModule::~EditorModule()
{
  // Every view holds the module, so none is left; the VM goes before the
  // files its artboard instances came from.
  m_vm.reset();
}

void EditorModule::finishPlaybackFrames()
{
  // These files were imported directly, outside the editor VM's tree of
  // decoded files. Collect each build once even when several views share it.
  std::vector<rcp<File>> files;
  for (const auto* view : m_views)
  {
    for (const auto& file : view->m_playbackFiles)
    {
      if (std::find(files.begin(), files.end(), file) == files.end())
      {
        files.push_back(file);
      }
    }
  }
  for (const auto& file : files)
  {
    scriptsFrameBoundary(*file);
  }
}

void EditorModule::say(const std::string& line)
{
  if (m_log)
  {
    m_log(line);
  }
}

void EditorModule::file(rcp<File> file)
{
  m_file = std::move(file);
  if (m_vm == nullptr)
  {
    return;
  }
  m_vm->file(m_file.get());
  if (m_file != nullptr)
  {
    m_vm->viewModels(&m_file->viewModels());
  }
  for (EditorViewHost* view : m_views)
  {
    view->retryDeclinedArtboards();
  }
}

void EditorModule::designFile(rcp<File> file)
{
  m_designFile = std::move(file);
  m_vm->designFile(m_designFile.get());
}

void EditorModule::hostFile(rcp<File> file)
{
  // The last file outlives the views' hearing of the new one.
  const rcp<File> previous = std::move(m_hostFile);
  m_hostFile = std::move(file);
  if (m_vm == nullptr)
  {
    return;
  }
  m_vm->hostFile(m_hostFile.get());
  for (EditorViewHost* view : m_views)
  {
    view->hostFileChanged();
    view->retryDeclinedArtboards();
  }
}

std::string EditorModule::takeAux()
{
  if (m_vm == nullptr || !m_vm->hasExport("host_aux_take"))
  {
    return {};
  }
  return guestString(*m_vm, m_vm->callModule("host_aux_take", 0, nullptr));
}

void EditorModule::giveAux(const char* to, const std::string& state)
{
  if (state.empty() || m_vm == nullptr || !m_vm->hasExport(to))
  {
    return;
  }
  GuestBytes bytes(*m_vm, moduleText(*m_vm, state));
  uint32_t args[2] = {bytes.ptr, bytes.size};
  m_vm->callModule(to, 2, args);
}

void EditorModule::restoreAux(const std::string& state)
{
  giveAux("host_aux_restore", state);
}

void EditorModule::carryAux(const std::string& state)
{
  giveAux("host_aux_carry", state);
}

EditorViewHost::EditorViewHost(rcp<EditorModule> module)
    : m_module(std::move(module))
{
  if (m_module == nullptr)
  {
    return;
  }
  m_vm = m_module->vm();
  m_module->m_views.push_back(this);
}

EditorViewHost::EditorViewHost(std::unique_ptr<WasmScriptingVM> vm, Log log)
    : EditorViewHost(make_rcp<EditorModule>(std::move(vm), std::move(log)))
{}

EditorViewHost::~EditorViewHost()
{
  // A subject's viewClosed is gone by now; close drops the view itself.
  close();
  if (m_module != nullptr)
  {
    auto& views = m_module->m_views;
    views.erase(std::remove(views.begin(), views.end(), this), views.end());
  }
}

void EditorViewHost::say(const std::string& line)
{
  if (m_module != nullptr)
  {
    m_module->say(line);
  }
}

void EditorViewHost::file(rcp<File> file)
{
  if (m_module != nullptr)
  {
    m_module->file(std::move(file));
  }
}

void EditorViewHost::hostFile(rcp<File> file)
{
  if (m_module != nullptr)
  {
    m_module->hostFile(std::move(file));
  }
}

void EditorViewHost::surfaces(std::vector<std::string> names)
{
  m_surfaces = std::move(names);
}

int EditorViewHost::findContribution(
    const std::string& kind,
    const std::string& scriptId)
{
  if (m_vm == nullptr || !m_vm->hasExport("host_contribution_count"))
  {
    return -1;
  }
  const uint32_t count = m_vm->callModule(
      "host_contribution_count",
      0,
      nullptr);
  for (uint32_t i = 0; i < count; i++)
  {
    uint32_t args[1] = {i};
    if (guestString(
            *m_vm,
            m_vm->callModule("host_contribution_kind", 1, args)) != kind)
    {
      continue;
    }
    const std::string route = guestString(
        *m_vm,
        m_vm->callModule("host_contribution_name", 1, args));
    if (route == scriptId || route.rfind(scriptId + "#", 0) == 0)
    {
      return (int)i;
    }
  }
  return -1;
}

void EditorViewHost::handArtboards(
    const std::vector<std::string>& names,
    bool playing,
    const PreviewFiles& previews)
{
  if (m_vm == nullptr || m_module == nullptr ||
      !m_vm->hasExport("host_view_artboard"))
  {
    return;
  }
  auto hand = [&](const std::string& name, uint32_t handle) {
    if (handle == 0)
    {
      return;
    }
    GuestBytes text(*m_vm, moduleText(*m_vm, name));
    uint32_t args[3] = {text.ptr, text.size, handle};
    m_vm->callModule("host_view_artboard", 3, args);
  };
  // Live and frozen roots use the same audio gate and frame boundaries.
  auto preview = [&](File* from) -> uint32_t {
    if (from == nullptr)
    {
      return 0;
    }
    auto file = ref_rcp(from);
    PlaybackScope playback({&file, 1}, playing);
    const uint32_t handle = m_vm->previewArtboard(from);
    if (handle != 0 &&
        std::find(m_playbackFiles.begin(), m_playbackFiles.end(), file) ==
            m_playbackFiles.end())
    {
      m_playbackFiles.push_back(file);
    }
    return handle;
  };
  static const std::string kDesign = "core:";
  for (const std::string& name : names)
  {
    const bool design = name.compare(0, kDesign.size(), kDesign) == 0;
    File* from = design ? m_module->designFile() : m_module->file();
    // A file still to come, or a host with no design system.
    if (from == nullptr)
    {
      continue;
    }
    uint32_t handle;
    if (name == kMainArtboard)
    {
      handle = preview(from);
    }
    else
    {
      auto instance = from->artboardNamed(
          design ? name.substr(kDesign.size()) : name);
      if (instance == nullptr)
      {
        say("no artboard '" + name + "' in the " +
            (design ? "design system" : "module's file"));
        continue;
      }
      handle = m_vm->adoptArtboard(from, std::move(instance), design);
    }
    hand(name, handle);
  }
  for (const auto& entry : previews)
  {
    hand(entry.first, preview(entry.second));
  }
}

// For a module that asks (older modules do not, and take the pane to be the
// only one).
void EditorViewHost::sendSurfaces()
{
  if (m_vm == nullptr || m_surfaces.empty() ||
      !m_vm->hasExport("host_view_surfaces"))
  {
    return;
  }
  std::string names;
  for (const std::string& name : m_surfaces)
  {
    names += (names.empty() ? "" : "\n") + name;
  }
  GuestBytes list(*m_vm, moduleText(*m_vm, names));
  uint32_t args[2] = {list.ptr, list.size};
  m_vm->callModule("host_view_surfaces", 2, args);
}

void EditorViewHost::adoptView(int ref, const std::string& status)
{
  m_viewRef = ref;
  m_width = m_height = -1;
  if (ref == 0)
  {
    m_status = status;
  }
}

Vec2D EditorViewHost::measure(float width, float height)
{
  if (m_vm == nullptr || m_viewRef == 0 ||
      !m_vm->hasExport("host_view_measure") ||
      !m_vm->hasExport("host_view_measured_height"))
  {
    return Vec2D();
  }
  // The module measures in whole pixels (a module call carries cells).
  uint32_t args[3] = {
      (uint32_t)m_viewRef,
      (uint32_t)std::max(0.0f, std::ceil(width)),
      (uint32_t)std::max(0.0f, std::ceil(height))};
  const float measuredWidth = (float)(int32_t)m_vm->callModule(
      "host_view_measure",
      3,
      args);
  const float measuredHeight = (float)(int32_t)m_vm->callModule(
      "host_view_measured_height",
      0,
      nullptr);
  return Vec2D(measuredWidth, measuredHeight);
}

bool EditorViewHost::hitTest(Vec2D position)
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return false;
  }
  if (!m_vm->hasExport("host_view_hit_test"))
  {
    return true;
  }
  // A module call carries cells: thousandths of a pixel.
  uint32_t args[3] = {
      (uint32_t)m_viewRef,
      (uint32_t)(int32_t)std::lround(position.x * 1000.0f),
      (uint32_t)(int32_t)std::lround(position.y * 1000.0f)};
  return m_vm->callModule("host_view_hit_test", 3, args) != 0;
}

void EditorViewHost::resize(float width, float height)
{
  if (m_vm == nullptr || m_viewRef == 0 ||
      (width == m_width && height == m_height))
  {
    return;
  }
  m_width = width;
  m_height = height;
  PlaybackScope playback(*this);
  m_vm->callLayoutResize(nullptr, m_viewRef, Vec2D(width, height));
}

bool EditorViewHost::advance(float seconds)
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return false;
  }
  PlaybackScope playback(*this);
  return m_vm->callAdvance(nullptr, m_viewRef, seconds);
}

void EditorViewHost::draw(Renderer* renderer)
{
  if (m_vm == nullptr || m_viewRef == 0 || renderer == nullptr)
  {
    return;
  }
  PlaybackScope playback(*this);
  m_vm->callDraw(nullptr, m_viewRef, renderer);
}

bool EditorViewHost::pointer(
    int kind,
    int pointerId,
    Vec2D position,
    int button,
    uint32_t modifiers)
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return false;
  }
  HitResult hit = HitResult::none;
  PlaybackScope playback(*this);
  return m_vm->callPointerEvent(
      nullptr,
      m_viewRef,
      pointerMethod(kind),
      pointerId,
      position,
      (ListenerType)kind,
      0.0f,
      button,
      modifiers,
      &hit);
}

void EditorViewHost::scroll(int pointerId, Vec2D position, Vec2D delta)
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return;
  }
  ScrollEvent event;
  event.delta = delta;
  HitResult hit = HitResult::none;
  PlaybackScope playback(*this);
  m_vm->callScrollEvent(
      nullptr,
      m_viewRef,
      pointerId,
      position,
      event,
      0.0f,
      &hit);
}

bool EditorViewHost::key(int key, int modifiers, bool isPressed, bool isRepeat)
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return false;
  }
  PlaybackScope playback(*this);
  return m_vm->callKeyboardEvent(
      nullptr,
      m_viewRef,
      static_cast<Key>(key),
      static_cast<KeyModifiers>(modifiers),
      isPressed,
      isRepeat);
}

void EditorViewHost::text(const std::string& utf8)
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return;
  }
  PlaybackScope playback(*this);
  m_vm->callTextEvent(nullptr, m_viewRef, utf8);
}

bool EditorViewHost::takeEditOps(std::string& label, std::vector<EditOp>& ops)
{
  ops.clear();
  if (m_vm == nullptr || m_viewRef == 0 || m_editPending)
  {
    return false;
  }
  uint32_t refArgs[1] = {(uint32_t)m_viewRef};
  const uint32_t count = m_vm->callModule("host_view_edit_count", 1, refArgs);
  if (count == 0)
  {
    return false;
  }
  label = guestString(
      *m_vm,
      m_vm->callModule("host_view_edit_label", 1, refArgs));
  ops.resize(count);
  for (uint32_t i = 0; i < count; i++)
  {
    EditOp& op = ops[i];
    uint32_t opArgs[3] = {(uint32_t)m_viewRef, i, 0};
    op.kind = (int)m_vm->callModule("host_view_edit_kind", 2, opArgs);
    for (uint32_t which = 0; which < 4; which++)
    {
      opArgs[2] = which;
      op.ints[which] = (int)m_vm->callModule("host_view_edit_int", 3, opArgs);
    }
    op.text = guestString(
        *m_vm,
        m_vm->callModule("host_view_edit_text", 2, opArgs));
  }
  m_editPending = true;
  return true;
}

void EditorViewHost::editDone(bool applied)
{
  if (!m_editPending)
  {
    return;
  }
  m_editPending = false;
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return;
  }
  uint32_t args[2] = {(uint32_t)m_viewRef, applied ? 1u : 0u};
  m_vm->callModule("host_view_edit_done", 2, args);
}

void EditorViewHost::editCreated(
    const std::string& editId,
    const std::string& id)
{
  if (!m_editPending || m_vm == nullptr || m_viewRef == 0 ||
      !m_vm->hasExport("host_view_edit_created"))
  {
    return;
  }
  GuestBytes bytes(*m_vm, moduleText(*m_vm, editId + "\n" + id));
  uint32_t args[3] = {(uint32_t)m_viewRef, bytes.ptr, bytes.size};
  m_vm->callModule("host_view_edit_created", 3, args);
}

void EditorViewHost::tick()
{
  if (m_vm == nullptr || m_viewRef == 0 ||
      !m_vm->hasExport("host_view_take_artboard_request"))
  {
    return;
  }
  uint32_t refArgs[1] = {(uint32_t)m_viewRef};
  for (int guard = 0; guard < 16; guard++)
  {
    const std::string name = guestString(
        *m_vm,
        m_vm->callModule("host_view_take_artboard_request", 1, refArgs));
    if (name.empty())
    {
      return;
    }
    answerArtboardRequest(name);
  }
}

// An artboard the view asked for by name (EditorContext.hostArtboard): the
// edited file's artboard of that name first, then the view's own, instanced
// and handed over, or a declined request (handle 0) remembered for when a
// later file has it.
void EditorViewHost::answerArtboardRequest(const std::string& name)
{
  if (m_vm == nullptr || m_viewRef == 0 ||
      !m_vm->hasExport("host_view_artboard_ready"))
  {
    return;
  }
  uint32_t handle = 0;
  for (File* file : {m_module->hostFile(), m_module->file()})
  {
    if (file == nullptr || handle != 0)
    {
      continue;
    }
    if (auto instance = file->artboardNamed(name))
    {
      handle = m_vm->adoptArtboard(file, std::move(instance));
    }
  }
  if (handle == 0)
  {
    say("no artboard '" + name + "' in this file yet");
    if (std::find(
            m_declinedArtboards.begin(),
            m_declinedArtboards.end(),
            name) == m_declinedArtboards.end())
    {
      m_declinedArtboards.push_back(name);
    }
  }
  GuestBytes text(*m_vm, moduleText(*m_vm, name));
  uint32_t args[4] = {(uint32_t)m_viewRef, text.ptr, text.size, handle};
  m_vm->callModule("host_view_artboard_ready", 4, args);
}

void EditorViewHost::hostFileChanged()
{
  if (m_viewRef != 0)
  {
    uint32_t args[1] = {(uint32_t)m_viewRef};
    m_vm->callModule("host_view_host_file_changed", 1, args);
  }
}

void EditorViewHost::retryDeclinedArtboards()
{
  std::vector<std::string> names;
  names.swap(m_declinedArtboards);
  for (const std::string& name : names)
  {
    answerArtboardRequest(name);
  }
}

bool EditorViewHost::takeRedraw()
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return false;
  }
  uint32_t args[1] = {(uint32_t)m_viewRef};
  return m_vm->callModule("host_view_take_redraw", 1, args) != 0;
}

std::string EditorViewHost::takeUrl()
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return {};
  }
  uint32_t args[1] = {(uint32_t)m_viewRef};
  return guestString(*m_vm, m_vm->callModule("host_view_take_url", 1, args));
}

bool EditorViewHost::takeCopy(std::string& text)
{
  if (m_vm == nullptr || m_viewRef == 0 ||
      !m_vm->hasExport("host_view_take_copy"))
  {
    return false;
  }
  uint32_t args[1] = {(uint32_t)m_viewRef};
  const uint32_t ptr = m_vm->callModule("host_view_take_copy", 1, args);
  if (ptr == 0)
  {
    return false;
  }
  text = guestString(*m_vm, ptr);
  return true;
}

bool EditorViewHost::takeSelect(std::string& ids)
{
  if (m_vm == nullptr || m_viewRef == 0 ||
      !m_vm->hasExport("host_view_take_select"))
  {
    return false;
  }
  uint32_t args[1] = {(uint32_t)m_viewRef};
  const uint32_t ptr = m_vm->callModule("host_view_take_select", 1, args);
  if (ptr == 0)
  {
    return false;
  }
  ids = guestString(*m_vm, ptr);
  return true;
}

bool EditorViewHost::takePasteRequest()
{
  if (m_vm == nullptr || m_viewRef == 0 ||
      !m_vm->hasExport("host_view_take_paste"))
  {
    return false;
  }
  uint32_t args[1] = {(uint32_t)m_viewRef};
  return m_vm->callModule("host_view_take_paste", 1, args) != 0;
}

bool EditorViewHost::takeCursor(std::string& name)
{
  if (m_vm == nullptr || m_viewRef == 0 ||
      !m_vm->hasExport("host_view_take_cursor"))
  {
    return false;
  }
  uint32_t args[1] = {(uint32_t)m_viewRef};
  const uint32_t ptr = m_vm->callModule("host_view_take_cursor", 1, args);
  if (ptr == 0)
  {
    return false;
  }
  name = guestString(*m_vm, ptr);
  return true;
}

void EditorViewHost::pasted(const std::string& text)
{
  if (m_vm == nullptr || m_viewRef == 0 || !m_vm->hasExport("host_view_pasted"))
  {
    return;
  }
  GuestBytes bytes(*m_vm, moduleText(*m_vm, text));
  uint32_t args[3] = {(uint32_t)m_viewRef, bytes.ptr, bytes.size};
  m_vm->callModule("host_view_pasted", 3, args);
}

bool EditorViewHost::previewPlaying() const
{
  if (m_vm == nullptr || m_viewRef == 0 || m_vm->poisoned())
  {
    return false;
  }
  if (!m_vm->hasExport("host_view_preview_playing"))
  {
    return true;
  }
  uint32_t args[1] = {(uint32_t)m_viewRef};
  return m_vm->callModule("host_view_preview_playing", 1, args) != 0;
}

std::string EditorViewHost::keep()
{
  if (m_vm == nullptr || m_viewRef == 0 || !m_vm->hasExport("host_view_keep"))
  {
    return "";
  }
  uint32_t args[1] = {(uint32_t)m_viewRef};
  const uint32_t ptr = m_vm->callModule("host_view_keep", 1, args);
  return ptr == 0 ? "" : guestString(*m_vm, ptr);
}

void EditorViewHost::kept(const std::string& state)
{
  if (state.empty() || m_vm == nullptr || m_viewRef == 0 ||
      !m_vm->hasExport("host_view_kept"))
  {
    return;
  }
  GuestBytes bytes(*m_vm, moduleText(*m_vm, state));
  uint32_t args[3] = {(uint32_t)m_viewRef, bytes.ptr, bytes.size};
  m_vm->callModule("host_view_kept", 3, args);
}

bool EditorViewHost::Field::hasHint(const std::string& key) const
{
  for (const auto& entry : hints)
  {
    if (entry.first == key)
    {
      return true;
    }
  }
  return false;
}

std::string EditorViewHost::Field::hint(const std::string& key) const
{
  for (const auto& entry : hints)
  {
    if (entry.first == key)
    {
      return entry.second;
    }
  }
  return {};
}

std::vector<EditorViewHost::Field> EditorViewHost::fields()
{
  std::vector<Field> out;
  if (m_vm == nullptr || m_viewRef == 0 ||
      !m_vm->hasExport("host_view_section_fields"))
  {
    return out;
  }
  uint32_t refArgs[1] = {(uint32_t)m_viewRef};
  const int count = (int32_t)m_vm->callModule(
      "host_view_section_fields",
      1,
      refArgs);
  for (int i = 0; i < count; i++)
  {
    Field field;
    uint32_t textArgs[3] = {(uint32_t)m_viewRef, (uint32_t)i, 0};
    auto text = [&](uint32_t which) {
      textArgs[2] = which;
      return guestString(
          *m_vm,
          m_vm->callModule("host_view_section_field_text", 3, textArgs));
    };
    field.name = text(0);
    field.type = text(1);
    field.label = text(2);
    uint32_t fieldArgs[2] = {(uint32_t)m_viewRef, (uint32_t)i};
    const int hintCount = (int32_t)m_vm->callModule(
        "host_view_section_hint_count",
        2,
        fieldArgs);
    for (int h = 0; h < hintCount; h++)
    {
      uint32_t hintArgs[4] = {(uint32_t)m_viewRef, (uint32_t)i, (uint32_t)h, 0};
      std::string key = guestString(
          *m_vm,
          m_vm->callModule("host_view_section_hint", 4, hintArgs));
      hintArgs[3] = 1;
      std::string value = guestString(
          *m_vm,
          m_vm->callModule("host_view_section_hint", 4, hintArgs));
      field.hints.emplace_back(std::move(key), std::move(value));
    }
    const uint32_t binding = m_vm->callModule(
        "host_view_section_bound",
        2,
        fieldArgs);
    field.bound = binding != 0;
    field.writable = binding == 2;
    out.push_back(std::move(field));
  }
  return out;
}

int EditorViewHost::fieldsVersion()
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return 0;
  }
  uint32_t args[1] = {(uint32_t)m_viewRef};
  return (int32_t)m_vm->callModule("host_view_section_fields_version", 1, args);
}

// A number crosses in 8 bytes of module memory: a module call carries cells.
double EditorViewHost::fieldValue(int index)
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return 0;
  }
  uint32_t args[2] = {(uint32_t)m_viewRef, (uint32_t)index};
  const uint32_t at = m_vm->callModule("host_view_section_value", 2, args);
  const void* bytes = at == 0 ? nullptr : m_vm->resolveModulePtr(at, 8);
  double value = 0;
  if (bytes != nullptr)
  {
    std::memcpy(&value, bytes, sizeof(value));
  }
  return value;
}

std::string EditorViewHost::fieldText(int index)
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return {};
  }
  uint32_t args[2] = {(uint32_t)m_viewRef, (uint32_t)index};
  return guestString(
      *m_vm,
      m_vm->callModule("host_view_section_text", 2, args));
}

void EditorViewHost::setField(int index, double value)
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return;
  }
  GuestBytes slot(
      *m_vm,
      std::string(reinterpret_cast<const char*>(&value), sizeof(value)));
  uint32_t args[3] = {(uint32_t)m_viewRef, (uint32_t)index, slot.ptr};
  m_vm->callModule("host_view_section_set", 3, args);
}

void EditorViewHost::setFieldText(int index, const std::string& text)
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return;
  }
  GuestBytes bytes(*m_vm, moduleText(*m_vm, text));
  uint32_t args[4] =
      {(uint32_t)m_viewRef, (uint32_t)index, bytes.ptr, bytes.size};
  m_vm->callModule("host_view_section_set_text", 4, args);
}

void EditorViewHost::fieldGesture(int index, Gesture phase)
{
  if (m_vm == nullptr || m_viewRef == 0)
  {
    return;
  }
  uint32_t args[3] = {(uint32_t)m_viewRef, (uint32_t)index, (uint32_t)phase};
  m_vm->callModule("host_view_section_gesture", 3, args);
}

void EditorViewHost::close()
{
  if (m_vm != nullptr && m_viewRef != 0)
  {
    uint32_t args[1] = {(uint32_t)m_viewRef};
    m_vm->callModule("host_view_dispose", 1, args);
    m_vm->releaseRef(m_viewRef);
  }
  // Disposal can be the last call on a build, outside the frame loop.
  for (const auto& file : m_playbackFiles)
  {
    scriptsFrameBoundary(*file);
  }
  m_playbackFiles.clear();
  m_viewRef = 0;
  m_width = m_height = -1;
  m_editPending = false;
  m_declinedArtboards.clear();
  viewClosed();
}
} // namespace rive

#endif
