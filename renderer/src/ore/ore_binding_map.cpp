/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/ore/ore_binding_map.hpp"

#include <algorithm>
#include <cstring>

// BindingMap serialization (toBlob/fromBlob), sort/finalize, and lookup.
// All construction at runtime goes through `fromBlob` against an RSTB
// sidecar; the editor-side toolchain produces the blob via `toBlob`.

namespace rive::ore
{

namespace
{

// On-disk blob layout:
//
//   offset 0  [u8]  blob_version        (= kBlobVersion)
//          1  [u8]  allocator_version   (= kAllocatorVersion)
//          2  [u16] entry_size (LE)     (grows append-only)
//          4  [u32] entry_count (LE)
//          8  [u16] group_size (LE)     (grows append-only)
//         10  [u16] group_count (LE)
//         12  [entry_count * entry_size] entries
//            [group_count * group_size] group layout ids
//            [u8]  sized_count, then sized_count * {u8 group, u8 binding}
//
// The sized table is written only by a Metal bake that sizes an array, and
// readers from before it stop at the group table. A section added after it
// makes it written always, as a zero count when empty.
//
// Each group row (group_size = 9 bytes):
//
//          0  [u8]  group
//          1  [u64] layout_id (LE)
//
// The group table makes layout identity a build-time fact, not a runtime
// hash. Ids are backend scoped, since they cover native slots.
//
// Each entry (entry_size = 18 bytes, no trailing alignment):
//
//          0  [u8]  group
//          1  [u8]  binding
//          2  [u8]  kind (ResourceKind)
//          3  [u8]  stageMask
//          4  [u8]  backendSpace
//          5  [u16] backendSlot[0] (VS, LE)
//          7  [u16] backendSlot[1] (FS, LE)
//          9  [u16] backendSlot[2] (CS, LE)
//         11  [u8]  textureViewDim (TextureViewDim)
//         12  [u8]  textureSampleType (TextureSampleType)
//         13  [u8]  textureMultisampled (0 or 1)
//         14  [u32] minBindingSize (LE, buffers only, 0 = no minimum)
//
// Forward compat: a newer writer may emit entries larger than the current
// reader knows about by bumping entry_size. The reader skips the trailing
// unknown bytes per entry. New fields are always *appended* at the tail.
// Backward compat: a blob baked before minBindingSize (entry_size = 14)
// still parses, with no minimum on its UBOs.
// No reserved-for-future slots inside the known prefix, since entry_size
// already gives us self-describing append-only growth. Another
// blob_version or allocator_version is refused unless the map lists no entries.

constexpr size_t kBlobHeaderSize = 12;
// Up to entry_count, which every version has.
constexpr size_t kFirstHeaderSize = 8;
constexpr uint16_t kEntryWireSize = 18;
// Oldest entry layout the reader still accepts.
constexpr uint16_t kLegacyEntryWireSize = 14;
constexpr uint16_t kGroupWireSize = 9;
constexpr size_t kSizedWireSize = 2;

inline uint16_t readU16LE(const uint8_t* p)
{
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t readU32LE(const uint8_t* p)
{
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t readU64LE(const uint8_t* p)
{
  uint64_t v = 0;
  for (int i = 7; i >= 0; --i)
    v = (v << 8) | static_cast<uint64_t>(p[i]);
  return v;
}

#if defined(WITH_RIVE_TOOLS) || defined(RIVE_ORE_BINDING_MAP_TOOLS)
inline void writeU16LE(uint8_t* p, uint16_t v)
{
  p[0] = static_cast<uint8_t>(v & 0xFF);
  p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}

inline void writeU32LE(uint8_t* p, uint32_t v)
{
  p[0] = static_cast<uint8_t>(v & 0xFF);
  p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
  p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
  p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

inline void writeU64LE(uint8_t* p, uint64_t v)
{
  for (int i = 0; i < 8; ++i)
    p[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFF);
}
#endif

} // namespace

// Runtime API: fromBlob trusts its input to be sorted (toBlob iterates
// m_entries in canonical order). No sort on the hot path.
bool BindingMap::fromBlob(const uint8_t* data, size_t size, BindingMap* out)
{
  if (out == nullptr || data == nullptr)
    return false;
  out->m_entries.clear();
  out->m_groupLayouts.clear();
  out->m_sizedBindings.clear();
#if defined(WITH_RIVE_TOOLS) || defined(RIVE_ORE_BINDING_MAP_TOOLS)
  out->m_finalized = false;
#endif

  // Files published before these versions still draw where they bind nothing.
  if (size >= kFirstHeaderSize &&
      (data[0] != kBlobVersion || data[1] != kAllocatorVersion))
  {
#ifdef WITH_RIVE_TOOLS
    out->m_finalized = true;
#endif
    return readU32LE(&data[4]) == 0;
  }
  if (size < kBlobHeaderSize)
    return false;

  const uint16_t entrySize = readU16LE(&data[2]);
  const uint32_t entryCount = readU32LE(&data[4]);
  const uint16_t groupSize = readU16LE(&data[8]);
  const uint16_t groupCount = readU16LE(&data[10]);

  // Reject writers that emit fewer fields than the reader needs.
  // Larger entry_size is fine — trailing unknown bytes are skipped.
  if (entrySize < kLegacyEntryWireSize)
    return false;
  if (groupCount != 0 && groupSize < kGroupWireSize)
    return false;

  const size_t entryBytes = static_cast<size_t>(entryCount) * entrySize;
  const size_t groupBytes = static_cast<size_t>(groupCount) * groupSize;
  const size_t needed = kBlobHeaderSize + entryBytes + groupBytes;
  if (size < needed)
    return false;
  const size_t sizedCount = size > needed ? data[needed] : 0;
  if (size > needed && size - needed < 1 + sizedCount * kSizedWireSize)
    return false;

  out->m_entries.reserve(entryCount);
  const uint8_t* p = data + kBlobHeaderSize;
  for (uint32_t i = 0; i < entryCount; ++i)
  {
    Entry e{};
    e.group = p[0];
    e.binding = p[1];
    e.kind = static_cast<ResourceKind>(p[2]);
    e.stageMask = p[3];
    e.backendSpace = p[4];
    e.backendSlot[0] = readU16LE(&p[5]);
    e.backendSlot[1] = readU16LE(&p[7]);
    e.backendSlot[2] = readU16LE(&p[9]);
    e.textureViewDim = static_cast<TextureViewDim>(p[11]);
    e.textureSampleType = static_cast<TextureSampleType>(p[12]);
    e.textureMultisampled = (p[13] != 0);
    if (entrySize >= kEntryWireSize)
      e.minBindingSize = readU32LE(&p[14]);
    // bytes [kEntryWireSize..entrySize] are future-version fields — skip.
    out->m_entries.push_back(e);
    p += entrySize;
  }

  out->m_groupLayouts.reserve(groupCount);
  for (uint16_t i = 0; i < groupCount; ++i)
  {
    GroupLayout g{};
    g.group = p[0];
    g.layoutId = readU64LE(&p[1]);
    out->m_groupLayouts.push_back(g);
    p += groupSize;
  }

  out->m_sizedBindings.reserve(sizedCount);
  for (size_t i = 0; i < sizedCount; ++i)
  {
    const uint8_t* sized = p + 1 + i * kSizedWireSize;
    out->m_sizedBindings.push_back({sized[0], sized[1]});
  }
#if defined(WITH_RIVE_TOOLS) || defined(RIVE_ORE_BINDING_MAP_TOOLS)
  // Flip the finalized flag so tooling-build lookups satisfy their assert.
  // The blob is already sorted by construction; no std::sort call.
  out->m_finalized = true;
#endif
  return true;
}

static bool sameBinding(const BindingMap::Entry& a, const BindingMap::Entry& b)
{
  return a.group == b.group && a.binding == b.binding;
}

static bool isSampler(ResourceKind kind)
{
  return kind == ResourceKind::Sampler ||
         kind == ResourceKind::ComparisonSampler;
}

static bool isInteger(TextureSampleType type)
{
  return type == TextureSampleType::Sint || type == TextureSampleType::Uint;
}

// False where validateLayoutsAgainstBindingMap refuses one of the two
// against any layout entry that takes the other.
static bool oneLayoutEntryTakesBoth(
    const BindingMap::Entry& a,
    const BindingMap::Entry& b)
{
  if (a.kind != b.kind)
    return isSampler(a.kind) && isSampler(b.kind);
  if (a.kind == ResourceKind::StorageTexture &&
      a.minBindingSize != b.minBindingSize)
    return false;
  if ((a.textureViewDim != b.textureViewDim ||
       a.textureMultisampled != b.textureMultisampled) &&
      a.textureViewDim != TextureViewDim::Undefined &&
      b.textureViewDim != TextureViewDim::Undefined)
    return false;
  return a.textureSampleType == b.textureSampleType ||
         a.textureSampleType == TextureSampleType::Undefined ||
         b.textureSampleType == TextureSampleType::Undefined ||
         !(isInteger(a.textureSampleType) || isInteger(b.textureSampleType));
}

void BindingMap::replaceStage(
    const BindingMap& other,
    Stage stage,
    StageRows rows)
{
  const size_t slotIndex = static_cast<size_t>(stage);
  const uint8_t stageBit = static_cast<uint8_t>(1u << slotIndex);

  // Drop what this map said about the stage, then keep only the rows some
  // other stage still needs.
  for (Entry& e : m_entries)
  {
    e.stageMask &= static_cast<uint8_t>(~stageBit);
    e.backendSlot[slotIndex] = kAbsent;
  }
  m_entries.erase(
      std::remove_if(
          m_entries.begin(),
          m_entries.end(),
          [](const Entry& e) { return e.stageMask == 0; }),
      m_entries.end());

  for (size_t i = 0; i < other.size(); ++i)
  {
    const Entry& src = other.at(i);
    if ((src.stageMask & stageBit) == 0)
      continue;
    auto it = std::lower_bound(
        m_entries.begin(),
        m_entries.end(),
        std::pair<uint32_t, uint32_t>{src.group, src.binding},
        [](const Entry& e, const std::pair<uint32_t, uint32_t>& key) {
          return std::pair<uint32_t, uint32_t>{e.group, e.binding} < key;
        });
    // A stage reading what the row's layout entry cannot take keeps a row of
    // its own, for the pipeline's layout check to refuse.
    while (rows == StageRows::perResource && it != m_entries.end() &&
           sameBinding(*it, src) && !oneLayoutEntryTakesBoth(*it, src))
    {
      ++it;
    }
    if (it != m_entries.end() && sameBinding(*it, src))
    {
      it->stageMask |= stageBit;
      it->backendSlot[slotIndex] = src.backendSlot[slotIndex];
      // The other stage may have declared a texture without reflecting
      // its shape, so fill from whichever module knows it.
      if (it->textureViewDim == TextureViewDim::Undefined)
        it->textureViewDim = src.textureViewDim;
      if (it->textureSampleType == TextureSampleType::Undefined)
        it->textureSampleType = src.textureSampleType;
      it->textureMultisampled |= src.textureMultisampled;
      // Both stages name one block, so the larger claim wins.
      it->minBindingSize = std::max(it->minBindingSize, src.minBindingSize);
      continue;
    }
    Entry e = src;
    e.stageMask = stageBit;
    for (size_t s = 0; s < 3; ++s)
    {
      if (s != slotIndex)
        e.backendSlot[s] = kAbsent;
    }
    m_entries.insert(it, e);
  }

  m_groupLayouts.clear();
#if defined(WITH_RIVE_TOOLS) || defined(RIVE_ORE_BINDING_MAP_TOOLS)
  // Insertion held the sort, so lookups stay legal without a finalize.
  m_finalized = true;
#endif
}

void BindingMap::clampToStage(Stage stage)
{
  const size_t slotIndex = static_cast<size_t>(stage);
  const uint8_t stageBit = static_cast<uint8_t>(1u << slotIndex);
  narrow(
      [&](const Entry& e, uint32_t) { return (e.stageMask & stageBit) != 0; });
  for (Entry& e : m_entries)
  {
    e.stageMask = stageBit;
    for (size_t s = 0; s < 3; ++s)
    {
      if (s != slotIndex)
        e.backendSlot[s] = kAbsent;
    }
  }
  for (GroupLayout& g : m_groupLayouts)
  {
    if (g.layoutId == kNoLayoutId)
      continue;
    g.layoutId = (g.layoutId ^ (0x10000u | stageBit)) * 0x100000001b3ull;
    if (g.layoutId == kNoLayoutId)
      g.layoutId = 1;
  }
}

void BindingMap::dropStorageStage(Stage stage)
{
  const size_t slotIndex = static_cast<size_t>(stage);
  const uint8_t stageBit = static_cast<uint8_t>(1u << slotIndex);
  std::vector<uint8_t> changed;
  for (Entry& e : m_entries)
  {
    // Other kinds keep theirs, as an older bake shows them to every stage.
    const bool storage = e.kind == ResourceKind::StorageBufferRO ||
                         e.kind == ResourceKind::StorageBufferRW ||
                         e.kind == ResourceKind::StorageTexture;
    if (!storage || (e.stageMask & stageBit) == 0 || e.stageMask == stageBit)
      continue;
    e.stageMask &= static_cast<uint8_t>(~stageBit);
    e.backendSlot[slotIndex] = kAbsent;
    if (std::find(changed.begin(), changed.end(), e.group) == changed.end())
      changed.push_back(e.group);
  }
  for (GroupLayout& g : m_groupLayouts)
  {
    if (g.layoutId == kNoLayoutId ||
        std::find(changed.begin(), changed.end(), g.group) == changed.end())
      continue;
    g.layoutId = (g.layoutId ^ (0x20000u | stageBit)) * 0x100000001b3ull;
    if (g.layoutId == kNoLayoutId)
      g.layoutId = 1;
  }
}

static bool readByAStage(const BindingMap::Entry& e)
{
  for (uint16_t slot : e.backendSlot)
  {
    if (slot != BindingMap::kAbsent)
      return true;
  }
  return false;
}

void BindingMap::renumber(ResourceKind kind)
{
  uint16_t next = 0;
  uint16_t number = 0;
  const Entry* previous = nullptr;
  for (Entry& e : m_entries)
  {
    if (e.kind != kind || !readByAStage(e))
      continue;
    // Entries on one binding share its number.
    if (previous == nullptr || previous->group != e.group ||
        previous->binding != e.binding)
      number = next++;
    for (uint16_t& slot : e.backendSlot)
    {
      if (slot != kAbsent)
        slot = number;
    }
    previous = &e;
  }
  m_groupLayouts.clear();
}

const BindingMap::Entry* BindingMap::entryAtSlot(
    ResourceKind kind,
    uint16_t slot) const
{
  for (const Entry& e : m_entries)
  {
    if (e.kind == kind &&
        std::find(std::begin(e.backendSlot), std::end(e.backendSlot), slot) !=
            std::end(e.backendSlot))
      return &e;
  }
  return nullptr;
}

// True when one layout entry can describe both; block size may differ.
static bool sameResource(const BindingMap::Entry& a, const BindingMap::Entry& b)
{
  // A storage texture keeps its format where a buffer keeps its size.
  return a.kind == b.kind && a.textureViewDim == b.textureViewDim &&
         a.textureSampleType == b.textureSampleType &&
         a.textureMultisampled == b.textureMultisampled &&
         (a.kind != ResourceKind::StorageTexture ||
          a.minBindingSize == b.minBindingSize);
}

const BindingMap::Entry* BindingMap::sharedBindingConflict(uint32_t group) const
{
  for (size_t i = 1; i < m_entries.size(); ++i)
  {
    const Entry& e = m_entries[i];
    if (e.group == group && !sameResource(e, m_entries[i - rowAt(i)]))
      return &e;
  }
  return nullptr;
}

void BindingMap::foldSharedBindings()
{
  if (std::adjacent_find(m_entries.begin(), m_entries.end(), sameBinding) ==
      m_entries.end())
    return;
  std::vector<Entry> folded;
  folded.reserve(m_entries.size());
  for (size_t i = 0; i < m_entries.size();)
  {
    Entry first = m_entries[i];
    bool folds = true;
    size_t end = i + 1;
    for (; end < m_entries.size() && sameBinding(m_entries[end], first); ++end)
    {
      folds = folds && sameResource(m_entries[end], first);
      first.minBindingSize = std::max(
          first.minBindingSize,
          m_entries[end].minBindingSize);
    }
    if (!folds || end == i + 1)
    {
      folded.insert(
          folded.end(),
          m_entries.begin() + i,
          m_entries.begin() + end);
    }
    else
    {
      folded.push_back(first);
      // The baked layout id no longer describes the group.
      for (GroupLayout& g : m_groupLayouts)
      {
        if (g.group == first.group)
          g.layoutId = kNoLayoutId;
      }
    }
    i = end;
  }
  m_entries = std::move(folded);
}

#if defined(WITH_RIVE_TOOLS) || defined(RIVE_ORE_BINDING_MAP_TOOLS)

std::vector<uint8_t> BindingMap::toBlob() const
{
  std::vector<uint8_t> blob(
      kBlobHeaderSize + m_entries.size() * kEntryWireSize +
      m_groupLayouts.size() * kGroupWireSize);
  blob[0] = kBlobVersion;
  blob[1] = kAllocatorVersion;
  writeU16LE(&blob[2], kEntryWireSize);
  writeU32LE(&blob[4], static_cast<uint32_t>(m_entries.size()));
  writeU16LE(&blob[8], kGroupWireSize);
  writeU16LE(&blob[10], static_cast<uint16_t>(m_groupLayouts.size()));

  uint8_t* p = blob.data() + kBlobHeaderSize;
  for (const Entry& e : m_entries)
  {
    p[0] = e.group;
    p[1] = e.binding;
    p[2] = static_cast<uint8_t>(e.kind);
    p[3] = e.stageMask;
    p[4] = e.backendSpace;
    writeU16LE(&p[5], e.backendSlot[0]);
    writeU16LE(&p[7], e.backendSlot[1]);
    writeU16LE(&p[9], e.backendSlot[2]);
    p[11] = static_cast<uint8_t>(e.textureViewDim);
    p[12] = static_cast<uint8_t>(e.textureSampleType);
    p[13] = e.textureMultisampled ? 1u : 0u;
    writeU32LE(&p[14], e.minBindingSize);
    p += kEntryWireSize;
  }

  for (const GroupLayout& g : m_groupLayouts)
  {
    p[0] = g.group;
    writeU64LE(&p[1], g.layoutId);
    p += kGroupWireSize;
  }

  if (!m_sizedBindings.empty())
  {
    assert(m_sizedBindings.size() <= UINT8_MAX);
    blob.push_back(static_cast<uint8_t>(m_sizedBindings.size()));
    for (const SizedBinding& sized : m_sizedBindings)
    {
      blob.push_back(sized.group);
      blob.push_back(sized.binding);
    }
  }
  return blob;
}

void BindingMap::computeLayoutIds()
{
  // A serialized field left out of the hash makes two different layouts
  // collide on one id, and misbind at draw time.
  static_assert(
      kEntryWireSize == 18,
      "Entry grew, hash the new field below before bumping");

  assert(m_finalized && "BindingMap::computeLayoutIds before finalize");
  m_groupLayouts.clear();

  // FNV-1a 64, fed little-endian so ids match across baking hosts.
  constexpr uint64_t kOffsetBasis = 0xcbf29ce484222325ull;
  constexpr uint64_t kPrime = 0x100000001b3ull;
  auto mix = [](uint64_t h, uint8_t b) { return (h ^ b) * kPrime; };
  auto mix16 = [&mix](uint64_t h, uint16_t v) {
    h = mix(h, static_cast<uint8_t>(v & 0xFF));
    return mix(h, static_cast<uint8_t>((v >> 8) & 0xFF));
  };
  auto mix32 = [&mix16](uint64_t h, uint32_t v) {
    h = mix16(h, static_cast<uint16_t>(v & 0xFFFF));
    return mix16(h, static_cast<uint16_t>((v >> 16) & 0xFFFF));
  };

  for (size_t i = 0; i < m_entries.size();)
  {
    const uint8_t group = m_entries[i].group;
    uint64_t h = mix(kOffsetBasis, group);
    size_t j = i;
    for (; j < m_entries.size() && m_entries[j].group == group; ++j)
    {
      const Entry& e = m_entries[j];
      h = mix(h, e.binding);
      h = mix(h, static_cast<uint8_t>(e.kind));
      h = mix(h, e.stageMask);
      h = mix16(h, e.backendSlot[0]);
      h = mix16(h, e.backendSlot[1]);
      h = mix16(h, e.backendSlot[2]);
      h = mix(h, static_cast<uint8_t>(e.textureViewDim));
      h = mix(h, static_cast<uint8_t>(e.textureSampleType));
      h = mix(h, e.textureMultisampled ? 1u : 0u);
      h = mix32(h, e.minBindingSize);
    }
    // 0 is the "no baked id" sentinel, so never hand it out.
    m_groupLayouts.push_back({group, h == kNoLayoutId ? 1ull : h});
    i = j;
  }
}

void BindingMap::finalize()
{
  // Stable: rows are indexed by the order of entries sharing a binding.
  std::stable_sort(
      m_entries.begin(),
      m_entries.end(),
      [](const Entry& a, const Entry& b) {
        if (a.group != b.group)
          return a.group < b.group;
        return a.binding < b.binding;
      });
  m_finalized = true;
}

#endif // WITH_RIVE_TOOLS

static bool samplerPairsDepthOnly(
    const BindingMap& bm,
    const std::vector<TextureSamplerPair>* const (&pairSets)[2],
    uint32_t groupIndex,
    uint32_t binding)
{
  bool paired = false;
  for (const std::vector<TextureSamplerPair>* pairs : pairSets)
  {
    if (pairs == nullptr)
      continue;
    for (const TextureSamplerPair& p : *pairs)
    {
      if (p.samplerGroup != groupIndex || p.samplerBinding != binding)
        continue;
      const BindingMap::Entry* tex = bm.lookupEntry(
          p.textureGroup,
          p.textureBinding);
      // A pair whose texture a narrowed map left out belongs to
      // another entry point.
      if (tex == nullptr)
        continue;
      if (tex->textureSampleType != TextureSampleType::Depth)
        return false;
      paired = true;
    }
  }
  return paired;
}

std::vector<uint32_t> depthOnlySamplerBindings(
    const BindingMap& bm,
    const std::vector<TextureSamplerPair>* vertexPairs,
    const std::vector<TextureSamplerPair>* fragmentPairs,
    uint32_t groupIndex)
{
  const std::vector<TextureSamplerPair>* pairSets[2] = {
      vertexPairs,
      fragmentPairs};
  std::vector<uint32_t> bindings;
  for (size_t i = 0; i < bm.size(); ++i)
  {
    const BindingMap::Entry& e = bm.at(i);
    if (e.group == groupIndex && e.kind == ResourceKind::Sampler &&
        samplerPairsDepthOnly(bm, pairSets, groupIndex, e.binding))
      bindings.push_back(e.binding);
  }
  return bindings;
}

std::vector<uint32_t> unsampledFloatTextureBindings(
    const BindingMap& bm,
    const std::vector<TextureSamplerPair>* vertexPairs,
    const std::vector<TextureSamplerPair>* fragmentPairs,
    uint32_t groupIndex)
{
  std::vector<uint32_t> bindings;
  // No pair source means the pairings are unknown, not absent.
  if (vertexPairs == nullptr && fragmentPairs == nullptr)
    return bindings;
  auto sampled = [&](uint32_t binding) {
    for (const std::vector<TextureSamplerPair>* pairs :
         {vertexPairs, fragmentPairs})
    {
      if (pairs == nullptr)
        continue;
      for (const TextureSamplerPair& p : *pairs)
      {
        if (p.textureGroup == groupIndex && p.textureBinding == binding &&
            bm.lookupEntry(p.samplerGroup, p.samplerBinding) != nullptr)
          return true;
      }
    }
    return false;
  };
  for (size_t i = 0; i < bm.size(); ++i)
  {
    const BindingMap::Entry& e = bm.at(i);
    if (e.group == groupIndex && e.kind == ResourceKind::SampledTexture &&
        e.textureSampleType == TextureSampleType::Float && !sampled(e.binding))
      bindings.push_back(e.binding);
  }
  return bindings;
}

std::vector<TextureSamplerPair> filteringSamplerConflicts(
    const BindingMap& bm,
    const std::vector<TextureSamplerPair>* vertexPairs,
    const std::vector<TextureSamplerPair>* fragmentPairs)
{
  const std::vector<TextureSamplerPair>* pairSets[2] = {
      vertexPairs,
      fragmentPairs};
  std::vector<TextureSamplerPair> conflicts;
  for (const std::vector<TextureSamplerPair>* pairs : pairSets)
  {
    if (pairs == nullptr)
      continue;
    for (const TextureSamplerPair& p : *pairs)
    {
      const BindingMap::Entry* sampler = bm.lookupEntry(
          p.samplerGroup,
          p.samplerBinding);
      const BindingMap::Entry* tex = bm.lookupEntry(
          p.textureGroup,
          p.textureBinding);
      if (sampler == nullptr || tex == nullptr ||
          sampler->kind != ResourceKind::Sampler ||
          (tex->textureSampleType != TextureSampleType::Depth &&
           tex->textureSampleType != TextureSampleType::UnfilterableFloat) ||
          samplerPairsDepthOnly(bm, pairSets, p.samplerGroup, p.samplerBinding))
        continue;
      if (std::find(conflicts.begin(), conflicts.end(), p) == conflicts.end())
        conflicts.push_back(p);
    }
  }
  return conflicts;
}

} // namespace rive::ore
