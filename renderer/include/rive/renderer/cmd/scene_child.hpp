/*
 * Copyright 2026 Rive
 */
#pragma once

#include "rive/async/threading.hpp"
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

// What tells where a decoded file can run apart from its host, and what a
// host's executable calls to start as such a file's child. Nothing of the
// recorder is included here: a main that pulls render types into a unit built
// with RTTI does not link against a runtime built without it.

// Only AnimaScript runs a file apart from its host, and only where the
// runtime has threads a file's scripts can start on, which a page has not.
#if defined(WITH_RIVE_SCRIPTING_WASM) && RIVE_POOL_THREADS() &&                \
    !defined(__EMSCRIPTEN__)
#define RIVE_SPLICED_SCENES 1
#endif

// A scene in a process of its own is built only where asked for
// (--with_rive_process_isolation), and desktop POSIX only.
#if defined(RIVE_SPLICED_SCENES) && defined(WITH_RIVE_PROCESS_ISOLATION) &&    \
    ((defined(__APPLE__) && TARGET_OS_OSX) ||                                  \
     (defined(__linux__) && !defined(__ANDROID__)))
#define RIVE_PROCESS_SCENE 1

namespace rive::cmd
{
// Gives the calling thread an interactive app's priority, which a process
// without a window is not given by asking for the class alone.
void takeInteractivePriority();
// The argument a child is started with unless setChildArguments says
// otherwise, and the descriptor it finds its socket at.
constexpr const char* kSceneChildArgument = "--rive-scene-child";
constexpr int kSceneChildSocket = 3;
// A child's whole life over socket, returning its exit code.
int runSceneChild(int socket);
} // namespace rive::cmd
#endif
