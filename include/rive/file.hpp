#ifndef _RIVE_FILE_HPP_
#define _RIVE_FILE_HPP_

#include "rive/artboard.hpp"
#include "rive/runtime_header.hpp"
#include "rive/animation/deferred_animation_body.hpp"
#include "rive/deferred_artboard_body.hpp"
#include "rive/viewmodel/deferred_viewmodel_instance_body.hpp"
#include "rive/backboard.hpp"
#include "rive/selection_style.hpp"
#include "rive/scripting_slots.hpp"
#include "rive/factory.hpp"
#include "rive/file_asset_loader.hpp"
#include "rive/assets/manifest_asset.hpp"
#include "rive/viewmodel/data_enum.hpp"
#include "rive/viewmodel/viewmodel_component.hpp"
#include "rive/viewmodel/viewmodel_instance.hpp"
#include "rive/viewmodel/viewmodel_instance_value.hpp"
#include "rive/viewmodel/viewmodel_instance_viewmodel.hpp"
#include "rive/viewmodel/viewmodel_instance_list_item.hpp"
#include "rive/animation/keyframe_interpolator.hpp"
#include "rive/data_bind/converters/data_converter.hpp"
#include "rive/refcnt.hpp"
#include "rive/data_resolver.hpp"
#include "rive/text/text_style_share_cache.hpp"
#include <atomic>
#include <vector>
#include <set>
#include <unordered_map>
#include <unordered_set>

#ifdef WITH_RIVE_SCRIPTING
struct lua_State;
#endif

///
/// Default namespace for Rive Cpp runtime code.
///
namespace rive
{
#ifdef WITH_RIVE_TOOLS
class ViewModelInstance;
#endif
class BinaryReader;
class DataBind;
class ImportStack;
class LinearAnimation;
class RuntimeHeader;
class Factory;
class ScrollPhysics;
class ViewModelRuntime;
class BindableArtboard;
class ScriptingVM;
class ScriptingContext;
#ifdef WITH_RIVE_SCRIPTING_WASM
class ScriptAsset;
class ScriptModuleAsset;
class WasmScriptingVM;
#endif
class ScriptedInterpolator;

///
/// Tracks the success/failure result when importing a Rive file.
///
enum class ImportResult
{
  /// Indicates that a file's been successfully imported.
  success,
  /// Indicates that the Rive file is not supported by this runtime.
  unsupportedVersion,
  /// Indicates that the there is a formatting problem in the file itself.
  malformed
};

/// How File::import reads a file.
struct FileImportOptions
{
  /// The Rive Cloud endpoint this file's scripts reach, from
  /// scriptnet::addCloudEndpoint; the file releases it when it goes. 0 sends
  /// them to the host's endpoint (scriptnet::setCloudEndpoint).
  uint64_t cloudEndpoint = 0;
  /// The FFI grant set id this file's scripts receive, from
  /// rive::ffi::createGrantSet; 0 grants no extensions. The file retains the
  /// set for its life, so the host may release its own reference right
  /// after import.
  uint32_t ffiGrants = 0;
  /// Decode parts of the file the first time they're used instead of at
  /// import, keeping a copy of their bytes until then. Off by default: the
  /// whole file is decoded up front.
  ///
  /// - Animations: each LinearAnimation's keyed body (its keyed objects,
  ///   properties, keyframes and their binds) decodes the first time the
  ///   animation is used (LinearAnimation::ensureDecoded).
  /// - Artboards: each keeps its own record (name, size, view model, default
  ///   state machine) and decodes the rest of its run (components,
  ///   animations, state machines) the first time it's used: instanced, or
  ///   handed out by File::artboard(). The default artboard (the first)
  ///   still decodes at import: a player opens it first anyway.
  /// - File level view model instances: each keeps its record (name, view
  ///   model) and decodes its values, list items and binds the first time
  ///   its view model hands it out (ViewModel::instance(), defaultInstance(),
  ///   instances()), which every copy of it goes through. Instances inside
  ///   an artboard (a nested artboard's stateful ones) decode with it.
  ///
  /// Parts that can't wait decode at import as usual (see AnimationBodySkim,
  /// ArtboardBodySkim and ViewModelInstanceBodySkim). A decode runs on
  /// whichever thread first uses the part, and does what instancing does
  /// there: it calls the factory, runs scripted interpolators' generators
  /// and adds to the referencer lists of the file's assets.
  bool deferDecoding = false;
#ifdef TESTING
  /// Which parts deferDecoding defers, for tests that hold one part at a
  /// time to an eager import. Packed into one byte so FileImportOptions
  /// stays within the 16 bytes the command queue copies.
  uint8_t testing_deferAnimations : 1;
  uint8_t testing_deferArtboards : 1;
  uint8_t testing_deferViewModelInstances : 1;
  /// Defers the default artboard too, so that files with a single artboard
  /// test artboard deferral.
  uint8_t testing_deferDefaultArtboard : 1;
  /// When 0 or more, the BackboardRuntimeFlags the file loads with, in place
  /// of what its Backboard and version decide: for tests that run one mode
  /// over every asset.
  int16_t testing_runtimeFlags = -1;

  FileImportOptions()
      : testing_deferAnimations(1)
      , testing_deferArtboards(1)
      , testing_deferViewModelInstances(1)
      , testing_deferDefaultArtboard(0)
  {}
#endif
};

#ifdef WITH_RIVE_TOOLS
///
/// Callback interface for registering view model instances (used by the
/// editor). Implemented in rive_binding, which hands the file a registrar at
/// import and takes it back to destroy when the file is deleted.
///
class ViewModelInstanceRegistrar
{
public:
  virtual ~ViewModelInstanceRegistrar() = default;
  virtual void registerInstance(
      ViewModelInstance* ptr,
      rcp<ViewModelInstance> ref) = 0;
  virtual bool contains(ViewModelInstance* ptr) const = 0;
  virtual void clear() = 0;
};
#endif

///
/// A Rive file.
///
class File : public RefCnt<File>
{
public:
  /// Major version number supported by the runtime.
  static const int majorVersion = 7;
  /// Minor version number supported by the runtime.
  /// 7.2: images in a layout apply their fit as a separate scale, leaving
  /// the user-facing scaleX/scaleY free to be edited/animated on top.
  /// 7.3: layouts compose their own rotation/scale on top of the solved
  /// slot. Older files wrote those properties but never applied them, so
  /// they only carry intent at or above this version.
  /// 7.4: a fitFontSize text reports its *fitted* size to the layout, so a
  /// hug slot tracks the text actually drawn instead of reserving room at
  /// the authored font size. Older files were laid out against the
  /// unshrunk box, so honoring Text::fitFontSizeResizesBox below this
  /// version would reflow them. See Text::import.
  /// 7.5: images are pointer listener targets, on their own or inside a
  /// targeted group. Older files never hit tested images, so honoring them
  /// would grow the hit area of listeners on groups holding one. See
  /// Image::import.
  /// 7.6: a nested artboard that starts collapsed is instanced the first time
  /// it is shown, unless the Backboard clears
  /// BackboardRuntimeFlags::deferCollapsedNestedArtboards. Older files were
  /// authored against every nested artboard existing from the start, so they
  /// keep that. See defersCollapsedNestedArtboards.
  static const int minorVersion = 6;
  /// deterministicMode sets a static seed for randomization and uses
  /// timestamps for scrolling.
  static bool deterministicMode;
  /// The seed scripts' random numbers start from while deterministicMode
  /// is on, so the same run draws the same sequence every time.
  static int deterministicSeed;
  /// What the import did with each LinearAnimation's keyed body when it
  /// deferred animation decoding (FileImportOptions).
  struct DeferredAnimationStats
  {
    /// Bodies by outcome, indexed by AnimationBodySkim.
    uint32_t outcomes[kAnimationBodySkimCount] = {};
    /// Bytes copied for the deferred bodies.
    size_t deferredBytes = 0;
  };

  /// What the import did with each artboard's body when it deferred
  /// artboard decoding (FileImportOptions).
  struct DeferredArtboardStats
  {
    /// Bodies by outcome, indexed by ArtboardBodySkim.
    uint32_t outcomes[kArtboardBodySkimCount] = {};
    /// Bytes copied for the deferred bodies.
    size_t deferredBytes = 0;
    /// Deferred bodies that failed to decode (malformed files), which left
    /// their artboards empty.
    std::atomic<uint32_t> decodeFailures{0};
  };

  /// What the import did with each file level view model instance's values
  /// when it deferred view model instance decoding (FileImportOptions).
  struct DeferredViewModelInstanceStats
  {
    /// Bodies by outcome, indexed by ViewModelInstanceBodySkim.
    uint32_t outcomes[kViewModelInstanceBodySkimCount] = {};
    /// Bytes copied for the deferred bodies.
    size_t deferredBytes = 0;
    /// Values, list items and binds the deferred bodies hold.
    size_t deferredRecords = 0;
    /// Deferred bodies that failed to decode (malformed files).
    std::atomic<uint32_t> decodeFailures{0};
  };
#ifdef TESTING
  /// How many deferred artboard bodies have been decoded, by any file.
  static std::atomic<int> deferredArtboardDecodeCount;
  /// How many deferred view model instance bodies have been decoded, by any
  /// file.
  static std::atomic<int> deferredViewModelInstanceDecodeCount;
  /// The options import uses when given none. RIVE_LAZY_DECODING=1 turns
  /// deferral on for the whole suite.
  static FileImportOptions testing_defaultImportOptions;
#endif
  /// The options import uses when given none: FileImportOptions' defaults.
  /// (Out of line: code built with TESTING may link a runtime built without
  /// it.)
  static const FileImportOptions& defaultImportOptions();

  File(Factory*, rcp<FileAssetLoader>);

public:
  ~File();
#if defined(DEBUG)
  static std::atomic<size_t> debugTotalFileCount;
#endif
  ///
  /// Imports a Rive file from a binary buffer.
  /// @param data the raw date of the file.
  /// @param result is an optional status result.
  /// @param assetLoader is an optional helper to load assets which
  /// cannot be found in-band.
  /// @param vm is an optional ScriptingVM that should be made per file. This
  /// is the environment that any script instances in the file will be
  /// created in.
  /// @param requireSignedScripts uses only Rive-signed Luau scripts and
  /// shaders, even in builds that otherwise use unsigned ones
  /// (WITH_RIVE_TOOLS). A file this file's scripts decode (decodeFile)
  /// takes this file's value. Wasm modules are never gated.
  /// @param options chooses how the file is read; by default it's decoded
  /// whole, up front.
  /// @returns a pointer to the file, or null on failure.
  static rcp<File> import(
      Span<const uint8_t> data,
      Factory* factory,
      ImportResult* result = nullptr,
      FileAssetLoader* assetLoader = nullptr,
      ScriptingVM* vm = nullptr,
      bool requireSignedScripts = false,
      const FileImportOptions& options = defaultImportOptions())
  {
    return import(
        data,
        factory,
        result,
        ref_rcp(assetLoader),
        vm,
        requireSignedScripts,
        options);
  }

  static rcp<File> import(
      Span<const uint8_t> data,
      Factory*,
      ImportResult* result,
      rcp<FileAssetLoader> assetLoader,
      ScriptingVM* vm = nullptr,
      bool requireSignedScripts = false,
      const FileImportOptions& options = defaultImportOptions());

  /// @returns the file's backboard. All files have exactly one backboard.
  Backboard* backboard() const { return m_backboard; }

  const DeferredAnimationStats& deferredAnimationStats() const
  {
    return m_deferredAnimationStats;
  }
  const DeferredArtboardStats& deferredArtboardStats() const
  {
    return m_deferredArtboardStats;
  }
  const DeferredViewModelInstanceStats& deferredViewModelInstanceStats() const
  {
    return m_deferredViewModelInstanceStats;
  }
  /// Whether a nested artboard that starts collapsed waits to be shown before
  /// it is instanced: files from 7.6 on, unless their Backboard clears
  /// BackboardRuntimeFlags::deferCollapsedNestedArtboards (it is on by
  /// default). Hosts read it when they are cloned, at instancing.
  bool defersCollapsedNestedArtboards() const;

  // File resources; the first is currently the default selection style.
  size_t selectionStyleCount() const { return m_selectionStyles.size(); }
  const SelectionStyle* selectionStyle(size_t index = 0) const
  {
    return index < m_selectionStyles.size() ? m_selectionStyles[index].get()
                                            : nullptr;
  }

  /// @returns the number of artboards in the file.
  size_t artboardCount() const { return m_artboards.size(); }
  std::string artboardNameAt(size_t index) const;
  /// The artboard at [index] as its record describes it (name, size, view
  /// model, default state machine), without decoding a body the import
  /// deferred (see FileImportOptions), or null if the index is out of
  /// range. For lookups that need nothing more; artboard() decodes.
  const Artboard* artboardHeader(size_t index) const
  {
    return index < m_artboards.size() ? m_artboards[index] : nullptr;
  }

  Span<const rcp<FileAsset>> assets() const;

  std::unique_ptr<ArtboardInstance> artboardDefault() const;
  std::unique_ptr<ArtboardInstance> artboardAt(size_t index) const;
  std::unique_ptr<ArtboardInstance> artboardNamed(std::string name) const;
  /// An instance of source, one of this file's artboards, for content that
  /// embeds it (a script's root of a file it decoded): no watermark.
  std::unique_ptr<ArtboardInstance> embeddedArtboard(Artboard* source) const
  {
    return instanceArtboard(source);
  }
  rcp<BindableArtboard> bindableArtboardNamed(std::string name) const;
  rcp<BindableArtboard> bindableArtboardDefault() const;
  rcp<BindableArtboard> internalBindableArtboardFromArtboard(Artboard*) const;

#ifdef WITH_RIVE_TOOLS
  /// Byte extent of an artboard's run within the stream it was imported
  /// from. An artboard is a contiguous run -- its Artboard object, then its
  /// components, then its animations and state machines -- so a changed
  /// artboard can in principle be re-imported on its own.
  struct ArtboardByteRange
  {
    size_t start;
    size_t end;
  };

  /// Re-imports the artboard at [index] from [bytes] -- the artboard's own
  /// contiguous run, as delimited by artboardByteRange() -- resolving its
  /// asset and nested-artboard references against what this file already
  /// holds. The artboard keeps its index, so everything referring to it by
  /// index stays correct.
  ///
  /// Instances share their source's animations and state machines by
  /// pointer, so the outgoing artboard is retired rather than deleted while
  /// any of its instances are alive. Those keep playing the old content until
  /// the caller releases them; only instances made afterwards see the
  /// replacement. A retired artboard is deleted by the next replacement once
  /// its last instance is gone, or with the file. Instances of *other*
  /// artboards are unaffected.
  ///
  /// Returns malformed and leaves the file untouched if anything fails.
  ImportResult replaceArtboard(size_t index, Span<const uint8_t> bytes);

  /// How many replaced artboards are still kept alive by their instances.
  size_t retiredArtboardCount() const { return m_retiredArtboards.size(); }

  /// Byte extent of the artboard at [index] within the stream it was
  /// imported from, or {0, 0} if unknown.
  ArtboardByteRange artboardByteRange(size_t index) const
  {
    return index < m_artboardByteRanges.size() ? m_artboardByteRanges[index]
                                               : ArtboardByteRange{0, 0};
  }
#endif

  Artboard* artboard() const;

  /// @returns the named artboard. If no artboard is found with that name,
  /// the null pointer is returned.
  Artboard* artboard(std::string name) const;

  /// @returns the artboard at the specified index, or the nullptr if the
  /// index is out of range.
  Artboard* artboard(size_t index) const;

  /// @returns a view model instance of the view model with the specified
  /// name.
  rcp<ViewModelInstance> createViewModelInstance(std::string name) const;

  /// @returns a view model instance attached to the artboard if it exists.
  rcp<ViewModelInstance> createViewModelInstance(Artboard* artboard) const;

  /// @returns a view model instance of the viewModel.
  rcp<ViewModelInstance> createViewModelInstance(ViewModel* viewModel) const;

  /// @returns a view model instance of the viewModel with at most
  /// maxInstances instances in all, itself included; view model properties
  /// past that stay empty. createViewModelInstance caps a file's untrusted
  /// nesting well past what an authored file holds.
  rcp<ViewModelInstance> createBoundedViewModelInstance(
      ViewModel* viewModel,
      size_t maxInstances) const;

  /// @returns the default view model instance of the viewModel, or returns an
  /// empty one if there is no default.
  rcp<ViewModelInstance> createDefaultViewModelInstance(
      ViewModel* viewModel) const;

  /// @returns the default view model instance of the viewModel, or returns an
  /// empty one if there is no default.
  rcp<ViewModelInstance> createDefaultViewModelInstance(
      Artboard* artboard) const;

  /// @returns a view model instance of the viewModel by name and instance
  /// name.
  rcp<ViewModelInstance> createViewModelInstance(
      const std::string& name,
      const std::string& instanceName) const;

  /// @returns a view model instance of the viewModel by their indexes.
  rcp<ViewModelInstance> createViewModelInstance(
      size_t index,
      size_t instanceIndex) const;

  size_t viewModelCount() const { return m_ViewModels.size(); }
  // Both const, as artboard()'s pair is, so a constant 0 index picks the
  // size_t overload. A non-const name overload won the implicit object on a
  // non-const File: viewModel(0) was ambiguous, and so was viewModel((size_t)0)
  // on clang-cl, which takes any constant 0 for a null pointer.
  ViewModel* viewModel(std::string name) const;
  ViewModel* viewModel(size_t index) const;
  /// Every view model of the file, as a host hands them to a scripting VM
  /// it runs outside the file's own scripts (WasmScriptingVM::viewModels).
  std::vector<ViewModel*>& viewModels() { return m_ViewModels; }
  /// @returns the file index (definition order) of the view model with the
  /// given name — the slot key used for data-context slots — or the view
  /// model count if no such view model exists.
  uint32_t viewModelId(const std::string& name) const;
  /// @returns the global view models (viewModelType == global), in file
  /// reference order.
  std::vector<ViewModel*> globalViewModels() const;
  /// @returns the names of the global view models (viewModelType == global),
  /// in file reference order.
  std::vector<std::string> globalViewModelNames() const;
  ViewModelRuntime* defaultArtboardViewModel(Artboard* artboard) const;
  ViewModelRuntime* viewModelByIndex(size_t index) const;
  ViewModelRuntime* viewModelByName(std::string name) const;
  ViewModelInstanceListItem* viewModelInstanceListItem(
      rcp<ViewModelInstance> viewModelInstance);
  ViewModelInstanceListItem* viewModelInstanceListItem(
      rcp<ViewModelInstance> viewModelInstance,
      Artboard* artboard);
  /// `depth` is how deep viewModelInstance sits in the graph, the root at
  /// 1; nesting past a cap stays empty, as when creating an instance.
  void completeViewModelInstance(
      rcp<ViewModelInstance> viewModelInstance,
      std::unordered_map<ViewModelInstance*, rcp<ViewModelInstance>>&
          instancesMap,
      size_t depth = 1) const;
  void completeViewModelInstance(
      rcp<ViewModelInstance> viewModelInstance) const;
  /// Clones [viewModelInstance] and completes the clone, sharing one copy per
  /// source instance across the whole graph. Prefer this over cloning and
  /// calling completeViewModelInstance separately: only this path registers
  /// the root, which is what stops a cyclic graph recursing forever.
  rcp<ViewModelInstance> copyViewModelInstance(
      ViewModelInstance* viewModelInstance) const;
  void completeViewModelProperties(ViewModelInstance* viewModelInstance);
  const std::vector<DataEnum*>& enums() const;
  rcp<FileAsset> asset(size_t index);

  /// Every artboard as artboardHeader() hands it out: a body the import
  /// deferred is not decoded (see Artboard::ensureDecoded).
  std::vector<Artboard*> artboards() { return m_artboards; };

  bool hasAudio() const { return m_hasAudio; };
  void addFileViewModelInstance(ViewModelInstance* viewModelInstance);

  // When the runtime is hosted in the editor, we get a pointer
  // to the VM that we can use. If this is nullptr, we can assume
  // we are running in the runtime and should instance our own VMs
  // and pass them down to the root
#ifdef WITH_RIVE_SCRIPTING_LUAU
  /// Sets or replaces the ScriptingVM. Takes shared ownership via rcp.
  void setScriptingVM(rcp<ScriptingVM> vm);

  /// Returns the ScriptingVM, or nullptr if no VM is set.
  ScriptingVM* scriptingVM() const { return m_scriptingVM.get(); }

  /// Returns the lua_State from the current VM, or nullptr if no VM is set.
  /// Do not hold a reference to this as the lifecycle is owned by the
  /// ScriptingVM owning it.
  lua_State* scriptingState();
#ifdef WITH_RIVE_TOOLS
  void clearScriptingVM() { cleanupScriptingVM(); }
  bool hasVM() { return m_scriptingVM != nullptr; }
#endif
#endif
  /// The Rive Cloud endpoint this file's scripts reach; 0 is the host's.
  uint64_t cloudEndpoint() const { return m_cloudEndpoint; }

  DataResolver* dataResolver()
  {
    if (m_manifest)
    {
      return m_manifest.get()->as<ManifestAsset>();
    }
    return nullptr;
  }

  /// @returns the key custom properties of this name are read by, ~0u when
  /// the file, which may be null, names none. It scans, so resolve once.
  static uint32_t customPropertyKey(
      const File* file,
      const char* name,
      size_t length);

  /// @returns the file's manifest, or nullptr if it has none. Carries the
  /// string/path tables and the watermark record.
  ManifestAsset* manifest() const
  {
    return m_manifest ? m_manifest.get()->as<ManifestAsset>() : nullptr;
  }

#ifdef WITH_RIVE_TOOLS
  /// Strips FileAssetContents for FileAssets of given typeKeys.
  /// @param data the raw data of the file.
  /// @param result is an optional status result.
  /// @returns the data buffer of the file with the FileAssetContents objects
  /// stripped out.
  static const std::vector<uint8_t> stripAssets(
      Span<const uint8_t> data,
      std::set<uint16_t> typeKeys,
      ImportResult* result = nullptr);
#endif

#ifdef WITH_RIVE_SCRIPTING
  /// Whether a Luau script or shader with this signature status may be
  /// used. See import()'s requireSignedScripts.
  bool acceptsScript(bool verified) const
  {
    return acceptsScript(verified, m_requireSignedScripts);
  }
  static bool acceptsScript(bool verified, bool requireSignedScripts);
  /// What import() was given as requireSignedScripts; files this file's
  /// scripts decode are imported with it too.
  bool requiresSignedScripts() const { return m_requireSignedScripts; }
#endif

#ifdef TESTING
  FileAssetLoader* testing_getAssetLoader() const
  {
    return m_assetLoader.get();
  }
  const std::vector<DataConverter*>& testing_dataConverters() const
  {
    return m_DataConverters;
  }
#endif
#ifdef WITH_RIVE_TOOLS
  void setViewModelInstanceRegistrar(ViewModelInstanceRegistrar* registrar);
  /// The registrar last handed to this file, so whoever installed it can
  /// take it back and destroy it. Null once the file's destructor has run.
  ViewModelInstanceRegistrar* viewModelInstanceRegistrar() const
  {
    return m_viewModelInstanceRegistrar;
  }
  void registerViewModelInstance(
      ViewModelInstance* ptr,
      rcp<ViewModelInstance> ref) const;
  bool containsViewModelInstance(ViewModelInstance* ptr) const;
  void clearRuntimeViewModelInstances();
#endif

  /// Which of this file's global text styles every Text can share, and the
  /// shared instances (see TextStyleShareCache).
  TextStyleShareCache& textStyleShares() const { return *m_textStyleShares; }

  /// Rows this file's lists did not build because they would have nested in
  /// themselves (see ArtboardComponentList::maxRowNesting). An editor that
  /// sees it grow can tell its user why rows are missing.
  uint32_t refusedNestedListRows() const
  {
    return m_refusedNestedListRows.load(std::memory_order_relaxed);
  }
  void noteRefusedNestedListRow()
  {
    m_refusedNestedListRows.fetch_add(1, std::memory_order_relaxed);
  }

private:
  // Atomic: rows of one file can be built on several threads.
  std::atomic<uint32_t> m_refusedNestedListRows{0};

  ImportResult read(BinaryReader&, const RuntimeHeader&);
  ImportResult readObjects(
      BinaryReader&,
      const RuntimeHeader&,
      ImportStack&,
      Artboard** capturedArtboard,
      Artboard* body = nullptr,
      bool* resolveFailed = nullptr,
      LinearAnimation* animationBody = nullptr,
      ViewModelInstance* instanceBody = nullptr);
  std::unique_ptr<ArtboardInstance> instanceArtboard(Artboard* ab) const;
  /// Gives instance a watermark pre-roll when this file's manifest carries
  /// one and instance isn't itself the watermark. Only applied to the top
  /// level instances vended by artboardDefault/artboardAt/artboardNamed.
  void attachWatermark(ArtboardInstance* instance, const Artboard* source)
      const;

  /// The file's backboard. All Rive files have a single backboard
  /// where the artboards live. Initialized to null so that a File which
  /// is destroyed after a failed/partial import (before a Backboard object
  /// has been read) does not `delete` an uninitialized pointer.
  Backboard* m_backboard = nullptr;
  std::vector<std::unique_ptr<SelectionStyle>> m_selectionStyles;

  /// We just keep these alive for the life of this File
  std::vector<rcp<FileAsset>> m_fileAssets;

  std::vector<DataConverter*> m_DataConverters;

  std::vector<KeyFrameInterpolator*> m_keyframeInterpolators;
  std::vector<ScriptedInterpolator*> m_scriptedInterpolators;
  std::vector<ScrollPhysics*> m_scrollPhysics;

  /// List of artboards in the file. Each artboard encapsulates a set of
  /// Rive components and animations.
  std::vector<Artboard*> m_artboards;

#ifdef WITH_RIVE_TOOLS
  /// Artboards replaceArtboard() swapped out while instances of them were
  /// still alive. Not in m_artboards, so nothing new resolves to them.
  std::vector<Artboard*> m_retiredArtboards;
  /// Deletes the retired artboards whose last instance is gone.
  void deleteUnusedRetiredArtboards();
  /// Parallel to m_artboards; see artboardByteRange().
  std::vector<ArtboardByteRange> m_artboardByteRanges;
#endif
  /// Retained from read() so a single artboard, or a deferred animation
  /// body, can be decoded later: its table of contents types the properties
  /// this runtime doesn't know.
  RuntimeHeader m_header;
  /// FileImportOptions::deferDecoding, for animations, as this file was
  /// imported.
  bool m_deferAnimations = false;
  DeferredAnimationStats m_deferredAnimationStats;
  /// Skims the body of the [animation] just read, deferring it when it can.
  void deferAnimationBody(
      BinaryReader& reader,
      ImportStack& importStack,
      LinearAnimation* animation);

  /// FileImportOptions::deferDecoding, for artboards, as this file was
  /// imported. The default artboard is deferred only in tests
  /// (testing_deferDefaultArtboard).
  bool m_deferArtboards = false;
  bool m_deferDefaultArtboard = false;
  DeferredArtboardStats m_deferredArtboardStats;
  /// Set for the length of the import. A deferred body decodes during it
  /// only inside the import's own read (a reference looking up an instance,
  /// a Joystick reading its animations), whose BackboardImporter resolves
  /// what the body registers once the file is complete.
  bool m_importing = false;
  /// Kept from the import when it deferred artboards, for their bodies to
  /// resolve against: artboards by the ids the file's references use (which
  /// still count artboards that failed to import), and each artboard's
  /// component in the file's whole nesting graph.
  std::unordered_map<int, Artboard*> m_artboardLookup;
  std::unordered_map<const Artboard*, int> m_nestingComponents;
  /// Skims the body of the [artboard] just read and defers it when it can.
  /// Returns whether it did.
  bool deferArtboardBody(
      BinaryReader& reader,
      ImportStack& importStack,
      Artboard* artboard);
  /// Decodes a body deferArtboardBody deferred. Artboard::ensureDecoded.
  void decodeArtboardBody(Artboard* artboard);
  /// Lists and, once scripts have registered, initializes the scripted
  /// interpolators of an artboard decoded after the import.
  void adoptScriptedInterpolators(Artboard* artboard);
  /// Reads the keyed body deferAnimationBody deferred into [animation]
  /// (LinearAnimation::ensureDecoded, which holds the lock and initializes
  /// what this reads). Returns whether it read cleanly.
  bool decodeAnimationBody(
      LinearAnimation* animation,
      const DeferredAnimationBody& body);

  /// FileImportOptions::deferDecoding, for file level view model instances,
  /// as this file was imported.
  bool m_deferViewModelInstances = false;
  /// FileImportOptions::testing_runtimeFlags, set only in TESTING builds. It
  /// is declared in every build: test code compiled with TESTING links
  /// runtime libraries built without it (rive-cli's tests), and a member
  /// only one of them has would shift every member after it. It sits in the
  /// padding before m_cloudEndpoint, so File doesn't grow.
  int16_t m_testingRuntimeFlags = -1;
  // FileImportOptions::cloudEndpoint, owned by this file.
  uint64_t m_cloudEndpoint = 0;
  // FileImportOptions::ffiGrants, retained by the file for its life and
  // passed to each WasmScriptingVM before start.
  uint32_t m_ffiGrants = 0;
  DeferredViewModelInstanceStats m_deferredViewModelInstanceStats;
  /// Skims the values of the file level [instance] just read and defers
  /// them when it can. Returns whether it did.
  bool deferViewModelInstanceBody(
      BinaryReader& reader,
      ImportStack& importStack,
      ViewModelInstance* instance);
  /// Reads the values deferViewModelInstanceBody deferred into [instance]
  /// (ViewModel::ensureDecoded, which holds the lock). Returns whether it
  /// read cleanly.
  bool decodeViewModelInstanceBody(
      ViewModelInstance* instance,
      const DeferredViewModelInstanceBody& body);
#ifdef WITH_RIVE_SCRIPTING_LUAU
  /// registerScripts initialized the scripted interpolators, so those of an
  /// artboard decoded later are initialized as it decodes.
  bool m_scriptedInterpolatorsInitialized = false;
#endif
  /// The import's artboard lookup and nesting components, which its
  /// BackboardImporter hands over as it resolves.
  void keepArtboardResolution(
      std::unordered_map<int, Artboard*> lookup,
      std::unordered_map<const Artboard*, int> nestingComponents);
  friend class Artboard;
  friend class BackboardImporter;
  friend class DataBindPathImporter;
  friend class LinearAnimation;
  friend class ViewModel;

  /// Objects read from the file that nothing else took.
  std::vector<std::unique_ptr<Core>> m_unowned;

  /// List of view models in the file. They may outlive the file if viewmodel
  /// instances are still needed after the file is destroyed
  std::vector<ViewModel*> m_ViewModels;

  /// List of view models instances in the file. We keep this list to keep
  /// them alive during the lifetime of this file. This list does not hold a
  /// reference to instances created by users.
  std::vector<rcp<ViewModelInstance>> m_ViewModelInstances;

  /// One runtime per view model, made on its first lookup. Lookups return raw
  /// pointers, so the file keeps the runtimes until it is destroyed.
  mutable std::unordered_map<const ViewModel*, rcp<ViewModelRuntime>>
      m_viewModelRuntimes;
  std::vector<DataEnum*> m_Enums;

  Factory* m_factory;

  std::unique_ptr<TextStyleShareCache> m_textStyleShares;

  /// The helper used to load assets when they're not provided in-band
  /// with the file.
  rcp<FileAssetLoader> m_assetLoader;

#ifdef WITH_RIVE_SCRIPTING
  void registerScripts();
  bool m_requireSignedScripts = false;
#endif
#ifdef WITH_RIVE_SCRIPTING
  [[maybe_unused]] ScriptingVMSlot m_scriptingVM = nullptr;
#endif
#ifdef WITH_RIVE_SCRIPTING_LUAU
  void makeScriptingVM();
  void cleanupScriptingVM();
  void routeScriptingToImportFactory(ScriptingContext* context);
#endif
#ifdef WITH_RIVE_SCRIPTING_WASM
public:
  // One VM per script module asset; each ScriptAsset resolves through its
  // own module's VM.
  /// Editor preview lane: replace the file's wasm VMs with one built
  /// outside import, rebinding every ScriptAsset to it.
  /// Ownership transfers to the file, matching import-time VMs.
  void adoptWasmScriptingVM(std::unique_ptr<WasmScriptingVM> vm);
  /// Apply a module registration ref from the editor lane to every
  /// ScriptAsset carrying moduleName (a library's script can be there
  /// twice: its own record and the importing file's proxy); returns false
  /// when none matches.
  bool applyWasmRegistration(const std::string& moduleName, int ref);
  /// Requires registryName on the adopted VM once and binds the result to
  /// every ScriptAsset carrying moduleName; the editor registers by
  /// workspace id, which is not the asset's module name.
  bool registerWasmScript(
      const std::string& moduleName,
      const std::string& registryName);
  /// The ScriptAsset carrying moduleName, null when none does.
  ScriptAsset* scriptAsset(const std::string& moduleName) const;

  WasmScriptingVM* wasmScriptingVM()
  {
    return m_wasmVMs.empty() ? nullptr : m_wasmVMs.front().get();
  }
  const std::vector<std::unique_ptr<WasmScriptingVM>>& wasmVMs() const
  {
    return m_wasmVMs;
  }

  /// Whether a script module was read before a library it links to had
  /// loaded. Its scripts start when the last of them arrives, so artboard
  /// instances made before then run none of them.
  bool scriptsAwaitLibraries() const { return !m_waitingModules.empty(); }
  /// Starts each script module whose libraries have all loaded since the file
  /// was read. A library's module calls it as its bytes arrive. On the web
  /// the host then prepares and starts the scripts as it does after a load.
  /// False when one of them did not start.
  bool startWaitingScripts();
  /// Why a script module did not link with its libraries, empty when each
  /// did. Its scripts never run.
  const std::string& scriptLibraryError() const { return m_scriptLibraryError; }

  /// Per-frame arena rewind, handle reap and leak check for every wasm VM.
  /// Returns their warnings a line each, or null, valid until the next call.
  const char* frameBoundary();

#ifdef __EMSCRIPTEN__
  /// On the web import leaves the script VMs registered with the page but
  /// not running, so the host can instantiate their modules asynchronously.
  /// Call once that is done and before making artboard instances.
  void startScripts();
#endif

private:
  // A module read before its libraries loaded, and the scripts that are its.
  struct WaitingModule
  {
    ScriptModuleAsset* module;
    std::vector<ScriptAsset*> scripts;
  };
  std::vector<WaitingModule> m_waitingModules;
  std::string m_scriptLibraryError;
  // Links a module's libraries into it and makes its VM, null when it
  // cannot start.
  WasmScriptingVM* startScriptModule(ScriptModuleAsset* module);
  // Hands a script to its module's VM: at once natively, when the scripts
  // start on the web.
  void registerScriptOn(WasmScriptingVM* vm, ScriptAsset* script);
#ifdef __EMSCRIPTEN__
  struct DeferredScript
  {
    WasmScriptingVM* vm;
    ScriptAsset* script;
  };
  std::vector<DeferredScript> m_deferredScripts;
#endif
#endif
#ifdef WITH_RIVE_SCRIPTING
  WasmVMsSlot m_wasmVMs;
  std::string m_frameBoundaryReport;
#endif

  rcp<ViewModelInstance> copyViewModelInstance(
      ViewModelInstance* viewModelInstance,
      std::unordered_map<ViewModelInstance*, rcp<ViewModelInstance>>&
          instancesMap,
      size_t depth = 1) const;

  void completeViewModelProperties(
      ViewModelInstance* viewModelInstance,
      std::unordered_set<ViewModelInstance*>& visited,
      size_t depth = 1);

  // `creating` holds the view models on the current path, so one that
  // contains itself (directly or through others) ends the recursion.
  // `budget` counts the instances the outermost call may still create.
  rcp<ViewModelInstance> createViewModelInstance(
      ViewModel* viewModel,
      std::vector<const ViewModel*>& creating,
      size_t& budget) const;

  ViewModelRuntime* viewModelRuntime(ViewModel* viewModel) const;

  uint32_t findViewModelId(ViewModel* search) const;
#ifdef WITH_RIVE_TOOLS
  mutable ViewModelInstanceRegistrar* m_viewModelInstanceRegistrar = nullptr;
#endif

  rcp<FileAsset> m_manifest = nullptr;

  bool m_hasAudio = false;
};
} // namespace rive
#endif
