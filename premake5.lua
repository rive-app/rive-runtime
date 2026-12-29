dofile('rive_build_config.lua')

filter({ 'options:with_rive_tools' })
do
    defines({ 'WITH_RIVE_TOOLS' })
end
filter({ 'options:with_rive_canvas' })
do
    defines({ 'RIVE_CANVAS' })
end
-- One word list per language for scripts written without spaces, see
-- dev/unicode/generate_line_break_dictionaries.py.
for _, language in ipairs({ 'thai', 'lao', 'khmer', 'burmese' }) do
    filter({ 'options:with_rive_text_dict_' .. language })
    do
        defines({ 'WITH_RIVE_TEXT_DICT_' .. language:upper() })
    end
end
filter({ 'options:with_rive_text_dict_compressed' })
do
    defines({ 'WITH_RIVE_TEXT_DICT_COMPRESSED' })
end
filter({})
-- WAMR has no emscripten platform layer. On the web script modules run on
-- the browser's own wasm engine, so the backend stays on and only WAMR is out.
local wamrBuildable = _OPTIONS['arch'] ~= 'wasm' and _OPTIONS['arch'] ~= 'js'
-- Consoles build from a Windows host, where os.target() says windows. The
-- Xbox and PlayStation packages set _console_only_ore_vk, Nintendo's
-- _nx_platform.
local consoleTarget = _OPTIONS['_nx_platform'] ~= nil
    or _OPTIONS['_console_only_ore_vk'] ~= nil
-- Global so premake5_wamr.lua and test harnesses agree. Only tool builds
-- compile unchecked modules for themselves; anything else only interprets or
-- ships its compiled modules, so it opts in, as rive-cli's player does for
-- --hardware-bounds.
wasmHwBounds = wamrBuildable
    and _OPTIONS['with_rive_scripting'] ~= nil
    and (_OPTIONS['scripting_vm'] == 'wasm' or _OPTIONS['scripting_vm'] == 'both')
    and not _OPTIONS['wasm_sw_bounds']
    and (
        _OPTIONS['wasm_hw_bounds'] ~= nil
        or (
                rive_target_os == 'macosx'
                or rive_target_os == 'linux'
                or rive_target_os == 'windows'
            )
            and _OPTIONS['with_rive_tools'] ~= nil
            and not consoleTarget
            and _OPTIONS['arch'] ~= 'x86'
            and _OPTIONS['arch'] ~= 'arm'
    )
if wasmHwBounds then
    defines({ 'RIVE_WASM_HW_BOUNDS' })
end
filter({ 'options:with_rive_test_signature' })
do
    -- Swaps `g_scriptVerificationPublicKey` for the public key that
    -- corresponds to `SampleSigningContext._samplePrivateKey` in Dart,
    -- so .riv files signed locally via the sample keypair verify.
    -- NEVER enable on shipping builds — it accepts .rivs any attacker
    -- could produce.
    defines({ 'WITH_RIVE_TEST_SIGNATURE' })
end
filter({ 'options:track_rive_shader_id' })
do
    -- Stores ShaderAsset::assetId() on each ore::ShaderModule.
    defines({ 'TRACK_RIVE_SHADER_ID' })
end
-- Script networking (fetch). Hosts still choose the transport at runtime;
-- without one every request is denied.
filter({ 'options:with_rive_scriptnet' })
do
    defines({ 'WITH_RIVE_SCRIPTNET' })
end
-- Links a script module with the libraries its file references. Without it
-- such a module is refused.
filter({ 'options:with_rive_script_libraries' })
do
    defines({ 'WITH_RIVE_SCRIPT_LIBRARIES' })
end
-- Rooms over UDP on native (src/scriptnet/datagram_netcode.cpp). A host that
-- asks for it links rive_netcode.
if _OPTIONS['with_rive_netcode'] then
    rive_netcode_dir = dofile(path.getabsolute('dependencies/netcode_source.lua'))
end
filter({ 'options:with_rive_scriptnet', 'options:with_rive_netcode' })
do
    defines({ 'WITH_RIVE_NETCODE' })
    includedirs({ rive_netcode_dir })
end
-- Script datagrams beside a Cloud socket (src/scriptnet/datagram.cpp and the
-- rive_datagram_v1 natives), only in builds that can carry a transport:
-- netcode on native, or with_rive_datagram for a host that sets its own
-- opener (runtime_wasm's script networking build, for WebRTC). Elsewhere the
-- natives answer that there is no transport, and rooms stay on their socket.
filter({
    'options:with_rive_scriptnet',
    'options:with_rive_netcode or options:with_rive_datagram',
})
do
    defines({ 'WITH_RIVE_DATAGRAM' })
end
-- A decoded file in a child process of the host's own binary. Off unless
-- asked for: a host has to start as that child too (see process_scene.hpp).
filter({ 'options:with_rive_process_isolation' })
do
    defines({ 'WITH_RIVE_PROCESS_ISOLATION' })
end
filter({ 'options:with_rive_editor' })
do
    defines({ 'WITH_RIVE_EDITOR' })
    -- Generated runtime bases include their editor extension `.inl` from the
    -- kernel tree, so every project that sees a generated header needs the
    -- kernel include root, not just the `rive` library.
    includedirs({ path.getabsolute('../editor_kernel/include') })
end
filter({})

dependencies = path.getabsolute('dependencies/')
dofile(path.join(dependencies, 'premake5_harfbuzz.lua'))
dofile(path.join(dependencies, 'premake5_sheenbidi.lua'))
dofile(path.join(dependencies, 'premake5_miniaudio.lua'))
if _OPTIONS['with_rive_opus'] then
    dofile(path.join(dependencies, 'premake5_opus.lua'))
end
dofile(path.join(dependencies, 'premake5_yoga.lua'))

if _OPTIONS['with_optick'] then
    dofile(path.join(dependencies, 'premake5_optick.lua'))
end

if _OPTIONS['with_rive_netcode'] then
    dofile(path.join(dependencies, 'premake5_netcode.lua'))
end

if _OPTIONS['with_microprofile'] then
    dofile(path.join(dependencies, 'premake5_microprofile.lua'))
end

-- Linux has no HTTP stack of its own, so a host that links our curl
-- (rive_curl_links()) can ask for script requests to go through it. Other
-- Linux hosts get no transport.
local scriptnetCurl = _OPTIONS['with_rive_scriptnet_curl'] ~= nil
    and _OPTIONS['with_rive_scriptnet'] ~= nil
    and rive_target_os == 'linux'
if scriptnetCurl then
    dofile(path.getabsolute('../rive_net/premake5_curl.lua'))
end

if _OPTIONS['with_rive_scripting'] then
    local scripting = require(path.join(path.getabsolute('scripting/'), 'premake5'))
    luau = scripting.luau
    libhydrogen = scripting.libhydrogen
    if (_OPTIONS['scripting_vm'] == 'wasm' or _OPTIONS['scripting_vm'] == 'both')
        and wamrBuildable
    then
        local wamrLib =
            require(path.join(path.getabsolute('scripting/'), 'premake5_wamr'))
        wamr = wamrLib.wamr
        wamrConfigDefines = wamrLib.configDefines
        wamrInternalIncludes = wamrLib.internalIncludes
    end
else
    project('luau_vm')
    do
        kind('StaticLib')
        files({ 'dummy.cpp' })
    end
    luau = ''
    libhydrogen = ''
end

-- Keep the host and engine archives on the same compiler settings.
local function runtimeArchive(name, sources)
    project(name)
    kind('StaticLib')
    includedirs({
        'include',
        harfbuzz .. '/src',
        sheenbidi .. '/Headers',
        miniaudio,
        yoga,
    })

    -- ORE headers conditionally include <vulkan/vulkan.h> when
    -- ORE_BACKEND_VK is defined; the rive base library transitively pulls
    -- those headers in, so the Vulkan SDK paths need to be visible here too.
    if _OPTIONS['with_vulkan'] and _OPTIONS['with_rive_canvas'] then
        local dependency = require('dependency')
        local vh = dependency.github('KhronosGroup/Vulkan-Headers',
                                     'vulkan-sdk-1.4.321')
        local vma = dependency.github(
            'GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator',
            'v3.3.0')
        externalincludedirs({ vh .. '/include', vma .. '/include' })
    end

    if _OPTIONS['with_microprofile'] then
      includedirs({microprofile})
    end

    filter('action:xcode4')
    do
        -- xcode doesnt like angle brackets except for -isystem
        -- should use externalincludedirs but GitHub runners dont have latest premake5 binaries
        buildoptions({ '-isystem' .. yoga })
    end
    filter({})

    defines({ 'YOGA_EXPORT=', '_RIVE_INTERNAL_' })

    files(sources)

    filter({'toolset:msc' })
    do
        -- add a debug visualizer for various runtime types for MSVC debugging.
        -- (the visualization only works with MSVC-compiled projects, Clang-
        -- built projects don't work)
        files({ 'runtime.natvis' })
    end

    -- TODO: remove once simple_array.hpp migrates off std::is_pod.
    -- Console toolchains OOM on the ~18k deprecation warnings otherwise.
    filter({ 'options:_console_only_ore_vk' })
    do
        buildoptions({ '-Wno-deprecated-declarations' })
    end

    filter('options:not for_unreal')
    do
        fatalwarnings({ 'All' })
    end

    filter({'options:for_unreal'})
    do
        defines({ '_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR' })
    end

    filter({ 'options:with_rive_text', 'options:not no-harfbuzz-renames' })
    do
        includedirs({
            dependencies,
        })
        forceincludes({ 'rive_harfbuzz_renames.h' })
    end

    filter({ 'options:not no-yoga-renames' })
    do
        includedirs({
            dependencies,
        })
        forceincludes({ 'rive_yoga_renames.h' })
    end

    filter({})
    if _OPTIONS['with_rive_opus'] then
        includedirs({ dependencies, opus .. '/include' })
    end

    filter({ 'system:macosx', 'options:variant=runtime' })
    do
        buildoptions({
            '-Wimplicit-float-conversion -fembed-bitcode -arch arm64 -arch x86_64 -isysroot '
                .. (os.getenv('MACOS_SYSROOT') or ''),
        })
    end

    filter('system:windows')
    do
        architecture('x64')
        defines({ '_USE_MATH_DEFINES' })
    end

    filter({})

    if _OPTIONS['with_optick'] then
        includedirs({ optick .. '/src' })
    end



    filter('system:macosx or system:ios')
    if name == 'rive' then
        files({
            'src/text/font_hb_apple.mm',
            -- Gated inside on WITH_RIVE_SCRIPTNET.
            'src/scriptnet/net_provider_apple.mm',
            'src/scriptnet/socket_apple.mm',
        })
    end
    filter({})
    if scriptnetCurl then
        includedirs({ curl .. '/include' })
        defines({ 'WITH_RIVE_SCRIPTNET_CURL' })
    end

    if TESTING == true then
        filter({ 'toolset:not msc' })
        do
            buildoptions({ '-Wshorten-64-to-32' })
        end
        -- Threads race on the coverage counters.
        filter({ 'toolset:not msc', 'options:not with-tsan' })
        do
            buildoptions({ '-fprofile-instr-generate', '-fcoverage-mapping' })
        end
    end
    filter({ 'options:with_rive_scripting', 'options:not no-rive-decoders' })
    do
        defines({ 'RIVE_DECODERS' })
        includedirs({ 'decoders/include' })
    end
    filter({ 'options:with_rive_scripting' })
    do
        includedirs({
            libhydrogen,
        })
        if name == 'rive' then
            files({ libhydrogen .. '/libhydrogen.c' })
        end
    end
    if _OPTIONS['scripting_vm'] ~= 'wasm' then
        filter({ 'options:with_rive_scripting' })
        do
            includedirs({ luau .. '/VM/include' })
        end
    end
    if wamr then
        filter({ 'options:with_rive_scripting' })
        do
            includedirs({ wamr .. '/core/iwasm/include' })
            defines(wamrConfigDefines)
            -- Tools builds may read wamr internals, whose layouts hinge on
            -- the config defines above.
            filter({
                'options:with_rive_scripting',
                'options:with_rive_tools',
            })
            includedirs(wamrInternalIncludes)
            -- So may a build that takes prelinked modules, to validate them.
            if table.contains(wamrConfigDefines, 'WASM_ENABLE_PRELINKED_AOT=1') then
                filter({ 'options:with_rive_scripting' })
                includedirs(wamrInternalIncludes)
            end
            filter({ 'options:with_rive_scripting', 'system:macosx' })
            defines({ 'BH_PLATFORM_DARWIN' })
            filter({ 'options:with_rive_scripting', 'system:linux' })
            defines({ 'BH_PLATFORM_LINUX' })
            filter({ 'options:with_rive_scripting', 'system:windows' })
            defines({ 'BH_PLATFORM_WINDOWS', 'HAVE_STRUCT_TIMESPEC' })
            filter({ 'options:with_rive_scripting' })
        end
        filter({})
    end
    filter({ 'options:with_rive_canvas' })
    do
        -- lua_gpu.cpp and lua_scripted_context.cpp include renderer (C++17) headers.
        includedirs({ 'renderer/include' })
    end
    filter({ 'options:with_rive_canvas', 'options:not cpp20' })
    do
        -- We need to also set the dialect to C++17 when building with Rive
        -- canvas, unless we're also setting it to C++20 (in which case we
        -- want to keep that preference)
        cppdialect('C++17')
    end
    -- On Apple, ore_context.hpp imports Metal.h (ORE_BACKEND_METAL is globally
    -- defined), which requires ObjC++ compilation. Swap .cpp files for .mm
    -- wrappers so they are compiled as ObjC++.
    -- Also undefine the GL globals that bleed in from pls_renderer.lua —
    -- the runtime rive project only uses Metal on macOS/iOS.
    filter({ 'system:macosx or system:ios', 'options:with_rive_canvas' })
    if name ~= 'rive_animascript' then
        -- Swap .cpp for .mm wrappers: ore_context.hpp imports <Metal/Metal.h>
        -- (via ORE_BACKEND_METAL) which is only valid in ObjC++ files.
        removefiles({ 'src/lua/lua_scripted_context.cpp' })
        removefiles({ 'src/lua/renderer/lua_gpu.cpp' })
        files({ 'src/lua/lua_scripted_context_apple.mm' })
        files({ 'src/lua/renderer/lua_gpu_apple.mm' })
    end
    filter({ 'options:with_rive_scripting', 'options:not with_rive_tools' })
    do
        -- =1 required; an empty define evaluates to 0 on strict preprocessors.
        defines({ 'HYDRO_SIGN_VERIFY_ONLY=1' })
    end
    if _OPTIONS['scripting_vm'] == 'wasm' then
        filter({})
        removefiles({ 'src/lua/**' })
    end
    filter({ 'system:emscripten' })
    do
        removefiles({
            'src/wasm/module_tier_ladder.cpp',
            'src/wasm/prelinked_aot.cpp',
        })
    end
    filter({})
    filter({
        'options:with_rive_scripting',
        'options:config=release',
        'system:android',
        'options:arch=arm',
        'files:**/libhydrogen.c'
    })
    do
        -- Android ARMv7 devices running API < 29 cannot load ELF TLS relocations
        -- (e.g. R_ARM_TLS_*). In release builds with scripting, libhydrogen.c can
        -- introduce these TLS relocations (through `__thread` for RNG) when LTO
        -- is enabled, which then fails to link at runtime (`unknown reloc type 17`).

        -- We want to keep global LTO for performance, but compile only this
        -- translation unit without LTO, forcing emulated TLS so that the final
        -- ARMv7 librive-android.so does not include unsupported ELF TLS relocations.
        buildoptions({'-fno-lto', '-femulated-tls'})
    end
    filter({})
end

local splitEngines = _OPTIONS['external_script_providers']
if splitEngines and _OPTIONS['with_rive_scripting'] then
    if _OPTIONS['scripting_vm'] ~= 'wasm' then
        runtimeArchive('rive_luau', { 'src/lua/**.cpp' })
    end
    if _OPTIONS['scripting_vm'] == 'both' or _OPTIONS['scripting_vm'] == 'wasm' then
        runtimeArchive('rive_animascript', { 'src/wasm/**.cpp' })
        removefiles({ 'src/wasm/wasm_ffi_common.cpp', 'src/wasm/wasm_link.cpp' })
    end
end
runtimeArchive('rive', { 'src/**.cpp', 'include/**.h', 'include/**.hpp' })
if splitEngines then
    defines({ 'RIVE_EXTERNAL_SCRIPT_PROVIDERS' })
    removefiles({ 'src/scripted/linked_engines.cpp', 'src/lua/**', 'src/wasm/**' })
    -- Hosts explain a failed registration without an engine.
    files({ 'src/wasm/wasm_ffi_common.cpp' })
    -- Script module assets link libraries whichever engine runs them.
    files({ 'src/wasm/wasm_link.cpp' })
end

newoption({
    trigger = 'external_script_providers',
    description = 'The host supplies a provider for each enabled scripting engine.',
})

newoption({
    trigger = 'with_rive_tools',
    description = 'Enables tools usually not necessary for runtime.',
})

-- Internal capability flag opted into by platform packages.
newoption({
    trigger = '_nx_platform',
    description = 'internal: Nintendo build (set by platform packages)',
})

newoption({
    trigger = 'wasm_hw_bounds',
    description = 'WAMR hardware bounds checks for compiled AnimaScript '
        .. 'modules where they are not the default (the default for tool '
        .. 'builds on 64-bit macOS, Linux and Windows). 64-bit '
        .. 'only: reserves 4GB and a 64KB guard of address space per compiled '
        .. 'module memory and installs a SIGSEGV/SIGBUS handler, or a '
        .. 'vectored exception handler on Windows.',
})

newoption({
    trigger = 'wasm_sw_bounds',
    description = 'WAMR software bounds checks everywhere: compiled modules '
        .. 'compare every load and store against the memory size instead '
        .. 'of relying on guard pages.',
})

newoption({
    trigger = 'with_rive_test_signature',
    description = 'Test-only: accept .riv files signed by the Dart '
        .. 'SampleSigningContext keypair. Do not enable on shipping builds.',
})

newoption({
    trigger = 'with_rive_text_dict_thai',
    description = 'Compiles in the Thai word list (~150 KB) so Thai wraps between words.',
})

newoption({
    trigger = 'with_rive_text_dict_lao',
    description = 'Compiles in the Lao word list (~190 KB) so Lao wraps between words.',
})

newoption({
    trigger = 'with_rive_text_dict_khmer',
    description = 'Compiles in the Khmer word list (~510 KB) so Khmer wraps between words.',
})

newoption({
    trigger = 'with_rive_text_dict_burmese',
    description = 'Compiles in the Burmese word list (~300 KB) so Burmese wraps between words.',
})

newoption({
    trigger = 'with_rive_text_dict_compressed',
    description = 'Stores the line break dictionaries as deflated word lists (about 40% '
        .. 'of their size) and builds each one in memory the first time its script is laid out.',
})

newoption({
    trigger = 'with_rive_canvas',
    description = 'Compiles in RenderCanvas and Ore GPU abstraction layer.',
})

newoption({
    trigger = 'with_rive_scriptnet',
    description = 'Compiles in script networking (fetch). Requires scripting.',
})

newoption({
    trigger = 'with_rive_script_libraries',
    description = 'Compiles in the linker for script libraries a file '
        .. 'references. Requires scripting_vm=wasm or both.',
})

newoption({
    trigger = 'with_rive_datagram',
    description = 'Compiles in script datagrams without a transport, for a '
        .. 'host that sets its own opener (WebRTC on the web). Requires '
        .. 'scriptnet; with_rive_netcode turns it on.',
})

newoption({
    trigger = 'with_rive_netcode',
    description = 'Compiles in netcode, for rooms over UDP on native. '
        .. 'Requires scriptnet; the host links rive_netcode.',
})

newoption({
    trigger = 'with_rive_process_isolation',
    description = 'Compiles in running a file a script decodes in a child '
        .. 'process (macOS and desktop Linux). The host must call '
        .. 'runSceneChild when it is started as one.',
})

newoption({
    trigger = 'with_rive_scriptnet_curl',
    description = 'Sends script requests over our curl on Linux, for a host '
        .. 'in the monorepo that links rive_curl_links().',
})

newoption({
    trigger = 'with_rive_editor',
    description = 'Enables editor-mode hooks (onPropertyChanging, applyChange, arena). '
        .. 'Defined only by editor_native — never by runtime SDK consumers.',
})

newoption({
    trigger = 'with_rive_docs',
    description = 'Indicates building for use with the docs generator.',
})

newoption({
    trigger = 'track_rive_shader_id',
    description = 'Stores ShaderAsset::assetId() on each ore::ShaderModule.',
})
