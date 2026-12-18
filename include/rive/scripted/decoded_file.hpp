#ifndef _RIVE_DECODED_FILE_HPP_
#define _RIVE_DECODED_FILE_HPP_

#include "rive/animation/state_machine_instance.hpp"
#include "rive/file.hpp"
#include "rive/refcnt.hpp"
#include "rive/span.hpp"

#include <cstring>
#include <memory>

namespace rive
{
class BindableArtboard;
class ViewModelInstance;

// Whether this thread is inside importDecodedFile, so what a file makes as
// it is read knows a script decoded it, whichever language the script is.
bool importingDecodedFile();

/// context:decodeFile's import, shared by the script backends: embedded
/// assets only (no loader) and a VM of its own for any scripts. The backends
/// pass the decoding file's requireSignedScripts, so the decoded file's Luau
/// scripts and shaders run as that file's do; the default, for a caller with
/// no file, runs only Rive-signed ones. `laneRoot` is the file a lane runs:
/// read like one a script decoded, but the host's to grant things to through
/// its lane.
rcp<File> importDecodedFile(
    Span<const uint8_t> bytes,
    Factory* factory,
    ImportResult* result,
    bool requireSignedScripts = true,
    bool laneRoot = false);

/// A decoded file's artboard with an instance of its own view model, which
/// the artboard's binds name; the host's would resolve nothing, or the
/// wrong properties.
struct DecodedBindable
{
  rcp<BindableArtboard> artboard;
  rcp<ViewModelInstance> viewModel;
};

// The lookups below take a name as its first length bytes, which may hold any
// character, NUL included, so a name a script passes is matched whole; a null
// name asks for the file's default artboard.

/// The named artboard, or the file's default one when name is null; an
/// empty artboard when there is no such artboard.
DecodedBindable decodedBindable(
    const File& file,
    const char* name,
    size_t length);

/// One of the script's own file's artboards as a bindable, by name or the
/// file's default artboard when name is null; null when there is no such
/// artboard. It holds no instance (the host makes one when it mounts it, so
/// the lookup runs no script init), pins no file, so a host mounting it
/// treats it as one of its own, and carries no view model, so the host binds
/// it as it binds an authored artboard id: to its stateful child or its data
/// context.
rcp<BindableArtboard> hostBindableArtboard(
    const File& file,
    const char* name,
    size_t length);

/// A decoded file's artboard as a root a script owns, set up as a host sets
/// up one it loads: its default state machine bound to its own view model
/// instance and file's globals, under no parent data context.
struct DecodedRoot
{
  DecodedRoot() = default;
  DecodedRoot(DecodedRoot&&) = default;
  // Member-wise, it frees artboard before the old stateMachine that touches it.
  DecodedRoot& operator=(DecodedRoot&&) = delete;

  std::unique_ptr<ArtboardInstance> artboard;
  /// Null when the artboard has no default state machine; the artboard is
  /// then bound directly.
  std::unique_ptr<StateMachineInstance> stateMachine;
  /// The main view model instance, null when the artboard has no view
  /// model.
  rcp<ViewModelInstance> viewModel;
};

/// The named artboard of file, or its default one when name is null, as a
/// root bound to the file's default instance of its view model; empty when
/// there is no such artboard.
DecodedRoot decodedRoot(const File& file, const char* name, size_t length);

/// The same for the artboard at index, in file order.
DecodedRoot decodedRoot(const File& file, size_t index);

/// The same for a NUL-terminated name, as C++ callers have.
inline DecodedRoot decodedRoot(const File& file, const char* name)
{
  return decodedRoot(file, name, name != nullptr ? std::strlen(name) : 0);
}

/// A root's frame, which no host frame gives it: its machine's, or without
/// one the artboard's, awake while async work is pending.
bool advanceDecodedRoot(
    Artboard& artboard,
    StateMachineInstance* machine,
    float seconds);

/// Whether a script module of file can no longer be counted on: it was
/// stopped for good, or a call of its was ended at its budget.
bool scriptsStopped(const File& file);

/// Whether a call of any of file's script modules can be ended from outside
/// it: each carries fuel, or file has no scripts.
bool scriptsStoppable(const File& file);

/// Tells file's scripts whether their host is playing.
void scriptsPlaying(File& file, bool playing);

/// Collects file's script heaps as its host does once a frame, and prints
/// what that warns of: for a file no host's own boundary reaches.
void scriptsFrameBoundary(File& file);

/// Another root of like's artboard, bound to main when main is an instance
/// of one of file's view models, else as decodedRoot; empty when like is not
/// from file.
DecodedRoot decodedRootLike(
    const File& file,
    const ArtboardInstance& like,
    rcp<ViewModelInstance> main);

} // namespace rive

#endif
