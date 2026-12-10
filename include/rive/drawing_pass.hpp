#ifndef _RIVE_DRAWING_PASS_HPP_
#define _RIVE_DRAWING_PASS_HPP_

#include <atomic>
#include <cstdint>

namespace rive
{
// A drawable's drawing pass orders it globally: the scene draws every pass
// in ascending order, each pass in the usual draw order, across nested
// artboards. A pass set is a bit mask, one bit per pass.
namespace drawing_pass
{
// Drawable::drawingPass's initial value: inherit the nearest ancestor's pass.
constexpr int16_t autoValue = -32768;
constexpr int8_t min = -16;
constexpr int8_t max = 15;
// The filter of an artboard drawing every pass, in pass order.
constexpr int8_t none = INT8_MIN;

inline int8_t clamp(int16_t value)
{
  return (int8_t)(value < min ? min : value > max ? max : value);
}

inline uint32_t bit(int8_t pass) { return 1u << (pass - min); }

// Whether a set holds more than one pass, i.e. drawing it needs ordering.
inline bool multiple(uint32_t passes) { return (passes & (passes - 1)) != 0; }

// The lowest pass in a non-empty set.
inline int8_t lowest(uint32_t passes)
{
  int8_t pass = min;
  for (; (passes & 1u) == 0; passes >>= 1)
  {
    pass++;
  }
  return pass;
}

// The highest pass in a non-empty set.
inline int8_t highest(uint32_t passes)
{
  int8_t pass = max;
  for (; (passes & bit(max)) == 0; passes <<= 1)
  {
    pass--;
  }
  return pass;
}

// Set once any component resolves to a pass other than 0. Until then no
// artboard keeps a pass set, so a file that never uses passes pays nothing.
// Never cleared; only ever goes false to true, so relaxed is enough.
extern std::atomic<bool> s_used;
inline bool used() { return s_used.load(std::memory_order_relaxed); }
inline void markUsed() { s_used.store(true, std::memory_order_relaxed); }
} // namespace drawing_pass
} // namespace rive

#endif
