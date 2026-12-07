#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/wasm/stage_view_host.hpp"

#include "editor_module_calls.hpp"

#include "rive/wasm/wasm_scripting_vm.hpp"

namespace rive
{
using editor_calls::GuestBytes;
using editor_calls::moduleText;

StageViewHost::~StageViewHost() { close(); }

bool StageViewHost::open(
    const std::string& overlayScriptId,
    const State& state,
    const std::vector<std::string>& artboards)
{
  close();
  m_status.clear();
  if (m_vm == nullptr)
  {
    m_status = "no editor module";
    return false;
  }
  const int index = findContribution("overlay", overlayScriptId);
  if (index < 0)
  {
    m_status = "the editor module registers no overlay " + overlayScriptId;
    return false;
  }
  handArtboards(artboards);
  sendSurfaces();
  sendState(m_vm, state);
  uint32_t args[2] = {(uint32_t)index, 0u};
  adoptView(
      (int)m_vm->callModule("host_stage_view_create", 2, args),
      "the overlay declined the stage");
  return hasView();
}

void StageViewHost::state(const State& state)
{
  if (m_vm == nullptr || !hasView())
  {
    return;
  }
  sendState(m_vm, state);
  uint32_t args[1] = {(uint32_t)viewRef()};
  m_vm->callModule("host_stage_view_changed", 1, args);
}

// The numbers cross in module memory, 8 bytes each.
void StageViewHost::sendState(WasmScriptingVM* vm, const State& state)
{
  if (vm == nullptr)
  {
    return;
  }
  WasmScriptingVM* m_vm = vm;
  GuestBytes artboard(*m_vm, moduleText(*m_vm, state.artboard));
  GuestBytes animation(*m_vm, moduleText(*m_vm, state.animation));
  const double numbers[6] = {
      state.time,
      state.fps,
      state.x,
      state.y,
      state.zoom,
      state.playing ? 1.0 : 0.0,
  };
  GuestBytes values(
      *m_vm,
      std::string(reinterpret_cast<const char*>(numbers), sizeof(numbers)));
  uint32_t args[5] =
      {artboard.ptr, artboard.size, animation.ptr, animation.size, values.ptr};
  m_vm->callModule("host_stage_set", 5, args);
}
} // namespace rive

#endif
