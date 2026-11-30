/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/refcnt.hpp"
#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_buffer.hpp"
#include "rive/renderer/ore/ore_compute_pipeline.hpp"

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

// Bounds an indirect draw whose arguments a shader may have written, which
// no CPU can read: a kernel copies them to a scratch buffer the draw reads
// instead, as zeros when the draw would read past its buffers.
class IndirectDrawBounds
{
public:
  struct Checked
  {
    Buffer* buffer = nullptr;
    uint32_t offset = 0;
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

  // Runs the kernel over what `pass` reserved, in a compute pass a recorder
  // lands ahead of it and after every pass begun inside it. Call as `pass`
  // finishes, while it is still open.
  void flush(Context& context, const Pass* pass);

  // Places start over, and a buffer no draw read this frame is let go.
  void resetFrame();

private:
  static constexpr uint32_t kWords = 5;
  // The kernel's Limits: where it reads, where it writes, and a DrawLimits.
  static constexpr uint32_t kLimitWords = 8;
  // Draws one scratch buffer holds. A frame with more takes another.
  static constexpr uint32_t kSlots = 256;

  bool prepare(Context& context);
  BindGroup* groupFor(Context& context, Buffer* args, uint32_t chunk);

  rcp<ComputePipeline> m_pipeline;
  rcp<BindGroupLayout> m_layout;
  rcp<Buffer> m_limits;
  std::vector<rcp<Buffer>> m_scratch;
  // Scratch buffers zeroed this frame, so a kernel that never runs leaves a
  // draw of nothing.
  uint32_t m_zeroed = 0;

  struct Group
  {
    rcp<Buffer> args;
    uint32_t chunk;
    rcp<BindGroup> group;
    bool used;
  };
  std::vector<Group> m_groups;

  struct Reserved
  {
    const Pass* pass;
    rcp<Buffer> args;
    uint32_t slot;
    uint32_t words[kLimitWords];
  };
  std::vector<Reserved> m_reserved;
  uint32_t m_used = 0;
};

} // namespace rive::ore
