/*
 * Copyright 2026 Rive
 */

#pragma once

#include <cstdint>

namespace rive::ore
{

// WebGPU takes only 1 or 4 samples. Any other multisampled count rounds up
// to 4, for textures and pipelines alike, so they still match each other.
// Kept free of Dawn headers so unit tests can include it.
inline uint32_t oreSampleCountToWGPU(uint32_t sampleCount)
{
  return sampleCount > 1 ? 4 : 1;
}

} // namespace rive::ore
