#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/wasm/object_view_host.hpp"

#include "editor_module_calls.hpp"

#include "rive/wasm/wasm_scripting_vm.hpp"

#include <cstdlib>

namespace rive
{
using editor_calls::GuestBytes;
using editor_calls::guestString;
using editor_calls::moduleText;

ObjectViewHost::~ObjectViewHost() { close(); }

void ObjectViewHost::sendFile(const std::vector<Object>& file)
{
  sendObjects(file);
  m_vm->callModule("host_object_file", 0, nullptr);
}

void ObjectViewHost::setSelected(const std::vector<std::string>& ids)
{
  m_selected.clear();
  for (const std::string& id : ids)
  {
    if (!m_selected.empty())
    {
      m_selected += '\n';
    }
    m_selected += id;
  }
  m_selectedPending = true;
}

// A module built before Selection.selected has no export to take them.
void ObjectViewHost::sendSelected()
{
  if (!m_selectedPending)
  {
    return;
  }
  m_selectedPending = false;
  if (!m_vm->hasExport("host_object_selected"))
  {
    return;
  }
  GuestBytes ids(*m_vm, moduleText(*m_vm, m_selected));
  uint32_t args[2] = {ids.ptr, ids.size};
  m_vm->callModule("host_object_selected", 2, args);
}

bool ObjectViewHost::open(
    const std::string& inspectorScriptId,
    std::vector<Object> objects,
    const std::vector<std::string>& artboards,
    const std::vector<Object>* file)
{
  close();
  m_status.clear();
  m_objects = std::move(objects);
  if (m_vm == nullptr)
  {
    m_status = "no editor module";
    return false;
  }
  const int index = findContribution("inspector", inspectorScriptId);
  if (index < 0)
  {
    m_status = "the editor module registers no inspector " + inspectorScriptId;
    return false;
  }
  handArtboards(artboards);
  sendSurfaces();
  if (file != nullptr)
  {
    sendFile(*file);
  }
  sendObjects(m_objects);
  sendSelected();
  uint32_t args[2] = {(uint32_t)index, 0u};
  adoptView(
      (int)m_vm->callModule("host_object_view_create", 2, args),
      "the inspector shows no section for these objects");
  return hasView();
}

bool ObjectViewHost::openCommand(
    const std::string& commandScriptId,
    std::vector<Object> objects,
    const std::vector<std::string>& artboards,
    const Timeline* timeline,
    const ActiveArtboard* artboard,
    const std::vector<Object>& file)
{
  close();
  m_status.clear();
  m_objects = std::move(objects);
  if (m_vm == nullptr)
  {
    m_status = "no editor module";
    return false;
  }
  const int index = findContribution("command", commandScriptId);
  if (index < 0)
  {
    m_status = "the editor module registers no command " + commandScriptId;
    return false;
  }
  handArtboards(artboards);
  sendSurfaces();
  if (!file.empty())
  {
    sendFile(file);
  }
  sendObjects(m_objects);
  sendSelected();
  if (timeline != nullptr)
  {
    GuestBytes name(*m_vm, moduleText(*m_vm, timeline->name));
    const double numbers[3] = {
        timeline->fps,
        (double)timeline->duration,
        timeline->frame,
    };
    GuestBytes values(
        *m_vm,
        std::string(reinterpret_cast<const char*>(numbers), sizeof(numbers)));
    uint32_t timelineArgs[3] = {name.ptr, name.size, values.ptr};
    m_vm->callModule("host_timeline", 3, timelineArgs);
  }
  if (artboard != nullptr)
  {
    sendArtboard(*artboard);
  }
  uint32_t args[2] = {(uint32_t)index, 0u};
  adoptView(
      (int)m_vm->callModule("host_command_open", 2, args),
      "the command did not open");
  return hasView();
}

bool ObjectViewHost::openPanel(
    const std::string& panelScriptId,
    const std::vector<std::string>& artboards,
    bool playing,
    const PreviewFiles& previews)
{
  close();
  m_status.clear();
  m_objects.clear();
  if (m_vm == nullptr)
  {
    m_status = "no editor module";
    return false;
  }
  const int index = findContribution("panel", panelScriptId);
  if (index < 0)
  {
    m_status = "the editor module registers no panel " + panelScriptId;
    return false;
  }
  handArtboards(artboards, playing, previews);
  PlaybackScope playback(*this, playing);
  sendSurfaces();
  uint32_t args[2] = {(uint32_t)index, 0u};
  adoptView(
      (int)m_vm->callModule("host_panel_view_create", 2, args),
      "the panel shows nothing");
  return hasView();
}

void ObjectViewHost::runCommand()
{
  if (m_vm != nullptr && hasView())
  {
    uint32_t args[1] = {(uint32_t)viewRef()};
    m_vm->callModule("host_command_run", 1, args);
  }
}

bool ObjectViewHost::takeWindowRequest(std::string& request)
{
  if (m_vm == nullptr || !hasView() ||
      !m_vm->hasExport("host_command_take_window"))
  {
    return false;
  }
  uint32_t args[1] = {(uint32_t)viewRef()};
  const uint32_t ptr = m_vm->callModule("host_command_take_window", 1, args);
  if (ptr == 0)
  {
    return false;
  }
  request = guestString(*m_vm, ptr);
  return true;
}

void ObjectViewHost::sendArtboard(const ActiveArtboard& artboard)
{
  GuestBytes id(*m_vm, moduleText(*m_vm, artboard.id));
  GuestBytes name(*m_vm, moduleText(*m_vm, artboard.name));
  GuestBytes values(
      *m_vm,
      std::string(
          reinterpret_cast<const char*>(artboard.bounds),
          sizeof(artboard.bounds)));
  uint32_t artboardArgs[5] = {
      id.ptr,
      id.size,
      name.ptr,
      name.size,
      values.ptr,
  };
  m_vm->callModule("host_artboard", 5, artboardArgs);
}

bool ObjectViewHost::openTool(
    const std::string& toolScriptId,
    std::vector<Object> objects,
    const std::vector<std::string>& artboards,
    const ActiveArtboard* artboard,
    const StageViewHost::State& stage)
{
  close();
  m_status.clear();
  m_objects = std::move(objects);
  if (m_vm == nullptr)
  {
    m_status = "no editor module";
    return false;
  }
  if (!m_vm->hasExport("host_tool_view_create"))
  {
    m_status = "the editor module predates tools";
    return false;
  }
  const int index = findContribution("tool", toolScriptId);
  if (index < 0)
  {
    m_status = "the editor module registers no tool " + toolScriptId;
    return false;
  }
  handArtboards(artboards);
  sendSurfaces();
  sendObjects(m_objects);
  sendSelected();
  if (artboard != nullptr)
  {
    sendArtboard(*artboard);
  }
  StageViewHost::sendState(m_vm, stage);
  uint32_t args[2] = {(uint32_t)index, 0u};
  adoptView(
      (int)m_vm->callModule("host_tool_view_create", 2, args),
      "the tool declined");
  return hasView();
}

void ObjectViewHost::setStage(const StageViewHost::State& stage)
{
  if (m_vm == nullptr || !hasView())
  {
    return;
  }
  StageViewHost::sendState(m_vm, stage);
  uint32_t args[1] = {(uint32_t)viewRef()};
  m_vm->callModule("host_stage_view_changed", 1, args);
}

bool ObjectViewHost::takeToolEnd()
{
  if (m_vm == nullptr || !hasView() || !m_vm->hasExport("host_tool_take_end"))
  {
    return false;
  }
  uint32_t args[1] = {(uint32_t)viewRef()};
  return m_vm->callModule("host_tool_take_end", 1, args) != 0;
}

void ObjectViewHost::toolDeactivated()
{
  if (m_vm == nullptr || !hasView() ||
      !m_vm->hasExport("host_tool_deactivated"))
  {
    return;
  }
  uint32_t args[1] = {(uint32_t)viewRef()};
  m_vm->callModule("host_tool_deactivated", 1, args);
}

double ObjectViewHost::toolPickRadius()
{
  if (m_vm == nullptr || !hasView() ||
      !m_vm->hasExport("host_tool_pick_radius"))
  {
    return 0;
  }
  uint32_t args[1] = {(uint32_t)viewRef()};
  const int32_t milli = (int32_t)
                            m_vm->callModule("host_tool_pick_radius", 1, args);
  return milli > 0 ? milli / 1000.0 : 0;
}

void ObjectViewHost::toolHitsBegin()
{
  if (m_vm == nullptr || !hasView() || !m_vm->hasExport("host_tool_hit"))
  {
    return;
  }
  uint32_t args[1] = {(uint32_t)viewRef()};
  m_vm->callModule("host_tool_hits_begin", 1, args);
}

void ObjectViewHost::toolHit(
    const std::string& id,
    int kind,
    int part,
    double distance)
{
  if (m_vm == nullptr || !hasView() || !m_vm->hasExport("host_tool_hit"))
  {
    return;
  }
  GuestBytes text(*m_vm, moduleText(*m_vm, id));
  GuestBytes value(
      *m_vm,
      std::string(reinterpret_cast<const char*>(&distance), sizeof(distance)));
  uint32_t args[6] = {
      (uint32_t)viewRef(),
      text.ptr,
      text.size,
      (uint32_t)kind,
      (uint32_t)part,
      value.ptr,
  };
  m_vm->callModule("host_tool_hit", 6, args);
}

uint32_t ObjectViewHost::toolInput()
{
  if (m_vm == nullptr || !hasView() || !m_vm->hasExport("host_tool_input"))
  {
    return 0;
  }
  uint32_t args[1] = {(uint32_t)viewRef()};
  return m_vm->callModule("host_tool_input", 1, args);
}

bool ObjectViewHost::toolSnaps()
{
  if (m_vm == nullptr || !hasView() || !m_vm->hasExport("host_tool_snaps"))
  {
    return false;
  }
  uint32_t args[1] = {(uint32_t)viewRef()};
  return m_vm->callModule("host_tool_snaps", 1, args) != 0;
}

void ObjectViewHost::toolSnap(double x, double y)
{
  if (m_vm == nullptr || !hasView() || !m_vm->hasExport("host_tool_snap"))
  {
    return;
  }
  const double values[2] = {x, y};
  GuestBytes bytes(
      *m_vm,
      std::string(reinterpret_cast<const char*>(values), sizeof(values)));
  uint32_t args[2] = {(uint32_t)viewRef(), bytes.ptr};
  m_vm->callModule("host_tool_snap", 2, args);
}

bool ObjectViewHost::takeToolSnapFrom(double& x, double& y)
{
  if (m_vm == nullptr || !hasView() ||
      !m_vm->hasExport("host_tool_take_snap_from"))
  {
    return false;
  }
  uint32_t args[1] = {(uint32_t)viewRef()};
  const uint32_t ptr = m_vm->callModule("host_tool_take_snap_from", 1, args);
  if (ptr == 0)
  {
    return false;
  }
  const std::string text = guestString(*m_vm, ptr);
  char* end = nullptr;
  x = std::strtod(text.c_str(), &end);
  y = std::strtod(end, nullptr);
  return true;
}

void ObjectViewHost::setObjects(
    std::vector<Object> objects,
    const std::vector<Object>* file)
{
  m_objects = std::move(objects);
  if (m_vm == nullptr || !hasView())
  {
    return;
  }
  if (file != nullptr)
  {
    sendFile(*file);
  }
  sendObjects(m_objects);
  sendSelected();
  uint32_t args[1] = {(uint32_t)viewRef()};
  m_vm->callModule("host_object_view_changed", 1, args);
}

// One call per object and per property (a call carries eight cells), after a
// begin. The module holds the set until a view takes it.
void ObjectViewHost::sendObjects(const std::vector<Object>& objects)
{
  m_vm->callModule("host_object_begin", 0, nullptr);
  for (const Object& object : objects)
  {
    GuestBytes id(*m_vm, moduleText(*m_vm, object.id));
    GuestBytes type(*m_vm, moduleText(*m_vm, object.type));
    uint32_t objectArgs[4] = {id.ptr, id.size, type.ptr, type.size};
    m_vm->callModule("host_object_add", 4, objectArgs);
    if (!object.parent.empty())
    {
      GuestBytes parent(*m_vm, moduleText(*m_vm, object.parent));
      uint32_t parentArgs[2] = {parent.ptr, parent.size};
      m_vm->callModule("host_object_parent", 2, parentArgs);
    }
    auto sendKey = [&](const Key& key, const char* keyExport) {
      GuestBytes property(*m_vm, moduleText(*m_vm, key.property));
      GuestBytes interpolation(*m_vm, moduleText(*m_vm, key.interpolation));
      const double numbers[2] = {(double)key.frame, key.value};
      GuestBytes values(
          *m_vm,
          std::string(reinterpret_cast<const char*>(numbers), sizeof(numbers)));
      uint32_t keyArgs[5] = {
          property.ptr,
          property.size,
          interpolation.ptr,
          interpolation.size,
          values.ptr,
      };
      m_vm->callModule(keyExport, 5, keyArgs);
    };
    for (const Key& key : object.keys)
    {
      sendKey(key, "host_object_key");
    }
    if (object.hasBounds)
    {
      GuestBytes bounds(
          *m_vm,
          std::string(
              reinterpret_cast<const char*>(object.bounds),
              sizeof(object.bounds)));
      uint32_t boundsArgs[1] = {bounds.ptr};
      m_vm->callModule("host_object_bounds", 1, boundsArgs);
    }
    // A plugin built before these has no exports to take them.
    if (!object.script.empty() && m_vm->hasExport("host_object_script"))
    {
      GuestBytes script(*m_vm, moduleText(*m_vm, object.script));
      uint32_t scriptArgs[2] = {script.ptr, script.size};
      m_vm->callModule("host_object_script", 2, scriptArgs);
    }
    auto send = [&](const std::vector<Property>& properties,
                    const char* numberExport,
                    const char* textExport) {
      for (const Property& property : properties)
      {
        GuestBytes name(*m_vm, moduleText(*m_vm, property.name));
        if (property.isText)
        {
          GuestBytes text(*m_vm, moduleText(*m_vm, property.text));
          uint32_t args[4] = {name.ptr, name.size, text.ptr, text.size};
          m_vm->callModule(textExport, 4, args);
          continue;
        }
        // A number crosses in 8 bytes of module memory.
        GuestBytes slot(
            *m_vm,
            std::string(
                reinterpret_cast<const char*>(&property.number),
                sizeof(property.number)));
        uint32_t args[3] = {name.ptr, name.size, slot.ptr};
        m_vm->callModule(numberExport, 3, args);
      }
    };
    if (!object.inputs.empty() && m_vm->hasExport("host_object_input_number"))
    {
      send(object.inputs, "host_object_input_number", "host_object_input_text");
    }
    auto sendBinds = [&](const std::vector<Property>& binds,
                         const char* bindExport) {
      if (binds.empty() || !m_vm->hasExport(bindExport))
      {
        return;
      }
      for (const Property& bind : binds)
      {
        GuestBytes name(*m_vm, moduleText(*m_vm, bind.name));
        GuestBytes path(*m_vm, moduleText(*m_vm, bind.text));
        uint32_t args[4] = {name.ptr, name.size, path.ptr, path.size};
        m_vm->callModule(bindExport, 4, args);
      }
    };
    sendBinds(object.binds, "host_object_bind");
    sendBinds(object.inputBinds, "host_object_input_bind");
    if (!object.inputKeys.empty() && m_vm->hasExport("host_object_input_key"))
    {
      for (const Key& key : object.inputKeys)
      {
        sendKey(key, "host_object_input_key");
      }
    }
    send(object.properties, "host_object_number", "host_object_text");
  }
}

// An operation's text is the object's id, the property's name and the value
// on lines of their own; a string value keeps any lines of its own. A move's
// or moveTo's is the id and two numbers, and a create's or a reparent's value
// is a parent. A scripted create names its script where a create names a
// type, and an input's name is the input's. A bind's value is a view model
// path, and an unbind's is empty.
bool ObjectViewHost::takeEdit(Edit& out)
{
  std::vector<EditOp> ops;
  if (!takeEditOps(out.label, ops))
  {
    return false;
  }
  out.changes.clear();
  out.valid = true;
  for (const EditOp& op : ops)
  {
    const size_t idEnd = op.text.find('\n');
    const size_t nameEnd = idEnd == std::string::npos
                               ? std::string::npos
                               : op.text.find('\n', idEnd + 1);
    if (nameEnd == std::string::npos || op.kind < 0 || op.kind > 20)
    {
      out.valid = false;
      break;
    }
    Change change;
    change.objectId = op.text.substr(0, idEnd);
    if (op.kind == 2 || op.kind == 6)
    {
      change.kind = op.kind == 2 ? ChangeKind::move : ChangeKind::moveTo;
      change.x = std::strtod(
          op.text.substr(idEnd + 1, nameEnd).c_str(),
          nullptr);
      change.y = std::strtod(op.text.substr(nameEnd + 1).c_str(), nullptr);
      out.changes.push_back(std::move(change));
      continue;
    }
    change.property.name = op.text.substr(idEnd + 1, nameEnd - idEnd - 1);
    const std::string value = op.text.substr(nameEnd + 1);
    change.property.isText = op.kind != 0 && op.kind != 10;
    if (op.kind >= 3)
    {
      change.kind = op.kind == 3    ? ChangeKind::create
                    : op.kind == 4  ? ChangeKind::remove
                    : op.kind == 5  ? ChangeKind::reparent
                    : op.kind == 7  ? ChangeKind::key
                    : op.kind == 8  ? ChangeKind::unkey
                    : op.kind == 9  ? ChangeKind::createScripted
                    : op.kind <= 11 ? ChangeKind::input
                    : op.kind == 12 ? ChangeKind::bind
                    : op.kind == 13 ? ChangeKind::unbind
                    : op.kind == 14 ? ChangeKind::inputBytes
                    : op.kind == 15 ? ChangeKind::record
                    : op.kind == 16 ? ChangeKind::inputKey
                    : op.kind == 17 ? ChangeKind::inputUnkey
                    : op.kind == 18 ? ChangeKind::inputBind
                    : op.kind == 19 ? ChangeKind::inputUnbind
                                    : ChangeKind::copy;
    }
    if (change.property.isText)
    {
      change.property.text = value;
    }
    else
    {
      change.property.number = std::strtod(value.c_str(), nullptr);
    }
    out.changes.push_back(std::move(change));
  }
  return true;
}
} // namespace rive

#endif
