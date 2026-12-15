#ifndef _RIVE_AOT_COMPILE_PROCESS_HPP_
#define _RIVE_AOT_COMPILE_PROCESS_HPP_

#include "rive/wasm/module_tier_ladder.hpp"

#if defined(RIVE_WASM_TIER_LADDER) && !defined(_WIN32) && !defined(RIVE_NX)
#define RIVE_AOT_COMPILE_PROCESS 1

namespace rive
{
// wamrc_compile, the entry of our wamrc built as a library.
using WamrcCompile = bool (*)(
    const uint8_t* wasm,
    uint32_t wasmSize,
    int argc,
    char* argv[],
    uint8_t** aot,
    uint32_t* aotSize,
    char* error,
    uint32_t errorSize);

// In a process an app starts to compile in, with a socket to the app:
// answers the one request it brings with compile.
void serveAotCompile(int socket, WamrcCompile compile);

// The app's end, which a ModuleTierLadder::Compiler calls once it has
// started that process. Closes socket, also when cancel is set, and the
// app ends a process whose compile it left running.
std::string requestAotCompile(
    int socket,
    const std::vector<std::string>& flags,
    Span<const uint8_t> module,
    const std::atomic<bool>* cancel,
    std::vector<uint8_t>& artifact);
} // namespace rive

#endif
#endif
