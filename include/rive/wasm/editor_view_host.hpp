#ifndef _RIVE_WASM_EDITOR_VIEW_HOST_HPP_
#define _RIVE_WASM_EDITOR_VIEW_HOST_HPP_

#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/math/vec2d.hpp"
#include "rive/refcnt.hpp"
#include "rive/span.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace rive
{
class EditorViewHost;
class File;
class Renderer;
class WasmScriptingVM;

/// What an edit-time module's views share: the VM booted from the module,
/// and the two files its views run against. An editor keeps one per module
/// (a plugin's, or the project's build) and opens as many views on it as it
/// shows (a document's pane, its inspector, other documents), so a view
/// costs a script object, not a VM boot.
///
/// Two files serve its views. `file` is the module's own: the build it came
/// from (the project's, or an installed plugin's), whose view models its
/// views create and whose declared artboards they get. `hostFile` is the
/// file being edited, when that is another one: asset lookups fall back to
/// it, and the artboards a view asks for by name resolve there first.
class EditorModule : public RefCnt<EditorModule>
{
public:
  using Log = std::function<void(const std::string&)>;

  /// Takes a VM booted from an edit-time module (one that links the
  /// rive/editor registry). `log` hears what the host has to say (an
  /// artboard the module's file lacks); the module's own prints go where the
  /// VM's print callback sends them.
  EditorModule(std::unique_ptr<WasmScriptingVM> vm, Log log = {});
  ~EditorModule();

  EditorModule(const EditorModule&) = delete;
  EditorModule& operator=(const EditorModule&) = delete;

  WasmScriptingVM* vm() const { return m_vm.get(); }

  /// The module's own file, and the file being edited (see the class note).
  /// Either may arrive after a view opens; the artboards a view was refused
  /// are asked for again when one does.
  void file(rcp<File> file);
  void hostFile(rcp<File> file);
  File* file() const { return m_file.get(); }
  File* hostFile() const { return m_hostFile.get(); }

  /// The editor's design system, whose components a view declares beside
  /// its own artboards as "core:<artboard>". A host with none hands over
  /// none.
  void designFile(rcp<File> file);
  File* designFile() const { return m_designFile.get(); }

  /// Collect the playback files held by the views once the editor module's
  /// entire call stack has unwound.
  void finishPlaybackFrames();

  /// How many views are open on this module.
  size_t viewCount() const { return m_views.size(); }

  /// The state the module's scripts keep with the file's undo steps
  /// (rive/editor's Aux): take it either side of a step, and restore what
  /// was taken as the step is undone or redone. Empty with none kept.
  std::string takeAux();
  void restoreAux(const std::string& state);
  /// Hands this module what the one it takes over from gave `takeAux`:
  /// each state goes to what registers under its key.
  void carryAux(const std::string& state);

private:
  friend class EditorViewHost;
  void say(const std::string& line);
  void giveAux(const char* to, const std::string& state);

  std::unique_ptr<WasmScriptingVM> m_vm;
  Log m_log;
  rcp<File> m_file;
  rcp<File> m_designFile;
  rcp<File> m_hostFile;
  // The views open on the module, told when a file arrives.
  std::vector<EditorViewHost*> m_views;
};

/// Drives one view an edit-time module (rive/editor) made for an editor, on
/// an EditorModule it may share with other views, whatever the view is
/// about. It sizes, advances and draws the view, routes input to it, answers
/// the artboards it asks for by name, passes on its requests (a repaint, a
/// url), reads and writes the fields of a view that is an inspector
/// section, and drains the edits it commits as raw operations.
///
/// What a view is about, and so how it is made and what its edits mean,
/// belongs to a subject built on this host: FormatViewHost is the subject of
/// one document of a FileFormat. Nothing here knows about any one subject,
/// or about the editor's own UI.
class EditorViewHost
{
public:
  using Log = EditorModule::Log;

  /// Opens its view on `module`, which it keeps alive.
  explicit EditorViewHost(rcp<EditorModule> module);
  /// Opens its view on a module of its own, booted on `vm`.
  EditorViewHost(std::unique_ptr<WasmScriptingVM> vm, Log log = {});
  virtual ~EditorViewHost();

  EditorViewHost(const EditorViewHost&) = delete;
  EditorViewHost& operator=(const EditorViewHost&) = delete;

  const rcp<EditorModule>& module() const { return m_module; }
  WasmScriptingVM* vm() const { return m_vm; }

  /// A declared artboard that follows the project's main playback root.
  static constexpr const char* kMainArtboard = "host:main";

  /// Additional playback roots scoped to one view. Files are borrowed during
  /// open. Each instance keeps its own file alive without rebinding the module.
  using PreviewFiles = std::vector<std::pair<std::string, File*>>;

  /// The module's files (EditorModule::file, hostFile): set here, they
  /// change for every view on the module.
  void file(rcp<File> file);
  void hostFile(rcp<File> file);
  /// The surfaces this editor can show views on ("pane", "inspector"),
  /// handed to the views a subject opens from here on: a view splits what
  /// it shows across them (EditorContext.surfaces). Empty, the default, says
  /// nothing, and a view takes the pane to be the only one.
  void surfaces(std::vector<std::string> names);

  bool hasView() const { return m_viewRef != 0; }
  /// Why there is no view; empty with one.
  const std::string& status() const { return m_status; }

  void resize(float width, float height);
  /// The view's content size for a viewport of `width` by `height`
  /// (EditorView.measureContent); a zero side is the view fitting the
  /// viewport on that axis. Zero for a view that does not measure.
  Vec2D measure(float width, float height);
  /// Returns whether the view wants more frames.
  bool advance(float seconds);
  /// Draws at the renderer's current origin, in the view's coordinates.
  void draw(Renderer* renderer);

  /// `kind` is a ListenerType value (down, up, move, exit); `button` is a
  /// W3C button number, `modifiers` the script's modifier bits (shift,
  /// control, alt, meta). Positions are in the view's coordinates.
  bool pointer(
      int kind,
      int pointerId,
      Vec2D position,
      int button = 0,
      uint32_t modifiers = 0);
  void scroll(int pointerId, Vec2D position, Vec2D delta);
  /// Whether a press at `position` is the view's (EditorView.hitTest); one
  /// that isn't goes to what is under the view. True for a module built
  /// before views could say.
  bool hitTest(Vec2D position);
  /// `key` and `modifiers` are rive::Key and rive::KeyModifiers values.
  bool key(int key, int modifiers, bool isPressed, bool isRepeat);
  void text(const std::string& utf8);

  /// The editor applied (or dropped) the edit the subject last took: it
  /// leaves the view's queue and the view hears the outcome.
  void editDone(bool applied);
  /// The edit takeEditOps returned landed and made the object that stood in
  /// it as [editId] ("+0"): what the view's ObjectEdit returned for it takes
  /// [id], the real one. Before editDone, once per object made.
  void editCreated(const std::string& editId, const std::string& id);

  /// Once a frame, shown or not: answers the artboards the view asked for
  /// by name since the last call.
  void tick();
  /// Whether the view asked for a repaint since the last call.
  bool takeRedraw();
  /// A url the view asked to open since the last call, or empty.
  std::string takeUrl();
  /// Text the view asked to copy since the last call (EditorContext.copy);
  /// false when it asked for none.
  bool takeCopy(std::string& text);
  /// The ids the view asked to select since the last call
  /// (EditorContext.select), one per line; false when it asked for none.
  bool takeSelect(std::string& ids);
  /// Whether the view asked for the clipboard's text since the last call
  /// (EditorContext.paste); answer with `pasted`.
  bool takePasteRequest();
  /// The cursor the view asked for since the last call
  /// (EditorContext.setCursor); false when it asked for none.
  bool takeCursor(std::string& name);
  /// The clipboard's text, answering a paste request.
  void pasted(const std::string& text);
  /// Whether scripts in this view's host:main artboard may start audio.
  bool previewPlaying() const;
  /// What the view wants back when it is made again (EditorView.keep), for a
  /// host that remakes views as their script is rebuilt. Hand it to the next
  /// view with `kept`, before its first frame.
  std::string keep();
  void kept(const std::string& state);

  /// The fields of an inspector section: a view opened on the "fields"
  /// surface is a section, which the host draws as rows of the design
  /// system's controls rather than drawing the view. Hints are in the order
  /// the section gave them.
  struct Field
  {
    std::string name;
    std::string type;
    std::string label;
    std::vector<std::pair<std::string, std::string>> hints;
    // Whether it has a value to show, and whether the host may write it.
    bool bound = false;
    bool writable = false;

    bool hasHint(const std::string& key) const;
    /// The hint's value, empty when it has none.
    std::string hint(const std::string& key) const;
  };
  /// Lists the section's fields again (index into this list below); empty
  /// for a view that is no section.
  std::vector<Field> fields();
  /// How many times the section's fields changed; list them again when it
  /// moves.
  int fieldsVersion();
  /// A field's value as a number (a bool 0 or 1, an enum its option's index,
  /// a colour its 0xAARRGGBB bits), or as text for a "string".
  double fieldValue(int index);
  std::string fieldText(int index);
  void setField(int index, double value);
  void setFieldText(int index, const std::string& text);
  /// Brackets a gesture on a field (a slider's drag): its edits become one
  /// undo step on commit, and cancel drops them.
  enum class Gesture
  {
    begin = 0,
    commit = 1,
    cancel = 2,
  };
  void fieldGesture(int index, Gesture phase);

  /// Disposes the view; the subject can open it again.
  void close();

protected:
  /// One operation of an edit the view committed, as the module hands it
  /// over: its kind, four numbers and a text, which the subject reads.
  struct EditOp
  {
    int kind = -1;
    int ints[4] = {0, 0, 0, 0};
    std::string text;
  };
  /// The first edit the view committed and has not heard back about, as
  /// its label and operations; false when none waits or one is out with the
  /// editor. A true return leaves the edit out until editDone.
  bool takeEditOps(std::string& label, std::vector<EditOp>& ops);

  /// The index of the contribution of `kind` registered under `scriptId`
  /// (or `scriptId#Class`), or -1 when the module has none.
  int findContribution(const std::string& kind, const std::string& scriptId);
  // A panel's constructor can instance its playback artboard before there
  // is a live view to ask whether it is playing.
  class PlaybackScope
  {
  public:
    explicit PlaybackScope(const EditorViewHost& view);
    PlaybackScope(const EditorViewHost& view, bool playing);
    PlaybackScope(Span<const rcp<File>> files, bool playing);
    ~PlaybackScope();

  private:
    Span<const rcp<File>> m_files;
  };

  /// Hands the view the subject is about to create the artboards its
  /// declaration names, instanced from the module's own file, one call per
  /// name.
  void handArtboards(
      const std::vector<std::string>& names,
      bool playing = true,
      const PreviewFiles& previews = {});
  /// Tells the view the subject is about to create which surfaces the
  /// editor offers, when the module asks.
  void sendSurfaces();
  /// The view the subject created, by the ref the module returned; 0 is no
  /// view, with `status` saying why.
  void adoptView(int ref, const std::string& status);
  int viewRef() const { return m_viewRef; }
  void say(const std::string& line);

  /// The view is going (close, or a new open): the subject drops what it
  /// kept about it.
  virtual void viewClosed() {}

  rcp<EditorModule> m_module;
  // The module's VM, which outlives this host.
  WasmScriptingVM* m_vm = nullptr;
  std::string m_status;

private:
  friend class EditorModule;
  // A popout opens on the view that makes it, on the same module.
  friend class PopoutViewHost;
  void answerArtboardRequest(const std::string& name);
  void hostFileChanged();
  void retryDeclinedArtboards();

  // A view can still be showing an earlier build after the module moves on.
  std::vector<rcp<File>> m_playbackFiles;
  int m_viewRef = 0;
  float m_width = -1;
  float m_height = -1;
  std::vector<std::string> m_declinedArtboards;
  // The surfaces the editor offers, for the views a subject opens.
  std::vector<std::string> m_surfaces;
  // The edit takeEditOps returned, waiting for editDone.
  bool m_editPending = false;
};
} // namespace rive

#endif
#endif
