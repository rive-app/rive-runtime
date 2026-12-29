#pragma once

#include <vector>
#include "rive/renderer/ore/ore_texture.hpp"
#include "rive/renderer/vulkan/render_target_vulkan.hpp"
#include "rive/renderer/vulkan/vulkan_context.hpp"
#include <vulkan/vulkan.h>
VK_DEFINE_HANDLE(VmaAllocation);

namespace rive::ore
{
class ContextVulkan;
class BufferVulkan;
class TextureVulkan : public LITE_RTTI_OVERRIDE(Texture, TextureVulkan)
{
public:
  TextureVulkan(
      rcp<rive::gpu::GPUResourceManager> manager,
      const TextureDesc& desc)
      : lite_rtti_override(std::move(manager), desc)
  {}
  ~TextureVulkan() override;
  void uploadImpl(const TextureDataDesc& data) override;

  // The layout it has when no pass attaches it. A store needs GENERAL, and a
  // render pass cannot move a layout once it has begun, so a texture made to
  // be stored to is read there too.
  VkImageLayout vkRest() const
  {
    return isStorageBinding() ? VK_IMAGE_LAYOUT_GENERAL
                              : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }

  VkImage vkImage() const { return m_vkImage; }
  VkImageLayout vkLayout() const { return m_vkLayout; }
  void vkSetLayout(VkImageLayout layout) { m_vkLayout = layout; }
  bool vkWasWritten(uint32_t mip, uint32_t layer) const
  {
    size_t i = static_cast<size_t>(layer) * m_numMipmaps + mip;
    return i < m_vkWritten.size() && m_vkWritten[i];
  }
  void vkMarkWrittenExternally(uint32_t mip, uint32_t layer)
  {
    vkMarkWritten(mip, layer);
  }

private:
  friend class ContextVulkan;
  friend class RenderPassVulkan;
  VkImage m_vkImage = VK_NULL_HANDLE;
  VmaAllocation m_vmaAllocation = VK_NULL_HANDLE;
  VkImageLayout m_vkLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  // A host's render target may lack sampled usage, so passes leave it an
  // attachment.
  bool m_vkSampleable = true;
  // A host image's fragment density map, which is the host's to destroy.
  VkImageView m_vkDensityMap = VK_NULL_HANDLE;
  // The frame a pass last resolved it in.
  uint64_t m_vkResolvedFrame = UINT64_MAX;
  // One flag per mip and layer, set once anything gives that subresource
  // contents, pending uploads included.
  std::vector<bool> m_vkWritten;
  // Marks the subresource written and reports whether it already was.
  bool vkMarkWritten(uint32_t mip, uint32_t layer);
  VkDevice m_vkDevice = VK_NULL_HANDLE; // Weak ref.
  rcp<rive::gpu::VulkanContext> m_vk;
  // Back-ref so upload() can route through ContextVulkan. Weak ref.
  ContextVulkan* m_vkOreContext = nullptr;
  // Rive keeps drawing into a wrapped texture, so its layout lives in
  // Rive's tracker and is re-synced every frame.
  rcp<rive::gpu::vkutil::Texture2D> m_vkRiveTexture;
  // The same for a wrapped target, once a bind group samples it.
  rcp<rive::gpu::RenderTargetVulkan> m_vkRiveTarget;
};

class TextureViewVulkan
    : public LITE_RTTI_OVERRIDE(TextureView, TextureViewVulkan)
{
public:
  TextureViewVulkan(
      rcp<rive::gpu::GPUResourceManager> manager,
      rcp<Texture> texture,
      const TextureViewDesc& desc)
      : lite_rtti_override(std::move(manager), std::move(texture), desc)
  {}
  ~TextureViewVulkan() override;

  // The level and layers a pass over this view renders into.
  VkImageSubresourceRange vkAttachmentRange(VkImageAspectFlags aspect) const
  {
    // A barrier takes a 3D level whole, which naming every layer says.
    return {
        aspect,
        baseMipLevel(),
        1,
        baseLayer(),
        dimension() == TextureViewDimension::texture3D
            ? VK_REMAINING_ARRAY_LAYERS
            : layerCount()};
  }

  VkImageView vkImageView() const { return m_vkImageView; }

private:
  friend class ContextVulkan;
  VkDevice m_vkDevice = VK_NULL_HANDLE; // Weak ref.
  VkImageView m_vkImageView = VK_NULL_HANDLE;
  // A 3D view's 2D view per slice, made as passes name them.
  std::vector<VkImageView> m_vkSliceViews;
  PFN_vkDestroyImageView m_vkDestroyImageView = nullptr;
  rive::gpu::RenderTargetVulkan* m_vkRenderTarget = nullptr;
};
} // namespace rive::ore
