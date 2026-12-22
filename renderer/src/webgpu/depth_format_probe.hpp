/*
 * Copyright 2026 Rive
 */

#pragma once

#include <atomic>
#include <memory>
#include <webgpu/webgpu_cpp.h>

namespace rive::gpu
{
// WebGPU doesn't say whether Depth24PlusStencil8 is 24-bit unorm or 32-bit
// float. This probe creates a new 1x1 depth texture of the given format and
// infers its internal format.
class DepthFormatProbe
{
public:
  // Submits the probe. The answer is not known until isComplete() returns true.
  DepthFormatProbe(wgpu::Device, wgpu::Queue, wgpu::TextureFormat);

  bool isComplete() const;

  // Only valid once isComplete(). (If the readback failed, we assume 24-bit.)
  // Also false for a float32 buffer that can't hold our smallest depths (e.g.,
  // Dawn's GL backend), so we keep the 24-bit packing there.
  bool depthBufferIsFloat32() const;

private:
  // The fields live in a separate shared struct because the MapAsync callback
  // can outlive the probe.
  struct State
  {
    wgpu::Buffer readBuffer;
    std::atomic<bool> complete{false};
    bool depthBufferIsFloat32 = false;
  };
  std::shared_ptr<State> m_state;
};
} // namespace rive::gpu
