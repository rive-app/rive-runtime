/*
 * Copyright 2025 Rive
 */

#pragma once

#include "rive/renderer/ore/ore_context.hpp"

#include <d3d11.h>
#include <d3d11_1.h> // ID3D11DeviceContext1 for offset-range CB binds
#include <wrl/client.h>
#include <vector>
#include <string>

namespace rive::ore
{

// Defined in src/ore/d3d11/ore_shader_module_d3d11.hpp.
class D3D11ShaderCache;
class BufferD3D11;
class TextureD3D11;
class TextureViewD3D11;
struct D3D11Arriving;

class ContextD3D11 : public Context
{
public:
  static std::unique_ptr<ContextD3D11> Make(
      ID3D11Device* device,
      ID3D11DeviceContext* context);

  ~ContextD3D11() override;

  rcp<Buffer> makeBuffer(const BufferDesc& desc) override;
  rcp<Texture> makeTexture(const TextureDesc& desc) override;
  rcp<TextureView> makeTextureViewImpl(const TextureViewDesc& desc) override;
  bool copyTextureImpl(
      const TextureCopySide& source,
      const TextureCopySide& destination,
      const TextureCopySize& size,
      std::string* outError) override;
  // Between a 3D texture and a 2D one, by way of the CPU.
  bool d3d11CopyAcrossKinds(
      const TextureCopySide& source,
      const TextureCopySide& destination,
      const TextureCopySize& size,
      std::string* outError);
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
  void earlierFramesSubmitted() override;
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
  std::unique_ptr<ComputePass> beginComputePass(
      const ComputePassDesc& desc,
      std::string* outError = nullptr) override;

  void beginFrame(const FrameDescriptor&) override;
  void endFrame() override;
  void waitForGPU() override;
  void flushGpuPassTimings() override;

  rcp<TextureView> wrapCanvasTexture(gpu::RenderCanvas* canvas) override;
  rcp<TextureView> wrapRenderTarget(gpu::RenderTarget* target) override;
  rcp<TextureView> wrapRiveTexture(
      gpu::Texture* gpuTex,
      uint32_t width,
      uint32_t height) override;

  ShaderTarget shaderTarget() const override { return ShaderTarget::hlsl; }

  ContextD3D11(const ContextD3D11&) = delete;
  ContextD3D11& operator=(const ContextD3D11&) = delete;

private:
  friend class RenderPassD3D11;
  friend class ComputePassD3D11;
  friend class BufferD3D11;
  friend class BindGroupD3D11;
  friend class TextureD3D11;

  ContextD3D11() : Context(nullptr) {}

  // D3D11 implementation helpers — defined in ore_context_d3d11.cpp.
  rcp<Buffer> d3d11MakeBuffer(const BufferDesc& desc);
  rcp<Texture> d3d11MakeTexture(const TextureDesc& desc);
  rcp<TextureView> d3d11MakeTextureView(const TextureViewDesc& desc);
  rcp<Sampler> d3d11MakeSampler(const SamplerDesc& desc);
  rcp<ShaderModule> d3d11MakeShaderModule(const ShaderModuleDesc& desc);
  rcp<Pipeline> d3d11MakePipeline(
      const PipelineDesc& desc,
      std::string* outError);
  rcp<BindGroup> d3d11MakeBindGroup(const BindGroupDesc& desc);
  rcp<BindGroupLayout> d3d11MakeBindGroupLayout(
      const BindGroupLayoutDesc& desc);
  std::unique_ptr<RenderPass> d3d11BeginRenderPass(
      const RenderPassDesc& desc,
      std::string* outError);
  ID3D11RenderTargetView* d3d11SliceRTV(TextureViewD3D11* view, uint32_t slice);
  // Direct3D 11 binds render targets of one kind of resource at a time, so a
  // slice beside a 2D target is drawn into a 2D texture, moved by draws.
  struct D3D11SliceStandIn
  {
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    TextureFormat format = TextureFormat::rgba8unorm;
    uint32_t width = 0;
    uint32_t height = 0;
  };
  // One per color attachment, kept until a slice of another format or size.
  D3D11SliceStandIn m_d3d11SliceStandIns[kMaxColorAttachments];
  Microsoft::WRL::ComPtr<ID3D11VertexShader> m_d3d11SliceMoveVS;
  // By whether it reads the volume, then whether the texels are unsigned.
  Microsoft::WRL::ComPtr<ID3D11PixelShader> m_d3d11SliceMovePS[2][2];
  Microsoft::WRL::ComPtr<ID3D11Buffer> m_d3d11SliceMoveConstants;
  // Null, with `why`, when Direct3D made none.
  D3D11SliceStandIn* d3d11SliceStandIn(
      uint32_t slot,
      const TextureView* slices,
      std::string* why);
  // Draws `slice` of a volume, or a stand in, over `to`.
  void d3d11MoveSlice(
      ID3D11ShaderResourceView* from,
      bool fromVolume,
      uint32_t slice,
      ID3D11RenderTargetView* to,
      const D3D11SliceStandIn& sized);
  rcp<TextureView> d3d11WrapTarget(gpu::RenderTarget* target, bool canvas);
  rcp<TextureView> d3d11WrapRiveTexture(
      gpu::Texture* gpuTex,
      uint32_t w,
      uint32_t h);

  Microsoft::WRL::ComPtr<ID3D11Device> m_d3d11Device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_d3d11Context;
  // Compiled HLSL shared by every module this context makes, so a shader a
  // script reloads is compiled once per source rather than once per module.
  // See ore_d3d_shader_cache.hpp.
  std::shared_ptr<D3D11ShaderCache> m_shaderCache;
  // 11.1 context for offset-range constant-buffer binds
  // (VSSetConstantBuffers1 / PSSetConstantBuffers1). Acquired via QI at
  // Make(); nullptr on pre-11.1 drivers, in which case static-offset and
  // dynamic-offset UBOs fall back to whole-buffer binds.
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> m_d3d11Context1;

  // HLSL counts vertex_index and instance_index from 0, so a draw whose
  // vertex shader reads them leaves its first vertex and instance here.
  void d3d11SetDrawBase(int32_t firstVertex, uint32_t firstInstance);
  // The same, copied on the GPU from the four words of an indirect draw's
  // arguments that start at `offset` and end with them.
  void d3d11CopyDrawBase(ID3D11Buffer* args, uint32_t offset);
  // The buffer they go in, bound. Null, with the last error set, when
  // Direct3D made none.
  ID3D11Buffer* d3d11DrawBaseBuffer();
  Microsoft::WRL::ComPtr<ID3D11Buffer> m_d3d11DrawBase;
  // What it holds, unknown once the GPU copied into it.
  int32_t m_d3d11DrawBaseHeld[2] = {};
  bool m_d3d11DrawBaseKnown = false;

  // HLSL has no workgroup count, so each dispatch writes it here and binds it
  // at the register the bake reserved.
  void d3d11BindWorkgroupCounts(uint32_t x, uint32_t y, uint32_t z);
  // The buffer those counts go in, bound. Null when Direct3D made none.
  ID3D11Buffer* d3d11WorkgroupCountsBuffer();
  Microsoft::WRL::ComPtr<ID3D11Buffer> m_d3d11WorkgroupCounts;

  // Zeroes by a clear where the texture takes one, which uploads nothing.
  void d3d11Zero(TextureD3D11* texture, uint32_t mip, uint32_t layer);
  // A staging texture holding a copy's texels, since the immediate context
  // copies no texture to a buffer. Null when Direct3D made none.
  Microsoft::WRL::ComPtr<ID3D11Resource> d3d11StageTexels(
      const TextureCopySide& source,
      const TextureCopySize& size);
  // Readback buffers with copies the GPU may not have run yet, and the reads
  // that wait for them.
  std::vector<rcp<Buffer>> m_d3d11Landing;
  struct D3D11WaitingRead
  {
    rcp<Buffer> buffer;
    uint32_t offset;
    uint32_t size;
    rcp<BufferRead> read;
  };
  std::vector<D3D11WaitingRead> m_d3d11WaitingReads;
  void d3d11Arrives(BufferD3D11* buffer, D3D11Arriving&& copy);
  // False while the GPU has yet to run a copy into it.
  bool d3d11Land(BufferD3D11* buffer);
  static bool d3d11Waits(const rcp<Buffer>& buffer);
  void d3d11SettleReads();

  // Writes a storage buffer in place, in command order. Refused while a pass
  // is open.
  void d3d11WriteStorageBuffer(
      ID3D11Buffer* buffer,
      const void* data,
      uint32_t size,
      uint32_t offset);
  // Between beginFrame and endFrame, which is where a compute pass may open.
  bool m_d3d11FrameOpen = false;
  // A pass is begun and not finished, and whether it is a compute pass, which
  // no render pass may open inside.
  bool m_d3d11PassOpen = false;
  bool m_d3d11ComputeOpen = false;
  // Counts frames, so a pass left over from an earlier one leaves this
  // frame's pass open as it finishes.
  uint64_t m_d3d11FrameSerial = 0;
  void d3d11ClosePass(uint64_t frameSerial)
  {
    if (frameSerial != m_d3d11FrameSerial)
      return;
    d3d11EndProfilePass();
    m_d3d11PassOpen = false;
    m_d3d11ComputeOpen = false;
  }

  // Per pass timestamps behind gpuProfiling(): a query where each pass
  // begins and ends, and one a frame that says how long a tick is and
  // whether anything came between the stamps.
  struct D3D11ProfilePass
  {
    Microsoft::WRL::ComPtr<ID3D11Query> begin;
    Microsoft::WRL::ComPtr<ID3D11Query> end;
    std::string label;
  };
  struct D3D11ProfileFrame
  {
    uint64_t tag = 0;
    Microsoft::WRL::ComPtr<ID3D11Query> disjoint;
    std::vector<D3D11ProfilePass> passes;
  };
  bool m_d3d11ProfileFrameOpen = false;
  bool m_d3d11ProfilePassOpen = false;
  D3D11ProfileFrame m_d3d11ProfileFrame;
  std::vector<D3D11ProfileFrame> m_d3d11ProfileSubmitted; // oldest first
  Microsoft::WRL::ComPtr<ID3D11Query> d3d11MakeProfileQuery(D3D11_QUERY type);
  void d3d11BeginProfileFrame();
  void d3d11BeginProfilePass(std::string label);
  void d3d11EndProfilePass();
  // Publishes the frames whose queries have landed; `wait` blocks for the
  // rest.
  void d3d11ResolveProfileFrames(bool wait);
};

} // namespace rive::ore
