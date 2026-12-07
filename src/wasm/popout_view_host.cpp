#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/wasm/popout_view_host.hpp"

#include "editor_module_calls.hpp"

#include "rive/wasm/wasm_scripting_vm.hpp"

namespace rive
{
using editor_calls::GuestBytes;
using editor_calls::moduleText;

PopoutViewHost::~PopoutViewHost() { close(); }

bool PopoutViewHost::open(const EditorViewHost& owner, const std::string& name)
{
  close();
  m_status.clear();
  if (m_vm == nullptr)
  {
    m_status = "no editor module";
    return false;
  }
  if (owner.m_module != m_module || owner.m_viewRef == 0)
  {
    m_status = "the view that opens a popout must be open on its module";
    return false;
  }
  // A plugin built before popouts has no export to make one.
  if (!m_vm->hasExport("host_popout_view_create"))
  {
    m_status = "the editor module predates popouts";
    return false;
  }
  sendSurfaces();
  GuestBytes text(*m_vm, moduleText(*m_vm, name));
  uint32_t args[4] = {(uint32_t)owner.m_viewRef, text.ptr, text.size, 0u};
  adoptView(
      (int)m_vm->callModule("host_popout_view_create", 4, args),
      "the view has no popout " + name);
  return hasView();
}

Vec2D PopoutViewHost::canvasSize()
{
  if (m_vm == nullptr || !hasView() || !m_vm->hasExport("host_popout_canvas"))
  {
    return Vec2D();
  }
  uint32_t args[1] = {(uint32_t)viewRef()};
  const float width = (float)(int32_t)
                          m_vm->callModule("host_popout_canvas", 1, args);
  const float height = (float)(int32_t)m_vm->callModule(
      "host_view_measured_height",
      0,
      nullptr);
  return Vec2D(width, height);
}

bool PopoutViewHost::takeCloseRequest()
{
  if (m_vm == nullptr || !hasView() ||
      !m_vm->hasExport("host_popout_take_close"))
  {
    return false;
  }
  uint32_t args[1] = {(uint32_t)viewRef()};
  return m_vm->callModule("host_popout_take_close", 1, args) != 0;
}

void PopoutViewHost::closeFor(const std::string& reason)
{
  if (m_vm != nullptr && hasView() && m_vm->hasExport("host_popout_closing"))
  {
    GuestBytes text(*m_vm, moduleText(*m_vm, reason));
    uint32_t args[3] = {(uint32_t)viewRef(), text.ptr, text.size};
    m_vm->callModule("host_popout_closing", 3, args);
  }
  close();
}
} // namespace rive

#endif
