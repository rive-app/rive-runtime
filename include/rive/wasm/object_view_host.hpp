#ifndef _RIVE_WASM_OBJECT_VIEW_HOST_HPP_
#define _RIVE_WASM_OBJECT_VIEW_HOST_HPP_

#ifdef WITH_RIVE_SCRIPTING_WASM

#include "rive/wasm/editor_view_host.hpp"
#include "rive/wasm/stage_view_host.hpp"

#include <string>
#include <vector>

namespace rive
{
/// The selection subject of an EditorViewHost: one section of an AnimaScript
/// ObjectInspector (rive/editor) for the objects selected in the editor, the
/// host side of the `host_object_*` exports its module carries. It makes the
/// section, feeds it each object's properties by schema name, and hands back
/// the property changes it commits for the editor to apply as one undo step.
/// A Command runs through it too: `openCommand` makes a view whose fields are
/// the command's parameters, and `runCommand` runs it, its edits queueing on
/// that view.
/// Fields, requests and the rest are the EditorViewHost's. Nothing here knows
/// what an editor's objects are: each editor maps them to its own model.
class ObjectViewHost : public EditorViewHost
{
public:
  /// One property of an object, by its schema name. Everything but a string
  /// crosses as a number (a bool as 0 or 1, a color as its 0xAARRGGBB bits).
  struct Property
  {
    std::string name;
    double number = 0;
    std::string text;
    bool isText = false;
  };

  /// One key of an object on the open timeline. `value` crosses as a
  /// Property's number does; `interpolation` is "linear", "cubic", "hold" or
  /// "elastic", empty for a key without one.
  struct Key
  {
    std::string property;
    int frame = 0;
    double value = 0;
    std::string interpolation;
  };

  /// The timeline open in the editor. `duration` and `frame` are in frames.
  struct Timeline
  {
    std::string name;
    double fps = 60;
    int duration = 0;
    double frame = 0;
  };

  /// The artboard being edited, with its bounds in its own space.
  struct ActiveArtboard
  {
    std::string id;
    std::string name;
    double bounds[4] = {0, 0, 0, 0}; // left, top, right, bottom
  };

  /// One selected object: the editor's id for it and its type's schema name.
  struct Object
  {
    std::string id;
    std::string type;
    std::vector<Property> properties;
    /// The id of its parent, empty for none.
    std::string parent;
    /// Its keys on the open timeline, for a host that says.
    std::vector<Key> keys;
    /// Where it sits in the artboard's space, for a host that says.
    bool hasBounds = false;
    double bounds[4] = {0, 0, 0, 0}; // left, top, right, bottom
    /// The script that runs it, as `require` names it, empty for none, and
    /// the inputs that script declares, which cross as properties do.
    std::string script;
    std::vector<Property> inputs;
    /// Its bound properties: each one's name, and in `text` the view model
    /// path it reads, as a formula names one.
    std::vector<Property> binds;
    /// The keys and bindings of its script's input and record fields, each
    /// by the field's path ("points.2.x") where a property's has its name.
    std::vector<Key> inputKeys;
    std::vector<Property> inputBinds;
  };

  /// What a Change does. A `move` is by `x` and `y` in the artboard's space,
  /// which the editor applies however that object is positioned, and a
  /// `moveTo` puts its origin at `x` and `y` in that space. A `key` keys the
  /// property `property.name` on the open timeline, with `property.text` the
  /// frame, the value and the interpolation, and an `unkey` removes the key at
  /// the frame in `property.text`. A `create`
  /// makes an object of the type `property.name` under the parent
  /// `property.text`, which `objectId` stands for in the rest of the edit. A
  /// `reparent` moves `objectId` under the parent `property.text`. A
  /// `createScripted` is a create of an object run by the script
  /// `property.name`, and an `input` sets the input `property.name` of the
  /// script that runs `objectId`, as a property change does. A `bind` binds
  /// the property `property.name` to the view model path `property.text`,
  /// and an `unbind` removes the binding of `property.name`.
  enum class ChangeKind
  {
    property = 0,
    move = 1,
    create = 2,
    remove = 3,
    reparent = 4,
    moveTo = 5,
    key = 6,
    unkey = 7,
    createScripted = 8,
    input = 9,
    bind = 10,
    unbind = 11,
    // A buffer input: the property is the input's name, the text the
    // bytes as base64.
    inputBytes = 12,
    // A change to the @data records of `objectId`: the property is the
    // path of a list or a nullable record, the text "length N",
    // "insert I", "remove I", "make" or "clear".
    record = 13,
    // key, unkey, bind and unbind of a field of the script that runs
    // `objectId`: the property is the field's path ("points.2.x"), the
    // text as theirs.
    inputKey = 14,
    inputUnkey = 15,
    inputBind = 16,
    inputUnbind = 17,
    // A copy of the object `property.name` and what is under it, put under
    // the parent `property.text`, which `objectId` stands for as a create's.
    copy = 18,
  };

  /// One change of an edit to the object named by `objectId`.
  struct Change
  {
    std::string objectId;
    Property property;
    ChangeKind kind = ChangeKind::property;
    double x = 0;
    double y = 0;
  };

  /// An edit the section committed. `valid` is false when an operation did
  /// not read as a change; the editor reports it back with editDone(false)
  /// either way.
  struct Edit
  {
    std::string label;
    std::vector<Change> changes;
    bool valid = false;
  };

  using EditorViewHost::EditorViewHost;
  ~ObjectViewHost() override;

  /// Makes the section of the inspector registered under `inspectorScriptId`
  /// (or `id#Class`) for `objects`, handing it `artboards` (the inspector's
  /// `static artboards`) first, and `file`, what it reads of the file, when
  /// it reads that. False with `status()` set when the module has no such
  /// inspector or it declines the objects.
  bool open(
      const std::string& inspectorScriptId,
      std::vector<Object> objects,
      const std::vector<std::string>& artboards,
      const std::vector<Object>* file = nullptr);

  /// Opens the command registered under `commandScriptId` (or `id#Class`) on
  /// `objects`, handing it `artboards` first, `timeline` when one is open and
  /// `artboard` when one is being edited, and `file`, every object in the
  /// file, when it reads that. Its fields are its parameters. False with
  /// `status()` set when the module has no such command.
  bool openCommand(
      const std::string& commandScriptId,
      std::vector<Object> objects,
      const std::vector<std::string>& artboards,
      const Timeline* timeline = nullptr,
      const ActiveArtboard* artboard = nullptr,
      const std::vector<Object>& file = {});

  /// Runs the open command. Its edits wait in `takeEdit`.
  void runCommand();

  /// The popout the open command's run asked for since the last call
  /// (EditorContext.openWindow): its mode ("floating" or "tab"), title and
  /// "width height" on a line each, then its name. False when it asked for
  /// none. Open it on this view with a PopoutViewHost, which keeps the
  /// command open with it.
  bool takeWindowRequest(std::string& request);

  /// Makes the view of the panel registered under `panelScriptId` (or
  /// `id#Class`), handing it `artboards` first. It draws itself and its edits
  /// wait in `takeEdit`. False with `status()` set when the module has no
  /// such panel or it shows nothing. Pass the previous previewPlaying()
  /// value on a rebuild so a paused root stays silent during initialization.
  bool openPanel(
      const std::string& panelScriptId,
      const std::vector<std::string>& artboards,
      bool playing = true,
      const PreviewFiles& previews = {});

  /// Activates the tool registered under `toolScriptId` (or `id#Class`) on
  /// `objects`, handing it `artboards` first, `artboard` when one is being
  /// edited, and where the stage is. Its view draws on the stage and takes
  /// the stage's input; its edits wait in `takeEdit`. False with `status()`
  /// set when the module has no such tool or it declines.
  bool openTool(
      const std::string& toolScriptId,
      std::vector<Object> objects,
      const std::vector<std::string>& artboards,
      const ActiveArtboard* artboard,
      const StageViewHost::State& stage);
  /// The stage moved under the open tool.
  void setStage(const StageViewHost::State& stage);
  /// Whether the open tool asked to end (EditorContext.endTool) since the
  /// last call.
  bool takeToolEnd();
  /// The open tool is ending; it hears `deactivated`. Close it after.
  void toolDeactivated();
  /// How near the pointer, in screen pixels, the open tool picks
  /// (ToolView.pickRadius); 0 when it picks nothing.
  double toolPickRadius();
  /// What the file's scripts reported under the pointer for the event about
  /// to reach the tool (EditorContext.hits): begin, then each hit nearest
  /// first, with its object's id and its distance in world units.
  void toolHitsBegin();
  void toolHit(const std::string& id, int kind, int part, double distance);
  /// Whether the host snaps the pointer for the open tool (ToolView.snaps).
  bool toolSnaps();
  /// What the open tool takes besides the pointer: 1 the wheel
  /// (ToolView.takesScroll), 2 keys (ToolView.takesKeys).
  uint32_t toolInput();
  /// Where the pointer snapped for the event about to reach the tool
  /// (EditorContext.snapped), in world space.
  void toolSnap(double x, double y);
  /// The point a press of the open tool asked to drag (EditorContext.
  /// snapFrom) since the last call. False when it asked for none.
  bool takeToolSnapFrom(double& x, double& y);

  /// The ids of what is selected in the editor, whatever kind of object it
  /// is (Selection.selected), for the view the next `open`, `openCommand`,
  /// `openTool` or `setObjects` opens or tells. A host that never calls it
  /// hands over none, and the view's list stays as it was.
  void setSelected(const std::vector<std::string>& ids);

  /// The selection, or a property of it, changed; and so did the file, for
  /// a section that reads it (`file`).
  void setObjects(
      std::vector<Object> objects,
      const std::vector<Object>* file = nullptr);

  /// The first edit the section committed and has not heard back about.
  /// False when none waits.
  bool takeEdit(Edit& out);

private:
  void sendObjects(const std::vector<Object>& objects);
  // Hands over the artboard being edited (host_artboard).
  void sendArtboard(const ActiveArtboard& artboard);
  // Hands over what a section reads of the file (host_object_file).
  void sendFile(const std::vector<Object>& file);
  // Hands over the ids `setSelected` gave, once (host_object_selected).
  void sendSelected();

  std::vector<Object> m_objects;
  // The ids `setSelected` gave, one per line, until a view takes them.
  std::string m_selected;
  bool m_selectedPending = false;
};
} // namespace rive

#endif
#endif
