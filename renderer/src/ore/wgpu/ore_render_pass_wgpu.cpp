/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/ore/ore_context_wgpu.hpp"
#include "ore_render_pass_wgpu.hpp"
#include "ore_bind_group_wgpu.hpp"
#include "ore_buffer_wgpu.hpp"
#include "ore_texture_wgpu.hpp"
#include "ore_sampler_wgpu.hpp"
#include "ore_pipeline_wgpu.hpp"
#include "rive/renderer/ore/ore_viewport_fit.hpp"
#include "rive/rive_types.hpp"

#include <cstdio>

namespace rive::ore
{

// ============================================================================
// RenderPass
// ============================================================================

RenderPassWGPU::~RenderPassWGPU()
{
  if (!m_finished && m_wgpuPassEncoder != nullptr)
  {
    finish();
  }
}

RenderPassWGPU::RenderPassWGPU(RenderPassWGPU&& other) noexcept
    : m_wgpuContext(other.m_wgpuContext)
    , m_currentPipeline(std::move(other.m_currentPipeline))
    , m_skipDraws(other.m_skipDraws)
    , m_targetWidth(other.m_targetWidth)
    , m_targetHeight(other.m_targetHeight)
    , m_viewportSkipped(other.m_viewportSkipped)
    , m_wgpuPassEncoder(std::move(other.m_wgpuPassEncoder))
    , m_wgpuIndexBuffer(std::move(other.m_wgpuIndexBuffer))
    , m_wgpuIndexFormat(other.m_wgpuIndexFormat)
    , m_wgpuIndexOffset(other.m_wgpuIndexOffset)
{
  other.m_wgpuContext = nullptr;
}

RenderPassWGPU& RenderPassWGPU::operator=(RenderPassWGPU&& other) noexcept
{
  if (this != &other)
  {
    if (!m_finished && m_wgpuPassEncoder != nullptr)
      finish();

    m_wgpuContext = other.m_wgpuContext;
    m_currentPipeline = std::move(other.m_currentPipeline);
    m_skipDraws = other.m_skipDraws;
    m_targetWidth = other.m_targetWidth;
    m_targetHeight = other.m_targetHeight;
    m_viewportSkipped = other.m_viewportSkipped;
    m_wgpuPassEncoder = std::move(other.m_wgpuPassEncoder);
    m_wgpuIndexBuffer = std::move(other.m_wgpuIndexBuffer);
    m_wgpuIndexFormat = other.m_wgpuIndexFormat;
    m_wgpuIndexOffset = other.m_wgpuIndexOffset;

    other.m_wgpuContext = nullptr;
  }
  return *this;
}

void RenderPassWGPU::validate() const
{
  assert(!m_finished && "RenderPass already finished");
  assert(m_wgpuPassEncoder != nullptr);
}

void RenderPassWGPU::setPipeline(Pipeline* inPipeline)
{
  validate();
  if (!checkPipelineCompat(inPipeline))
    return;
  auto pipeline = lite_rtti_cast<PipelineWGPU*>(inPipeline);
  assert(pipeline);
  // A group the last pipeline had no use for may be one this one binds.
  if (pipeline != m_currentPipeline.get())
    unapplyBoundGroups();
  m_currentPipeline = ref_rcp(pipeline);
  // Binding a pipeline the device rejected would invalidate the whole frame.
  m_skipDraws = pipeline->m_failed->load(std::memory_order_relaxed);
  if (m_skipDraws)
    return;
  m_wgpuPassEncoder.SetPipeline(pipeline->m_wgpuPipeline);
}

void RenderPassWGPU::setVertexBuffer(
    uint32_t slot,
    Buffer* inBuffer,
    uint32_t offset)
{
  validate();
  auto buffer = lite_rtti_cast<BufferWGPU*>(inBuffer);
  assert(buffer);
  buffer->markBound();
  m_wgpuPassEncoder.SetVertexBuffer(
      slot,
      buffer->current(),
      offset,
      buffer->size() - offset);
}

void RenderPassWGPU::setIndexBuffer(
    Buffer* inBuffer,
    IndexFormat format,
    uint32_t offset)
{
  validate();
  auto buffer = lite_rtti_cast<BufferWGPU*>(inBuffer);
  assert(buffer);
  wgpu::IndexFormat wFmt = (format == IndexFormat::uint32)
                               ? wgpu::IndexFormat::Uint32
                               : wgpu::IndexFormat::Uint16;
  buffer->markBound();
  m_wgpuIndexBuffer = buffer->current();
  m_wgpuIndexFormat = wFmt;
  m_wgpuIndexOffset = offset;
  m_wgpuPassEncoder
      .SetIndexBuffer(m_wgpuIndexBuffer, wFmt, offset, buffer->size() - offset);
}

void RenderPassWGPU::setBindGroup(
    uint32_t groupIndex,
    BindGroup* bg,
    const uint32_t* dynamicOffsets,
    uint32_t dynamicOffsetCount)
{
  validate();
  storeBindGroup(groupIndex, bg, dynamicOffsets, dynamicOffsetCount);
}

bool RenderPassWGPU::applyBindGroup(uint32_t groupIndex)
{
  // A group left at an index this pipeline binds nothing at stays out.
  if (m_currentPipeline == nullptr ||
      !hasEntries(m_currentPipeline->m_layouts[groupIndex]))
  {
    return true;
  }
  auto* bg = lite_rtti_cast<BindGroupWGPU*>(m_boundGroups[groupIndex].get());
  assert(bg != nullptr);
  // Stamped bound only once resolved, so a failed resolve orphans nothing.
  const wgpu::BindGroup& wgpuBg = bg->resolveBindGroup();
  if (wgpuBg == nullptr)
  {
    m_wgpuContext->setLastError(
        "ore: WGPU bind group creation failed for group %u",
        groupIndex);
    return false;
  }
  bg->markUBOsBound();
  m_wgpuPassEncoder.SetBindGroup(
      groupIndex,
      wgpuBg,
      m_groupOffsetCounts[groupIndex],
      m_groupOffsets[groupIndex]);
  return true;
}

bool RenderPassWGPU::applyBindGroups()
{
  return tryFlushBindGroups([this](uint32_t g) { return applyBindGroup(g); });
}

void RenderPassWGPU::setViewport(
    float x,
    float y,
    float width,
    float height,
    float minDepth,
    float maxDepth)
{
  validate();
  // Every WebGPU device rejects a negative size, which fails the whole
  // command buffer. Written so a NaN is refused.
  m_viewportSkipped = !(width >= 0.0f) || !(height >= 0.0f);
  if (!m_viewportSkipped && m_wgpuContext->m_viewportMustFitTarget &&
      m_targetWidth != 0)
  {
    float fitWidth = width, fitHeight = height;
    m_viewportSkipped = !fitViewportAxis(x, &fitWidth, m_targetWidth) ||
                        !fitViewportAxis(y, &fitHeight, m_targetHeight);
    if (!m_viewportSkipped)
    {
      width = fitWidth;
      height = fitHeight;
    }
  }
  if (m_viewportSkipped)
  {
    if (!m_wgpuContext->m_reportedSkippedViewport)
    {
      m_wgpuContext->m_reportedSkippedViewport = true;
      fprintf(
          stderr,
          "Rive: a viewport at (%g, %g) of %g x %g doesn't fit its "
          "%u x %u target in a way this device accepts. Its draws are "
          "skipped.\n",
          x,
          y,
          width,
          height,
          m_targetWidth,
          m_targetHeight);
    }
    return;
  }
  m_wgpuPassEncoder.SetViewport(x, y, width, height, minDepth, maxDepth);
}

void RenderPassWGPU::setScissorRect(
    uint32_t x,
    uint32_t y,
    uint32_t width,
    uint32_t height)
{
  validate();
  m_wgpuPassEncoder.SetScissorRect(x, y, width, height);
}

void RenderPassWGPU::setStencilReference(uint32_t ref)
{
  validate();
  m_wgpuPassEncoder.SetStencilReference(ref);
}

void RenderPassWGPU::setBlendColor(float r, float g, float b, float a)
{
  validate();
  wgpu::Color color{r, g, b, a};
  m_wgpuPassEncoder.SetBlendConstant(&color);
}

void RenderPassWGPU::draw(
    uint32_t vertexCount,
    uint32_t instanceCount,
    uint32_t firstVertex,
    uint32_t firstInstance)
{
  validate();
  assert(m_currentPipeline != nullptr && "setPipeline must be called first");
  if (m_skipDraws || m_viewportSkipped)
    return;

  if (!applyBindGroups())
    return;
  m_wgpuPassEncoder
      .Draw(vertexCount, instanceCount, firstVertex, firstInstance);
}

void RenderPassWGPU::drawIndirectImpl(
    Buffer* args,
    uint32_t offset,
    bool indexed)
{
  validate();
  if (m_currentPipeline == nullptr || m_skipDraws || m_viewportSkipped)
    return;
  if (!applyBindGroups())
    return;
  const wgpu::Buffer& buffer = lite_rtti_cast<BufferWGPU*>(args)->current();
  if (indexed)
    m_wgpuPassEncoder.DrawIndexedIndirect(buffer, offset);
  else
    m_wgpuPassEncoder.DrawIndirect(buffer, offset);
}

void RenderPassWGPU::drawIndexed(
    uint32_t indexCount,
    uint32_t instanceCount,
    uint32_t firstIndex,
    int32_t baseVertex,
    uint32_t firstInstance)
{
  validate();
  assert(m_currentPipeline != nullptr && "setPipeline must be called first");
  if (m_skipDraws || m_viewportSkipped)
    return;

  if (!applyBindGroups())
    return;
  m_wgpuPassEncoder.DrawIndexed(
      indexCount,
      instanceCount,
      firstIndex,
      baseVertex,
      firstInstance);
}

void RenderPassWGPU::finish()
{
  if (m_finished)
    return;
  m_finished = true;

  if (m_wgpuPassEncoder != nullptr)
  {
    m_wgpuPassEncoder.End();
    m_wgpuPassEncoder = nullptr;
    m_wgpuContext->m_wgpuPassOpen = false;
  }

  m_wgpuContext = nullptr;
  m_currentPipeline = nullptr;
  releaseBoundResources();
}

} // namespace rive::ore
