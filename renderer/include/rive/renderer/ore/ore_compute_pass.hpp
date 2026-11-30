/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/refcnt.hpp"
#include "rive/renderer/ore/ore_bind_group.hpp"
#include "rive/renderer/ore/ore_compute_pipeline.hpp"
#include "rive/renderer/ore/ore_dispatch_bounds.hpp"
#include "rive/renderer/ore/ore_pass.hpp"
#include "rive/renderer/ore/ore_types.hpp"

#include <cstdint>

namespace rive::ore
{

class ComputePass : public Pass
{
public:
  inline void setPipeline(ComputePipeline* pipeline);

  // Bind a pre-created BindGroup, optionally overriding dynamic UBO offsets.
  // Applied at each dispatch, which reads a uniform as updated by then.
  inline virtual void setBindGroup(
      uint32_t groupIndex,
      BindGroup* bg,
      const uint32_t* dynamicOffsets = nullptr,
      uint32_t dynamicOffsetCount = 0);

  // Refused, with the context's last error set, without a pipeline or past
  // the device's workgroup count.
  inline void dispatchWorkgroups(uint32_t x, uint32_t y = 1, uint32_t z = 1);

  // As dispatchWorkgroups, with the three counts read from `counts` at
  // `offset` as the dispatch runs. One past the device's limit runs nothing.
  inline void dispatchWorkgroupsIndirect(Buffer* counts, uint32_t offset = 0);

  inline void finish() final;

protected:
  explicit ComputePass(Context* context) : Pass(context) {}

  virtual void applyPipeline(ComputePipeline* pipeline) = 0;
  virtual void dispatch(uint32_t x, uint32_t y, uint32_t z) = 0;
  // Receives counts validateDispatchIndirect accepted.
  inline virtual void dispatchIndirect(Buffer* counts, uint32_t offset);
  virtual void end() = 0;

  // Runs `bounds` over the counts a backend copied into its scratch buffer,
  // with this pass's own pipeline and groups set aside meanwhile.
  void boundCounts(const DispatchBounds& bounds);

  rcp<ComputePipeline> m_pipeline;
  rcp<BindGroup> m_groups[kMaxBindGroups];
  uint32_t m_groupOffsets[kMaxBindGroups][kMaxDynamicOffsets] = {};
  uint32_t m_groupOffsetCounts[kMaxBindGroups] = {};
};

} // namespace rive::ore
