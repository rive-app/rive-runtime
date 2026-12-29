#ifdef WITH_RIVE_SCRIPTING_WASM

// ABI-level checks of rive_ffi_v1 that need no generated adapters. The tests
// tagged [ffi_abi] register extensions, which only works until the first
// script VM of the process starts: run them on their own (unit_tests
// "[ffi_abi]") to exercise every registration path; in a full run the
// success paths report RIVE_FFI_ERR_CLOSED and say so.

#include "catch.hpp"
#include "rive/file.hpp"
#include "rive/wasm/ffi.hpp"
#include "rive/wasm/runtime_extension.hpp"
#include "rive/wasm/wasm_lane.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"
#include "rive_file_reader.hpp"
#include "../../../src/wasm/wasm_lane_imports_gen.hpp"
#include "../../../src/wasm/wasm_ffi_internal.hpp"

#include <atomic>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace rive;

namespace
{
int32_t dummyNative(void*) { return 42; }
void dummyDestroy(void* p)
{
  auto* counter = static_cast<int*>(p);
  ++(*counter);
}
void noopDestroy(void*) {}

// A well-formed descriptor over storage the test owns; each case breaks one
// thing.
struct TestExtension
{
  rive_ffi_native_entry mainEntries[2] = {
      {"Store.get@00000001", (void*)&dummyNative, "(i)i"},
      {"Store.put@00000002", (void*)&dummyNative, "(ii)"},
  };
  rive_ffi_native_entry laneEntries[1] = {
      {"crc@00000003", (void*)&dummyNative, "(i)i"},
  };
  rive_ffi_resource_desc resources[2] = {
      {"Store", &noopDestroy},
      {"Cursor", &noopDestroy},
  };
  rive_ffi_extension_state state{};
  rive_ffi_extension_desc desc{};

  explicit TestExtension(const char* name)
  {
    desc.structSize = sizeof(rive_ffi_extension_desc);
    desc.abiVersion = RIVE_FFI_ABI_VERSION;
    desc.name = name;
    desc.mainNatives = mainEntries;
    desc.mainNativeCount = 2;
    desc.laneNatives = laneEntries;
    desc.laneNativeCount = 1;
    desc.resources = resources;
    desc.resourceCount = 2;
    desc.state = &state;
  }

  bool stateUntouched() const
  {
    return state.extId == 0 && state.resourceTypeBase == 0;
  }
};

// The status of a registration that should have succeeded: RIVE_FFI_OK, or
// RIVE_FFI_ERR_CLOSED when a script VM already started in this process.
bool registeredOrClosed(rive_ffi_status status)
{
  if (status == RIVE_FFI_ERR_CLOSED)
  {
    WARN("registration is closed in this process; run unit_tests "
         "\"[ffi_abi]\" on its own to cover the success paths");
    return false;
  }
  REQUIRE(status == RIVE_FFI_OK);
  return true;
}

std::vector<uint16_t> utf16Of(const std::u16string& text)
{
  return std::vector<uint16_t>(text.begin(), text.end());
}
} // namespace

TEST_CASE("FFI FileImportOptions fits within 16 bytes", "[wasm][ffi]")
{
  STATIC_REQUIRE(sizeof(FileImportOptions) <= 16);
  FileImportOptions opts;
  CHECK(opts.ffiGrants == 0);
  CHECK(opts.cloudEndpoint == 0);
  CHECK(opts.deferDecoding == false);
}

TEST_CASE(
    "FFI laneImportRefusal allows ffi-lane: on job and worker only",
    "[wasm][ffi]")
{
  // job = 0, worker = 1, processor = 2
  CHECK(
      laneImportRefusal(0, "ffi-lane:acme.store", "crc32@12345678") == nullptr);
  CHECK(
      laneImportRefusal(1, "ffi-lane:acme.store", "load@12345678") == nullptr);
  // Audio processors are closed to FFI.
  const char* procRefusal = laneImportRefusal(
      2,
      "ffi-lane:acme.store",
      "crc32@12345678");
  REQUIRE(procRefusal != nullptr);
  CHECK(
      std::string_view(procRefusal).find("audio processor") !=
      std::string_view::npos);
  // Empty extension name after prefix is refused everywhere.
  CHECK(laneImportRefusal(0, "ffi-lane:", "foo") != nullptr);
  CHECK(laneImportRefusal(1, "ffi-lane:", "foo") != nullptr);
  // Main-lane ffi: prefix is refused on ALL lanes.
  CHECK(
      laneImportRefusal(0, "ffi:acme.store", "Store.open@12345678") != nullptr);
  CHECK(
      laneImportRefusal(1, "ffi:acme.store", "Store.open@12345678") != nullptr);
  CHECK(
      laneImportRefusal(2, "ffi:acme.store", "Store.open@12345678") != nullptr);
  // rive_ffi_v1.has and take are open to job and worker, closed to processor.
  CHECK(laneImportRefusal(0, "rive_ffi_v1", "has") == nullptr);
  CHECK(laneImportRefusal(1, "rive_ffi_v1", "has") == nullptr);
  CHECK(laneImportRefusal(2, "rive_ffi_v1", "has") != nullptr);
  CHECK(laneImportRefusal(0, "rive_ffi_v1", "take") == nullptr);
  CHECK(laneImportRefusal(1, "rive_ffi_v1", "take") == nullptr);
  CHECK(laneImportRefusal(2, "rive_ffi_v1", "take") != nullptr);
  // rive_ffi_v1.release is main-lane only.
  CHECK(laneImportRefusal(0, "rive_ffi_v1", "release") != nullptr);
  CHECK(laneImportRefusal(1, "rive_ffi_v1", "release") != nullptr);
  CHECK(laneImportRefusal(2, "rive_ffi_v1", "release") != nullptr);
}

TEST_CASE(
    "FFI HandleTable typeId isolation and bit 23 reservation",
    "[wasm][ffi]")
{
  WasmScriptingVM::HandleTable table;
  int a = 1;
  int b = 2;
  uint32_t h1 = table.mintFfi(&a, 10);
  uint32_t h2 = table.mintFfi(&b, 20);
  REQUIRE(h1 != 0);
  REQUIRE(h2 != 0);
  // Bit 23 is reserved for JS handles; bit 31 is reserved for shared IDs.
  CHECK((h1 & 0x800000u) == 0);
  CHECK((h1 & 0x80000000u) == 0);
  CHECK((h2 & 0x800000u) == 0);

  CHECK(table.resolveFfi(h1, 10) == &a);
  CHECK(table.resolveFfi(h1, 20) == nullptr); // wrong typeId
  CHECK(table.resolveFfi(h2, 20) == &b);
  CHECK(table.resolveFfi(h2, 10) == nullptr); // wrong typeId
  // Regular tag resolve rejects ffiResource when given another tag.
  CHECK(table.resolve(h1, WasmScriptingVM::HandleTable::Tag::path) == nullptr);

  table.release(h1, WasmScriptingVM::HandleTable::Tag::ffiResource);
  CHECK(table.resolveFfi(h1, 10) == nullptr); // stale after release
}

TEST_CASE("FFI resource pin defers destroy until last ref drops", "[wasm][ffi]")
{
  int destroyed = 0;
  auto* pin = new FfiResourcePin(&destroyed, &dummyDestroy, 7);
  rcp<FfiResourcePin> asyncHold = ref_rcp(pin);
  // Simulate handle release while async work holds a ref.
  pin->unref();
  CHECK(destroyed == 0);
  // Async completion settles and drops its ref -> destroy runs now.
  asyncHold = nullptr;
  CHECK(destroyed == 1);
}

TEST_CASE(
    "FFI minting a live object shares its pin; destroy runs once",
    "[wasm][ffi][ffi_abi]")
{
  size_t baseline = ffiLiveResourceCount();
  int destroyed = 0;
  const char* error = nullptr;
  rcp<FfiResourcePin> first = ffiAcquireResourcePin(
      &destroyed,
      5,
      &dummyDestroy,
      &error);
  REQUIRE(first != nullptr);
  CHECK(error == nullptr);
  CHECK(ffiLiveResourceCount() == baseline + 1);

  // The same pointer again (as another VM would mint it): the same pin.
  rcp<FfiResourcePin> second = ffiAcquireResourcePin(
      &destroyed,
      5,
      &dummyDestroy,
      &error);
  CHECK(second.get() == first.get());
  CHECK(ffiLiveResourceCount() == baseline + 1);

  // Under another type: refused, and the live pin is untouched.
  rcp<FfiResourcePin> wrong = ffiAcquireResourcePin(
      &destroyed,
      6,
      &dummyDestroy,
      &error);
  CHECK(wrong == nullptr);
  REQUIRE(error != nullptr);
  CHECK(std::string(error).find("different type") != std::string::npos);

  first = nullptr;
  CHECK(destroyed == 0);
  CHECK(ffiLiveResourceCount() == baseline + 1);
  second = nullptr;
  CHECK(destroyed == 1);
  CHECK(ffiLiveResourceCount() == baseline);

  // Once gone, the pointer is a new object again.
  rcp<FfiResourcePin> again = ffiAcquireResourcePin(
      &destroyed,
      6,
      &dummyDestroy,
      &error);
  REQUIRE(again != nullptr);
  CHECK(again->typeId == 6);
  again = nullptr;
  CHECK(destroyed == 2);
}

TEST_CASE(
    "FFI pin whose object a newer pin took over leaves its destroy to it",
    "[wasm][ffi][ffi_abi]")
{
  size_t baseline = ffiLiveResourceCount();
  int destroyed = 0;
  // As a dying pin is once another thread minted its object again.
  auto* dying = new FfiResourcePin(&destroyed, &dummyDestroy, 5);
  dying->tracked = true;
  const char* error = nullptr;
  rcp<FfiResourcePin> newer = ffiAcquireResourcePin(
      &destroyed,
      5,
      &dummyDestroy,
      &error);
  REQUIRE(newer != nullptr);

  SECTION("still live")
  {
    dying->unref();
    CHECK(destroyed == 0);
    CHECK(ffiLiveResourceCount() == baseline + 1);
    newer = nullptr;
  }
  SECTION("already gone")
  {
    newer = nullptr;
    CHECK(destroyed == 1);
    dying->unref();
  }
  CHECK(destroyed == 1);
  CHECK(ffiLiveResourceCount() == baseline);
}

TEST_CASE("FFI UTF-16 to UTF-8 single-pass transcoding", "[wasm][ffi]")
{
  // "Hi 😀" in UTF-16LE: 'H', 'i', ' ', 0xD83D, 0xDE00
  const uint16_t src[] = {'H', 'i', ' ', 0xD83D, 0xDE00};
  ffi::Text text(src, 5, false);
  CHECK(!text.isNull());
  CHECK(text.size() == 5);
  CHECK(text.utf8() == "Hi \xF0\x9F\x98\x80");

  // A capacity too small for the next code point stops before it.
  char small[4];
  CHECK(rive_ffi_utf16_to_utf8(src, 5, small, 4) == 3);
  CHECK(rive_ffi_utf16_to_utf8(nullptr, 5, small, 4) == 0);
}

TEST_CASE(
    "FFI Text::utf8 keeps surrogate pairs across its chunks",
    "[wasm][ffi]")
{
  // Text converts in 1 << 20 unit chunks; put a pair across the first edge.
  const uint32_t chunk = 1u << 20;
  std::vector<uint16_t> units(chunk + 1, 'a');
  units[chunk - 1] = 0xD83D;
  units[chunk] = 0xDE00;
  ffi::Text text(units.data(), (uint32_t)units.size(), false);
  std::string utf8 = text.utf8();
  REQUIRE(utf8.size() == (chunk - 1) + 4);
  CHECK(utf8.substr(chunk - 1) == "\xF0\x9F\x98\x80");
  CHECK(utf8[0] == 'a');
}

TEST_CASE("FFI status messages", "[wasm][ffi][ffi_abi]")
{
  const rive_ffi_status all[] = {
      RIVE_FFI_OK,
      RIVE_FFI_ERR_UNAVAILABLE,
      RIVE_FFI_ERR_CLOSED,
      RIVE_FFI_ERR_ABI_VERSION,
      RIVE_FFI_ERR_INVALID_DESCRIPTOR,
      RIVE_FFI_ERR_DUPLICATE_NAME,
      RIVE_FFI_ERR_ALREADY_REGISTERED};
  std::vector<std::string> seen;
  for (rive_ffi_status status : all)
  {
    const char* message = rive_ffi_status_message(status);
    REQUIRE(message != nullptr);
    CHECK(message[0] != '\0');
    for (const std::string& other : seen)
    {
      CHECK(other != message);
    }
    seen.push_back(message);
  }
  CHECK(std::string(rive_ffi_status_message(999)) == "unknown rive_ffi status");
  CHECK(std::string(rive_ffi_status_message(-1)) == "unknown rive_ffi status");
  ffi::RegisterResult result{RIVE_FFI_ERR_CLOSED};
  CHECK(!result);
  CHECK(
      std::string(result.message()) ==
      rive_ffi_status_message(RIVE_FFI_ERR_CLOSED));
}

TEST_CASE(
    "FFI registration rejects each malformed descriptor as a whole",
    "[wasm][ffi][ffi_abi]")
{
  CHECK(
      rive_ffi_register_extension(nullptr) == RIVE_FFI_ERR_INVALID_DESCRIPTOR);
  CHECK(
      registerRuntimeExtension(RuntimeExtension()).status ==
      RIVE_FFI_ERR_INVALID_DESCRIPTOR);

  auto expect = [](TestExtension& ext, rive_ffi_status status) {
    rive_ffi_extension_desc before = ext.desc;
    CHECK(rive_ffi_register_extension(&ext.desc) == status);
    // Nothing is written: not the descriptor, not its state.
    CHECK(memcmp(&before, &ext.desc, sizeof(before)) == 0);
    CHECK(ext.stateUntouched());
  };

  {
    TestExtension ext("unit.bad.abi");
    ext.desc.abiVersion = 2;
    expect(ext, RIVE_FFI_ERR_ABI_VERSION);
  }
  {
    TestExtension ext("unit.bad.size");
    ext.desc.structSize = sizeof(rive_ffi_extension_desc) - 8;
    expect(ext, RIVE_FFI_ERR_INVALID_DESCRIPTOR);
  }
  for (const char* name : {"", "has space", "slash/name", "colon:name", "ü"})
  {
    TestExtension ext(name);
    expect(ext, RIVE_FFI_ERR_INVALID_DESCRIPTOR);
  }
  {
    TestExtension ext("unit.null.name");
    ext.desc.name = nullptr;
    expect(ext, RIVE_FFI_ERR_INVALID_DESCRIPTOR);
  }
  {
    TestExtension ext("unit.null.main");
    ext.desc.mainNatives = nullptr;
    expect(ext, RIVE_FFI_ERR_INVALID_DESCRIPTOR);
  }
  {
    TestExtension ext("unit.null.lane");
    ext.desc.laneNatives = nullptr;
    expect(ext, RIVE_FFI_ERR_INVALID_DESCRIPTOR);
  }
  {
    TestExtension ext("unit.null.resources");
    ext.desc.resources = nullptr;
    expect(ext, RIVE_FFI_ERR_INVALID_DESCRIPTOR);
  }
  {
    TestExtension ext("unit.null.func");
    ext.mainEntries[1].func = nullptr;
    expect(ext, RIVE_FFI_ERR_INVALID_DESCRIPTOR);
  }
  {
    TestExtension ext("unit.null.signature");
    ext.mainEntries[0].signature = nullptr;
    expect(ext, RIVE_FFI_ERR_INVALID_DESCRIPTOR);
  }
  {
    // One bad lane entry rejects the good main entries with it.
    TestExtension ext("unit.null.lane.name");
    ext.laneEntries[0].name = nullptr;
    expect(ext, RIVE_FFI_ERR_INVALID_DESCRIPTOR);
  }
  {
    TestExtension ext("unit.repeat.entry");
    ext.mainEntries[1].name = ext.mainEntries[0].name;
    expect(ext, RIVE_FFI_ERR_INVALID_DESCRIPTOR);
  }
  {
    TestExtension ext("unit.null.destroy");
    ext.resources[1].destroy = nullptr;
    expect(ext, RIVE_FFI_ERR_INVALID_DESCRIPTOR);
  }
  {
    TestExtension ext("unit.null.state");
    ext.desc.state = nullptr;
    rive_ffi_extension_desc before = ext.desc;
    CHECK(
        rive_ffi_register_extension(&ext.desc) ==
        RIVE_FFI_ERR_INVALID_DESCRIPTOR);
    CHECK(memcmp(&before, &ext.desc, sizeof(before)) == 0);
  }
  {
    // Zero counts may come with null arrays. Static: a registered
    // descriptor must outlive the process's script VMs.
    static TestExtension ext("unit.empty.ok");
    ext.desc.mainNatives = nullptr;
    ext.desc.mainNativeCount = 0;
    ext.desc.laneNatives = nullptr;
    ext.desc.laneNativeCount = 0;
    ext.desc.resources = nullptr;
    ext.desc.resourceCount = 0;
    rive_ffi_status status = rive_ffi_register_extension(&ext.desc);
    if (registeredOrClosed(status))
    {
      CHECK(ext.state.extId != 0);
    }
  }
  // None of the rejected names were registered.
  auto grants = ffi::createGrantSet({"unit.null.lane.name"});
  auto snapshot = ffiSnapshotGrants(grants, nullptr);
  REQUIRE(snapshot != nullptr);
  CHECK(snapshot->bits.empty());
  CHECK(snapshot->unresolved.size() == 1);
  ffi::releaseGrantSet(grants);
}

TEST_CASE(
    "FFI registration records ids only in the extension's state",
    "[wasm][ffi][ffi_abi]")
{
  static TestExtension ext("unit.valid");
  rive_ffi_extension_desc before = ext.desc;
  rive_ffi_status status = rive_ffi_register_extension(&ext.desc);
  if (!registeredOrClosed(status))
  {
    CHECK(ext.stateUntouched());
    return;
  }
  CHECK(memcmp(&before, &ext.desc, sizeof(before)) == 0);
  CHECK(ext.state.extId != 0);
  CHECK(ext.state.resourceTypeBase != 0);

  // The same descriptor (its state) again.
  CHECK(
      rive_ffi_register_extension(&ext.desc) ==
      RIVE_FFI_ERR_ALREADY_REGISTERED);
  // Another descriptor under the same name.
  static TestExtension twin("unit.valid");
  CHECK(rive_ffi_register_extension(&twin.desc) == RIVE_FFI_ERR_DUPLICATE_NAME);
  CHECK(twin.stateUntouched());

  // Another extension's resource types follow this one's.
  static TestExtension next("unit.valid.next");
  REQUIRE(rive_ffi_register_extension(&next.desc) == RIVE_FFI_OK);
  CHECK(next.state.extId == ext.state.extId + 1);
  CHECK(next.state.resourceTypeBase == ext.state.resourceTypeBase + 2);

  // Grants and has() resolve against it from a snapshot.
  ffi::GrantSetId set = ffi::createGrantSet(
      {ffi::Grant{"unit.valid", "mounts=/tmp"}, ffi::Grant{"unit.missing"}});
  REQUIRE(set != 0);
  auto snapshot = ffiSnapshotGrants(set, &ext);
  REQUIRE(snapshot != nullptr);
  CHECK(snapshot->vmId == &ext);
  CHECK(snapshot->has(ext.state.extId));
  CHECK(!snapshot->has(next.state.extId));
  REQUIRE(snapshot->config(ext.state.extId) != nullptr);
  CHECK(*snapshot->config(ext.state.extId) == "mounts=/tmp");
  CHECK(snapshot->unresolved == std::vector<std::string>{"unit.missing"});

  // Releasing the set changes nothing for a snapshot already taken.
  ffi::releaseGrantSet(set);
  CHECK(ffiGrantSetRefCount(set) == 0);
  CHECK(ffiHasQuery(snapshot.get(), "unit.valid", "", false) == 1);
  CHECK(
      ffiHasQuery(
          snapshot.get(),
          "ffi:unit.valid",
          "Store.get@00000001",
          false) == 1);
  CHECK(ffiHasQuery(snapshot.get(), "unit.valid", "crc@00000003", false) == 1);
  CHECK(ffiHasQuery(snapshot.get(), "unit.valid", "missing", false) == 0);
  // Lanes reach only lane functions.
  CHECK(ffiHasQuery(snapshot.get(), "unit.valid", "", true) == 1);
  CHECK(ffiHasQuery(snapshot.get(), "unit.valid", "crc@00000003", true) == 1);
  CHECK(
      ffiHasQuery(snapshot.get(), "unit.valid", "Store.get@00000001", true) ==
      0);
  CHECK(ffiHasQuery(snapshot.get(), "ffi:unit.valid", "", true) == 0);
  CHECK(ffiHasQuery(snapshot.get(), "unit.valid.next", "", false) == 0);
  CHECK(ffiHasQuery(nullptr, "unit.valid", "", false) == 0);

  // An extension without lane functions answers has(ext, "") with 0 on lanes.
  static TestExtension mainOnly("unit.valid.mainonly");
  mainOnly.desc.laneNatives = nullptr;
  mainOnly.desc.laneNativeCount = 0;
  REQUIRE(rive_ffi_register_extension(&mainOnly.desc) == RIVE_FFI_OK);
  ffi::GrantSetId mainSet = ffi::createGrantSet({"unit.valid.mainonly"});
  auto mainSnapshot = ffiSnapshotGrants(mainSet, nullptr);
  ffi::releaseGrantSet(mainSet);
  CHECK(ffiHasQuery(mainSnapshot.get(), "unit.valid.mainonly", "", false) == 1);
  CHECK(ffiHasQuery(mainSnapshot.get(), "unit.valid.mainonly", "", true) == 0);

  // Import diagnostics come from the snapshot too.
  CHECK(ffiDiagnoseImport(
            snapshot.get(),
            "ffi:unit.valid",
            "Store.get@00000001",
            true)
            .empty());
  CHECK(
      ffiDiagnoseImport(
          snapshot.get(),
          "ffi:unit.valid",
          "Store.get@ffffffff",
          false)
          .find("digest mismatch") != std::string::npos);
  CHECK(
      ffiDiagnoseImport(
          snapshot.get(),
          "ffi:unit.valid.next",
          "Store.get@00000001",
          true)
          .find("not granted") != std::string::npos);
}

TEST_CASE(
    "FFI grant sets are reference counted and carry configs",
    "[wasm][ffi][ffi_abi]")
{
  CHECK(rive_ffi_create_grant_set(nullptr, 3) == 0);
  rive_ffi_grant none[] = {{nullptr, "x"}, {"", nullptr}};
  CHECK(rive_ffi_create_grant_set(none, 2) == 0);
  CHECK(rive_ffi_create_grant_set(none, 0) == 0);

  rive_ffi_grant grants[] = {
      {"unit.grant.a", "alpha"},
      {"unit.grant.b", nullptr},
      {"unit.grant.a", "ignored repeat"}};
  uint32_t id = rive_ffi_create_grant_set(grants, 3);
  REQUIRE(id != 0);
  CHECK(ffiGrantSetRefCount(id) == 1);
  rive_ffi_retain_grant_set(id);
  CHECK(ffiGrantSetRefCount(id) == 2);
  rive_ffi_release_grant_set(id);
  CHECK(ffiGrantSetRefCount(id) == 1);

  uint32_t other = ffi::createGrantSet({"unit.grant.a"});
  CHECK(other != id);
  rive_ffi_release_grant_set(other);
  CHECK(ffiGrantSetRefCount(other) == 0);

  rive_ffi_release_grant_set(id);
  CHECK(ffiGrantSetRefCount(id) == 0);
  CHECK(ffiSnapshotGrants(id, nullptr) == nullptr);
  // Unknown and zero ids are ignored.
  rive_ffi_retain_grant_set(id);
  rive_ffi_release_grant_set(id);
  rive_ffi_retain_grant_set(0);
  rive_ffi_release_grant_set(0);
  CHECK(ffiGrantSetRefCount(id) == 0);
  CHECK(ffiSnapshotGrants(0, nullptr) == nullptr);
}

TEST_CASE("FFI a file retains its grant set for its life", "[wasm][ffi]")
{
  ffi::GrantSetId set = grantRuntimeExtensions({"unit.file.grant"});
  REQUIRE(set != 0);
  auto bytes = ReadFile("assets/two_artboards.riv");
  FileImportOptions options;
  options.ffiGrants = set;
  ImportResult result;
  rcp<File> file = File::import(
      bytes,
      &gNoOpFactory,
      &result,
      (FileAssetLoader*)nullptr,
      nullptr,
      false,
      options);
  REQUIRE(result == ImportResult::success);
  REQUIRE(file != nullptr);
  CHECK(ffiGrantSetRefCount(set) == 2);
  // The host may drop its reference right after import.
  releaseRuntimeExtensionGrants(set);
  CHECK(ffiGrantSetRefCount(set) == 1);
  file = nullptr;
  CHECK(ffiGrantSetRefCount(set) == 0);
}

TEST_CASE("FFI completion ids settle at most once", "[wasm][ffi][ffi_abi]")
{
  size_t baseline = ffiLiveCompletionCount();
  auto bridge = std::make_shared<FfiVmBridge>();
  // Never dereferenced: settlement only checks the bridge still has a VM.
  bridge->vm = reinterpret_cast<WasmScriptingVM*>(bridge.get());

  rive_ffi_completion first = ffiCreateMainCompletion(bridge, 7, nullptr);
  REQUIRE(first != 0);
  CHECK(ffiLiveCompletionCount() == baseline + 1);
  CHECK(rive_ffi_async_is_cancelled(first) == 0);

  uint32_t value = 0x01020304;
  rive_ffi_async_resolve_bytes(first, &value, sizeof(value));
  rive_ffi_async_resolve_bool(first, 1);
  rive_ffi_async_reject_utf8(first, "late", 4);
  rive_ffi_async_drop(first);
  REQUIRE(bridge->mainSettled.size() == 1);
  CHECK(bridge->mainSettled[0].token == 7);
  CHECK(bridge->mainSettled[0].status == 4.0);
  CHECK(bridge->mainSettled[0].bytes.size() == 4);
  CHECK(rive_ffi_async_is_cancelled(first) == 1);
  CHECK(ffiLiveCompletionCount() == baseline);

  // A new completion may reuse the slot, never the id: the stale id stays
  // inert.
  rive_ffi_completion second = ffiCreateMainCompletion(bridge, 8, nullptr);
  REQUIRE(second != 0);
  CHECK(second != first);
  CHECK(rive_ffi_async_is_cancelled(second) == 0);
  rive_ffi_async_resolve_void(first);
  CHECK(bridge->mainSettled.size() == 1);
  CHECK(rive_ffi_async_is_cancelled(second) == 0);

  // A cancelled completion reports it, delivers nothing, and still settles
  // (freeing its slot) when the extension gets round to it.
  ffiCancelCompletion(second);
  CHECK(rive_ffi_async_is_cancelled(second) == 1);
  rive_ffi_async_resolve_utf8(second, "x", 1);
  CHECK(bridge->mainSettled.size() == 1);
  CHECK(ffiLiveCompletionCount() == baseline);

  // 0 and ids nobody minted are ignored.
  CHECK(rive_ffi_async_is_cancelled(0) == 1);
  CHECK(rive_ffi_async_is_cancelled(0xdeadbeef00000001ull) == 1);
  rive_ffi_async_resolve_void(0);
  rive_ffi_async_drop(0xffffffffffffffffull);
  rive_ffi_async_reject_utf8(0x1234, nullptr, 50);

  // Rejections carry their UTF-16 message as -(bytes + 1).
  rive_ffi_completion third = ffiCreateMainCompletion(bridge, 9, nullptr);
  rive_ffi_async_reject_utf8(third, "no", 2);
  REQUIRE(bridge->mainSettled.size() == 2);
  CHECK(bridge->mainSettled[1].status == -5.0);

  // Once the VM is gone, settling is harmless and delivers nothing.
  rive_ffi_completion orphan = ffiCreateMainCompletion(bridge, 10, nullptr);
  ffiAbandonBridge(bridge);
  rive_ffi_async_resolve_void(orphan);
  CHECK(bridge->mainSettled.empty());
  CHECK(ffiLiveCompletionCount() == baseline);
}

TEST_CASE("FFI completions settle once across threads", "[wasm][ffi][ffi_abi]")
{
  auto bridge = std::make_shared<FfiVmBridge>();
  bridge->vm = reinterpret_cast<WasmScriptingVM*>(bridge.get());
  std::vector<rive_ffi_completion> ids;
  for (uint32_t i = 0; i < 64; ++i)
  {
    ids.push_back(ffiCreateMainCompletion(bridge, i + 1, nullptr));
  }
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t)
  {
    threads.emplace_back([&ids, t] {
      for (rive_ffi_completion id : ids)
      {
        if (t % 2 == 0)
        {
          rive_ffi_async_resolve_bool(id, 1);
        }
        else
        {
          rive_ffi_async_drop(id);
        }
      }
    });
  }
  for (auto& thread : threads)
  {
    thread.join();
  }
  CHECK(bridge->mainSettled.size() == ids.size());
  for (rive_ffi_completion id : ids)
  {
    CHECK(rive_ffi_async_is_cancelled(id) == 1);
  }
}

TEST_CASE(
    "FFI a pinned resource is destroyed when its completion settles",
    "[wasm][ffi][ffi_abi]")
{
  int destroyed = 0;
  const char* error = nullptr;
  rcp<FfiResourcePin> pin = ffiAcquireResourcePin(
      &destroyed,
      3,
      &dummyDestroy,
      &error);
  REQUIRE(pin != nullptr);
  rive_ffi_completion completion = ffiCreateMainCompletion(nullptr, 1, pin);
  // The handle goes first; the pending call keeps the object.
  pin = nullptr;
  CHECK(destroyed == 0);
  // Even a cancelled call keeps it until it settles.
  ffiCancelCompletion(completion);
  CHECK(destroyed == 0);
  rive_ffi_async_resolve_void(completion);
  CHECK(destroyed == 1);
  rive_ffi_async_resolve_void(completion);
  CHECK(destroyed == 1);
}

TEST_CASE(
    "FFI worker calls abandoned before their thunk free their payload",
    "[wasm][ffi][ffi_abi]")
{
  auto bridge = std::make_shared<FfiVmBridge>();
  bridge->vm = reinterpret_cast<WasmScriptingVM*>(bridge.get());
  auto observer = std::make_shared<FfiVmBridge>();
  observer->vm = reinterpret_cast<WasmScriptingVM*>(observer.get());

  int freed = 0;
  rive_ffi_completion completion = ffiCreateMainCompletion(
      observer,
      5,
      nullptr);
  bridge->workerCalls.push_back(
      {1,
       [](rive_ffi_call_ctx*, void*, rive_ffi_completion) {
         FAIL("an abandoned call's thunk never runs");
       },
       &freed,
       &dummyDestroy,
       completion});
  ffiAbandonBridge(bridge);
  CHECK(freed == 1);
  // The call was rejected.
  REQUIRE(observer->mainSettled.size() == 1);
  CHECK(observer->mainSettled[0].status < 0);
  CHECK(rive_ffi_async_is_cancelled(completion) == 1);
}

TEST_CASE(
    "FFI call contexts fail closed outside an entered call",
    "[wasm][ffi][ffi_abi]")
{
  // A context too small for this runtime.
  rive_ffi_call_ctx small = RIVE_FFI_CALL_CTX_INIT;
  small.structSize = 8;
  CHECK(rive_ffi_enter_vm(nullptr, 1, &small, "fn") == 0);
  CHECK(rive_ffi_call_vm_id(&small) == nullptr);
  const char* config = "unchanged";
  CHECK(rive_ffi_call_grant_config(&small, &config) == 0);
  CHECK(config == nullptr);

  // A context of the right size that was never entered.
  rive_ffi_call_ctx ctx = RIVE_FFI_CALL_CTX_INIT;
  CHECK(ctx.structSize == sizeof(rive_ffi_call_ctx));
  CHECK(rive_ffi_enter_lane_or_vm(nullptr, 1, &ctx, "fn") == 0);
  CHECK(rive_ffi_enter_worker_async(nullptr, 1, &ctx, "fn") == 0);
  CHECK(rive_ffi_call_vm_id(&ctx) == nullptr);
  CHECK(rive_ffi_call_vm_id(nullptr) == nullptr);
  CHECK(rive_ffi_call_grant_config(nullptr, &config) == 0);
  rive_ffi_trap(&ctx, "fn", "ignored");
  rive_ffi_leave_vm(&ctx, "fn");
  rive_ffi_leave_lane_or_vm(&ctx, "fn");

  int object = 0;
  CHECK(rive_ffi_mint_resource(&ctx, &object, 1, 0, "fn") == 0);
  CHECK(rive_ffi_resolve_resource(&ctx, 1, 1, 0, "fn") == nullptr);
  const void* data = &object;
  uint32_t len = 9;
  int isNull = 7;
  CHECK(
      rive_ffi_read_managed_bytes(
          &ctx,
          16,
          1,
          1,
          0,
          &data,
          &len,
          &isNull,
          "fn") == 0);
  CHECK(data == nullptr);
  CHECK(len == 0);
  CHECK(
      rive_ffi_write_result_bytes(&ctx, 0, 0, &object, 4, "fn") ==
      RIVE_FFI_NULL_SIZE);

  // Async starts need an entered VM call; a worker post needs an entered
  // worker call, and frees its payload when refused.
  rive_ffi_completion completion = 123;
  CHECK(rive_ffi_async_start(&ctx, 0, 0, &completion, "fn") == 0);
  CHECK(completion == 0);
  int freed = 0;
  CHECK(
      rive_ffi_worker_post_async(
          &ctx,
          [](rive_ffi_call_ctx*, void*, rive_ffi_completion) {},
          &freed,
          &dummyDestroy,
          "fn") == 0);
  CHECK(freed == 1);
}

TEST_CASE(
    "FFI take(0) keeps a result a short buffer cannot hold",
    "[wasm][ffi][ffi_abi]")
{
  std::unordered_map<uint32_t, std::vector<uint8_t>> held;
  held[3] = {1, 2, 3, 4, 5, 6};
  uint8_t out[8] = {};
  // Too small: nothing copied, the payload stays for a retry.
  CHECK(ffiTakeHeldBytes(held, 3, out, 4) == 6);
  CHECK(out[0] == 0);
  CHECK(held.count(3) == 1);
  // Fits: copied and dropped.
  CHECK(ffiTakeHeldBytes(held, 3, out, 8) == 6);
  CHECK(out[5] == 6);
  CHECK(held.count(3) == 0);
  CHECK(ffiTakeHeldBytes(held, 3, out, 8) == 0);
  // The thread slot reads nothing for an owner that did not stash it, and
  // owners are ids that never repeat, unlike addresses.
  uint64_t owner = nextWasmFfiOwnerId();
  CHECK(nextWasmFfiOwnerId() != owner);
  CHECK(ffiTakeThreadResult(owner, out, 8) == 0);
  CHECK(ffiTakeThreadResult(0, out, 8) == 0);
}

#endif // WITH_RIVE_SCRIPTING_WASM
