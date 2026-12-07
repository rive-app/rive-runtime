#ifndef _RIVE_WASM_FORMAT_VIEW_HOST_HPP_
#define _RIVE_WASM_FORMAT_VIEW_HOST_HPP_

#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/wasm/editor_view_host.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace rive
{
/// The document subject of an EditorViewHost: one view of an AnimaScript
/// FileFormat (rive/editor) for one document, the host side of the
/// `host_format_*` exports a format's module carries. It makes the view for
/// the document, hands it the artboards its format declared, feeds it the
/// document's text and problems, and turns the text edits it commits into a
/// whole new text the editor applies as one undo step. Drawing, input,
/// requests and inspector fields are the EditorViewHost's. Nothing here
/// knows about any one format, or about the editor's own UI: the CLI's
/// FormatPane and the Flutter editor's binding both drive their views
/// through it.
class FormatViewHost : public EditorViewHost
{
public:
  /// One problem of the document, as the editor's checker reports it for
  /// the code editor. Lines and columns count from 0; an end column of 0
  /// on the end line means the whole line.
  struct Problem
  {
    uint32_t beginLine = 0;
    uint32_t beginColumn = 0;
    uint32_t endLine = 0;
    uint32_t endColumn = 0;
    bool warning = false;
    std::string message;
  };

  /// An edit the view committed, applied to the text it last received.
  /// `valid` is false when an operation no longer fits the text; the
  /// editor reports it back with editDone(false) either way.
  struct Edit
  {
    std::string label;
    std::string after;
    bool valid = false;
  };

  using EditorViewHost::EditorViewHost;
  ~FormatViewHost() override;

  /// Makes the view of the format registered under `formatScriptId` (or
  /// `id#Class`) for the document at `relPath`, handing it `artboards` (the
  /// format's `static artboards`) instanced from the view's own file first.
  /// False with `status()` set when the module has no such format or the
  /// format declines this surface.
  bool open(
      const std::string& formatScriptId,
      const std::string& relPath,
      bool isText,
      Span<const uint8_t> bytes,
      const std::vector<std::string>& artboards,
      const std::string& surface = "pane");

  /// The document changed (typed, undone, saved elsewhere).
  void setDocument(Span<const uint8_t> bytes);
  /// The document's problems as one set; the view hears it in
  /// FormatView.problemsChanged. Sent again to a remade view.
  void setProblems(std::vector<Problem> problems);

  /// The first edit the view committed and has not heard back about, as
  /// the document's whole new text. False when none waits.
  bool takeEdit(Edit& out);

protected:
  void viewClosed() override;

private:
  void sendProblems();

  std::string m_relPath;
  // The text the view last received, which its edits are applied to.
  std::vector<uint8_t> m_bytes;
  bool m_isText = false;
  int m_formatIndex = -1;
  std::vector<Problem> m_problems;
};
} // namespace rive

#endif
#endif
