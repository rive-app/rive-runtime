#pragma once
#include "rive/renderer/ore/ore_texture.hpp"
#include <webgpu/webgpu_cpp.h>

// Names the newer headers gave these, for the older ones.
#if RIVE_WEBGPU == 1
namespace wgpu
{
using TexelCopyBufferInfo = ImageCopyBuffer;
using TexelCopyTextureInfo = ImageCopyTexture;
using TexelCopyBufferLayout = TextureDataLayout;
using ShaderSourceWGSL = ShaderModuleWGSLDescriptor;
}; // namespace wgpu
#endif

namespace rive::ore
{
class ContextWGPU;

class TextureWGPU : public LITE_RTTI_OVERRIDE(Texture, TextureWGPU)
{
public:
  // Borrows another owner's texture.
  TextureWGPU(const TextureDesc& desc) : lite_rtti_override(desc) {}
  // Owns its texture. The manager keeps it until its last submit.
  TextureWGPU(
      rcp<rive::gpu::GPUResourceManager> manager,
      const TextureDesc& desc)
      : lite_rtti_override(std::move(manager), desc)
  {}
  ~TextureWGPU() override;
  void uploadImpl(const TextureDataDesc& data) override;

private:
  friend class ContextWGPU;
  wgpu::Texture m_wgpuTexture;
  // The context that made it, null for one that wraps another's texture.
  // Uploads ask it, so it outlives them.
  ContextWGPU* m_wgpuOreContext = nullptr;
  // The frame whose encoder holds its last copy, which a queue write would
  // overtake.
  uint64_t m_wgpuCopyFrame = 0;
  wgpu::Queue m_wgpuQueue; // Weak ref (addref'd copy).
};

class TextureViewWGPU : public LITE_RTTI_OVERRIDE(TextureView, TextureViewWGPU)
{
public:
  TextureViewWGPU(rcp<Texture> texture, const TextureViewDesc& desc)
      : lite_rtti_override(std::move(texture), desc)
  {}
  ~TextureViewWGPU() override =
      default; // wgpu::TextureView RAII destructor releases

private:
  friend class ContextWGPU;
  wgpu::TextureView m_wgpuTextureView;
};
} // namespace rive::ore
