# Optional scripting engines

**Decision requested** — Should the shared runtime let a host supply Luau and AnimaScript independently? I propose keeping static linking as the default and letting Android opt into lazy loading. Existing hosts would need no registration code.

## Why now

[Android PR #17000](https://github.com/rive-app/rive/pull/17000) enables AnimaScript by linking WAMR alongside Luau in `librive-android.so` on ARM64, ARMv7 and x86-64. The shipped bytes are the same whether an app runs both engines, one or neither. 32-bit x86 stays Luau-only.

| CI size change | ARM64 | ARMv7 |
| --- | ---: | ---: |
| Stripped native library | +934.2 KB | +948.5 KB |
| Estimated per-device download | +402.3 KB | +431.2 KB |
| Per-device install | +936.0 KB | +948.0 KB |

The [app and ARM64 check](https://github.com/rive-app/rive/runs/156080533919) and [ARMv7 check](https://github.com/rive-app/rive/runs/156079911898) report deltas in Rive's contribution to the test app. The [Pixel 6 Vulkan comparison](https://github.com/rive-app/rive/runs/156086650766) found no significant first-frame change across eight timings in ten rounds. The case for this proposal is package size.

## Rollout

1. If Android needs AnimaScript immediately, ship the static build as an interim release. The [embedding fixes in #17018](https://github.com/rive-app/rive/pull/17018) apply to either packaging model.
2. Review the shared runtime interface independently. Keep the existing compile flags for hosts that want to omit an engine entirely.
3. On Android, keep `app.rive:rive-android` as the aggregate. Offer `rive-android-base` alone or with `rive-android-luau` and/or `rive-android-animascript`. Each engine brings in the matching base. Apps already using the aggregate get both engines on supported ABIs. Apps that choose a smaller set omit the unused binaries entirely.

Separate packaging provides the size savings. Lazy loading alone cannot reduce download size. Before release, compare all four configurations against the static build on the same revision, including any overhead paid by aggregate users.

## Prototype evidence

The [standalone consumer](../tests/unit_tests/engine_link_test.cpp) builds four executables from one host archive with both scripting paths enabled. The matrix passed with and without `WITH_RIVE_TOOLS`. On ARM64 macOS the linker loads every object in the host and each selected engine archive, exposing dependencies even in code the test never calls.

| Executable | Luau archives | AnimaScript archives |
| --- | --- | --- |
| `no_engines` | None | None |
| `luau_only` | `rive_luau`, `luau_vm` | None |
| `animascript_only` | None | `rive_animascript`, `wamr` |
| `both_engines` | `rive_luau`, `luau_vm` | `rive_animascript`, `wamr` |

Each executable imports ordinary, AnimaScript and Luau files through the command server. Only a linked engine can create its VM. The test checks AnimaScript generator registration, the Luau state machine's bound advance counter and cached lookups for both present and missing engines.

The dual-engine test host passed all four availability combinations using real VMs and simulated discovery. In the Luau-only case, the test first tries an AnimaScript file, then advances a Luau state machine and checks its bound value. Ordinary file import and polling request neither engine. A separate AnimaScript test verifies sound playback and cleanup with and without Luau available.

An earlier ARM64 Android prototype packaged separate libraries and exercised a Compose consumer. The next integration step is to replace its Android-specific forwarding code with these runtime interfaces and verify playback again.

## Where the boundary goes

[ScriptBackend](../include/rive/scripted/script_backend.hpp) already lets a scripted object talk to its VM. The gaps are calls made before a VM exists and work that belongs to the whole engine. For example, the work pool polls outstanding jobs without a file, renderer or factory. Putting discovery on a render factory would leave that path without an owner.

| Operation | Owner |
| --- | --- |
| Choose the engine for an asset, honor signing and startup policy | File import |
| Locate a binary and keep it loaded | Host |
| Cache each lookup and expose the active engine to polling | [EngineProvider](../include/rive/scripted/engine_provider.hpp) |
| Create a VM | [LuauRuntime](../include/rive/lua/luau_runtime.hpp) or [WasmRuntime](../include/rive/wasm/wasm_runtime.hpp) |
| Register scripts, run code and report pending work | The live VM |
| Order AnimaScript job delivery and socket wake-ups | [WasmRuntime::poll](../src/wasm/wasm_runtime.cpp) |

The default [bindings](../src/scripted/linked_engines.cpp) return statically linked engines. A build using `--external_script_providers` supplies those functions itself. Premake moves enabled engine sources out of `rive` and into `rive_luau` and `rive_animascript`. Each host chooses which archives and corresponding VM libraries to link. The linker checks that the host provides a binding for each enabled engine. There is no mutable registration list or initialization order between engines.

### Native engine dependencies

- The host owns `WasmScriptingVM::startsModules()` and `joinFrameReport()` in [module_policy.cpp](../src/scripted/module_policy.cpp). These calls need no engine code. Only linked builds compile [linked_engines.cpp](../src/scripted/linked_engines.cpp) and call the linked poll function directly.
- Tools builds sweep unclaimed Luau properties when a file replaces or clears its VM. The call dispatches through the existing scripting context, including when the editor supplied the VM directly. It cannot load an engine. Properties tagged by an editor host survive until that host releases them or the context is destroyed.
- The external native host still needs engine headers at compile time. A tool that calls concrete VM APIs itself must link the corresponding engine. In particular, the editor and player may depend directly on engine code outside the runtime archive.
- Emscripten creates and starts `BrowserScriptingVM` directly. The native archive split does not cover that path.

### Recurring calls

Premake sets `RIVE_EXTERNAL_SCRIPT_PROVIDERS` only on the host archive in a split build. The private [dispatch helpers](../src/scripted/engine_dispatch.hpp) select direct, qualified calls for pending work and frame boundaries in a linked build. The linked work pool calls the engine's poll function directly. These operations were nonvirtual before the split. Linked hosts keep that behavior, including for directly supplied VMs. Startup, registration and teardown can still use virtual calls.

An external host must be able to link without either implementation. It polls only an active provider and uses virtual calls on live VMs. Pending work checks can still visit multiple VMs per advance, and collection visits each retained file's AnimaScript VMs. This choice leaves the public VM declarations identical across builds.

### Offline AOT

The provider creates the existing AnimaScript VM. The VM selects the artifact and execution tier. The native test below exercises the file-based AOT loader. Android's ABI-specific `.aot.so` discovery needs separate integration coverage. On-device compilation is outside this prototype.

## Example on Android

The following is the proposed host code. Only the platform loader knows about shared library names, `dlopen` and `dlsym`.

```cpp
EngineProvider<WasmRuntime>& rive::wasmProvider()
{
  static EngineProvider<WasmRuntime> provider(loadAnimaScript);
  return provider;
}
```

An ordinary file and subsequent polls leave both engines unloaded. Importing an AnimaScript asset calls `resolve()` on its provider. Concurrent imports share the first result, including absence. An absent engine leaves the script inert. A subsequent Luau file still runs.

This distinction matters for `File::registerScripts()`. A host can explicitly call `startModules(false)` to suppress both engines on its thread. The Android prototype forwarded the corresponding query to the optional AnimaScript library and returned false when it was absent. That would now skip Luau registration too. The proposed implementation keeps the flag in the shared runtime, where reading it cannot trigger a load.

A nonzero `FileImportOptions::ffiGrants` explicitly requests AnimaScript because the VM owns the grant registry. The file retains the grant set through the provider and releases it after VM destruction. The default zero ID never triggers discovery. A split host registers extensions and creates grant sets on the engine that `wasmProvider().resolve()` returns, before the first VM starts.

With external providers, polling uses `active()` and skips an engine until the loader publishes it. Direct native calls to `WasmScriptingVM::make()` resolve the provider before module startup because a VM can queue work even before `File::adoptWasmScriptingVM()`. If discovery fails, creation returns null with an error. A custom Luau context factory explicitly requests Luau. With lazy providers and no custom context, the command server defers VM creation until import finds Luau bytecode. Static hosts retain eager creation.

The previous Android prototype forwarded individual VM methods through a hand-written table. Moving the existing instance calls to virtual dispatch and grouping engine-wide work behind `poll()` means a new socket operation can stay wholly within the engine. A new operation that the host must initiate still requires a runtime interface change.

## Concurrency and shutdown

- **First use.** One `std::once_flag` per provider serializes its loader. A release store publishes the initialized interface to acquire readers. A poll during discovery can skip the engine until the next poll. Returning null completes discovery and caches absence.
- **Reentrancy.** Discovery is a leaf operation. While the host thread runs a loader, a nested lookup of either engine sees only an already published implementation. A nested miss leaves discovery available to a subsequent import. The nested import itself is not replayed. This prevents recursive waits on the same provider and cycles between engine loaders. Keep discovery in the host and do not synchronously wait on another thread that can request an engine. VM creation and script execution happen after discovery returns.
- **Workers.** Providers share engine interfaces across threads. Each VM, its callbacks and its work pool still belong on their owning thread. Hosts running scripts on multiple threads should call `rive_useThreadWorkPool()` on each worker before importing or polling, as the player does for its scene thread. A shared poll can otherwise deliver another worker's callbacks.
- **Teardown.** Stop accepting imports, release files and VMs on their owning worker, then join it. The linked engine interfaces have trivial destructors so late file cleanup can release grants without calling a destroyed singleton. This does not extend the lifetime of arbitrary VM resources. Keep dynamically loaded modules mapped for the lifetime of the process, including during worker and thread-local teardown. There is no reset or unload operation.

## Constraints to review

- **Lifetime.** Each provider is fixed for the lifetime of the loaded runtime. An engine must stay mapped while its objects, jobs or destructors can run. A failed load is cached. Installing an engine after the first failed lookup would require a process restart. Android should distinguish a deliberately omitted feature from a broken installation in its diagnostics.
- **Compatibility.** The C++ virtual interfaces require matched binaries. The Android build still needs exact version alignment, compatible compiler flags, shared C++ runtime and checks on symbols imported by each engine. This proposal does not provide an independently versioned plugin ABI.
- **Cost.** On ARM64 macOS the virtual methods grow `ScriptedContext` from 184 to 192 bytes. The pinned Luau version rounds both payloads up to 192 bytes, giving the same 208-byte allocation including the header. Recheck the allocation on other ABIs. Host accessors keep thread-local frame and script-read state in one binary.
- **Scope.** Loading real Android libraries, checking other build configurations and measuring cross-library performance remain follow-up work. The first target for separate binaries is the shipping Android runtime without `WITH_RIVE_TOOLS`.

## Reproduce the prototype

From `packages/runtime/tests/unit_tests` on macOS, build and run the four standalone consumers. Each executable has its own linker map in `out/engine_link`. To build only one configuration, pass just its target after `--`.

```sh
RIVE_OUT=out/engine_link RIVE_PREMAKE_ARGS="--with_rive_text --with_rive_layout" \
  ../../build/build_rive.sh debug --file=premake5_engine_link.lua \
  --with_rive_scripting --scripting_vm=both --no-rive-decoders \
  --external_script_providers -- no_engines luau_only animascript_only both_engines
for target in no_engines luau_only animascript_only both_engines; do
  out/engine_link/"$target" || exit 1
  out/engine_link/"$target" grants || exit 1
done
```

To run the same matrix with tools, add `--with_rive_tools` before `--` and use `out/engine_link_tools` for both the build and the loop. Separate output directories keep the two sets of class declarations and archives together.

The external test host defaults to both engines for the general suite. The cold-start test is opt-in because earlier imports would have resolved the providers. Run it in a fresh process for each selection. The test uses real files and engines. It checks lazy loading, host suppression, missing-engine caching, VM creation and Luau state changes.

```sh
RIVE_OUT=out/engines ../../build/build_rive.sh debug --with_rive_tools \
  --with_rive_audio=external --with_rive_scripting --no_ffp_contract \
  --scripting_vm=both --external_script_providers
out/engines/unit_tests || exit 1
for engines in none luau wasm both; do
  RIVE_TEST_ENGINES="$engines" out/engines/unit_tests '[optional-engines]' || exit 1
  RIVE_TEST_ENGINES="$engines" out/engines/unit_tests '[direct-wasm]' || exit 1
done
```

### Verify offline AOT through the provider

Use a host-native `wamrc` built from the same patched WAMR sources. Run in fresh processes so a resident VM or module cannot satisfy the next check. The first run dumps the fixture's WASM. The second run requires optimized AOT and fails on interpreter fallback. Both runs require successful script execution through the module's generator registration.

```sh
cache=$(mktemp -d)
RIVE_TEST_ENGINES=wasm RIVE_TEST_WASM_TIER=interp RIVE_WASM_AOT_CACHE="$cache" \
  out/engines/unit_tests '[optional-engines]'
for module in "$cache"/*.wasm; do
  wamrc --bounds-checks=1 --opt-level=3 -o "${module%.wasm}.aot" "$module" || exit 1
done
for engines in wasm both; do
  RIVE_TEST_ENGINES="$engines" RIVE_TEST_WASM_TIER=aot RIVE_WASM_AOT_CACHE="$cache" \
    out/engines/unit_tests '[optional-engines]' || exit 1
done
```
