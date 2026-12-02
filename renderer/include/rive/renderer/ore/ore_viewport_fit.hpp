/*
 * Copyright 2026 Rive
 */

#pragma once

#include <cmath>
#include <cstdint>

namespace rive::ore
{
// Fits one axis of a viewport to a target, for a WebGPU implementation that
// rejects a viewport reaching past its target, which fails the whole command
// buffer. An overhang under a pixel, such as a size that was divided without
// rounding, is trimmed. Trimming more would visibly scale the content, and so
// would moving a negative origin, so those return false and the size is left
// alone. A negative size, which every WebGPU device rejects, is refused too.
inline bool fitViewportAxis(float origin, float* size, uint32_t targetSize)
{
  // Written so a NaN is refused.
  if (!(*size >= 0.0f))
    return false;
  // Doubles hold the sum of any two sizes a target can have without rounding
  // the overhang away. Written so a NaN is refused.
  const double target = targetSize;
  if (!(origin >= 0.0f) || !(double(origin) + *size < target + 1.0))
    return false;
  if (double(origin) + *size <= target)
    return true;
  // The origin itself is past the target.
  if (origin > target)
    return false;
  float fitted = static_cast<float>(target - origin);
  // Converting to float can round up, back past the target.
  if (double(origin) + fitted > target)
    fitted = std::nextafter(fitted, 0.0f);
  *size = fitted;
  return true;
}
} // namespace rive::ore
