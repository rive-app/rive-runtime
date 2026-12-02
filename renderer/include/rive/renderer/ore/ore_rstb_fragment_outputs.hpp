#pragma once

#include "rive/renderer/ore/ore_rstb_entry_container.hpp"

#include <cstdint>
#include <string>
#include <vector>

// RSTB section 5: what each fragment entry point writes, by name, baked only
// for a file where one writes an integer. Wire:
// u8 n, n*{u16 len + name, u8 m, m*u8 output}.

namespace rive
{
namespace ore
{

static constexpr uint8_t kRstbFragmentOutputsTag = 5;

enum class FragmentOutputKind : uint8_t
{
  none,
  floating,
  sint,
  uint,
};

struct RstbFragmentOutputs
{
  std::string name;
  // By @location: the kind in the low four bits and the component count in
  // the high four.
  std::vector<uint8_t> outputs;

  FragmentOutputKind kind(uint32_t location) const
  {
    return location < outputs.size()
               ? static_cast<FragmentOutputKind>(outputs[location] & 0xF)
               : FragmentOutputKind::none;
  }

  uint32_t components(uint32_t location) const
  {
    return location < outputs.size() ? outputs[location] >> 4 : 0;
  }
};

// Empty on overflow.
inline std::vector<uint8_t> encodeFragmentOutputs(
    const std::vector<RstbFragmentOutputs>& entries)
{
  std::vector<uint8_t> out;
  if (entries.empty() || entries.size() > 255)
    return out;
  out.push_back(static_cast<uint8_t>(entries.size()));
  for (const RstbFragmentOutputs& e : entries)
  {
    if (e.outputs.size() > 255 || e.name.size() > 0xFFFF)
      return {};
    rstb_detail::putStr(out, e.name);
    out.push_back(static_cast<uint8_t>(e.outputs.size()));
    out.insert(out.end(), e.outputs.begin(), e.outputs.end());
  }
  return out;
}

inline bool decodeFragmentOutputs(
    const uint8_t* data,
    size_t size,
    std::vector<RstbFragmentOutputs>& out)
{
  out.clear();
  if (data == nullptr || size == 0)
    return false;
  const uint8_t* p = data;
  const uint8_t* end = data + size;
  const uint8_t count = *p++;
  // Whole or nothing, so a cut section never passes as a shorter one.
  std::vector<RstbFragmentOutputs> decoded;
  for (uint8_t i = 0; i < count; i++)
  {
    RstbFragmentOutputs e;
    if (!rstb_detail::getStr(p, end, e.name) || p == end)
      return false;
    const uint8_t outputs = *p++;
    if (static_cast<size_t>(end - p) < outputs)
      return false;
    e.outputs.assign(p, p + outputs);
    p += outputs;
    decoded.push_back(std::move(e));
  }
  out = std::move(decoded);
  return true;
}

} // namespace ore
} // namespace rive
