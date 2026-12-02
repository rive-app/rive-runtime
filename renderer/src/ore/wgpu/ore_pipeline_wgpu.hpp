#pragma once
#include "rive/renderer/ore/ore_pipeline.hpp"
#include <webgpu/webgpu_cpp.h>
#include <atomic>
#include <memory>

namespace rive::ore
{
class ContextWGPU;

class PipelineWGPU : public LITE_RTTI_OVERRIDE(Pipeline, PipelineWGPU)
{
public:
  PipelineWGPU(const PipelineDesc& desc) : lite_rtti_override(desc) {}
  ~PipelineWGPU() override = default; // RAII destructors release wgpu objects

private:
  friend class ContextWGPU;
  friend class RenderPassWGPU;
  wgpu::Device m_wgpuDevice;
  wgpu::RenderPipeline m_wgpuPipeline;
  wgpu::PipelineLayout m_wgpuPipelineLayout;
  // Set once the device reports the pipeline invalid, which it does
  // asynchronously, and natively possibly on another thread. Shared with the
  // report's callback, which can outlive the pipeline. Guards no other data,
  // so relaxed access is enough.
  std::shared_ptr<std::atomic<bool>>
      m_failed = std::make_shared<std::atomic<bool>>(false);
};
} // namespace rive::ore
