/*
 * Copyright 2025 Rive
 */

#pragma once

#include "rive/renderer/ore/ore_context.hpp"

#include <webgpu/webgpu_cpp.h>
#ifdef RIVE_WAGYU
#include <webgpu/webgpu_wagyu.h>
#endif

namespace rive::ore
{
class BufferWGPU;
class TextureWGPU;

class ContextWGPU : public Context
{
public:
  // backendType is RenderContextWebGPUImpl::capabilities().backendType, and
  // compatibilityMode what the embedder asked for, which no device reports.
  // viewportMustFitTarget is ContextOptions::viewportMustFitTarget.
  // isPowerVR is capabilities().isPowerVR.
  static std::unique_ptr<ContextWGPU> Make(
      wgpu::Device device,
      wgpu::Queue queue,
      wgpu::BackendType backendType,
      bool compatibilityMode,
      bool viewportMustFitTarget,
      bool isPowerVR);

  ~ContextWGPU() override;

  rcp<Buffer> makeBuffer(const BufferDesc& desc) override;
  rcp<Texture> makeTexture(const TextureDesc& desc) override;
  rcp<TextureView> makeTextureViewImpl(const TextureViewDesc& desc) override;
  rcp<Sampler> makeSampler(const SamplerDesc& desc) override;
  rcp<ShaderModule> makeShaderModule(const ShaderModuleDesc& desc) override;
  rcp<BindGroupLayout> makeBindGroupLayout(
      const BindGroupLayoutDesc& desc) override;
  rcp<Pipeline> makePipeline(
      const PipelineDesc& desc,
      std::string* outError = nullptr) override;
  rcp<BindGroup> makeBindGroup(const BindGroupDesc& desc) override;

  std::unique_ptr<RenderPass> beginRenderPass(
      const RenderPassDesc& desc,
      std::string* outError = nullptr) override;
  rcp<ComputePipeline> makeComputePipelineImpl(
      const ComputePipelineDesc& desc,
      std::string* outError) override;
  bool copyTextureImpl(
      const TextureCopySide& source,
      const TextureCopySide& destination,
      const TextureCopySize& size,
      std::string* outError) override;
  bool copyTextureToBufferImpl(
      const TextureCopySide& source,
      const TextureCopySize& size,
      Buffer* destination,
      const TextureBufferLayout& layout,
      std::string* outError) override;
  bool copyBufferImpl(
      Buffer* source,
      uint32_t sourceOffset,
      Buffer* destination,
      uint32_t destinationOffset,
      uint32_t size,
      std::string* outError) override;
  bool readBufferImpl(
      Buffer* buffer,
      uint32_t offset,
      uint32_t size,
      const rcp<BufferRead>& read,
      std::string* outError) override;
  std::unique_ptr<ComputePass> beginComputePass(
      const ComputePassDesc& desc,
      std::string* outError = nullptr) override;

  void beginFrame(const FrameDescriptor&) override;
  void endFrame() override;
  void earlierFramesSubmitted() override;
  void waitForGPU() override;

  rcp<TextureView> wrapCanvasTexture(gpu::RenderCanvas* canvas) override;
  rcp<TextureView> wrapRenderTarget(gpu::RenderTarget* target) override;
  rcp<TextureView> wrapRiveTexture(
      gpu::Texture* gpuTex,
      uint32_t width,
      uint32_t height) override;

  ShaderTarget shaderTarget() const override { return ShaderTarget::wgsl; }

  // External-encoder mode: Ore records into the host's wgpu::CommandEncoder
  // (already created by the caller) instead of owning its own. The host
  // retains ownership of Finish()/Submit() and frame sequencing. Unlike
  // Vulkan and D3D12, no deferred-destroy queue is needed: wgpu handles are
  // refcounted and command encoders / buffers pin referenced resources
  // until GPU completion, so dropping the C++ wrapper while the encoder
  // still references the resource is safe by WebGPU semantics.
  //
  // Enables cross-engine read-after-write (e.g. Rive renders into a canvas
  // then Ore samples it) that the owned-encoder model cannot support —
  // same motivation as the VK/D3D12 external overloads.
  void beginFrame(wgpu::CommandEncoder externalEncoder);

  // Returns true when the runtime target is OpenGL ES (wagyu GLSLRAW path).
  // Use this to select between GLES and Vulkan GLSL shader source.
  bool isGLES() const { return m_wgpuBackend == WGPUBackend::OpenGLES; }

  // Monotonic frame serial for buffer versioning. A backing bound this frame
  // is not reused until a later frame, when its WriteBuffer is ordered after
  // this frame's submit. The host does not thread frame numbers to the wgpu
  // backend, so the context owns the serial.
  uint64_t currentFrameSerial() const { return m_frameSerial; }

  ContextWGPU(const ContextWGPU&) = delete;
  ContextWGPU& operator=(const ContextWGPU&) = delete;

private:
  friend class RenderPassWGPU;
  friend class ComputePassWGPU;
  friend class BindGroupWGPU;
  friend class BufferWGPU;
  friend class TextureWGPU;

  ContextWGPU() : Context(nullptr) {}

  enum class WGPUBackend
  {
    OpenGLES,
    Vulkan
  };
  WGPUBackend m_wgpuBackend = WGPUBackend::Vulkan;
  wgpu::Device m_wgpuDevice;
  wgpu::Queue m_wgpuQueue;
  wgpu::CommandEncoder m_wgpuCommandEncoder;
  bool m_ownsCommandEncoder = false;
  uint64_t m_frameSerial = 0;
  // A buffer in a frame's commands cannot be mapped before the host submits
  // them, so a read asked inside a frame waits here until it has.
  struct WaitingRead
  {
    wgpu::Buffer buffer;
    uint32_t offset;
    uint32_t size;
    rcp<BufferRead> read;
  };
  std::vector<WaitingRead> m_wgpuWaitingReads;
  static void wgpuMapForRead(const WaitingRead& waiting);
  // A render or compute pass is begun and not finished. The encoder takes
  // neither a copy nor another pass until it ends.
  bool m_wgpuPassOpen = false;
  bool m_wgpuFrameHasPass = false;
  bool m_viewportMustFitTarget = false;
  // Set by the first pass to skip draws, as the cause usually repeats every
  // frame.
  bool m_reportedSkippedViewport = false;

  wgpu::PipelineLayout wgpuCreatePipelineLayout(
      BindGroupLayout* const* layouts,
      uint32_t count,
      const char* label);
  // True where a queue write would overtake what the open frame's encoder
  // holds: a copy of `texture`, or a pass.
  bool uploadFollowsFrame(const TextureWGPU* texture) const;
  // Writes an upload's bytes after the commands recorded so far.
  void uploadInOrder(TextureWGPU* texture, const TextureDataDesc& data);

  // Copies between two textures by way of m_wgpuCopyBuffer. Neither is
  // compressed, multisampled or a depth format. False when it has no buffer.
  bool copyThroughBuffer(
      const wgpu::CommandEncoder& encoder,
      wgpu::TexelCopyTextureInfo from,
      wgpu::TexelCopyTextureInfo to,
      wgpu::Extent3D extent,
      TextureFormat format,
      std::string* outError);
  // Kept, as one dropped after each copy would wait on the page's garbage
  // collector.
  wgpu::Buffer m_wgpuCopyBuffer;
  uint64_t m_wgpuCopyBufferSize = 0;

  // Writes `data` into a storage buffer after the commands recorded so far.
  // Refused while a pass is open, and off a 4 byte boundary.
  void writeStorageBuffer(
      BufferWGPU* buffer,
      const void* data,
      uint32_t size,
      uint32_t offset);
  // WebGPU's default, for a device that does not report its limits.
  uint64_t m_maxBufferSize = 256 * 1024 * 1024;
};

} // namespace rive::ore
