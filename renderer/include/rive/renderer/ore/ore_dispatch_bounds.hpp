/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/refcnt.hpp"
#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_compute_pipeline.hpp"

#include <cstdint>

namespace rive::ore
{

class Context;

// The compute pipeline of a one entry kernel baked as bare RSTB, and the
// layout of its group. Null, with `context`'s last error set, when it cannot
// be made.
rcp<ComputePipeline> makeKernel(
    Context& context,
    const uint8_t* rstb,
    uint32_t size,
    rcp<BindGroupLayout>* outLayout);

// Bounds an indirect dispatch's counts on a GPU whose API does not, as WebGPU
// does: a kernel over `scratch` zeroes them when any is past the limit.
struct DispatchBounds
{
  // Byte offsets in `scratch`: the three counts a backend copies in, the
  // three HLSL's num_workgroups reads, and the three to dispatch.
  static constexpr uint32_t kAsked = 0;
  static constexpr uint32_t kConstants = 16;
  static constexpr uint32_t kCounts = 28;
  static constexpr uint32_t kSize = 40;

  // False, with `context`'s last error set, when the kernel cannot be made.
  bool prepare(Context& context);

  rcp<ComputePipeline> pipeline;
  rcp<BindGroup> group;
  rcp<Buffer> scratch;
};

} // namespace rive::ore
