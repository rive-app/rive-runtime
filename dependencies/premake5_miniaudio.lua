dofile('rive_build_config.lua')
local dependency = require('dependency')
miniaudio = dependency.github('rive-app/miniaudio', 'rive_changes_12')

project('miniaudio')
do
    kind('StaticLib')
    includedirs({ miniaudio })
    defines({
        -- FLAC decodes as fast without its hand written SIMD, a fifth of it.
        'MA_DR_FLAC_NO_SIMD',
        -- Its predictor as a call, not a copy per use: up to a fifth smaller
        -- and 4% slower on the slowest hardware we measured.
        'MA_DR_FLAC_SMALL_PREDICTION',
        -- We only ever decode to float.
        'MA_DECODING_F32_ONLY',
        -- Nothing reads a WAV's metadata. Builds without LTO still carry it.
        'MA_DR_WAV_NO_METADATA',
    })

    -- A fifth smaller built for size, and no slower on the TV hardware we
    -- measured. MSVC is left alone as it was not measured.
    filter({ 'options:config=release', 'toolset:not msc' })
    do
        optimize('Size')
    end

    filter('system:ios')
    do
        files({ 'miniaudio.m' })
    end

    filter('system:macosx', 'options:variant=maccatalyst')
    do
        files({ 'miniaudio.m' })
        compileas "Objective-C++"
    end
    
    filter('system:not ios')
    do
        files({ miniaudio .. '/miniaudio.c' })
    end
end
