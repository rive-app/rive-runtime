dofile('rive_build_config.lua')

-- netcode with its libsodium subset: secure UDP for rooms on native.
netcode = dofile(path.join(path.getdirectory(_SCRIPT), 'netcode_source.lua'))

project('rive_netcode')
do
    kind('StaticLib')
    language('C')
    warnings('Off')

    includedirs({ netcode, netcode .. '/sodium' })
    files({ netcode .. '/netcode.c', netcode .. '/sodium/sodium.c' })
    -- No tests and no logging: the hosts say what happened.
    defines({ 'NETCODE_ENABLE_TESTS=0', 'NETCODE_ENABLE_LOGGING=0' })

    -- Each function and datum in a section of its own, so a link that drops
    -- unused code (rive-cli's) leaves out what the runtime never calls: the
    -- server half, and most of the rest past the client.
    filter({ 'toolset:not msc' })
    do
        buildoptions({ '-ffunction-sections', '-fdata-sections' })
    end
    filter({ 'toolset:msc' })
    do
        buildoptions({ '/Gy', '/Gw' })
    end

    -- DSCP marking needs qwave on Windows; the rooms do without it.
    filter({ 'system:windows' })
    do
        defines({ 'NETCODE_PACKET_TAGGING=0' })
    end

    filter({ 'options:config=release', 'options:not for_unreal' })
    do
        optimize('Size')
    end
    filter({})
end
