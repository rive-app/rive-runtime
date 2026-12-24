-- Standalone consumers of one host archive with both scripting paths enabled.
-- The renderer normally declares this option. These hosts use NoOpFactory.
newoption({ trigger = 'no-rive-decoders', description = 'Build without image decoders' })
dofile('../../premake5.lua')
assert(_OPTIONS['external_script_providers'], 'Use --external_script_providers')
assert(_OPTIONS['scripting_vm'] == 'both', 'Use --scripting_vm=both')

local function consumer(name, withLuau, withAnimaScript)
    project(name)
    kind('ConsoleApp')
    includedirs({ '../../include', luau .. '/VM/include' })
    files({ 'engine_link_test.cpp', '../../utils/no_op_factory.cpp' })
    links({ 'rive', 'rive_yoga', 'rive_harfbuzz', 'rive_sheenbidi' })
    if withLuau then
        defines({ 'TEST_LINK_LUAU' })
        links({ 'rive_luau', 'luau_vm' })
    end
    if withAnimaScript then
        defines({ 'TEST_LINK_ANIMASCRIPT' })
        links({ 'rive_animascript', 'wamr' })
    end

    filter('system:macosx')
    do
        -- Check dependencies even in archive members the fixture never uses.
        linkoptions({ '-Wl,-force_load,librive.a', '-Wl,-map,' .. name .. '.map' })
        if withLuau then
            linkoptions({ '-Wl,-force_load,librive_luau.a' })
        end
        if withAnimaScript then
            linkoptions({ '-Wl,-force_load,librive_animascript.a' })
        end
        links({
            'CoreFoundation.framework',
            'CoreGraphics.framework',
            'CoreText.framework',
            'Foundation.framework',
        })
    end
    filter({})
end

consumer('no_engines', false, false)
consumer('luau_only', true, false)
consumer('animascript_only', false, true)
consumer('both_engines', true, true)
