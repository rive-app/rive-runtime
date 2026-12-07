#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/wasm/format_view_host.hpp"

#include "editor_module_calls.hpp"

#include "rive/wasm/wasm_scripting_vm.hpp"

#include <algorithm>

namespace rive
{
using editor_calls::GuestBytes;
using editor_calls::moduleText;

namespace
{
// The byte offset of (line, column) in text: lines count from 0 and split
// on '\n', columns are UTF-8 byte offsets within the line, clamped to it.
size_t offsetOf(const std::string& text, int line, int column)
{
  size_t at = 0;
  for (int l = 0; l < line; l++)
  {
    size_t next = text.find('\n', at);
    if (next == std::string::npos)
    {
      return text.size();
    }
    at = next + 1;
  }
  size_t end = text.find('\n', at);
  if (end == std::string::npos)
  {
    end = text.size();
  }
  return std::min(at + (size_t)std::max(column, 0), end);
}

// The text after dropping its last `count` lines (a trailing newline ends
// the last line rather than opening an empty one).
std::string truncatedLines(const std::string& text, int count)
{
  size_t end = text.size();
  if (end > 0 && text[end - 1] == '\n')
  {
    end--;
  }
  for (int i = 0; i < count; i++)
  {
    size_t cut = end == 0 ? std::string::npos : text.rfind('\n', end - 1);
    if (cut == std::string::npos)
    {
      return std::string();
    }
    end = cut;
  }
  return text.substr(0, end + 1);
}
} // namespace

FormatViewHost::~FormatViewHost() { close(); }

bool FormatViewHost::open(
    const std::string& formatScriptId,
    const std::string& relPath,
    bool isText,
    Span<const uint8_t> bytes,
    const std::vector<std::string>& artboards,
    const std::string& surface)
{
  close();
  m_status.clear();
  m_relPath = relPath;
  m_isText = isText;
  m_bytes.assign(bytes.begin(), bytes.end());
  if (m_vm == nullptr)
  {
    m_status = "no editor module";
    return false;
  }
  if (!m_vm->hasExport("host_contribution_count"))
  {
    m_status = "the editor module registers no formats";
    return false;
  }
  // The format registered under its script id, or `id#Class` when its
  // script declares several.
  m_formatIndex = findContribution("format", formatScriptId);
  if (m_formatIndex < 0)
  {
    m_status = "the editor module registers no format " + formatScriptId;
    return false;
  }
  // The artboards the format declared, handed over before the view exists.
  handArtboards(artboards);
  // Two calls: a module call carries at most eight cells. The document is
  // named by its project path; the module takes its name and extension
  // from it.
  {
    GuestBytes path(*m_vm, moduleText(*m_vm, m_relPath));
    GuestBytes kind(*m_vm, moduleText(*m_vm, surface));
    uint32_t describe[5] =
        {(uint32_t)m_formatIndex, path.ptr, path.size, kind.ptr, kind.size};
    m_vm->callModule("host_format_view_describe", 5, describe);
  }
  sendSurfaces();
  const std::string data = m_isText
                               ? moduleText(
                                     *m_vm,
                                     std::string(
                                         m_bytes.begin(),
                                         m_bytes.end()))
                               : std::string(m_bytes.begin(), m_bytes.end());
  GuestBytes content(*m_vm, data);
  uint32_t args[4] = {m_isText ? 1u : 0u, content.ptr, content.size, 0u};
  adoptView(
      (int)m_vm->callModule("host_format_view_create", 4, args),
      "the format shows no view for this file");
  if (!hasView())
  {
    return false;
  }
  sendProblems();
  return true;
}

void FormatViewHost::setDocument(Span<const uint8_t> bytes)
{
  if (bytes.size() == m_bytes.size() &&
      std::equal(bytes.begin(), bytes.end(), m_bytes.begin()))
  {
    return;
  }
  m_bytes.assign(bytes.begin(), bytes.end());
  if (m_vm == nullptr || !hasView())
  {
    return;
  }
  const std::string data = m_isText
                               ? moduleText(
                                     *m_vm,
                                     std::string(
                                         m_bytes.begin(),
                                         m_bytes.end()))
                               : std::string(m_bytes.begin(), m_bytes.end());
  GuestBytes content(*m_vm, data);
  uint32_t args[4] =
      {(uint32_t)viewRef(), m_isText ? 1u : 0u, content.ptr, content.size};
  m_vm->callModule("host_format_view_document_changed", 4, args);
}

void FormatViewHost::setProblems(std::vector<Problem> problems)
{
  m_problems = std::move(problems);
  sendProblems();
}

// One call per problem (a call carries eight cells), between a begin and an
// end so the view hears them as one set.
void FormatViewHost::sendProblems()
{
  if (m_vm == nullptr || !hasView() ||
      !m_vm->hasExport("host_format_view_problems_begin"))
  {
    return;
  }
  const uint32_t ref = (uint32_t)viewRef();
  uint32_t refArgs[1] = {ref};
  m_vm->callModule("host_format_view_problems_begin", 1, refArgs);
  for (const Problem& problem : m_problems)
  {
    GuestBytes message(*m_vm, moduleText(*m_vm, problem.message));
    uint32_t args[8] = {
        ref,
        problem.beginLine,
        problem.beginColumn,
        problem.endLine,
        problem.endColumn == UINT32_MAX ? 0u : problem.endColumn,
        problem.warning ? 1u : 0u,
        message.ptr,
        message.size};
    m_vm->callModule("host_format_view_problem", 8, args);
  }
  m_vm->callModule("host_format_view_problems_end", 1, refArgs);
}

// The view's operations, applied in order to the text it last received,
// become one document change the editor commits whole.
bool FormatViewHost::takeEdit(Edit& out)
{
  std::vector<EditOp> ops;
  if (!takeEditOps(out.label, ops))
  {
    return false;
  }
  out.after.assign(m_bytes.begin(), m_bytes.end());
  out.valid = m_isText;
  for (size_t i = 0; i < ops.size() && out.valid; i++)
  {
    const EditOp& op = ops[i];
    switch (op.kind)
    {
      case 0: // append
        out.after += op.text;
        break;
      case 1: // replace a range
      {
        const size_t start = offsetOf(out.after, op.ints[0], op.ints[1]);
        const size_t end = offsetOf(out.after, op.ints[2], op.ints[3]);
        if (end < start)
        {
          out.valid = false;
          break;
        }
        out.after.replace(start, end - start, op.text);
        break;
      }
      case 2: // drop the last lines
        out.after = truncatedLines(out.after, op.ints[0]);
        break;
      default:
        out.valid = false;
        break;
    }
  }
  return true;
}

void FormatViewHost::viewClosed() { m_formatIndex = -1; }
} // namespace rive

#endif
