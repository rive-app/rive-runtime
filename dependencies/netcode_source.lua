-- netcode (BSD-3-Clause) with its libsodium subset (ISC), fetched unchanged at
-- a release tag. The runtime (premake5_netcode_v2.lua) and the cloud engine
-- both build it from here, so they always agree on the wire version.
local dependency = require('dependency')
return dependency.github('mas-bandwidth/netcode', 'v1.5.0')
