/*
 * Copyright 2026 Rive
 */

// WebGPU accepts only 1 or 4 samples. Textures and pipelines both convert
// their sample count through oreSampleCountToWGPU, so a 2x target and its 2x
// pipeline both come out at 4 and still match.

#include "ore/wgpu/ore_sample_count_wgpu.hpp"

#include <catch.hpp>

using namespace rive::ore;

TEST_CASE("wgpu-sample-count-keeps-single-sample", "[ore-wgpu]")
{
  CHECK(oreSampleCountToWGPU(0) == 1);
  CHECK(oreSampleCountToWGPU(1) == 1);
}

TEST_CASE("wgpu-sample-count-rounds-msaa-to-four", "[ore-wgpu]")
{
  CHECK(oreSampleCountToWGPU(2) == 4);
  CHECK(oreSampleCountToWGPU(4) == 4);
  CHECK(oreSampleCountToWGPU(8) == 4);
}
