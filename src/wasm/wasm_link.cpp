#ifdef WITH_RIVE_SCRIPTING
#include "rive/wasm/wasm_link.hpp"

#include "libhydrogen.h"
#include <cstring>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace rive
{
namespace
{
const char* const kLinkSection = "rive.link";

struct Bytes
{
  const uint8_t* at = nullptr;
  size_t size = 0;
  std::string_view text() const
  {
    return std::string_view((const char*)at, size);
  }
};

// Every read is bounds checked: a library comes from outside the file.
struct Reader
{
  const uint8_t* at;
  const uint8_t* end;
  bool failed = false;

  Reader(Bytes bytes) : at(bytes.at), end(bytes.at + bytes.size) {}
  bool done() const { return at >= end; }
  uint8_t u8()
  {
    if (at >= end)
    {
      failed = true;
      return 0;
    }
    return *at++;
  }
  uint8_t peek() const { return at < end ? *at : 0; }
  uint64_t leb()
  {
    uint64_t value = 0;
    for (uint32_t shift = 0; shift < 70; shift += 7)
    {
      uint8_t byte = u8();
      value |= (uint64_t)(byte & 0x7f) << (shift & 63);
      if ((byte & 0x80) == 0)
      {
        return value;
      }
    }
    failed = true;
    return 0;
  }
  uint32_t u32() { return (uint32_t)leb(); }
  // A vector's length, or none for a section the module leaves out.
  uint32_t count() { return done() ? 0 : u32(); }
  int64_t sleb()
  {
    // Unsigned, as a shift into or past the sign is undefined.
    uint64_t value = 0;
    uint32_t shift = 0;
    uint8_t byte;
    do
    {
      byte = u8();
      value |= (uint64_t)(byte & 0x7f) << (shift & 63);
      shift += 7;
    } while ((byte & 0x80) != 0 && shift < 70);
    if (shift < 64 && (byte & 0x40) != 0)
    {
      value |= ~(uint64_t)0 << shift;
    }
    return (int64_t)value;
  }
  Bytes bytes(size_t count)
  {
    if ((size_t)(end - at) < count)
    {
      failed = true;
      return Bytes();
    }
    Bytes taken{at, count};
    at += count;
    return taken;
  }
  Bytes name() { return bytes(u32()); }
  void limits(uint8_t& flags, uint32_t& min, uint32_t& max)
  {
    flags = u8();
    min = u32();
    max = (flags & 1) != 0 ? u32() : 0;
  }
};
} // namespace

bool wasmModuleLinks(Span<const uint8_t> bytes)
{
  Reader in(Bytes{bytes.data(), bytes.size()});
  in.bytes(8);
  while (!in.failed && !in.done())
  {
    uint8_t id = in.u8();
    Reader section(in.bytes(in.u32()));
    if (id == 0 && section.name().text() == kLinkSection)
    {
      return true;
    }
  }
  return false;
}

#ifdef WITH_RIVE_SCRIPT_LIBRARIES
namespace
{
const char* const kCollectorModule = "rive_link";
const char* const kVisitorModule = "rive_parts";

// What the program imports from kVisitorModule, which the linker writes: each
// calls what every library exports for it.
enum Written : uint8_t
{
  kVisitMembers = 0,
  kVisitGlobals = 1,
  kStart = 2,
  kWrittenCount = 3,
};
const char* const kWrittenNames[kWrittenCount] = {
    "visit_members",
    "visit_globals",
    "start",
};
const char* const kWrittenExports[kWrittenCount] = {
    "visit_members",
    "visit_globals",
    "__part_init",
};
const std::string_view kWrittenTypes[kWrittenCount] = {
    std::string_view("\x60\x03\x7f\x7f\x7f\x00", 6),
    std::string_view("\x60\x01\x7f\x00", 4),
    std::string_view("\x60\x00\x00", 3),
};
// A library's visit_members takes no type id: the linker has read it.
const std::string_view kWrittenExportTypes[kWrittenCount] = {
    std::string_view("\x60\x02\x7f\x7f\x00", 5),
    kWrittenTypes[kVisitGlobals],
    kWrittenTypes[kStart],
};

// What a host calls by one name that several modules may each export. The
// linker then writes the one the host finds, over theirs: a parallel part
// goes to the module whose table slot it is, and each module saves and loads
// its own globals at its own place.
enum Joined : uint8_t
{
  kParallelCall = 0,
  kSaveGlobals = 1,
  kLoadGlobals = 2,
  kJoinedCount = 3,
};
const char* const kJoinedNames[kJoinedCount] = {
    "__riveParallelCall",
    "__riveSaveGlobals",
    "__riveLoadGlobals",
};
const std::string_view kJoinedTypes[kJoinedCount] = {
    kWrittenTypes[kVisitMembers],
    kWrittenTypes[kVisitGlobals],
    kWrittenTypes[kVisitGlobals],
};
// How many bytes a module's saved globals take.
const char* const kGlobalBytes = "__riveGlobalBytes";
// The globals that name a module's spill zone. Linked modules spill into
// one, as a whole program does: the first module's stand for the others'.
const char* const kSpillGlobals[] = {"__riveCallSpill", "__riveSpillFloor"};
// A library's module exports each variable it holds as var~name. A module
// that uses one exports its own global for it as use~library~name.
const std::string_view kHeldVariable = "var~";
const std::string_view kUsedVariable = "use~";
// rasc's site stack: where it is kept, then the files and the functions its
// frames name.
const char* const kSitesSection = "rive.sites";
const uint32_t kPageBytes = 65536;
const uint32_t kMaxPages = 65536;
const uint32_t kUnbound = 0xffffffff;

// What a module is placed by: each a global it imports from kBaseModule,
// which the linker gives its value.
enum LinkSpace : uint8_t
{
  kAddresses = 0,
  kSlots = 1,
  // The spaces a module owns a count of: type ids, each kind of lane's
  // entries, then the functions its trap frames name.
  kTypeIds = 2,
  kSiteIds = 6,
  kSpaceCount = kWasmLinkBases,
};
const char* const kBaseModule = "rive_base";
const std::string_view kBaseNames[kSpaceCount] =
    {"data", "slots", "types", "jobs", "workers", "processors", "sites"};

enum ExternKind : uint8_t
{
  kFunction = 0,
  kTable = 1,
  kMemory = 2,
  kGlobal = 3,
};

uint32_t load32(const uint8_t* at)
{
  return at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 |
         (uint32_t)at[3] << 24;
}

void store32(uint8_t* at, uint32_t value)
{
  for (int i = 0; i < 4; i++)
  {
    at[i] = (uint8_t)(value >> (8 * i));
  }
}

struct Writer
{
  std::vector<uint8_t> bytes;

  void u8(uint8_t value) { bytes.push_back(value); }
  void leb(uint64_t value)
  {
    do
    {
      uint8_t byte = value & 0x7f;
      value >>= 7;
      bytes.push_back(value != 0 ? byte | 0x80 : byte);
    } while (value != 0);
  }
  void sleb(int64_t value)
  {
    for (;;)
    {
      uint8_t byte = value & 0x7f;
      value >>= 7;
      if ((value == 0 && (byte & 0x40) == 0) ||
          (value == -1 && (byte & 0x40) != 0))
      {
        bytes.push_back(byte);
        return;
      }
      bytes.push_back(byte | 0x80);
    }
  }
  void span(Bytes from)
  {
    bytes.insert(bytes.end(), from.at, from.at + from.size);
  }
  void range(const uint8_t* from, const uint8_t* to)
  {
    bytes.insert(bytes.end(), from, to);
  }
  void name(std::string_view text)
  {
    leb(text.size());
    bytes.insert(bytes.end(), text.begin(), text.end());
  }
  void append(const Writer& other)
  {
    bytes.insert(bytes.end(), other.bytes.begin(), other.bytes.end());
  }
  void limits(uint8_t flags, uint32_t min, uint32_t max)
  {
    u8(flags);
    leb(min);
    if ((flags & 1) != 0)
    {
      leb(max);
    }
  }
  void section(std::vector<uint8_t>& out, uint8_t id) const
  {
    out.push_back(id);
    Writer size;
    size.leb(bytes.size());
    out.insert(out.end(), size.bytes.begin(), size.bytes.end());
    out.insert(out.end(), bytes.begin(), bytes.end());
  }
  // A vector section: its count, then what was written for each entry.
  void section(std::vector<uint8_t>& out, uint8_t id, uint32_t count) const
  {
    Writer whole;
    whole.leb(count);
    whole.append(*this);
    whole.section(out, id);
  }
};

struct Import
{
  std::string_view module;
  std::string_view name;
  uint32_t type = 0;
};

struct Export
{
  std::string_view name;
  uint8_t kind = 0;
  uint32_t index = 0;
};

// Where a function import of a module leads in the linked module.
struct Target
{
  enum Kind : uint8_t
  {
    // An import the linked module keeps, by its slot.
    kOutside,
    // Another module's function.
    kFunction,
    // A function the linker writes for the program's collector.
    kDispatch,
  };
  Kind kind = kOutside;
  uint32_t module = 0;
  uint32_t index = 0;
};

struct Module
{
  const uint8_t* origin = nullptr;
  // What the program imports a library by.
  std::string_view name;
  Bytes sections[13];
  std::vector<Bytes> customs;
  std::vector<Bytes> types;
  // Function imports only; the index is the function's own.
  std::vector<Import> imports;
  std::vector<Target> targets;
  std::vector<uint32_t> functions;
  // Each function's body, in step with functions.
  std::vector<Bytes> bodies;
  // Per function, imports first: whether anything the linked module runs
  // reaches it. A function nothing reaches is left out. Empty keeps all.
  std::vector<bool> live;
  // Set to collect what the function being walked calls.
  std::vector<uint32_t>* callees = nullptr;
  std::vector<Bytes> globals;
  std::vector<Export> exports;
  // The first export of each name, by kind: a library exports thousands.
  std::unordered_map<std::string_view, uint32_t> exportIndex[kGlobal + 1];
  bool hasTable = false;
  uint32_t tableMin = 0;
  bool hasMemory = false;
  uint8_t memoryFlags = 0;
  uint32_t memoryMin = 0;
  uint32_t memoryMax = 0;
  bool hasStart = false;
  uint32_t start = 0;
  uint32_t elemCount = 0;
  uint32_t dataCount = 0;

  // Where each of this module's indices lands in the linked module.
  std::vector<uint32_t> typeMap;
  std::vector<uint32_t> functionMap;
  // Where its own globals start and end, and where each of its globals
  // lands: one another module's stands for lands outside them.
  uint32_t globalBase = 0;
  uint32_t globalEnd = 0;
  std::vector<uint32_t> globalMap;
  uint32_t elemBase = 0;
  uint32_t dataBase = 0;

  // The space of each base it imports, which take its lowest global
  // indices, and the value the linker gives each space.
  std::vector<uint8_t> bases;
  uint32_t at[kSpaceCount] = {};
  // Whether it has a link section, so it can be placed.
  bool movable = false;
  // How many of each it owns: its memory's pages and its table's slots,
  // then what its link section counts.
  uint32_t count[kSpaceCount] = {};
  // The words of its data that hold an offset from a base, each by its own
  // offset from the data base, ascending.
  std::vector<uint32_t> words[kSpaceCount];
  size_t cursor[kSpaceCount] = {};
  // Whether it is a library's own module, which is no program.
  bool library = false;
  WasmLibraryStamp stamp;
  // The libraries it was compiled against, in the order they are placed,
  // and the hash it pins each by.
  std::vector<std::string_view> libraries;
  std::vector<Bytes> pins;
  // One past the last type id and the last table slot it owns once placed.
  uint32_t typeEnd = 0;
  uint32_t slotEnd = 0;

  uint32_t typeOf(uint32_t function) const
  {
    return function < imports.size() ? imports[function].type
                                     : functions[function - imports.size()];
  }
  bool hasType(uint32_t function, std::string_view type) const
  {
    return function < imports.size() + functions.size() &&
           typeOf(function) < types.size() &&
           types[typeOf(function)].text() == type;
  }
  bool standsElsewhere(size_t global) const
  {
    return globalMap[global] < globalBase || globalMap[global] >= globalEnd;
  }
  const Export* find(std::string_view exported, uint8_t kind) const
  {
    auto found = exportIndex[kind].find(exported);
    return found == exportIndex[kind].end() ? nullptr : &exports[found->second];
  }

  // Adds its base to each word of a data segment that holds an offset from
  // one. The copy starts at from, an offset from the data base. False for
  // a word the segment holds only part of.
  bool placeWords(uint32_t from, uint8_t* copy, size_t size)
  {
    for (int space = 0; space < kSpaceCount; space++)
    {
      const std::vector<uint32_t>& list = words[space];
      for (size_t& next = cursor[space];
           next < list.size() && list[next] < from + size;
           next++)
      {
        if (list[next] < from || list[next] - from + 4 > size)
        {
          return false;
        }
        uint8_t* word = copy + (list[next] - from);
        store32(word, load32(word) + at[space]);
      }
    }
    return true;
  }

  bool keeps(uint32_t function) const { return live.empty() || live[function]; }

  // Whether every word its link section lists was in a data segment.
  bool placed() const
  {
    for (int space = 0; space < kSpaceCount; space++)
    {
      if (cursor[space] != words[space].size())
      {
        return false;
      }
    }
    return true;
  }
};

// Copies one constant expression or function body up to its closing end,
// renumbering every index it holds and writing each base the module reads
// as the constant it is placed at. With no writer it only skips.
class Rewriter
{
public:
  Rewriter(Reader& in, Writer* out, Module& module)
      : m_in(in)
      , m_out(out)
      , m_module(module)
      , m_copied(in.at)
  {}

  bool run()
  {
    uint32_t depth = 0;
    while (!m_in.failed)
    {
      uint8_t op = m_in.u8();
      const uint8_t* operand = m_in.at;
      switch (op)
      {
        case 0x02: // block
        case 0x03: // loop
        case 0x04: // if
        {
          depth++;
          int64_t type = m_in.sleb();
          if (type >= 0)
          {
            flush(operand);
            if (m_out != nullptr)
            {
              m_out->sleb(mapped(m_module.typeMap, (uint32_t)type));
            }
            m_copied = m_in.at;
          }
          break;
        }
        case 0x0b: // end
          if (depth == 0)
          {
            flush(m_in.at);
            return !m_in.failed;
          }
          depth--;
          break;
        case 0x0c: // br
        case 0x0d: // br_if
        case 0x20: // local.get
        case 0x21: // local.set
        case 0x22: // local.tee
        case 0x25: // table.get
        case 0x26: // table.set
        case 0x3f: // memory.size
        case 0x40: // memory.grow
          m_in.u32();
          break;
        case 0x0e: // br_table
          for (uint32_t count = m_in.u32() + 1; count != 0 && !m_in.failed;
               count--)
          {
            m_in.u32();
          }
          break;
        case 0x10: // call
        case 0x12: // return_call
        case 0xd2: // ref.func
        {
          uint32_t callee = m_in.u32();
          if (m_module.callees != nullptr)
          {
            m_module.callees->push_back(callee);
          }
          replace(operand, mapped(m_module.functionMap, callee));
          break;
        }
        case 0x11: // call_indirect
        case 0x13: // return_call_indirect
          replace(operand, mapped(m_module.typeMap, m_in.u32()));
          m_in.u32();
          break;
        case 0x1c: // select with types
          m_in.bytes(m_in.u32());
          break;
        case 0x23: // global.get
        case 0x24: // global.set
        {
          uint32_t global = m_in.u32();
          size_t bases = m_module.bases.size();
          if (global >= bases)
          {
            replace(
                operand,
                mapped(m_module.globalMap, global - (uint32_t)bases));
          }
          else if (op == 0x23)
          {
            base(operand - 1, m_module.at[m_module.bases[global]]);
          }
          else
          {
            m_in.failed = true;
          }
          break;
        }
        case 0x41: // i32.const
        case 0x42: // i64.const
          m_in.sleb();
          break;
        case 0x43: // f32.const
          m_in.bytes(4);
          break;
        case 0x44: // f64.const
          m_in.bytes(8);
          break;
        case 0xd0: // ref.null
          m_in.u8();
          break;
        case 0xfc:
          bulk();
          break;
        case 0xfd:
          simd();
          break;
        case 0xfe: // atomics
          if (m_in.u32() == 0x03)
          {
            m_in.u8();
          }
          else
          {
            memarg();
          }
          break;
        default:
          if (op >= 0x28 && op <= 0x3e)
          {
            memarg();
          }
          else if (!(op <= 0x01 || op == 0x05 || op == 0x0f || op == 0x1a ||
                     op == 0x1b || (op >= 0x45 && op <= 0xc4) || op == 0xd1))
          {
            m_in.failed = true;
          }
          break;
      }
    }
    return false;
  }

private:
  void flush(const uint8_t* upTo)
  {
    if (m_out != nullptr)
    {
      m_out->range(m_copied, upTo);
    }
  }

  // The index just read, replaced by its linked value.
  void replace(const uint8_t* from, uint64_t value)
  {
    flush(from);
    if (m_out != nullptr)
    {
      m_out->leb(value);
    }
    m_copied = m_in.at;
  }

  uint32_t mapped(const std::vector<uint32_t>& map, uint32_t index)
  {
    if (m_out == nullptr)
    {
      return 0;
    }
    if (index >= map.size())
    {
      m_in.failed = true;
      return 0;
    }
    return map[index];
  }

  // A base just read, from its opcode on, as the constant it stands at. An
  // offset added to it or taken from it folds into the one constant.
  void base(const uint8_t* from, uint32_t value)
  {
    const uint8_t* after = m_in.at;
    if (m_in.peek() == 0x41)
    {
      m_in.u8();
      uint32_t offset = (uint32_t)m_in.sleb();
      uint8_t next = m_in.peek();
      if (next == 0x6a || next == 0x6b) // i32.add, i32.sub
      {
        m_in.u8();
        value = next == 0x6a ? value + offset : value - offset;
        after = m_in.at;
      }
      m_in.at = after;
    }
    flush(from);
    if (m_out != nullptr)
    {
      m_out->u8(0x41);
      m_out->sleb((int32_t)value);
    }
    m_copied = after;
  }

  void memarg()
  {
    if ((m_in.u32() & 0x40) != 0)
    {
      m_in.u32();
    }
    m_in.leb();
  }

  // Saturating conversions, bulk memory and table.
  void bulk()
  {
    uint32_t sub = m_in.u32();
    const uint8_t* index = m_in.at;
    if (sub == 8 || sub == 9) // memory.init, data.drop
    {
      replace(index, m_module.dataBase + m_in.u32());
      if (sub == 8)
      {
        m_in.u32();
      }
    }
    else if (sub == 12 || sub == 13) // table.init, elem.drop
    {
      replace(index, m_module.elemBase + m_in.u32());
      if (sub == 12)
      {
        m_in.u32();
      }
    }
    else if (sub == 10 || sub == 14) // memory.copy, table.copy
    {
      m_in.u32();
      m_in.u32();
    }
    else if (sub == 11 || (sub >= 15 && sub <= 17))
    {
      m_in.u32();
    }
    else if (sub > 17)
    {
      m_in.failed = true;
    }
  }

  void simd()
  {
    uint32_t sub = m_in.u32();
    if (sub <= 0x0b || sub == 0x5c || sub == 0x5d)
    {
      memarg();
    }
    else if (sub == 0x0c || sub == 0x0d)
    {
      m_in.bytes(16);
    }
    else if (sub >= 0x15 && sub <= 0x22)
    {
      m_in.u8();
    }
    else if (sub >= 0x54 && sub <= 0x5b)
    {
      memarg();
      m_in.u8();
    }
  }

  Reader& m_in;
  Writer* m_out;
  Module& m_module;
  const uint8_t* m_copied;
};

bool rewrite(Reader& in, Writer* out, Module& module)
{
  return Rewriter(in, out, module).run();
}

const Bytes* findCustom(const Module& module, std::string_view name)
{
  for (const Bytes& custom : module.customs)
  {
    if (Reader(custom).name().text() == name)
    {
      return &custom;
    }
  }
  return nullptr;
}

bool readLinkSection(Module& module)
{
  const Bytes* custom = findCustom(module, kLinkSection);
  if (custom == nullptr)
  {
    return true;
  }
  Reader in(*custom);
  in.name();
  if (in.u32() != kWasmLinkVersion)
  {
    return false;
  }
  module.library = in.u32() != 0;
  if (module.library)
  {
    module.stamp.abi = in.u32();
    module.stamp.variant = in.u32();
    Bytes sources = in.bytes(sizeof(WasmModuleHash));
    if (!in.failed)
    {
      memcpy(module.stamp.sources.data(), sources.at, sources.size);
    }
  }
  for (int space = kTypeIds; space < kSpaceCount; space++)
  {
    module.count[space] = in.u32();
  }
  for (std::vector<uint32_t>& list : module.words)
  {
    uint32_t offset = 0;
    for (uint32_t count = in.u32(); count != 0 && !in.failed; count--)
    {
      offset += in.u32();
      list.push_back(offset);
    }
  }
  for (uint32_t count = in.u32(); count != 0 && !in.failed; count--)
  {
    module.libraries.push_back(in.name().text());
    module.pins.push_back(in.bytes(sizeof(WasmModuleHash)));
  }
  module.movable = !in.failed && in.done();
  return module.movable;
}

// The sections of a module, with no entry of them read yet.
bool readSections(Bytes bytes, Module& module)
{
  module.origin = bytes.at;
  Reader in(bytes);
  Bytes magic = in.bytes(8);
  if (in.failed || memcmp(magic.at, "\0asm\1\0\0\0", 8) != 0)
  {
    return false;
  }
  while (!in.done() && !in.failed)
  {
    uint8_t id = in.u8();
    Bytes body = in.bytes(in.u32());
    if (id == 0)
    {
      module.customs.push_back(body);
    }
    else if (id <= 12)
    {
      module.sections[id] = body;
    }
  }
  return !in.failed;
}

bool parse(Bytes bytes, Module& module, std::string& error)
{
  if (!readSections(bytes, module))
  {
    error = "not a wasm module";
    return false;
  }
  Reader types(module.sections[1]);
  for (uint32_t count = types.count(); count != 0 && !types.failed; count--)
  {
    const uint8_t* start = types.at;
    types.u8();
    types.bytes(types.u32());
    types.bytes(types.u32());
    module.types.push_back(Bytes{start, (size_t)(types.at - start)});
  }
  Reader imports(module.sections[2]);
  for (uint32_t count = imports.count(); count != 0 && !imports.failed; count--)
  {
    Import entry;
    entry.module = imports.name().text();
    entry.name = imports.name().text();
    uint8_t kind = imports.u8();
    if (kind == kGlobal && entry.module == kBaseModule)
    {
      // A base: an i32 no code sets.
      int space = 0;
      while (space < kSpaceCount && entry.name != kBaseNames[space])
      {
        space++;
      }
      if (space == kSpaceCount || imports.u8() != 0x7f || imports.u8() != 0)
      {
        error = "a base this linker does not give: " + std::string(entry.name);
        return false;
      }
      module.bases.push_back((uint8_t)space);
      continue;
    }
    if (kind != kFunction)
    {
      error = "an import that is no function: " + std::string(entry.module) +
              "." + std::string(entry.name);
      return false;
    }
    entry.type = imports.u32();
    module.imports.push_back(entry);
  }
  Reader functions(module.sections[3]);
  for (uint32_t count = functions.count(); count != 0 && !functions.failed;
       count--)
  {
    module.functions.push_back(functions.u32());
  }
  Reader table(module.sections[4]);
  if (table.count() == 1)
  {
    uint8_t flags;
    uint32_t max;
    table.u8();
    table.limits(flags, module.tableMin, max);
    module.hasTable = true;
  }
  Reader memory(module.sections[5]);
  if (memory.count() == 1)
  {
    memory.limits(module.memoryFlags, module.memoryMin, module.memoryMax);
    module.hasMemory = true;
  }
  Reader globals(module.sections[6]);
  for (uint32_t count = globals.count(); count != 0 && !globals.failed; count--)
  {
    const uint8_t* start = globals.at;
    globals.bytes(2);
    rewrite(globals, nullptr, module);
    module.globals.push_back(Bytes{start, (size_t)(globals.at - start)});
  }
  Reader exports(module.sections[7]);
  for (uint32_t count = exports.count(); count != 0 && !exports.failed; count--)
  {
    Export entry;
    entry.name = exports.name().text();
    entry.kind = exports.u8();
    entry.index = exports.u32();
    if (entry.kind == kGlobal)
    {
      // The bases take the lowest indices, and are no global of its own.
      if (entry.index < module.bases.size())
      {
        error = "an export of a base";
        return false;
      }
      entry.index -= (uint32_t)module.bases.size();
    }
    if (entry.kind <= kGlobal)
    {
      module.exportIndex[entry.kind].emplace(
          entry.name,
          (uint32_t)module.exports.size());
    }
    module.exports.push_back(entry);
  }
  Reader start(module.sections[8]);
  if (module.sections[8].size != 0)
  {
    module.hasStart = true;
    module.start = start.u32();
  }
  Reader code(module.sections[10]);
  for (uint32_t count = code.count(); count != 0 && !code.failed; count--)
  {
    module.bodies.push_back(code.bytes(code.u32()));
  }
  if (code.failed || module.bodies.size() != module.functions.size())
  {
    error = "a function has no body";
    return false;
  }
  if (module.hasStart &&
      module.start >= module.imports.size() + module.functions.size())
  {
    error = "the start names no function";
    return false;
  }
  module.elemCount = Reader(module.sections[9]).count();
  module.dataCount = Reader(module.sections[11]).count();
  if (types.failed || imports.failed || functions.failed || table.failed ||
      memory.failed || globals.failed || exports.failed || start.failed)
  {
    error = "a section ends early";
    return false;
  }
  if (!readLinkSection(module))
  {
    error = "a link section this linker does not read";
    return false;
  }
  return true;
}

// The value of a constant expression that is a base, a base and an offset
// or a constant alone, read to its end. No engine has to read the first two
// forms once the linker has.
bool placedValue(Reader& in, const Module& module, uint32_t& value)
{
  bool based = in.peek() == 0x23;
  value = 0;
  if (based)
  {
    in.u8();
    uint32_t global = in.u32();
    if (global >= module.bases.size())
    {
      return false;
    }
    value = module.at[module.bases[global]];
  }
  if (!based || in.peek() == 0x41)
  {
    if (in.u8() != 0x41)
    {
      return false;
    }
    value += (uint32_t)in.sleb();
    if (based && in.u8() != 0x6a)
    {
      return false;
    }
  }
  return in.u8() == 0x0b && !in.failed;
}

void emitGlobals(Writer& out, Module& module, bool& failed)
{
  for (size_t i = 0; i < module.globals.size(); i++)
  {
    Bytes global = module.globals[i];
    if (module.standsElsewhere(i))
    {
      continue;
    }
    Reader in(global);
    out.span(in.bytes(2));
    uint32_t value;
    if (in.peek() == 0x23)
    {
      failed |= !placedValue(in, module, value);
      out.u8(0x41);
      out.sleb((int32_t)value);
      out.u8(0x0b);
    }
    else
    {
      failed |= !rewrite(in, &out, module);
    }
  }
}

void emitElements(Writer& out, Module& module, bool& failed)
{
  Reader in(module.sections[9]);
  for (uint32_t count = in.count(); count != 0 && !in.failed; count--)
  {
    // Only the form rasc and binaryen write: active, table 0, by index.
    if (in.u32() != 0)
    {
      failed = true;
      return;
    }
    out.leb(0);
    uint32_t slot;
    failed |= !placedValue(in, module, slot);
    out.u8(0x41);
    out.sleb((int32_t)slot);
    out.u8(0x0b);
    uint32_t functions = in.u32();
    out.leb(functions);
    // Within its own slots: slot 0 and every other module's are not its.
    failed |= slot < module.at[kSlots] ||
              (uint64_t)slot + functions >
                  (uint64_t)module.at[kSlots] + module.count[kSlots];
    for (; functions != 0 && !in.failed; functions--)
    {
      uint32_t index = in.u32();
      out.leb(
          index < module.functionMap.size() ? module.functionMap[index] : 0);
      failed |= index >= module.functionMap.size();
    }
  }
  failed |= in.failed;
}

// A function body, past its locals, where its code starts.
Reader codeOf(Bytes body)
{
  Reader function(body);
  for (uint32_t locals = function.u32(); locals != 0 && !function.failed;
       locals--)
  {
    function.u32();
    function.u8();
  }
  return function;
}

void emitCode(Writer& out, Module& module, Writer& body, bool& failed)
{
  for (size_t i = 0; i < module.bodies.size(); i++)
  {
    Bytes whole = module.bodies[i];
    if (!module.keeps((uint32_t)(module.imports.size() + i)))
    {
      continue;
    }
    Reader function = codeOf(whole);
    body.bytes.clear();
    body.range(whole.at, function.at);
    failed |= !rewrite(function, &body, module) || !function.done();
    out.leb(body.bytes.size());
    out.append(body);
  }
}

// The functions a module's element segments put in the table.
bool tableFunctions(Module& module, std::vector<uint32_t>& functions)
{
  Reader in(module.sections[9]);
  for (uint32_t count = in.count(); count != 0 && !in.failed; count--)
  {
    if (in.u32() != 0 || !rewrite(in, nullptr, module))
    {
      return false;
    }
    for (uint32_t entries = in.u32(); entries != 0 && !in.failed; entries--)
    {
      functions.push_back(in.u32());
    }
  }
  return !in.failed;
}

void emitData(Writer& out, Module& module, bool& failed)
{
  Reader in(module.sections[11]);
  for (uint32_t count = in.count(); count != 0 && !in.failed; count--)
  {
    uint32_t flags = in.u32();
    out.leb(flags);
    if (flags == 2)
    {
      out.leb(in.u32());
    }
    if (flags == 1)
    {
      Bytes bytes = in.name();
      out.leb(bytes.size);
      out.span(bytes);
      continue;
    }
    uint32_t address;
    failed |= !placedValue(in, module, address);
    Bytes bytes = in.name();
    out.u8(0x41);
    out.sleb((int32_t)address);
    out.u8(0x0b);
    out.leb(bytes.size);
    size_t copy = out.bytes.size();
    out.span(bytes);
    failed |= address < module.at[kAddresses] ||
              (uint64_t)address + bytes.size >
                  module.at[kAddresses] +
                      (uint64_t)module.count[kAddresses] * kPageBytes ||
              !module.placeWords(
                  address - module.at[kAddresses],
                  out.bytes.data() + copy,
                  bytes.size);
  }
  failed |= in.failed;
}

class Linker
{
public:
  bool link(
      Span<const uint8_t> program,
      Span<const WasmLibrary> libraries,
      std::vector<uint8_t>& out,
      std::string& error)
  {
    return parseAll(program, libraries, error) && place(error) &&
           resolve(error) && findLive(error) && emit(out, error);
  }

private:
  // The program first: its indices stay the lowest.
  std::vector<Module> m_modules;
  Writer m_types, m_imports, m_functions;
  uint32_t m_typeCount = 0;
  uint32_t m_importCount = 0;
  uint32_t m_functionCount = 0;
  uint32_t m_globalCount = 0;
  uint32_t m_elemCount = 0;
  uint32_t m_dataCount = 0;
  bool m_countsData = false;
  // The functions written for the program, in the order it imports them.
  std::vector<Written> m_dispatches;
  std::vector<uint32_t> m_dispatchTypes;
  // Per host call the linker joins, the modules that export it in the order
  // placed, and the function written over theirs.
  std::vector<uint32_t> m_joined[kJoinedCount];
  uint32_t m_joinedFunction[kJoinedCount] = {};
  // Functions reached whose calls are still to follow.
  std::vector<std::pair<uint32_t, uint32_t>> m_reached;

  // Whether a library is the build the program was compiled against.
  static bool pinned(
      const Module& program,
      const WasmLibrary& library,
      std::string& error)
  {
    for (size_t i = 0; i < program.libraries.size(); i++)
    {
      if (program.libraries[i] != library.name)
      {
        continue;
      }
      WasmModuleHash hash = wasmModuleHash(library.module);
      if (memcmp(hash.data(), program.pins[i].at, hash.size()) == 0)
      {
        return true;
      }
      error = "library " + library.name +
              " is another build than the one this file was compiled with";
      return false;
    }
    error = "library " + library.name + " is none this file was compiled with";
    return false;
  }

  bool parseAll(
      Span<const uint8_t> program,
      Span<const WasmLibrary> libraries,
      std::string& error)
  {
    m_modules.resize(libraries.size() + 1);
    if (!parse(Bytes{program.data(), program.size()}, m_modules[0], error))
    {
      return false;
    }
    for (size_t i = 0; i < libraries.size(); i++)
    {
      Module& module = m_modules[i + 1];
      module.name = libraries[i].name;
      if (!pinned(m_modules[0], libraries[i], error) ||
          !parse(
              Bytes{libraries[i].module.data(), libraries[i].module.size()},
              module,
              error))
      {
        return false;
      }
    }
    if (!m_modules[0].hasMemory)
    {
      error = "the program defines no memory";
      return false;
    }
    return true;
  }

  // Gives each module the next pages, table slots, type ids and lane
  // entries: the libraries in the order given, then the program above them
  // all.
  bool place(std::string& error)
  {
    // What each space holds so far. The first page is no module's, and
    // the type ids under 3 and slot 0 are the same in every module.
    uint64_t next[kSpaceCount] = {};
    next[kAddresses] = 1;
    next[kSlots] = 1;
    next[kTypeIds] = 3;
    for (size_t i = 1; i <= m_modules.size(); i++)
    {
      Module& module = m_modules[i % m_modules.size()];
      if (!module.movable)
      {
        error = "a module with no link section";
        return false;
      }
      // A module's memory and table count its pages and slots alone.
      module.count[kAddresses] = module.memoryMin;
      module.count[kSlots] = module.hasTable ? module.tableMin : 0;
      bool fits = true;
      for (int space = 0; space < kSpaceCount; space++)
      {
        module.at[space] = (uint32_t)next[space];
        next[space] += module.count[space];
        // Short of a memory's last page, so no module's address wraps.
        fits = fits &&
               next[space] < (space == kAddresses ? kMaxPages : UINT32_MAX);
      }
      if (!fits)
      {
        error = "the modules are too large to link";
        return false;
      }
      module.at[kAddresses] *= kPageBytes;
      uint32_t page = (uint32_t)next[kAddresses];
      uint32_t slot = (uint32_t)next[kSlots];
      module.memoryMin = page;
      module.tableMin = module.hasTable ? slot : 0;
      module.typeEnd = (uint32_t)next[kTypeIds];
      module.slotEnd = slot;
    }
    return true;
  }

  // The library a module imports by this name, 0 when it is none.
  size_t library(std::string_view name) const
  {
    for (size_t i = 1; i < m_modules.size(); i++)
    {
      if (m_modules[i].name == name)
      {
        return i;
      }
    }
    return 0;
  }

  // What another module or this linker provides; the rest stay imports.
  bool provided(const Module& module, std::string_view from) const
  {
    return library(from) != 0 ||
           from ==
               (&module == &m_modules[0] ? kVisitorModule : kCollectorModule);
  }

  // What the linked module exports: all the program does, and of a library
  // only what the runtime looks up by name. A library's other functions are
  // bound to the program's imports, so those the program never reaches go.
  bool exported(const Module& module, const Export& entry) const
  {
    // Globals are saved for a parallel call, which no module may make.
    if (m_joined[kParallelCall].empty() &&
        (entry.name == kJoinedNames[kSaveGlobals] ||
         entry.name == kJoinedNames[kLoadGlobals] ||
         entry.name == kGlobalBytes))
    {
      return false;
    }
    return entry.kind != kTable && !variable(entry, kHeldVariable) &&
           !variable(entry, kUsedVariable) &&
           (&module == &m_modules[0] ||
            (entry.kind != kMemory && entry.name.rfind("__rive", 0) == 0));
  }

  static bool variable(const Export& entry, std::string_view as)
  {
    return entry.kind == kGlobal && entry.name.rfind(as, 0) == 0;
  }

  // Lands each global a module names a library's variable by on the one
  // the library holds it in.
  bool bindVariables(std::string& error)
  {
    // By library and name, to where the global lands and its value type.
    std::unordered_map<std::string, std::pair<uint32_t, uint8_t>> held;
    for (const Module& module : m_modules)
    {
      for (const Export& entry : module.exports)
      {
        if (variable(entry, kHeldVariable) &&
            entry.index < module.globals.size() &&
            module.globalMap[entry.index] != kUnbound)
        {
          held.emplace(
              std::string(module.name) + '~' +
                  std::string(entry.name.substr(kHeldVariable.size())),
              std::make_pair(
                  module.globalMap[entry.index],
                  Reader(module.globals[entry.index]).u8()));
        }
      }
    }
    for (Module& module : m_modules)
    {
      for (const Export& entry : module.exports)
      {
        if (!variable(entry, kUsedVariable) ||
            entry.index >= module.globals.size())
        {
          continue;
        }
        std::string name(entry.name.substr(kUsedVariable.size()));
        auto found = held.find(name);
        if (found == held.end() ||
            found->second.second != Reader(module.globals[entry.index]).u8())
        {
          error = "no library holds the variable " + name;
          return false;
        }
        module.globalMap[entry.index] = found->second.first;
      }
    }
    return true;
  }

  // Where an earlier module's spill global stands for this one of a later
  // module, kUnbound when the global is the module's own.
  uint32_t spillGlobal(size_t m, uint32_t global) const
  {
    for (const char* name : kSpillGlobals)
    {
      const Export* own = m_modules[m].find(name, kGlobal);
      for (size_t e = 0; own != nullptr && own->index == global && e < m; e++)
      {
        const Export* first = m_modules[e].find(name, kGlobal);
        if (first != nullptr && first->index < m_modules[e].globalMap.size())
        {
          return m_modules[e].globalMap[first->index];
        }
      }
    }
    return kUnbound;
  }

  // What a module exports for a host call the linker joins.
  const Export* joined(const Module& module, Joined kind) const
  {
    const Export* found = module.find(kJoinedNames[kind], kFunction);
    return found != nullptr && module.hasType(found->index, kJoinedTypes[kind])
               ? found
               : nullptr;
  }

  // Whether several modules export a host call, so the linker writes it.
  // Without a parallel call none of them is one the host makes.
  bool joins(Joined kind) const
  {
    return m_joined[kind].size() > 1 && !m_joined[kParallelCall].empty();
  }

  // How many bytes a module's saved globals take, as its export says.
  uint32_t globalBytes(const Module& module) const
  {
    const Export* found = module.find(kGlobalBytes, kGlobal);
    if (found == nullptr || found->index >= module.globals.size())
    {
      return 0;
    }
    Reader in(module.globals[found->index]);
    in.bytes(2);
    return in.u8() == 0x41 ? (uint32_t)in.sleb() : 0;
  }

  // What a library exports for a function the linker writes.
  const Export* written(const Module& library, Written kind) const
  {
    const Export* found = library.find(kWrittenExports[kind], kFunction);
    return found != nullptr &&
                   library.hasType(found->index, kWrittenExportTypes[kind])
               ? found
               : nullptr;
  }

  // The slot of an import the linked module keeps, each written once.
  uint32_t outside(
      const Module& module,
      const Import& entry,
      std::unordered_map<std::string, uint32_t>& slots)
  {
    uint32_t type = module.typeMap[entry.type];
    std::string key = std::string(entry.module) + '\0' +
                      std::string(entry.name) + '\0' + std::to_string(type);
    auto found = slots.emplace(key, m_importCount);
    if (found.second)
    {
      m_imports.name(entry.module);
      m_imports.name(entry.name);
      m_imports.u8(kFunction);
      m_imports.leb(type);
      m_importCount++;
    }
    return found.first->second;
  }

  // What an import another module or the linker provides leads to.
  bool bind(size_t from, size_t index, Target& target, std::string& error)
  {
    const Module& module = m_modules[from];
    const Import& entry = module.imports[index];
    std::string name = std::string(entry.module) + "." +
                       std::string(entry.name);
    if (from == 0 && entry.module == kVisitorModule)
    {
      // Only the linker knows which libraries there are, and which owns
      // which type ids.
      int kind = 0;
      while (kind < kWrittenCount && entry.name != kWrittenNames[kind])
      {
        kind++;
      }
      if (kind == kWrittenCount ||
          !module.hasType((uint32_t)index, kWrittenTypes[kind]))
      {
        error = "the linker provides no " + name;
        return false;
      }
      target.kind = Target::kDispatch;
      target.index = (uint32_t)m_dispatches.size();
      m_dispatches.push_back((Written)kind);
      m_dispatchTypes.push_back(module.typeMap[entry.type]);
      return true;
    }
    // A library's function, or the program's collector for a library.
    size_t to = library(entry.module);
    const Export* found = m_modules[to].find(entry.name, kFunction);
    if (found == nullptr && to == 0 && entry.name.rfind("bind~", 0) == 0)
    {
      // SPIKE: a method the program does not override stays the library's.
      to = from;
      found = module.find(
          "impl~" + std::string(entry.name.substr(5)),
          kFunction);
    }
    const Module& other = m_modules[to];
    if (found == nullptr ||
        found->index >= other.imports.size() + other.functions.size())
    {
      error = "nothing exports " + name;
      return false;
    }
    if (other.typeMap[other.typeOf(found->index)] != module.typeMap[entry.type])
    {
      error = name + " has a different signature";
      return false;
    }
    target.kind = Target::kFunction;
    target.module = (uint32_t)to;
    target.index = found->index;
    return true;
  }

  // Merges the types and finds where every import leads.
  bool resolve(std::string& error)
  {
    // Types by their bytes, so a signature several modules use is one type.
    std::unordered_map<std::string_view, uint32_t> typeIndex;
    for (Module& module : m_modules)
    {
      for (Bytes type : module.types)
      {
        auto found = typeIndex.emplace(type.text(), m_typeCount);
        if (found.second)
        {
          m_types.span(type);
          m_typeCount++;
        }
        module.typeMap.push_back(found.first->second);
      }
      for (const Import& entry : module.imports)
      {
        if (entry.type >= module.typeMap.size())
        {
          error = "an import names no type";
          return false;
        }
      }
      for (uint32_t type : module.functions)
      {
        if (type >= module.typeMap.size())
        {
          error = "a function names no type";
          return false;
        }
      }
    }
    std::unordered_map<std::string, uint32_t> slots;
    for (size_t m = 0; m < m_modules.size(); m++)
    {
      Module& module = m_modules[m];
      for (size_t i = 0; i < module.imports.size(); i++)
      {
        Target target;
        if (!provided(module, module.imports[i].module))
        {
          target.index = outside(module, module.imports[i], slots);
        }
        else if (!bind(m, i, target, error))
        {
          return false;
        }
        module.targets.push_back(target);
      }
      module.globalBase = m_globalCount;
      std::vector<bool> used(module.globals.size());
      for (const Export& entry : module.exports)
      {
        if (variable(entry, kUsedVariable) && entry.index < used.size())
        {
          used[entry.index] = true;
        }
      }
      for (uint32_t g = 0; g < module.globals.size(); g++)
      {
        // A library's variable lands once every module's own globals have.
        uint32_t stands = used[g] ? kUnbound : spillGlobal(m, g);
        bool own = !used[g] && stands == kUnbound;
        module.globalMap.push_back(own ? m_globalCount++ : stands);
      }
      module.globalEnd = m_globalCount;
      module.elemBase = m_elemCount;
      module.dataBase = m_dataCount;
      m_elemCount += module.elemCount;
      m_dataCount += module.dataCount;
      m_countsData |= module.sections[12].size != 0;
    }
    if (!bindVariables(error))
    {
      return false;
    }
    for (int kind = 0; kind < kJoinedCount; kind++)
    {
      for (size_t i = 1; i <= m_modules.size(); i++)
      {
        uint32_t m = (uint32_t)(i % m_modules.size());
        if (joined(m_modules[m], (Joined)kind) != nullptr)
        {
          m_joined[kind].push_back(m);
        }
      }
    }
    return true;
  }

  void reach(uint32_t module, uint32_t function)
  {
    // A loop, as a crafted library chains imports deeper than the stack.
    for (;;)
    {
      Module& in = m_modules[module];
      if (function >= in.live.size() || in.live[function])
      {
        return;
      }
      in.live[function] = true;
      if (function >= in.imports.size())
      {
        m_reached.push_back({module, function});
        return;
      }
      const Target& target = in.targets[function];
      if (target.kind != Target::kFunction)
      {
        return;
      }
      module = target.module;
      function = target.index;
    }
  }

  // Marks every function the linked module can run, from what it exports,
  // starts with and holds in its table, then gives each its index: the
  // imports it keeps, each module's functions, then the linker's own.
  bool findLive(std::string& error)
  {
    std::vector<uint32_t> called;
    for (uint32_t m = 0; m < m_modules.size(); m++)
    {
      Module& module = m_modules[m];
      module.live.assign(
          module.imports.size() + module.functions.size(),
          false);
    }
    for (uint32_t m = 0; m < m_modules.size(); m++)
    {
      Module& module = m_modules[m];
      for (const Export& entry : module.exports)
      {
        if (entry.kind == kFunction && exported(module, entry))
        {
          reach(m, entry.index);
        }
      }
      called.clear();
      if (!tableFunctions(module, called))
      {
        error = "a section holds something this linker does not read";
        return false;
      }
      for (uint32_t function : called)
      {
        reach(m, function);
      }
      for (Written kind : m_dispatches)
      {
        const Export* called = m == 0 ? nullptr : written(module, kind);
        if (called != nullptr)
        {
          reach(m, called->index);
        }
      }
    }
    if (m_modules[0].hasStart)
    {
      reach(0, m_modules[0].start);
    }
    while (!m_reached.empty())
    {
      uint32_t m = m_reached.back().first;
      Module& module = m_modules[m];
      Reader function = codeOf(
          module.bodies[m_reached.back().second - module.imports.size()]);
      m_reached.pop_back();
      called.clear();
      module.callees = &called;
      bool walked = rewrite(function, nullptr, module);
      module.callees = nullptr;
      if (!walked)
      {
        error = "a section holds something this linker does not read";
        return false;
      }
      for (uint32_t callee : called)
      {
        reach(m, callee);
      }
    }

    m_functionCount = m_importCount;
    for (Module& module : m_modules)
    {
      module.functionMap.assign(module.live.size(), kUnbound);
      for (size_t f = 0; f < module.functions.size(); f++)
      {
        size_t function = module.imports.size() + f;
        if (module.live[function])
        {
          module.functionMap[function] = m_functionCount++;
          m_functions.leb(module.typeMap[module.functions[f]]);
        }
      }
    }
    uint32_t firstDispatch = m_functionCount;
    for (uint32_t type : m_dispatchTypes)
    {
      m_functions.leb(type);
      m_functionCount++;
    }
    for (int kind = 0; kind < kJoinedCount; kind++)
    {
      if (joins((Joined)kind))
      {
        const Module& first = m_modules[m_joined[kind][0]];
        m_functions.leb(
            first.typeMap[first.typeOf(joined(first, (Joined)kind)->index)]);
        m_joinedFunction[kind] = m_functionCount++;
      }
    }
    for (Module& module : m_modules)
    {
      for (uint32_t i = 0; i < module.imports.size(); i++)
      {
        module.functionMap[i] = indexOf(module.targets[i], firstDispatch);
      }
    }
    return true;
  }

  // The linked index an import's target has. An export that is itself an
  // import passes through to where that one leads.
  uint32_t indexOf(Target target, uint32_t firstDispatch) const
  {
    for (int hops = 0; hops < 8; hops++)
    {
      if (target.kind == Target::kOutside)
      {
        return target.index;
      }
      if (target.kind == Target::kDispatch)
      {
        return firstDispatch + target.index;
      }
      const Module& module = m_modules[target.module];
      if (target.index >= module.imports.size())
      {
        return module.functionMap[target.index];
      }
      target = module.targets[target.index];
    }
    return kUnbound;
  }

  // One call a function the linker writes makes.
  struct Call
  {
    uint32_t function = 0;
    // A ranged function makes it when its first parameter is under this.
    uint32_t end = 0;
    // What a function that passes a place adds to it.
    uint32_t offset = 0;
  };

  // The body of a function that calls each module's own. It passes its
  // parameters on from the first given. A ranged one makes only the first
  // call whose end its first parameter is under, or the last for what is
  // left: the modules sit in the order of what they own.
  void emitCalls(
      Writer& code,
      const std::vector<Call>& calls,
      uint32_t first,
      uint32_t parameters,
      bool ranged) const
  {
    Writer body;
    body.leb(0);
    for (size_t i = 0; i < calls.size(); i++)
    {
      const Call& call = calls[i];
      bool checked = ranged && i + 1 < calls.size();
      if (checked)
      {
        body.u8(0x20); // local.get
        body.leb(0);
        body.u8(0x41); // i32.const
        body.sleb(call.end);
        body.u8(0x49); // i32.lt_u
        body.u8(0x04); // if
        body.u8(0x40);
      }
      for (uint32_t local = first; local < parameters; local++)
      {
        body.u8(0x20);
        body.leb(local);
        if (call.offset != 0)
        {
          body.u8(0x41);
          body.sleb(call.offset);
          body.u8(0x6a); // i32.add
        }
      }
      body.u8(0x10); // call
      body.leb(call.function);
      if (checked)
      {
        body.u8(0x0f); // return
        body.u8(0x0b);
      }
    }
    body.u8(0x0b);
    code.leb(body.bytes.size());
    code.append(body);
  }

  // What the program calls to reach the libraries: the one that owns a type
  // id for an object's members, every one in the order placed for globals
  // and to start.
  bool emitDispatch(Writer& code, Written kind) const
  {
    bool members = kind == kVisitMembers;
    std::vector<Call> calls;
    for (size_t i = 1; i < m_modules.size(); i++)
    {
      const Module& library = m_modules[i];
      const Export* visit = written(library, kind);
      if (visit == nullptr)
      {
        return false;
      }
      calls.push_back({library.functionMap[visit->index], library.typeEnd, 0});
    }
    // Every parameter but the type id passes on.
    emitCalls(
        code,
        calls,
        members ? 1 : 0,
        (uint32_t)kWrittenTypes[kind][1],
        members);
    return true;
  }

  // What the host calls that several modules each export: a parallel part
  // runs in the module whose table slot its thunk is in, and each module
  // saves and loads its globals past those of the modules ahead of it.
  void emitJoined(Writer& code, Joined kind) const
  {
    std::vector<Call> calls;
    uint32_t offset = 0;
    for (uint32_t m : m_joined[kind])
    {
      const Module& module = m_modules[m];
      calls.push_back(
          {module.functionMap[joined(module, kind)->index],
           module.slotEnd,
           kind == kParallelCall ? 0 : offset});
      offset += (globalBytes(module) + 7) & ~7u;
    }
    emitCalls(
        code,
        calls,
        0,
        (uint32_t)kJoinedTypes[kind][1],
        kind == kParallelCall);
  }

  // The bytes every module's saved globals take, as emitJoined places them.
  uint32_t joinedGlobalBytes() const
  {
    uint32_t bytes = 0;
    for (uint32_t m : m_joined[kSaveGlobals])
    {
      bytes += (globalBytes(m_modules[m]) + 7) & ~7u;
    }
    return bytes;
  }

  // Whether the linker exports this under its name in the module's place:
  // a host call it joins, or a global another module's stands for.
  bool replaced(const Module& module, const Export& entry) const
  {
    if (entry.kind == kFunction)
    {
      for (int kind = 0; kind < kJoinedCount; kind++)
      {
        if (entry.name == kJoinedNames[kind] && joins((Joined)kind))
        {
          return true;
        }
      }
      return false;
    }
    return entry.kind == kGlobal && entry.index < module.globalMap.size() &&
           (module.standsElsewhere(entry.index) ||
            (entry.name == kGlobalBytes && joins(kSaveGlobals)));
  }

  uint32_t emitExports(Writer& exports, uint32_t& callState, bool& failed) const
  {
    uint32_t count = 0;
    std::unordered_set<std::string> names;
    for (const Module& module : m_modules)
    {
      for (const Export& entry : module.exports)
      {
        if (!exported(module, entry) || replaced(module, entry))
        {
          continue;
        }
        // A name already exported goes out with the library's after it, so
        // a host that looks exports up by how their names start, as it does
        // call state to put back after a trap, finds each module's.
        std::string name(entry.name);
        if (!names.insert(name).second)
        {
          name += "." + std::string(module.name);
          failed |= !names.insert(name).second;
        }
        uint32_t index = entry.index;
        if (entry.kind == kFunction)
        {
          failed |= index >= module.functionMap.size();
          index = failed ? 0 : module.functionMap[index];
        }
        else if (entry.kind == kGlobal)
        {
          failed |= index >= module.globalMap.size();
          index = failed ? 0 : module.globalMap[index];
          callState += name.rfind(kWasmCallState, 0) == 0;
        }
        exports.name(name);
        exports.u8(entry.kind);
        exports.leb(index);
        count++;
      }
    }
    for (int kind = 0; kind < kJoinedCount; kind++)
    {
      if (joins((Joined)kind))
      {
        exports.name(kJoinedNames[kind]);
        exports.u8(kFunction);
        exports.leb(m_joinedFunction[kind]);
        count++;
      }
    }
    if (joins(kSaveGlobals))
    {
      // The global written after every module's.
      exports.name(kGlobalBytes);
      exports.u8(kGlobal);
      exports.leb(m_globalCount);
      count++;
    }
    return count;
  }

  bool emit(std::vector<uint8_t>& out, std::string& error)
  {
    const Module& program = m_modules[0];
    bool failed = false;
    Writer globals, exports, elements, code, data, body;
    for (Module& module : m_modules)
    {
      emitGlobals(globals, module, failed);
    }
    uint32_t callState = 0;
    uint32_t exportCount = emitExports(exports, callState, failed);
    bool placed = true;
    for (Module& module : m_modules)
    {
      emitElements(elements, module, failed);
      emitCode(code, module, body, failed);
      emitData(data, module, failed);
      placed = placed && module.placed();
    }
    if (failed)
    {
      error = "a section holds something this linker does not read";
      return false;
    }
    if (callState > kWasmCallStateMax)
    {
      error = "the modules hold more call state than a host restores";
      return false;
    }
    if (!placed)
    {
      error = "a link section names a word no data segment holds";
      return false;
    }
    for (Written kind : m_dispatches)
    {
      if (!emitDispatch(code, kind))
      {
        error = std::string("a library lacks the ") + kWrittenExports[kind] +
                " the program calls";
        return false;
      }
    }
    for (int kind = 0; kind < kJoinedCount; kind++)
    {
      if (joins((Joined)kind))
      {
        emitJoined(code, (Joined)kind);
      }
    }
    uint32_t globalCount = m_globalCount;
    if (joins(kSaveGlobals))
    {
      globals.u8(0x7f);
      globals.u8(0);
      globals.u8(0x41);
      globals.sleb(joinedGlobalBytes());
      globals.u8(0x0b);
      globalCount++;
    }

    // One memory and one table, grown to hold every module.
    uint8_t memoryFlags = program.memoryFlags;
    uint32_t memoryMin = 0, memoryMax = program.memoryMax, tableMin = 0;
    for (const Module& module : m_modules)
    {
      memoryFlags |= module.memoryFlags & 3;
      memoryMin = module.memoryMin > memoryMin ? module.memoryMin : memoryMin;
      tableMin = module.tableMin > tableMin ? module.tableMin : tableMin;
      if ((program.memoryFlags & 1) == 0 && module.memoryMax > memoryMax)
      {
        memoryMax = module.memoryMax;
      }
    }

    if ((memoryFlags & 1) != 0 && memoryMin > memoryMax)
    {
      error = "the modules need more memory than they may grow to";
      return false;
    }

    out.assign(program.origin, program.origin + 8);
    m_types.section(out, 1, m_typeCount);
    m_imports.section(out, 2, m_importCount);
    m_functions.section(out, 3, m_functionCount - m_importCount);
    Writer table, memory, start, counted;
    if (tableMin != 0)
    {
      table.u8(0x70);
      table.limits(0, tableMin, 0);
      table.section(out, 4, 1);
    }
    memory.limits(memoryFlags, memoryMin, memoryMax);
    memory.section(out, 5, 1);
    globals.section(out, 6, globalCount);
    exports.section(out, 7, exportCount);
    if (program.hasStart)
    {
      start.leb(program.functionMap[program.start]);
      start.section(out, 8);
    }
    elements.section(out, 9, m_elemCount);
    if (m_countsData)
    {
      counted.leb(m_dataCount);
      counted.section(out, 12);
    }
    code.section(out, 10, m_functionCount - m_importCount);
    data.section(out, 11, m_dataCount);
    // Custom sections ride along, but for the two whose offsets and indices
    // moved and the site tables, which join. A library's are what it carries
    // for the runtime, its lane modules among them, in the order lane entries
    // were given out.
    for (size_t i = 1; i <= m_modules.size(); i++)
    {
      const Module& module = m_modules[i % m_modules.size()];
      for (Bytes custom : module.customs)
      {
        Reader in(custom);
        std::string_view name = in.name().text();
        if (name != kLinkSection && name != kSitesSection &&
            (&module == &program ? name != "name"
                                 : name.rfind("rive.", 0) == 0))
        {
          Writer copy;
          copy.span(custom);
          copy.section(out, 0);
        }
      }
    }
    return emitSites(out, error);
  }

  // Linked modules keep their frames on one stack and number the functions
  // apart in the order they were placed, so one table names them all.
  bool emitSites(std::vector<uint8_t>& out, std::string& error) const
  {
    Bytes stack;
    Writer files, functions;
    uint32_t fileCount = 0, functionCount = 0;
    for (size_t i = 1; i <= m_modules.size(); i++)
    {
      const Module& module = m_modules[i % m_modules.size()];
      const Bytes* custom = findCustom(module, kSitesSection);
      uint32_t owned = 0;
      if (custom != nullptr)
      {
        Reader in(*custom);
        in.name();
        // A version, the stack's two addresses and how many frames it holds.
        const uint8_t* from = in.at;
        for (int word = 0; word < 4; word++)
        {
          in.leb();
        }
        Bytes header{from, (size_t)(in.at - from)};
        if (stack.at == nullptr)
        {
          stack = header;
        }
        uint32_t firstFile = fileCount;
        for (uint32_t count = in.u32(); count != 0 && !in.failed; count--)
        {
          files.name(in.name().text());
          fileCount++;
        }
        owned = in.u32();
        for (uint32_t f = 0; f < owned && !in.failed; f++)
        {
          functions.name(in.name().text());
          functions.leb(in.leb() + firstFile);
        }
        functionCount += owned;
        if (in.failed || !in.done() || header.text() != stack.text())
        {
          error = "a module keeps trap frames this linker does not read";
          return false;
        }
      }
      if (owned != module.count[kSiteIds])
      {
        error = "a module names other trap frames than it counts";
        return false;
      }
    }
    if (stack.at != nullptr)
    {
      Writer joined;
      joined.name(kSitesSection);
      joined.span(stack);
      joined.leb(fileCount);
      joined.append(files);
      joined.leb(functionCount);
      joined.append(functions);
      joined.section(out, 0);
    }
    return true;
  }
};
} // namespace

WasmModuleHash wasmModuleHash(Span<const uint8_t> bytes)
{
  WasmModuleHash hash;
  hydro_hash_hash(
      hash.data(),
      hash.size(),
      bytes.data(),
      bytes.size(),
      "rivelink",
      nullptr);
  return hash;
}

bool wasmModuleIsLibrary(Span<const uint8_t> bytes)
{
  Module module;
  return readSections(Bytes{bytes.data(), bytes.size()}, module) &&
         readLinkSection(module) && module.library;
}

std::vector<WasmLibraryPin> wasmModuleLibraries(Span<const uint8_t> bytes)
{
  Module module;
  std::vector<WasmLibraryPin> libraries;
  if (readSections(Bytes{bytes.data(), bytes.size()}, module) &&
      readLinkSection(module))
  {
    for (size_t i = 0; i < module.libraries.size(); i++)
    {
      WasmLibraryPin pin;
      pin.name = module.libraries[i];
      memcpy(pin.hash.data(), module.pins[i].at, pin.hash.size());
      libraries.push_back(std::move(pin));
    }
  }
  return libraries;
}

bool wasmLibraryStamp(Span<const uint8_t> bytes, WasmLibraryStamp& stamp)
{
  Module module;
  if (!readSections(Bytes{bytes.data(), bytes.size()}, module) ||
      !readLinkSection(module) || !module.library)
  {
    return false;
  }
  stamp = module.stamp;
  return true;
}

std::vector<std::string> wasmLibraryExports(Span<const uint8_t> bytes)
{
  Module module;
  std::string error;
  std::vector<std::string> names;
  if (parse(Bytes{bytes.data(), bytes.size()}, module, error) && module.library)
  {
    for (const Export& entry : module.exports)
    {
      // Only a linked function's or variable's name holds the colon after
      // its file, or the tilde of what a library lists for the file's
      // compile.
      if ((entry.kind == kFunction || entry.kind == kGlobal) &&
          entry.name.find_first_of(":~") != std::string_view::npos)
      {
        names.emplace_back(entry.name);
      }
    }
  }
  return names;
}

std::vector<std::string> wasmLibraryNeeds(Span<const uint8_t> bytes)
{
  Module module;
  std::string error;
  std::vector<std::string> names;
  if (parse(Bytes{bytes.data(), bytes.size()}, module, error) && module.library)
  {
    for (const Import& entry : module.imports)
    {
      if (entry.module == kCollectorModule)
      {
        names.emplace_back(entry.name);
      }
    }
  }
  return names;
}

bool linkWasmModules(
    Span<const uint8_t> program,
    Span<const WasmLibrary> libraries,
    std::vector<uint8_t>& out,
    std::string& error)
{
  return Linker().link(program, libraries, out, error);
}

#ifdef WITH_RIVE_TOOLS
bool writeWasmLinkSection(
    Span<const uint8_t> source,
    const uint32_t counts[kWasmLinkBases],
    const std::vector<uint32_t> words[kWasmLinkBases],
    const WasmLibraryStamp* library,
    Span<const WasmLibraryPin> libraries,
    std::vector<uint8_t>& out,
    std::string& error)
{
  Bytes bytes{source.data(), source.size()};
  Module module;
  if (!parse(bytes, module, error))
  {
    return false;
  }
  Writer link;
  link.name(kLinkSection);
  link.leb(kWasmLinkVersion);
  link.leb(library != nullptr ? 1 : 0);
  if (library != nullptr)
  {
    link.leb(library->abi);
    link.leb(library->variant);
    link.span(Bytes{library->sources.data(), library->sources.size()});
  }
  for (int space = kTypeIds; space < kSpaceCount; space++)
  {
    link.leb(counts[space]);
  }
  for (int space = 0; space < kSpaceCount; space++)
  {
    link.leb(words[space].size());
    uint32_t last = 0;
    for (uint32_t word : words[space])
    {
      if (word < last)
      {
        error = "the words that follow a base are out of order";
        return false;
      }
      link.leb(word - last);
      last = word;
    }
  }
  link.leb(libraries.size());
  for (const WasmLibraryPin& pin : libraries)
  {
    link.name(pin.name);
    link.span(Bytes{pin.hash.data(), pin.hash.size()});
  }
  out.assign(bytes.at, bytes.at + bytes.size);
  link.section(out, 0);
  return true;
}
#endif
#endif
} // namespace rive
#endif
