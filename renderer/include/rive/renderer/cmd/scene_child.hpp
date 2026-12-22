/*
 * Copyright 2026 Rive
 */
#pragma once

#include "rive/async/threading.hpp"
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
#ifdef _WIN32
#include <winapifamily.h>
// Poseidon defines _WIN32 too and cannot start a process.
#if WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
#define RIVE_WINDOWS_DESKTOP 1
#endif
#endif

// What tells where a decoded file can run apart from its host, and what a
// host's executable calls to start as such a file's child. Nothing of the
// recorder is included here: a main that pulls render types into a unit built
// with RTTI does not link against a runtime built without it.

// Only AnimaScript runs a file apart from its host, and only where the
// runtime has threads: nothing of it is built otherwise. The web has no lane
// but a Worker, so there it is built only where one was asked for.
#if defined(WITH_RIVE_SCRIPTING_WASM) && RIVE_POOL_THREADS() &&                \
    (!defined(__EMSCRIPTEN__) || defined(WITH_RIVE_PROCESS_ISOLATION))
#define RIVE_SPLICED_SCENES 1
#endif

// A scene in a child of its own is built only where asked for
// (--with_rive_process_isolation): a process on desktop POSIX, Windows and
// Android, a Worker on the web.
#if defined(RIVE_SPLICED_SCENES) && defined(WITH_RIVE_PROCESS_ISOLATION) &&    \
    ((defined(__APPLE__) && TARGET_OS_OSX) || defined(__linux__) ||            \
     defined(RIVE_WINDOWS_DESKTOP) || defined(__EMSCRIPTEN__))
#define RIVE_PROCESS_SCENE 1
#endif

// What a host's executable calls to start as a child process.
#if defined(RIVE_PROCESS_SCENE) && !defined(__EMSCRIPTEN__)
namespace rive
{
struct ArtboardLaneOptions;
}
namespace rive::cmd
{
// Gives the calling thread an interactive app's priority, which a process
// without a window is not given by asking for the class alone.
void takeInteractivePriority();
// The argument a child is started with unless setChildArguments says
// otherwise.
constexpr const char* kSceneChildArgument = "--rive-scene-child";
// The descriptor a child finds its socket at. Windows has no such number: a
// child there finds its pipe through its environment, whatever is passed.
#ifdef _WIN32
constexpr int kSceneChildSocket = -1;
#else
constexpr int kSceneChildSocket = 3;
#endif
// A child's whole life over socket, returning its exit code.
int runSceneChild(int socket = kSceneChildSocket);
// The same with options of the child's own: its import, for a host that
// shows content of its own.
int runSceneChild(int socket, const ArtboardLaneOptions& options);
} // namespace rive::cmd
#endif
