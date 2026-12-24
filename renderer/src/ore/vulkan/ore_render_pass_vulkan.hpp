#pragma once
#include "rive/renderer/ore/ore_render_pass.hpp"
#include "rive/renderer/vulkan/vkutil.hpp"
#include "rive/renderer/ore/ore_texture.hpp"
#include "ore_pipeline_vulkan.hpp"
#include "rive/refcnt.hpp"
#include <vulkan/vulkan.h>
#include <cstdint>

namespace rive::gpu
{
class RenderTargetVulkan;
}

namespace rive::ore
{
class ContextVulkan;

class RenderPassVulkan : public RenderPass
{
public:
  void setPipeline(Pipeline* pipeline) override;
  void setVertexBuffer(uint32_t slot, Buffer* buffer, uint32_t offset = 0)
      override;
  void setIndexBuffer(Buffer* buffer, IndexFormat format, uint32_t offset = 0)
      override;
  void setBindGroup(
      uint32_t groupIndex,
      BindGroup* bg,
      const uint32_t* dynamicOffsets = nullptr,
      uint32_t dynamicOffsetCount = 0) override;
  void setViewport(
      float x,
      float y,
      float width,
      float height,
      float minDepth = 0.0f,
      float maxDepth = 1.0f) override;
  void setScissorRect(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
      override;
  void setStencilReference(uint32_t ref) override;
  void setBlendColor(float r, float g, float b, float a) override;
  void draw(
      uint32_t vertexCount,
      uint32_t instanceCount = 1,
      uint32_t firstVertex = 0,
      uint32_t firstInstance = 0) override;
  void drawIndexed(
      uint32_t indexCount,
      uint32_t instanceCount = 1,
      uint32_t firstIndex = 0,
      int32_t baseVertex = 0,
      uint32_t firstInstance = 0) override;
  void finish() override;

  void validate() const override;

  RenderPassVulkan() = default;
  RenderPassVulkan(Context* context) : RenderPass(context) {}
  ~RenderPassVulkan() override;
  RenderPassVulkan(RenderPassVulkan&& other) noexcept;
  RenderPassVulkan& operator=(RenderPassVulkan&&) noexcept;

protected:
  void drawIndirectImpl(Buffer* args, uint32_t offset, bool indexed) override;

private:
  friend class ContextVulkan;

  void resolveAfterPass(uint32_t colorIndex);
  void leaveColorTarget(
      VkImage image,
      const VkImageSubresourceRange& range,
      Texture* texture,
      gpu::RenderTargetVulkan* renderTarget);
  bool applyBindGroup(uint32_t groupIndex);
  bool applyBindGroups();
  // Groups bound since the last draw that ran.
  uint8_t m_vkUnmarkedGroups = 0;

  ContextVulkan* m_vkContext = nullptr; // weak ref
  rcp<PipelineVulkan> m_currentPipeline;
  VkCommandBuffer m_vkCmdBuf = VK_NULL_HANDLE;
  rcp<rive::gpu::vkutil::Framebuffer> m_framebuffer;
  VkBuffer m_vkIndexBuffer = VK_NULL_HANDLE;
  VkIndexType m_vkIndexType = VK_INDEX_TYPE_UINT16;
  uint32_t m_vkIndexOffset = 0;
  VkImage m_vkColorImages[4] = {};
  VkImageSubresourceRange m_vkColorRanges[4] = {};
  uint32_t m_vkColorCount = 0;
  gpu::RenderTargetVulkan* m_vkColorRenderTargets[4] = {}; // weak refs
  // Pin textures alive until finish() updates m_vkLayout post-pass.
  rcp<Texture> m_vkColorTextures[4];
  // MSAA resolve target state captured at beginRenderPass.
  // image == VK_NULL_HANDLE means "no resolve".
  struct ResolveTarget
  {
    VkImage image = VK_NULL_HANDLE;
    VkImageSubresourceRange range = {};
    gpu::RenderTargetVulkan* renderTarget = nullptr; // weak ref
    // Resolved by finish() and not by the pass, to this size.
    bool afterPass = false;
    VkExtent3D extent = {};
    // Pins the texture alive until finish() updates m_vkLayout.
    rcp<Texture> texture;
  };
  ResolveTarget m_vkResolveTargets[4];
  // Whether the render pass has a density map, which picks the pipeline.
  bool m_vkFoveated = false;
  VkImage m_vkDepthImage = VK_NULL_HANDLE;
  VkImageSubresourceRange m_vkDepthRange = {};
  rcp<Texture> m_vkDepthTexture;
  // Pass-state stencil ref; re-emitted on every setPipeline.
  uint32_t m_vkStencilRef = 0;
  // Opening timestamp query when profiled; finish() writes the closing one.
  uint32_t m_vkProfileQuery = UINT32_MAX;
  bool m_vkBoundStorage = false;
  bool m_vkDrewIndirect = false;
};
} // namespace rive::ore
