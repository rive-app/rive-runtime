/*
 * Copyright 2026 Rive
 */

#pragma once

#include "rive/renderer/ore/ore_compute_pass.hpp"
#include "rive/renderer/ore/ore_compute_pipeline.hpp"
#include <webgpu/webgpu_cpp.h>
#include <atomic>
#include <memory>

namespace rive::ore
{

class ContextWGPU;

class ComputePipelineWGPU
    : public LITE_RTTI_OVERRIDE(ComputePipeline, ComputePipelineWGPU)
{
public:
  explicit ComputePipelineWGPU(const ComputePipelineDesc& desc)
      : lite_rtti_override(nullptr, desc)
  {}

private:
  friend class ContextWGPU;
  friend class ComputePassWGPU;

  wgpu::PipelineLayout m_wgpuPipelineLayout;
  wgpu::ComputePipeline m_wgpuPipeline;
  // As PipelineWGPU's.
  std::shared_ptr<std::atomic<bool>>
      m_failed = std::make_shared<std::atomic<bool>>(false);
};

class ComputePassWGPU : public ComputePass
{
public:
  ComputePassWGPU(ContextWGPU* context, wgpu::ComputePassEncoder encoder);
  ~ComputePassWGPU() override;

protected:
  void applyPipeline(ComputePipeline* pipeline) override;
  void dispatch(uint32_t x, uint32_t y, uint32_t z) override;
  void dispatchIndirect(Buffer* counts, uint32_t offset) override;
  void end() override;

private:
  // False, with the last error set, when a group's native one fails.
  bool bindGroups();

  ContextWGPU* m_wgpuContext;
  wgpu::ComputePassEncoder m_wgpuPassEncoder;
  // The set pipeline failed to compile, so its dispatches are dropped rather
  // than invalidating the frame.
  bool m_skipDispatches = false;
};

} // namespace rive::ore
