dofile('rive_build_config.lua')

-- Coverage counters in the runtime and its dependencies, for libFuzzer.
buildoptions({ '-fsanitize=fuzzer-no-link' })

dofile(path.join(path.getabsolute('../../'), 'premake5.lua'))

project('import_fuzz')
do
    kind('ConsoleApp')
    includedirs({ '../../include' })
    files({ 'import_fuzz.cpp', '../../utils/no_op_factory.cpp' })
    links({ 'rive', 'rive_harfbuzz', 'rive_sheenbidi', 'rive_yoga' })
    linkoptions({ '-fsanitize=fuzzer' })

    filter('system:linux')
    do
        links({ 'dl', 'pthread' })
    end

    filter('system:macosx')
    do
        links({
            'Foundation.framework',
            'CoreGraphics.framework',
            'CoreText.framework',
        })
    end
end
