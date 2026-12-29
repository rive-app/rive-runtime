#ifndef _RIVE_WASM_LINK_HPP_
#define _RIVE_WASM_LINK_HPP_

#include "rive/span.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace rive
{
// The bases a module that links is placed by, each a global it imports
// from "rive_base": where its data starts, its first table slot, its first
// type id, its first job, worker and processor entry, and the first function
// its trap frames name.
constexpr int kWasmLinkBases = 7;
// Which layout of link section this linker reads. Whatever keeps a linkable
// module keeps it under this too.
constexpr uint32_t kWasmLinkVersion = 7;

// What a module's call state exports start with, and how many of them a
// host puts back after a trap. Each library linked in may add its own.
constexpr char kWasmCallState[] = "__riveCall";
constexpr uint32_t kWasmCallStateMax = 128;

// A library's own wasm module, and the name a program imports it by.
struct WasmLibrary
{
  Span<const uint8_t> module;
  std::string name;
};

using WasmModuleHash = std::array<uint8_t, 32>;

// A library a module was compiled against: the name it imports it by and
// the hash of its module.
struct WasmLibraryPin
{
  std::string name;
  WasmModuleHash hash;
};

// What a library's own module was built from, so a build takes one built
// ahead only where it would compile the same module itself.
struct WasmLibraryStamp
{
  // The layouts and calls two modules that link share.
  uint32_t abi = 0;
  // The build settings that shape the module.
  uint32_t variant = 0;
  // The sources compiled into it.
  WasmModuleHash sources = {};
};

// Whether a module was compiled to be linked: it has no place of its own and
// cannot run as it is.
bool wasmModuleLinks(Span<const uint8_t> module);

#ifdef WITH_RIVE_SCRIPT_LIBRARIES
// What a module that links to a library pins it by, so only the build it was
// compiled against links.
WasmModuleHash wasmModuleHash(Span<const uint8_t> module);

// Whether a module is a library's own, which links into a program and is
// none itself.
bool wasmModuleIsLibrary(Span<const uint8_t> module);

// The libraries a module was compiled against, in the order they link, each
// ahead of those that use it. None for a module that does not link.
std::vector<WasmLibraryPin> wasmModuleLibraries(Span<const uint8_t> module);

// The stamp of a library's own module. False for any other module.
bool wasmLibraryStamp(Span<const uint8_t> module, WasmLibraryStamp& stamp);

// The functions a library's own module exports for other modules to import,
// by the names they import them under.
std::vector<std::string> wasmLibraryExports(Span<const uint8_t> module);

// The functions a library's own module imports from the program it links
// into.
std::vector<std::string> wasmLibraryNeeds(Span<const uint8_t> module);

// Links a program and the libraries it imports into one module with one
// memory and one table. Each module gets the next free pages, table slots,
// type ids and lane entries, the libraries in order and then the program. A
// module's imports from a library's name become that library's functions, a
// library's imports from "rive_link" become the program's collector, and the
// program's imports from "rive_parts" become functions written here: two
// hand what the collector visits to the library that owns it, and one
// starts every library in order. The lane modules a library carries go
// ahead of the program's, each kind's in the order of their entries. False
// with a reason when a library lacks a function another module imports or
// gives it another signature, or is another build than the program pins.
bool linkWasmModules(
    Span<const uint8_t> program,
    Span<const WasmLibrary> libraries,
    std::vector<uint8_t>& out,
    std::string& error);

#ifdef WITH_RIVE_TOOLS
// Writes a module with the section that says how it links. counts holds, at
// their bases' places, how many type ids, entries of each lane and trap
// frame functions the module owns. words lists per base the words of its
// data that hold an offset from that base, each by its own offset from the
// data base, ascending. library is the stamp of a library's own module, null
// for a program, and libraries lists the ones it was compiled against as
// wasmModuleLibraries gives them back.
bool writeWasmLinkSection(
    Span<const uint8_t> module,
    const uint32_t counts[kWasmLinkBases],
    const std::vector<uint32_t> words[kWasmLinkBases],
    const WasmLibraryStamp* library,
    Span<const WasmLibraryPin> libraries,
    std::vector<uint8_t>& out,
    std::string& error);
#endif
#endif
} // namespace rive

#endif
