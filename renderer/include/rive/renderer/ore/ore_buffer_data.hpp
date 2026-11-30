/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/refcnt.hpp"
#include "rive/renderer/ore/ore_pass.hpp"
#include "rive/renderer/ore/ore_types.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

namespace rive::ore
{

// The lowest and highest index a script has written to an index buffer, read
// as either width, kept beside the buffer so a draw is bounded before a
// driver reads its indices. They stand for every index written, so they
// bound every draw from the buffer, whichever range the draw reads.
class IndexBounds : public RefCnt<IndexBounds>
{
public:
  struct Reach
  {
    uint32_t lowest;
    uint32_t highest;
  };

  // Of a buffer of `size` bytes. One not `bounded`, whose device bounds its
  // draws itself, only counts its writes.
  IndexBounds(uint32_t size, bool bounded) : m_size(size), m_bounded(bounded) {}

  bool bounded() const { return m_bounded; }

  // What the indices written hold read as `format`.
  Reach reach(IndexFormat format) const { return m_reach[widthOf(format)]; }

  // Where the unbroken run of bytes a script wrote from `from` on ends,
  // `from` when it wrote none there. The rest holds what the device left.
  uint64_t writtenTo(uint64_t from) const
  {
    for (const Span& span : m_written)
    {
      if (span.from <= from && from < span.to)
        return span.to;
    }
    return from;
  }

  bool written(uint64_t from, uint64_t to) const
  {
    return writtenTo(from) >= to;
  }

  // Changes with every write.
  uint64_t version() const { return m_version; }

  // Call before the device takes the write, with bytes nothing else can
  // change before it does. False, with nothing changed, when its indices
  // fall outside what a held draw tolerates.
  bool write(const void* data, uint32_t size, uint32_t offset)
  {
    if (size == 0 || offset > m_size || size > m_size - offset)
      return true;
    if (!m_bounded)
    {
      m_version++;
      return true;
    }
    releaseFinished();
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    const Reach written[kWidths] = {
        scan<uint16_t>(bytes, size, offset),
        scan<uint32_t>(bytes, size, offset)};
    for (const Held& held : m_held)
    {
      const Reach& reach = written[held.width];
      if (reach.lowest < held.lowest || reach.highest > held.highest)
        return false;
    }
    for (int width = 0; width < kWidths; ++width)
    {
      // A write of the whole buffer leaves nothing older to bound.
      Reach& reach = m_reach[width];
      reach = size == m_size
                  ? written[width]
                  : Reach{
                        std::min(reach.lowest, written[width].lowest),
                        std::max(reach.highest, written[width].highest)};
    }
    noteWritten(offset, offset + size);
    m_version++;
    return true;
  }

  // Keeps every index read as `format` between `lowest` and `highest` until
  // `owner` releases them or `pass`, when given, finishes. A draw recorded
  // in a pass still open reads what a later write leaves, so a write past
  // them is refused.
  void hold(
      const void* owner,
      const Pass* pass,
      IndexFormat format,
      uint32_t lowest,
      uint32_t highest)
  {
    releaseFinished();
    const int width = widthOf(format);
    for (Held& held : m_held)
    {
      if (held.owner == owner && held.width == width)
      {
        held.lowest = std::max(held.lowest, lowest);
        held.highest = std::min(held.highest, highest);
        return;
      }
    }
    m_held.push_back({owner, pass, width, lowest, highest});
  }

  void release(const void* owner)
  {
    size_t kept = 0;
    for (const Held& held : m_held)
    {
      if (held.owner != owner)
        m_held[kept++] = held;
    }
    m_held.resize(kept);
  }

private:
  static constexpr int kWidths = 2;

  static int widthOf(IndexFormat format)
  {
    return format == IndexFormat::uint32 ? 1 : 0;
  }

  // The lowest and highest index of a write of `size` bytes at `offset`. An
  // index it only partly covers takes a value this cannot know, so any.
  template <typename Index>
  Reach scan(const uint8_t* bytes, uint32_t size, uint32_t offset) const
  {
    const uint64_t stride = sizeof(Index);
    const uint64_t end = uint64_t(offset) + size;
    const uint64_t first = (offset + stride - 1) / stride * stride;
    const uint64_t last = end / stride * stride;
    // The bytes past the buffer's last whole index are no index.
    const bool partial = offset % stride != 0 ||
                         (end % stride != 0 && last + stride <= m_size);
    if (partial)
      return {0, std::numeric_limits<Index>::max()};
    Index lowest = std::numeric_limits<Index>::max();
    Index highest = 0;
    for (uint64_t at = first; at < last; at += stride)
    {
      Index index;
      memcpy(&index, bytes + (at - offset), sizeof(Index));
      lowest = std::min(lowest, index);
      highest = std::max(highest, index);
    }
    return {lowest, highest};
  }

  // A pass that ended without its holder hearing holds nothing.
  void releaseFinished()
  {
    size_t kept = 0;
    for (const Held& held : m_held)
    {
      if (held.pass == nullptr || !held.pass->isFinished())
        m_held[kept++] = held;
    }
    m_held.resize(kept);
  }

  struct Span
  {
    uint32_t from;
    uint32_t to;
  };

  // Adds the bytes `from` to `to` to the spans written, joined with those
  // they touch. A span too many is not kept, which only refuses more.
  void noteWritten(uint32_t from, uint32_t to)
  {
    size_t kept = 0;
    for (const Span& span : m_written)
    {
      if (span.to < from || to < span.from)
      {
        m_written[kept++] = span;
        continue;
      }
      from = std::min(from, span.from);
      to = std::max(to, span.to);
    }
    m_written.resize(kept);
    if (m_written.size() < kMaxSpans)
      m_written.push_back({from, to});
  }

  struct Held
  {
    const void* owner;
    const Pass* pass;
    int width;
    uint32_t lowest;
    uint32_t highest;
  };

  static constexpr size_t kMaxSpans = 64;

  uint32_t m_size;
  bool m_bounded;
  // Nothing written yet, so nothing to widen from.
  Reach m_reach[kWidths] = {{UINT32_MAX, 0}, {UINT32_MAX, 0}};
  std::vector<Span> m_written;
  uint64_t m_version = 1;
  std::vector<Held> m_held;
};

// The bytes a script last wrote to a buffer of draw arguments no shader can
// write, kept beside it so an indirect draw from it is checked as it is made.
// The buffer is made from them, so one made without data is zeros.
class BufferData : public RefCnt<BufferData>
{
public:
  // The most one holds, so a script cannot size the host's copy.
  static constexpr uint32_t kMaxSize = 128u << 20;

  // Zeros, as the buffer is made. Null when they cannot be kept.
  static rcp<BufferData> make(uint32_t size)
  {
    if (size > kMaxSize)
      return nullptr;
    uint8_t* bytes = static_cast<uint8_t*>(calloc(size, 1));
    return bytes != nullptr ? rcp<BufferData>(new BufferData(bytes, size))
                            : nullptr;
  }

  ~BufferData() { free(m_bytes); }

  void write(const void* data, uint32_t size, uint32_t offset)
  {
    if (offset <= m_size && size <= m_size - offset)
      memcpy(m_bytes + offset, data, size);
  }

  const uint8_t* bytes() const { return m_bytes; }

private:
  BufferData(uint8_t* bytes, uint32_t size) : m_bytes(bytes), m_size(size) {}

  uint8_t* m_bytes;
  uint32_t m_size;
};

} // namespace rive::ore
