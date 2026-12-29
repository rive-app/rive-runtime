#if defined(WITH_RIVE_SCRIPTING_WASM) && !defined(__EMSCRIPTEN__)

#include "catch.hpp"
#include "rive/async/work_pool.hpp"
#include "rive/wasm/runtime_extension.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"
#include "utils/no_op_factory.hpp"

// Compile and link the two standard runtime extensions into unit_tests without
// coupling librive itself to concrete extensions.
#include "../../../../runtime_extensions/filesystem/native/rive_filesystem_extension.cpp"
#include "../../../../runtime_extensions/battery/native/rive_battery_extension.cpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace rive;

namespace
{

// Register both standard runtime extensions via the one-line C++ API before
// WAMR lazily initializes.
const bool kFilesystemRegistered = rive::registerRuntimeExtension(
                                       rive_filesystem::runtimeExtension())
                                       .ok();
const bool kBatteryRegistered = rive::registerRuntimeExtension(
                                    rive_battery::runtimeExtension())
                                    .ok();

struct HostExtVmAccess : public WasmScriptingVM
{
  using WasmScriptingVM::callF64;
};

WasmScriptingVM::CallOutcome callExport(
    WasmScriptingVM* vm,
    const char* name,
    const double* args = nullptr,
    uint32_t argc = 0,
    double* result = nullptr)
{
  double unused = 0;
  return static_cast<HostExtVmAccess*>(vm)
      ->callF64(name, args, argc, result != nullptr ? result : &unused);
}

std::vector<uint8_t> readWasmFile(const char* path)
{
  std::ifstream in(path, std::ios::binary);
  if (!in)
  {
    return {};
  }
  return std::vector<uint8_t>(
      std::istreambuf_iterator<char>(in),
      std::istreambuf_iterator<char>());
}

std::filesystem::path makeTempDir(const char* suffix)
{
  std::error_code ec;
  auto base = std::filesystem::temp_directory_path(ec);
  auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  auto dir = base / (std::string("rive_host_ext_") + suffix + "_" +
                     std::to_string(stamp));
  std::filesystem::create_directories(dir, ec);
  return dir;
}

void mockBatteryProvider(void* userData, rive_battery_snapshot* out)
{
  *out = *static_cast<const rive_battery_snapshot*>(userData);
}

} // namespace

TEST_CASE(
    "Runtime extension: rive.filesystem",
    "[wasm][ffi][runtime-extensions]")
{
  REQUIRE(kFilesystemRegistered);

  auto tempRoot = makeTempDir("fs");
  rive_filesystem::setRootDirectory(tempRoot.string());

  auto wasm = readWasmFile(
      "../../../runtime_extensions/filesystem/test/test_script.wasm");
  REQUIRE(!wasm.empty());

  auto grantSet = rive::grantRuntimeExtensions({"rive.filesystem"});
  REQUIRE(grantSet != 0);

  NoOpFactory factory;

  // 1. Granted VM: sync + async disk I/O
  {
    std::string errMsg;
    auto vm = WasmScriptingVM::make(
        Span<const uint8_t>(wasm.data(), wasm.size()),
        &factory,
        errMsg,
        {},
        grantSet);
    REQUIRE(vm != nullptr);
    CHECK(errMsg.empty());

    double res = -1;
    REQUIRE(
        callExport(vm.get(), "checkHas", nullptr, 0, &res) ==
        WasmScriptingVM::CallOutcome::ok);
    CHECK(res == 0.0);

    REQUIRE(
        callExport(vm.get(), "runSyncTests", nullptr, 0, &res) ==
        WasmScriptingVM::CallOutcome::ok);
    CHECK(res == 0.0);

    // Check real file persisted on disk inside the sandbox mount.
    CHECK(std::filesystem::is_regular_file(
        tempRoot / "app" / "docs" / "hello.txt"));
    CHECK(!std::filesystem::exists(tempRoot / "app" / "nested" / "empty.txt"));
  }

  // 2. Fresh VM reads file persisted to disk by VM 1
  {
    std::string errMsg;
    auto vm2 = WasmScriptingVM::make(
        Span<const uint8_t>(wasm.data(), wasm.size()),
        &factory,
        errMsg,
        {},
        grantSet);
    REQUIRE(vm2 != nullptr);

    double res = -1;
    REQUIRE(
        callExport(vm2.get(), "verifyPersistedHello", nullptr, 0, &res) ==
        WasmScriptingVM::CallOutcome::ok);
    CHECK(res == 0.0);
  }

  // 3. Ungranted VM cannot access `rive.filesystem`
  {
    std::string errMsg;
    auto vmDenied = WasmScriptingVM::make(
        Span<const uint8_t>(wasm.data(), wasm.size()),
        &factory,
        errMsg,
        {},
        0);
    REQUIRE(vmDenied != nullptr);

    double res = -1;
    REQUIRE(
        callExport(vmDenied.get(), "checkHas", nullptr, 0, &res) ==
        WasmScriptingVM::CallOutcome::ok);
    CHECK(res == 1.0);

    CHECK(
        callExport(vmDenied.get(), "verifyPersistedHello", nullptr, 0, &res) !=
        WasmScriptingVM::CallOutcome::ok);
  }

  rive::releaseRuntimeExtensionGrants(grantSet);
  std::error_code ec;
  std::filesystem::remove_all(tempRoot, ec);
}

namespace
{
// Runs one export of test_script.wasm in a fresh VM granted `grantSet`.
double runFilesystemScript(rive::ffi::GrantSetId grantSet, const char* fn)
{
  static const std::vector<uint8_t> wasm = readWasmFile(
      "../../../runtime_extensions/filesystem/test/test_script.wasm");
  REQUIRE(!wasm.empty());
  NoOpFactory factory;
  std::string errMsg;
  auto vm = WasmScriptingVM::make(
      Span<const uint8_t>(wasm.data(), wasm.size()),
      &factory,
      errMsg,
      {},
      grantSet);
  REQUIRE(vm != nullptr);
  double res = -1;
  REQUIRE(
      callExport(vm.get(), fn, nullptr, 0, &res) ==
      WasmScriptingVM::CallOutcome::ok);
  return res;
}
} // namespace

TEST_CASE(
    "Runtime extension: rive.filesystem sandbox",
    "[wasm][ffi][runtime-extensions]")
{
  REQUIRE(kFilesystemRegistered);
  namespace sb = rive_filesystem::sandbox;

  // Portable-name rules (Windows device names, NTFS streams, trailing dots
  // and spaces) hold on every platform.
  CHECK(!sb::isPortableSegment("CON"));
  CHECK(!sb::isPortableSegment("nul.txt"));
  CHECK(!sb::isPortableSegment("com1"));
  CHECK(!sb::isPortableSegment("LPT9.log"));
  CHECK(!sb::isPortableSegment("file.txt:stream"));
  CHECK(!sb::isPortableSegment("trailing."));
  CHECK(!sb::isPortableSegment("trailing "));
  CHECK(sb::isPortableSegment("console.txt"));
  CHECK(!sb::diskSegments("/docs/aux").has_value());
  CHECK(sb::normalizePosixPath("/docs/aux") == "/docs/aux");

  auto tempRoot = makeTempDir("fs_sandbox");
  rive_filesystem::setRootDirectory(tempRoot.string());

  // runSyncTests opens mount "app" after three invalid opens (code 23 when it
  // is refused), writes /docs/hello.txt (code 50 when that fails), and reads
  // back a 1024-byte file it wrote (52: the write failed, 53: the read
  // returned null).

  SECTION("grant config limits the mounts a file can open")
  {
    auto savesOnly = rive::grantRuntimeExtensions(
        {rive::ffi::Grant{"rive.filesystem", "mounts=saves"}});
    REQUIRE(savesOnly != 0);
    CHECK(runFilesystemScript(savesOnly, "runSyncTests") == 23.0);
    CHECK(runFilesystemScript(savesOnly, "verifyPersistedHello") == 1.0);
    CHECK(!std::filesystem::exists(tempRoot / "app"));
    rive::releaseRuntimeExtensionGrants(savesOnly);

    auto withApp = rive::grantRuntimeExtensions(
        {rive::ffi::Grant{"rive.filesystem", " mounts = saves , app ; x=1"}});
    REQUIRE(withApp != 0);
    CHECK(runFilesystemScript(withApp, "runSyncTests") == 0.0);
    CHECK(runFilesystemScript(withApp, "verifyPersistedHello") == 0.0);
    rive::releaseRuntimeExtensionGrants(withApp);

    auto none = rive::grantRuntimeExtensions(
        {rive::ffi::Grant{"rive.filesystem", "mounts="}});
    REQUIRE(none != 0);
    CHECK(runFilesystemScript(none, "verifyPersistedHello") == 1.0);
    rive::releaseRuntimeExtensionGrants(none);
  }

  SECTION("a symlink inside the mount cannot be used to escape it")
  {
    auto outside = makeTempDir("fs_outside");
    std::error_code ec;
    std::filesystem::create_directories(tempRoot / "app", ec);
    std::filesystem::create_directory_symlink(
        outside,
        tempRoot / "app" / "docs",
        ec);
    if (!ec)
    {
      auto grants = rive::grantRuntimeExtensions({"rive.filesystem"});
      CHECK(runFilesystemScript(grants, "runSyncTests") == 50.0);
      CHECK(!std::filesystem::exists(outside / "hello.txt"));
      rive::releaseRuntimeExtensionGrants(grants);
    }
    std::filesystem::remove_all(outside, ec);
  }

  SECTION("read and write caps")
  {
    auto grants = rive::grantRuntimeExtensions({"rive.filesystem"});
    // Each run starts from an empty mount.
    auto runFresh = [&]() {
      std::error_code removeEc;
      std::filesystem::remove_all(tempRoot / "app", removeEc);
      return runFilesystemScript(grants, "runSyncTests");
    };
    rive_ext_filesystem_set_read_limit(512);
    CHECK(runFresh() == 53.0);
    rive_ext_filesystem_set_read_limit(RIVE_EXT_FILESYSTEM_DEFAULT_READ_LIMIT);

    rive_filesystem::setWriteLimit(512);
    CHECK(runFresh() == 52.0);
    rive_filesystem::setWriteLimit(RIVE_EXT_FILESYSTEM_DEFAULT_WRITE_LIMIT);

    rive_filesystem::setMountQuota(64);
    CHECK(runFresh() == 52.0);
    rive_filesystem::setMountQuota(0);

    CHECK(runFresh() == 0.0);
    rive::releaseRuntimeExtensionGrants(grants);
  }

  std::error_code ec;
  std::filesystem::remove_all(tempRoot, ec);
}

TEST_CASE("Runtime extension: rive.battery", "[wasm][ffi][runtime-extensions]")
{
  REQUIRE(kBatteryRegistered);
  CHECK(std::string(rive_ext_battery_platform_name()) != "unknown");

  auto wasm = readWasmFile(
      "../../../runtime_extensions/battery/test/test_script.wasm");
  REQUIRE(!wasm.empty());

  auto grantSet = rive::grantRuntimeExtensions({"rive.battery"});
  REQUIRE(grantSet != 0);

  NoOpFactory factory;

  // 1. Live OS platform backend (macOS IOKit / Linux sysfs / Windows Win32)
  rive_battery::clearProvider();
  {
    std::string errMsg;
    auto vm = WasmScriptingVM::make(
        Span<const uint8_t>(wasm.data(), wasm.size()),
        &factory,
        errMsg,
        {},
        grantSet);
    REQUIRE(vm != nullptr);
    CHECK(errMsg.empty());

    double res = -1;
    REQUIRE(
        callExport(vm.get(), "checkHas", nullptr, 0, &res) ==
        WasmScriptingVM::CallOutcome::ok);
    CHECK(res == 0.0);

    REQUIRE(
        callExport(vm.get(), "verifyRealPlatformReading", nullptr, 0, &res) ==
        WasmScriptingVM::CallOutcome::ok);
    CHECK(res == 0.0);

    // 2. Platform-specific provider simulation: iOS/macOS Charging at 72%
    rive_battery_snapshot snap{};
    snap.available = 1;
    snap.batteryLevel = 0.72;
    snap.batteryState = static_cast<int32_t>(
        rive_battery::BatteryState::Charging);
    snap.lowPowerMode = 0;
    snap.batteryOptimizationEnabled = 0;
    rive_battery::setProvider(&mockBatteryProvider, &snap);

    double args1[5] = {1.0, 0.72, 2.0, 0.0, 0.0};
    REQUIRE(
        callExport(vm.get(), "verifySyncSnapshot", args1, 5, &res) ==
        WasmScriptingVM::CallOutcome::ok);
    CHECK(res == 0.0);

    // 3. Platform-specific provider simulation: Android Doze + Low Power at 18%
    snap.available = 1;
    snap.batteryLevel = 0.18;
    snap.batteryState = static_cast<int32_t>(
        rive_battery::BatteryState::Unplugged);
    snap.lowPowerMode = 1;
    snap.batteryOptimizationEnabled = 1;

    double args2[5] = {1.0, 0.18, 1.0, 1.0, 1.0};
    REQUIRE(
        callExport(vm.get(), "verifySyncSnapshot", args2, 5, &res) ==
        WasmScriptingVM::CallOutcome::ok);
    CHECK(res == 0.0);

    // 4. Desktop device without a battery -> unavailable (-1.0 / Unknown)
    snap.available = 0;
    snap.batteryLevel = -1.0;
    snap.batteryState = static_cast<int32_t>(
        rive_battery::BatteryState::Unknown);
    snap.lowPowerMode = 0;
    snap.batteryOptimizationEnabled = 0;

    double args3[5] = {0.0, -1.0, 0.0, 0.0, 0.0};
    REQUIRE(
        callExport(vm.get(), "verifySyncSnapshot", args3, 5, &res) ==
        WasmScriptingVM::CallOutcome::ok);
    CHECK(res == 0.0);
  }
  rive_battery::clearProvider();

  // 5. Ungranted VM cannot access `rive.battery`
  {
    std::string errMsg;
    auto vmDenied = WasmScriptingVM::make(
        Span<const uint8_t>(wasm.data(), wasm.size()),
        &factory,
        errMsg,
        {},
        0);
    REQUIRE(vmDenied != nullptr);

    double res = -1;
    REQUIRE(
        callExport(vmDenied.get(), "checkHas", nullptr, 0, &res) ==
        WasmScriptingVM::CallOutcome::ok);
    CHECK(res == 1.0);

    CHECK(
        callExport(
            vmDenied.get(),
            "verifyRealPlatformReading",
            nullptr,
            0,
            &res) != WasmScriptingVM::CallOutcome::ok);
  }

  rive::releaseRuntimeExtensionGrants(grantSet);
}

#endif // defined(WITH_RIVE_SCRIPTING_WASM) && !defined(__EMSCRIPTEN__)
