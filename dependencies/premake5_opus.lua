dofile('rive_build_config.lua')

local dependency = require('dependency')
opus = dependency.github('xiph/opus', 'v1.5.2')

-- Only the decoder, and only its CELT half: opus_celt_only.c stands in for
-- SILK, which is a third of the library and only low bitrate speech needs it.
project('rive_opus')
do
    kind('StaticLib')
    -- Size costs 3% in decode speed and saves a third of the library.
    optimize('Size')

    includedirs({
        './',
        opus .. '/include',
        opus .. '/celt',
        opus .. '/silk',
    })
    forceincludes({ 'rive_opus_renames.h' })
    defines({
        'OPUS_BUILD',
        'USE_ALLOCA',
        'HAVE_LRINTF',
        -- The headers mark the API visibility("default") otherwise, which
        -- defeats -fvisibility=hidden in builds that use it.
        'OPUS_EXPORT=',
    })

    files({
        opus .. '/celt/bands.c',
        opus .. '/celt/celt.c',
        opus .. '/celt/celt_decoder.c',
        opus .. '/celt/celt_lpc.c',
        opus .. '/celt/cwrs.c',
        opus .. '/celt/entcode.c',
        opus .. '/celt/entdec.c',
        opus .. '/celt/entenc.c',
        opus .. '/celt/kiss_fft.c',
        opus .. '/celt/laplace.c',
        opus .. '/celt/mathops.c',
        opus .. '/celt/mdct.c',
        opus .. '/celt/pitch.c',
        opus .. '/celt/quant_bands.c',
        opus .. '/celt/rate.c',
        opus .. '/celt/vq.c',
        opus .. '/src/opus.c',
        opus .. '/src/opus_decoder.c',
        'opus_celt_only.c',
        -- In place of celt/modes.c, which it includes.
        'opus_computed_tables.c',
    })

    filter('toolset:not msc')
    do
        buildoptions({ '-Oz' })
    end
    filter('toolset:msc')
    do
        -- Its float tables are not constants under the unit tests' /fp:strict.
        buildoptions({ '/fp:precise' })
    end
    filter({})
end
