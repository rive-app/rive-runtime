/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/refcnt.hpp"
#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_compute_pipeline.hpp"
#include "rive/renderer/ore/ore_types.hpp"

#include <cstdint>
#include <vector>

namespace rive::ore
{
class Context;
class Pass;

// What the buffers set for a draw hold, in the kernel's words.
struct DrawLimits
{
  static constexpr uint32_t kUnbounded = UINT32_MAX;

  uint32_t indexed = 0;
  // Vertices a plain draw may read, or indices an indexed one may.
  uint32_t held = kUnbounded;
  uint32_t instances = kUnbounded;
  // The lowest and highest index bound, and the vertices they may reach.
  uint32_t lowest = 0;
  uint32_t highest = 0;
  uint32_t vertices = kUnbounded;
};

// The indices set for a draw, of a buffer a shader may have written.
struct IndexRange
{
  Buffer* buffer = nullptr;
  IndexFormat format = IndexFormat::uint16;
  // Counted in indices from the buffer's start.
  uint32_t first = 0;
  uint32_t count = 0;
};

// Bounds a draw whose arguments or indices a shader may have written: a
// kernel copies them to scratch the draw reads, zeroed when out of bounds.
class IndirectDrawBounds
{
public:
  struct Checked
  {
    Buffer* buffer = nullptr;
    uint32_t offset = 0;
  };

  // What a draw reads in place of indices a shader may have written.
  struct Clamped
  {
    Checked arguments;
    Buffer* indices = nullptr;
  };

  // Where `pass` reads the arguments at `offset` of `args` once checked. The
  // place holds zeros until `flush` runs the kernel. A null buffer, with
  // `context`'s last error set, when the check cannot be made.
  Checked reserve(
      Context& context,
      const Pass* pass,
      Buffer* args,
      uint32_t offset,
      const DrawLimits& limits);

  // As reserve, with `indices` copied too, each kept to a vertex `limits`
  // holds. `given` are a script's arguments, or null for those in `args`.
  Clamped reserveIndexed(
      Context& context,
      const Pass* pass,
      const IndexRange& indices,
      Buffer* args,
      uint32_t offset,
      const uint32_t* given,
      const DrawLimits& limits);

  // Runs the kernel over what `pass` reserved, in a compute pass a recorder
  // lands ahead of it and after every pass begun inside it. Call as `pass`
  // finishes, while it is still open.
  void flush(Context& context, const Pass* pass);

  // Places start over, and a buffer no draw read this frame is let go.
  void resetFrame();

private:
  static constexpr uint32_t kWords = 5;
  // Draws one scratch buffer holds. A frame with more takes another.
  static constexpr uint32_t kSlots = 256;
  // Words of indices one scratch buffer holds, unless a draw reads more.
  static constexpr uint32_t kIndexWords = 1 << 16;
  // Words in each kernel's Limits, and the most buffers a group binds.
  static constexpr uint32_t kCheckWords = 8;
  static constexpr uint32_t kClampWords = 16;
  static constexpr uint32_t kGroupBuffers = 4;

  struct Kernel
  {
    rcp<ComputePipeline> pipeline;
    rcp<BindGroupLayout> layout;
    rcp<Buffer> limits;
  };

  // The baked kernel that is `kernel`, whose Limits is `limitWords` long.
  bool prepare(Context& context, Kernel& kernel, uint32_t limitWords);
  // The place of the next draw's arguments, zeros until its kernel runs.
  bool reserveSlot(Context& context, uint32_t* outSlot);
  // The scratch buffer with `words` free at `outWord`.
  Buffer* reserveIndices(Context& context, uint32_t words, uint32_t* outWord);
  // Binds `buffers` in order, then `kernel`'s limits.
  BindGroup* groupFor(
      Context& context,
      const Kernel& kernel,
      Buffer* const* buffers,
      uint32_t count);

  Kernel m_check;
  Kernel m_clamp;
  std::vector<rcp<Buffer>> m_scratch;
  // Scratch buffers zeroed this frame, so a kernel that never runs leaves a
  // draw of nothing.
  uint32_t m_zeroed = 0;

  struct IndexScratch
  {
    rcp<Buffer> buffer;
    uint32_t used;
  };
  std::vector<IndexScratch> m_indexScratch;

  struct Group
  {
    const Kernel* kernel;
    rcp<Buffer> buffers[kGroupBuffers];
    rcp<BindGroup> group;
    bool used;
  };
  std::vector<Group> m_groups;

  struct Reserved
  {
    const Pass* pass;
    const Kernel* kernel;
    BindGroup* group;
    uint32_t words[kClampWords];
    // Workgroups dispatched along x and y.
    uint32_t counts[2];
  };
  std::vector<Reserved> m_reserved;
  uint32_t m_used = 0;
};

} // namespace rive::ore
