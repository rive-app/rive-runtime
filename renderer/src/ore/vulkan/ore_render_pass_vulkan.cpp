/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/ore/ore_context_vulkan.hpp"
#include "ore_render_pass_vulkan.hpp"
#include "ore_bind_group_vulkan.hpp"
#include "ore_buffer_vulkan.hpp"
#include "ore_texture_vulkan.hpp"
#include "ore_sampler_vulkan.hpp"
#include "ore_pipeline_vulkan.hpp"
#include "rive/renderer/vulkan/render_target_vulkan.hpp"
#include "rive/rive_types.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <iterator>
#include <utility>

namespace rive::ore
{

// ============================================================================
// RenderPass methods
// ============================================================================

void RenderPassVulkan::setPipeline(Pipeline* inPipeline)
{
  if (!checkPipelineCompat(inPipeline))
    return;
  auto pipeline = lite_rtti_cast<PipelineVulkan*>(inPipeline);
  assert(pipeline != nullptr);
  // Sets bound under another pipeline's layout need not carry over.
  if (pipeline != m_currentPipeline.get())
    unapplyBoundGroups();
  m_currentPipeline = ref_rcp(pipeline);
  m_vkContext->m_vk->CmdBindPipeline(
      m_vkCmdBuf,
      VK_PIPELINE_BIND_POINT_GRAPHICS,
      m_vkFoveated ? pipeline->m_vkFoveatedPipeline : pipeline->m_vkPipeline);
  // Re-emit pass-state stencil ref (default 0) so the dynamic state is
  // set before any draw. WebGPU semantics: persists across pipeline binds.
  if (pipeline->m_vkStencilTestEnabled)
  {
    m_vkContext->m_vk->CmdSetStencilReference(
        m_vkCmdBuf,
        VK_STENCIL_FACE_FRONT_AND_BACK,
        m_vkStencilRef);
  }
}

void RenderPassVulkan::setVertexBuffer(
    uint32_t slot,
    Buffer* inBuffer,
    uint32_t offset)
{
  VkDeviceSize vkOffset = offset;
  auto buffer = lite_rtti_cast<BufferVulkan*>(inBuffer);
  assert(buffer != nullptr);
  buffer->markBound();
  // A later write of the vertices waits for this pass to read them.
  m_vkBoundStorage |= buffer->gpuOwned();
  VkBuffer vkBuffer = buffer->current();
  m_vkContext->m_vk
      ->CmdBindVertexBuffers(m_vkCmdBuf, slot, 1, &vkBuffer, &vkOffset);
}

void RenderPassVulkan::setIndexBuffer(
    Buffer* inBuffer,
    IndexFormat format,
    uint32_t offset)
{
  auto buffer = lite_rtti_cast<BufferVulkan*>(inBuffer);
  assert(buffer != nullptr);
  buffer->markBound();
  // A later write of the indices waits for this pass to read them.
  m_vkBoundStorage |= buffer->gpuOwned();
  m_vkIndexBuffer = buffer->current();
  m_vkIndexType = (format == IndexFormat::uint32) ? VK_INDEX_TYPE_UINT32
                                                  : VK_INDEX_TYPE_UINT16;
  m_vkIndexOffset = offset;
  m_vkContext->m_vk
      ->CmdBindIndexBuffer(m_vkCmdBuf, m_vkIndexBuffer, offset, m_vkIndexType);
}

void RenderPassVulkan::setBindGroup(
    uint32_t groupIndex,
    BindGroup* bg,
    const uint32_t* dynamicOffsets,
    uint32_t dynamicOffsetCount)
{
  storeBindGroup(groupIndex, bg, dynamicOffsets, dynamicOffsetCount);
  if (auto* group = lite_rtti_cast<BindGroupVulkan*>(bg))
    m_vkBoundStorage |= group->m_hasStorage;
}

bool RenderPassVulkan::applyBindGroup(uint32_t groupIndex)
{
  // A group left at an index this pipeline binds nothing at stays out.
  if (m_currentPipeline == nullptr ||
      !hasEntries(m_currentPipeline->m_layouts[groupIndex]))
  {
    return true;
  }
  auto* bg = lite_rtti_cast<BindGroupVulkan*>(m_boundGroups[groupIndex].get());
  assert(bg != nullptr);
  // A texture made since this pass began has not left the layout it was made
  // in, and nothing moves a layout inside a render pass.
  for (const BindGroup::TextureUse& use : bg->textureUses())
  {
    auto* texture = static_cast<const TextureVulkan*>(use.texture);
    if (texture->m_vkLayout == VK_IMAGE_LAYOUT_UNDEFINED)
    {
      m_vkContext->setLastError(
          "ore: on Vulkan a render pass cannot bind a storage texture made "
          "after it began (group %u)",
          groupIndex);
      return false;
    }
  }
  // Stamped bound only once resolved, so a failed resolve orphans nothing.
  VkDescriptorSet set = bg->resolveDescriptorSet();
  if (set == VK_NULL_HANDLE)
  {
    m_vkContext->setLastError(
        "ore: Vulkan descriptor set allocation failed for group %u",
        groupIndex);
    return false;
  }
  bg->markUBOsBound();
  m_vkUnmarkedGroups |= static_cast<uint8_t>(1u << groupIndex);
  m_vkContext->m_vk->CmdBindDescriptorSets(
      m_vkCmdBuf,
      VK_PIPELINE_BIND_POINT_GRAPHICS,
      m_currentPipeline->m_vkPipelineLayout,
      groupIndex,
      1,
      &set,
      m_groupOffsetCounts[groupIndex],
      m_groupOffsets[groupIndex]);
  return true;
}

bool RenderPassVulkan::applyBindGroups()
{
  if (!tryFlushBindGroups([this](uint32_t g) { return applyBindGroup(g); }))
    return false;
  // Only a draw that runs stores.
  for (uint32_t g = 0; g < kMaxBindGroups; ++g)
  {
    if (m_vkUnmarkedGroups & (1u << g))
      ContextVulkan::vkMarkStored(*m_boundGroups[g]);
  }
  m_vkUnmarkedGroups = 0;
  return true;
}

void RenderPassVulkan::setViewport(
    float x,
    float y,
    float width,
    float height,
    float minDepth,
    float maxDepth)
{
  // Positive-height viewport. WGSL Y-up clip space is achieved via
  // shader-baked Y-flip (naga ADJUST_COORDINATE_SPACE); see oreWindingToVk.
  VkViewport vp{};
  vp.x = x;
  vp.y = y;
  vp.width = width;
  vp.height = height;
  vp.minDepth = minDepth;
  vp.maxDepth = maxDepth;
  m_vkContext->m_vk->CmdSetViewport(m_vkCmdBuf, 0, 1, &vp);

  // Scissor defaults to the viewport rect. Floor the origin and ceil the
  // far edge so fractional viewports aren't clipped; clamp negatives to 0.
  const float x0 = std::floor(x);
  const float y0 = std::floor(y);
  const float x1 = std::ceil(x + width);
  const float y1 = std::ceil(y + height);
  VkRect2D scissor{};
  scissor.offset = {
      static_cast<int32_t>(std::max(0.0f, x0)),
      static_cast<int32_t>(std::max(0.0f, y0))};
  scissor.extent = {
      static_cast<uint32_t>(std::max(0.0f, x1 - x0)),
      static_cast<uint32_t>(std::max(0.0f, y1 - y0))};
  m_vkContext->m_vk->CmdSetScissor(m_vkCmdBuf, 0, 1, &scissor);
}

void RenderPassVulkan::setScissorRect(
    uint32_t x,
    uint32_t y,
    uint32_t width,
    uint32_t height)
{
  VkRect2D scissor{};
  scissor.offset = {static_cast<int32_t>(x), static_cast<int32_t>(y)};
  scissor.extent = {width, height};
  m_vkContext->m_vk->CmdSetScissor(m_vkCmdBuf, 0, 1, &scissor);
}

void RenderPassVulkan::setStencilReference(uint32_t ref)
{
  m_vkStencilRef = ref;
  m_vkContext->m_vk->CmdSetStencilReference(
      m_vkCmdBuf,
      VK_STENCIL_FACE_FRONT_AND_BACK,
      ref);
}

void RenderPassVulkan::setBlendColor(float r, float g, float b, float a)
{
  float constants[4] = {r, g, b, a};
  m_vkContext->m_vk->CmdSetBlendConstants(m_vkCmdBuf, constants);
}

void RenderPassVulkan::draw(
    uint32_t vertexCount,
    uint32_t instanceCount,
    uint32_t firstVertex,
    uint32_t firstInstance)
{
  if (!applyBindGroups())
    return;
  m_vkContext->m_vk->CmdDraw(
      m_vkCmdBuf,
      vertexCount,
      instanceCount,
      firstVertex,
      firstInstance);
}

void RenderPassVulkan::drawIndexed(
    uint32_t indexCount,
    uint32_t instanceCount,
    uint32_t firstIndex,
    int32_t baseVertex,
    uint32_t firstInstance)
{
  if (!applyBindGroups())
    return;
  m_vkContext->m_vk->CmdDrawIndexed(
      m_vkCmdBuf,
      indexCount,
      instanceCount,
      firstIndex,
      baseVertex,
      firstInstance);
}

void RenderPassVulkan::drawIndirectImpl(
    Buffer* args,
    uint32_t offset,
    bool indexed)
{
  if (!applyBindGroups())
    return;
  // A later write of the arguments waits for this draw to read them.
  m_vkBoundStorage = true;
  m_vkDrewIndirect = true;
  const VkBuffer buffer = lite_rtti_cast<BufferVulkan*>(args)->current();
  if (indexed)
    m_vkContext->m_vk->CmdDrawIndexedIndirect(m_vkCmdBuf, buffer, offset, 1, 0);
  else
    m_vkContext->m_vk->CmdDrawIndirect(m_vkCmdBuf, buffer, offset, 1, 0);
}

// Leaves both images in the layout the pass would have.
void RenderPassVulkan::resolveAfterPass(uint32_t colorIndex)
{
  const ResolveTarget& resolve = m_vkResolveTargets[colorIndex];
  const VkImageSubresourceRange& from = m_vkColorRanges[colorIndex];
  const gpu::VulkanContext& vk = *m_vkContext->m_vk;
  VkImageMemoryBarrier barriers[2] = {};
  for (VkImageMemoryBarrier& barrier : barriers)
  {
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  }
  barriers[0].image = m_vkColorImages[colorIndex];
  barriers[0].subresourceRange = from;
  barriers[0].oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  barriers[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barriers[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  // What it held is not kept, as with a resolve attachment.
  barriers[1].image = resolve.image;
  barriers[1].subresourceRange = resolve.range;
  barriers[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  barriers[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  vk.CmdPipelineBarrier(
      m_vkCmdBuf,
      VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      0,
      0,
      nullptr,
      0,
      nullptr,
      2,
      barriers);

  // An ordinary pass draws one layer, whatever its views span.
  const uint32_t layers = std::max(m_multiview, 1u);
  VkImageResolve region = {};
  region.srcSubresource =
      {from.aspectMask, from.baseMipLevel, from.baseArrayLayer, layers};
  region.dstSubresource = {
      resolve.range.aspectMask,
      resolve.range.baseMipLevel,
      resolve.range.baseArrayLayer,
      layers};
  region.extent = resolve.extent;
  vk.CmdResolveImage(
      m_vkCmdBuf,
      barriers[0].image,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      barriers[1].image,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      1,
      &region);

  for (VkImageMemoryBarrier& barrier : barriers)
  {
    barrier.oldLayout = barrier.newLayout;
    barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.srcAccessMask = barrier.dstAccessMask;
    barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  }
  vk.CmdPipelineBarrier(
      m_vkCmdBuf,
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
      0,
      0,
      nullptr,
      0,
      nullptr,
      2,
      barriers);
}

constexpr VkAccessFlags kVkAnyAccess = VK_ACCESS_MEMORY_READ_BIT |
                                       VK_ACCESS_MEMORY_WRITE_BIT;

// A color or resolve target the pass wrote. One that is never sampled stays an
// attachment; any other moves to the layout it rests in.
void RenderPassVulkan::leaveColorTarget(
    VkImage image,
    const VkImageSubresourceRange& range,
    Texture* texture,
    gpu::RenderTargetVulkan* renderTarget)
{
  if (image == VK_NULL_HANDLE)
  {
    return;
  }
  auto* tex = lite_rtti_cast<TextureVulkan*>(texture);
  VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  if (tex != nullptr)
  {
    layout = tex->m_vkSampleable ? tex->vkRest()
                                 : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  }
  if (layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
  {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.newLayout = layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = range;
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    // The next reader may be in this command buffer, a wrapped target's too.
    barrier.dstAccessMask = kVkAnyAccess;
    m_vkContext->m_vk->CmdPipelineBarrier(
        m_vkCmdBuf,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0,
        0,
        nullptr,
        0,
        nullptr,
        1,
        &barrier);
  }
  // Rive's next barrier starts from its tracker, and a wrong old layout there
  // corrupts the contents on GPUs that compress by layout (Xclipse 920).
  if (renderTarget != nullptr)
  {
    renderTarget->updateLastAccess({
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        layout,
    });
  }
  if (tex != nullptr)
  {
    tex->m_vkLayout = layout;
  }
}

void RenderPassVulkan::finish()
{
  if (m_finished)
    return;
  m_finished = true;
  releaseBoundResources();

  m_vkContext->m_vk->CmdEndRenderPass(m_vkCmdBuf);
  m_vkContext->m_vkPassOpen = false;
  for (uint32_t i = 0; i < m_vkColorCount; ++i)
  {
    if (m_vkResolveTargets[i].afterPass)
      resolveAfterPass(i);
  }
  // A later write of a storage buffer waits for these shaders to read it,
  // and a later read for them to write it.
  if (m_vkBoundStorage)
  {
    m_vkContext->vkBarrierAfter(
        VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
            VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
            (m_vkDrewIndirect ? VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT : 0),
        VK_ACCESS_SHADER_WRITE_BIT);
  }
  m_vkContext->vkEndProfilePass(m_vkProfileQuery);

  for (uint32_t i = 0; i < m_vkColorCount; ++i)
  {
    leaveColorTarget(
        m_vkColorImages[i],
        m_vkColorRanges[i],
        m_vkColorTextures[i].get(),
        m_vkColorRenderTargets[i]);
  }
  for (auto& resolve : m_vkResolveTargets)
  {
    leaveColorTarget(
        resolve.image,
        resolve.range,
        resolve.texture.get(),
        resolve.renderTarget);
  }

  // Transition depth attachment DEPTH_STENCIL_ATTACHMENT_OPTIMAL →
  // SHADER_READ_ONLY_OPTIMAL so subsequent operations don't see stale
  // depth writes.  Without this barrier NVIDIA drivers report
  // ERROR_DEVICE_LOST during pixel readback.
  if (m_vkDepthImage != VK_NULL_HANDLE)
  {
    VkImageMemoryBarrier depthBarrier{};
    depthBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    depthBarrier.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depthBarrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    depthBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    depthBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    depthBarrier.image = m_vkDepthImage;
    depthBarrier.subresourceRange = m_vkDepthRange;
    depthBarrier.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    // Always made here, so its next reader has only this barrier.
    depthBarrier.dstAccessMask = kVkAnyAccess;
    m_vkContext->m_vk->CmdPipelineBarrier(
        m_vkCmdBuf,
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0,
        0,
        nullptr,
        0,
        nullptr,
        1,
        &depthBarrier);
    if (auto* tex = lite_rtti_cast<TextureVulkan*>(m_vkDepthTexture.get()))
    {
      tex->m_vkLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
  }
}

RenderPassVulkan::~RenderPassVulkan() { finish(); }

RenderPassVulkan::RenderPassVulkan(RenderPassVulkan&& other) noexcept
{
#if defined(ORE_BACKEND_VK)
  m_vkContext = other.m_vkContext;
  m_currentPipeline = std::move(other.m_currentPipeline);
  m_vkCmdBuf = other.m_vkCmdBuf;
  m_framebuffer = std::move(other.m_framebuffer);
  m_vkIndexBuffer = other.m_vkIndexBuffer;
  m_vkIndexType = other.m_vkIndexType;
  m_vkIndexOffset = other.m_vkIndexOffset;
  memcpy(m_vkColorImages, other.m_vkColorImages, sizeof(m_vkColorImages));
  memcpy(m_vkColorRanges, other.m_vkColorRanges, sizeof(m_vkColorRanges));
  m_vkColorCount = other.m_vkColorCount;
  memcpy(
      m_vkColorRenderTargets,
      other.m_vkColorRenderTargets,
      sizeof(m_vkColorRenderTargets));
  for (uint32_t i = 0; i < std::size(m_vkColorTextures); ++i)
  {
    m_vkColorTextures[i] = std::move(other.m_vkColorTextures[i]);
  }
  for (uint32_t i = 0; i < std::size(m_vkResolveTargets); ++i)
  {
    m_vkResolveTargets[i] = std::exchange(
        other.m_vkResolveTargets[i],
        ResolveTarget{});
  }
  m_vkDepthImage = other.m_vkDepthImage;
  m_vkDepthRange = other.m_vkDepthRange;
  m_vkDepthTexture = std::move(other.m_vkDepthTexture);
  m_vkStencilRef = other.m_vkStencilRef;
  m_vkProfileQuery = std::exchange(other.m_vkProfileQuery, UINT32_MAX);
  m_vkBoundStorage = other.m_vkBoundStorage;
  m_vkDrewIndirect = other.m_vkDrewIndirect;
  other.m_vkDepthImage = VK_NULL_HANDLE;
  other.m_vkStencilRef = 0;
#endif
}

RenderPassVulkan& RenderPassVulkan::operator=(RenderPassVulkan&& other) noexcept
{
  if (this != &other)
  {
    finish();
    new (this) RenderPassVulkan(std::move(other));
  }
  return *this;
}

void RenderPassVulkan::validate() const
{
  assert(!m_finished && "RenderPass has already been finished");
}

} // namespace rive::ore
