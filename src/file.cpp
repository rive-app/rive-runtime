#include "rive/file.hpp"
#include "scripted/engine_dispatch.hpp"
#include <utility>
#ifdef WITH_RIVE_SCRIPTNET
#include "rive/scriptnet/net.hpp"
#endif
#include "rive/artboard_clusters.hpp"
#include "rive/deferred_decode_lock.hpp"

#include <algorithm>
#include <mutex>

#include "rive/bindable_artboard.hpp"
#include "rive/runtime_header.hpp"
#include "rive/layout_component.hpp"
#include "rive/watermark.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/animation/animation.hpp"
#include "rive/artboard_component_list.hpp"
#include "rive/artboard_referencer.hpp"
#include "rive/core/field_types/core_color_type.hpp"
#include "rive/core/field_types/core_double_type.hpp"
#include "rive/core/field_types/core_string_type.hpp"
#include "rive/core/field_types/core_bool_type.hpp"
#include "rive/core/field_types/core_uint_type.hpp"
#include "rive/generated/animation/listener_types/listener_input_type_semantic_base.hpp"
#include "rive/generated/core_registry.hpp"
#include "rive/animation/listener_types/listener_input_type_semantic.hpp"
#include "rive/importers/artboard_importer.hpp"
#include "rive/importers/backboard_importer.hpp"
#include "rive/importers/bindable_property_importer.hpp"
#include "rive/importers/data_converter_group_importer.hpp"
#include "rive/importers/data_converter_formula_importer.hpp"
#include "rive/importers/enum_importer.hpp"
#include "rive/importers/file_asset_importer.hpp"
#include "rive/importers/manifest_asset_importer.hpp"
#include "rive/importers/text_asset_importer.hpp"
#include "rive/text/text_style_global.hpp"
#include "rive/text/text.hpp"
#include "rive/importers/import_stack.hpp"
#include "rive/importers/runtime_object_reader.hpp"
#ifdef WITH_RIVE_SCRIPTING
#ifdef WITH_RIVE_SCRIPTING_LUAU
#include "rive/lua/rive_lua_libs.hpp"
#include "rive/lua/lua_state.hpp"
#include "rive/lua/luau_runtime.hpp"
#endif
#endif
#include "rive/importers/keyed_object_importer.hpp"
#include "rive/importers/keyed_property_importer.hpp"
#include "rive/importers/linear_animation_importer.hpp"
#include "rive/importers/scripted_object_importer.hpp"
#include "rive/importers/state_machine_importer.hpp"
#include "rive/importers/state_machine_listener_importer.hpp"
#include "rive/importers/state_machine_layer_importer.hpp"
#include "rive/importers/layer_state_importer.hpp"
#include "rive/importers/state_transition_importer.hpp"
#include "rive/importers/state_machine_layer_component_importer.hpp"
#include "rive/importers/transition_viewmodel_condition_importer.hpp"
#include "rive/importers/listener_input_type_gamepad_importer.hpp"
#include "rive/importers/listener_input_type_keyboard_importer.hpp"
#include "rive/importers/listener_input_type_semantic_importer.hpp"
#include "rive/importers/viewmodel_importer.hpp"
#include "rive/importers/viewmodel_instance_importer.hpp"
#include "rive/importers/viewmodel_instance_list_importer.hpp"
#include "rive/importers/data_bind_path_importer.hpp"
#include "rive/animation/blend_state_transition.hpp"
#include "rive/animation/any_state.hpp"
#include "rive/animation/entry_state.hpp"
#include "rive/animation/exit_state.hpp"
#include "rive/animation/animation_state.hpp"
#include "rive/animation/blend_state_1d_input.hpp"
#include "rive/animation/blend_state_1d_viewmodel.hpp"
#include "rive/animation/blend_state_direct.hpp"
#include "rive/animation/transition_property_viewmodel_comparator.hpp"
#include "rive/constraints/scrolling/scroll_physics.hpp"
#include "rive/data_bind/data_bind.hpp"
#include "rive/data_bind/data_bind_path.hpp"
#include "rive/data_bind/bindable_property.hpp"
#include "rive/data_bind/bindable_property_artboard.hpp"
#include "rive/data_bind/bindable_property_asset.hpp"
#include "rive/data_bind/bindable_property_viewmodel.hpp"
#include "rive/data_bind/bindable_property_number.hpp"
#include "rive/data_bind/bindable_property_string.hpp"
#include "rive/data_bind/bindable_property_color.hpp"
#include "rive/data_bind/bindable_property_enum.hpp"
#include "rive/data_bind/bindable_property_integer.hpp"
#include "rive/data_bind/bindable_property_boolean.hpp"
#include "rive/data_bind/bindable_property_trigger.hpp"
#include "rive/data_bind/bindable_property_asset.hpp"
#include "rive/data_bind/converters/data_converter_group.hpp"
#include "rive/data_bind/converters/data_converter_number_to_list.hpp"
#include "rive/assets/file_asset.hpp"
#include "rive/assets/audio_asset.hpp"
#include "rive/assets/blob_asset.hpp"
#include "rive/assets/script_asset.hpp"
#include "rive/assets/script_module_asset.hpp"
#ifdef WITH_RIVE_SCRIPTING_WASM
#include "rive/wasm/wasm_link.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"
#include "rive/wasm/wasm_runtime.hpp"
#ifdef __EMSCRIPTEN__
#include "rive/wasm/browser_scripting_vm.hpp"
#endif
#endif
#include "rive/assets/shader_asset.hpp"
#include "rive/assets/file_asset_contents.hpp"
#include "rive/scripted/scripted_drawable.hpp"
#include "rive/scripted/scripted_layout.hpp"
#include "rive/scripted/scripted_transition.hpp"
#include "rive/scripted/scripted_object.hpp"
#include "rive/scripted/scripted_path_effect.hpp"
#include "rive/scripted/scripted_interpolator.hpp"
#include "rive/viewmodel/viewmodel.hpp"
#include "rive/viewmodel/data_enum.hpp"
#include "rive/viewmodel/viewmodel_instance.hpp"
#include "rive/viewmodel/viewmodel_instance_list.hpp"
#include "rive/viewmodel/viewmodel_instance_viewmodel.hpp"
#include "rive/viewmodel/viewmodel_instance_number.hpp"
#include "rive/viewmodel/viewmodel_instance_string.hpp"
#include "rive/viewmodel/viewmodel_property_viewmodel.hpp"
#include "rive/viewmodel/viewmodel_property_string.hpp"
#include "rive/viewmodel/viewmodel_property_number.hpp"
#include "rive/viewmodel/viewmodel_property_enum.hpp"
#include "rive/viewmodel/viewmodel_property_enum_custom.hpp"
#include "rive/viewmodel/viewmodel_property_enum_system.hpp"
#include "rive/viewmodel/viewmodel_property_list.hpp"
#include "rive/viewmodel/viewmodel_property_trigger.hpp"
#include "rive/viewmodel/viewmodel_property_symbol_list_index.hpp"
#include "rive/viewmodel/runtime/viewmodel_runtime.hpp"
#include "rive/view_model_type.hpp"

// Default namespace for Rive Cpp code
using namespace rive;

// Bounds on building a view model instance with everything it nests, which a
// downloaded file controls: deeper than an authored file nests, and more
// instances than one holds. Past either, nested references stay empty.
static constexpr size_t kMaxViewModelNesting = 256;
static constexpr size_t kMaxViewModelInstances = 100000;

#if defined(DEBUG)
std::atomic<size_t> File::debugTotalFileCount{0};
#endif

#if !defined(RIVE_FMT_U64)
#if defined(__ANDROID__)
#if INTPTR_MAX == INT64_MAX
#define RIVE_FMT_U64 "%lu"
#define RIVE_FMT_I64 "%ld"
#else
#define RIVE_FMT_U64 "%llu"
#define RIVE_FMT_I64 "%lld"
#endif
#elif defined(_WIN32)
#define RIVE_FMT_U64 "%lld"
#define RIVE_FMT_I64 "%llu"
#else
#include <inttypes.h>
#define RIVE_FMT_U64 "%" PRIu64
#define RIVE_FMT_I64 "%" PRId64
#endif
#endif

// Import a single Rive runtime object.
// Used by the file importer.
#ifdef WITH_RIVE_SCRIPTING_WASM
// Requires the script's module on vm and binds the result: a protocol
// script's module result is its generator.
static bool registerWasmScriptOn(
    WasmScriptingVM* vm,
    ScriptAsset* script,
    const std::string& registryName,
    int* outRef = nullptr)
{
  int resultRef = 0;
  bool required = vm->requireModule(registryName, &resultRef);
  if (outRef != nullptr)
  {
    *outRef = resultRef;
  }
  // A module-only script has no generator to bind, and an AnimaScript
  // module registers nothing at all (its imports resolve at compile time),
  // so its require failing is expected. Not printed: every build would
  // otherwise report one line per module.
  if (!required && !script->isModule())
  {
    fprintf(
        stderr,
        "wasm script module '%s' failed: %s\n",
        registryName.c_str(),
        vm->lastError().c_str());
  }
  else if (!script->isModule() && resultRef != 0)
  {
    script->registrationComplete(resultRef);
  }
  script->wasmBackend(vm);
  return required;
}

// The VM a module asset runs on, or null with the reason printed.
static std::unique_ptr<WasmScriptingVM> startModule(
    ScriptModuleAsset* module,
    Factory* factory,
    uint32_t ffiGrants)
{
  // Booting a module of Luau compiled to wasm can fault under AOT.
  if (module->language() == (uint32_t)ScriptModuleAsset::Language::luau)
  {
    fprintf(
        stderr,
        "%sLuau wasm modules are no longer supported\n",
        WasmScriptingVM::kModuleStartFailed);
    return nullptr;
  }
#ifdef __EMSCRIPTEN__
  return BrowserScriptingVM::make(module->module(), factory, ffiGrants);
#else
  if (!WasmScriptingVM::startsModules())
  {
    return nullptr;
  }
  std::string error;
  auto* engine = wasmProvider().resolve();
  if (!engine)
  {
    static std::once_flag warned;
    std::call_once(warned, [] {
      fprintf(
          stderr,
          "%sAnimaScript engine unavailable\n",
          WasmScriptingVM::kModuleStartFailed);
    });
    return nullptr;
  }
  auto vm = engine->create(module->module(), factory, error, ffiGrants);
  if (vm == nullptr && !error.empty())
  {
    fprintf(
        stderr,
        "%s%s\n",
        WasmScriptingVM::kModuleStartFailed,
        error.c_str());
  }
  return vm;
#endif
}

void File::adoptWasmScriptingVM(std::unique_ptr<WasmScriptingVM> vm)
{
#ifdef __EMSCRIPTEN__
  // They point at the VMs being replaced.
  m_deferredScripts.clear();
#endif
  m_waitingModules.clear();
  m_wasmVMs.clear();
  vm->viewModels(&m_ViewModels);
  vm->file(this);
  WasmScriptingVM* raw = vm.get();
  m_wasmVMs.push_back(std::move(vm));
  for (auto& asset : m_fileAssets)
  {
    if (asset->is<ScriptAsset>())
    {
      auto script = asset->as<ScriptAsset>();
      script->wasmBackend(raw);
      // Refs minted by the replaced VM mean nothing to this one.
      script->generatorFunctionRef(0);
    }
  }
}

ScriptAsset* File::scriptAsset(const std::string& moduleName) const
{
  for (auto& asset : m_fileAssets)
  {
    if (asset->is<ScriptAsset>() &&
        asset->as<ScriptAsset>()->moduleName() == moduleName)
    {
      return asset->as<ScriptAsset>();
    }
  }
  return nullptr;
}

// Every record of a module takes its registration, not only the first: an
// editor's file can hold one script twice under one name (a library's own
// record, and the importing file's proxy of it, which its objects name), and
// an artboard the host instances itself (a plugin's view, a nested artboard)
// resolves its scripts by record. Importing a .riv binds each record the
// same way.
bool File::registerWasmScript(
    const std::string& moduleName,
    const std::string& registryName)
{
  WasmScriptingVM* vm = wasmScriptingVM();
  if (vm == nullptr)
  {
    return false;
  }
  bool found = false;
  bool required = false;
  int ref = 0;
  for (auto& asset : m_fileAssets)
  {
    if (!asset->is<ScriptAsset>() ||
        asset->as<ScriptAsset>()->moduleName() != moduleName)
    {
      continue;
    }
    auto* script = asset->as<ScriptAsset>();
    if (!found)
    {
      // Required once; the others share its result.
      found = true;
      required = registerWasmScriptOn(vm, script, registryName, &ref);
      continue;
    }
    if (!script->isModule() && ref != 0)
    {
      script->registrationComplete(ref);
    }
    script->wasmBackend(vm);
  }
  return found && required;
}

bool File::applyWasmRegistration(const std::string& moduleName, int ref)
{
  bool found = false;
  for (auto& asset : m_fileAssets)
  {
    if (!asset->is<ScriptAsset>())
    {
      continue;
    }
    auto* script = asset->as<ScriptAsset>();
    if (script->moduleName() == moduleName)
    {
      if (!script->isModule() && ref != 0)
      {
        script->registrationComplete(ref);
      }
      found = true;
    }
  }
  return found;
}
#endif

bool File::deterministicMode = false;
#ifdef TESTING
std::atomic<int> File::deferredArtboardDecodeCount{0};
std::atomic<int> File::deferredViewModelInstanceDecodeCount{0};
FileImportOptions File::testing_defaultImportOptions;
#endif
int File::deterministicSeed = 1;

const FileImportOptions& File::defaultImportOptions()
{
#ifdef TESTING
  return testing_defaultImportOptions;
#else
  static const FileImportOptions defaults;
  return defaults;
#endif
}

File::File(Factory* factory, rcp<FileAssetLoader> assetLoader)
    : m_factory(factory)
    , m_textStyleShares(std::make_unique<TextStyleShareCache>(this))
    , m_assetLoader(std::move(assetLoader))
{
#if defined(DEBUG)
  debugTotalFileCount++;
#endif
  assert(factory);
}

File::~File()
{
#if defined(DEBUG)
  debugTotalFileCount--;
#endif
#ifdef WITH_RIVE_SCRIPTNET
  scriptnet::removeCloudEndpoint(m_cloudEndpoint);
#endif
#ifdef WITH_RIVE_SCRIPTING_LUAU
  cleanupScriptingVM();
#endif
#ifdef WITH_RIVE_SCRIPTING_WASM
  // Release the wasm VMs before the artboards, as cleanupScriptingVM does
  // the Luau one. A VM sweeps the host objects behind its live handles when
  // it goes, and those include artboard instances its scripts were handed
  // (an Artboard input, instance()): their state machines' listener groups
  // read this file's StateMachineListener and FocusData definitions on the
  // way out, so the VMs must not outlive the artboards that own them. The
  // VM's ScriptBackend detaches its remaining scripted objects, so those in
  // the artboards deleted below find no VM to call.
#ifdef __EMSCRIPTEN__
  m_deferredScripts.clear();
#endif
  // An asset can outlive the file in whoever is still loading it.
  for (auto& asset : m_fileAssets)
  {
    if (asset->is<ScriptModuleAsset>())
    {
      asset->as<ScriptModuleAsset>()->file(nullptr);
    }
  }
  m_wasmVMs.clear();
  // Each VM snapshotted its grants at start, so none still reads the set.
  if (m_ffiGrants != 0)
  {
    // Only a successful retain sets m_ffiGrants. Providers stay loaded.
    wasmProvider().active()->releaseGrantSet(m_ffiGrants);
    m_ffiGrants = 0;
  }
#endif
  // Shared text style instances reference the artboards and view models
  // below (and are gone with their last user, before this).
  m_textStyleShares = nullptr;
  for (auto artboard : m_artboards)
  {
    delete artboard;
  }
#ifdef WITH_RIVE_TOOLS
  for (auto artboard : m_retiredArtboards)
  {
    delete artboard;
  }
#endif
  for (auto& viewModel : m_ViewModels)
  {
    // Instances can keep a view model alive past its file; createInstance
    // must find no file rather than this freed one, and nothing can decode
    // what the import deferred without it.
    viewModel->discardDeferredInstanceBodies();
    viewModel->file(nullptr);
    viewModel->unref();
  }
#ifdef WITH_RIVE_TOOLS
  m_viewModelInstanceRegistrar = nullptr;
#endif
  for (auto& enumData : m_Enums)
  {
    enumData->unref();
  }
  for (auto& dataConverter : m_DataConverters)
  {
    delete dataConverter;
  }
  for (auto& keyframeInterpolator : m_keyframeInterpolators)
  {
    delete keyframeInterpolator;
  }
  for (auto& physics : m_scrollPhysics)
  {
    delete physics;
  }
  delete m_backboard;
}

rcp<File> File::import(
    Span<const uint8_t> bytes,
    Factory* factory,
    ImportResult* result,
    rcp<FileAssetLoader> assetLoader,
    ScriptingVM* vm,
    bool requireSignedScripts,
    const FileImportOptions& options)
{
#ifdef WITH_RIVE_SCRIPTNET
  // The file owns the endpoint once it exists; an import that fails before
  // then releases it here.
  struct EndpointGuard
  {
    uint64_t id;
    ~EndpointGuard() { scriptnet::removeCloudEndpoint(id); }
  } endpointGuard{options.cloudEndpoint};
#endif
  if (factory == nullptr)
  {
    // Every artboard stores this factory and the first ShapePaint to
    // initialize calls through it (`ShapePaint::initRenderPaint` ->
    // `factory->makeRenderPaint()`), so a null factory here does not fault
    // until deep inside `Artboard::initialize` with no trace of the caller
    // that supplied it. Fail the import where the mistake was made.
    fprintf(stderr, "File::import requires a non-null Factory.\n");
    if (result)
    {
      *result = ImportResult::malformed;
    }
    return nullptr;
  }
  factory->reserveForImport(bytes.size());
  BinaryReader reader(bytes);
  RuntimeHeader header;
  if (!RuntimeHeader::read(reader, header))
  {
    fprintf(stderr, "Bad header\n");
    if (result)
    {
      *result = ImportResult::malformed;
    }
    return nullptr;
  }
  if (header.majorVersion() != majorVersion)
  {
    fprintf(
        stderr,
        "Unsupported version %u.%u expected %u.%u.\n",
        header.majorVersion(),
        header.minorVersion(),
        majorVersion,
        minorVersion);
    if (result)
    {
      *result = ImportResult::unsupportedVersion;
    }
    return nullptr;
  }
  auto file = make_rcp<File>(factory, std::move(assetLoader));
#ifdef WITH_RIVE_SCRIPTING_WASM
  // The file holds its own reference for its life (released in ~File), so
  // the host may release its own right after import.
  if (options.ffiGrants != 0)
  {
    if (auto* engine = wasmProvider().resolve())
    {
      engine->retainGrantSet(options.ffiGrants);
      file->m_ffiGrants = options.ffiGrants;
    }
  }
#endif
#ifdef WITH_RIVE_SCRIPTNET
  file->m_cloudEndpoint = std::exchange(endpointGuard.id, 0);
#endif
#ifdef TESTING
  file->m_deferAnimations = options.deferDecoding &&
                            options.testing_deferAnimations;
  file->m_deferArtboards = options.deferDecoding &&
                           options.testing_deferArtboards;
  file->m_deferDefaultArtboard = file->m_deferArtboards &&
                                 options.testing_deferDefaultArtboard;
  file->m_deferViewModelInstances = options.deferDecoding &&
                                    options.testing_deferViewModelInstances;
#else
  file->m_deferAnimations = options.deferDecoding;
  file->m_deferArtboards = options.deferDecoding;
  file->m_deferViewModelInstances = options.deferDecoding;
#endif
#ifdef TESTING
  file->m_testingRuntimeFlags = options.testing_runtimeFlags;
#endif
#ifdef WITH_RIVE_SCRIPTING
  file->m_requireSignedScripts = requireSignedScripts;
#else
  (void)requireSignedScripts;
#endif
#ifdef WITH_RIVE_SCRIPTING_LUAU
  if (vm != nullptr)
  {
    file->setScriptingVM(ref_rcp(vm));
  }
#else
  (void)vm;
#endif

  auto readResult = file->read(reader, header);
  if (result)
  {
    *result = readResult;
  }
  if (readResult != ImportResult::success)
  {
    file.reset(nullptr);
  }
  return file;
}

bool File::defersCollapsedNestedArtboards() const
{
  auto flag = BackboardRuntimeFlags::deferCollapsedNestedArtboards;
#ifdef TESTING
  if (m_testingRuntimeFlags >= 0)
  {
    return (m_testingRuntimeFlags & static_cast<uint8_t>(flag)) != 0;
  }
#endif
  bool versioned = m_header.majorVersion() > 7 ||
                   (m_header.majorVersion() == 7 &&
                    m_header.minorVersion() >= 6);
  return versioned && m_backboard != nullptr &&
         m_backboard->hasRuntimeFlag(flag);
}

ImportResult File::read(BinaryReader& reader, const RuntimeHeader& header)
{
  // Keep the header: re-importing a single artboard, or decoding a deferred
  // animation body, later needs its property table to decode objects. The
  // argument is the importer's local, so deferred bodies point at this copy.
  m_header = header;
  ImportStack importStack;
  importStack.version(header.majorVersion(), header.minorVersion());
  m_importing = true;
  auto result = readObjects(reader, header, importStack, nullptr);
  m_importing = false;
  if (result != ImportResult::success)
  {
    return result;
  }

#ifdef WITH_RIVE_SCRIPTING
  for (const auto& asset : m_fileAssets)
  {
    if (asset->is<ShaderAsset>())
    {
      asset->as<ShaderAsset>()->finishImport();
    }
  }
  registerScripts();
#endif
  return result;
}

namespace
{
// The import running on this thread, if any: an animation body decoded
// inside it (a Joystick reads its animations as its artboard initializes)
// hands its binds' converter references to its BackboardImporter
// (File::decodeAnimationBody).
struct ActiveImport
{
  const File* file = nullptr;
  ImportStack* stack = nullptr;
};
thread_local ActiveImport t_activeImport;

// Sets t_activeImport for one readObjects, restoring the outer one on every
// way out.
class ActiveImportScope
{
public:
  ActiveImportScope(const File* file, ImportStack* stack)
      : m_previous(t_activeImport)
  {
    t_activeImport = {file, stack};
  }
  ~ActiveImportScope() { t_activeImport = m_previous; }

private:
  ActiveImport m_previous;
};
} // namespace

/// Reads objects from [reader] into [importStack] until the stream ends.
///
/// With [capturedArtboard] and [body] null this is the whole-file path:
/// artboards are appended to m_artboards and their byte ranges recorded. A
/// non-null [capturedArtboard] instead captures the single artboard the
/// stream contains and leaves m_artboards alone, which is how one artboard is
/// re-imported in place. A non-null [body] reads the deferred body of that
/// artboard, whose record the import already read (decodeArtboardBody), and
/// a non-null [animationBody] the deferred keyed body of that animation
/// (decodeAnimationBody), and a non-null [instanceBody] the deferred values
/// of that view model instance (decodeViewModelInstanceBody).
///
/// Resolves [importStack] before returning. That has to happen here rather
/// than in the caller: importers hold pointers to locals of this function
/// (inBandContent), and resolve() dereferences them. [resolveFailed] says
/// whether a failure came from that resolve rather than from the reading.
ImportResult File::readObjects(
    BinaryReader& reader,
    const RuntimeHeader& header,
    ImportStack& importStack,
    Artboard** capturedArtboard,
    Artboard* body,
    bool* resolveFailed,
    LinearAnimation* animationBody,
    ViewModelInstance* instanceBody)
{
  const bool wholeFile = capturedArtboard == nullptr && body == nullptr &&
                         animationBody == nullptr && instanceBody == nullptr;
  ActiveImportScope activeImport(this, &importStack);
#ifdef WITH_RIVE_SCRIPTING
  std::vector<InBandContent> inBandContent;
#endif
  // TODO: @hernan consider moving this to a special importer. It's not that
  // simple because Core doesn't have a typeKey, so it should be treated as
  // a special case. In any case, it's not that bad having it here for now.
  // A body's first records are the binds on its artboard's own record (an
  // animation's or an instance's, which have none, as eager import reads
  // them).
  Core* lastBindableObject = body != nullptr ? static_cast<Core*>(body)
                             : animationBody != nullptr
                                 ? static_cast<Core*>(animationBody)
                                 : instanceBody;
  // Hold the failures instead and free them once the stack has resolved.
  // Artboard::validateObjects() parks its invalid objects for the same
  // reason. This vector outlives the resolve() below and is unwound on
  // every path out, early returns included.
  std::vector<std::unique_ptr<Core>> discarded;
#ifdef WITH_RIVE_TOOLS
  // Start of the object about to be read, so an Artboard's run can be
  // measured from its own first byte.
  const uint8_t* const streamStart = reader.position();
#endif
  while (!reader.reachedEnd())
  {
#ifdef WITH_RIVE_TOOLS
    const size_t objectStart = (size_t)(reader.position() - streamStart);
#endif
    bool malformed = false;
    auto object = readRuntimeObject(reader, header, malformed);
    if (malformed)
    {
      return ImportResult::malformed;
    }
    if (object == nullptr)
    {
      // Whatever follows an object that could not be read binds to it, not
      // to the object before it: a DataBind left on that one would write
      // its property through a pointer to some other type.
      lastBindableObject = nullptr;
      importStack.readNullObject();
      continue;
    }
    if ((body != nullptr || animationBody != nullptr) && object->is<Artboard>())
    {
      // A body ends where the next artboard starts (skimArtboardBody).
      delete object;
      return ImportResult::malformed;
    }
    if (animationBody != nullptr &&
        (object->is<LinearAnimation>() || object->is<StateMachine>()))
    {
      // An animation's body ends where these start (skimAnimationBody).
      delete object;
      return ImportResult::malformed;
    }
    if (instanceBody != nullptr &&
        (object->is<ViewModelInstance>() || object->is<ViewModel>() ||
         object->is<Artboard>()))
    {
      // An instance's body ends where these start
      // (skimViewModelInstanceBody).
      delete object;
      return ImportResult::malformed;
    }
    // A second backboard would resolve the first's references before the
    // artboards they sit on are ready, which lets one nest itself.
    if (object->is<Backboard>() &&
        importStack.latest<BackboardImporter>(Backboard::typeKey) != nullptr)
    {
      delete object;
      return ImportResult::malformed;
    }
    if (!object->is<DataBind>())
    {
      lastBindableObject = object;
    }
    else if (lastBindableObject != nullptr)
    {
      object->as<DataBind>()->target(lastBindableObject);
    }
    // Ids are indices into the artboard's object list, numbered by the
    // exporter in stream order. Claim this object's index before import()
    // can fail, so a failed object still holds its place and every id
    // after it keeps pointing at the right object.
    auto slotImporter = importStack.latest<ArtboardImporter>(
        ArtboardBase::typeKey);
    size_t slot = 0;
    if (slotImporter != nullptr && object->claimsArtboardSlot(importStack))
    {
      slot = slotImporter->addComponent(object);
    }
    else
    {
      slotImporter = nullptr;
    }
    if (object->import(importStack) == StatusCode::Ok)
    {
      switch (object->coreType())
      {
        case Backboard::typeKey:
          m_backboard = object->as<Backboard>();
          break;
        case SelectionStyle::typeKey:
          m_selectionStyles.emplace_back(object->as<SelectionStyle>());
          break;
        case Artboard::typeKey:
        {
          Artboard* ab = object->as<Artboard>();
          ab->m_Factory = m_factory;
#ifdef WITH_RIVE_TOOLS
          // Before any instance exists, so every one is counted.
          ab->m_instanceCount = make_rcp<ArtboardInstanceCount>();
#endif
          if (wholeFile)
          {
#ifdef WITH_RIVE_TOOLS
            // This artboard's run starts here and ends where the
            // next one starts (closed out below), so ranges stay
            // contiguous.
            if (!m_artboardByteRanges.empty())
            {
              m_artboardByteRanges.back().end = objectStart;
            }
            m_artboardByteRanges.push_back({objectStart, objectStart});
#endif
            m_artboards.push_back(ab);
          }
          else
          {
            *capturedArtboard = ab;
          }
        }
        break;
        case ImageAsset::typeKey:
        case FontAsset::typeKey:
        case AudioAsset::typeKey:
        case BlobAsset::typeKey:
        case ScriptAsset::typeKey:
        case ScriptModuleAsset::typeKey:
        case ShaderAsset::typeKey:
        {
          auto fa = object->as<FileAsset>();
          m_fileAssets.push_back(rcp<FileAsset>(fa));
          if (object->coreType() == AudioAsset::typeKey)
          {
            m_hasAudio = true;
          }
        }
        break;
        case ViewModel::typeKey:
        {
          auto vmc = object->as<ViewModel>();
          m_ViewModels.push_back(vmc);
          break;
        }
        case DataEnum::typeKey:
        case DataEnumCustom::typeKey:
        {
          auto de = object->as<DataEnum>();
          m_Enums.push_back(de);
          break;
        }
        case ViewModelPropertyEnumCustom::typeKey:
        {
          auto vme = object->as<ViewModelPropertyEnumCustom>();
          if (vme->enumId() < m_Enums.size())
          {
            vme->dataEnum(m_Enums[vme->enumId()]);
          }
        }
        break;
        case UserInput::typeKey:
          if (slotImporter == nullptr)
          {
            m_unowned.emplace_back(object);
          }
          break;
        case Animation::typeKey:
        case ViewModelComponent::typeKey:
        case DataEnumSystem::typeKey:
          m_unowned.emplace_back(object);
          break;
      }
    }
    else
    {
      if (lastBindableObject == object)
      {
        lastBindableObject = nullptr;
      }
      fprintf(
          stderr,
          "Failed to import object of type %d\n",
          object->coreType());
      if (slotImporter != nullptr)
      {
        // Keep the index, but the artboard must not hold an object
        // that discarded is about to free.
        slotImporter->releaseSlot(slot);
      }
      discarded.emplace_back(object);
      continue;
    }
    std::unique_ptr<ImportStackObject> stackObject = nullptr;
    auto stackType = object->coreType();

    switch (stackType)
    {
      case Backboard::typeKey:
        stackObject = std::make_unique<BackboardImporter>(
            object->as<Backboard>());
        static_cast<BackboardImporter*>(stackObject.get())->file(this);
        break;
      case Artboard::typeKey:
        // A deferred body leaves nothing of the artboard to import now, so
        // it gets no importer (pushing none still resolves the previous
        // artboard's).
        if (!wholeFile || !m_deferArtboards ||
            !deferArtboardBody(reader, importStack, object->as<Artboard>()))
        {
          stackObject = std::make_unique<ArtboardImporter>(
              object->as<Artboard>());
        }
        break;
      case DataEnumCustom::typeKey:
        stackObject = std::make_unique<EnumImporter>(
            object->as<DataEnumCustom>());
        break;
      case LinearAnimation::typeKey:
        stackObject = std::make_unique<LinearAnimationImporter>(
            object->as<LinearAnimation>());
        break;
      case KeyedObject::typeKey:
        stackObject = std::make_unique<KeyedObjectImporter>(
            object->as<KeyedObject>());
        break;
      case KeyedProperty::typeKey:
      {
        auto importer = importStack.latest<LinearAnimationImporter>(
            LinearAnimation::typeKey);
        if (importer == nullptr)
        {
          return ImportResult::malformed;
        }
        stackObject = std::make_unique<KeyedPropertyImporter>(
            importer->animation(),
            object->as<KeyedProperty>());
        break;
      }
      case StateMachine::typeKey:
        stackObject = std::make_unique<StateMachineImporter>(
            object->as<StateMachine>());
        break;
      case StateMachineLayer::typeKey:
      {
        auto artboardImporter = importStack.latest<ArtboardImporter>(
            ArtboardBase::typeKey);
        if (artboardImporter == nullptr)
        {
          return ImportResult::malformed;
        }

        stackObject = std::make_unique<StateMachineLayerImporter>(
            object->as<StateMachineLayer>(),
            artboardImporter->artboard());

        break;
      }
      case EntryState::typeKey:
      case ExitState::typeKey:
      case AnyState::typeKey:
      case AnimationState::typeKey:
      case BlendState1DViewModel::typeKey:
      case BlendState1DInput::typeKey:
      case BlendStateDirect::typeKey:
        stackObject = std::make_unique<LayerStateImporter>(
            object->as<LayerState>());
        stackType = LayerState::typeKey;
        break;
      case StateTransition::typeKey:
      case BlendStateTransition::typeKey:
        stackObject = std::make_unique<StateTransitionImporter>(
            object->as<StateTransition>());
        stackType = StateTransition::typeKey;
        break;
      case StateMachineListener::typeKey:
      case StateMachineListenerSingle::typeKey:
        stackObject = std::make_unique<StateMachineListenerImporter>(
            object->as<StateMachineListener>());
        stackType = StateMachineListener::typeKey;
        break;
      case ImageAsset::typeKey:
      case FontAsset::typeKey:
      case AudioAsset::typeKey:
      case BlobAsset::typeKey:
        stackObject = std::make_unique<FileAssetImporter>(
            object->as<FileAsset>(),
            m_assetLoader,
            m_factory);
        stackType = FileAsset::typeKey;
        break;
      case ListenerInputTypeKeyboardBase::typeKey:
        stackObject = std::make_unique<ListenerInputTypeKeyboardImporter>(
            object->as<ListenerInputTypeKeyboard>());
        stackType = ListenerInputTypeKeyboardBase::typeKey;
        break;
      case ListenerInputTypeGamepadBase::typeKey:
        stackObject = std::make_unique<ListenerInputTypeGamepadImporter>(
            object->as<ListenerInputTypeGamepad>());
        stackType = ListenerInputTypeGamepadBase::typeKey;
        break;
      case ListenerInputTypeSemanticBase::typeKey:
        stackObject = std::make_unique<ListenerInputTypeSemanticImporter>(
            object->as<ListenerInputTypeSemantic>());
        stackType = ListenerInputTypeSemanticBase::typeKey;
        break;
#ifdef WITH_RIVE_SCRIPTING
      case ScriptAsset::typeKey:
      {
        auto scriptAsset = object->as<ScriptAsset>();
        stackObject = std::make_unique<TextAssetImporter>(
            scriptAsset,
            m_assetLoader,
            m_factory,
            &inBandContent);
        stackType = FileAsset::typeKey;
        scriptAsset->file(this);
        break;
      }
      case ScriptModuleAsset::typeKey:
        // The wasm module is trusted, so it joins no signed group.
        stackObject = std::make_unique<FileAssetImporter>(
            object->as<ScriptModuleAsset>(),
            m_assetLoader,
            m_factory);
        stackType = FileAsset::typeKey;
#ifdef WITH_RIVE_SCRIPTING_WASM
        object->as<ScriptModuleAsset>()->file(this);
#endif
        break;
      case ShaderAsset::typeKey:
      {
        auto shaderAsset = object->as<ShaderAsset>();
        stackObject = std::make_unique<TextAssetImporter>(
            shaderAsset,
            m_assetLoader,
            m_factory,
            &inBandContent);
        stackType = FileAsset::typeKey;
        shaderAsset->importedWith(m_requireSignedScripts);
        break;
      }
#endif
      case ManifestAsset::typeKey:
        stackObject = std::make_unique<ManifestAssetImporter>(
            object->as<FileAsset>(),
            m_factory);
        stackType = FileAsset::typeKey;
        m_manifest = rcp<FileAsset>(object->as<ManifestAsset>());
        // Decoded as soon as its contents are read, so every object after
        // them can resolve its names while deserializing.
        reader.dataResolver(object->as<ManifestAsset>());
        break;
      case ViewModel::typeKey:
      {
        stackObject = std::make_unique<ViewModelImporter>(
            object->as<ViewModel>());
        stackType = ViewModel::typeKey;
        object->as<ViewModel>()->file(this);
        break;
      }
      case ViewModelInstance::typeKey:
        // A deferred body leaves nothing of the instance to import now, so
        // it gets no importer (pushing none still resolves the previous
        // instance's).
        if (!wholeFile || !m_deferViewModelInstances ||
            !deferViewModelInstanceBody(
                reader,
                importStack,
                object->as<ViewModelInstance>()))
        {
          stackObject = std::make_unique<ViewModelInstanceImporter>(
              object->as<ViewModelInstance>());
        }
        stackType = ViewModelInstance::typeKey;
        break;
      case ViewModelInstanceList::typeKey:
        stackObject = std::make_unique<ViewModelInstanceListImporter>(
            object->as<ViewModelInstanceList>());
        stackType = ViewModelInstanceList::typeKey;
        break;
      case TransitionViewModelCondition::typeKey:
      case TransitionArtboardCondition::typeKey:
      case TransitionFocusCondition::typeKey:
        stackObject = std::make_unique<TransitionViewModelConditionImporter>(
            object->as<TransitionViewModelCondition>());
        stackType = TransitionViewModelCondition::typeKey;
        break;
      case BindablePropertyNumber::typeKey:
      case BindablePropertyString::typeKey:
      case BindablePropertyColor::typeKey:
      case BindablePropertyEnum::typeKey:
      case BindablePropertyBoolean::typeKey:
      case BindablePropertyAsset::typeKey:
      case BindablePropertyViewModel::typeKey:
      case BindablePropertyArtboard::typeKey:
      case BindablePropertyTrigger::typeKey:
      case BindablePropertyInteger::typeKey:
      case BindablePropertyList::typeKey:
      {
        auto stateMachineImporter = importStack.latest<StateMachineImporter>(
            StateMachineBase::typeKey);
        stackObject = std::make_unique<BindablePropertyImporter>(
            object->as<BindableProperty>(),
            stateMachineImporter == nullptr
                ? nullptr
                : stateMachineImporter->stateMachine());
        stackType = BindablePropertyBase::typeKey;
        break;
      }
      case DataConverterGroupBase::typeKey:
        stackObject = std::make_unique<DataConverterGroupImporter>(
            object->as<DataConverterGroup>());
        stackType = DataConverterGroupBase::typeKey;
        break;
      case DataConverterFormulaBase::typeKey:
        stackObject = std::make_unique<DataConverterFormulaImporter>(
            object->as<DataConverterFormula>());
        stackType = DataConverterFormulaBase::typeKey;
        break;
      case DataConverterNumberToList::typeKey:
        object->as<DataConverterNumberToList>()->file(this);
        break;
      case ArtboardComponentList::typeKey:
        object->as<ArtboardComponentList>()->file(this);
        break;
      case NestedArtboard::typeKey:
      case NestedArtboardLayout::typeKey:
      case NestedArtboardLeaf::typeKey:
        object->as<NestedArtboard>()->file(this);
        break;
      case TextStyleGlobalBase::typeKey:
        object->as<TextStyleGlobal>()->file(this);
        break;
      case TextBase::typeKey:
        // Resolves global text styles its list runs name by index.
        object->as<Text>()->file(this);
        break;
      case ScriptedDataConverter::typeKey:
      case ScriptedDrawable::typeKey:
      case ScriptedLayout::typeKey:
      case ScriptedTransition::typeKey:
      case ScriptedPathEffect::typeKey:
      case ScriptedListenerAction::typeKey:
      case ScriptedTransitionCondition::typeKey:
      case ScriptedInterpolator::typeKey:
      {
        auto scriptedObject = ScriptedObject::from(object);
        if (scriptedObject != nullptr)
        {
          // A Component owner's inputs are its artboard children
          // and name its slot as their parent; other owners' name 0.
          uint32_t inputParentId = scriptedObject->component() != nullptr &&
                                           slotImporter != nullptr
                                       ? (uint32_t)slot
                                       : 0;
          stackObject = std::make_unique<ScriptedObjectImporter>(
              scriptedObject,
              inputParentId);
          stackType = ScriptedDrawable::typeKey;
        }
        // A ScriptedTransition additionally resolves list-source
        // artboards from the file.
        if (object->is<ScriptedTransition>())
        {
          object->as<ScriptedTransition>()->file(this);
        }
        break;
      }
      case DataBindPathBase::typeKey:
        stackObject = std::make_unique<DataBindPathImporter>(
            object->as<DataBindPath>());
        stackType = DataBindPathBase::typeKey;
        break;
      case ScriptInputArtboard::typeKey:
        object->as<ScriptInputArtboard>()->file(this);
        break;
    }
    // What the previous artboard's importers hold may not outlive its
    // initialize, and nothing may attach to it afterwards. Nor to the
    // animation, state machine or layer before a new one.
    if ((stackType == Artboard::typeKey ||
         stackType == LinearAnimation::typeKey ||
         stackType == StateMachine::typeKey ||
         stackType == StateMachineLayer::typeKey) &&
        importStack.resolveAddedSince(stackType) != StatusCode::Ok)
    {
      return ImportResult::malformed;
    }
    if (importStack.makeLatest(stackType, std::move(stackObject)) !=
        StatusCode::Ok)
    {
      // Some previous stack item didn't resolve.
      return ImportResult::malformed;
    }
    if (object->is<StateMachineLayerComponent>() &&
        importStack.makeLatest(
            StateMachineLayerComponent::typeKey,
            std::make_unique<StateMachineLayerComponentImporter>(
                object->as<StateMachineLayerComponent>())) != StatusCode::Ok)
    {
      return ImportResult::malformed;
    }
    // Partial re-imports (replaceArtboard) always decode bodies in full.
    if ((wholeFile || body != nullptr) && m_deferAnimations &&
        stackType == LinearAnimation::typeKey)
    {
      deferAnimationBody(reader, importStack, object->as<LinearAnimation>());
    }
    // These lists describe the whole file, and the file owns (and deletes)
    // the first three. A single artboard's run only ever adds objects the
    // artboard itself owns, so appending them here would double-delete on
    // teardown and leave m_scriptedInterpolators pointing at an artboard a
    // later splice has already freed. The file-global entries a partial
    // read needs to *resolve* against are seeded into the import stack by
    // the caller instead.
    if (!wholeFile)
    {
      continue;
    }
    if (object->is<DataConverter>())
    {
      m_DataConverters.push_back(object->as<DataConverter>());
    }
    else if (object->is<KeyFrameInterpolator>())
    {
      // The file only owns the interpolators that don't belong to a
      // specific artboard
      auto artboardImporter = importStack.latest<ArtboardImporter>(
          ArtboardBase::typeKey);
      if (artboardImporter == nullptr)
      {
        m_keyframeInterpolators.push_back(object->as<KeyFrameInterpolator>());
      }
      if (object->is<ScriptedInterpolator>())
      {
        m_scriptedInterpolators.push_back(object->as<ScriptedInterpolator>());
      }
    }
    else if (object->is<ScrollPhysics>())
    {
      m_scrollPhysics.push_back(object->as<ScrollPhysics>());
    }
  }

#ifdef WITH_RIVE_TOOLS
  // The last artboard runs to wherever the stream stopped. Measured from
  // streamStart like every other offset -- lengthInBytes() would include the
  // header, which these offsets are relative to the end of.
  if (wholeFile && !m_artboardByteRanges.empty())
  {
    m_artboardByteRanges.back().end = (size_t)(reader.position() - streamStart);
  }
#endif

  // Bodies the import deferred resolve once decoded, against the file's
  // artboards and its whole nesting graph as this resolve sees them.
  if (wholeFile &&
      m_deferredArtboardStats.outcomes[(size_t)ArtboardBodySkim::deferred] > 0)
  {
    auto backboardImporter = importStack.latest<BackboardImporter>(
        Backboard::typeKey);
    if (backboardImporter != nullptr)
    {
      backboardImporter->keepResolution();
    }
  }
  auto resolved = importStack.resolve();
  if (resolveFailed != nullptr)
  {
    *resolveFailed = resolved != StatusCode::Ok;
  }
  return !reader.hasError() && resolved == StatusCode::Ok
             ? ImportResult::success
             : ImportResult::malformed;
}

void File::deferAnimationBody(
    BinaryReader& reader,
    ImportStack& importStack,
    LinearAnimation* animation)
{
  auto artboardImporter = importStack.latest<ArtboardImporter>(
      ArtboardBase::typeKey);
  if (artboardImporter == nullptr)
  {
    // The animation didn't import without one either.
    return;
  }
  Artboard* artboard = artboardImporter->artboard();
  AnimationBodySkimResult skim = skimAnimationBody(reader, m_header);
  m_deferredAnimationStats.outcomes[(size_t)skim.outcome]++;
  if (skim.outcome != AnimationBodySkim::deferred)
  {
    // The reader is still at the body's start, for the loop to read it.
    return;
  }
  m_deferredAnimationStats.deferredBytes += skim.bytes.size();
  // The importer cleared it, expecting to read the body next.
  if (skim.hasKeyedCallbacks)
  {
    animation->hasKeyedCallbacks(true);
  }
  animation->hasKeyFrameBinds(skim.hasKeyFrameBinds);
  // A layout whose clip is keyed needs marking before the artboard's
  // one-time drawable proxy injection, which initialize does well before
  // any body is decoded: mark it now, as decoding would (KeyedObject::
  // onAddedDirty). The artboard's components are all read by now, since its
  // animations follow them.
  for (uint32_t objectId : skim.keyedClipObjectIds)
  {
    Core* object = artboard->resolve(objectId);
    if (object != nullptr && object->is<LayoutComponent>())
    {
      object->as<LayoutComponent>()->markClipMayBeDynamic();
    }
  }
  animation->deferBody(new DeferredAnimationBody{
      SimpleArray<uint8_t>(skim.bytes.data(), skim.bytes.size()),
      this,
      artboard});
  // Reading the body would have left its last KeyedPropertyImporter on the
  // stack, where it swallows any unknown object read after it
  // (ImportStack::readNullObject). Leave a stand-in in its place: without
  // one the artboard importer would give those objects slots of their own
  // and shift every id after them. (The one it replaces resolves trivially.)
  if (skim.hasKeyedProperty)
  {
    importStack.makeLatest(
        KeyedPropertyBase::typeKey,
        std::make_unique<KeyedPropertyImporter>(animation, nullptr));
  }
}

bool File::deferArtboardBody(
    BinaryReader& reader,
    ImportStack& importStack,
    Artboard* artboard)
{
  auto backboardImporter = importStack.latest<BackboardImporter>(
      Backboard::typeKey);
  if (backboardImporter == nullptr)
  {
    // Nothing could resolve its references later.
    return false;
  }
  // The default artboard, the first, is the one a player opens: deferring it
  // only adds its skim.
  if (!m_deferDefaultArtboard && m_artboards.size() == 1 &&
      m_artboards[0] == artboard)
  {
    m_deferredArtboardStats
        .outcomes[(size_t)ArtboardBodySkim::defaultArtboard]++;
    return false;
  }
  ArtboardBodySkimResult skim = skimArtboardBody(reader, m_header);
  m_deferredArtboardStats.outcomes[(size_t)skim.outcome]++;
  if (skim.outcome != ArtboardBodySkim::deferred)
  {
    // The reader is still at the body's start, for the loop to read it.
    return false;
  }
  m_deferredArtboardStats.deferredBytes += skim.bytes.size();
  // Its references don't exist yet, but a cycle through them must be cut
  // wherever its ends are, as the whole graph shows it.
  for (int nestedArtboardId : skim.nestedArtboardIds)
  {
    backboardImporter->addDeferredNestingEdge(artboard, nestedArtboardId);
  }
  artboard->deferBody(
      this,
      new DeferredArtboardBody{
          SimpleArray<uint8_t>(skim.bytes.data(), skim.bytes.size())},
      skim.hasTextStylePaint,
      skim.hasStateMachineListener);
  return true;
}

void File::adoptScriptedInterpolators(Artboard* artboard)
{
  // What a whole-file import does with every scripted interpolator it
  // reads: list it (replaceArtboard keeps the list), and once the scripts
  // have registered, initialize the source as registerScripts does, so
  // keyframes and transitions applied without an instance of their own
  // ease the same. The invalid objects too, as the import lists those
  // before validation drops them.
  auto adopt = [&](Core* object) {
    if (object == nullptr || !object->is<ScriptedInterpolator>())
    {
      return;
    }
    auto interpolator = object->as<ScriptedInterpolator>();
    m_scriptedInterpolators.push_back(interpolator);
#ifdef WITH_RIVE_SCRIPTING_LUAU
    auto scriptAsset = interpolator->scriptAsset();
    if (m_scriptedInterpolatorsInitialized && scriptAsset != nullptr)
    {
      scriptAsset->initScriptedObject(interpolator);
    }
#endif
  };
  for (Core* object : artboard->objects())
  {
    adopt(object);
  }
  for (Core* object : artboard->ownInvalidObjects())
  {
    adopt(object);
  }
}

bool File::decodeAnimationBody(
    LinearAnimation* animation,
    const DeferredAnimationBody& body)
{
  // Inside another read of this file on this thread (a Joystick reading its
  // animations as its artboard initializes). Any other decode happens after
  // the import, on a thread that isn't decoding an artboard.
  bool nested = t_activeImport.file == this && t_activeImport.stack != nullptr;
  assert(nested || (!m_importing && Artboard::decodingArtboard() == nullptr));
  // While the file imports its converters aren't complete: the import's
  // BackboardImporter resolves the binds' converters once they are.
  BackboardImporter* outer = nullptr;
  if (nested && m_importing)
  {
    outer = t_activeImport.stack->latest<BackboardImporter>(Backboard::typeKey);
  }
  assert(outer != nullptr || !m_importing);

  BinaryReader reader(
      Span<const uint8_t>(body.bytes.data(), body.bytes.size()));
  ImportStack importStack;
  importStack.version(m_header.majorVersion(), m_header.minorVersion());
  auto backboardImporter = std::make_unique<BackboardImporter>(m_backboard);
  backboardImporter->file(this);
  if (outer != nullptr)
  {
    backboardImporter->forwardConverterReferencersTo(outer);
  }
  else
  {
    // The file's converters, complete since the import, for the binds to
    // clone as this read resolves. Keyframes resolve their interpolators in
    // the artboard.
    backboardImporter->seedDataConverters(m_DataConverters);
  }
  importStack.makeLatest(Backboard::typeKey, std::move(backboardImporter));
  // Clears hasKeyedCallbacks; the body's callback properties set it again
  // (KeyedProperty::import), as they do in an eager import.
  importStack.makeLatest(
      LinearAnimationBase::typeKey,
      std::make_unique<LinearAnimationImporter>(animation));
  return readObjects(
             reader,
             m_header,
             importStack,
             nullptr,
             nullptr,
             nullptr,
             animation) == ImportResult::success;
}

bool File::deferViewModelInstanceBody(
    BinaryReader& reader,
    ImportStack& importStack,
    ViewModelInstance* instance)
{
  // Only file level instances: the ones inside an artboard are its
  // components, and decode with it. One without a view model is never
  // handed out, so nothing would ever decode it.
  ViewModel* viewModel = instance->viewModel();
  if (viewModel == nullptr ||
      importStack.latest<ArtboardImporter>(ArtboardBase::typeKey) != nullptr ||
      importStack.latest<BackboardImporter>(Backboard::typeKey) == nullptr)
  {
    return false;
  }
  ViewModelInstanceBodySkimResult skim = skimViewModelInstanceBody(
      reader,
      m_header);
  m_deferredViewModelInstanceStats.outcomes[(size_t)skim.outcome]++;
  if (skim.outcome != ViewModelInstanceBodySkim::deferred)
  {
    // The reader is still at the body's start, for the loop to read it.
    return false;
  }
  m_deferredViewModelInstanceStats.deferredBytes += skim.bytes.size();
  m_deferredViewModelInstanceStats.deferredRecords += skim.records;
  // import() just listed it last in its view model.
  viewModel->deferInstanceBody(
      viewModel->instanceCount() - 1,
      new DeferredViewModelInstanceBody{
          SimpleArray<uint8_t>(skim.bytes.data(), skim.bytes.size()),
          (uint32_t)m_fileAssets.size()});
  return true;
}

bool File::decodeViewModelInstanceBody(
    ViewModelInstance* instance,
    const DeferredViewModelInstanceBody& body)
{
  // Inside another read of this file on this thread (an artboard's view
  // model reference looking up the instance it names, at import or as a
  // deferred artboard decodes). Any other decode happens after the import,
  // on a thread that isn't decoding an artboard.
  bool nested = t_activeImport.file == this && t_activeImport.stack != nullptr;
  assert(nested || (!m_importing && Artboard::decodingArtboard() == nullptr));
  // While the file imports its converters aren't complete: the import's
  // BackboardImporter resolves the binds' converters once they are. Nothing
  // else sees the file until then. After it, the binds resolve here, inside
  // a deferred artboard's decode too: the instance is published as this
  // returns, and another thread may copy it without the lock as soon as it
  // is.
  BackboardImporter* outer = nullptr;
  if (nested && m_importing)
  {
    outer = t_activeImport.stack->latest<BackboardImporter>(Backboard::typeKey);
  }
  assert(outer != nullptr || !m_importing);

  // Asset values hold the assets read before the instance
  // (ViewModelInstanceAsset::import). Declared before the stack, whose
  // importer reads it in place.
  std::vector<rcp<FileAsset>> assets(
      m_fileAssets.begin(),
      m_fileAssets.begin() +
          std::min((size_t)body.assetCount, m_fileAssets.size()));
  BinaryReader reader(
      Span<const uint8_t>(body.bytes.data(), body.bytes.size()));
  ImportStack importStack;
  importStack.version(m_header.majorVersion(), m_header.minorVersion());
  auto backboardImporter = std::make_unique<BackboardImporter>(m_backboard);
  backboardImporter->file(this);
  backboardImporter->seedFileAssets(assets);
  if (outer != nullptr)
  {
    backboardImporter->forwardConverterReferencersTo(outer);
  }
  else
  {
    // The file's converters, complete since the import, for the binds to
    // clone as this read resolves.
    backboardImporter->seedDataConverters(m_DataConverters);
  }
  importStack.makeLatest(Backboard::typeKey, std::move(backboardImporter));
  importStack.makeLatest(
      ViewModelInstance::typeKey,
      std::make_unique<ViewModelInstanceImporter>(instance));
  return readObjects(
             reader,
             m_header,
             importStack,
             nullptr,
             nullptr,
             nullptr,
             nullptr,
             instance) == ImportResult::success;
}

void File::keepArtboardResolution(
    std::unordered_map<int, Artboard*> lookup,
    std::unordered_map<const Artboard*, int> nestingComponents)
{
  m_artboardLookup = std::move(lookup);
  m_nestingComponents = std::move(nestingComponents);
}

std::recursive_mutex& rive::deferredDecodeMutex()
{
  static std::recursive_mutex mutex;
  return mutex;
}

void File::decodeArtboardBody(Artboard* artboard)
{
  // Decoding one artboard never needs another decoded (its references bind
  // to artboards whether decoded or not, and initialize doesn't follow
  // them). A decode that started another (say, a scripted interpolator's
  // generator instancing a deferred artboard) is a bug: fail loudly.
  assert(Artboard::decodingArtboard() == nullptr);
  std::lock_guard<std::recursive_mutex> lock(deferredDecodeMutex());
  // Only a source with a deferral reaches here (Artboard::ensureDecoded).
  ArtboardSourceState* state = artboard->m_sourceState.get();
  // Another thread may have decoded it while this one waited for the lock.
  DeferredArtboardBody* body = state->deferral.body.load(
      std::memory_order_acquire);
  if (body == nullptr)
  {
    return;
  }
  // What it resolves against is only complete once the import is done.
  assert(!m_importing);
  Artboard::decodingArtboard() = artboard;

  ImportResult result;
  bool resolveFailed = false;
  {
    BinaryReader reader(
        Span<const uint8_t>(body->bytes.data(), body->bytes.size()));
    // The body carries no manifest. Its objects (a text's language) resolve
    // names from the file's, as the import did.
    if (m_manifest != nullptr)
    {
      reader.dataResolver(m_manifest->as<ManifestAsset>());
    }
    ImportStack importStack;
    importStack.version(m_header.majorVersion(), m_header.minorVersion());
    // The run resolves against what the import left: the file's artboards
    // (by the ids references use), assets, converters, interpolators and
    // physics, which all came before the first artboard, and the nesting
    // graph's components. Seeding takes them as they are.
    auto backboardImporter = std::make_unique<BackboardImporter>(m_backboard);
    backboardImporter->file(this);
    backboardImporter->seedArtboardLookup(m_artboardLookup);
    backboardImporter->seedFileAssets(m_fileAssets);
    backboardImporter->seedDataConverters(m_DataConverters);
    for (auto* interpolator : m_keyframeInterpolators)
    {
      backboardImporter->seedInterpolator(interpolator);
    }
    for (auto* physics : m_scrollPhysics)
    {
      backboardImporter->addPhysics(physics);
    }
    backboardImporter->nestingComponents(&m_nestingComponents);
    importStack.makeLatest(Backboard::typeKey, std::move(backboardImporter));
    importStack.makeLatest(
        ArtboardBase::typeKey,
        std::make_unique<ArtboardImporter>(artboard));
    // Resolves like the last artboard of an import: the body's own
    // importers, then the artboard (validate, initialize), then the
    // references.
    result = readObjects(
        reader,
        m_header,
        importStack,
        nullptr,
        artboard,
        &resolveFailed);
  }
  if (result != ImportResult::success)
  {
    // Only a malformed file fails here (the import would have failed it
    // whole), so leave the artboard empty rather than half made.
    fprintf(
        stderr,
        "File: couldn't decode the deferred body of artboard %s.\n",
        artboard->name().c_str());
    m_deferredArtboardStats.decodeFailures++;
    state->deferral.failed = true;
    // A failure while reading left the body's objects imported but never
    // initialized, so they can go.
    if (!resolveFailed)
    {
      artboard->discardBody();
      artboard->initialize();
    }
    // One while resolving stopped initialize part way, with the body's
    // objects already wired into the artboard's own lists (children,
    // dependents, hosts, layout), too far to unwind. They stay, for the
    // destructor to free as it frees an artboard that fails an import, and
    // an empty artboard stands in for this one.
    else
    {
      state->deferral.standIn = artboard->makeEmptyStandIn();
    }
  }
  else
  {
    adoptScriptedInterpolators(artboard);
  }
  Artboard::decodingArtboard() = nullptr;
#ifdef TESTING
  deferredArtboardDecodeCount++;
#endif
  state->deferral.body.store(nullptr, std::memory_order_release);
  delete body;
}

#ifdef WITH_RIVE_TOOLS
ImportResult File::replaceArtboard(size_t index, Span<const uint8_t> bytes)
{
  if (index >= m_artboards.size() || bytes.size() == 0)
  {
    return ImportResult::malformed;
  }
  // Re-pointing references below walks every artboard's objects, and what
  // deferred bodies would resolve against is about to change.
  for (auto* artboard : m_artboards)
  {
    artboard->ensureDecoded();
  }

  BinaryReader reader(bytes);
  // The run carries no manifest; its objects resolve names from the file's.
  if (m_manifest != nullptr)
  {
    reader.dataResolver(m_manifest->as<ManifestAsset>());
  }
  ImportStack importStack;
  importStack.version(m_header.majorVersion(), m_header.minorVersion());

  // The run holds no Backboard, assets or view models of its own, so seed an
  // importer with the ones this file already has. That is what lets the new
  // artboard's asset and nested-artboard references resolve.
  auto backboardImporter = std::make_unique<BackboardImporter>(m_backboard);
  backboardImporter->file(this);
  for (auto* existing : m_artboards)
  {
    backboardImporter->addArtboard(existing);
  }
  for (auto& asset : m_fileAssets)
  {
    backboardImporter->addFileAsset(asset);
  }
  // The run's DataBinds resolve their converters by index into this list,
  // its converters resolve their interpolators by index into the next, and a
  // ScrollConstraint resolves its physics by index into the third. All three
  // live outside any artboard, so the run carries none of them and an
  // unseeded importer would silently leave every one of those references
  // unbound.
  for (auto* converter : m_DataConverters)
  {
    backboardImporter->addDataConverter(converter);
  }
  for (auto* interpolator : m_keyframeInterpolators)
  {
    backboardImporter->seedInterpolator(interpolator);
  }
  for (auto* physics : m_scrollPhysics)
  {
    backboardImporter->addPhysics(physics);
  }
  if (importStack.makeLatest(
          Backboard::typeKey,
          std::move(backboardImporter)) != StatusCode::Ok)
  {
    return ImportResult::malformed;
  }

  Artboard* imported = nullptr;
  if (readObjects(reader, m_header, importStack, &imported) !=
          ImportResult::success ||
      imported == nullptr)
  {
    delete imported;
    return ImportResult::malformed;
  }

  // addArtboard() stamps whatever the importer's running counter is, and
  // seeding it with every existing artboard left that counter at
  // m_artboards.size(). The replacement takes over a slot, not a new one.
  imported->artboardId((uint16_t)index);

  // m_scriptedInterpolators is not rebuilt by a partial read (see
  // readObjects), so swap the outgoing artboard's entries for the
  // replacement's by hand -- leaving them would point the list at objects
  // that are leaving the file, and are freed once nothing uses them.
  Artboard* outgoing = m_artboards[index];
  m_scriptedInterpolators.erase(
      std::remove_if(
          m_scriptedInterpolators.begin(),
          m_scriptedInterpolators.end(),
          [outgoing](ScriptedInterpolator* interpolator) {
            for (auto* object : outgoing->objects())
            {
              if (object == interpolator)
              {
                return true;
              }
            }
            // Listed before validation dropped them (readObjects).
            for (auto* object : outgoing->ownInvalidObjects())
            {
              if (object == interpolator)
              {
                return true;
              }
            }
            return false;
          }),
      m_scriptedInterpolators.end());
  // Listed, and initialized like those of an artboard decoded late (the
  // replacement's sources were left uninitialized before).
  adoptScriptedInterpolators(imported);

  // What was known about the outgoing artboard as a text style is stale.
  m_textStyleShares->forget(outgoing);
  // Every deferred body is decoded (above), so nothing resolves against
  // these anymore, and they'd point at the outgoing artboard.
  m_artboardLookup.clear();
  m_nestingComponents.clear();
  m_artboards[index] = imported;
  deleteUnusedRetiredArtboards();
  // Instances share their source's animations and state machines by
  // pointer, and the caller can't always release them all first: a script
  // in an artboard that isn't being replaced may hold instances of this one,
  // from an Artboard input or copies it made with instance(). Deleting it
  // now would leave those advancing through freed state machines.
  if (outgoing->hasLiveInstances())
  {
    m_retiredArtboards.push_back(outgoing);
  }
  else
  {
    delete outgoing;
  }

  // Other artboards hold a resolved pointer to the artboard that was just
  // swapped out (BackboardImporter::resolve stamped it in at import time),
  // so re-point every referencer of this index at the replacement. Missing
  // one would leave a pointer that dangles once the outgoing artboard is
  // deleted, rather than a visible failure.
  for (auto* artboard : m_artboards)
  {
    for (auto* object : artboard->objects())
    {
      if (object == nullptr)
      {
        continue;
      }
      auto* referencer = ArtboardReferencer::from(object);
      if (referencer != nullptr &&
          referencer->referencedArtboardId() == (int)index)
      {
        referencer->referencedArtboard(imported);
      }
    }
  }
  return ImportResult::success;
}

void File::deleteUnusedRetiredArtboards()
{
  size_t kept = 0;
  for (auto* artboard : m_retiredArtboards)
  {
    if (artboard->hasLiveInstances())
    {
      m_retiredArtboards[kept++] = artboard;
    }
    else
    {
      delete artboard;
    }
  }
  m_retiredArtboards.resize(kept);
}
#endif

void File::addFileViewModelInstance(ViewModelInstance* viewModelInstance)
{
  m_ViewModelInstances.push_back(rcp<ViewModelInstance>(viewModelInstance));
}

#ifdef WITH_RIVE_SCRIPTING
#ifdef WITH_RIVE_SCRIPTING_WASM
const char* File::frameBoundary()
{
  m_frameBoundaryReport.clear();
  for (auto& vm : m_wasmVMs)
  {
    if (const char* notice = engine_dispatch::frameBoundary(*vm))
    {
      WasmScriptingVM::joinFrameReport(m_frameBoundaryReport, notice);
    }
  }
  return m_frameBoundaryReport.empty() ? nullptr
                                       : m_frameBoundaryReport.c_str();
}
#endif

#ifdef WITH_RIVE_SCRIPTING_WASM
#ifdef __EMSCRIPTEN__
void File::startScripts()
{
  for (auto vm = m_wasmVMs.begin(); vm != m_wasmVMs.end();)
  {
    auto browserVM = static_cast<BrowserScriptingVM*>(vm->get());
    switch (browserVM->start())
    {
      case BrowserScriptingVM::Start::started:
        ++vm;
        break;
      case BrowserScriptingVM::Start::preparing:
        fprintf(
            stderr,
            "wasm script module is still being prepared, so its "
            "scripts wait for a later startScripts\n");
        ++vm;
        break;
      case BrowserScriptingVM::Start::failed:
        // Natively a module that fails to start never joins the file.
        browserVM->reportError(
            WasmScriptingVM::kModuleStartFailed + browserVM->lastError());
        for (const DeferredScript& deferred : m_deferredScripts)
        {
          if (deferred.vm == browserVM)
          {
            deferred.script->generatorFunctionRef(0);
          }
        }
        m_deferredScripts.erase(
            std::remove_if(
                m_deferredScripts.begin(),
                m_deferredScripts.end(),
                [browserVM](const DeferredScript& deferred) {
                  return deferred.vm == browserVM;
                }),
            m_deferredScripts.end());
        vm = m_wasmVMs.erase(vm);
        break;
    }
  }
  // A vm still being prepared keeps its scripts for the next call.
  std::vector<DeferredScript> waiting;
  for (const DeferredScript& deferred : m_deferredScripts)
  {
    if (deferred.vm->valid())
    {
      registerWasmScriptOn(
          deferred.vm,
          deferred.script,
          deferred.script->moduleName());
    }
    else
    {
      waiting.push_back(deferred);
    }
  }
  m_deferredScripts = std::move(waiting);
}
#endif
#endif

#ifdef WITH_RIVE_SCRIPTING_WASM
WasmScriptingVM* File::startScriptModule(ScriptModuleAsset* module)
{
  std::string error;
  if (!module->link(error))
  {
    m_scriptLibraryError = error;
    fprintf(
        stderr,
        "%s%s\n",
        WasmScriptingVM::kModuleStartFailed,
        error.c_str());
    return nullptr;
  }
  auto vm = startModule(module, m_factory, m_ffiGrants);
  if (vm == nullptr)
  {
    return nullptr;
  }
  vm->viewModels(&m_ViewModels);
  vm->file(this);
  m_wasmVMs.push_back(std::move(vm));
  return m_wasmVMs.back().get();
}

void File::registerScriptOn(WasmScriptingVM* vm, ScriptAsset* script)
{
#ifdef __EMSCRIPTEN__
  m_deferredScripts.push_back({vm, script});
#else
  registerWasmScriptOn(vm, script, script->moduleName());
#endif
}

bool File::startWaitingScripts()
{
  bool started = true;
  std::vector<WaitingModule> waiting;
  waiting.swap(m_waitingModules);
  for (WaitingModule& entry : waiting)
  {
    if (entry.module->awaitsLibraries())
    {
      m_waitingModules.push_back(std::move(entry));
      continue;
    }
    WasmScriptingVM* vm = startScriptModule(entry.module);
    started = started && vm != nullptr;
    for (ScriptAsset* script : entry.scripts)
    {
      if (vm == nullptr)
      {
        script->generatorFunctionRef(0);
      }
      else
      {
        registerScriptOn(vm, script);
      }
    }
  }
  return started;
}
#endif

bool File::acceptsScript(bool verified, bool requireSignedScripts)
{
  if (requireSignedScripts)
  {
#ifdef WITH_RIVE_TEST_SIGNATURE
    // The test key's private half is public, so its signatures prove
    // nothing about bytes the embedder did not supply.
    return false;
#else
    return verified;
#endif
  }
#ifdef WITH_RIVE_TOOLS
  // Tools builds run unsigned scripts so files work before export signs
  // them.
  return true;
#else
  return verified;
#endif
}

void File::registerScripts()
{
  // A bundle lends its libraries to the file that links them and runs none.
  if (ScriptModuleAsset::importingBundle())
  {
    return;
  }
  if (m_requireSignedScripts)
  {
    // Registration assigns the generator of every script that runs. The
    // value the file itself carries could point instantiate() at any ref
    // in the VM, so it is never trusted.
    for (auto& asset : m_fileAssets)
    {
      if (asset->is<ScriptAsset>())
      {
        asset->as<ScriptAsset>()->generatorFunctionRef(0);
      }
    }
  }
#ifdef WITH_RIVE_SCRIPTING_WASM
  // A wasm script module supersedes the bytecode path: scripts live inside
  // the module and ScriptAssets are metadata-only routing records. Assets
  // arrive grouped, each module followed by its scripts; scripts before the
  // first module belong to it, which keeps older single-module files
  // working. The scripts of a module that fails to start register nowhere.
  std::vector<ScriptAsset*> pending;
  WasmScriptingVM* current = nullptr;
  bool orphaned = false;
  // The module being read waits for a library, and its scripts with it.
  bool waiting = false;
  std::vector<ScriptModuleAsset*> bundles;
  for (auto& asset : m_fileAssets)
  {
    if (asset->is<ScriptModuleAsset>() &&
        asset->as<ScriptModuleAsset>()->isBundle())
    {
      bundles.push_back(asset->as<ScriptModuleAsset>());
    }
  }
  for (auto& asset : m_fileAssets)
  {
    if (asset->is<ScriptModuleAsset>())
    {
      auto module = asset->as<ScriptModuleAsset>();
      // Neither a bundle nor a library's own module, which a bundle holds,
      // is a program.
#ifdef WITH_RIVE_SCRIPT_LIBRARIES
      if (wasmModuleIsLibrary(module->module()))
      {
        continue;
      }
#endif
      if (module->isBundle())
      {
        continue;
      }
      module->bundles(bundles);
      waiting = module->awaitsLibraries();
      if (waiting)
      {
        m_waitingModules.push_back({module, std::move(pending)});
        pending.clear();
        continue;
      }
      current = startScriptModule(module);
      orphaned = current == nullptr;
      for (auto* script : pending)
      {
        if (orphaned)
        {
          // A generator ref the file carries would run on another module.
          script->generatorFunctionRef(0);
        }
        else
        {
          registerScriptOn(current, script);
        }
      }
      pending.clear();
    }
    else if (asset->is<ScriptAsset>())
    {
      auto script = asset->as<ScriptAsset>();
      if (waiting)
      {
        m_waitingModules.back().scripts.push_back(script);
      }
      else if (orphaned)
      {
        script->generatorFunctionRef(0);
      }
      else if (current == nullptr)
      {
        pending.push_back(script);
      }
      else
      {
        registerScriptOn(current, script);
      }
    }
  }
  // A host that plays the file elsewhere runs none of its scripts here.
  if (!m_wasmVMs.empty() || !WasmScriptingVM::startsModules())
  {
    return;
  }
#endif

#ifdef WITH_RIVE_SCRIPTING_LUAU
  // Check if we have any script assets in the file
  std::vector<ScriptAsset*> scripts;
  for (auto asset : m_fileAssets)
  {
    if (!asset->is<ScriptAsset>())
    {
      continue;
    }
    auto scriptAsset = asset->as<ScriptAsset>();
    // A file that requires signed scripts builds no VM for unsigned ones:
    // their scripted objects stay inert, as they are in builds without
    // WITH_RIVE_TOOLS.
    if (m_requireSignedScripts && !acceptsScript(scriptAsset->verified()))
    {
      continue;
    }
#ifdef WITH_RIVE_SCRIPTING_WASM
    // The editor decodes a wasm preview ahead of the VM it adopts; its
    // scripts carry no bytecode and must not start a Luau VM here.
    if (m_scriptingVM == nullptr && scriptAsset->moduleBytecode().size() == 0)
    {
      continue;
    }
#endif
    scripts.push_back(scriptAsset);
  }
  // Only make the ScriptingVM if we have any script assets
  if (!scripts.empty())
  {
    // If no VM was provided (e.g., from editor), create our own.
    if (m_scriptingVM == nullptr)
    {
      makeScriptingVM();
    }

    ScriptingVM* vm = m_scriptingVM.get();
    if (vm != nullptr)
    {
      routeScriptingToImportFactory(vm->context());
      // A VM the caller handed in reaches this file's endpoint, or the
      // host's when the file has none, rather than one a file before it set.
      // A VM shared by files that each name one keeps the last.
      if (vm->context() != nullptr)
      {
        vm->context()->cloudEndpoint(m_cloudEndpoint);
        // Files its scripts decode run scripts as this file does.
        vm->context()->requiresSignedScripts(m_requireSignedScripts);
      }
      vm->registerScripts(*this, m_ViewModels, scripts);
    }

    // By index: initializing one can decode a deferred artboard, which
    // adds its own.
    for (size_t i = 0; i < m_scriptedInterpolators.size(); i++)
    {
      auto interpolator = m_scriptedInterpolators[i];
      auto scriptAsset = interpolator->scriptAsset();
      if (scriptAsset != nullptr)
      {
        scriptAsset->initScriptedObject(interpolator);
      }
    }
    // Those of artboards decoded from now on are initialized as they decode
    // (adoptScriptedInterpolators).
    m_scriptedInterpolatorsInitialized = true;
  }
#endif
}

#ifdef WITH_RIVE_SCRIPTING_LUAU
// Scripts reach the GPU through their ScriptingContext, and nothing else in
// the import path hands them one, so a script that opened a gpuCanvas used to
// fail on every runtime host. Ore and canvas host routing derive from the
// context's own factory at read time, so route by making that factory the one
// the file imported through, ahead of performRegistration since registration
// can run script bodies.
void File::routeScriptingToImportFactory(ScriptingContext* context)
{
  if (context == nullptr || m_factory == nullptr)
  {
    return;
  }
  // A VM the caller handed in was built before decode chose a recording
  // session, so its scripts would draw to the driver while the file records.
  if (context->factory() != m_factory)
  {
    context->adoptImportFactory(m_factory);
  }
  // The render context has its own late bind flag, and a caller that already
  // satisfied it outranks the factory's default.
  if (context->renderContextIsLateBound())
  {
    if (Factory* renderContext = m_factory->renderContext())
    {
      context->setRenderContext(renderContext);
    }
  }
}

void File::makeScriptingVM()
{
  cleanupScriptingVM();
  if (auto* runtime = luauProvider().resolve())
  {
    m_scriptingVM = runtime->create(m_factory, nullptr, m_cloudEndpoint);
  }
  else
  {
    static std::once_flag warned;
    std::call_once(warned, [] {
      fprintf(stderr, "Luau engine unavailable, skipping Luau scripts\n");
    });
  }
}

lua_State* File::scriptingState()
{
  return m_scriptingVM ? m_scriptingVM->state() : nullptr;
}

void File::setScriptingVM(rcp<ScriptingVM> vm)
{
#ifdef WITH_RIVE_TOOLS
  if (m_scriptingVM != nullptr)
  {
    ScriptingContext* context = m_scriptingVM->context();
    if (context != nullptr)
    {
      context->disposeOrphanScriptedProperties();
    }
  }
#endif
  // Files its scripts decode run scripts as this file does, for a VM that
  // replaces the file's own (an editor's hot reload) as for one given to
  // import.
  if (vm != nullptr && vm->context() != nullptr)
  {
    vm->context()->requiresSignedScripts(m_requireSignedScripts);
  }
  m_scriptingVM = std::move(vm);
}

void File::cleanupScriptingVM()
{
#ifdef WITH_RIVE_TOOLS
  if (m_scriptingVM != nullptr)
  {
    ScriptingContext* context = m_scriptingVM->context();
    if (context != nullptr)
    {
      context->disposeOrphanScriptedProperties();
    }
  }
#endif
  // ScriptedObjects only hold a raw ScriptingVM* (see
  // ScriptingVM::registerScriptedObject), so dropping our rcp here is the
  // only thing keeping the VM alive from File's side. If Dart still holds
  // its own rcp<ScriptingVM> (editor flow), the VM and lua_State stay
  // alive until Dart releases too. ~ScriptingVM handles lua_close.
  m_scriptingVM = nullptr;
}
#endif
#endif

// The artboard() accessors hand out sources their callers use whole, so a
// body the import deferred is decoded first (Artboard::decoded). Lookups that
// only need the record (names, view models) go through artboardHeader() or
// artboards().
Artboard* File::artboard(std::string name) const
{
  for (const auto& artboard : m_artboards)
  {
    if (artboard->name() == name)
    {
      return artboard->decoded();
    }
  }
  return nullptr;
}

Artboard* File::artboard() const
{
  if (m_artboards.empty())
  {
    return nullptr;
  }
  return m_artboards[0]->decoded();
}

Artboard* File::artboard(size_t index) const
{
  if (index >= m_artboards.size())
  {
    return nullptr;
  }
  return m_artboards[index]->decoded();
}

std::string File::artboardNameAt(size_t index) const
{
  auto ab = artboardHeader(index);
  return ab ? ab->name() : "";
}

std::unique_ptr<ArtboardInstance> File::instanceArtboard(Artboard* ab) const
{
  if (ab)
  {
    auto artboardInstance = ab->instance();
    // A damaged artboard can fail to make an instance.
    if (artboardInstance == nullptr)
    {
      return nullptr;
    }
#ifdef WITH_RIVE_SCRIPTING_LUAU
    artboardInstance->scriptingVM(m_scriptingVM);
#endif
    artboardInstance->file(ref_rcp(this));

    // Root instances own the FocusManager for their whole tree; nested
    // artboards and component-list items adopt it. Established here rather
    // than by the first state machine so the manager outlives every state
    // machine built against it, and so the tree is built once instead of
    // rebuilt per state machine.
    artboardInstance->buildFocusTree(
        artboardInstance->ensureFocusManager(),
        nullptr);

    // Global view model instances are no longer auto-created here. Callers
    // (e.g. the high-level runtime's autoBind, or explicit
    // setGlobalViewModelInstance) create and bind them on demand.

    return artboardInstance;
  }
  return nullptr;
}

uint32_t File::customPropertyKey(
    const File* file,
    const char* name,
    size_t length)
{
  auto manifest = file != nullptr ? file->manifest() : nullptr;
  return manifest != nullptr ? (uint32_t)manifest->nameId(name, length) : ~0u;
}

void File::attachWatermark(ArtboardInstance* instance, const Artboard* source)
    const
{
  auto manifestAsset = manifest();
  // Index 0 is a legal watermark index, so the enabled flag is the only
  // thing that says whether this file has one.
  if (manifestAsset == nullptr || !manifestAsset->hasWatermark())
  {
    return;
  }
  Artboard* watermarkArtboard = this->artboard(
      manifestAsset->watermarkArtboardIndex());
  // Never watermark the watermark: artboardAt(watermarkArtboardIndex()) still
  // hands back a plain instance so tools can inspect it.
  if (watermarkArtboard == nullptr || watermarkArtboard == source)
  {
    return;
  }
  auto watermarkInstance = instanceArtboard(watermarkArtboard);
  if (watermarkInstance == nullptr)
  {
    return;
  }
  // A settled state machine is how the pre-roll reports it's done, so an
  // artboard without one can't drive a watermark.
  auto stateMachine = watermarkInstance->defaultStateMachine();
  if (stateMachine == nullptr)
  {
    stateMachine = watermarkInstance->stateMachineAt(0);
  }
  if (stateMachine == nullptr)
  {
    return;
  }
  instance->watermark(std::make_unique<Watermark>(
      std::move(watermarkInstance),
      std::move(stateMachine)));
}

std::unique_ptr<ArtboardInstance> File::artboardDefault() const
{
  auto ab = this->artboard();
  auto instance = instanceArtboard(ab);
  if (instance != nullptr)
  {
    attachWatermark(instance.get(), ab);
  }
  return instance;
}

std::unique_ptr<ArtboardInstance> File::artboardAt(size_t index) const
{
  auto ab = this->artboard(index);
  auto instance = instanceArtboard(ab);
  if (instance != nullptr)
  {
    attachWatermark(instance.get(), ab);
  }
  return instance;
}

std::unique_ptr<ArtboardInstance> File::artboardNamed(std::string name) const
{
  auto ab = this->artboard(name);
  auto instance = instanceArtboard(ab);
  if (instance != nullptr)
  {
    attachWatermark(instance.get(), ab);
  }
  return instance;
}

rcp<BindableArtboard> File::bindableArtboardNamed(std::string name) const
{
  // instanceArtboard, not artboardNamed: a bindable artboard is drawn nested
  // inside a host that already carries the watermark, it must not get its
  // own.
  auto ab = instanceArtboard(this->artboard(name));
  return ab ? make_rcp<BindableArtboard>(ref_rcp(this), std::move(ab))
            : nullptr;
}

rcp<BindableArtboard> File::bindableArtboardDefault() const
{
  auto ab = instanceArtboard(this->artboard());
  return ab ? make_rcp<BindableArtboard>(ref_rcp(this), std::move(ab))
            : nullptr;
}

rcp<BindableArtboard> File::internalBindableArtboardFromArtboard(
    Artboard* artboard) const
{
  auto ab = artboard ? artboard->instance() : nullptr;
  return ab ? make_rcp<BindableArtboard>(nullptr, std::move(ab)) : nullptr;
}

void File::completeViewModelInstance(
    rcp<ViewModelInstance> viewModelInstance) const
{
  std::unordered_map<ViewModelInstance*, rcp<ViewModelInstance>> instancesMap;
  completeViewModelInstance(viewModelInstance, instancesMap);
}

void File::completeViewModelInstance(
    rcp<ViewModelInstance> viewModelInstance,
    std::unordered_map<ViewModelInstance*, rcp<ViewModelInstance>>&
        instancesMap,
    size_t depth) const
{
  // The authored graph comes from the file, so a downloaded one can chain
  // instances deeper than the stack goes; past the cap they stay empty.
  bool nest = depth < kMaxViewModelNesting;
  // Every id below is read straight from the file. One past the end of
  // m_ViewModels -- a reference to a view model that was not exported, or an
  // index mapping that has gone stale -- would otherwise read the vector out
  // of bounds and dereference whatever garbage came back, so each lookup goes
  // through the bounds-checked accessor and a miss skips the value.
  auto viewModel = this->viewModel(viewModelInstance->viewModelId());
  if (viewModel == nullptr)
  {
    return;
  }
  auto propertyValues = viewModelInstance->propertyValues();
  for (auto& value : propertyValues)
  {
    if (value->is<ViewModelInstanceViewModel>())
    {
      auto property = viewModel->property(value->viewModelPropertyId());
      if (property != nullptr && property->is<ViewModelPropertyViewModel>())
      {
        auto valueViewModel = value->as<ViewModelInstanceViewModel>();
        auto propertViewModel = property->as<ViewModelPropertyViewModel>();
        auto viewModelReference = this->viewModel(
            propertViewModel->viewModelReferenceId());
        valueViewModel->parentViewModelInstance(viewModelInstance.get());
        if (viewModelReference != nullptr)
        {
          auto viewModelReferenceInstance = viewModelReference->instance(
              valueViewModel->propertyValue());
          if (viewModelReferenceInstance != nullptr && nest)
          {
            valueViewModel->referenceViewModelInstance(copyViewModelInstance(
                viewModelReferenceInstance,
                instancesMap,
                depth + 1));
          }
        }
      }
    }
    else if (value->is<ViewModelInstanceList>())
    {
      auto viewModelList = value->as<ViewModelInstanceList>();
      viewModelList->parentViewModelInstance(viewModelInstance.get());
      for (auto& listItem : viewModelList->listItems())
      {
        auto itemViewModel = this->viewModel(listItem->viewModelId());
        if (itemViewModel == nullptr)
        {
          continue;
        }
        auto viewModelListItemInstance = itemViewModel->instance(
            listItem->viewModelInstanceId());
        if (viewModelListItemInstance != nullptr && nest)
        {
          listItem->viewModelInstance(copyViewModelInstance(
              viewModelListItemInstance,
              instancesMap,
              depth + 1));
        }
      }
    }
    value->viewModelProperty(viewModel->property(value->viewModelPropertyId()));
  }
}

void File::completeViewModelProperties(ViewModelInstance* viewModelInstance)
{
  std::unordered_set<ViewModelInstance*> visited;
  completeViewModelProperties(viewModelInstance, visited);
}

void File::completeViewModelProperties(
    ViewModelInstance* viewModelInstance,
    std::unordered_set<ViewModelInstance*>& visited,
    size_t depth)
{
  // This walks the file's own instances, so a cycle -- or merely a diamond,
  // which costs exponential time -- would recurse without end. Visiting each
  // instance once is enough: the work is idempotent. A chain deeper than
  // kMaxViewModelNesting, which only a crafted file holds, is left
  // unfinished past the cap rather than overflow the stack.
  if (viewModelInstance == nullptr || depth > kMaxViewModelNesting ||
      !visited.insert(viewModelInstance).second)
  {
    return;
  }
  auto viewModel = this->viewModel(viewModelInstance->viewModelId());
  if (viewModel == nullptr)
  {
    return;
  }
  auto propertyValues = viewModelInstance->propertyValues();
  for (auto& value : propertyValues)
  {
    if (value->is<ViewModelInstanceViewModel>())
    {
      auto property = viewModel->property(value->viewModelPropertyId());
      if (property != nullptr && property->is<ViewModelPropertyViewModel>())
      {
        auto valueViewModel = value->as<ViewModelInstanceViewModel>();
        auto propertViewModel = property->as<ViewModelPropertyViewModel>();
        auto viewModelReference = this->viewModel(
            propertViewModel->viewModelReferenceId());
        if (viewModelReference != nullptr)
        {
          completeViewModelProperties(
              viewModelReference->instance(valueViewModel->propertyValue()),
              visited,
              depth + 1);
        }
      }
    }
    else if (value->is<ViewModelInstanceList>())
    {
      auto viewModelList = value->as<ViewModelInstanceList>();
      for (auto& listItem : viewModelList->listItems())
      {
        auto itemViewModel = this->viewModel(listItem->viewModelId());
        if (itemViewModel == nullptr)
        {
          continue;
        }
        completeViewModelProperties(
            itemViewModel->instance(listItem->viewModelInstanceId()),
            visited,
            depth + 1);
      }
    }
    value->viewModelProperty(viewModel->property(value->viewModelPropertyId()));
  }
}

rcp<ViewModelInstance> File::copyViewModelInstance(
    ViewModelInstance* viewModelInstance) const
{
  if (viewModelInstance == nullptr)
  {
    return nullptr;
  }
  std::unordered_map<ViewModelInstance*, rcp<ViewModelInstance>> instancesMap;
  return copyViewModelInstance(viewModelInstance, instancesMap);
}

rcp<ViewModelInstance> File::copyViewModelInstance(
    ViewModelInstance* viewModelInstance,
    std::unordered_map<ViewModelInstance*, rcp<ViewModelInstance>>&
        instancesMap,
    size_t depth) const
{
  // The map is keyed on the *source* instances, so one copy is shared by
  // every reference to the same source. The entry has to go in before the
  // copy is completed, not after: a cycle in the instance graph -- a list
  // item pointing back at an ancestor, say, which the definitions alone do
  // not rule out -- re-enters here for an instance still being completed,
  // and only an up-front entry stops it recursing forever.
  //
  // That entry is null while the copy is in progress, so an active back-edge
  // is dropped rather than wired up. Memoising the copy itself here would
  // close the loop with a strong reference instead, and nothing in the graph
  // would ever release it: rcp has no weak form, so a cyclic instance would
  // be retained for the life of the process. References to an instance that
  // has already been completed still share its copy, so diamonds -- the
  // common case this map exists for -- are unaffected.
  auto itr = instancesMap.find(viewModelInstance);
  if (itr != instancesMap.end())
  {
    return itr->second;
  }
  auto copy = rcp<ViewModelInstance>(
      viewModelInstance->clone()->as<ViewModelInstance>());
  instancesMap[viewModelInstance] = nullptr;
#ifdef WITH_RIVE_TOOLS
  registerViewModelInstance(copy.get(), copy);
#endif
  completeViewModelInstance(copy, instancesMap, depth);
  instancesMap[viewModelInstance] = copy;
  return copy;
}

rcp<ViewModelInstance> File::createViewModelInstance(std::string name) const
{
  for (auto& viewModel : m_ViewModels)
  {
    if (viewModel->is<ViewModel>())
    {
      if (viewModel->name() == name)
      {
        return createViewModelInstance(viewModel);
      }
    }
  }
  return nullptr;
}

rcp<ViewModelInstance> File::createViewModelInstance(
    const std::string& name,
    const std::string& instanceName) const
{
  for (auto& viewModel : m_ViewModels)
  {
    if (viewModel->name() == name)
    {
      auto instance = viewModel->instance(instanceName);
      if (instance != nullptr)
      {
        std::unordered_map<ViewModelInstance*, rcp<ViewModelInstance>>
            instancesMap;
        return copyViewModelInstance(instance, instancesMap);
      }
    }
  }
  return nullptr;
}

rcp<ViewModelInstance> File::createViewModelInstance(
    size_t index,
    size_t instanceIndex) const
{
  if (index < m_ViewModels.size())
  {
    auto viewModel = m_ViewModels[index];
    auto instance = viewModel->instance(instanceIndex);
    if (instance != nullptr)
    {
      std::unordered_map<ViewModelInstance*, rcp<ViewModelInstance>>
          instancesMap;
      return copyViewModelInstance(instance, instancesMap);
    }
  }
  return nullptr;
}

uint32_t File::findViewModelId(ViewModel* search) const
{
  uint32_t viewModelId = 0;
  for (auto& viewModel : m_ViewModels)
  {
    if (viewModel == search)
    {
      break;
    }
    viewModelId++;
  }
  return viewModelId;
}

#ifdef WITH_RIVE_TOOLS
void File::setViewModelInstanceRegistrar(ViewModelInstanceRegistrar* registrar)
{
  m_viewModelInstanceRegistrar = registrar;
}

void File::registerViewModelInstance(
    ViewModelInstance* ptr,
    rcp<ViewModelInstance> ref) const
{
  if (ptr != nullptr && m_viewModelInstanceRegistrar != nullptr)
  {
    m_viewModelInstanceRegistrar->registerInstance(ptr, std::move(ref));
  }
}

bool File::containsViewModelInstance(ViewModelInstance* ptr) const
{
  return m_viewModelInstanceRegistrar != nullptr &&
         m_viewModelInstanceRegistrar->contains(ptr);
}

void File::clearRuntimeViewModelInstances()
{
  if (m_viewModelInstanceRegistrar != nullptr)
  {
    m_viewModelInstanceRegistrar->clear();
  }
}
#endif

rcp<ViewModelInstance> File::createViewModelInstance(ViewModel* viewModel) const
{
  return createBoundedViewModelInstance(viewModel, kMaxViewModelInstances);
}

rcp<ViewModelInstance> File::createBoundedViewModelInstance(
    ViewModel* viewModel,
    size_t maxInstances) const
{
  std::vector<const ViewModel*> creating;
  size_t budget = maxInstances;
  return createViewModelInstance(viewModel, creating, budget);
}

rcp<ViewModelInstance> File::createViewModelInstance(
    ViewModel* viewModel,
    std::vector<const ViewModel*>& creating,
    size_t& budget) const
{
  if (viewModel != nullptr && budget > 0)
  {
    budget--;
    uint32_t viewModelId = findViewModelId(viewModel);

    auto viewModelInstance = new ViewModelInstance();
    viewModelInstance->viewModelId(viewModelId);
    viewModelInstance->viewModel(viewModel);
    auto& properties = viewModel->properties();
    viewModelInstance->reserveValues(properties.size());
    uint32_t propertyId = 0;
    for (auto& property : properties)
    {
      ViewModelInstanceValue* viewModelInstanceValue = nullptr;
      switch (property->coreType())
      {
        case ViewModelPropertyStringBase::typeKey:
          viewModelInstanceValue = new ViewModelInstanceString();
          break;
        case ViewModelPropertyNumberBase::typeKey:
          viewModelInstanceValue = new ViewModelInstanceNumber();
          break;
        case ViewModelPropertyBooleanBase::typeKey:
          viewModelInstanceValue = new ViewModelInstanceBoolean();
          break;
        case ViewModelPropertyColorBase::typeKey:
          viewModelInstanceValue = new ViewModelInstanceColor();
          break;
        case ViewModelPropertyListBase::typeKey:
          viewModelInstanceValue = new ViewModelInstanceList();
          viewModelInstanceValue->as<ViewModelInstanceList>()
              ->parentViewModelInstance(viewModelInstance);
          break;
        case ViewModelPropertyEnumSystemBase::typeKey:
        case ViewModelPropertyEnumCustomBase::typeKey:
        case ViewModelPropertyEnumBase::typeKey:
          viewModelInstanceValue = new ViewModelInstanceEnum();
          break;
        case ViewModelPropertyTriggerBase::typeKey:
          viewModelInstanceValue = new ViewModelInstanceTrigger();
          break;
        case ViewModelPropertyViewModelBase::typeKey:
        {
          viewModelInstanceValue = new ViewModelInstanceViewModel();
          auto propertViewModel = property->as<ViewModelPropertyViewModel>();
          auto viewModelReference = this->viewModel(
              propertViewModel->viewModelReferenceId());
          auto viewModelInstanceViewModel = viewModelInstanceValue->as<
              ViewModelInstanceViewModel>();
          // A view model that contains itself, directly or through
          // others, would recurse until the stack overflows; leave
          // the nested reference empty instead, as for a chain
          // deeper than kMaxViewModelNesting.
          bool cycle = viewModelReference == viewModel ||
                       std::find(
                           creating.begin(),
                           creating.end(),
                           viewModelReference) != creating.end();
          bool tooDeep = creating.size() + 1 >= kMaxViewModelNesting;
          rcp<ViewModelInstance> referenceViewModelInstance;
          if (!cycle && !tooDeep)
          {
            creating.push_back(viewModel);
            referenceViewModelInstance = createViewModelInstance(
                viewModelReference,
                creating,
                budget);
            creating.pop_back();
          }
          if (referenceViewModelInstance)
          {
            viewModelInstanceViewModel->parentViewModelInstance(
                viewModelInstance);
            viewModelInstanceViewModel->referenceViewModelInstance(
                referenceViewModelInstance);
          }
        }
        break;
        case ViewModelPropertyAssetImageBase::typeKey:
          viewModelInstanceValue = new ViewModelInstanceAssetImage();
          break;
        case ViewModelPropertyAssetFontBase::typeKey:
          viewModelInstanceValue = new ViewModelInstanceAssetFont();
          break;
        case ViewModelPropertyAssetBlobBase::typeKey:
          viewModelInstanceValue = new ViewModelInstanceAssetBlob();
          break;
        case ViewModelPropertySymbolListIndexBase::typeKey:
          viewModelInstanceValue = new ViewModelInstanceSymbolListIndex();
          break;
        case ViewModelPropertyArtboardBase::typeKey:
          viewModelInstanceValue = new ViewModelInstanceArtboard();
          break;
        default:
          fprintf(stderr, "Missing view model property type\n");
          break;
      }
      if (viewModelInstanceValue != nullptr)
      {
        viewModelInstanceValue->viewModelProperty(property);
        viewModelInstanceValue->viewModelPropertyId(propertyId);
        viewModelInstance->appendValue(viewModelInstanceValue);
      }
#ifdef WITH_RIVE_EDITOR
      // Runtime-created values are fully wired here, like imported
      // values.
      if (viewModelInstanceValue != nullptr)
        viewModelInstanceValue->markValidated();
#endif
      propertyId++;
    }
#ifdef WITH_RIVE_EDITOR
    viewModelInstance->markValidated();
#endif
#ifdef WITH_RIVE_TOOLS
    if (viewModelInstance)
    {
      auto result = rcp<ViewModelInstance>(viewModelInstance);
      registerViewModelInstance(viewModelInstance, result);
      return result;
    }
#endif
    return rcp<ViewModelInstance>(viewModelInstance);
  }
  return nullptr;
}

rcp<ViewModelInstance> File::createViewModelInstance(Artboard* artboard) const
{
  if ((size_t)artboard->viewModelId() < m_ViewModels.size())
  {
    auto viewModel = m_ViewModels[artboard->viewModelId()];
    if (viewModel != nullptr)
    {
      return createViewModelInstance(viewModel);
    }
  }
  return nullptr;
}

rcp<ViewModelInstance> File::createDefaultViewModelInstance(
    Artboard* artboard) const
{
  if ((size_t)artboard->viewModelId() < m_ViewModels.size())
  {
    auto viewModel = m_ViewModels[artboard->viewModelId()];
    if (viewModel != nullptr)
    {
      return createDefaultViewModelInstance(viewModel);
    }
  }
  return nullptr;
}

rcp<ViewModelInstance> File::createDefaultViewModelInstance(
    ViewModel* viewModel) const
{
  auto viewModelInstance = viewModel->instance(0);
  if (viewModelInstance != nullptr)
  {
    return copyViewModelInstance(viewModelInstance);
  }
  return createViewModelInstance(viewModel);
}

ViewModelInstanceListItem* File::viewModelInstanceListItem(
    rcp<ViewModelInstance> viewModelInstance)
{
  // Search for an implicit artboard linked to the viewModel.
  // It will return the first one it finds, but there could be more.
  // We should decide if we want to be more restrictive and only return
  // an artboard if one and only one is found.
  for (auto& artboard : m_artboards)
  {
    if (artboard->viewModelId() == viewModelInstance->viewModelId())
    {
      return viewModelInstanceListItem(viewModelInstance, artboard);
    }
  }
  return nullptr;
}

ViewModelInstanceListItem* File::viewModelInstanceListItem(
    rcp<ViewModelInstance> viewModelInstance,
    Artboard* artboard)
{
  auto viewModelInstanceListItem = new ViewModelInstanceListItem();
  viewModelInstanceListItem->viewModelInstance(viewModelInstance);
  viewModelInstanceListItem->artboard(artboard);
  return viewModelInstanceListItem;
}

ViewModel* File::viewModel(std::string name) const
{
  for (auto& viewModel : m_ViewModels)
  {
    if (viewModel->name() == name)
    {
      return viewModel;
    }
  }
  return nullptr;
}

ViewModel* File::viewModel(size_t index) const
{
  if (index < m_ViewModels.size())
  {
    return m_ViewModels[index];
  }
  return nullptr;
}

uint32_t File::viewModelId(const std::string& name) const
{
  for (uint32_t i = 0; i < m_ViewModels.size(); i++)
  {
    auto vm = m_ViewModels[i];
    if (vm != nullptr && vm->name() == name)
    {
      return i;
    }
  }
  return static_cast<uint32_t>(m_ViewModels.size());
}

std::vector<ViewModel*> File::globalViewModels() const
{
  std::vector<ViewModel*> viewModels;
  for (ViewModel* vm : m_ViewModels)
  {
    if (vm != nullptr && static_cast<ViewModelType>(vm->viewModelType()) ==
                             ViewModelType::global)
    {
      viewModels.push_back(vm);
    }
  }
  return viewModels;
}

std::vector<std::string> File::globalViewModelNames() const
{
  std::vector<std::string> names;
  for (ViewModel* vm : globalViewModels())
  {
    names.push_back(vm->name());
  }
  return names;
}

ViewModelRuntime* File::viewModelByIndex(size_t index) const
{
  if (index < m_ViewModels.size())
  {
    return viewModelRuntime(m_ViewModels[index]);
  }
  fprintf(
      stderr,
      "Could not find View Model. Index %zu is out of range.\n",
      index);
  return nullptr;
}

ViewModelRuntime* File::viewModelByName(std::string name) const
{
  for (auto& viewModel : m_ViewModels)
  {
    if (viewModel->name() == name)
    {
      return viewModelRuntime(viewModel);
    }
  }
  fprintf(stderr, "Could not find View Model named %s.\n", name.c_str());
  return nullptr;
}

ViewModelRuntime* File::defaultArtboardViewModel(Artboard* artboard) const
{
  if (artboard == nullptr)
  {
    return nullptr;
  }
  if ((size_t)artboard->viewModelId() < m_ViewModels.size())
  {
    auto viewModel = m_ViewModels[artboard->viewModelId()];
    return viewModelRuntime(viewModel);
  }
  fprintf(
      stderr,
      "Could not find a View Model linked to Artboard %s.\n",
      artboard->name().c_str());
  return nullptr;
}

ViewModelRuntime* File::viewModelRuntime(ViewModel* viewModel) const
{
  auto& runtime = m_viewModelRuntimes[viewModel];
  if (runtime == nullptr)
  {
    runtime = make_rcp<ViewModelRuntime>(viewModel, this);
  }
  return runtime.get();
}

Span<const rcp<FileAsset>> File::assets() const { return m_fileAssets; }

const std::vector<DataEnum*>& File::enums() const { return m_Enums; }

#ifdef WITH_RIVE_TOOLS
const std::vector<uint8_t> File::stripAssets(
    Span<const uint8_t> bytes,
    std::set<uint16_t> typeKeys,
    ImportResult* result)
{
  std::vector<uint8_t> strippedData;
  strippedData.reserve(bytes.size());
  BinaryReader reader(bytes);
  RuntimeHeader header;
  if (!RuntimeHeader::read(reader, header))
  {
    if (result)
    {
      *result = ImportResult::malformed;
    }
  }
  else if (header.majorVersion() != majorVersion)
  {
    if (result)
    {
      *result = ImportResult::unsupportedVersion;
    }
  }
  else
  {
    strippedData.insert(strippedData.end(), bytes.data(), reader.position());
    const uint8_t* from = reader.position();
    const uint8_t* to = reader.position();
    uint16_t lastAssetType = 0;
    while (!reader.reachedEnd())
    {
      bool malformed = false;
      auto object = readRuntimeObject(reader, header, malformed);
      if (malformed)
      {
        if (result)
        {
          *result = ImportResult::malformed;
        }
        return std::vector<uint8_t>();
      }
      if (object == nullptr)
      {
        continue;
      }
      if (object->is<FileAssetBase>())
      {
        lastAssetType = object->coreType();
      }
      if (object->is<FileAssetContents>() &&
          typeKeys.find(lastAssetType) != typeKeys.end())
      {
        if (from != to)
        {
          strippedData.insert(strippedData.end(), from, to);
        }
        from = reader.position();
      }
      delete object;
      to = reader.position();
    }
    if (from != to)
    {
      strippedData.insert(strippedData.end(), from, to);
    }
    *result = ImportResult::success;
  }
  return strippedData;
}

#endif

rcp<FileAsset> File::asset(size_t index)
{
  if (index >= 0 && index < m_fileAssets.size())
  {
    return m_fileAssets[index];
  }
  return nullptr;
}
