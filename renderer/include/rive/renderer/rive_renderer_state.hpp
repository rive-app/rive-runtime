/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/gpu.hpp"
#include "rive/block_allocated_stack.hpp"
#include "rive/block_pool_allocator.hpp"

namespace rive::detail
{
struct RiveRendererState
{
  Mat2D matrix;
  size_t clipStackHeight = 0;
  AABB clipRect;
  Mat2D clipRectMatrix;
  IAABB clipRectPixelBounds;
  const gpu::ClipRectInverseMatrix* clipRectInverseMatrix = nullptr;
  // The context's clipEpoch() when clipRectInverseMatrix was made.
  uint32_t clipRectEpoch = 0;
  float modulatedOpacity = 1.0f;
  ColorInt modulatedColor = 0xFFFFFFFF;

  // The pixel bounds for all clipping (clip rects *and* clip paths),
  // which defaults to a maximally-large rectangle
  IAABB overallClipPixelBounds = IAABB::makeMaximal();
};

// How many of the above struct to allocate per block in the block allocator
constexpr auto RiveRendererStateBlockElementCount = 16;

// The size of a block to be allocated by the block pool allocator
constexpr auto RiveRendererStateStackBlockSize = BlockAllocatedStack<
    RiveRendererState,
    RiveRendererStateBlockElementCount>::BlockByteCount;

// The alignment requirement for the block pool allocator.
constexpr auto RiveRendererStateStackBlockAlignment = BlockAllocatedStack<
    RiveRendererState,
    RiveRendererStateBlockElementCount>::BlockAlignment;

// The allocator used to pool blocks for RiveRendererStates
using RiveRendererStatePoolAllocator = BlockPoolAllocator<
    RiveRendererStateStackBlockSize,
    RiveRendererStateStackBlockAlignment>;

} // namespace rive::detail