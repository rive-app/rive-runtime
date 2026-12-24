/*
 * Copyright 2026 Rive
 */

#include "ore_compute_vulkan.hpp"
#include "ore_bind_group_vulkan.hpp"
#include "ore_buffer_vulkan.hpp"
#include "rive/renderer/ore/ore_context_vulkan.hpp"

namespace rive::ore
{

ComputePipelineVulkan::~ComputePipelineVulkan()
{
  if (m_vkPipeline != VK_NULL_HANDLE && m_vkDestroyPipeline != nullptr)
    m_vkDestroyPipeline(m_vkDevice, m_vkPipeline, nullptr);
  if (m_vkPipelineLayout != VK_NULL_HANDLE &&
      m_vkDestroyPipelineLayout != nullptr)
    m_vkDestroyPipelineLayout(m_vkDevice, m_vkPipelineLayout, nullptr);
}

ComputePassVulkan::ComputePassVulkan(
    ContextVulkan* context,
    VkCommandBuffer commands)
    : ComputePass(context)
    , m_vkContext(context)
    , m_vkCmdBuf(commands)
{}

ComputePassVulkan::~ComputePassVulkan() { finish(); }

void ComputePassVulkan::applyPipeline(ComputePipeline* pipeline)
{
  auto* vulkan = static_cast<ComputePipelineVulkan*>(pipeline);
  m_vkContext->m_vk->CmdBindPipeline(
      m_vkCmdBuf,
      VK_PIPELINE_BIND_POINT_COMPUTE,
      vulkan->m_vkPipeline);
}

bool ComputePassVulkan::bindGroups()
{
  auto* pipeline = static_cast<ComputePipelineVulkan*>(m_pipeline.get());
  uint32_t bound = 0;
  for (uint32_t g = 0; g < kMaxBindGroups; ++g)
  {
    // A group left at an index this pipeline binds nothing at stays out.
    auto* group = static_cast<BindGroupVulkan*>(m_groups[g].get());
    if (group == nullptr || !hasEntries(pipeline->m_layouts[g]))
      continue;
    VkDescriptorSet set = group->resolveDescriptorSet();
    if (set == VK_NULL_HANDLE)
    {
      m_vkContext->setLastError(
          "ore: Vulkan descriptor set allocation failed for group %u",
          g);
      return false;
    }
    group->markUBOsBound();
    bound |= 1u << g;
    m_vkContext->m_vk->CmdBindDescriptorSets(
        m_vkCmdBuf,
        VK_PIPELINE_BIND_POINT_COMPUTE,
        pipeline->m_vkPipelineLayout,
        g,
        1,
        &set,
        m_groupOffsetCounts[g],
        m_groupOffsets[g]);
  }
  // Only a dispatch that runs stores.
  for (uint32_t g = 0; g < kMaxBindGroups; ++g)
  {
    if (bound & (1u << g))
      ContextVulkan::vkMarkStored(*m_groups[g]);
  }
  return true;
}

// A texture made, uploaded to or bound since the pass began is still to land.
bool ComputePassVulkan::prepareDispatch()
{
  m_vkContext->vkFlushPendingTextureUploads();
  m_vkContext->vkFlushPendingInitialTransitions();
  m_vkContext->vkSyncRiveTextures();
  return bindGroups();
}

void ComputePassVulkan::dispatch(uint32_t x, uint32_t y, uint32_t z)
{
  if (!prepareDispatch())
    return;
  m_vkContext->m_vk->CmdDispatch(m_vkCmdBuf, x, y, z);
  // The next dispatch, draw or copy may touch what this one read and wrote.
  m_vkContext->vkBarrierAfter(
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
      VK_ACCESS_SHADER_WRITE_BIT);
}

void ComputePassVulkan::dispatchIndirect(Buffer* counts, uint32_t offset)
{
  DispatchBounds& bounds = m_vkContext->m_dispatchBounds;
  if (!bounds.prepare(*m_vkContext))
    return;
  const VkBuffer scratch = lite_rtti_cast<BufferVulkan*>(bounds.scratch.get())
                               ->current();
  VkBufferCopy asked{};
  asked.srcOffset = offset;
  asked.dstOffset = DispatchBounds::kAsked;
  asked.size = 3 * sizeof(uint32_t);
  m_vkContext->m_vk->CmdCopyBuffer(
      m_vkCmdBuf,
      lite_rtti_cast<BufferVulkan*>(counts)->current(),
      scratch,
      1,
      &asked);
  m_vkContext->vkBarrierAfter(
      VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_ACCESS_TRANSFER_WRITE_BIT);

  boundCounts(bounds);
  if (!prepareDispatch())
    return;
  m_vkContext->m_vk->CmdDispatchIndirect(
      m_vkCmdBuf,
      scratch,
      DispatchBounds::kCounts);
  // The next copy into the scratch buffer waits for this read of it too.
  m_vkContext->vkBarrierAfter(
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
          VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
      VK_ACCESS_SHADER_WRITE_BIT);
}

void ComputePassVulkan::end()
{
  m_vkContext->vkEndProfilePass(m_vkProfileQuery);
  m_vkContext->m_vkPassOpen = false;
}

} // namespace rive::ore
