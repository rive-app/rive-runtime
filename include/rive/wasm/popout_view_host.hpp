#ifndef _RIVE_WASM_POPOUT_VIEW_HOST_HPP_
#define _RIVE_WASM_POPOUT_VIEW_HOST_HPP_

#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/wasm/editor_view_host.hpp"

#include <string>

namespace rive
{
/// The popout subject of an EditorViewHost: a view another view on the same
/// module makes (EditorView.popout, rive/editor), which an editor shows in a
/// floating window by the row that opened it, the host side of the
/// `host_popout_*` exports. The popout's edits commit to the view that
/// opened it, so that view's subject applies them; drawing, input and the
/// rest are the EditorViewHost's.
class PopoutViewHost : public EditorViewHost
{
public:
  using EditorViewHost::EditorViewHost;
  ~PopoutViewHost() override;

  /// Makes the popout `name` of the view `owner` hosts, which must be open
  /// on this host's module. False with `status()` set when it has none.
  bool open(const EditorViewHost& owner, const std::string& name);

  /// How big a canvas the popout draws on (EditorView.canvasSize): it may be
  /// larger than its window, which `measure` gives. A size with no positive
  /// side is the window's.
  Vec2D canvasSize();

  /// Whether the popout asked to close since the last call
  /// (EditorContext.closePopout).
  bool takeCloseRequest();

  /// Tells the popout why it is closing ("outside", "selection", "closed",
  /// "host"), then closes it.
  void closeFor(const std::string& reason);
};
} // namespace rive

#endif
#endif
