#ifndef _RIVE_WASM_STAGE_VIEW_HOST_HPP_
#define _RIVE_WASM_STAGE_VIEW_HOST_HPP_

#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/wasm/editor_view_host.hpp"

#include <string>
#include <vector>

namespace rive
{
/// The stage subject of an EditorViewHost: one view of an AnimaScript
/// StageOverlay (rive/editor) an editor draws among its stage's content, the
/// host side of the `host_stage_*` exports its module carries. It makes the
/// view and tells it where the stage is. Drawing and the rest are the
/// EditorViewHost's; the editor draws it with its renderer in world space.
class StageViewHost : public EditorViewHost
{
public:
  /// Where the stage is. `artboard` and `animation` are names, empty with
  /// none; `time` is in seconds; `x` and `y` are the artboard's top left in
  /// world space; `zoom` is screen pixels per world unit.
  struct State
  {
    std::string artboard;
    std::string animation;
    double time = 0;
    double fps = 60;
    double x = 0;
    double y = 0;
    double zoom = 1;
    bool playing = false;
  };

  using EditorViewHost::EditorViewHost;
  ~StageViewHost() override;

  /// Makes the view of the overlay registered under `overlayScriptId` (or
  /// `id#Class`), handing it `artboards` (the overlay's `static artboards`)
  /// first. False with `status()` set when the module has no such overlay or
  /// it declines.
  bool open(
      const std::string& overlayScriptId,
      const State& state,
      const std::vector<std::string>& artboards);

  /// The stage changed.
  void state(const State& state);

  /// Hands `state` to the module (host_stage_set), for the view a subject
  /// creates or updates next; shared with a tool's host.
  static void sendState(WasmScriptingVM* vm, const State& state);
};
} // namespace rive

#endif
#endif
